#include "NativeTaskEnvironment.h"
#include "CoreMinimal.h"
#include "CoreGlobals.h"
#include "Templates/GuardValue.h"
#include "Tasks/TaskScheduler.h"
#include "AssetEditorTestQueries.h"
#include "LevelEditorModule.h"
#include "Workspace/WorkspaceMenus.h"
#include "LevelEditorSelectionSet.h"
#include "ComponentElementSelection.h"
#include "Components/SplineComponent.h"
#include "Components/ShapeComponent.h"
#include "Viewport/TransformProxy.h"
#include "EditorModeManager.h"
#include "FileHelpers.h"
#include "Tools/EditorScriptCall.h"
#include "Tools/EditorToolService.h"
#include "Tools/EditorToolSubsystem.h"
#include "Transactions/Transactor.h"
#include "Misc/FeedbackContext.h"
#include "Notifications/Notification.h"
#include "Project/Project.h"
#include "MainFrameExit.h"
#include "Asset/PackageSaveBatch.h"
#include "Misc/PackageWriter.h"
#include "ContentBrowserAssetDataSource.h"
#include "ContentBrowserAssetDataPayload.h"

#include "LevelEditorSubsystem.h"
#include "EditorEngineTestSupport.h"
#include "Client/SceneViewport.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "Toolkits/AssetEditor.h"
#include "Toolkits/AssetEditorToolkit.h"
#include "Toolkits/ToolkitManager.h"
#include "FLevelEditorToolkit.h"
#include "Workspace/LevelEditorWorkspace.h"
#include "Lifecycle/LevelSaveDialogs.h"
#include "AssetDefinition/AssetDefinitionRegistry.h"
#include "AssetDefinition/AssetDefinition.h"
#include "NativeDObjectTestSupport.h"
#include "NativeAssetTestSupport.h"
#include "DObject/Class.h"
#include "Engine/World.h"
#include "WorldPartition/WorldPartition.h"
#include "WorldPartition/WorldPartitionDebug.h"
#include "SceneView.h"
#include "WorldPartition/RuntimeHashSet/RuntimePartitionLHGrid.h"
#include "PropertyEditor/PropertyEditController.h"
#include "DObject/Property.h"
#include "WorldPartition/WorldPartitionSubsystem.h"
#include "DObject/DObjectArray.h"
#include "Engine/WorldSubsystem.h"
#include "Engine/Actor.h"
#include "Actors/CameraActor.h"
#include "Actors/StaticMeshActor.h"
#include "Components/ShapeComponent.h"
#include "Components/CameraComponent.h"
#include "Actors/GameMode.h"
#include "Actors/PlayerStart.h"
#include "Actors/EditorActorSubsystem.h"
#include "Engine/LevelStreaming.h"
#include "Components/SceneComponent.h"
#include "IRendererModule.h"
#include "Client/ViewportClient.h"
#include "Rendering/SceneInterface.h"
#include "Rendering/SplineMeshSceneProxy.h"
#include "Asset/StreamableHandle.h"
#include "Engine/Level.h"
#include "Engine/MapChange.h"
#include "Engine/ProjectConfig.h"
#include "Engine/GameMapsSettings.h"
#include "Settings/EditorSettingsWindow.h"
#include "Settings/GameMapsSettingsPage.h"
#include "Settings/MainFrameSettings.h"
#include "PropertyEditor/MObjectReference.h"
#include "Widgets/MControls.h"
#include "Widgets/MonaWidgetRoot.h"
#include "Asset/PackageSerialization.h"
#include "Asset/PackageCollection.h"
#include "Asset/Load.h"
#include "../World/MapChangeTestAccess.h"
#include "Asset/Redirector.h"
#include "DObject/Package.h"
#include "Misc/MountPathTestSupport.h"
#include "NativeTestSupport.h"
#include <gtest/gtest.h>

namespace Durin
{
	class FMapLifecycleSubsystem : public DWorldSubsystem
	{
		static auto GetPrivateStaticClass() -> DClass*;
		DECLARE_CLASS(FMapLifecycleSubsystem, DWorldSubsystem, FMapLifecycleSubsystem::GetPrivateStaticClass)
		DEFINE_DEFAULT_OBJECT_INITIALIZER_CONSTRUCTOR_CALL(FMapLifecycleSubsystem)
	public:
		explicit FMapLifecycleSubsystem(const FObjectInitializer& Initializer) : Super(Initializer) {}
		inline static int Deinitializations = 0;
		inline static std::function<void(DWorld*)> OnInitialize;
		auto Initialize(FSubsystemCollection& Collection) -> void override
		{
			Super::Initialize(Collection);
			if (OnInitialize) OnInitialize(GetWorld());
		}
		inline static std::function<void(DWorld*)> OnBegin;
		inline static std::function<void(DWorld*)> OnAttach;
		auto OnLevelAttached(DLevel&) noexcept -> void override { if (OnAttach) OnAttach(GetWorld()); }
		auto OnWorldBeginPlay() noexcept -> void override { if (OnBegin) OnBegin(GetWorld()); }
		auto Deinitialize() noexcept -> void override { ++Deinitializations; Super::Deinitialize(); }
	};
	auto FMapLifecycleSubsystem::GetPrivateStaticClass() -> DClass*
	{
		static DClass* Class = nullptr;
		if (!Class)
			GetPrivateStaticClassBody("", "FMapLifecycleSubsystem", Class, nullptr, sizeof(FMapLifecycleSubsystem), alignof(FMapLifecycleSubsystem),
				EClassFlags::None, InternalConstructor<FMapLifecycleSubsystem>, &DWorldSubsystem::StaticClass);
		return Class;
	}

	// Headless presentation adapter records ownership without allocating an RHI viewport.
	class FLevelEditorTestEngine : public DEditorEngine
	{
		static auto GetPrivateStaticClass() -> DClass*;
		DECLARE_CLASS(FLevelEditorTestEngine, DEditorEngine, FLevelEditorTestEngine::GetPrivateStaticClass)
		DEFINE_DEFAULT_OBJECT_INITIALIZER_CONSTRUCTOR_CALL(FLevelEditorTestEngine)
	public:
		explicit FLevelEditorTestEngine(const FObjectInitializer& Initializer) : Super(Initializer) {}
		auto SetMainSceneViewport(std::shared_ptr<FSceneViewport> Viewport) -> void override
		{ FEditorEngineTestAccess::SetStartupViewport(*this, std::move(Viewport)); }
	};
	IMPLEMENT_CLASS_NO_AUTO_REGISTRATION(FLevelEditorTestEngine)
}

namespace
{
	// Stopped modules stay mapped and cannot be started again in the same test process.
	void CheckModuleStopHistory(bool bExitEditor)
	{
		using namespace Durin;
		Testing::InitializeDObjectSystemForTests();
		auto& Modules = FModuleManager::Get();
		ASSERT_TRUE(Modules.LoadModule("AssetTools"));
		ASSERT_TRUE(Modules.LoadModule("MainFrame"));
		ASSERT_TRUE(Modules.LoadModule("MaterialEditor"));
		auto& LevelEditor = FModuleManager::LoadModuleChecked<FLevelEditorModule>("LevelEditor");
		TStrongObjectPtr<DEditorEngine> Host(NewObject<DEditorEngine>());
		ASSERT_TRUE(Host->ActivateEditor());
		auto* History = Host->GetTransactor();
		TStrongObjectPtr<DObject> Other(NewObject<DObject>());
		Other->SetFlags(EObjectFlags::Transactional);
		ASSERT_GE(History->Begin("test", "Before Gizmo"), 0);
		ASSERT_TRUE(Other->Modify());
		ASSERT_TRUE(Other->Rename("BeforeGizmo"));
		History->End();
		History->SetUndoBarrier();
		TStrongObjectPtr<DSceneComponent> Component(NewObject<DSceneComponent>());
		TWeakObjectPtr<DTransformProxy> Proxy(NewObject<DTransformProxy>());
		Proxy.Get()->AddComponent(Component.Get());
		ASSERT_GE(History->Begin("test", "Gizmo"), 0);
		EXPECT_FALSE(LevelEditor.CanShutdownModule());
		{
			FTransformProxyChangeSource Source(Proxy.Get(), History->GetHistoryId());
			Source.BeginChange();
			auto Frame = Proxy.Get()->GetTransform();
			Frame.Translation.x = 25;
			Proxy.Get()->SetTransform(Frame);
			GUndo->StoreUndo(Proxy.Get(), Source.EndChange());
		}
		History->End();
		const auto GizmoId = History->GetUndoContext().TransactionId;
		ASSERT_TRUE(History->Undo());
		CollectGarbage(EObjectFlags::Standalone);
		ASSERT_TRUE(Proxy.IsValid());
		ASSERT_TRUE(LevelEditor.CanShutdownModule());

		int Broadcasts = 0;
		const auto Listener = History->OnUndoBufferChanged().AddLambda([&] { ++Broadcasts; });
		for (const auto* Name : {"MaterialEditor", "MainFrame", "AssetTools"})
		{
			SCOPED_TRACE(Name);
			ASSERT_TRUE(Modules.UnloadModule(Name, true));
			EXPECT_EQ(Broadcasts, 0);
			EXPECT_EQ(History->GetQueueLength(), 2u);
			EXPECT_EQ(History->GetUndoCount(), 1u);
			EXPECT_EQ(History->GetCurrentUndoBarrier(), 1);
			EXPECT_EQ(History->GetRedoContext().TransactionId, GizmoId);
		}
		ASSERT_TRUE(History->Redo());
		EXPECT_EQ(Component->GetWorldTransform().Translation.x, 25);
		ASSERT_TRUE(History->Undo());
		EXPECT_EQ(Component->GetWorldTransform().Translation.x, 0);
		Broadcasts = 0;
		if (bExitEditor)
		{
			Host->PreExit();
			ASSERT_EQ(GEditor, nullptr);
			MarkObjectHierarchyAsGarbage(Host.Get());
			Host.Reset();
			CollectGarbage(EObjectFlags::Standalone);
			EXPECT_FALSE(Proxy.IsValid());
			ASSERT_TRUE(Modules.UnloadModule("LevelEditor", true));
			EXPECT_EQ(Broadcasts, 0);
		}
		else
		{
			ASSERT_TRUE(Modules.UnloadModule("LevelEditor", true));
			EXPECT_EQ(Broadcasts, 1);
			EXPECT_EQ(History->GetQueueLength(), 0u);
			EXPECT_EQ(History->GetUndoCount(), 0u);
			EXPECT_EQ(History->GetCurrentUndoBarrier(), -1);
			EXPECT_FALSE(History->CanRedo());
			History->OnUndoBufferChanged().Remove(Listener);
			Host->PreExit();
		}
		CollectGarbage(EObjectFlags::Standalone);
		EXPECT_FALSE(Proxy.IsValid());
	}

	TEST(FEditorModuleStopDeathTest, StandaloneLevelEditorStopReleasesGizmoHistory)
	{
		GTEST_FLAG_SET(death_test_style, "threadsafe");
		EXPECT_EXIT({ CheckModuleStopHistory(false); std::_Exit(testing::Test::HasFailure() ? 1 : 0); },
			testing::ExitedWithCode(0), "");
	}

	TEST(FEditorModuleStopDeathTest, EditorExitReleasesGizmoHistoryBeforeModulesStop)
	{
		GTEST_FLAG_SET(death_test_style, "threadsafe");
		EXPECT_EXIT({ CheckModuleStopHistory(true); std::_Exit(testing::Test::HasFailure() ? 1 : 0); },
			testing::ExitedWithCode(0), "");
	}

	using namespace Durin;
	class FReloadTestScene final : public FSceneInterface
	{
	public:
		int SkyUpdates = 0;
		int Adds = 0;
		int Removes = 0;
		auto UpdateEnvironmentLighting() -> void override { ++SkyUpdates; }
		auto AddPrimitive(DPrimitiveComponent*) -> void override { ++Adds; }
		auto RemovePrimitive(DPrimitiveComponent*) -> void override { ++Removes; }
		auto AddLight(DLightComponent* Light) -> void override {}
		auto RemoveLight(DLightComponent* Light) -> void override {}
		auto UpdateReflectionCapture(const Durin::FReflectionCaptureProxy*,
			std::shared_ptr<const Durin::FReflectionCaptureProxy>) -> void override {}
		auto AddSkyLight(DSkyLightComponent* SkyLight) -> void override {}
		auto RemoveSkyLight(DSkyLightComponent* SkyLight) -> void override {}
		auto AddVolumetricCloud( DVolumetricCloudComponent* Cloud ) -> void override {}
		auto RemoveVolumetricCloud( DVolumetricCloudComponent* Cloud ) -> void override {}
		explicit FReloadTestScene(int& ReleaseCount) : Releases(ReleaseCount) {}
		int& Releases;
		bool Released = false;
		auto Release() -> void override
		{
			EXPECT_EQ(GetWorld(), nullptr);
			EXPECT_FALSE(Released);
			Released = true;
			++Releases;
		}
		~FReloadTestScene() override { EXPECT_TRUE(Released); }
		auto UpdatePrimitiveTransform( FPrimitiveComponentId PrimitiveId, const FMatrix& Transform ) -> void override {}
		auto UpdatePrimitiveVisibility( FPrimitiveComponentId PrimitiveId, bool bVisible ) -> void override {}
		auto UpdateMaterialParameterCollection( std::shared_ptr<const FMaterialParameterCollectionSnapshot> Snapshot) -> void override {}
		auto UpdatePrimitiveCustomData(FPrimitiveComponentId Id, FPrimitiveCustomData Data) -> void override {}
		auto UpdatePrimitiveInstances(FPrimitiveComponentId Id, FInstanceUpdateChangeSet Changes) -> void override {}
		auto RemoveMaterialParameterCollection(FGuid CollectionId) -> void override {}
		auto UpdateSplineMeshDynamicData( FPrimitiveComponentId PrimitiveId, FSplineMeshRenderDynamicData DynamicData ) -> void override {}
	};
	class FReloadTestRenderer final : public IRendererModule
	{
	public:
		int Releases = 0;
		auto CreateScene() -> FScenePtr override { return {new FReloadTestScene(Releases), FSceneDeleter([](FSceneInterface* Scene) { delete Scene; })}; }
		auto AllocateViewState() -> FSceneViewStateReference override { return {}; }
		auto InvalidateViewState(FSceneViewStateInterface*) -> void override {}
		auto InvalidateAllViewStates() -> void override {}
		auto RenderViewFamily_RenderThread(FRHICommandListImmediate&, const FSceneViewFamily&, FRHITexture*) -> FSceneViewFamilyResult override { return {.Result = ERenderViewResult::Success}; }
	};

	class FLevelMapLifecycleTests : public Testing::FTaskTest
	{
	protected:
		std::unique_ptr<Testing::FScopedMountRegistryFixture> Mounts;
		std::filesystem::path Root;
		std::optional<FWorldSubsystemRegistration> LifecycleRegistration;
		FReloadTestRenderer Renderer;
		FLevelEditorModule* Module = nullptr;
		TStrongObjectPtr<DEditorEngine> Host;
		DLevel* Level = nullptr;
		AActor* Actor = nullptr;
		DSceneComponent* Component = nullptr;
		DWorld* World = nullptr;
		DAssetEditorSubsystem* Editors = nullptr;
		std::shared_ptr<FAssetEditorToolkit> Toolkit;
		auto FinishOpen(EMapChangePhase Expected = EMapChangePhase::Committed) -> bool
		{
			const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
			while (std::chrono::steady_clock::now() < Deadline)
			{
				ProcessAsyncLoading(2, 1);
				FMapChangeTestAccess::Tick(*Host);
				const auto Progress = Host->GetMapChangeProgress();
				if (!Progress) return false;
				if (IsMapChangeComplete(Progress->Phase))
				{
					if (Progress->Phase != Expected) ADD_FAILURE() << Progress->Diagnostic;
					return Progress->Phase == Expected;
				}
				std::this_thread::yield();
			}
			return false;
		}
		auto OpenBrowserItem(const FAssetOpenTarget& ItemTarget) -> bool
		{
			struct FItemSink : ContentBrowser::IContentBrowserItemDataSink
			{
				auto QueueItemDataUpdate(ContentBrowser::FContentBrowserItemDataUpdate&&) -> void override {}
				auto NotifyItemDataRefreshed() -> void override {}
			} Sink;
			TStrongObjectPtr<DContentBrowserAssetDataSource> Source(NewObject<DContentBrowserAssetDataSource>(Host.Get(), {}));
			Source->Initialize();
			Source->SetDataSink(&Sink);
			struct FShutdownSource { DContentBrowserAssetDataSource& Source; ~FShutdownSource() { Source.Shutdown(); } } Shutdown{*Source};
			auto Payload = std::make_shared<ContentBrowser::AssetDataSource::Private::FContentBrowserAssetFileItemDataPayload>();
			Payload->AssetClassName = ItemTarget.AssetClassName;
			Payload->PackagePath = ItemTarget.AssetPath.GetPackagePath();
			auto Operations = std::make_shared<ContentBrowser::FContentBrowserOperationContext>();
			Operations->OpenAsset = [this](const std::string& Path, const std::string& ClassName) {
				FSoftObjectPath ObjectPath;
				return FSoftObjectPath::TryCreate(Path, ObjectPath) && Editors->OpenAssets({
					.AssetEditors = Editors, .Assets = {{ObjectPath, ClassName}}});
			};
			Payload->Host = Operations;
			const ContentBrowser::FContentBrowserItemData Item(*Source,
				ContentBrowser::EContentBrowserItemFlags::Type_File | ContentBrowser::EContentBrowserItemFlags::Category_Asset,
				ItemTarget.AssetPath.ToString(), "Target", "", Payload);
			return Source->EditItem(Item);
		}

		auto CurrentResource() const -> std::string
		{
			const auto Assets = Toolkit->GetEditingObjects();
			return Assets.empty() ? std::string{} : Assets.front()->GetObjectPath();
		}
		TWeakObjectPtr<DWorld> OriginalWorld;
		TWeakObjectPtr<DLevel> PreviousLevel;
		TWeakObjectPtr<AActor> PreviousActor;
		TWeakObjectPtr<DSceneComponent> PreviousComponent;
		FAssetOpenTarget Target;
		std::vector<FAssetOpenTarget> Targets;
		const DAssetDefinition* Definition = nullptr;
		int Prompts = 0;
		int ErrorReports = 0;
		std::string Diagnostic;
		FFeedbackContext Feedback{{}, [this](ELogLevel Level, std::string_view Message) {
			if (Level >= ELogLevel::Error)
			{
				++ErrorReports;
				Diagnostic += Message;
			}
		}};
		FScopedFeedbackContext FeedbackScope{Feedback};
		auto SetUp() -> void override
		{
			Testing::InitializeAssetSystemForTests();
			Mounts = std::make_unique<Testing::FScopedMountRegistryFixture>();
			Root = Testing::CreateTestFixtureDirectory("LevelDiskReload");
			Testing::RegisterMountPointForTests("/LevelDiskReload/", Root.generic_string() + "/");
			const std::array Classes{FMapLifecycleSubsystem::StaticClass()};
			DObjectForceRegistration(Classes.front());
			ASSERT_TRUE(Private::CreateClassDefaultObjectsForBatch(Classes));
			LifecycleRegistration.emplace(FSubsystemDescriptor{.Type = Classes.front()});
			Module = &FModuleManager::LoadModuleChecked<FLevelEditorModule>("LevelEditor");
			Host.Reset(NewObject<FLevelEditorTestEngine>());
			FEditorEngineTestAccess::StartEditor(*Host);
			FMapChangeTestAccess::SetRenderer(*Host, Renderer);
			FPackagePath PackagePath;
			ASSERT_TRUE(FPackagePath::TryCreate("/LevelDiskReload/Map", PackagePath));
			Level = nullptr;
			ASSERT_TRUE(CreatePackageLeafAssetForTesting(PackagePath, World));
			Level = World->GetPersistentLevel();
			Actor = Level->SpawnActor<AActor>("SavedActor");
			ASSERT_NE(Actor, nullptr);
			Component = Cast<DSceneComponent>(Actor->AddInstanceComponent(DSceneComponent::StaticClass(), "Root"));
			ASSERT_NE(Component, nullptr);
			ASSERT_TRUE(Actor->SetRootComponent(Component));
			ASSERT_TRUE(Actor->SetActorLabel("On disk"));
			ASSERT_TRUE(SavePackage(Level->GetPackage()));

			ASSERT_TRUE(World->InitWorld({.Type = EWorldType::Editor, .Host = Host.Get(), .Renderer = &Renderer}));
			ASSERT_TRUE(Component->IsRegistered());
			FEditorEngineTestAccess::SetEditorWorld(*Host, World);
			OriginalWorld = World;
			Editors = Host->GetEditorSubsystem<DAssetEditorSubsystem>();
			Editors->RegisterEditorModes();
			ASSERT_TRUE(Module->InitializeLevelEditor(*Editors, {}, [] {}));
			Toolkit = Module->GetOrCreateLevelEditor(*Editors)->GetToolkit();
			ASSERT_TRUE(Toolkit);
			EXPECT_EQ(Toolkit->GetEditingObjects(), std::vector<DObject*>{World});
			ASSERT_TRUE(Actor->SetActorLabel("Unsaved edit"));
			Level->GetPackage()->MarkDirty();
			PreviousLevel = Level;
			PreviousActor = Actor;
			PreviousComponent = Component;
			FSoftObjectPath Path;
			ASSERT_TRUE(FSoftObjectPath::TryCreate(World->GetObjectPath(), Path));
			Target = {Path, DWorld::StaticClass()->GetQualifiedName().ToString()};
			Prompts = 0;
			FEditorFileUtils::SetSavePrompt([&](auto, const auto&) { ++Prompts; return FEditorFileUtils::PR_Declined; });
			Definition = FAssetDefinitionRegistry::Get().GetAssetDefinitionForClass(Target.AssetClassName);
			ASSERT_NE(Definition, nullptr);
			Targets = Definition->PrepareToActivateAssets({.AssetEditors = Editors, .Assets = {Target}});
			ASSERT_EQ(Targets.size(), 1u);
		}
		auto TearDown() -> void override
		{
			FEditorFileUtils::SetSavePrompt({});
			Toolkit.reset();
			if (Host)
			{
				if (Module && Editors) Module->ReleaseLevelEditor(*Editors);
				Host->PreExit();
				MarkObjectHierarchyAsGarbage(Host.Get());
				Host.Reset();
			}
			LifecycleRegistration.reset();
			CollectGarbage(EObjectFlags::Standalone);
			Mounts.reset();
		}
	};

	TEST_F(FLevelMapLifecycleTests, ProjectSwitchPreservesPendingAssetCloseUntilCancelled)
	{
		class FInspector final : public FAssetEditorToolkit
		{
		public:
			auto GetToolkitId() const -> const FAssetEditorToolkitId& override { return Id; }
			auto ResetLayout() -> void override {}
			auto UsesNativeWindow() const -> bool override { return true; }
			auto NeedsCloseConfirmation(const DObject&) const -> bool override { return true; }
			FAssetEditorToolkitId Id{"ProjectSwitchInspector"};
		};
		TGuardValue ExitGuard(GIsRequestingExit, false);
		Level->GetPackage()->ClearDirty();
		auto Inspector = std::make_shared<FInspector>();
		const std::array Objects{NewObject<DObject>()};
		ASSERT_TRUE(Editors->InitializeDirectToolkit(Inspector, {.AssetEditors = Editors, .OpenMethod = EAssetOpenMethod::View}, Objects));
		Inspector->RequestCloseWindow(EAssetEditorCloseReason::AssetEditorHostClosed);
		const auto Prompt = Inspector->GetPendingClosePrompt();
		ASSERT_TRUE(Prompt);
		const auto Project = (Root / "Other.dproject").generic_string();
		MainFrame::FMainFrameExit Exit;
		std::ofstream(Project) << R"({"ProjectName":"Other"})";
		EXPECT_FALSE(Exit.RequestProjectSwitch(*Editors, Project));
		EXPECT_FALSE(Exit.IsPending());
		EXPECT_FALSE(IsEngineExitRequested());
		EXPECT_FALSE(TakePendingEditorRelaunchArguments());
		EXPECT_EQ(Editors->GetNextCloseToolkit(), Inspector);
		ASSERT_TRUE(Inspector->ResolvePendingClose(Prompt->RequestId, EAssetEditorCloseResponse::Cancel));
		ASSERT_TRUE(Exit.RequestProjectSwitch(*Editors, Project));
		Exit.Cancel();
		EXPECT_FALSE(Exit.IsPending());
		EXPECT_FALSE(TakePendingEditorRelaunchArguments());
		ASSERT_TRUE(Exit.RequestProjectSwitch(*Editors, Project));
		std::ofstream(Project) << "{}";
		EXPECT_FALSE(Exit.Approve().empty());
		EXPECT_FALSE(Exit.IsPending());
		EXPECT_FALSE(IsEngineExitRequested());
		EXPECT_FALSE(TakePendingEditorRelaunchArguments());
		std::ofstream(Project) << R"({"ProjectName":"Other"})";
		ASSERT_TRUE(Exit.RequestProjectSwitch(*Editors, Project));
		ASSERT_TRUE(Exit.Approve().empty());
		EXPECT_TRUE(IsEngineExitRequested());
		const auto Args = TakePendingEditorRelaunchArguments();
		ASSERT_TRUE(Args);
		EXPECT_EQ(*Args, std::vector<std::string>{"--project=" + NormalizeProjectFile(Project)});
		EXPECT_FALSE(TakePendingEditorRelaunchArguments());
	}

	TEST_F(FLevelMapLifecycleTests, WorkspaceMenusReopenRecentLevelWithoutReplacingDirtyWorld)
	{
		ASSERT_TRUE(Editors->OpenAssets({.AssetEditors = Editors, .Assets = Targets}));
		MainFrame::FWorkspaceAssetMenus Menus;
		Menus.Capture(*Editors);
		ASSERT_EQ(Menus.Editors->Count, 1u);
		EXPECT_TRUE(Menus.Editors->Query(0).bEnabled);
		EXPECT_EQ(Menus.Reset->Count, 0u);
		ASSERT_GT(Menus.Recent->Count, 0u);
		ASSERT_EQ(Menus.Recent->Query(0).Label, Target.AssetPath.ToString());
		Menus.Recent->Select(0);
		EXPECT_EQ(Host->GetEditorWorld(), World);
		EXPECT_TRUE(Level->GetPackage()->IsDirty());
		EXPECT_EQ(Actor->GetActorLabel(), "Unsaved edit");
		EXPECT_EQ(Prompts, 0);
	}

	TEST_F(FLevelMapLifecycleTests, OpeningCurrentLevelPreservesDirtyWorld)
	{
		Actor->SetFlags(EObjectFlags::Transactional);
		ASSERT_GE(Host->BeginTransaction("Rename actor"), 0);
		ASSERT_TRUE(Actor->Modify());
		ASSERT_TRUE(Actor->SetActorLabel("Recorded edit"));
		Host->EndTransaction();
		ASSERT_TRUE(Editors->OpenAssets({.AssetEditors = Editors, .Assets = Targets}));
		ASSERT_EQ(Host->GetEditorWorld(), World);
		EXPECT_EQ(Actor->GetActorLabel(), "Recorded edit");
		ASSERT_TRUE(Host->GetTransactor()->Undo());
		EXPECT_EQ(Actor->GetActorLabel(), "Unsaved edit");
		EXPECT_TRUE(Level->GetPackage()->IsDirty());
		EXPECT_TRUE(Toolkit->PrepareForExit());
		EXPECT_EQ(Prompts, 0);
	}

	TEST_F(FLevelMapLifecycleTests, ScriptLoadRejectsUnfinishedTransactionWithoutDestroyingWorld)
	{
		const auto Index = Host->BeginTransaction("Unfinished edit");
		ASSERT_GE(Index, 0);
		EXPECT_FALSE(Host->GetEditorSubsystem<DLevelEditorSubsystem>()->LoadLevel(Target.AssetPath.ToString()));
		EXPECT_FALSE(Diagnostic.empty());
		EXPECT_TRUE(OriginalWorld.IsValid());
		EXPECT_EQ(World->GetCurrentLevel(), Level);
		EXPECT_TRUE(Host->GetTransactor()->IsActive());
		Host->CancelTransaction(Index);
	}

	TEST_F(FLevelMapLifecycleTests, ReferencedMapRejectsUnloadAndRecoversBlankMap)
	{
		{
			TStrongObjectPtr<DLevel> ExternalReference(Level);
			ASSERT_FALSE(FEditorFileUtils::LoadMap(Target.AssetPath.ToString()));
			EXPECT_FALSE(Diagnostic.empty());
			EXPECT_NE(Diagnostic.find("remains referenced"), std::string::npos);
			ASSERT_NE(Host->GetEditorWorld(), nullptr);
			EXPECT_NE(OriginalWorld.Get(), Host->GetEditorWorld());
			if (auto* Retired = OriginalWorld.Get()) EXPECT_TRUE(Retired->IsShutdownRequested());
			ASSERT_NE(Host->GetEditorWorld()->GetCurrentLevel(), nullptr);
			EXPECT_EQ(Host->GetEditorWorld()->GetCurrentLevel()->FindActorByName("SavedActor"), nullptr);
			EXPECT_TRUE(CurrentResource().empty());
		}
	}

	TEST_F(FLevelMapLifecycleTests, RepeatedDiscardReloadsDiskObjects)
	{
		ASSERT_TRUE(FEditorFileUtils::LoadMap(Target.AssetPath.ToString()));
		EXPECT_TRUE(Diagnostic.empty()) << Diagnostic;
		EXPECT_EQ(Prompts, 0);
		EXPECT_FALSE(PreviousLevel.IsValid());
		EXPECT_FALSE(PreviousActor.IsValid());
		EXPECT_FALSE(PreviousComponent.IsValid());
		EXPECT_FALSE(OriginalWorld.IsValid());
		auto* Reloaded = Host->GetEditorWorld()->GetCurrentLevel();
		ASSERT_NE(Reloaded, nullptr);
		ASSERT_NE(Reloaded->FindActorByName("SavedActor"), nullptr);
		EXPECT_EQ(Reloaded->FindActorByName("SavedActor")->GetActorLabel(), "On disk");
		ASSERT_NE(Reloaded->FindActorByName("SavedActor")->GetRootComponent(), nullptr);
		EXPECT_TRUE(Reloaded->FindActorByName("SavedActor")->GetRootComponent()->IsRegistered());
		EXPECT_EQ(Reloaded->FindActorByName("SavedActor")->GetRootComponent()->GetOwner(), Reloaded->FindActorByName("SavedActor"));
		EXPECT_EQ(Reloaded->GetWorld(), Host->GetEditorWorld());
		EXPECT_EQ(Toolkit->GetEditingObjects(), (std::vector<DObject*>{Reloaded->GetWorld()}));
		EXPECT_FALSE(Reloaded->GetPackage()->IsDirty());
		const TWeakObjectPtr<DLevel> FirstReload(Reloaded);
		ASSERT_TRUE(Reloaded->FindActorByName("SavedActor")->SetActorLabel("Second unsaved edit"));
		Reloaded->GetPackage()->MarkDirty();
		ASSERT_TRUE(FEditorFileUtils::LoadMap(Target.AssetPath.ToString()));
		EXPECT_TRUE(Diagnostic.empty()) << Diagnostic;
		EXPECT_FALSE(FirstReload.IsValid());
		EXPECT_EQ(Prompts, 0);
		ASSERT_NE(Host->GetEditorWorld()->GetCurrentLevel()->FindActorByName("SavedActor"), nullptr);
		EXPECT_EQ(Host->GetEditorWorld()->GetCurrentLevel()->FindActorByName("SavedActor")->GetActorLabel(), "On disk");
	}

	TEST_F(FLevelMapLifecycleTests, PlayOnlyTicksDisplayedEditorViewsAndKeepsEditorQueriesLive)
	{
		auto* Box = Cast<DBoxComponent>(Actor->AddInstanceComponent(DBoxComponent::StaticClass(), "Collision"));
		ASSERT_NE(Box, nullptr);
		ASSERT_TRUE(Box->SetCollisionProfileName(CollisionProfile::BlockAll));
		auto Trace = [&] {
			FHitResult Hit;
			return World->LineTraceSingleByChannel(Hit, FVector3(-100., 0., 0.), FVector3(100., 0., 0.), ECollisionChannel::Visibility);
		};
		ASSERT_TRUE(Trace());
		auto* Scene = static_cast<FReloadTestScene*>(World->GetRenderScene());
		const auto Adds = Scene->Adds, Removes = Scene->Removes;
		const auto Sky = Scene->SkyUpdates;
		const auto Main = Host->GetMainSceneViewport();
		ASSERT_TRUE(Main);
		const auto Generation = Host->GetSceneGeneration();
		const auto EditorReceipt = Main->GetOutputReceipt();
		const auto Explicit = FSceneViewport::CreateOffscreen(nullptr, Scene);
		Host->RegisterAuxiliarySceneViewport(Explicit);
		EXPECT_NE(0u, Explicit->GetSceneGeneration());
		const auto ExplicitReceipt = Explicit->GetOutputReceipt();
		Host->RegisterAuxiliarySceneViewport(Explicit);
		EXPECT_EQ(ExplicitReceipt, Explicit->GetOutputReceipt());
		Main->ConsumeHistoryReset();
		ASSERT_TRUE(Host->StartPlaySession({.SourceLevel = Level, .GameMode = nullptr}));
		EXPECT_TRUE(Main->ConsumeHistoryReset());
		EXPECT_EQ(Main->GetSceneGeneration(), Generation);
		const auto PlayReceipt = Main->GetOutputReceipt();
		EXPECT_NE(EditorReceipt, PlayReceipt);
		EXPECT_EQ(Explicit->GetOutputReceipt(), ExplicitReceipt);
		auto* Play = Host->GetPlayWorld();
		auto* PlayScene = static_cast<FReloadTestScene*>(Play->GetRenderScene());
		const auto PlayAdds = PlayScene->Adds;
		ASSERT_NE(Play->SpawnActor<AStaticMeshActor>("PlayOnlyMesh"), nullptr);
		EXPECT_GT(PlayScene->Adds, PlayAdds);
		EXPECT_TRUE(Box->IsRegistered());
		EXPECT_TRUE(Trace());
		Host->Tick(0.01f, false);
		EXPECT_EQ(Scene->SkyUpdates, Sky);
		EXPECT_EQ(PlayScene->SkyUpdates, 1);
		Host->SetPlaySessionPaused(true);
		Explicit->OnDisplaySubmitted();
		ASSERT_TRUE(Explicit->ConsumeDisplayRequest());
		Host->Tick(0.01f, false);
		EXPECT_EQ(Scene->SkyUpdates, Sky + 1);
		EXPECT_FALSE(Explicit->ConsumeDisplayRequest());
		Host->StepPlaySession();
		Host->Tick(0.01f, false);
		EXPECT_EQ(Scene->SkyUpdates, Sky + 1);
		EXPECT_EQ(PlayScene->SkyUpdates, 3);
		Host->RequestStopPlaySession();
		Host->Tick(0.01f, false);
		EXPECT_EQ(Host->GetWorld(), World);
		EXPECT_EQ(Host->GetSceneGeneration(), Generation);
		EXPECT_NE(Main->GetOutputReceipt(), PlayReceipt);
		EXPECT_TRUE(Main->ConsumeHistoryReset());
		EXPECT_EQ(Explicit->GetOutputReceipt(), ExplicitReceipt);
		Host->UnregisterAuxiliarySceneViewport(Explicit.get());
		EXPECT_EQ(Scene->Adds, Adds);
		EXPECT_EQ(Scene->Removes, Removes);
		EXPECT_TRUE(Trace());
		Host->Tick(0.01f, false);
		EXPECT_EQ(Scene->SkyUpdates, Sky + 2);
	}

	TEST_F(FLevelMapLifecycleTests, StopBeforePublicationBelongsOnlyToTheStartingSession)
	{
		const FPlayRequest Request{.SourceLevel = Level, .GameMode = nullptr};
		int Requests = 0;
		FMapLifecycleSubsystem::OnAttach = [&](DWorld* Starting) {
			if (Starting->GetWorldType() != EWorldType::PIE) return;
			EXPECT_EQ(Host->GetWorld(), World);
			EXPECT_EQ(Host->GetPlayWorld(), nullptr);
			Host->RequestStopPlaySession();
			EXPECT_EQ(Host->GetPlayState(), EPlayState::Starting);
			++Requests;
		};
		const bool Started = Host->StartPlaySession(Request);
		FMapLifecycleSubsystem::OnAttach = {};
		ASSERT_TRUE(Started);
		EXPECT_EQ(Requests, 1);
		EXPECT_TRUE(Host->IsPlaying());
		Host->Tick(0.0f, false);
		EXPECT_EQ(Host->GetWorld(), World);
		ASSERT_TRUE(Host->StartPlaySession(Request));
		Host->Tick(0.0f, false);
		EXPECT_TRUE(Host->IsPlaying());
		Host->RequestStopPlaySession();
		Host->Tick(0.0f, false);
	}

	TEST_F(FLevelMapLifecycleTests, CleanupDuringSubsystemInitializationReleasesOnlyTheCandidate)
	{
		TStrongObjectPtr<DWorld> Candidate(NewObject<DWorld>());
		const auto Releases = Renderer.Releases;
		auto* ActiveScene = Host->GetMainScene();
		FMapLifecycleSubsystem::OnInitialize = [&](DWorld* Starting) {
			ASSERT_EQ(Starting, Candidate.Get());
			EXPECT_TRUE(Starting->HasEverBeenInitialized());
			ASSERT_NE(Starting->GetRenderScene(), nullptr);
			EXPECT_EQ(Starting->GetRenderScene()->GetWorld(), Starting);
			Starting->BeginTearingDown();
			EXPECT_NE(Starting->GetRenderScene(), nullptr);
		};
		EXPECT_FALSE(Candidate->InitWorld({.Type = EWorldType::Editor, .Host = Host.Get(), .Renderer = &Renderer}));
		FMapLifecycleSubsystem::OnInitialize = {};
		EXPECT_TRUE(Candidate->HasEverBeenInitialized());
		EXPECT_EQ(Candidate->GetRenderScene(), nullptr);
		EXPECT_EQ(Renderer.Releases, Releases + 1);
		EXPECT_EQ(Host->GetMainScene(), ActiveScene);
	}

	TEST_F(FLevelMapLifecycleTests, WorldPartitionGridEditsRoundTripThroughTheRootMap)
	{
		auto& Editor = static_cast<LevelEditor::FLevelEditorToolkit&>(*Toolkit);
		ASSERT_FALSE(World->GetWorldPartition());
		ASSERT_TRUE(Editor.EnableWorldPartition());
		ASSERT_TRUE(World->GetWorldPartition());
		EXPECT_TRUE(World->GetPackage()->IsDirty());
		ASSERT_TRUE(Toolkit->Undo());
		EXPECT_FALSE(World->GetWorldPartition());
		ASSERT_TRUE(Toolkit->Redo());
		ASSERT_TRUE(World->GetWorldPartition());
		auto* Grid = Cast<DRuntimePartitionLHGrid>(World->GetWorldPartition()->GetRuntimePartition());
		ASSERT_TRUE(Grid);
		{
			FPropertyEditController View;
			auto* Size = Grid->GetClass()->FindPropertyByName("CellSize");
			ASSERT_TRUE(Size);
			ASSERT_TRUE(View.SubmitPropertyValueEdit({}, FPropertyEditTarget::ForMember(Grid, Size),
				[](FProperty* Property, void* Storage, uint32 Index) {
					*Property->ContainerPtrToValuePtr<double>(Storage, Index) = 17.;
				}, false));
		}
		EXPECT_EQ(Grid->CellSize, 17.);
		ASSERT_TRUE(Toolkit->Undo());
		EXPECT_EQ(Grid->CellSize, 40.);
		ASSERT_TRUE(Toolkit->Redo());
		EXPECT_EQ(Grid->CellSize, 17.);
		auto* Partition = World->GetWorldPartition();
		auto* Spatial = Actor->GetClass()->FindPropertyByName("bIsSpatiallyLoaded");
		ASSERT_TRUE(Spatial && Actor->GetIsSpatiallyLoaded());
		FPropertyEditController ActorView;
		ASSERT_TRUE(ActorView.SubmitPropertyValueEdit({}, FPropertyEditTarget::ForMember(Actor, Spatial),
			[](FProperty* Property, void* Storage, uint32 Index) {
				*Property->ContainerPtrToValuePtr<bool>(Storage, Index) = false;
			}, false));
		EXPECT_FALSE(Actor->GetIsSpatiallyLoaded());
		ASSERT_TRUE(Toolkit->Undo());
		EXPECT_TRUE(Actor->GetIsSpatiallyLoaded());
		ASSERT_TRUE(Toolkit->Redo());
		EXPECT_FALSE(Actor->GetIsSpatiallyLoaded());
		auto* Limit = Partition->GetClass()->FindPropertyByName("MaxLoadingStreamingCells");
		ASSERT_TRUE(Limit);
		FPropertyEditController BudgetView;
		ASSERT_TRUE(BudgetView.SubmitPropertyValueEdit({}, FPropertyEditTarget::ForMember(Partition, Limit),
			[](FProperty* Property, void* Storage, uint32 Index) {
				*Property->ContainerPtrToValuePtr<uint32>(Storage, Index) = 7;
			}, false));
		ASSERT_TRUE(Toolkit->SaveCurrent());
		ASSERT_TRUE(FEditorFileUtils::LoadMap(Target.AssetPath.ToString())) << Diagnostic;
		auto* Reloaded = Host->GetEditorWorld()->GetWorldPartition();
		ASSERT_TRUE(Reloaded && Reloaded->GetRuntimePartition());
		EXPECT_EQ(Reloaded->GetRuntimePartition()->GetGrid().Size, 17.);
		EXPECT_EQ(Reloaded->MaxLoadingStreamingCells, 7u);
		auto* Saved = Host->GetEditorWorld()->GetPersistentLevel()->FindActorByName("SavedActor");
		ASSERT_TRUE(Saved);
		EXPECT_FALSE(Saved->GetIsSpatiallyLoaded());
	}

	TEST_F(FLevelMapLifecycleTests, PartitionSelectsActorsBeforePlayAndKeepsEditorAttachments)
	{
		auto* Partition = World->CreateWorldPartition();
		auto* Grid = Cast<DRuntimePartitionLHGrid>(Partition->GetRuntimePartition());
		ASSERT_NE(Grid, nullptr);
		auto* Child = World->SpawnActor<AActor>("SpatialChild");
		ASSERT_TRUE(Child);
		auto* ChildRoot = Cast<DSceneComponent>(Child->AddInstanceComponent(DSceneComponent::StaticClass(), "Root"));
		ASSERT_TRUE(ChildRoot && Child->SetRootComponent(ChildRoot));
		ASSERT_TRUE(ChildRoot->AttachToComponent(Component));
		auto* Selection = Module->FindLevelEditor(*Editors)->GetMutableSelectionSet();
		ASSERT_TRUE(Selection);
		Selection->SelectActor(Actor);
		const auto Members = Level->GetActors();
		const FPlayRequest Request{.SourceLevel = Level, .GameMode = nullptr};
		auto CheckEditor = [&] {
			EXPECT_EQ(Level->GetActors(), Members);
			EXPECT_EQ(ChildRoot->GetAttachParent(), Component);
			EXPECT_TRUE(ChildRoot->IsRegistered() && Component->IsRegistered());
			EXPECT_TRUE(World->GetPackage()->IsDirty());
			EXPECT_EQ(Selection->GetPrimarySelectedActor(), Actor);
		};

		std::string Error;
		// The child references a component of the other Actor. Neither direction can cross residency.
		for (AActor* Spatial : std::array<AActor*, 2>{Actor, Child})
		{
			Actor->SetIsSpatiallyLoaded(Spatial == Actor);
			Child->SetIsSpatiallyLoaded(Spatial == Child);
			const auto Preview = FWorldPartitionPreview::Build(*World, Level->GetActors());
			EXPECT_TRUE(Preview.CellBounds.empty());
			EXPECT_NE(Preview.Label.find("Incompatible spatial loading"), std::string::npos);
			ASSERT_FALSE(Host->StartPlaySession(Request, &Error));
			EXPECT_NE(Error.find("Incompatible spatial loading"), std::string::npos) << Error;
			EXPECT_EQ(Host->GetPlayWorld(), nullptr);
			CheckEditor();
		}

		Actor->SetIsSpatiallyLoaded(true);
		Child->SetIsSpatiallyLoaded(true);
		ASSERT_TRUE(Child->SetActorLocation({100., 0., 0.}));
		const std::vector<TObjectPtr<AActor>> Selected{Child};
		const auto Preview = FWorldPartitionPreview::Build(*World, Selected);
		ASSERT_EQ(Preview.CellBounds.size(), 1u);
		FMapLifecycleSubsystem::OnAttach = [&](DWorld* Starting) {
			if (Starting->GetWorldType() == EWorldType::PIE) Host->RequestStopPlaySession();
		};
		const bool Started = Host->StartPlaySession(Request, &Error);
		FMapLifecycleSubsystem::OnAttach = {};
		ASSERT_TRUE(Started) << Error;
		auto* Play = Host->GetPlayWorld();
		ASSERT_TRUE(Play && Play->GetWorldPartition());
		EXPECT_NE(Play->GetWorldPartition()->GetRuntimeHash(), Partition->GetRuntimeHash());
		auto* PlayGrid = Cast<DRuntimePartitionLHGrid>(Play->GetWorldPartition()->GetRuntimePartition());
		ASSERT_TRUE(PlayGrid && PlayGrid != Grid);
		PlayGrid->CellSize = 99.;
		EXPECT_EQ(Grid->CellSize, 40.);
		// Include retired children to catch copy-then-discard implementations.
		for (auto* Object : GDObjectArray.GetObjectsWithOuter(Play->GetPersistentLevel(), EObjectQueryScope::IncludeUnpublished, true))
			EXPECT_FALSE(Cast<AActor>(Object)) << Object->GetObjectPath();
		ASSERT_EQ(Play->GetStreamingLevels().size(), 1u);
		auto* Cell = Cast<DWorldPartitionCell>(Play->GetStreamingLevels().front().Get());
		ASSERT_TRUE(Cell && Cell->PlayCellSource);
		EXPECT_EQ(Cell->GetFName(), FName(Preview.Label.c_str()));
		auto* Template = Cell->PlayCellSource->GetPersistentLevel();
		auto* ParentCopy = Template->FindActorByName("SavedActor");
		auto* ChildCopy = Template->FindActorByName("SpatialChild");
		ASSERT_TRUE(ParentCopy && ChildCopy);
		EXPECT_EQ(ParentCopy->GetActorLabel(), Actor->GetActorLabel());
		EXPECT_NE(ParentCopy->GetRootComponent(), Component);
		EXPECT_EQ(ChildCopy->GetRootComponent()->GetAttachParent(), ParentCopy->GetRootComponent());
		CheckEditor();
		Host->Tick(0.0f, false);
		EXPECT_EQ(Host->GetPlayWorld(), nullptr);
		CheckEditor();
	}

	TEST_F(FLevelMapLifecycleTests, GeneratedCellCannotReuseDirectPlacementId)
	{
		auto* Marker = World->SpawnActor<APlayerStart>();
		ASSERT_TRUE(Marker);
		World->CreateWorldPartition();
		Actor->SetIsSpatiallyLoaded(false);
		Marker->SetIsSpatiallyLoaded(true);
		std::string Error;
		ASSERT_TRUE(Host->StartPlaySession({.SourceLevel = Level, .GameMode = nullptr}, &Error)) << Error;
		const auto& Entries = Host->GetPlayWorld()->GetStreamingLevels();
		ASSERT_EQ(Entries.size(), 1u);
		const auto CellId = Entries.front()->GetInstanceId();
		Host->RequestStopPlaySession();
		Host->Tick(0.0f, false);
		ASSERT_FALSE(Host->GetPlayWorld());

		auto* Direct = NewObject<DLevelStreaming>(World, "Direct");
		FPackagePath Path;
		ASSERT_TRUE(FPackagePath::TryCreate("/LevelDiskReload/Room", Path));
		ASSERT_TRUE(Direct->SetWorldAsset(TSoftObjectPtr<DWorld>(Testing::MakePackageLeafAssetObjectPathForTests(Path))));
		auto* Id = Direct->GetClass()->FindPropertyByName("InstanceId");
		ASSERT_TRUE(Id);
		*Id->ContainerPtrToValuePtr<FGuid>(Direct, 0) = CellId;
		ASSERT_TRUE(World->AddStreamingLevel(Direct));
		EXPECT_FALSE(Host->StartPlaySession({.SourceLevel = Level, .GameMode = nullptr}, &Error));
		EXPECT_NE(Error.find("unique instance ID"), std::string::npos) << Error;
		EXPECT_FALSE(Host->GetPlayWorld());
		EXPECT_EQ(World->GetStreamingLevels().size(), 1u);
	}

	TEST_F(FLevelMapLifecycleTests, HierarchicalCellsKeepDistinctLevelsAtTheSameCoordinate)
	{
		auto* Partition = World->CreateWorldPartition();
		auto* Grid = Cast<DRuntimePartitionLHGrid>(Partition->GetRuntimePartition());
		ASSERT_TRUE(Grid);
		Actor->SetIsSpatiallyLoaded(false);
		Grid->GridOrigin = {-20., 10., 10.};
		const auto Persistent = FWorldPartitionPreview::Build(*World, Level->GetActors());
		EXPECT_TRUE(Persistent.CellBounds.empty());
		EXPECT_EQ(Persistent.Label, "Always loaded");
		for (const auto& Max : {FVector3(3.), FVector3(151., 3., 3.), FVector3(3., 3., 151.)})
		{
			auto* Marker = World->SpawnActor<APlayerStart>();
			ASSERT_TRUE(Marker && Marker->SetActorLocation(Grid->GridOrigin));
			Marker->SetIsSpatiallyLoaded(true);
			auto* Box = Cast<DBoxComponent>(Marker->AddInstanceComponent(DBoxComponent::StaticClass(), "Bounds"));
			ASSERT_TRUE(Box && Box->SetBoxHalfExtent((Max - FVector3(1.)) * .5));
			ASSERT_TRUE(Box->AttachToComponent(Marker->GetRootComponent()));
			FTransform Offset;
			Offset.Translation = (Max + FVector3(1.)) * .5;
			Box->SetRelativeTransform(Offset);
		}
		for (bool Is2D : {true, false})
		{
			Grid->bIs2D = Is2D;
			const auto Preview = FWorldPartitionPreview::Build(*World, Level->GetActors());
			ASSERT_EQ(Preview.CellBounds.size(), 2u);
			EXPECT_EQ(Preview.CellBounds[1].Min.x, -20.);
			EXPECT_EQ(Preview.CellBounds[1].Max.x, 140.);
			EXPECT_EQ(Preview.CellBounds[1].Max.z, Is2D ? 12. : 170.);
			std::string Error;
			ASSERT_TRUE(Host->StartPlaySession({.SourceLevel = Level, .GameMode = nullptr}, &Error)) << Error;
			const auto& Entries = Host->GetPlayWorld()->GetStreamingLevels();
			ASSERT_EQ(Entries.size(), 2u);
			const auto* Fine = Cast<DWorldPartitionCell>(Entries[0].Get());
			const auto* Coarse = Cast<DWorldPartitionCell>(Entries[1].Get());
			ASSERT_TRUE(Fine && Coarse);
			EXPECT_EQ(Fine->HierarchicalLevel, 0);
			EXPECT_EQ(Coarse->HierarchicalLevel, 2);
			EXPECT_NE(Fine->GetInstanceId(), Coarse->GetInstanceId());
			EXPECT_EQ(Fine->ActorIds.size(), Is2D ? 2u : 1u);
			EXPECT_EQ(Coarse->ActorIds.size(), Is2D ? 1u : 2u);
			EXPECT_EQ(Fine->BoundsMax.z, Is2D ? 161. : 13.);
			EXPECT_EQ(Coarse->BoundsMax.z, Is2D ? 13. : 161.);
			Host->RequestStopPlaySession();
			Host->Tick(0.0f, false);
		}
	}

	TEST_F(FLevelMapLifecycleTests, PartitionProjectsOnlyTheGridWhenGeneratingPlayCells)
	{
		FModuleManager::Get().LoadModuleChecked("Engine");
		auto* Partition = World->CreateWorldPartition();
		auto* Grid = Cast<DRuntimePartitionLHGrid>(Partition->GetRuntimePartition());
		ASSERT_NE(Grid, nullptr);
		Actor->SetIsSpatiallyLoaded(false);
		Grid->GridOrigin.z = 10.;
		for (double Z : {0., 90.})
		{
			auto* Marker = World->SpawnActor<APlayerStart>();
			ASSERT_TRUE(Marker && Marker->SetActorLocation({3., 0., Z}));
			Marker->SetIsSpatiallyLoaded(true);
			auto* Box = Cast<DBoxComponent>(Marker->AddInstanceComponent(DBoxComponent::StaticClass(), "Bounds"));
			ASSERT_TRUE(Box && Box->SetBoxHalfExtent({1., 1., 2.}));
			ASSERT_TRUE(Box->AttachToComponent(Marker->GetRootComponent(), EAttachmentTransformRule::SnapToTarget));
		}
		for (bool Is2D : {true, false})
		{
			Grid->bIs2D = Is2D;
			const auto Preview = FWorldPartitionPreview::Build(*World,
				std::span(Level->GetActors()).last(2));
			ASSERT_EQ(Preview.ActorBounds.size(), 2u);
			EXPECT_EQ(Preview.ActorBounds.back().Max.z, 92.);
			ASSERT_EQ(Preview.CellBounds.size(), Is2D ? 1u : 2u);
			EXPECT_EQ(Preview.CellBounds.front().Min.z, Is2D ? 45. : -30.);
			EXPECT_EQ(Preview.CellBounds.back().Max.z, Is2D ? 45. : 130.);
			FSceneViewParameters View;
			Preview.Draw(View);
			EXPECT_EQ(View.SimpleElements.GetElements().size(), Is2D ? 28u : 48u);
			std::string Error;
			ASSERT_TRUE(Host->StartPlaySession({.SourceLevel = Level, .GameMode = nullptr}, &Error)) << Error;
			const auto& Entries = Host->GetPlayWorld()->GetStreamingLevels();
			ASSERT_EQ(Entries.size(), Is2D ? 1u : 2u);
			auto* Lower = Cast<DWorldPartitionCell>(Entries.front().Get());
			auto* Upper = Cast<DWorldPartitionCell>(Entries.back().Get());
			ASSERT_TRUE(Lower && Upper);
			EXPECT_EQ(Lower->GetFName(), FName(Is2D ? "L0_X0_Y0" : "L0_X0_Y0_Z-1"));
			EXPECT_EQ(Upper->GetFName(), FName(Is2D ? "L0_X0_Y0" : "L0_X0_Y0_Z2"));
			EXPECT_EQ(Lower->BoundsMin.z, -2.);
			EXPECT_EQ(Lower->BoundsMax.z, Is2D ? 92. : 2.);
			EXPECT_EQ(Upper->BoundsMax.z, 92.);
			Host->RequestStopPlaySession();
			Host->Tick(0.0f, false);
		}
	}

	TEST_F(FLevelMapLifecycleTests, PlayFromCameraWithoutAPlayerUsesTheRequestedPreview)
	{
		auto* Camera = World->SpawnActor<ACameraActor>("AutoCamera");
		ASSERT_TRUE(Camera);
		Camera->bAutoActivateForPlayer = true;
		const auto EditorLocation = FEditorEngineTestAccess::BuildMainSceneView(*Host, 640, 480).ViewLocation;
		FPlayRequest Request{.SourceLevel = Level, .StartLocation = EPlayStartLocation::EditorCamera,
			.CameraLocation = {11., 12., 13.}, .CameraTarget = {12., 12., 13.}, .GameMode = nullptr};
		std::string Error;
		ASSERT_TRUE(Host->StartPlaySession(Request, &Error)) << Error;
		EXPECT_EQ(Host->GetPlayWorld()->GetLocalPlayerController(), nullptr);
		EXPECT_EQ(FEditorEngineTestAccess::BuildMainSceneView(*Host, 640, 480).ViewLocation, Request.CameraLocation);
		Host->RequestStopPlaySession();
		Host->Tick(0.0f, false);
		EXPECT_EQ(FEditorEngineTestAccess::BuildMainSceneView(*Host, 640, 480).ViewLocation, EditorLocation);
	}

	TEST_F(FLevelMapLifecycleTests, PartitionReloadsIndependentInstancesFromUnsavedTemplate)
	{
		FModuleManager::Get().LoadModuleChecked("Engine");
		auto* Spatial = World->SpawnActor<ACameraActor>("Spatial");
		ASSERT_TRUE(Spatial && Spatial->SetActorLabel("Unsaved spatial label"));
		World->CreateWorldPartition();
		Actor->SetIsSpatiallyLoaded(false);
		std::string Error;
		ASSERT_TRUE(Host->StartPlaySession({.SourceLevel = Level, .GameMode = nullptr}, &Error)) << Error;
		auto* Play = Host->GetPlayWorld();
		auto* Persistent = Play->GetPersistentLevel()->FindActorByName("SavedActor");
		ASSERT_TRUE(Persistent);
		ASSERT_EQ(Play->GetStreamingLevels().size(), 1u);
		auto* Cell = Cast<DWorldPartitionCell>(Play->GetStreamingLevels().front().Get());
		ASSERT_TRUE(Cell && Cell->PlayCellSource);
		auto* Template = Cell->PlayCellSource->GetPersistentLevel()->FindActorByName("Spatial");
		ASSERT_TRUE(Template);
		ASSERT_TRUE(Host->WithPlaySessionObjects([&](const auto& Copies) {
			EXPECT_EQ(Copies.at(Persistent), Actor);
			EXPECT_FALSE(Copies.contains(Template));
		}));

		struct FSource final : IWorldPartitionStreamingSourceProvider
		{
			auto GetStreamingSource(FWorldPartitionStreamingSource& Out) const -> bool override
			{
				Out = {"Demand", {0., 0., 0.}, 5.};
				return true;
			}
		} Source;
		auto* Subsystem = Play->GetSubsystem<DWorldPartitionSubsystem>();
		ASSERT_TRUE(Subsystem);
		FObjectKey Previous;
		for (int Pass = 0; Pass < 2; ++Pass)
		{
			ASSERT_TRUE(Subsystem->RegisterStreamingSourceProvider(&Source));
			Host->Tick(0.0f, false);
			EXPECT_EQ(Cell->GetCurrentState(), DLevelStreaming::ECurrentState::Loading);
			for (int Step = 1; Step < 4 && !Cell->IsLevelVisible(); ++Step) Host->Tick(0.0f, false);
			ASSERT_TRUE(Subsystem->UnregisterStreamingSourceProvider(&Source));
			ASSERT_TRUE(Cell->IsLevelVisible());
			auto* Instance = Cell->GetLoadedLevel()->FindActorByName("Spatial");
			ASSERT_TRUE(Instance);
			EXPECT_NE(Instance, Template);
			EXPECT_NE(FObjectKey(Instance), Previous);
			EXPECT_EQ(Instance->GetActorLabel(), Spatial->GetActorLabel());
			Previous = FObjectKey(Instance);
			ASSERT_TRUE(Instance->SetActorLabel("Runtime only"));
			Host->Tick(0.0f, false);
			EXPECT_FALSE(Cell->IsLevelLoaded());
		}
		Host->RequestStopPlaySession();
		Host->Tick(0.0f, false);
	}

	TEST_F(FLevelMapLifecycleTests, RequiredPIELevelSuppliesPlayerStartBeforeGameplay)
	{
		const auto Releases = Renderer.Releases;
		auto* EditorScene = World->GetRenderScene();
		ASSERT_NE(EditorScene, nullptr);
		EXPECT_EQ(EditorScene->GetWorld(), World);
		FPackagePath Missing, RoomPath;
		ASSERT_TRUE(FPackagePath::TryCreate("/LevelDiskReload/MissingStartup", Missing));
		ASSERT_TRUE(FPackagePath::TryCreate("/LevelDiskReload/StartingRoom", RoomPath));
		auto* Entry = NewObject<DLevelStreaming>(World, "Required");
		ASSERT_TRUE(Entry->SetWorldAsset(TSoftObjectPtr<DWorld>(Testing::MakePackageLeafAssetObjectPathForTests(Missing))));
		ASSERT_TRUE(Entry->SetInitialTarget(ELevelPlacementTarget::VisibleAtStartup));
		ASSERT_TRUE(World->AddStreamingLevel(Entry));
		std::string Error;
		const FPlayRequest Request{.SourceLevel = Level, .GameMode = AGameMode::StaticClass()};
		EXPECT_FALSE(Host->StartPlaySession(Request, &Error));
		EXPECT_NE(Error.find("MissingStartup"), std::string::npos) << Error;
		EXPECT_EQ(Renderer.Releases, Releases + 1);
		EXPECT_EQ(Host->GetMainScene(), EditorScene);
		EXPECT_EQ(Host->GetWorld(), World);
		EXPECT_EQ(Host->GetPlayWorld(), nullptr);
		EXPECT_EQ(Host->GetPIEWorldContext(), nullptr);
		EXPECT_EQ(World->GetCurrentLevel(), Level);
		EXPECT_TRUE(World->GetCurrentLevel());

		DWorld* Room = nullptr;
		ASSERT_TRUE(CreatePackageLeafAssetForTesting(RoomPath, Room));
		ASSERT_NE(Room->GetPersistentLevel()->SpawnActor<APlayerStart>("OnlyStart"), nullptr);
		ASSERT_TRUE(SavePackage(Room->GetPackage()));
		ASSERT_TRUE(Entry->SetWorldAsset(TSoftObjectPtr<DWorld>(Room)));
		bool Observed = false;
		FMapLifecycleSubsystem::OnBegin = [&](DWorld* Started) {
			Observed = true;
			EXPECT_EQ(Host->GetWorld(), Started);
			EXPECT_EQ(Host->GetPlayWorld(), Started);
			EXPECT_EQ(Host->GetPIEWorldContext(), Host->GetWorldContextFromWorld(Started));
			EXPECT_TRUE(Started->GetStreamingLevels().front()->IsLevelVisible());
			ASSERT_NE(Started->GetRenderScene(), nullptr);
			EXPECT_EQ(Started->GetRenderScene()->GetWorld(), Started);
			EXPECT_EQ(Host->GetMainScene(), Started->GetRenderScene());
			EXPECT_NE(Host->GetMainScene(), EditorScene);
			EXPECT_EQ(World->GetRenderScene(), EditorScene);
			Host->RequestStopPlaySession();
		};
		EXPECT_TRUE(Host->StartPlaySession(Request, &Error)) << Error;
		FMapLifecycleSubsystem::OnBegin = {};
		EXPECT_TRUE(Observed);
		EXPECT_TRUE(Host->IsPlaying());
		Host->Tick(0.0f, false);
		EXPECT_EQ(Host->GetWorld(), World);
		EXPECT_EQ(Host->GetPIEWorldContext(), nullptr);
		EXPECT_EQ(Host->GetMainScene(), EditorScene);
		ASSERT_TRUE(Host->StartPlaySession(Request, &Error)) << Error;
		auto* Play = Host->GetPlayWorld();
		ASSERT_EQ(Host->GetWorld(), Play);
		ASSERT_NE(Play->GetGameMode(), nullptr);
		auto* Placement = Play->GetStreamingLevels().front().Get();
		ASSERT_TRUE(Placement->IsLevelVisible());
		int Hidden = 0;
		Placement->OnLevelHidden.AddLambda([&] {
			++Hidden;
			Host->RequestStopPlaySession();
			EXPECT_EQ(Host->GetWorld(), Play);
			EXPECT_TRUE(World->GetCurrentLevel());
		});
		Placement->SetShouldBeVisible(false);
		Host->Tick(0.01f, false);
		EXPECT_EQ(Hidden, 1);
		EXPECT_EQ(Host->GetWorld(), World);
		EXPECT_EQ(World->GetCurrentLevel(), Level);
	}

	TEST_F(FLevelMapLifecycleTests, UndoSourceReplacementDetachesTheNewlyMountedLevel)
	{
		FPackagePath FirstPath, SecondPath;
		ASSERT_TRUE(FPackagePath::TryCreate("/LevelDiskReload/FirstSource", FirstPath));
		ASSERT_TRUE(FPackagePath::TryCreate("/LevelDiskReload/SecondSource", SecondPath));
		DWorld* First = nullptr;
		DWorld* Second = nullptr;
		ASSERT_TRUE(CreatePackageLeafAssetForTesting(FirstPath, First));
		ASSERT_TRUE(CreatePackageLeafAssetForTesting(SecondPath, Second));
		ASSERT_TRUE(SavePackage(First->GetPackage()));
		ASSERT_TRUE(SavePackage(Second->GetPackage()));
		auto* Entry = NewObject<DLevelStreaming>(World, "Room");
		ASSERT_TRUE(Entry->SetWorldAsset(TSoftObjectPtr<DWorld>(First)));
		ASSERT_TRUE(World->AddStreamingLevel(Entry));

		auto* History = Host->GetTransactor();
		ASSERT_GE(History->Begin("test", "Replace source"), 0);
		EXPECT_TRUE(Entry->SetWorldAsset(TSoftObjectPtr<DWorld>(Second)));
		History->End();
		std::string Error;
		ASSERT_TRUE(Host->MakeLevelCurrent(Entry, Error)) << Error;
		EXPECT_FALSE(Entry->SetWorldAsset(TSoftObjectPtr<DWorld>(First)));
		ASSERT_TRUE(History->Undo());
		EXPECT_FALSE(Entry->IsLevelLoaded());
		EXPECT_EQ(World->GetCurrentLevel(), World->GetPersistentLevel());
		EXPECT_EQ(Second->GetPersistentLevel()->GetWorld(), nullptr);
		ASSERT_TRUE(Host->MakeLevelCurrent(Entry, Error)) << Error;
		EXPECT_EQ(World->GetCurrentLevel()->GetPackage()->GetPackagePathIdentity(), FirstPath);
	}

	TEST_F(FLevelMapLifecycleTests, ChildContentAndPlacementSaveToTheirOwningMaps)
	{
		FPackagePath ChildPath;
		ASSERT_TRUE(FPackagePath::TryCreate("/LevelDiskReload/Child", ChildPath));
		DWorld* Source = nullptr;
		ASSERT_TRUE(CreatePackageLeafAssetForTesting(ChildPath, Source));
		ASSERT_TRUE(SavePackage(Source->GetPackage()));
		auto* Entry = NewObject<DLevelStreaming>(World, "Room");
		EXPECT_TRUE(Entry->SetWorldAsset(TSoftObjectPtr<DWorld>(Source)));
		FTransform EntryTransform;
		EntryTransform.Translation.x = 10;
		EXPECT_TRUE(Entry->SetLevelTransform(EntryTransform));
		ASSERT_TRUE(World->AddStreamingLevel(Entry));
		auto* Second = NewObject<DLevelStreaming>(World, "SecondRoom");
		EXPECT_TRUE(Second->SetWorldAsset(TSoftObjectPtr<DWorld>(Source)));
		FTransform SecondTransform;
		SecondTransform.Translation.x = 40;
		EXPECT_TRUE(Second->SetLevelTransform(SecondTransform));
		ASSERT_TRUE(World->AddStreamingLevel(Second));
		ASSERT_TRUE(SavePackage(World->GetPackage()));

		std::string Error;
		bool Shown = false;
		const auto Handle = Entry->OnLevelShown.AddLambda([&] {
			Shown = true;
			EXPECT_EQ(Entry->GetLoadedLevel(), Source->GetPersistentLevel());
			EXPECT_EQ(Entry->GetLoadedLevel()->GetWorld(), World);
			EXPECT_EQ(World->GetCurrentLevel(), World->GetPersistentLevel());
			EXPECT_FALSE(World->HasBegunPlay());
		});
		ASSERT_TRUE(Host->MakeLevelCurrent(Entry, Error)) << Error;
		Entry->OnLevelShown.Remove(Handle);
		EXPECT_TRUE(Shown);
		ASSERT_EQ(World->GetCurrentLevel(), Source->GetPersistentLevel());
		EXPECT_FALSE(World->GetPackage()->IsDirty());
		EXPECT_FALSE(Source->GetPackage()->IsDirty());
		auto* ActorEditor = Host->GetEditorSubsystem<DEditorActorSubsystem>();
		ASSERT_NE(ActorEditor, nullptr);
		FTransform Location;
		Location.Translation.x = 12.;
		auto* Placed = ActorEditor->SpawnActor(*World->GetCurrentLevel(), ACameraActor::StaticClass(), "Placed", Location, {false});
		ASSERT_NE(Placed, nullptr);
		EXPECT_EQ(Placed->GetPackage(), Source->GetPackage());
		EXPECT_TRUE(Source->GetPackage()->IsDirty());
		EXPECT_FALSE(World->GetPackage()->IsDirty());
		auto Changes = Toolkit->GetUnsavedChanges();
		ASSERT_EQ(Changes.size(), 1u);
		EXPECT_EQ(Changes.front().ResourcePath, ChildPath.ToString());
		ASSERT_TRUE(Toolkit->SaveCurrent());
		EXPECT_FALSE(Source->GetPackage()->IsDirty());

		auto Moved = Entry->GetLevelTransform();
		Moved.Translation.x = 20;
		auto* History = Host->GetTransactor();
		ASSERT_GE(History->Begin("test", "Move placement"), 0);
		EXPECT_TRUE(Entry->SetLevelTransform(Moved));
		History->End();
		EXPECT_EQ(Placed->GetActorTransform().Translation.x, 22.);
		ASSERT_TRUE(History->Undo());
		EXPECT_EQ(Placed->GetActorTransform().Translation.x, 12.);
		ASSERT_TRUE(History->Redo());
		EXPECT_EQ(Placed->GetActorTransform().Translation.x, 22.);
		EXPECT_TRUE(World->GetPackage()->IsDirty());
		EXPECT_FALSE(Source->GetPackage()->IsDirty());
		ASSERT_TRUE(Toolkit->SaveCurrent());
		ASSERT_NE(World->SpawnActor<AActor>("DiscardMe"), nullptr);

		auto& LevelToolkit = static_cast<LevelEditor::FLevelEditorToolkit&>(*Toolkit);
		ASSERT_EQ(LevelToolkit.RequestCloseLevel(), EAssetCommandResult::Handled);
		ASSERT_TRUE(LevelToolkit.ResolveUnsavedLevel(LevelEditor::EUnsavedLevelDialogDecision::Cancel));
		ASSERT_EQ(World->GetCurrentLevel(), Source->GetPersistentLevel());
		ASSERT_EQ(LevelToolkit.RequestCloseLevel(), EAssetCommandResult::Handled);
		ASSERT_TRUE(LevelToolkit.ResolveUnsavedLevel(LevelEditor::EUnsavedLevelDialogDecision::Discard));
		ASSERT_TRUE(FEditorFileUtils::LoadMap(Target.AssetPath.ToString())) << Diagnostic;
		auto* Reloaded = Host->GetEditorWorld();
		ASSERT_EQ(Reloaded->GetStreamingLevels().size(), 2u);
		auto* Placement = Reloaded->GetStreamingLevels().front().Get();
		EXPECT_EQ(Placement->GetLevelTransform().Translation.x, 20.);
		ASSERT_TRUE(Host->MakeLevelCurrent(Placement, Error)) << Error;
		auto* Child = Reloaded->GetCurrentLevel();
		EXPECT_EQ(Child->GetPackage()->GetPackagePathIdentity(), ChildPath);
		auto* Saved = Child->FindActorByName("Placed");
		ASSERT_NE(Saved, nullptr);
		EXPECT_EQ(Saved->GetRootComponent()->GetRelativeTransform().Translation.x, 2.);
		EXPECT_EQ(Saved->GetActorTransform().Translation.x, 22.);
		EXPECT_EQ(Child->FindActorByName("DiscardMe"), nullptr);
		EXPECT_EQ(Reloaded->GetPersistentLevel()->FindActorByName("Placed"), nullptr);

		ASSERT_TRUE(Saved->SetActorLabel("Saved on close"));
		bool Hidden = false;
		const auto HiddenHandle = Placement->OnLevelHidden.AddLambda([&] {
			Hidden = true;
			EXPECT_FALSE(Host->CanReplayTransactions());
			std::string NestedError;
			EXPECT_FALSE(Host->MakeLevelCurrent(nullptr, NestedError));
			EXPECT_EQ(Reloaded->GetCurrentLevel(), Reloaded->GetPersistentLevel());
			EXPECT_EQ(Child->GetWorld(), nullptr);
			EXPECT_FALSE(Reloaded->ContainsActor(Saved));
			EXPECT_FALSE(Saved->GetRootComponent()->IsRegistered());
		});
		ASSERT_TRUE(Host->MakeLevelCurrent(Reloaded->GetStreamingLevels()[1].Get(), Error)) << Error;
		Placement->OnLevelHidden.Remove(HiddenHandle);
		EXPECT_TRUE(Hidden);
		EXPECT_TRUE(Host->CanReplayTransactions());
		EXPECT_TRUE(Saved->GetRootComponent()->IsRegistered());
		EXPECT_EQ(Reloaded->GetCurrentLevel()->FindActorByName("Placed"), Saved);
		EXPECT_EQ(Saved->GetActorTransform().Translation.x, 42.);
		EXPECT_FALSE(Placement->IsLevelVisible());
		EXPECT_FALSE(Reloaded->GetPackage()->IsDirty());
		ASSERT_TRUE(Host->MakeLevelCurrent(nullptr, Error));
		ASSERT_EQ(LevelToolkit.RequestCloseLevel(), EAssetCommandResult::Handled);
		ASSERT_TRUE(LevelToolkit.ResolveUnsavedLevel(LevelEditor::EUnsavedLevelDialogDecision::Save));
		ASSERT_TRUE(FEditorFileUtils::LoadMap(Target.AssetPath.ToString())) << Diagnostic;
		Reloaded = Host->GetEditorWorld();
		ASSERT_TRUE(Host->MakeLevelCurrent(Reloaded->GetStreamingLevels().front().Get(), Error)) << Error;
		ASSERT_NE(Reloaded->GetCurrentLevel()->FindActorByName("Placed"), nullptr);
		EXPECT_EQ(Reloaded->GetCurrentLevel()->FindActorByName("Placed")->GetActorLabel(), "Saved on close");
	}

	TEST_F(FLevelMapLifecycleTests, PlayPreservesTheEditingPlacementAndIsolatesStreamedActors)
	{
		FPackagePath ChildPath;
		ASSERT_TRUE(FPackagePath::TryCreate("/LevelDiskReload/PlayChild", ChildPath));
		DWorld* Child = nullptr;
		ASSERT_TRUE(CreatePackageLeafAssetForTesting(ChildPath, Child));
		ASSERT_TRUE(SavePackage(Child->GetPackage()));
		auto* First = NewObject<DLevelStreaming>(World, "First");
		auto* Second = NewObject<DLevelStreaming>(World, "Second");
		for (auto* Entry : {First, Second})
		{
			EXPECT_TRUE(Entry->SetWorldAsset(TSoftObjectPtr<DWorld>(Child)));
			ASSERT_TRUE(World->AddStreamingLevel(Entry));
		}
		FTransform SecondTransform;
		SecondTransform.Translation.x = 40;
		EXPECT_TRUE(Second->SetLevelTransform(SecondTransform));
		EXPECT_TRUE(Second->SetInitialTarget(ELevelPlacementTarget::Visible));
		FPackagePath OtherPath;
		ASSERT_TRUE(FPackagePath::TryCreate("/LevelDiskReload/PlayNeighbor", OtherPath));
		DWorld* Neighbor = nullptr;
		ASSERT_TRUE(CreatePackageLeafAssetForTesting(OtherPath, Neighbor));
		ASSERT_TRUE(SavePackage(Neighbor->GetPackage()));
		auto* Other = NewObject<DLevelStreaming>(World, "Neighbor");
		EXPECT_TRUE(Other->SetWorldAsset(TSoftObjectPtr<DWorld>(Neighbor)));
		ASSERT_TRUE(World->AddStreamingLevel(Other));
		ASSERT_TRUE(SavePackage(World->GetPackage()));
		std::string Error;
		ASSERT_TRUE(Host->MakeLevelCurrent(Other, Error)) << Error;
		ASSERT_TRUE(Host->MakeLevelCurrent(Second, Error)) << Error;
		auto* EditingLevel = World->GetCurrentLevel();
		auto* Authored = World->SpawnActor<ACameraActor>("UnsavedCamera");
		ASSERT_NE(Authored, nullptr);
		const FPlayRequest Request{.SourceLevel = EditingLevel};

		auto Transitions = std::make_shared<int>(0);
		for (auto* Entry : {First, Second, Other})
		{
			Entry->OnLevelShown.AddLambda([Transitions] { ++*Transitions; });
			Entry->OnLevelHidden.AddLambda([Transitions] { ++*Transitions; });
		}
		auto ExpectPreserved = [&] {
			EXPECT_EQ(*Transitions, 0);
			EXPECT_TRUE(Authored->GetCameraComponent()->IsRegistered());
			EXPECT_EQ(World->GetCurrentLevel(), EditingLevel);
			EXPECT_FALSE(First->IsLevelVisible());
			EXPECT_TRUE(Other->IsLevelVisible());
			EXPECT_EQ(Other->GetLoadedLevel(), Neighbor->GetPersistentLevel());
			EXPECT_EQ(Second->GetLoadedLevel(), EditingLevel);
			EXPECT_TRUE(Second->IsLevelVisible());
			EXPECT_EQ(EditingLevel->FindActorByName("UnsavedCamera"), Authored);
			EXPECT_EQ(Authored->GetActorTransform().Translation.x, 40.);
			EXPECT_TRUE(Child->GetPackage()->IsDirty());
			EXPECT_FALSE(World->GetPackage()->IsDirty());
		};
		ASSERT_FALSE(FEditorEngineTestAccess::StartPlaySession(*Host, Request, AActor::StaticClass(), &Error));
		EXPECT_NE(Error.find("GameMode"), std::string::npos) << Error;
		EXPECT_EQ(Host->GetWorld(), World);
		ExpectPreserved();
		// A valid mode with no player start fails after publication.
		ASSERT_FALSE(FEditorEngineTestAccess::StartPlaySession(*Host, Request, AGameMode::StaticClass(), &Error));
		EXPECT_NE(Error.find("player start"), std::string::npos) << Error;
		EXPECT_EQ(Host->GetWorld(), World);
		ExpectPreserved();
		ASSERT_TRUE(FEditorEngineTestAccess::StartPlaySession(*Host, Request, nullptr, &Error)) << Error;
		auto* Play = Host->GetPlayWorld();
		ASSERT_NE(Play, nullptr);
		ASSERT_EQ(Play->GetStreamingLevels().size(), 3u);
		ExpectPreserved();
		EXPECT_FALSE(Host->MakeLevelCurrent(Other, Error));
		EXPECT_FALSE(Host->GetCapabilities().bEditWorld);
		EXPECT_FALSE(Host->CanReplayTransactions());
		auto* Runtime = Play->GetStreamingLevels()[1].Get();
		EXPECT_TRUE(Play->HasBegunPlay());
		EXPECT_EQ(Runtime->GetCurrentState(), DLevelStreaming::ECurrentState::Unloaded);
		const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
		while (!Runtime->IsLevelVisible() && std::chrono::steady_clock::now() < Deadline)
		{
			ProcessAsyncLoading(10, 100);
			Play->UpdateLevelStreaming();
			if (Runtime->GetCurrentState() == DLevelStreaming::ECurrentState::FailedToLoad) break;
			std::this_thread::yield();
		}
		ASSERT_TRUE(Runtime->IsLevelVisible()) << Runtime->GetLastError();
		auto* Instance = Runtime->GetLoadedLevel();
		ASSERT_NE(Instance, EditingLevel);
		auto* PlayCamera = Instance->FindActorByName("UnsavedCamera");
		ASSERT_NE(PlayCamera, nullptr);
		EXPECT_NE(PlayCamera, Authored);
		ASSERT_TRUE(PlayCamera->SetActorLabel("PIE only"));
		ASSERT_NE(Instance->SpawnActor<AActor>("PlayOnly"), nullptr);
		Host->RequestStopPlaySession();
		Host->Tick(0.0f, false);
		EXPECT_EQ(Host->GetWorld(), World);
		ExpectPreserved();
		EXPECT_EQ(EditingLevel->FindActorByName("PlayOnly"), nullptr);
		ASSERT_TRUE(Toolkit->SaveCurrent());
		ASSERT_TRUE(FEditorFileUtils::LoadMap(Target.AssetPath.ToString())) << Diagnostic;
		auto* Reloaded = Host->GetEditorWorld();
		ASSERT_TRUE(Host->MakeLevelCurrent(Reloaded->GetStreamingLevels()[1].Get(), Error)) << Error;
		auto* SavedCamera = Reloaded->GetCurrentLevel()->FindActorByName("UnsavedCamera");
		ASSERT_NE(SavedCamera, nullptr);
		EXPECT_EQ(SavedCamera->GetActorLabel(), "UnsavedCamera");
		EXPECT_EQ(Reloaded->GetCurrentLevel()->FindActorByName("PlayOnly"), nullptr);
	}

	TEST_F(FLevelMapLifecycleTests, GameModePickerEditsOnlyTheRootWhileEditingAChild)
	{
		FPackagePath ChildPath;
		ASSERT_TRUE(FPackagePath::TryCreate("/LevelDiskReload/GameModeChild", ChildPath));
		DWorld* Child = nullptr;
		ASSERT_TRUE(CreatePackageLeafAssetForTesting(ChildPath, Child));
		ASSERT_TRUE(SavePackage(Child->GetPackage()));
		auto* Entry = NewObject<DLevelStreaming>(World, "Room");
		EXPECT_TRUE(Entry->SetWorldAsset(TSoftObjectPtr<DWorld>(Child)));
		ASSERT_TRUE(World->AddStreamingLevel(Entry));
		ASSERT_TRUE(SavePackage(World->GetPackage()));
		std::string Error;
		ASSERT_TRUE(Host->MakeLevelCurrent(Entry, Error)) << Error;

		auto& Editor = static_cast<LevelEditor::FLevelEditorToolkit&>(*Toolkit);
		EXPECT_FALSE(Editor.SetRootGameMode(AActor::StaticClass()));
		ASSERT_TRUE(Editor.SetRootGameMode(nullptr));
		EXPECT_FALSE(World->GetPackage()->IsDirty());
		const auto Mode = AGameMode::StaticClass()->GetQualifiedName();
		ASSERT_TRUE(Editor.SetRootGameMode(AGameMode::StaticClass()));
		EXPECT_EQ(World->DefaultGameMode, Mode);
		EXPECT_TRUE(World->GetPackage()->IsDirty());
		EXPECT_FALSE(Child->GetPackage()->IsDirty());
		EXPECT_TRUE(Child->DefaultGameMode.IsNone());
		ASSERT_TRUE(Toolkit->Undo());
		EXPECT_TRUE(World->DefaultGameMode.IsNone());
		ASSERT_TRUE(Toolkit->Redo());
		EXPECT_EQ(World->DefaultGameMode, Mode);
		EXPECT_EQ(World->GetCurrentLevel(), Child->GetPersistentLevel());
		ASSERT_TRUE(Toolkit->SaveCurrent());
		ASSERT_TRUE(FEditorFileUtils::LoadMap(Target.AssetPath.ToString())) << Diagnostic;
		EXPECT_EQ(Host->GetEditorWorld()->DefaultGameMode, Mode);
		ASSERT_TRUE(Editor.SetRootGameMode(nullptr));
		ASSERT_TRUE(Toolkit->SaveCurrent());
		ASSERT_TRUE(FEditorFileUtils::LoadMap(Target.AssetPath.ToString())) << Diagnostic;
		EXPECT_TRUE(Host->GetEditorWorld()->DefaultGameMode.IsNone());
	}

	TEST_F(FLevelMapLifecycleTests, PlaySelectsTheSavedRootMapModeThenTheProjectDefault)
	{
		FWorkspaceProjectTestScope Project;
		const auto SettingsPath = std::filesystem::path(GetCurrentProject()->ProjectDir) / "Configs" / "Project.yaml";
		std::string Error;
		auto SetProjectMode = [&](std::string_view ClassName) {
			std::ofstream Settings(SettingsPath);
			Settings << "Game:\n  NativeModule: Engine\n  GameModeClass: " << ClassName << "\n";
			Settings.close();
			return Settings.good() && ReloadProjectConfig(Error);
		};
		ASSERT_TRUE(SetProjectMode("Missing::ProjectMode")) << Error;
		World->DefaultGameMode = AGameMode::StaticClass()->GetQualifiedName();
		ASSERT_NE(Level->SpawnActor<APlayerStart>("Start"), nullptr);
		ASSERT_TRUE(SavePackage(World->GetPackage()));
		FPackagePath InheritedPath;
		ASSERT_TRUE(FPackagePath::TryCreate("/LevelDiskReload/Inherited", InheritedPath));
		DWorld* Inherited = nullptr;
		ASSERT_TRUE(CreatePackageLeafAssetForTesting(InheritedPath, Inherited));
		ASSERT_NE(Inherited->GetPersistentLevel()->SpawnActor<APlayerStart>("Start"), nullptr);
		ASSERT_TRUE(SavePackage(Inherited->GetPackage()));
		const auto OtherMap = Inherited->GetObjectPath();
		ASSERT_TRUE(FEditorFileUtils::LoadMap(OtherMap)) << Diagnostic;
		ASSERT_TRUE(FEditorFileUtils::LoadMap(Target.AssetPath.ToString())) << Diagnostic;
		auto* Root = Host->GetEditorWorld()->GetPersistentLevel();
		ASSERT_TRUE(Host->StartPlaySession(Root, &Error)) << Error;
		ASSERT_NE(Host->GetPlayWorld()->GetGameMode(), nullptr);
		EXPECT_EQ(Host->GetPlayWorld()->GetGameMode()->GetClass(), AGameMode::StaticClass());
		Host->RequestStopPlaySession();
		Host->Tick(0.0f, false);
		ASSERT_TRUE(Host->StartPlaySession({.SourceLevel = Root, .GameMode = nullptr}, &Error)) << Error;
		EXPECT_EQ(Host->GetPlayWorld()->GetGameMode(), nullptr);
		Host->RequestStopPlaySession();
		Host->Tick(0.0f, false);
		ASSERT_TRUE(FEditorFileUtils::LoadMap(OtherMap)) << Diagnostic;
		Root = Host->GetEditorWorld()->GetPersistentLevel();
		ASSERT_FALSE(Host->StartPlaySession(Root, &Error));
		EXPECT_NE(Error.find("Missing::ProjectMode"), std::string::npos) << Error;
		ASSERT_TRUE(SetProjectMode("Durin::AGameMode")) << Error;
		ASSERT_TRUE(Host->StartPlaySession(Root, &Error)) << Error;
		ASSERT_NE(Host->GetPlayWorld()->GetGameMode(), nullptr);
		EXPECT_EQ(Host->GetPlayWorld()->GetGameMode()->GetClass(), AGameMode::StaticClass());
		Host->RequestStopPlaySession();
		Host->Tick(0.0f, false);
	}

	TEST_F(FLevelMapLifecycleTests, DiscardRejectsDirtyDestinationEvenBeforeFirstInitialization)
	{
		FPackagePath Path;
		ASSERT_TRUE(FPackagePath::TryCreate("/LevelDiskReload/Dirty", Path));
		DWorld* Destination = nullptr;
		ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Destination));
		ASSERT_TRUE(SavePackage(Destination->GetPackage()));
		const TWeakObjectPtr<DWorld> Before(Destination);
		ASSERT_NE(Destination->GetPersistentLevel()->SpawnActor<AActor>("Unsaved"), nullptr);
		Destination->GetPackage()->MarkDirty();
		ASSERT_FALSE(Destination->HasEverBeenInitialized());
		ASSERT_TRUE(FEditorFileUtils::LoadMap(Destination->GetObjectPath()));
		EXPECT_FALSE(Before.IsValid());
		EXPECT_EQ(Host->GetEditorWorld()->GetPersistentLevel()->FindActorByName("Unsaved"), nullptr);
	}

	TEST_F(FLevelMapLifecycleTests, ChangedDiskImageInvalidatesCleanResidentMap)
	{
		FPackagePath Path;
		ASSERT_TRUE(FPackagePath::TryCreate("/LevelDiskReload/Changed", Path));
		DWorld* Destination = nullptr;
		ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Destination));
		ASSERT_TRUE(SavePackage(Destination->GetPackage()));
		const auto File = Root / "Changed.dmap";
		const auto Backup = Root / "original.tmp";
		std::filesystem::copy_file(File, Backup);
		ASSERT_NE(Destination->GetPersistentLevel()->SpawnActor<AActor>("Later"), nullptr);
		Destination->GetPackage()->MarkDirty();
		ASSERT_TRUE(SavePackage(Destination->GetPackage()));
		std::filesystem::copy_file(Backup, File, std::filesystem::copy_options::overwrite_existing);
		const TWeakObjectPtr<DWorld> Before(Destination);
		ASSERT_TRUE(FEditorFileUtils::LoadMap(Destination->GetObjectPath()));
		EXPECT_FALSE(Before.IsValid());
		EXPECT_EQ(Host->GetEditorWorld()->GetPersistentLevel()->FindActorByName("Later"), nullptr);
	}

	TEST_F(FLevelMapLifecycleTests, SwitchingMapsSavesOrDiscardsAfterConfirmation)
	{
		// Switching away also discards the old map's resident graph, so returning reads disk.
		FPackagePath OtherPackagePath;
		ASSERT_TRUE(FPackagePath::TryCreate("/LevelDiskReload/Other", OtherPackagePath));
		DWorld* Other = nullptr;
		ASSERT_TRUE(CreatePackageLeafAssetForTesting(OtherPackagePath, Other));
		ASSERT_NE(Other->GetPersistentLevel()->SpawnActor<AActor>("OtherActor"), nullptr);
		ASSERT_TRUE(SavePackage(Other->GetPackage()));
		FSoftObjectPath OtherPath;
		ASSERT_TRUE(FSoftObjectPath::TryCreate(Other->GetObjectPath(), OtherPath));
		const TWeakObjectPtr<DLevel> Departing(Host->GetEditorWorld()->GetCurrentLevel());
		ASSERT_TRUE(Departing.Get()->FindActorByName("SavedActor")->SetActorLabel("Discard on switch"));
		Departing.Get()->GetPackage()->MarkDirty();
		const FAssetOpenTarget OtherTarget{OtherPath, Target.AssetClassName};
		const TWeakObjectPtr<DWorld> Prepared(Other);
		ASSERT_FALSE(Other->HasEverBeenInitialized());
		const auto OtherTargets = Definition->PrepareToActivateAssets({.AssetEditors = Editors, .Assets = {OtherTarget}});
		auto& LevelToolkit = static_cast<LevelEditor::FLevelEditorToolkit&>(*Toolkit);
		using Decision = LevelEditor::EUnsavedLevelDialogDecision;
		ASSERT_TRUE(Editors->OpenAssets({.AssetEditors = Editors, .Assets = OtherTargets}));
		ASSERT_EQ(Host->GetEditorWorld(), World);
		EXPECT_FALSE(Toolkit->PrepareForExit());
		ASSERT_TRUE(LevelToolkit.ResolveUnsavedLevel(Decision::Cancel));
		EXPECT_TRUE(Toolkit->PrepareForExit());
		ASSERT_EQ(Host->GetEditorWorld(), World);
		const auto PreviousGeneration = Host->GetSceneGeneration();
		ASSERT_TRUE(Host->GetMainSceneViewport());
		const auto PreviousReceipt = Host->GetMainSceneViewport()->GetOutputReceipt();
		ASSERT_TRUE(Editors->OpenAssets({.AssetEditors = Editors, .Assets = OtherTargets}));
		ASSERT_TRUE(LevelToolkit.ResolveUnsavedLevel(Decision::Discard));
		ASSERT_TRUE(FinishOpen());
		EXPECT_GT(Host->GetSceneGeneration(), PreviousGeneration);
		const auto& NewViewport = Host->GetMainSceneViewport();
		ASSERT_TRUE(NewViewport);
		EXPECT_EQ(NewViewport->GetSceneGeneration(), Host->GetSceneGeneration());
		EXPECT_NE(NewViewport->GetOutputReceipt(), PreviousReceipt);
		const auto LatePreview = FSceneViewport::CreateOffscreen(nullptr);
		Host->RegisterAuxiliarySceneViewport(LatePreview);
		EXPECT_EQ(LatePreview->GetSceneGeneration(), Host->GetSceneGeneration());
		Host->UnregisterAuxiliarySceneViewport(LatePreview.get());
		EXPECT_EQ(NewViewport->GetOutputReceipt()->GetPresentation().first, 0u);
		EXPECT_TRUE(Diagnostic.empty()) << Diagnostic;
		EXPECT_FALSE(Departing.IsValid());
		ASSERT_EQ(Prepared.Get(), Host->GetEditorWorld());
		EXPECT_TRUE(Prepared.Get()->HasEverBeenInitialized());
		EXPECT_NE(Host->GetEditorWorld()->GetCurrentLevel()->FindActorByName("OtherActor"), nullptr);
		ASSERT_TRUE(Editors->OpenAssets({.AssetEditors = Editors, .Assets = Targets}));
		ASSERT_TRUE(FinishOpen());
		EXPECT_TRUE(Diagnostic.empty()) << Diagnostic;
		ASSERT_NE(Host->GetEditorWorld()->GetCurrentLevel()->FindActorByName("SavedActor"), nullptr);
		EXPECT_EQ(Host->GetEditorWorld()->GetCurrentLevel()->FindActorByName("SavedActor")->GetActorLabel(), "On disk");
		auto* Current = Host->GetEditorWorld()->GetCurrentLevel();
		ASSERT_TRUE(Current->FindActorByName("SavedActor")->SetActorLabel("Saved on switch"));
		Current->GetPackage()->MarkDirty();
		ASSERT_TRUE(Editors->OpenAssets({.AssetEditors = Editors, .Assets = OtherTargets}));
		ASSERT_TRUE(LevelToolkit.ResolveUnsavedLevel(Decision::Save));
		ASSERT_TRUE(FinishOpen());
		ASSERT_TRUE(Editors->OpenAssets({.AssetEditors = Editors, .Assets = Targets}));
		ASSERT_TRUE(FinishOpen());
		EXPECT_EQ(Host->GetEditorWorld()->GetCurrentLevel()->FindActorByName("SavedActor")->GetActorLabel(), "Saved on switch");
		EXPECT_EQ(Prompts, 0);
	}

	TEST_F(FLevelMapLifecycleTests, MapOpenConfirmsNewlyDirtyResidentMapsBeforeCollectingThem)
	{
		FPackagePath DestinationPath;
		ASSERT_TRUE(FPackagePath::TryCreate("/LevelDiskReload/Destination", DestinationPath));
		DWorld* Destination = nullptr;
		ASSERT_TRUE(CreatePackageLeafAssetForTesting(DestinationPath, Destination));
		ASSERT_TRUE(SavePackage(Destination->GetPackage()));
		FSoftObjectPath DestinationObjectPath;
		ASSERT_TRUE(FSoftObjectPath::TryCreate(Destination->GetObjectPath(), DestinationObjectPath));

		FPackagePath BackgroundPath;
		ASSERT_TRUE(FPackagePath::TryCreate("/LevelDiskReload/Background", BackgroundPath));
		DWorld* Background = nullptr;
		ASSERT_TRUE(CreatePackageLeafAssetForTesting(BackgroundPath, Background));
		auto* BackgroundActor = Background->GetPersistentLevel()->SpawnActor<AActor>("BackgroundActor");
		ASSERT_NE(BackgroundActor, nullptr);
		ASSERT_TRUE(SavePackage(Background->GetPackage()));
		const TWeakObjectPtr<DWorld> BackgroundBeforeLoad(Background);

		FPackagePath DraftPath;
		ASSERT_TRUE(FPackagePath::TryCreate("/LevelDiskReload/Draft", DraftPath));
		DWorld* Draft = nullptr;
		ASSERT_TRUE(CreatePackageLeafAssetForTesting(DraftPath, Draft));
		// Model a draft kept resident by the editor across normal garbage collection.
		Draft->SetFlags(EObjectFlags::Standalone);
		Draft->GetPackage()->MarkDirty();
		const TWeakObjectPtr<DWorld> UnsavedDraft(Draft);

		EXPECT_TRUE(Host->GetOtherDirtyMapPackagesForLoad().empty());
		const FAssetOpenTarget DestinationTarget{DestinationObjectPath, Target.AssetClassName};
		ASSERT_TRUE(Editors->OpenAssets({.AssetEditors = Editors, .Assets = {DestinationTarget}}));
		ASSERT_EQ(Host->GetEditorWorld(), World);
		ASSERT_TRUE(BackgroundActor->SetActorLabel("Saved from confirmation"));
		Background->GetPackage()->MarkDirty();
		const auto DirtyMaps = Host->GetOtherDirtyMapPackagesForLoad();
		ASSERT_EQ(DirtyMaps.size(), 1u);
		EXPECT_EQ(DirtyMaps.front().Get(), Background->GetPackage());

		auto& LevelToolkit = static_cast<LevelEditor::FLevelEditorToolkit&>(*Toolkit);
		using Decision = LevelEditor::EUnsavedLevelDialogDecision;
		EXPECT_FALSE(LevelToolkit.ResolveUnsavedLevel(Decision::Discard));
		ASSERT_EQ(Host->GetEditorWorld(), World);
		ASSERT_TRUE(LevelToolkit.ResolveUnsavedLevel(Decision::Save));
		ASSERT_TRUE(FinishOpen());
		EXPECT_EQ(CurrentResource(), DestinationObjectPath.ToString());
		EXPECT_FALSE(BackgroundBeforeLoad.IsValid());
		ASSERT_TRUE(UnsavedDraft.IsValid());
		MarkObjectHierarchyAsGarbage(UnsavedDraft.Get()->GetPackage());

		ASSERT_TRUE(FEditorFileUtils::LoadMap(BackgroundPath.ToString())) << Diagnostic;
		const auto* ReloadedActor = Host->GetEditorWorld()->GetCurrentLevel()->FindActorByName("BackgroundActor");
		ASSERT_NE(ReloadedActor, nullptr);
		EXPECT_EQ(ReloadedActor->GetActorLabel(), "Saved from confirmation");
	}

	TEST_F(FLevelMapLifecycleTests, AssetOpenFollowsMapRedirectAndRejectsWrongWorldName)
	{
		FPackagePath OtherPath;
		ASSERT_TRUE(FPackagePath::TryCreate("/LevelDiskReload/Other", OtherPath));
		DWorld* Other = nullptr;
		ASSERT_TRUE(CreatePackageLeafAssetForTesting(OtherPath, Other));
		ASSERT_TRUE(SavePackage(Other->GetPackage()));
		const auto OtherObjectPath = Other->GetObjectPath();
		FPackagePath AliasPath;
		ASSERT_TRUE(FPackagePath::TryCreate("/LevelDiskReload/OldOther", AliasPath));
		DAssetRedirector* Redirector = nullptr;
		const auto Created = Testing::CreateAssetRedirectorForTests(AliasPath, OtherPath, Redirector);
		ASSERT_TRUE(Created) << Created.error().ToString();
		ASSERT_TRUE(SavePackage(Redirector->GetPackage()));
		FSoftObjectPath WrongWorld;
		ASSERT_TRUE(FSoftObjectPath::TryCreate("/LevelDiskReload/Other.MissingWorld", WrongWorld));
		const FAssetOpenTarget InvalidTarget{WrongWorld, Target.AssetClassName};
		EXPECT_FALSE(Editors->OpenAssets({.AssetEditors = Editors, .Assets = {InvalidTarget}}));
		EXPECT_NE(Diagnostic.find("The level asset could not be resolved."), std::string::npos);
		Diagnostic.clear();
		EXPECT_EQ(Host->GetEditorWorld(), World);
		EXPECT_TRUE(Toolkit->PrepareForExit());
		EXPECT_EQ(Actor->GetActorLabel(), "Unsaved edit");

		FSoftObjectPath AliasObjectPath;
		ASSERT_TRUE(FSoftObjectPath::TryCreate(Redirector->GetObjectPath(), AliasObjectPath));
		const FAssetOpenTarget AliasTarget{AliasObjectPath, Target.AssetClassName};
		const auto AliasTargets = Definition->PrepareToActivateAssets({.AssetEditors = Editors, .Assets = {AliasTarget}});
		ASSERT_EQ(AliasTargets.size(), 1u);
		EXPECT_EQ(AliasTargets.front().AssetPath, AliasObjectPath);
		ASSERT_TRUE(Editors->OpenAssets({.AssetEditors = Editors, .Assets = AliasTargets}));
		ASSERT_EQ(Host->GetEditorWorld(), World);
		auto& LevelToolkit = static_cast<LevelEditor::FLevelEditorToolkit&>(*Toolkit);
		ASSERT_TRUE(LevelToolkit.ResolveUnsavedLevel(LevelEditor::EUnsavedLevelDialogDecision::Discard));
		ASSERT_TRUE(FinishOpen());
		EXPECT_EQ(CurrentResource(), OtherObjectPath);
		EXPECT_FALSE(OriginalWorld.IsValid());
		EXPECT_TRUE(Diagnostic.empty()) << Diagnostic;
	}

	TEST_F(FLevelMapLifecycleTests, MissingFileAfterTeardownRecoversAndCanOpenAgain)
	{
		// Disappear the validated file at teardown: exercise the real disk loader failure.
		const auto MapFile = Root / "Map.dmap";
		const auto HeldFile = Root / "Map.dmap.held";
		ASSERT_TRUE(std::filesystem::exists(MapFile));
		const auto FailureHandle = Host->MapChanged.AddLambda([&](DWorld*, EMapChangeType Type) {
			if (Type == EMapChangeType::TearDownWorld) std::filesystem::rename(MapFile, HeldFile);
		});
		ASSERT_FALSE(FEditorFileUtils::LoadMap(Target.AssetPath.ToString()));
		Host->MapChanged.Remove(FailureHandle);
		if (std::filesystem::exists(HeldFile)) std::filesystem::rename(HeldFile, MapFile);
		EXPECT_FALSE(Diagnostic.empty());
		ASSERT_NE(Host->GetEditorWorld(), nullptr);
		ASSERT_NE(Host->GetEditorWorld()->GetCurrentLevel(), nullptr);
		EXPECT_EQ(Host->GetPackage(), Host->GetEditorWorld()->GetCurrentLevel()->GetPackage());
		EXPECT_TRUE(CurrentResource().empty());
		// Recovery is a usable state: another open can succeed after the file returns.
		Diagnostic.clear();
		ASSERT_TRUE(FEditorFileUtils::LoadMap(Target.AssetPath.ToString()));
		EXPECT_TRUE(Diagnostic.empty()) << Diagnostic;


	}

	TEST_F(FLevelMapLifecycleTests, SynchronousMapChangesRejectReentry)
	{
		int Notifications = 0;
		const auto Handle = Host->MapChanged.AddLambda([&](DWorld*, EMapChangeType) {
			++Notifications;
			EXPECT_FALSE(Host->GetCapabilities().bRunTools);
			EXPECT_FALSE(Host->GetCapabilities().bEditWorld);
			EXPECT_EQ(Host->NewMap(), nullptr);
			EXPECT_FALSE(FEditorFileUtils::LoadMap(Target.AssetPath.ToString()));
		});
		EXPECT_TRUE(FEditorFileUtils::LoadMap(Target.AssetPath.ToString()));
		EXPECT_EQ(Notifications, 2);
		EXPECT_NE(Host->NewMap(), nullptr);
		EXPECT_EQ(Notifications, 4);
		Host->MapChanged.Remove(Handle);
		EXPECT_TRUE(Host->GetCapabilities().bRunTools);
	}

	TEST_F(FLevelMapLifecycleTests, ToolkitDeactivationPreservesModesButMapLoadDeactivatesThem)
	{
		auto* Levels = Host->GetEditorSubsystem<DLevelEditorSubsystem>();
		auto* Modes = &GLevelEditorModeTools(*Host);
		TStrongObjectPtr<DEditorEngine> OtherHost(NewObject<DEditorEngine>());
		EXPECT_NE(&GLevelEditorModeTools(*OtherHost), Modes);
		EXPECT_EQ(GLevelEditorModeTools(*OtherHost).GetActiveMode(), nullptr);
		ASSERT_EQ(Modes->GetActiveModeId(), "Select");
		const auto Toolkit = Module->GetOrCreateLevelEditor(*Editors)->GetToolkit();
		ASSERT_TRUE(Toolkit->RequestDeactivate());
		EXPECT_EQ(Modes->GetActiveModeId(), "Select");
		EXPECT_EQ(Host->GetEditorWorld(), World);
		ASSERT_TRUE(Levels->LoadLevel(Target.AssetPath.ToString()));
		EXPECT_TRUE(Modes->GetActiveModeId().empty());
		EXPECT_EQ(Modes->GetActiveMode(), nullptr);
		EXPECT_FALSE(PreviousLevel.IsValid());
	}

	TEST_F(FLevelMapLifecycleTests, ClosingDirtyWindowPreservesMapAndCanReopen)
	{
		const auto Editor = Module->FindLevelEditor(*Editors);
		ASSERT_TRUE(Editor);
		auto* Selection = Editor->GetMutableSelectionSet();
		ASSERT_NE(Selection, nullptr);
		ASSERT_EQ(Selection, Editor->GetSelectionSet());
		Selection->SelectActor(Actor);
		Selection->SelectComponent(Component);
		EXPECT_EQ(Editor->GetSelectionSet()->GetSelectedComponent(), Component);
		EXPECT_TRUE(Toolkit->CloseWindow(EAssetEditorCloseReason::AssetEditorHostClosed));
		EXPECT_TRUE(Toolkit->IsClosed());
		EXPECT_EQ(Editor->GetSelectionSet(), nullptr);
		EXPECT_EQ(Editor->GetMutableSelectionSet(), nullptr);
		EXPECT_EQ(Editor->GetElementSelection(), nullptr);
		EXPECT_EQ(Editor->GetLevel(), nullptr);
		EXPECT_TRUE(Editor->IsReadOnly());
		EXPECT_FALSE(Module->FindLevelEditor(*Editors));
		EXPECT_TRUE(Toolkit->GetEditingObjects().empty());
		EXPECT_EQ(Host->GetEditorWorld(), World);
		EXPECT_EQ(World->GetCurrentLevel(), Level);
		EXPECT_EQ(Actor->GetActorLabel(), "Unsaved edit");
		EXPECT_TRUE(Level->GetPackage()->IsDirty());
		auto* Reopened = Module->GetOrCreateLevelEditor(*Editors);
		ASSERT_NE(nullptr, Reopened);
		Toolkit = Reopened->GetToolkit();
		EXPECT_EQ(CurrentResource(), Target.AssetPath.ToString());
		EXPECT_EQ(Toolkit->GetEditingObjects(), (std::vector<DObject*>{World}));
		EXPECT_TRUE(Level->GetPackage()->IsDirty());
	}

	TEST_F(FLevelMapLifecycleTests, SelectModeUsesTheOpenEditorsSplineSelectionAndGizmoTargets)
	{
		using namespace Durin::LevelEditor;
		auto Editor = Module->FindLevelEditor(*Editors);
		ASSERT_TRUE(Editor);
		ASSERT_EQ(Editor->GetLevel(), Level);
		ASSERT_FALSE(Editor->IsReadOnly());
		auto* Spline = Cast<DSplineComponent>(Actor->AddInstanceComponent(DSplineComponent::StaticClass(), "ModeSpline"));
		ASSERT_NE(Spline, nullptr);
		auto* Selection = Editor->GetMutableSelectionSet();
		ASSERT_NE(Selection, nullptr);
		Selection->SelectActor(Actor);
		Selection->SelectComponent(Spline);
		auto& Modes = GLevelEditorModeTools(*Host);
		ASSERT_FALSE(Editor->ActivateViewportEditMode("Spline"));
		ASSERT_TRUE(Modes.Activate("Select", *Editor));
		auto* Elements = Editor->GetMutableElementSelection();
		ASSERT_NE(Elements, nullptr);
		Elements->Select(Spline, {EEditorSubElementKind::Point, 0});
		EXPECT_EQ(Modes.GetActiveMode()->GetGizmoTargets(*Editor).Targets.size(), 1u);
		EXPECT_EQ(Modes.GetActiveModeId(), "Select");
	}

	TEST_F(FLevelMapLifecycleTests, CloseLevelCancellationKeepsTheWorldAndDiscardKeepsTheWindow)
	{
		auto& LevelToolkit = static_cast<LevelEditor::FLevelEditorToolkit&>(*Toolkit);
		using Decision = LevelEditor::EUnsavedLevelDialogDecision;
		ASSERT_EQ(LevelToolkit.RequestCloseLevel(), EAssetCommandResult::Handled);
		EXPECT_EQ(LevelToolkit.RequestCloseLevel(), EAssetCommandResult::Unhandled);
		ASSERT_TRUE(LevelToolkit.ResolveUnsavedLevel(Decision::Cancel));
		EXPECT_EQ(Level, Host->GetEditorWorld()->GetCurrentLevel());
		EXPECT_EQ(Toolkit->GetEditingObjects(), std::vector<DObject*>{World});
		ASSERT_EQ(LevelToolkit.RequestCloseLevel(), EAssetCommandResult::Handled);
		ASSERT_TRUE(LevelToolkit.ResolveUnsavedLevel(Decision::Discard));
		EXPECT_FALSE(OriginalWorld.IsValid());
		EXPECT_EQ(nullptr, Host->GetEditorWorld());
		EXPECT_TRUE(Toolkit->IsEditorOpen());
		EXPECT_EQ(LevelToolkit.RequestCloseLevel(), EAssetCommandResult::Unhandled);
		EXPECT_TRUE(Toolkit->GetEditingObjects().empty());
		EXPECT_FALSE(Toolkit->CanSaveCurrent());
		EXPECT_EQ("Level Editor", Toolkit->GetEditorDisplayName());
		ASSERT_TRUE(Toolkit->CloseWindow(EAssetEditorCloseReason::AssetEditorHostClosed));
		auto* Reopened = Module->GetOrCreateLevelEditor(*Editors);
		ASSERT_NE(nullptr, Reopened);
		Toolkit = Reopened->GetToolkit();
		EXPECT_TRUE(Toolkit->IsEditorOpen());
		EXPECT_EQ(Toolkit, Editors->GetActiveAssetToolkit());
		EXPECT_EQ("Level Editor", Toolkit->GetEditorDisplayName());
		ASSERT_NE(nullptr, Host->NewMap());
		EXPECT_EQ("Untitled", Toolkit->GetEditorDisplayName());
		EXPECT_TRUE(Toolkit->GetEditingObjects().empty());
	}

	TEST_F(FLevelMapLifecycleTests, CleanCloseIsHandledEvenWhenTeardownFails)
	{
		auto& LevelToolkit = static_cast<LevelEditor::FLevelEditorToolkit&>(*Toolkit);
		Level->GetPackage()->ClearDirty();
		Host->OnPrepareMapTeardown.BindLambda([](std::string& Error) {
			Error = "Close vetoed by the level view.";
			return false;
		});
		EXPECT_EQ(LevelToolkit.RequestCloseLevel(), EAssetCommandResult::Handled);
		EXPECT_EQ(Host->GetEditorWorld(), World);
		EXPECT_EQ(LevelToolkit.GetLastOperationError(), "Close vetoed by the level view.");
		EXPECT_FALSE(LevelToolkit.ResolveUnsavedLevel(LevelEditor::EUnsavedLevelDialogDecision::Discard));
	}

	TEST_F(FLevelMapLifecycleTests, SaveAsPublishesOnlyTheSavedLevelAndKeepsItsWindow)
	{
		auto& LevelToolkit = static_cast<LevelEditor::FLevelEditorToolkit&>(*Toolkit);
		const std::string Window(Toolkit->GetWindowId());
		FPackagePath SavedPath;
		ASSERT_TRUE(FPackagePath::TryCreate("/LevelDiskReload/SavedAs", SavedPath));
		EXPECT_FALSE(LevelToolkit.SubmitSavePath(SavedPath));
		EXPECT_FALSE(std::filesystem::exists(Root / "SavedAs.dmap"));
		ASSERT_EQ(LevelToolkit.RequestSaveAs(), EAssetCommandResult::Handled);
		EXPECT_EQ(LevelToolkit.RequestSaveAs(), EAssetCommandResult::Unhandled);
		EXPECT_FALSE(LevelToolkit.SubmitSavePath(Target.AssetPath.GetPackagePath()));
		EXPECT_EQ(Level, Host->GetEditorWorld()->GetCurrentLevel());
		EXPECT_EQ(Toolkit->GetEditingObjects(), std::vector<DObject*>{World});
		ASSERT_TRUE(LevelToolkit.SubmitSavePath(SavedPath));
		auto* Saved = Host->GetEditorWorld()->GetCurrentLevel();
		ASSERT_NE(Level, Saved);
		ASSERT_NE(nullptr, Saved);
		EXPECT_EQ(SavedPath, Saved->GetPackage()->GetPackagePathIdentity());
		EXPECT_EQ(Toolkit->GetEditingObjects(), std::vector<DObject*>{Saved->GetWorld()});
		EXPECT_EQ(Toolkit->GetEditorInstance(), Editors->FindEditorForAsset(Saved->GetWorld(), false));
		EXPECT_EQ(nullptr, Editors->FindEditorForAsset(Level, false));
		EXPECT_EQ(Window, Toolkit->GetWindowId());
		EXPECT_FALSE(Saved->GetPackage()->IsDirty());
		const auto* SavedActor = Saved->FindActorByName("SavedActor");
		ASSERT_NE(nullptr, SavedActor);
		EXPECT_EQ("Unsaved edit", SavedActor->GetActorLabel());

		auto* Map = Saved->GetWorld();
		EXPECT_EQ(LevelToolkit.RenameCurrentLevel("Invalid/Name"), "Level name cannot contain path separators.");
		EXPECT_NE(LevelToolkit.RenameCurrentLevel("Map").find("The rename destination package is occupied."), std::string::npos);
		EXPECT_EQ(CurrentResource(), "/LevelDiskReload/SavedAs.SavedAs");
		const auto RenameError = LevelToolkit.RenameCurrentLevel("RenamedMap");
		ASSERT_TRUE(RenameError.empty()) << RenameError;
		EXPECT_EQ(Map->GetPersistentLevel(), Saved);
		EXPECT_EQ(Saved->FindActorByName("SavedActor"), SavedActor);
		EXPECT_EQ(CurrentResource(), "/LevelDiskReload/RenamedMap.RenamedMap");
	}

	TEST_F(FLevelMapLifecycleTests, SaveAsResetsBothHistoryBranchesOnlyWhenAdoptingTheNewWorld)
	{
		auto* History = Host->GetTransactor();
		ASSERT_NE(History, nullptr);
		Actor->SetFlags(EObjectFlags::Transactional);
		ASSERT_GE(Host->BeginTransaction("Edit map actor"), 0);
		ASSERT_TRUE(Actor->Modify());
		ASSERT_TRUE(Actor->SetActorLabel("Recorded edit"));
		Host->EndTransaction();

		TStrongObjectPtr<DObject> Other(NewObject<DObject>());
		const auto OriginalName = Other->GetFName();
		Other->SetFlags(EObjectFlags::Transactional);
		ASSERT_GE(Host->BeginTransaction("Edit outside map"), 0);
		ASSERT_TRUE(Other->Modify());
		ASSERT_TRUE(Other->Rename("NonMapEdit"));
		Host->EndTransaction();
		ASSERT_TRUE(History->Undo());

		auto CheckBranches = [&] {
			ASSERT_EQ(Host->GetEditorWorld(), World);
			ASSERT_TRUE(History->Undo());
			EXPECT_EQ(Actor->GetActorLabel(), "Unsaved edit");
			ASSERT_TRUE(History->Redo());
			EXPECT_EQ(Actor->GetActorLabel(), "Recorded edit");
			ASSERT_TRUE(History->Redo());
			EXPECT_EQ(Other->GetFName(), FName("NonMapEdit"));
			ASSERT_TRUE(History->Undo());
			EXPECT_EQ(Other->GetFName(), OriginalName);
		};
		ASSERT_TRUE(Toolkit->SaveCurrent());
		CheckBranches();
		ASSERT_TRUE(Toolkit->CloseWindow(EAssetEditorCloseReason::AssetEditorHostClosed));
		CheckBranches();

		std::string Error;
		EXPECT_FALSE(Host->SaveMapAs(Target.AssetPath.GetPackagePath(), Error));
		CheckBranches();
		FPackagePath VetoedPath;
		ASSERT_TRUE(FPackagePath::TryCreate("/LevelDiskReload/VetoedSaveAs", VetoedPath));
		Host->OnPrepareMapTeardown.BindLambda([](std::string& Error) {
			Error = "Cancel world switch";
			return false;
		});
		const auto Releases = Renderer.Releases;
		auto* ActiveScene = Host->GetMainScene();
		const bool Switched = Host->SaveMapAs(VetoedPath, Error);
		EXPECT_EQ(Renderer.Releases, Releases + 1);
		EXPECT_EQ(Host->GetMainScene(), ActiveScene);
		Host->OnPrepareMapTeardown.Unbind();
		EXPECT_FALSE(Switched);
		EXPECT_EQ(Error, "Cancel world switch");
		EXPECT_TRUE(std::filesystem::exists(Root / "VetoedSaveAs.dmap"));
		CheckBranches();

		FPackagePath SavedPath;
		ASSERT_TRUE(FPackagePath::TryCreate("/LevelDiskReload/CommittedSaveAs", SavedPath));
		int Resets = 0;
		const auto Listener = History->OnUndoBufferChanged().AddLambda([&] {
			++Resets;
			EXPECT_EQ(Host->GetEditorWorld(), World);
			EXPECT_FALSE(History->CanUndo());
			EXPECT_FALSE(History->CanRedo());
		});
		const bool Saved = Host->SaveMapAs(SavedPath, Error);
		History->OnUndoBufferChanged().Remove(Listener);
		ASSERT_TRUE(Saved) << Error;
		EXPECT_EQ(Resets, 1);
		EXPECT_NE(Host->GetEditorWorld(), World);
		EXPECT_FALSE(History->Undo());
		EXPECT_FALSE(History->Redo());
	}

	TEST_F(FLevelMapLifecycleTests, SaveAsPromotesAnUntitledLevelToAnAsset)
	{
		auto* NewWorld = Host->NewMap();
		ASSERT_NE(nullptr, NewWorld);
		auto* Draft = NewWorld->GetCurrentLevel();
		ASSERT_NE(nullptr, Draft);
		ASSERT_NE(nullptr, Draft->SpawnActor<AActor>("TransientActor"));
		EXPECT_EQ("Untitled", Toolkit->GetEditorDisplayName());
		EXPECT_FALSE(Toolkit->GetUnsavedChanges().empty());
		FPackagePath Path;
		ASSERT_TRUE(FPackagePath::TryCreate("/LevelDiskReload/FirstSave", Path));
		auto& LevelToolkit = static_cast<LevelEditor::FLevelEditorToolkit&>(*Toolkit);
		EXPECT_EQ(LevelToolkit.RenameCurrentLevel("Draft"), "Transient levels cannot be renamed as assets.");
		ASSERT_EQ(LevelToolkit.RequestSaveAs(), EAssetCommandResult::Handled);
		ASSERT_TRUE(LevelToolkit.SubmitSavePath(Path));
		auto* Saved = Host->GetEditorWorld()->GetCurrentLevel();
		ASSERT_NE(nullptr, Saved);
		EXPECT_FALSE(Saved->HasAnyObjectFlags(EObjectFlags::Transient));
		EXPECT_EQ("FirstSave", Toolkit->GetEditorDisplayName());
		EXPECT_EQ(Toolkit->GetEditingObjects(), std::vector<DObject*>{Saved->GetWorld()});
		EXPECT_NE(nullptr, Saved->FindActorByName("TransientActor"));
		EXPECT_TRUE(Toolkit->GetUnsavedChanges().empty());
	}

	TEST_F(FLevelMapLifecycleTests, SaveAllRetriesTheFailedMapAndRejectsNestedPrompts)
	{
		using Files = FEditorFileUtils;
		FPackagePath Path;
		ASSERT_TRUE(FPackagePath::TryCreate("/LevelDiskReload/NextMap", Path));
		DWorld* Next = nullptr;
		ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Next));
		auto* First = Level->GetPackage();
		auto* Second = Next->GetPackage();
		Second->MarkDirty();
		const std::array Packages{First, Second, First};
		auto Lock = FPackageFileAccess::TryReadPackage(Root / "NextMap.dmap");
		ASSERT_TRUE(Lock);
		int Retries = 0;
		Files::SetSavePrompt([&](auto Selection, const auto&) {
			EXPECT_EQ(Selection.size(), 2u);
			EXPECT_EQ(Files::PromptForCheckoutAndSave(Packages, {.bPromptToSave = true}), Files::PR_Cancelled);
			return Files::PR_Success;
		}, [&](std::string_view Message) {
			EXPECT_NE(Message.find("NextMap"), std::string_view::npos);
			++Retries;
			Lock.reset();
			return Files::ESaveFailureAction::Retry;
		});
		EXPECT_EQ(Files::PromptForCheckoutAndSave(Packages, {.bPromptToSave = true}), Files::PR_Success);
		EXPECT_EQ(Retries, 1);
		EXPECT_FALSE(First->IsDirty());
		EXPECT_FALSE(Second->IsDirty());
		EXPECT_TRUE(std::filesystem::exists(Root / "NextMap.dmap"));
		EXPECT_EQ(ErrorReports, 0);
	}

	TEST_F(FLevelMapLifecycleTests, SaveAllCancelsOnDismissalOrLostEditAccess)
	{
		using Files = FEditorFileUtils;
		auto* Package = Level->GetPackage();
		Files::SetSavePrompt([](auto, const auto&) { return Files::PR_Cancelled; });
		EXPECT_FALSE(Files::BeginSaveAll());
		Files::SetSavePrompt([](auto, const auto& Params) {
			EXPECT_FALSE(Params.bCanBeDeclined);
			return Files::PR_Success;
		});
		auto Batch = Files::BeginSaveAll();
		ASSERT_TRUE(Batch);
		Batch->CanContinue = [] { return false; };
		Batch->Finish();
		EXPECT_TRUE(Batch->IsCanceled());
		EXPECT_TRUE(Package->IsDirty());
	}

	TEST_F(FLevelMapLifecycleTests, LevelWorkspaceCommandsUseTheCurrentSession)
	{
		auto& LevelToolkit = static_cast<LevelEditor::FLevelEditorToolkit&>(*Toolkit);
		IRetainedWorkspace& Session = LevelToolkit;
		const auto Actions = Toolkit->GetHistoryCommands().Actions;
		ASSERT_TRUE(Actions);
		for (const auto* Id : {"StartAtCamera", "PlayDetached", "SimulatePhysics"})
		{
			const auto Action = Actions->FindCommand("LevelEditor", Id);
			ASSERT_TRUE(Action);
			const bool Initial = Actions->QueryActionState(Action).bChecked;
			ASSERT_TRUE(Actions->TryExecuteAction(Action));
			EXPECT_NE(Initial, Actions->QueryActionState(Action).bChecked);
			ASSERT_TRUE(Actions->TryExecuteAction(Action));
			EXPECT_EQ(Initial, Actions->QueryActionState(Action).bChecked);
		}
		const auto EditMode = Actions->FindCommand("LevelEditor", "EditMode");
		ASSERT_TRUE(EditMode);
		ASSERT_TRUE(Actions->TryExecuteAction(EditMode));
		ASSERT_TRUE(Session.GetDialog());
		EXPECT_EQ(Session.GetDialog()->Title, "Viewport Editing Mode");
		Session.GetDialog()->bCancelled = true;
		Toolkit->Tick(0.f);
		const auto GameMode = Actions->FindCommand("LevelEditor", "RootGameMode");
		ASSERT_TRUE(GameMode);
		ASSERT_TRUE(Actions->TryExecuteAction(GameMode));
		auto Dialog = Session.GetDialog();
		ASSERT_TRUE(Dialog);
		EXPECT_EQ(Dialog->Title, "Root Map Game Mode");
		EXPECT_FALSE(Actions->CanExecuteAction(GameMode));
		EXPECT_EQ(LevelToolkit.RequestSaveAs(), EAssetCommandResult::Unhandled);
		EXPECT_EQ(LevelToolkit.RequestCloseLevel(), EAssetCommandResult::Unhandled);
		EXPECT_FALSE(Toolkit->PrepareForExit());
		EXPECT_EQ(Session.GetDialog(), Dialog);
		Dialog->bCancelled = true;
		Toolkit->Tick(0.f);
		EXPECT_FALSE(Session.GetDialog());
		EXPECT_TRUE(Actions->CanExecuteAction(GameMode));
		EXPECT_EQ(Host->GetEditorWorld(), World);
	}

	TEST_F(FLevelMapLifecycleTests, ComponentRenameUsesTreeFocusWithoutOpeningAWorkspaceDialog)
	{
		auto* Selection = Module->FindLevelEditor(*Editors)->GetMutableSelectionSet();
		ASSERT_TRUE(Selection);
		Selection->SelectActor(Actor);
		Selection->SelectComponent(Component);
		auto& LevelToolkit = static_cast<LevelEditor::FLevelEditorToolkit&>(*Toolkit);
		IRetainedWorkspace& Session = LevelToolkit;
		FMonaWidgetRoot Surface;
		ASSERT_TRUE(Surface.SetSurface({480, 520}, 1));
		ASSERT_TRUE(Surface.SetContent(Session.PanelContent({LevelEditor::Workspace::RootKey, "Details"})));
		Session.FocusPanel("Details");
		Surface.TickWidgets();
		Surface.Update();
		ASSERT_TRUE(Surface.GetFocus());
		EXPECT_EQ(Surface.GetFocus()->GetName(), FName("Search Details"));
		// F2 belongs to the component tree. Other header controls can precede it.
		const FName Tree("DetailsComponents");
		for (int Step = 0; Step < 16; ++Step)
		{
			ASSERT_TRUE(Surface.Dispatch({EMonaInput::KeyDown, {}, EKey::Tab}));
			if (Surface.GetFocus() && Surface.GetFocus()->GetName() == Tree) break;
		}
		ASSERT_TRUE(Surface.GetFocus());
		ASSERT_EQ(Surface.GetFocus()->GetName(), Tree);
		ASSERT_TRUE(Surface.Dispatch({EMonaInput::KeyDown, {}, EKey::F2}));
		Surface.TickWidgets();
		Surface.Update();
		ASSERT_FALSE(Session.GetDialog());
		auto Entry = std::dynamic_pointer_cast<MTextEntry>(Surface.GetFocus());
		ASSERT_TRUE(Entry);
		EXPECT_EQ(Entry->GetDraft(), Component->GetName());
		ASSERT_TRUE(Surface.Dispatch({.Type = EMonaInput::Character, .Codepoint = 'X'}));
		ASSERT_TRUE(Surface.Dispatch({EMonaInput::KeyDown, {}, EKey::Escape}));
		Surface.TickWidgets();
		Surface.Update();
		ASSERT_TRUE(Surface.GetFocus());
		EXPECT_EQ(Surface.GetFocus()->GetName(), Tree);
		EXPECT_EQ(Component->GetName(), "Root");
		EXPECT_FALSE(Session.GetDialog());
		EXPECT_TRUE(Toolkit->PrepareForExit());
		EXPECT_EQ(Host->GetEditorWorld(), World);
	}

	TEST_F(FLevelMapLifecycleTests, RetainedClosePromptsRetrySaveAsAndResumeExactlyOnce)
	{
		Level->GetPackage()->ClearDirty();
		auto* Draft = Host->NewMap();
		ASSERT_TRUE(Draft && Draft->GetCurrentLevel()->SpawnActor<AActor>("DraftActor"));
		auto& LevelToolkit = static_cast<LevelEditor::FLevelEditorToolkit&>(*Toolkit);
		IRetainedWorkspace& Session = LevelToolkit;
		FMonaWidgetRoot Surface;
		ASSERT_TRUE(Surface.SetSurface({680, 360}, 2));
		auto Background = MButton::Create("Workspace", [] {});
		auto Layer = std::make_shared<MModalLayer>();
		auto Overlay = std::make_shared<MOverlay>();
		Overlay->AddChild(Background);
		Overlay->AddChild(Layer, 1);
		ASSERT_TRUE(Surface.SetContent(Overlay));
		Surface.Update();
		auto Present = [&] {
			auto Dialog = Session.GetDialog();
			ASSERT_TRUE(Dialog);
			Layer->Open(Dialog->Content, Dialog->InitialFocus, Background, Background);
			Surface.Update();
			EXPECT_FALSE(Background->IsEnabled());
			EXPECT_EQ(Surface.GetFocus(), Dialog->InitialFocus);
		};
		auto Key = [&](EKey Code) {
			Surface.Dispatch({EMonaInput::KeyDown, {}, Code});
			Surface.Dispatch({EMonaInput::KeyUp, {}, Code});
		};
		ASSERT_EQ(LevelToolkit.RequestCloseLevel(), EAssetCommandResult::Handled);
		ASSERT_NO_FATAL_FAILURE(Present());
		auto Cancel = std::dynamic_pointer_cast<MButton>(Surface.GetFocus());
		ASSERT_TRUE(Cancel);
		EXPECT_EQ(Cancel->GetCaption(), "Cancel");
		Key(EKey::Escape);
		Toolkit->Tick(0.f);
		EXPECT_FALSE(Session.GetDialog());
		EXPECT_EQ(Host->GetEditorWorld(), Draft);
		Layer->Close();
		Surface.Update();
		EXPECT_TRUE(Background->IsEnabled());

		ASSERT_EQ(LevelToolkit.RequestCloseLevel(), EAssetCommandResult::Handled);
		ASSERT_NO_FATAL_FAILURE(Present());
		Key(EKey::Tab);
		auto Save = std::dynamic_pointer_cast<MButton>(Surface.GetFocus());
		ASSERT_TRUE(Save);
		ASSERT_EQ(Save->GetCaption(), "Save");
		Key(EKey::Enter);
		Toolkit->Tick(0.f);
		Layer->Close();
		ASSERT_NO_FATAL_FAILURE(Present());
		auto Field = std::dynamic_pointer_cast<MEditableText>(Surface.GetFocus());
		ASSERT_TRUE(Field);
		auto Submit = [&](std::string_view Path) {
			Field->SetText("");
			Field->RequestFocus();
			for (char C : Path)
				ASSERT_TRUE(Surface.Dispatch({.Type = EMonaInput::Character, .Codepoint = uint32(C)}));
			Key(EKey::Enter);
			Toolkit->Tick(0.f);
			Surface.Update();
		};
		for (const auto& Path : {std::string("bad path"), Target.AssetPath.GetPackagePath().ToString()})
		{
			ASSERT_NO_FATAL_FAILURE(Submit(Path));
			EXPECT_EQ(Host->GetEditorWorld(), Draft);
			ASSERT_TRUE(Session.GetDialog());
			EXPECT_EQ(Session.GetDialog()->InitialFocus, Field);
			EXPECT_EQ(Field->GetText(), Path);
		}
		ASSERT_NO_FATAL_FAILURE(Submit("/LevelDiskReload/NativeSaved"));
		EXPECT_FALSE(Session.GetDialog());
		ASSERT_TRUE(std::filesystem::exists(Root / "NativeSaved.dmap"));
		EXPECT_EQ(nullptr, Host->GetEditorWorld());
		Layer->Close();
		ASSERT_TRUE(FEditorFileUtils::LoadMap("/LevelDiskReload/NativeSaved"));
		Toolkit->Tick(0.f);
		ASSERT_TRUE(Host->GetEditorWorld()->GetCurrentLevel());
		EXPECT_NE(nullptr, Host->GetEditorWorld()->GetCurrentLevel()->FindActorByName("DraftActor"));
	}

	TEST_F(FLevelMapLifecycleTests, UntitledSaveAsRetriesThenResumesMapOpen)
	{
		Level->GetPackage()->ClearDirty();
		auto* DraftWorld = Host->NewMap();
		ASSERT_NE(nullptr, DraftWorld);
		ASSERT_NE(nullptr, DraftWorld->GetCurrentLevel()->SpawnActor<AActor>("DraftActor"));
		auto& LevelToolkit = static_cast<LevelEditor::FLevelEditorToolkit&>(*Toolkit);
		using Decision = LevelEditor::EUnsavedLevelDialogDecision;

		ASSERT_TRUE(Editors->OpenAssets({.AssetEditors = Editors, .Assets = Targets}));
		FPackagePath SavedPath;
		ASSERT_TRUE(FPackagePath::TryCreate("/LevelDiskReload/SavedDuringMapOpen", SavedPath));
		EXPECT_FALSE(LevelToolkit.SubmitSavePath(SavedPath));
		EXPECT_FALSE(std::filesystem::exists(Root / "SavedDuringMapOpen.dmap"));
		EXPECT_EQ(LevelToolkit.RequestSaveAs(), EAssetCommandResult::Unhandled);
		ASSERT_TRUE(LevelToolkit.ResolveUnsavedLevel(Decision::Save));
		EXPECT_FALSE(LevelToolkit.ResolveUnsavedLevel(Decision::Discard));
		EXPECT_FALSE(LevelToolkit.SubmitSavePath(Target.AssetPath.GetPackagePath()));
		EXPECT_EQ(DraftWorld, Host->GetEditorWorld());
		EXPECT_FALSE(Toolkit->PrepareForExit());

		ASSERT_TRUE(LevelToolkit.SubmitSavePath(SavedPath)) << Diagnostic;
		ASSERT_TRUE(FinishOpen());
		EXPECT_EQ(Target.AssetPath.ToString(), CurrentResource());
		EXPECT_TRUE(Toolkit->PrepareForExit());
		ASSERT_TRUE(FEditorFileUtils::LoadMap(SavedPath.ToString()));
		EXPECT_NE(nullptr, Host->GetEditorWorld()->GetCurrentLevel()->FindActorByName("DraftActor"));
	}

	TEST_F(FLevelMapLifecycleTests, SaveDirtyPackagesIncludesMapAfterWindowCloses)
	{
		ASSERT_TRUE(Toolkit->CloseWindow(EAssetEditorCloseReason::AssetEditorHostClosed));
		ASSERT_TRUE(Toolkit->IsClosed());
		EXPECT_TRUE(std::ranges::contains(FEditorFileUtils::GetDirtyPackages(true, false), Level->GetPackage()));
		EXPECT_FALSE(std::ranges::contains(FEditorFileUtils::GetDirtyPackages(false, true), Level->GetPackage()));
		ASSERT_TRUE(DEditorLoadingAndSavingUtils::SaveDirtyPackages(true, true));
		EXPECT_FALSE(Level->GetPackage()->IsDirty());
		EXPECT_FALSE(std::ranges::contains(FEditorFileUtils::GetDirtyPackages(true, true), Level->GetPackage()));
		ASSERT_TRUE(FEditorFileUtils::LoadMap(Target.AssetPath.ToString()));
		auto* Reloaded = Host->GetEditorWorld()->GetCurrentLevel()->FindActorByName("SavedActor");
		ASSERT_NE(Reloaded, nullptr);
		EXPECT_EQ(Reloaded->GetActorLabel(), "Unsaved edit");
	}

	TEST_F(FLevelMapLifecycleTests, ClosingToolkitReleasesViewsWithoutUnloadingWorld)
	{
		auto* Tools = Host->GetEditorSubsystem<DEditorToolSubsystem>();
		ASSERT_TRUE(Tools && Tools->GetService());
		FScopedEditorScriptCall Script({Host.Get(), Tools->GetService()->GetSessionId()});
		ASSERT_EQ(Script.ResolveEditAccess(*Level), EEditorScriptTargetAccess::Writable);
		const auto WorldGeneration = Host->GetSceneGeneration();
		auto* Modes = &GLevelEditorModeTools(*Host);
		Module->ReleaseLevelEditor(*Editors);
		EXPECT_EQ(Script.ResolveEditAccess(*Level), EEditorScriptTargetAccess::Unavailable);
		EXPECT_TRUE(FToolkitManager::Get().GetToolkits(Editors).empty());
		EXPECT_EQ(Modes->GetActiveMode(), nullptr);
		EXPECT_EQ(Host->GetEditorWorld(), World);
		EXPECT_EQ(World->GetCurrentLevel(), Level);
		EXPECT_TRUE(OriginalWorld.IsValid());
		EXPECT_TRUE(PreviousComponent.IsValid());
		EXPECT_TRUE(Component->IsRegistered());
		EXPECT_EQ(Actor->GetActorLabel(), "Unsaved edit");
		EXPECT_TRUE(Level->GetPackage()->IsDirty());
		EXPECT_EQ(Host->GetSceneGeneration(), WorldGeneration);
		EXPECT_TRUE(Toolkit->GetEditingObjects().empty());
		ASSERT_TRUE(Module->InitializeLevelEditor(*Editors, {}, [] {}));
		EXPECT_EQ(Script.ResolveEditAccess(*Level), EEditorScriptTargetAccess::Writable);
		const auto Reopened = Module->GetOrCreateLevelEditor(*Editors)->GetToolkit();
		EXPECT_EQ(&GLevelEditorModeTools(*Host), Modes);
		EXPECT_EQ(Reopened->GetEditingObjects(), (std::vector<DObject*>{World}));
		EXPECT_EQ(Host->GetEditorWorld(), World);
		EXPECT_EQ(Actor->GetActorLabel(), "Unsaved edit");
	}

	TEST_F(FLevelMapLifecycleTests, ScriptLoadReturnsActualResultWithoutCreatingToolkit)
	{
		Toolkit.reset();
		Module->ReleaseLevelEditor(*Editors);
		ASSERT_TRUE(FToolkitManager::Get().GetToolkits(Editors).empty());
		auto* Levels = Host->GetEditorSubsystem<DLevelEditorSubsystem>();
		ASSERT_NE(Levels, nullptr);
		ASSERT_TRUE(Levels->LoadLevel(Target.AssetPath.ToString()));
		EXPECT_FALSE(OriginalWorld.IsValid());
		ASSERT_NE(Host->GetEditorWorld()->GetCurrentLevel()->FindActorByName("SavedActor"), nullptr);
		EXPECT_EQ(Host->GetEditorWorld()->GetCurrentLevel()->FindActorByName("SavedActor")->GetActorLabel(), "On disk");
		EXPECT_EQ(Prompts, 0);
		EXPECT_TRUE(FToolkitManager::Get().GetToolkits(Editors).empty());
		EXPECT_FALSE(Levels->LoadLevel("/LevelDiskReload/Missing.Missing"));
		EXPECT_EQ(Prompts, 0);
	}

	TEST_F(FLevelMapLifecycleTests, BrowserWaitsForConfirmationBeforeLoadingDestination)
	{
		FPackagePath Path;
		ASSERT_TRUE(FPackagePath::TryCreate("/LevelDiskReload/Browser", Path));
		DWorld* Destination = nullptr;
		ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Destination));
		ASSERT_TRUE(SavePackage(Destination->GetPackage()));
		FAssetOpenTarget Item{.AssetClassName = Target.AssetClassName};
		ASSERT_TRUE(FSoftObjectPath::TryCreate(Destination->GetObjectPath(), Item.AssetPath));
		const std::array Packages{TWeakObjectPtr<DPackage>(Destination->GetPackage())};
		ASSERT_EQ(CollectPackageExports(Packages).CollectedCount, 1u);

		auto& Controller = static_cast<LevelEditor::FLevelEditorToolkit&>(*Toolkit);
		using Decision = LevelEditor::EUnsavedLevelDialogDecision;
		ASSERT_TRUE(OpenBrowserItem(Item));
		EXPECT_FALSE(OpenBrowserItem(Item));
		EXPECT_EQ(FindResidentPackage(Path), nullptr);
		ASSERT_TRUE(Controller.ResolveUnsavedLevel(Decision::Cancel));
		EXPECT_EQ(FindResidentPackage(Path), nullptr);
		EXPECT_EQ(Host->GetEditorWorld(), World);
		EXPECT_EQ(Actor->GetActorLabel(), "Unsaved edit");

		ASSERT_TRUE(OpenBrowserItem(Item));
		const auto File = Root / "Browser.dmap";
		const auto Backup = Root / "Browser.tmp";
		std::filesystem::rename(File, Backup);
		ASSERT_TRUE(Controller.ResolveUnsavedLevel(Decision::Discard));
		ASSERT_TRUE(FinishOpen(EMapChangePhase::Failed));
		EXPECT_EQ(Host->GetEditorWorld(), World);
		ASSERT_TRUE(PreviousActor.IsValid());
		EXPECT_EQ(Actor->GetActorLabel(), "Unsaved edit");
		std::filesystem::rename(Backup, File);
		ASSERT_TRUE(OpenBrowserItem(Item));
		const auto Generation = Host->GetSceneGeneration();
		ASSERT_TRUE(Controller.ResolveUnsavedLevel(Decision::Discard));
		EXPECT_EQ(Host->GetSceneGeneration(), Generation);
		ASSERT_TRUE(FinishOpen());
		EXPECT_EQ(Host->GetSceneGeneration(), Generation + 1);
		EXPECT_EQ(CurrentResource(), Item.AssetPath.ToString());
		EXPECT_FALSE(OriginalWorld.IsValid());
	}

	TEST_F(FLevelMapLifecycleTests, FailedSaveAndCandidateInitializationLeaveSourceAvailableForRetry)
	{
		FPackagePath Path;
		ASSERT_TRUE(FPackagePath::TryCreate("/LevelDiskReload/Recover", Path));
		DWorld* Destination = nullptr;
		ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Destination));
		ASSERT_TRUE(SavePackage(Destination->GetPackage()));
		FSoftObjectPath ObjectPath;
		ASSERT_TRUE(FSoftObjectPath::TryCreate(Destination->GetObjectPath(), ObjectPath));
		auto* Levels = Host->GetEditorSubsystem<DLevelEditorSubsystem>();
		auto& Controller = static_cast<LevelEditor::FLevelEditorToolkit&>(*Toolkit);
		using Decision = LevelEditor::EUnsavedLevelDialogDecision;
		const auto Generation = Host->GetSceneGeneration();
		ASSERT_TRUE(Levels->RequestOpenLevel(ObjectPath));
		const auto File = Root / "Map.dmap";
		const auto Backup = Root / "Map.backup";
		std::filesystem::rename(File, Backup);
		ASSERT_TRUE(std::filesystem::create_directory(File));
		EXPECT_FALSE(Controller.ResolveUnsavedLevel(Decision::Save));
		EXPECT_FALSE(Host->GetMapChangeProgress());
		EXPECT_TRUE(World->GetPackage()->IsDirty());
		std::filesystem::remove(File);
		std::filesystem::rename(Backup, File);
		ASSERT_TRUE(Controller.ResolveUnsavedLevel(Decision::Save));
		FMapLifecycleSubsystem::OnInitialize = [](DWorld* Candidate) { Candidate->BeginTearingDown(); };
		EXPECT_TRUE(FinishOpen(EMapChangePhase::Failed));
		FMapLifecycleSubsystem::OnInitialize = {};
		ASSERT_EQ(Host->GetEditorWorld(), World);
		EXPECT_EQ(Host->GetSceneGeneration(), Generation);
		EXPECT_TRUE(Component->IsRegistered());
		ASSERT_TRUE(Levels->RequestOpenLevel(ObjectPath));
		ASSERT_TRUE(FinishOpen());
		EXPECT_EQ(CurrentResource(), ObjectPath.ToString());
		EXPECT_EQ(Host->GetSceneGeneration(), Generation + 1);
	}

	TEST_F(FLevelMapLifecycleTests, DirectOpenKeepsSourceInteractiveAndRejectsLateChanges)
	{
		FPackagePath Path;
		ASSERT_TRUE(FPackagePath::TryCreate("/LevelDiskReload/Direct", Path));
		DWorld* Destination = nullptr;
		ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Destination));
		ASSERT_TRUE(SavePackage(Destination->GetPackage()));
		FSoftObjectPath ObjectPath;
		ASSERT_TRUE(FSoftObjectPath::TryCreate(Destination->GetObjectPath(), ObjectPath));
		const std::array Packages{TWeakObjectPtr<DPackage>(Destination->GetPackage())};
		ASSERT_EQ(CollectPackageExports(Packages).CollectedCount, 1u);

		auto* Levels = Host->GetEditorSubsystem<DLevelEditorSubsystem>();
		auto& Controller = static_cast<LevelEditor::FLevelEditorToolkit&>(*Toolkit);
		auto* Selection = Module->FindLevelEditor(*Editors)->GetMutableSelectionSet();
		auto* Scene = static_cast<FReloadTestScene*>(World->GetRenderScene());
		const auto Generation = Host->GetSceneGeneration();
		using Decision = LevelEditor::EUnsavedLevelDialogDecision;
		Actor->SetFlags(EObjectFlags::Transactional);
		ASSERT_GE(Host->BeginTransaction("Rename actor"), 0);
		ASSERT_TRUE(Actor->Modify());
		ASSERT_TRUE(Actor->SetActorLabel("Recorded edit"));
		Host->EndTransaction();
		ASSERT_TRUE(Levels->RequestOpenLevel(ObjectPath));
		ASSERT_FALSE(Host->GetMapChangeProgress());
		ASSERT_TRUE(Controller.ResolveUnsavedLevel(Decision::Discard));
		FMapChangeTestAccess::Tick(*Host);
		ProcessAsyncLoading(0, 1);
		const auto First = *Host->GetMapChangeProgress();
		ASSERT_EQ(First.Phase, EMapChangePhase::LoadingAssets);
		const auto Sky = Scene->SkyUpdates;
		Host->Tick(0.01f, false);
		EXPECT_GT(Scene->SkyUpdates, Sky);
		const auto& Viewport = Host->GetMainSceneViewport();
		ASSERT_TRUE(Viewport && Viewport->GetViewportClient());
		FSceneViewFamily Family;
		Family.Scene = Host->GetMainScene();
		EXPECT_EQ(Family.Scene, Scene);
		ASSERT_TRUE(Viewport->GetViewportClient()->CalcSceneViewFamily(800, 600, Viewport.get(), Family));
		EXPECT_EQ(Family.GetViews().size(), 1u);
		Selection->SelectActor(Actor);
		auto& Notifications = Host->GetNotificationManager();
		Notifications.Tick(0.f);
		const auto* Progress = Notifications.GetStatusNotification();
		ASSERT_TRUE(Progress && Progress->CanCancel());
		ASSERT_TRUE(Notifications.RequestCancel(Progress->Id));
		Notifications.Tick(0.f);
		EXPECT_FALSE(Notifications.GetStatusNotification() && Notifications.GetStatusNotification()->CanCancel());
		EXPECT_EQ(Host->GetMapChangeProgress()->Phase, EMapChangePhase::Canceled);
		EXPECT_EQ(Selection->GetPrimarySelectedActor(), Actor);
		ASSERT_TRUE(Host->GetTransactor()->Undo());
		EXPECT_EQ(Actor->GetActorLabel(), "Unsaved edit");

		ASSERT_TRUE(Levels->RequestOpenLevel(ObjectPath));
		ASSERT_TRUE(Controller.ResolveUnsavedLevel(Decision::Discard));
		EXPECT_FALSE(Host->CancelMapOpen(First.Id));
		FMapChangeTestAccess::Tick(*Host);
		ASSERT_TRUE(Actor->SetActorLabel("Edit after discard"));
		World->GetPackage()->MarkDirty();
		ASSERT_TRUE(FinishOpen(EMapChangePhase::Failed));
		EXPECT_EQ(Host->GetEditorWorld(), World);
		EXPECT_EQ(Host->GetSceneGeneration(), Generation);
		EXPECT_EQ(Actor->GetActorLabel(), "Edit after discard");

		ASSERT_TRUE(Levels->RequestOpenLevel(ObjectPath));
		ASSERT_TRUE(Controller.ResolveUnsavedLevel(Decision::Discard));
		FMapChangeTestAccess::Tick(*Host);
		ASSERT_TRUE(Levels->RequestOpenLevel(Target.AssetPath));
		EXPECT_EQ(Host->GetMapChangeProgress()->Phase, EMapChangePhase::Canceled);
		ASSERT_TRUE(Levels->RequestOpenLevel(ObjectPath));
		ASSERT_TRUE(Controller.ResolveUnsavedLevel(Decision::Discard));
		int Initializations = 0;
		FMapLifecycleSubsystem::OnInitialize = [&](DWorld*) {
			EXPECT_EQ(Host->GetEditorWorld(), World);
			++Initializations;
		};
		EXPECT_TRUE(FinishOpen());
		FMapLifecycleSubsystem::OnInitialize = {};
		EXPECT_EQ(Initializations, 1);
		EXPECT_EQ(Host->GetSceneGeneration(), Generation + 1);
		EXPECT_EQ(CurrentResource(), ObjectPath.ToString());
	}

	TEST_F(FLevelMapLifecycleTests, ContentBrowserOpeningCurrentLevelKeepsEdits)
	{
		ASSERT_TRUE(OpenBrowserItem(Target));
		EXPECT_EQ(Host->GetEditorWorld(), World);
		EXPECT_TRUE(PreviousLevel.IsValid());
		EXPECT_TRUE(Toolkit->PrepareForExit());
		EXPECT_EQ(Actor->GetActorLabel(), "Unsaved edit");
		EXPECT_EQ(Prompts, 0);
	}

	TEST_F(FLevelMapLifecycleTests, InvalidMapAdmissionPreservesWorldAndReportsError)
	{
		const auto PreviousErrorReports = ErrorReports;
		EXPECT_FALSE(FEditorFileUtils::LoadMap("/LevelDiskReload/Missing.Missing"));
		EXPECT_EQ(ErrorReports - PreviousErrorReports, 1);
		EXPECT_FALSE(Diagnostic.empty());
		EXPECT_TRUE(OriginalWorld.IsValid());
		EXPECT_EQ(Host->GetEditorWorld(), World);
		EXPECT_EQ(Actor->GetActorLabel(), "Unsaved edit");
		// Even through the base Engine API, runtime travel cannot bypass editor loading.
		EXPECT_FALSE(static_cast<DEngine*>(Host.Get())->OpenLevel(Target.AssetPath));
	}

	TEST_F(FLevelMapLifecycleTests, WrongWorldObjectInExistingMapPackageLeavesCurrentWorldIntact)
	{
		FSoftObjectPath WrongPath;
		ASSERT_TRUE(FSoftObjectPath::TryCreate(Target.AssetPath.GetPackagePath().ToString() + ".MissingWorld", WrongPath));
		const auto PreviousErrorReports = ErrorReports;
		const auto Generation = Host->GetSceneGeneration();
		const auto Deinitializations = FMapLifecycleSubsystem::Deinitializations;
		auto& Modes = GLevelEditorModeTools(*Host);
		ASSERT_EQ(Modes.GetActiveModeId(), "Select");
		int MapNotifications = 0;
		const auto Handle = Host->MapChanged.AddLambda([&](DWorld*, EMapChangeType) { ++MapNotifications; });
		EXPECT_FALSE(Host->Map_Load(WrongPath));
		Host->MapChanged.Remove(Handle);

		EXPECT_EQ(ErrorReports - PreviousErrorReports, 1);
		EXPECT_NE(Diagnostic.find("The requested object is not the map package's level."), std::string::npos);
		ASSERT_EQ(Host->GetEditorWorld(), World);
		EXPECT_TRUE(OriginalWorld.IsValid());
		EXPECT_FALSE(World->IsShutdownRequested());
		EXPECT_EQ(World->GetCurrentLevel(), Level);
		EXPECT_EQ(Host->GetSceneGeneration(), Generation);
		EXPECT_EQ(FMapLifecycleSubsystem::Deinitializations, Deinitializations);
		EXPECT_EQ(MapNotifications, 0);
		EXPECT_EQ(Modes.GetActiveModeId(), "Select");
		EXPECT_EQ(Actor->GetActorLabel(), "Unsaved edit");
		EXPECT_TRUE(Level->GetPackage()->IsDirty());
	}

	TEST_F(FLevelMapLifecycleTests, MapsPageValidatesDraftAndAppliesBothWorldsTogether)
	{
		using namespace MainFrame;
		FWorkspaceProjectTestScope Project;
		const auto& Info = *GetCurrentProject();
		Testing::RegisterMountPointForTests("/Game/", Info.ContentDir);
		FPackagePath Package;
		ASSERT_TRUE(FPackagePath::TryCreate("/Game/SettingsTest", Package));
		DWorld* Map = nullptr;
		ASSERT_TRUE(CreatePackageLeafAssetForTesting(Package, Map));
		ASSERT_TRUE(SavePackage(Map->GetPackage()));

		FGameMapsSettingsPage Page(*Host);
		FMainFrameSettings Settings;
		std::string Clipboard, Revealed;
		auto Window = std::make_shared<FEditorSettingsWindow>(Settings, PropertyEditor::FReferenceActions{
			.RevealAsset = [&](std::string_view Path) { Revealed = Path; return true; },
			.Paste = [&] { return std::optional{Clipboard}; }});
		FMonaWidgetRoot Surface;
		ASSERT_TRUE(Surface.SetSurface({900, 600}, 1));
		ASSERT_TRUE(Surface.SetContent(Window->Open(FGameMapsSettingsPage::PageId, [] {})));
		auto Focus = [&](int Picker, std::string_view Caption) {
			Window->Refresh();
			Surface.Update();
			Surface.SetFocus({});
			for (int Step = 0; Step < 32; ++Step)
			{
				ASSERT_TRUE(Surface.Dispatch({EMonaInput::KeyDown, {}, EKey::Tab}));
				const auto Button = std::dynamic_pointer_cast<MButton>(Surface.GetFocus());
				if (!Button) continue;
				if (std::dynamic_pointer_cast<PropertyEditor::MObjectReference>(Button->GetParent()))
				{
					if (--Picker == 0)
					{
						EXPECT_FALSE(Button->GetCaption().empty());
						EXPECT_GE(Button->GetArrangedGeometry().GetLocalSize().y, 20);
						return;
					}
				}
				else if (!Caption.empty() && Button->GetCaption() == Caption) return;
			}
			FAIL() << "Settings control unavailable: " << Caption;
		};
		auto Paste = [&](int Picker, std::string Path) {
			Clipboard = std::move(Path);
			ASSERT_NO_FATAL_FAILURE(Focus(Picker, {}));
			ASSERT_TRUE(Surface.Dispatch({EMonaInput::KeyDown, {}, EKey::V, 0, EKeyModFlags::Control}));
		};
		auto Click = [&](std::string_view Caption) {
			ASSERT_NO_FATAL_FAILURE(Focus(0, Caption));
			ASSERT_TRUE(Surface.Dispatch({EMonaInput::KeyDown, {}, EKey::Enter}));
			Surface.Dispatch({EMonaInput::KeyUp, {}, EKey::Enter});
		};
		auto Verify = [&](std::string Startup, std::string Default) {
			std::string Error;
			ASSERT_TRUE(ReloadProjectConfig(Error)) << Error;
			FSoftObjectPath First, Second;
			ASSERT_TRUE(DGameMapsSettings::LoadEditorStartupMap(Info, First, Error)) << Error;
			ASSERT_TRUE(DGameMapsSettings::LoadGameDefaultMap(Info, Second, Error)) << Error;
			EXPECT_EQ(First.IsValid() ? First.ToString() : "", Startup);
			EXPECT_EQ(Second.IsValid() ? Second.ToString() : "", Default);
		};
		Paste(1, World->GetObjectPath());
		Paste(2, Map->GetObjectPath());
		Click("Apply");
		Verify("", Map->GetObjectPath());
		Paste(1, Map->GetObjectPath());
		Click("Revert");
		Verify("", Map->GetObjectPath());
		Paste(1, Map->GetObjectPath());
		{
			FEditorSettingsPageRegistration Other({.Id = "test.other", .Label = "Other", .Describe = [](ISettingsForm&) {}});
			Window->Refresh();
		}
		Paste(2, "None");
		Verify("", Map->GetObjectPath());
		Click("Apply");
		Window->Open(FGameMapsSettingsPage::PageId, [] {});
		Verify(Map->GetObjectPath(), "");
		ASSERT_NO_FATAL_FAILURE(Focus(1, {}));
		EXPECT_EQ(std::dynamic_pointer_cast<MButton>(Surface.GetFocus())->GetCaption(), Map->GetObjectPath());
		auto Key = [&](EKey Code) { return Surface.Dispatch({EMonaInput::KeyDown, {}, Code}); };
		ASSERT_TRUE(Key(EKey::Tab) && Key(EKey::Tab));
		ASSERT_EQ(Surface.GetFocus()->GetName(), FName("ReferenceActions"));
		ASSERT_TRUE(Key(EKey::Enter) && Key(EKey::Down) && Key(EKey::Enter));
		EXPECT_EQ(Revealed, Map->GetObjectPath());

		ASSERT_TRUE(Host->StartPlaySession({.SourceLevel = Level, .GameMode = nullptr}));
		Window->Refresh();
		const auto Pages = FEditorSettingsRegistry::Get().GetPages();
		const auto Maps = std::ranges::find(Pages, FGameMapsSettingsPage::PageId, &FEditorSettingsPage::Id);
		ASSERT_NE(Maps, Pages.end());
		EXPECT_FALSE(Maps->CanEdit());
		Host->RequestStopPlaySession();
		Host->Tick(0.0f, false);
		EXPECT_TRUE(Maps->CanEdit());
	}

	TEST_F(FLevelMapLifecycleTests, StartupMapFailurePostsWarningAndPreservesWorld)
	{
		FWorkspaceProjectTestScope Project;
		const auto SettingsPath = std::filesystem::path(GetCurrentProject()->ProjectDir) / "Configs" / "Project.yaml";
		{
			std::ofstream Settings(SettingsPath);
			Settings << "Editor:\n  StartupMap: /Game/Levels/Missing\n";
			Settings.close();
			ASSERT_TRUE(Settings.good());
		}
		std::string Error;
		ASSERT_TRUE(ReloadProjectConfig(Error)) << Error;
		auto& Notifications = Host->GetNotificationManager();
		Notifications.Tick(0.0f);
		const auto PreviousNotifications = Notifications.GetHistory().size();
		const auto PreviousErrorReports = ErrorReports;

		FEditorEngineTestAccess::LoadDefaultMapAtStartup(*Host);
		Notifications.Tick(0.0f);

		ASSERT_EQ(Notifications.GetHistory().size(), PreviousNotifications + 1);
		const auto& Warning = Notifications.GetHistory().back();
		EXPECT_EQ(Warning.Type, ENotificationType::Warning);
		EXPECT_EQ(Warning.Message, "Could not open the editor startup map");
		EXPECT_NE(Warning.Details.find("/Game/Levels/Missing"), std::string::npos);
		EXPECT_EQ(ErrorReports, PreviousErrorReports);
		EXPECT_EQ(Host->GetEditorWorld(), World);
	}

	TEST(FLevelAssetEditorTests, SuccessiveEditorLifetimesOwnLevelEditorsAndRejectViewAndRestore)
	{
		Testing::InitializeDObjectSystemForTests();
		auto& Module = FModuleManager::LoadModuleChecked<FLevelEditorModule>("LevelEditor");
		std::vector<TStrongObjectPtr<DEditorEngine>> Hosts;
		struct FRelease
		{
			FLevelEditorModule& Module;
			std::vector<TStrongObjectPtr<DEditorEngine>>& Hosts;
			~FRelease()
			{
				for (const auto& Host : Hosts)
				{
					if (auto* AssetEditorSubsystem = Host->GetEditorSubsystem<DAssetEditorSubsystem>()) Module.ReleaseLevelEditor(*AssetEditorSubsystem);
					Host->PreExit(); MarkObjectHierarchyAsGarbage(Host.Get());
				}
				Hosts.clear(); CollectGarbage(Durin::EObjectFlags::Standalone);
			}
		} Release{Module, Hosts};
		const auto* Definition = FAssetDefinitionRegistry::Get().GetAssetDefinitionForClass(DWorld::StaticClass());
		ASSERT_NE(nullptr, Definition);
		EXPECT_FALSE(Definition->GetAssetOpenSupport({EAssetOpenMethod::View}).IsSupported);
		EXPECT_EQ(EToolkitMode::WorldCentric, Definition->GetAssetOpenSupport({EAssetOpenMethod::Edit}).RequiredToolkitMode);
		std::shared_ptr<FAssetEditorToolkit> ClosedToolkit;
		for (int Index = 0; Index != 2; ++Index)
		{
			auto* Host = NewObject<FLevelEditorTestEngine>();
			Hosts.emplace_back(Host);
			ASSERT_NO_THROW(FEditorEngineTestAccess::StartEditor(*Host));
			auto* World = NewObject<DWorld>(Host, "LevelEditorWorld");
			ASSERT_TRUE(World->InitWorld({.Type = EWorldType::Editor}));
			FEditorEngineTestAccess::SetEditorWorld(*Host, World);
			auto* AssetEditorSubsystem = Host->GetEditorSubsystem<DAssetEditorSubsystem>();
			ASSERT_TRUE(Module.InitializeLevelEditor(*AssetEditorSubsystem, {}, [] {}));
			const auto EditorInstances = Durin::Testing::GetReflectedEditors(AssetEditorSubsystem);
			ASSERT_EQ(1u, EditorInstances.size());
			EXPECT_EQ("LevelEditor", EditorInstances.front()->GetEditorName().ToString());
			EXPECT_EQ(EToolkitMode::WorldCentric, EditorInstances.front()->GetToolkitMode());
			EXPECT_FALSE(EditorInstances.front()->SupportsRestore());
			EXPECT_EQ(nullptr, AssetEditorSubsystem->OpenAssetEditor(EditorInstances.front()->GetClass(), {
				.OpenArgs = {.AssetEditors = AssetEditorSubsystem, .bIsRestore = true}}));
			EXPECT_FALSE(EditorInstances.front()->GetAssetOpenSupport({EAssetOpenMethod::View}).IsSupported);
			EXPECT_TRUE(AssetEditorSubsystem->CaptureEditorState().empty());
			EXPECT_TRUE(EditorInstances.front()->GetEditingObjects().empty());
			if (Index == 0)
			{
				MainFrame::FWorkspaceAssetMenus Menus;
				Menus.Capture(*AssetEditorSubsystem);
				ASSERT_EQ(Menus.Editors->Count, 1u);
				ClosedToolkit = EditorInstances.front()->GetToolkit();
				EXPECT_TRUE(EditorInstances.front()->CloseWindow(EAssetEditorCloseReason::AssetEditorHostClosed));
				auto* Reopened = Module.GetOrCreateLevelEditor(*AssetEditorSubsystem);
				ASSERT_NE(nullptr, Reopened);
				EXPECT_NE(EditorInstances.front().Get(), Reopened);
				EXPECT_FALSE(Menus.Editors->Query(0).bEnabled);
				Menus.Editors->Select(0);
				Menus.Capture(*AssetEditorSubsystem);
				ASSERT_EQ(Menus.Editors->Count, 1u);
				EXPECT_TRUE(Menus.Editors->Query(0).bEnabled);
				EXPECT_EQ(1u, Durin::Testing::GetReflectedEditors(AssetEditorSubsystem).size());
				Module.ReleaseLevelEditor(*AssetEditorSubsystem);
				Host->PreExit();
			}
		}
		EXPECT_EQ(nullptr, Hosts.front()->GetMainSceneViewport());
		EXPECT_NE(nullptr, Hosts.back()->GetMainSceneViewport());
		EXPECT_FALSE(ClosedToolkit->IsEditorOpen());
		EXPECT_FALSE(ClosedToolkit->SaveCurrent());
		EXPECT_EQ(1u, Durin::Testing::GetReflectedEditors(Hosts.back()->GetEditorSubsystem<DAssetEditorSubsystem>()).size());
	}
}
