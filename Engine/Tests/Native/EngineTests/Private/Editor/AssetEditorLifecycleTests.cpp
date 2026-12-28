#include "Framework/EditorDecision.h"
#include "Editor/ModalTestHost.h"
#include "Toolkits/AssetEditor.h"
#include "Editor/AssetEditorTestQueries.h"
#include "Editor/AssetEditorTestHost.h"
#include "Toolkits/AssetEditorToolkit.h"
#include "Toolkits/MonaAssetEditorToolkit.h"
#include "Widgets/MWidget.h"
#include "Widgets/MonaWidgetRoot.h"
#include "Widgets/MWindow.h"
#include "Toolkits/ToolkitHost.h"
#include "Toolkits/ToolkitManager.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "Editor/EditorEngineTestSupport.h"
#include "Editor/IMainFrameModule.h"
#include "DObject/Class.h"
#include "DObject/DObjectArray.h"
#include "DObject/Package.h"
#include "Asset/PackageSerialization.h"
#include "NativePackageUnloadTestSupport.h"
#include "Engine/World.h"
#include "Engine/Level.h"
#include "Misc/MountPathTestSupport.h"
#include "NativeTestSupport.h"
#include "NativeDObjectTestSupport.h"
#include "AssetDefinition/AssetDefinition.h"
#include "AssetDefinition/AssetDefinitionRegistry.h"
#include "Toolkits/AssetEditorSession.h"
#include "Transactions/Transactor.h"
#include "Components/CameraComponent.h"
#include "PropertyEditor/PropertyHandle.h"
#include "Yaml/Yaml.h"
#include <gtest/gtest.h>

namespace Durin
{
	class FLifecycleTestToolkit : public FAssetEditorToolkit
	{
	public:
		auto GetToolkitId() const -> const FAssetEditorToolkitId& override { return Type; }
		bool Native = false;
		int ActiveTicks = 0;
		auto UsesNativeWindow() const -> bool override { return Native; }
		auto Tick(float) -> void override { if (IsActiveEditor()) ++ActiveTicks; }
		auto ResetLayout() -> void override {}
		auto RequestDeactivate() -> bool override { return Deactivate ? Deactivate() : bCanDeactivate; }
		auto OnRequestClose(EAssetEditorCloseReason Reason) -> bool override
		{
			++CloseRequests;
			LastCloseReason = Reason;
			return bAllowClose && FAssetEditorToolkit::OnRequestClose(Reason);
		}
		auto OnClose() -> void override
		{
			++Closes;
			if (Closing) Closing();
		}
		auto OnRequestCloseAsset(DObject& Asset) -> bool override
		{
			return CloseRequest ? CloseRequest(Asset) : FAssetEditorToolkit::OnRequestCloseAsset(Asset);
		}
		auto NeedsCloseConfirmation(const DObject& Asset) const -> bool override
		{ return bConfirmClose || IsAssetDirty(Asset); }
		auto OnIsAssetDirty(const DObject& Asset) const -> bool override
		{ if (DirtyQuery) DirtyQuery(); return bDirty || DirtyAssets.contains(FObjectKey(&Asset)); }
		auto OnSaveAsset(DObject& Asset) -> bool override
		{
			++Saves;
			if (!bSaveSucceeds) return false;
			bDirty = false;
			DirtyAssets.erase(FObjectKey(&Asset));
			return true;
		}
		auto OnDiscardAsset(DObject& Asset) -> bool override { if (!bDiscardSucceeds) return false; bDirty = false; DirtyAssets.erase(FObjectKey(&Asset)); return true; }
		auto OnCanSaveAsset(const DObject&) const -> bool override { return true; }
		auto OnCanUndo() const -> bool override { return true; }
		auto OnUndo() -> bool override { ++Undos; return true; }
		bool bDirty = false;
		std::unordered_set<FObjectKey, FObjectKeyHash> DirtyAssets;
		bool bSaveSucceeds = true;
		bool bDiscardSucceeds = true;
		bool bCanDeactivate = true;
		std::function<bool()> Deactivate;
		std::function<void()> DirtyQuery;
		std::function<bool(DObject&)> CloseRequest;
		bool bConfirmClose = false;
		int Saves = 0;
		int Undos = 0;
		bool bAllowClose = true;
		int CloseRequests = 0;
		int Closes = 0;
		EAssetEditorCloseReason LastCloseReason = EAssetEditorCloseReason::AssetEditorHostClosed;
		std::function<void()> Closing;
		FAssetEditorToolkitId Type{"LifecycleTest"};
	};

	class FReadOnlyDirectTestToolkit final : public FLifecycleTestToolkit
	{
	protected:
		auto CanEditAssets() const -> bool override { return false; }
	};

	class FLifecycleTestEditor : public DAssetEditor
	{
		static auto GetPrivateStaticClass() -> DClass*;
		DECLARE_CLASS(FLifecycleTestEditor, DAssetEditor, FLifecycleTestEditor::GetPrivateStaticClass)
		DEFINE_DEFAULT_OBJECT_INITIALIZER_CONSTRUCTOR_CALL(FLifecycleTestEditor)
	public:
		explicit FLifecycleTestEditor(const FObjectInitializer& Initializer) : Super(Initializer) {}
		auto CreateToolkit() -> std::shared_ptr<FAssetEditorToolkit> override
		{ return Factory ? Factory() : std::make_shared<FLifecycleTestToolkit>(); }
		inline static std::function<std::shared_ptr<FAssetEditorToolkit>()> Factory;
	};
	IMPLEMENT_CLASS_NO_AUTO_REGISTRATION(FLifecycleTestEditor)

	class FGenericEditorTestDefinition : public DAssetDefinitionDefault
	{
		static auto GetPrivateStaticClass() -> DClass*;
		DECLARE_CLASS(FGenericEditorTestDefinition, DAssetDefinitionDefault, FGenericEditorTestDefinition::GetPrivateStaticClass)
		DEFINE_DEFAULT_OBJECT_INITIALIZER_CONSTRUCTOR_CALL(FGenericEditorTestDefinition)
	public:
		explicit FGenericEditorTestDefinition(const FObjectInitializer& Initializer) : Super(Initializer) {}
		auto GetAssetClassPath() const -> std::string override { return AssetClassPath; }
		auto GetAssetEditorClass() const -> DClass* override { return EditorClassOverride ? EditorClassOverride : Super::GetAssetEditorClass(); }
		std::string AssetClassPath = DObject::StaticClass()->GetQualifiedName().ToString();
		DClass* EditorClassOverride = nullptr;
		auto CanRegisterStatically() const -> bool override { return false; }
		auto OpenAssets(const FAssetOpenArgs& Args) const -> EAssetCommandResult override
		{ return OpenOverride ? OpenOverride(Args) : Super::OpenAssets(Args); }
		auto GetAssetOpenSupport(const FAssetOpenSupportArgs& Args) const -> FAssetOpenSupport override
		{ auto Support = Super::GetAssetOpenSupport(Args); Support.RequiredToolkitMode = RequiredMode; return Support; }
		std::optional<EToolkitMode> RequiredMode;
		std::function<EAssetCommandResult(const FAssetOpenArgs&)> OpenOverride;
	};
	IMPLEMENT_CLASS_NO_AUTO_REGISTRATION(FGenericEditorTestDefinition)
}

namespace
{
	using namespace Durin;
	template<typename T>
	concept CHasPublicAssetEditorTicker = requires(T& AssetEditorSubsystem) { AssetEditorSubsystem.HandleTicker(0.0f); };
	template<typename T>
	concept CHasPublicAssetEditorShutdown = requires(T& AssetEditorSubsystem) { AssetEditorSubsystem.CloseAssetEditorsForShutdown(false); };
	template<typename T>
	concept CHasPublicAssetCallbackDispatch = requires(T& AssetEditorSubsystem) { AssetEditorSubsystem.DispatchEditorCallback([] {}); };
	static_assert(!CHasPublicAssetEditorTicker<DAssetEditorSubsystem>);
	static_assert(!CHasPublicAssetEditorShutdown<DAssetEditorSubsystem>);
	static_assert(!CHasPublicAssetCallbackDispatch<DAssetEditorSubsystem>);
	class FAssetEditorLifecycleTests : public testing::Test
	{
	protected:
		auto SetUp() -> void override
		{
			Testing::InitializeDObjectSystemForTests();
			Mounts = std::make_unique<Testing::FScopedMountRegistryFixture>();
			Testing::RegisterMountPointForTests("/AssetEditorLifecycle/", Testing::GetTestWorkDirectory().generic_string() + "/");
			Host.Reset(NewObject<DEditorEngine>());
			ASSERT_NO_THROW(FEditorEngineTestAccess::StartEditor(*Host));
			AssetEditorSubsystem = Host->GetEditorSubsystem<DAssetEditorSubsystem>();
			AssetEditorSubsystemLifetime = AssetEditorSubsystem;
			FPackagePath Path;
			ASSERT_TRUE(FPackagePath::TryCreate("/AssetEditorLifecycle/Package", Path));
			Package.Reset(CreatePackage(Path));
		}
		auto TearDown() -> void override
		{
			FLifecycleTestEditor::Factory = {};
			const auto Remaining = AssetEditorSubsystemLifetime.IsValid() ? Durin::Testing::GetReflectedEditors(AssetEditorSubsystemLifetime.Get())
				: std::vector<TStrongObjectPtr<DAssetEditor>>{};
			for (const auto& EditorInstance : Remaining)
			{
				if (auto Toolkit = std::dynamic_pointer_cast<FLifecycleTestToolkit>(EditorInstance->GetToolkit())) { Toolkit->bDirty = false; Toolkit->DirtyAssets.clear(); }
				(void)EditorInstance->CloseWindow(EAssetEditorCloseReason::AssetEditorHostClosed);
			}
			Host->PreExit();
			MarkObjectHierarchyAsGarbage(Host.Get());
			Host.Reset();
			if (Package) MarkObjectHierarchyAsGarbage(Package.Get());
			Package.Reset();
			CollectGarbage(Durin::EObjectFlags::Standalone);
			Mounts.reset();
		}
		auto Asset(const char* Name) -> DObject* { return NewObject<DObject>(Package.Get(), Name); }
		auto Open(std::vector<DObject*> Assets, EAssetOpenMethod Method = EAssetOpenMethod::Edit,
			bool bPrimary = true, std::shared_ptr<IToolkitHost> ToolkitHost = {}, std::string Role = {},
			EToolkitMode Mode = EToolkitMode::Standalone) -> DAssetEditor*
		{
			return AssetEditorSubsystem->OpenAssetEditor(FLifecycleTestEditor::StaticClass(), {
				.OpenArgs = {.AssetEditors = AssetEditorSubsystem, .OpenMethod = Method, .ToolkitMode = Mode, .Host = std::move(ToolkitHost), .InstanceRole = std::move(Role), .bPrimary = bPrimary},
				.Assets = std::move(Assets)});
		}
		auto ResolveClose(EAssetEditorCloseResponse Response) -> bool
		{
			const auto Toolkit = AssetEditorSubsystem->GetNextCloseToolkit();
			const auto Prompt = Toolkit ? Toolkit->GetPendingClosePrompt() : std::nullopt;
			return Prompt && Toolkit->ResolvePendingClose(Prompt->RequestId, Response);
		}
		auto TickHost() -> void
		{
			FEditorEngineTestAccess::SetStartupState(*Host, EHostStartupState::Ready);
			Host->Tick(0.0f, false);
		}
		std::unique_ptr<Testing::FScopedMountRegistryFixture> Mounts;
		TStrongObjectPtr<DEditorEngine> Host;
		TStrongObjectPtr<DPackage> Package;
		DAssetEditorSubsystem* AssetEditorSubsystem = nullptr;
		TWeakObjectPtr<DAssetEditorSubsystem> AssetEditorSubsystemLifetime;
	};

	TEST_F(FAssetEditorLifecycleTests, ManagerOwnsToolkitAndToolkitKeepsReflectedEditorAliveUntilClose)
	{
		auto* Editor = Open({Asset("ManagerOwnership")});
		ASSERT_NE(Editor, nullptr);
		TWeakObjectPtr<DAssetEditor> WeakEditor(Editor);
		std::weak_ptr<FAssetEditorToolkit> WeakToolkit = Editor->GetToolkit();
		CollectGarbage(EObjectFlags::Standalone);
		ASSERT_TRUE(WeakEditor.IsValid());
		auto Lease = WeakToolkit.lock();
		ASSERT_TRUE(Lease);
		EXPECT_TRUE(FToolkitManager::Get().Contains(*Lease));
		FToolkitManager::Get().CloseToolkit(*Lease);
		EXPECT_FALSE(FToolkitManager::Get().Contains(*Lease));
		EXPECT_TRUE(Durin::Testing::GetReflectedEditors(AssetEditorSubsystem).empty());
		CollectGarbage(EObjectFlags::Standalone);
		EXPECT_FALSE(WeakEditor.IsValid());
		EXPECT_TRUE(Lease->IsClosed());
		EXPECT_EQ(nullptr, Lease->GetOwningAssetEditor());
		EXPECT_EQ(nullptr, Lease->GetEditorInstance());
		EXPECT_FALSE(Lease->SupportsRestore());
		EXPECT_FALSE(Lease->CanUndo());
		EXPECT_FALSE(Lease->Undo());
		Lease.reset();
		EXPECT_TRUE(WeakToolkit.expired());
	}

	TEST_F(FAssetEditorLifecycleTests, DestroyingHostClosesBothToolkitShapesWithoutAVetoOrOwnershipCycle)
	{
		// Direct interface implementations get the same destruction contract as shell hosts.
		class FPresentationHost final : public IToolkitHost
		{
		public:
			auto GetToolkitMode() const -> EToolkitMode override { return EToolkitMode::Standalone; }
			auto AttachToolkit(std::shared_ptr<FAssetEditorToolkit>) -> bool override { return true; }
			auto DetachToolkit(FAssetEditorToolkit&) -> void override {}
			auto FocusToolkit(FAssetEditorToolkit&) -> void override {}
			auto RequestClose() -> bool override { return false; }
			auto IsAvailable() const -> bool override { return true; }
		};
		auto Presentation = std::make_shared<FPresentationHost>();
		std::weak_ptr<IToolkitHost> WeakHost = Presentation;
		auto* Editor = Open({Asset("HostOwnedReflected")}, EAssetOpenMethod::Edit, true, Presentation);
		ASSERT_NE(Editor, nullptr);
		TWeakObjectPtr<DAssetEditor> WeakEditor(Editor);
		const auto Reflected = std::dynamic_pointer_cast<FLifecycleTestToolkit>(Editor->GetToolkit());
		const auto Direct = std::make_shared<FReadOnlyDirectTestToolkit>();
		const std::vector<DObject*> Assets{Asset("HostOwnedDirect")};
		ASSERT_TRUE(AssetEditorSubsystem->InitializeDirectToolkit(Direct,
			{.AssetEditors = AssetEditorSubsystem, .Host = Presentation}, Assets));
		Reflected->bAllowClose = false;
		Direct->bAllowClose = false;
		Presentation.reset();
		EXPECT_TRUE(WeakHost.expired());
		EXPECT_TRUE(Reflected->IsClosed());
		EXPECT_TRUE(Direct->IsClosed());
		EXPECT_EQ(1, Reflected->Closes);
		EXPECT_EQ(1, Direct->Closes);
		EXPECT_EQ(0, Reflected->CloseRequests);
		EXPECT_EQ(0, Direct->CloseRequests);
		EXPECT_TRUE(FToolkitManager::Get().GetToolkits(AssetEditorSubsystem).empty());
		EXPECT_TRUE(AssetEditorSubsystem->GetAllOpenEditors().empty());
		CollectGarbage(EObjectFlags::Standalone);
		EXPECT_FALSE(WeakEditor.IsValid());
	}

	TEST_F(FAssetEditorLifecycleTests, ClosePermissionPrecedesOneCloseNotificationWithRetainedToolkit)
	{
		auto* Editor = Open({Asset("CloseHooks")});
		ASSERT_NE(nullptr, Editor);
		const auto Toolkit = std::dynamic_pointer_cast<FLifecycleTestToolkit>(Editor->GetToolkit());
		ASSERT_TRUE(Toolkit);
		Toolkit->bAllowClose = false;
		EXPECT_FALSE(Editor->CloseWindow(EAssetEditorCloseReason::CloseAllAssetEditors));
		EXPECT_EQ(1, Toolkit->CloseRequests);
		EXPECT_EQ(0, Toolkit->Closes);
		EXPECT_TRUE(Toolkit->IsEditorOpen());
		EXPECT_FALSE(Toolkit->GetEditingObjects().empty());
		Toolkit->bAllowClose = true;
		bool ClosedDuringNotification = false;
		Toolkit->Closing = [&] {
			ClosedDuringNotification = Toolkit->IsClosed();
			// Reentrant close observes the committed state without notifying twice.
			EXPECT_TRUE(Toolkit->CloseWindow(EAssetEditorCloseReason::AssetEditorHostClosed));
		};
		EXPECT_TRUE(Editor->CloseWindow(EAssetEditorCloseReason::CloseAllAssetEditors));
		EXPECT_EQ(EAssetEditorCloseReason::CloseAllAssetEditors, Toolkit->LastCloseReason);
		EXPECT_EQ(2, Toolkit->CloseRequests);
		EXPECT_EQ(1, Toolkit->Closes);
		EXPECT_TRUE(ClosedDuringNotification);
		EXPECT_FALSE(Toolkit->IsEditorOpen());
		EXPECT_TRUE(Durin::Testing::GetReflectedEditors(AssetEditorSubsystem).empty());
		EXPECT_TRUE(Toolkit->CloseWindow(EAssetEditorCloseReason::CloseAllAssetEditors));
		EXPECT_EQ(1, Toolkit->Closes);
		Toolkit->Closing = {};
	}

	TEST_F(FAssetEditorLifecycleTests, ClosedRetainedToolkitReleasesHostAfterCloseAndDetachCallbacks)
	{
		class FObservedHost : public FNonWindowToolkitHost
		{
		public:
			explicit FObservedHost(std::vector<std::string>& InEvents)
				: FNonWindowToolkitHost(EToolkitMode::WorldCentric), Events(InEvents) {}
			~FObservedHost() override { Events.push_back("destroy"); }
			auto OnToolkitHostingFinished(FAssetEditorToolkit& Toolkit) -> void override
			{
				EXPECT_TRUE(Toolkit.IsClosed());
				Events.push_back("finished");
				FNonWindowToolkitHost::OnToolkitHostingFinished(Toolkit);
			}
			auto DetachToolkit(FAssetEditorToolkit& Toolkit) -> void override
			{
				EXPECT_TRUE(Toolkit.IsClosed());
				Events.push_back("detach");
				FNonWindowToolkitHost::DetachToolkit(Toolkit);
			}
			std::vector<std::string>& Events;
		};
		std::vector<std::string> Events;
		auto ToolkitHost = std::make_shared<FObservedHost>(Events);
		std::weak_ptr<IToolkitHost> WeakHost = ToolkitHost;
		auto* Editor = Open({Asset("HostLifetime")}, EAssetOpenMethod::Edit, true,
			ToolkitHost, {}, EToolkitMode::WorldCentric);
		ASSERT_NE(Editor, nullptr);
		const auto Toolkit = std::dynamic_pointer_cast<FLifecycleTestToolkit>(Editor->GetToolkit());
		Toolkit->Closing = [&] {
			EXPECT_FALSE(WeakHost.expired());
			Events.push_back("close");
		};
		EXPECT_FALSE(WeakHost.expired());
		EXPECT_TRUE(Editor->CloseWindow(EAssetEditorCloseReason::AssetEditorHostClosed));
		EXPECT_TRUE(Toolkit->IsClosed());
		ToolkitHost.reset();
		EXPECT_TRUE(WeakHost.expired());
		EXPECT_EQ(Toolkit->GetToolkitHost(), nullptr);
		EXPECT_EQ(Toolkit->GetToolkitMode(), EToolkitMode::WorldCentric);
		EXPECT_EQ(Events, (std::vector<std::string>{"close", "finished", "detach", "destroy"}));
		Toolkit->Closing = {};
	}

	TEST_F(FAssetEditorLifecycleTests, PreExitLetsToolkitRestoreLivePropertyPreviewBeforeRetiringHistory)
	{
		auto* Editor = Open({Asset("PreviewAtExit")});
		ASSERT_TRUE(Editor);
		auto Toolkit = std::dynamic_pointer_cast<FLifecycleTestToolkit>(Editor->GetToolkit());
		ASSERT_TRUE(Toolkit);
		TStrongObjectPtr<DCameraComponent> Camera(NewObject<DCameraComponent>());
		const auto Original = Camera->GetRelativeLocation();
		auto Handle = PropertyEditor::MakePropertyHandle(*Camera.Get(), "RelativeLocation");
		ASSERT_TRUE(Handle);
		auto Session = Handle;
		ASSERT_TRUE(Session);
		ASSERT_TRUE(Session->SetValue(Original + FVector3(1, 0, 0), Durin::PropertyEditor::EPropertyValueSetFlags::InteractiveChange) == Durin::PropertyEditor::FPropertyAccess::Success);
		ASSERT_TRUE(Host->GetTransactor()->IsActive());
		Toolkit->Deactivate = [&] {
			if (Session)
			{
				EXPECT_FALSE(Host->IsShutdownRequested());
				EXPECT_TRUE(Session->CancelInteractiveChange());
			}
			return true;
		};
		Host->PreExit();
		EXPECT_TRUE(Toolkit->IsClosed());
		EXPECT_EQ(Camera->GetRelativeLocation(), Original);
		EXPECT_FALSE(Host->GetTransactor()->IsActive());
	}

	TEST_F(FAssetEditorLifecycleTests, PreExitClosesRetainedToolkitBeforeReleasingEditorOwnership)
	{
		auto* Editor = Open({Asset("ExitHooks")});
		ASSERT_NE(nullptr, Editor);
		const auto Toolkit = std::dynamic_pointer_cast<FLifecycleTestToolkit>(Editor->GetToolkit());
		ASSERT_TRUE(Toolkit);
		Toolkit->bAllowClose = false;
		Host->PreExit();
		EXPECT_TRUE(Toolkit->IsClosed());
		EXPECT_EQ(1, Toolkit->Closes);
		EXPECT_EQ(0, Toolkit->CloseRequests);
	}

	TEST_F(FAssetEditorLifecycleTests, DefinitionWithdrawalKeepsDirtyEditorAliveUntilItsOwnClose)
	{
		auto* Definition = NewObject<FGenericEditorTestDefinition>();
		Definition->EditorClassOverride = FLifecycleTestEditor::StaticClass();
		auto Registration = FAssetDefinitionRegistry::Get().RegisterAssetDefinition(*Definition);
		ASSERT_TRUE(Registration);
		const FObjectKey Provider(Definition);
		auto* Object = Asset("WithdrawnProvider");
		FSoftObjectPath Path;
		ASSERT_TRUE(FSoftObjectPath::TryCreate(Object->GetObjectPath(), Path));
		const FAssetOpenTarget Target{Path, Object->GetClass()->GetQualifiedName().ToString()};
		ASSERT_TRUE(AssetEditorSubsystem->OpenAssets({.AssetEditors = AssetEditorSubsystem, .Assets = {Target}}));
		auto* EditorInstance = dynamic_cast<DAssetEditor*>(AssetEditorSubsystem->FindEditorForAsset(Object, false));
		ASSERT_NE(nullptr, EditorInstance);
		auto Toolkit = std::dynamic_pointer_cast<FLifecycleTestToolkit>(EditorInstance->GetToolkit());
		ASSERT_TRUE(Toolkit);
		Toolkit->bDirty = true;
		Registration.Reset();
		CollectGarbage(Durin::EObjectFlags::Standalone);
		EXPECT_EQ(Definition, Provider.ResolveObjectPtr());
		EXPECT_FALSE(AssetEditorSubsystem->CanOpenAsset(Target));
		EXPECT_EQ(EditorInstance, AssetEditorSubsystem->FindEditorForAsset(Object, false));
		EXPECT_TRUE(Toolkit->IsEditorOpen());
		EXPECT_FALSE(EditorInstance->CloseWindow(EAssetEditorCloseReason::AssetEditorHostClosed));
		EXPECT_TRUE(ResolveClose(EAssetEditorCloseResponse::Discard));
		TickHost();
		EXPECT_EQ(nullptr, AssetEditorSubsystem->FindEditorForAsset(Object, false));
		EXPECT_TRUE(Toolkit->IsClosed());
		Toolkit.reset();
		CollectGarbage(Durin::EObjectFlags::Standalone);
		EXPECT_EQ(nullptr, Provider.ResolveObjectPtr());
	}

	TEST_F(FAssetEditorLifecycleTests, DirectAdmissionRejectsWritableEditBeforeCreatingAHostButAllowsReadOnlyView)
	{
		auto* Definition = NewObject<FGenericEditorTestDefinition>();
		auto Registration = FAssetDefinitionRegistry::Get().RegisterAssetDefinition(*Definition);
		ASSERT_TRUE(Registration);
		int Hosts = 0;
		std::vector<std::shared_ptr<IToolkitHost>> PresentationHosts;
		AssetEditorSubsystem->SetToolkitHostFactory([&](const FAssetOpenArgs& Args) {
			++Hosts;
			auto Presentation = std::make_shared<FNonWindowToolkitHost>(Args.ToolkitMode);
			PresentationHosts.push_back(Presentation);
			return Presentation;
		});
		class FCountingToolkit final : public FLifecycleTestToolkit
		{
		public:
			auto OnOpenAsset(DObject&) -> bool override
			{ ++AssetsOpened; return true; }
			int AssetsOpened = 0;
		};
		auto Toolkit = std::make_shared<FCountingToolkit>();
		const std::vector<DObject*> Objects{Asset("ReadOnlyDirectContract")};
		EXPECT_FALSE(AssetEditorSubsystem->InitializeDirectToolkit(Toolkit,
			{.AssetEditors = AssetEditorSubsystem}, Objects));
		EXPECT_EQ(0, Hosts);
		EXPECT_EQ(0, Toolkit->AssetsOpened);
		EXPECT_EQ(nullptr, Toolkit->GetEditorInstance());
		EXPECT_TRUE(AssetEditorSubsystem->GetAllOpenEditors().empty());
		ASSERT_TRUE(AssetEditorSubsystem->InitializeDirectToolkit(Toolkit,
			{.AssetEditors = AssetEditorSubsystem, .OpenMethod = EAssetOpenMethod::View}, Objects));
		EXPECT_EQ(1, Hosts);
		EXPECT_EQ(1, Toolkit->AssetsOpened);
		EXPECT_TRUE(Toolkit->IsReadOnly());
		EXPECT_FALSE(Toolkit->SaveCurrent());
		EXPECT_FALSE(Toolkit->Undo());
		EXPECT_EQ(0, Toolkit->Saves); EXPECT_EQ(0, Toolkit->Undos);
		EXPECT_TRUE(Toolkit->CloseWindow(EAssetEditorCloseReason::AssetEditorHostClosed));
	}

	TEST_F(FAssetEditorLifecycleTests, DefaultDefinitionFocusesNewAndReusedEditorsExactlyOnce)
	{
		auto* Definition = NewObject<FGenericEditorTestDefinition>();
		Definition->EditorClassOverride = FLifecycleTestEditor::StaticClass();
		auto Registration = FAssetDefinitionRegistry::Get().RegisterAssetDefinition(*Definition);
		ASSERT_TRUE(Registration);
		auto* Object = Asset("FocusExactlyOnce"); FSoftObjectPath Path;
		ASSERT_TRUE(FSoftObjectPath::TryCreate(Object->GetObjectPath(), Path));
		const FAssetOpenArgs Args{.AssetEditors = AssetEditorSubsystem, .Assets = {{Path, Object->GetClass()->GetQualifiedName().ToString()}}};
		int Opened = 0, Focused = 0;
		auto Subscription = AssetEditorSubsystem->Subscribe([&](const auto& Event) {
			if (Event.Type == EAssetEditorEvent::Opened) ++Opened;
			if (Event.Type == EAssetEditorEvent::Focused) ++Focused;
		});
		ASSERT_TRUE(AssetEditorSubsystem->OpenAssets(Args));
		EXPECT_EQ(1, Opened); EXPECT_EQ(1, Focused);
		ASSERT_TRUE(AssetEditorSubsystem->OpenAssets(Args));
		EXPECT_EQ(1, Opened); EXPECT_EQ(2, Focused);
		EXPECT_EQ(1u, Durin::FToolkitManager::Get().GetToolkits(AssetEditorSubsystem).size());
	}

	TEST_F(FAssetEditorLifecycleTests, DirectToolkitAdmissionNormalizesRequiredModeAndRejectsExplicitConflict)
	{
		auto* Definition = NewObject<FGenericEditorTestDefinition>();
		Definition->RequiredMode = EToolkitMode::WorldCentric;
		auto Registration = FAssetDefinitionRegistry::Get().RegisterAssetDefinition(*Definition);
		ASSERT_TRUE(Registration);
		const std::vector<DObject*> Objects{Asset("DirectRequiredMode")};
		auto Rejected = std::make_shared<FReadOnlyDirectTestToolkit>();
		EXPECT_FALSE(AssetEditorSubsystem->InitializeDirectToolkit(Rejected,
			{.AssetEditors = AssetEditorSubsystem, .Host = std::make_shared<FNonWindowToolkitHost>()}, Objects));
		EXPECT_TRUE(Durin::FToolkitManager::Get().GetToolkits(AssetEditorSubsystem).empty());
		auto Accepted = std::make_shared<FReadOnlyDirectTestToolkit>();
		ASSERT_TRUE(AssetEditorSubsystem->InitializeDirectToolkit(Accepted, {.AssetEditors = AssetEditorSubsystem}, Objects));
		EXPECT_EQ(EToolkitMode::WorldCentric, Accepted->GetToolkitMode());
		EXPECT_TRUE(Accepted->CloseWindow(EAssetEditorCloseReason::AssetEditorHostClosed));
	}

	TEST_F(FAssetEditorLifecycleTests, FailedDirectAttachmentClosesTheCandidateAndPublishesNothing)
	{
		class FRejectingHost final : public FNonWindowToolkitHost
		{
		public:
			auto AttachToolkit(std::shared_ptr<FAssetEditorToolkit>) -> bool override { return false; }
		};
		auto* Definition = NewObject<FGenericEditorTestDefinition>();
		auto Registration = FAssetDefinitionRegistry::Get().RegisterAssetDefinition(*Definition);
		ASSERT_TRUE(Registration);
		auto Toolkit = std::make_shared<FReadOnlyDirectTestToolkit>();
		EXPECT_FALSE(Toolkit->IsEditorOpen());
		EXPECT_FALSE(Toolkit->SaveCurrent());
		auto* Object = Asset("FailedDirect");
		const std::vector<DObject*> Objects{Object};
		EXPECT_FALSE(AssetEditorSubsystem->InitializeDirectToolkit(Toolkit,
			{.AssetEditors = AssetEditorSubsystem, .Host = std::make_shared<FRejectingHost>()}, Objects));
		EXPECT_TRUE(Toolkit->IsClosed());
		EXPECT_FALSE(Toolkit->SaveCurrent());
		EXPECT_TRUE(Durin::Testing::GetReflectedEditors(AssetEditorSubsystem).empty());
		EXPECT_TRUE(Durin::FToolkitManager::Get().GetToolkits(AssetEditorSubsystem).empty());
		EXPECT_TRUE(AssetEditorSubsystem->GetAllOpenEditors().empty());
	}

	TEST_F(FAssetEditorLifecycleTests, DirectToolkitRetainsWithdrawnProviderWithoutCreatingAReflectedEditor)
	{
		auto* Definition = NewObject<FGenericEditorTestDefinition>();
		auto Registration = FAssetDefinitionRegistry::Get().RegisterAssetDefinition(*Definition);
		ASSERT_TRUE(Registration);
		const FObjectKey Provider(Definition);
		std::shared_ptr<FReadOnlyDirectTestToolkit> Toolkit;
		std::vector<FAssetEditorEvent> Events;
		auto Subscription = AssetEditorSubsystem->Subscribe([&](const auto& Event) { Events.push_back(Event); });
		Definition->OpenOverride = [&](const FAssetOpenArgs& Args) {
			Toolkit = std::make_shared<FReadOnlyDirectTestToolkit>();
			std::vector<DObject*> Objects;
			for (const auto& Target : Args.Assets) Objects.push_back(Args.LoadAsset(Target));
			const bool Opened = AssetEditorSubsystem->InitializeDirectToolkit(Toolkit, Args, Objects);
			return Opened ? EAssetCommandResult::Handled : EAssetCommandResult::Unhandled;
		};
		auto* Object = Asset("DirectProvider");
		FSoftObjectPath Path; ASSERT_TRUE(FSoftObjectPath::TryCreate(Object->GetObjectPath(), Path));
		const auto SemanticHost = std::make_shared<FNonWindowToolkitHost>();
		ASSERT_TRUE(AssetEditorSubsystem->OpenAssets({.AssetEditors = AssetEditorSubsystem,
			.Assets = {{Path, Object->GetClass()->GetQualifiedName().ToString()}}, .Host = SemanticHost}));
		ASSERT_TRUE(Toolkit);
		EXPECT_TRUE(Durin::Testing::GetReflectedEditors(AssetEditorSubsystem).empty());
		EXPECT_EQ(nullptr, Toolkit->GetOwningAssetEditor());
		EXPECT_EQ(Toolkit.get(), AssetEditorSubsystem->FindEditorForAsset(Object, false));
		EXPECT_EQ(Toolkit, AssetEditorSubsystem->GetActiveAssetToolkit());
		Registration.Reset();
		CollectGarbage(Durin::EObjectFlags::Standalone);
		EXPECT_EQ(Definition, Provider.ResolveObjectPtr());
		EXPECT_TRUE(Toolkit->IsEditorOpen());
		TickHost();
		EXPECT_EQ(0, Toolkit->ActiveTicks);
		EXPECT_TRUE(SemanticHost->RequestClose());
		EXPECT_TRUE(Durin::FToolkitManager::Get().GetToolkits(AssetEditorSubsystem).empty());
		EXPECT_TRUE(AssetEditorSubsystem->GetAllOpenEditors().empty());
		for (const auto& Event : Events)
			if (Event.Type == EAssetEditorEvent::Opened || Event.Type == EAssetEditorEvent::Focused || Event.Type == EAssetEditorEvent::Closed)
				EXPECT_EQ(Toolkit->GetInstanceId(), Event.InstanceId);
		EXPECT_FALSE(Toolkit->SaveCurrent());
		Toolkit.reset();
		CollectGarbage(Durin::EObjectFlags::Standalone);
		EXPECT_EQ(nullptr, Provider.ResolveObjectPtr());
	}

	TEST_F(FAssetEditorLifecycleTests, DirectToolkitRestoreReopensAssetsAsPrimaryEditors)
	{
		auto* Definition = NewObject<FGenericEditorTestDefinition>();
		auto Registration = FAssetDefinitionRegistry::Get().RegisterAssetDefinition(*Definition);
		ASSERT_TRUE(Registration);
		Definition->OpenOverride = [&](const FAssetOpenArgs& Args) {
			auto Toolkit = std::make_shared<FReadOnlyDirectTestToolkit>();
			std::vector<DObject*> Objects;
			for (const auto& Target : Args.Assets) Objects.push_back(Args.LoadAsset(Target));
			const bool Opened = AssetEditorSubsystem->InitializeDirectToolkit(Toolkit, Args, Objects);
			return Opened ? EAssetCommandResult::Handled : EAssetCommandResult::Unhandled;
		};
		std::vector<FAssetOpenTarget> Targets;
		for (const auto* Name : {"DirectRestoreA", "DirectRestoreB"})
		{
			auto* Object = Asset(Name); FSoftObjectPath Path;
			ASSERT_TRUE(FSoftObjectPath::TryCreate(Object->GetObjectPath(), Path));
			Targets.push_back({Path, Object->GetClass()->GetQualifiedName().ToString()});
		}
		ASSERT_TRUE(SavePackage(Package.Get()));
		ASSERT_TRUE(AssetEditorSubsystem->OpenAssets({.AssetEditors = AssetEditorSubsystem, .Assets = Targets,
			.OpenMethod = EAssetOpenMethod::View, .ToolkitMode = EToolkitMode::WorldCentric,
			.InstanceRole = "Inspect", .bPrimary = false,
			.bCreateSingleEditor = true}));
		ASSERT_TRUE(AssetEditorSubsystem->OpenAssets({.AssetEditors = AssetEditorSubsystem, .Assets = {Targets.front()}}));
		ASSERT_EQ(2u, Durin::FToolkitManager::Get().GetToolkits(AssetEditorSubsystem).size());
		EXPECT_TRUE(Durin::Testing::GetReflectedEditors(AssetEditorSubsystem).empty());
		const auto Captured = AssetEditorSubsystem->CaptureEditorState();
		ASSERT_EQ(3u, Captured.size());
		EXPECT_EQ(EAssetOpenMethod::View, Captured.front().Method);
		EXPECT_EQ(Targets.front().AssetPath, Captured.front().AssetPath);
		const auto Earlier = Durin::FToolkitManager::Get().GetToolkits(AssetEditorSubsystem).front();
		const auto PreviousActivation = Earlier->GetLastActivationTime();
		ASSERT_TRUE(AssetEditorSubsystem->ActivateAssetToolkit(*Earlier));
		EXPECT_GT(Earlier->GetLastActivationTime(), PreviousActivation);
		ASSERT_TRUE(AssetEditorSubsystem->CloseAllAssetEditors());
		ASSERT_TRUE(AssetEditorSubsystem->RestoreEditorState(Captured));
		const auto Restored = Durin::FToolkitManager::Get().GetToolkits(AssetEditorSubsystem);
		ASSERT_EQ(3u, Restored.size());
		for (const auto& Toolkit : Restored)
		{
			EXPECT_EQ(1u, Toolkit->GetEditingObjects().size());
			EXPECT_EQ(EToolkitMode::Standalone, Toolkit->GetToolkitMode());
			EXPECT_TRUE(Toolkit->IsPrimaryEditor());
			EXPECT_TRUE(Toolkit->GetInstanceKey().empty());
		}
		EXPECT_TRUE(AssetEditorSubsystem->CloseAllAssetEditors());
	}

	TEST_F(FAssetEditorLifecycleTests, LifecyclePublishesCommittedAssociationsAndAllowsReentrantClose)
	{
		std::vector<EAssetEditorEvent> Events;
		DAssetEditor* Other = Open({Asset("OtherLifecycle")});
		ASSERT_NE(nullptr, Other);
		auto Subscription = AssetEditorSubsystem->Subscribe([&](const FAssetEditorEvent& Event) {
			Events.push_back(Event.Type);
			if (Event.Type == EAssetEditorEvent::Opened && Other) { auto* Closing = std::exchange(Other, nullptr); Closing->CloseWindow(EAssetEditorCloseReason::CloseAllAssetEditors); }
			if (Event.Type == EAssetEditorEvent::AssetRemoved)
				EXPECT_TRUE(AssetEditorSubsystem->FindEditorsForAsset(Event.Target.AssetPath.IsValid() ? FAssetOpenArgs{}.LoadAsset(Event.Target) : nullptr).empty());
		});
		auto* EditorInstance = Open({Asset("Lifecycle")});
		ASSERT_NE(nullptr, EditorInstance);
		EXPECT_EQ(1u, Durin::Testing::GetReflectedEditors(AssetEditorSubsystem).size());
		EXPECT_EQ(EAssetEditorEvent::Opened, Events.front());
		Subscription.Reset();
		const auto Count = Events.size();
		EditorInstance->CloseWindow(EAssetEditorCloseReason::CloseAllAssetEditors);
		EXPECT_EQ(Count, Events.size());
	}

	TEST_F(FAssetEditorLifecycleTests, GroupDispatchCreatesOnceAndOrdinaryBatchKeepsIndividualEditors)
	{
		auto* Definition = NewObject<FGenericEditorTestDefinition>();
		auto Registration = FAssetDefinitionRegistry::Get().RegisterAssetDefinition(*Definition);
		auto* A = Asset("BatchA"); auto* B = Asset("BatchB");
		FSoftObjectPath PathA, PathB;
		ASSERT_TRUE(FSoftObjectPath::TryCreate(A->GetObjectPath(), PathA));
		ASSERT_TRUE(FSoftObjectPath::TryCreate(B->GetObjectPath(), PathB));
		const std::vector<FAssetOpenTarget> Targets{{PathA, "Durin::DObject"}, {PathB, "Durin::DObject"}, {PathA, "Durin::DObject"}};
		int Calls = 0;
		Definition->OpenOverride = [&](const FAssetOpenArgs& Args) {
			++Calls; EXPECT_EQ(2u, Args.Assets.size());
			return Definition->DAssetDefinitionDefault::OpenAssets(Args);
		};
		ASSERT_TRUE(AssetEditorSubsystem->OpenAssets({.AssetEditors = AssetEditorSubsystem, .Assets = Targets, .bCreateSingleEditor = true}));
		EXPECT_EQ(1, Calls);
		ASSERT_EQ(1u, Durin::Testing::GetReflectedEditors(AssetEditorSubsystem).size());
		EXPECT_EQ(2u, Durin::Testing::GetReflectedEditors(AssetEditorSubsystem).front()->GetEditingObjects().size());
		ASSERT_TRUE(AssetEditorSubsystem->CloseAllAssetEditors());
		ASSERT_TRUE(AssetEditorSubsystem->OpenAssets({.AssetEditors = AssetEditorSubsystem, .Assets = Targets}));
		EXPECT_EQ(2, Calls);
		EXPECT_EQ(2u, Durin::Testing::GetReflectedEditors(AssetEditorSubsystem).size());
	}

	TEST_F(FAssetEditorLifecycleTests, MixedDefinitionGroupExecutesOnceAndInvalidGroupsPublishNothing)
	{
		auto* First = NewObject<FGenericEditorTestDefinition>();
		auto* Second = NewObject<FGenericEditorTestDefinition>();
		Second->AssetClassPath = FLifecycleTestEditor::StaticClass()->GetQualifiedName().ToString();
		auto RegistrationA = FAssetDefinitionRegistry::Get().RegisterAssetDefinition(*First);
		auto RegistrationB = FAssetDefinitionRegistry::Get().RegisterAssetDefinition(*Second);
		ASSERT_TRUE(RegistrationA); ASSERT_TRUE(RegistrationB);
		auto* A = Asset("MixedA");
		auto* B = NewObject<FLifecycleTestEditor>(Package.Get(), "MixedB");
		FSoftObjectPath PathA, PathB, Missing;
		ASSERT_TRUE(FSoftObjectPath::TryCreate(A->GetObjectPath(), PathA));
		ASSERT_TRUE(FSoftObjectPath::TryCreate(B->GetObjectPath(), PathB));
		ASSERT_TRUE(FSoftObjectPath::TryCreate("/AssetEditorLifecycle/Missing.Asset", Missing));
		int Calls = 0;
		First->OpenOverride = [&](const FAssetOpenArgs& Args) { ++Calls; return First->DAssetDefinitionDefault::OpenAssets(Args); };
		Second->OpenOverride = [&](const FAssetOpenArgs&) { ADD_FAILURE() << "Grouped selection must execute once"; return EAssetCommandResult::Unhandled; };
		FAssetOpenArgs Args{.AssetEditors = AssetEditorSubsystem, .Assets = {{PathA, First->AssetClassPath}, {PathB, Second->AssetClassPath}}, .bCreateSingleEditor = true};
		ASSERT_TRUE(AssetEditorSubsystem->OpenAssets(Args));
		EXPECT_EQ(1, Calls); EXPECT_EQ(1u, Durin::Testing::GetReflectedEditors(AssetEditorSubsystem).size());
		ASSERT_TRUE(AssetEditorSubsystem->CloseAllAssetEditors());
		Second->EditorClassOverride = FLifecycleTestEditor::StaticClass();
		EXPECT_FALSE(AssetEditorSubsystem->OpenAssets(Args));
		EXPECT_TRUE(Durin::Testing::GetReflectedEditors(AssetEditorSubsystem).empty());
		Args.Assets[1] = {Missing, First->AssetClassPath};
		const auto MissingResult = AssetEditorSubsystem->OpenAssets(Args);
		EXPECT_FALSE(MissingResult);
		EXPECT_TRUE(Durin::Testing::GetReflectedEditors(AssetEditorSubsystem).empty());
	}

	TEST_F(FAssetEditorLifecycleTests, StartupLevelObservationRequiresAnActualWorld)
	{
		auto* World = NewObject<DWorld>(Package.Get(), "InitialLevel");
			FSoftObjectPath Path;
		ASSERT_TRUE(FSoftObjectPath::TryCreate(World->GetObjectPath(), Path));
		FEditorEngineTestAccess::SetInitialLevelPath(*Host, Path);
		FEditorEngineTestAccess::SetStartupState(*Host, EHostStartupState::Ready);
		std::string Error;
		EXPECT_EQ(EHostStartupState::Failed, Host->QueryAutomationStartup(Error));
		EXPECT_FALSE(Error.empty());
		ASSERT_TRUE(World->InitWorld({.Type = EWorldType::Editor, .Host = Host.Get()}));
		FEditorEngineTestAccess::SetEditorWorld(*Host, World);
		// Loading succeeded; first-frame presentation remains a separate startup gate.
		EXPECT_EQ(EHostStartupState::Pending, Host->QueryAutomationStartup(Error));
		EXPECT_TRUE(Error.empty());
		World->CleanupWorld();
	FEditorEngineTestAccess::SetEditorWorld(*Host, nullptr);
		EXPECT_EQ(EHostStartupState::Failed, Host->QueryAutomationStartup(Error));
	}

	TEST_F(FAssetEditorLifecycleTests, ConfiguredEditorInitializationAndSharedHostHaveOneOwner)
	{
		const auto SharedHost = std::make_shared<FNonWindowToolkitHost>(EToolkitMode::WorldCentric);
		AssetEditorSubsystem->SetToolkitHostFactory([&](const FAssetOpenArgs&) { return SharedHost; });
		auto* A = NewObject<FLifecycleTestEditor>(Host.Get(), {});
		FAssetEditorInitArgs Args{.OpenArgs = {.AssetEditors = AssetEditorSubsystem, .ToolkitMode = EToolkitMode::WorldCentric}, .Assets = {Asset("OwnerA")}};
		ASSERT_EQ(A, AssetEditorSubsystem->InitializeAssetEditor(*A, Args));
		EXPECT_EQ(nullptr, AssetEditorSubsystem->InitializeAssetEditor(*A, Args));
		auto* B = Open({Asset("OwnerB")}, EAssetOpenMethod::Edit, true, {}, {}, EToolkitMode::WorldCentric);
		ASSERT_NE(nullptr, B);
		EXPECT_EQ(A->GetToolkitHost(), B->GetToolkitHost());
		ASSERT_TRUE(A->CloseWindow(EAssetEditorCloseReason::AssetEditorHostClosed));
		EXPECT_EQ(SharedHost, B->GetToolkitHost());
		EXPECT_TRUE(SharedHost->IsAvailable()); EXPECT_FALSE(B->IsClosed());
		auto* Foreign = NewObject<FLifecycleTestEditor>();
		EXPECT_EQ(nullptr, AssetEditorSubsystem->InitializeAssetEditor(*Foreign, Args));
	}

	TEST_F(FAssetEditorLifecycleTests, DirectAdmissionResolvesDefinitionRequirementsBeforeCreatingToolkit)
	{
		auto* Definition = NewObject<FGenericEditorTestDefinition>();
		Definition->RequiredMode = EToolkitMode::WorldCentric;
		auto Registration = FAssetDefinitionRegistry::Get().RegisterAssetDefinition(*Definition);
		int Created = 0;
		FLifecycleTestEditor::Factory = [&] { ++Created; return std::make_shared<FLifecycleTestToolkit>(); };
		auto* A = Asset("RequiredHost");
		EXPECT_EQ(nullptr, Open({A}, EAssetOpenMethod::Edit, true, std::make_shared<FNonWindowToolkitHost>()));
		EXPECT_EQ(0, Created);
		auto* EditorInstance = Open({A}); ASSERT_NE(nullptr, EditorInstance);
		EXPECT_EQ(EToolkitMode::WorldCentric, EditorInstance->GetToolkitMode()); EXPECT_EQ(1, Created);
		EXPECT_EQ(nullptr, Open({Asset("InvalidMethod")}, static_cast<EAssetOpenMethod>(255)));
		EXPECT_EQ(1, Created);
	}

	TEST_F(FAssetEditorLifecycleTests, RepeatedOpenReusesTheToolkitInEachHostMode)
	{
		auto* Definition = NewObject<FGenericEditorTestDefinition>();
		auto Registration = FAssetDefinitionRegistry::Get().RegisterAssetDefinition(*Definition);
		ASSERT_TRUE(Registration);
		auto* Object = Asset("RepeatedOpen");
		FSoftObjectPath Path;
		ASSERT_TRUE(FSoftObjectPath::TryCreate(Object->GetObjectPath(), Path));
		for (const auto Mode : {EToolkitMode::Standalone, EToolkitMode::WorldCentric})
		{
			const FAssetOpenArgs Args{.AssetEditors = AssetEditorSubsystem,
				.Assets = {{Path, Object->GetClass()->GetQualifiedName().ToString()}}, .ToolkitMode = Mode};
			ASSERT_TRUE(AssetEditorSubsystem->OpenAssets(Args));
			const auto Toolkits = FToolkitManager::Get().GetToolkits(AssetEditorSubsystem);
			ASSERT_EQ(1u, Toolkits.size());
			EXPECT_EQ(Mode, Toolkits.front()->GetToolkitMode());
			ASSERT_TRUE(AssetEditorSubsystem->OpenAssets(Args));
			EXPECT_EQ(Toolkits, FToolkitManager::Get().GetToolkits(AssetEditorSubsystem));
			ASSERT_TRUE(AssetEditorSubsystem->CloseAllAssetEditors());
		}
	}

	TEST_F(FAssetEditorLifecycleTests, CaptureOnlyIncludesAssetsPublishedOnDisk)
	{
		auto* Saved = Asset("SavedAsset");
		ASSERT_TRUE(SavePackage(Package.Get()));
		auto* Unsaved = Asset("UnsavedSibling");
		ASSERT_NE(nullptr, Open({Saved, Unsaved}));
		const auto Captured = AssetEditorSubsystem->CaptureEditorState();
		ASSERT_EQ(1u, Captured.size());
		EXPECT_EQ(Saved->GetObjectPath(), Captured.front().AssetPath.ToString());
		ASSERT_TRUE(SavePackage(Package.Get()));
		EXPECT_EQ(2u, AssetEditorSubsystem->CaptureEditorState().size());
	}

	TEST_F(FAssetEditorLifecycleTests, RestorationResolvesCurrentRegistryType)
	{
		auto* Definition = NewObject<FGenericEditorTestDefinition>();
		auto Registration = FAssetDefinitionRegistry::Get().RegisterAssetDefinition(*Definition);
		ASSERT_TRUE(Registration);
		auto* Original = Asset("RegistryTypedAsset");
		const auto Saved = SavePackageDetailed(Package.Get());
		ASSERT_TRUE(Saved) << (Saved.Error ? Saved.Error->ToString() : "");
		FSoftObjectPath Path;
		ASSERT_TRUE(FSoftObjectPath::TryCreate(Original->GetObjectPath(), Path));
		const auto ClassName = Original->GetClass()->GetQualifiedName().ToString();
		ASSERT_TRUE(AssetEditorSubsystem->OpenAssets({.AssetEditors = AssetEditorSubsystem,
			.Assets = {{Path, ClassName}}, .OpenMethod = EAssetOpenMethod::View}));
		const auto Captured = AssetEditorSubsystem->CaptureEditorState();
		ASSERT_EQ(1u, Captured.size());
		ASSERT_TRUE(AssetEditorSubsystem->CloseAllAssetEditors());
		const auto PackagePath = Package->GetPackagePathIdentity();
		Package.Reset();
		const auto Unloaded = UnloadPackage(PackagePath);
		ASSERT_TRUE(Unloaded) << Unloaded.error();
		std::string OpenedClass;
		Definition->OpenOverride = [&](const FAssetOpenArgs& Args) {
			OpenedClass = Args.Assets.front().AssetClassName;
			return Definition->DAssetDefinitionDefault::OpenAssets(Args);
		};
		ASSERT_TRUE(AssetEditorSubsystem->RestoreEditorState(Captured));
		EXPECT_EQ(ClassName, OpenedClass);
		Package.Reset(FindPackage(PackagePath.ToString()));
		ASSERT_TRUE(Package);
		EXPECT_EQ(ClassName, AssetEditorSubsystem->GetActiveAssetToolkit()->GetEditingObjects().front()->GetClass()->GetQualifiedName().ToString());
	}

	TEST_F(FAssetEditorLifecycleTests, RestoreRoundTripsAssetListAndViewAndReportsMissingItems)
	{
		auto* Definition = NewObject<FGenericEditorTestDefinition>();
		auto Registration = FAssetDefinitionRegistry::Get().RegisterAssetDefinition(*Definition);
		ASSERT_TRUE(Registration);
		auto* A = Asset("RestoreA"); auto* B = Asset("RestoreB");
		FSoftObjectPath PathA, PathB, MissingPath;
		ASSERT_TRUE(FSoftObjectPath::TryCreate(A->GetObjectPath(), PathA));
		ASSERT_TRUE(FSoftObjectPath::TryCreate(B->GetObjectPath(), PathB));
		ASSERT_TRUE(FSoftObjectPath::TryCreate("/AssetEditorLifecycle/Missing.Missing", MissingPath));
		const FAssetOpenTarget TargetA{PathA, A->GetClass()->GetQualifiedName().ToString()};
		const FAssetOpenTarget TargetB{PathB, B->GetClass()->GetQualifiedName().ToString()};
		ASSERT_TRUE(SavePackage(Package.Get()));
		ASSERT_TRUE(AssetEditorSubsystem->OpenAssets({.AssetEditors = AssetEditorSubsystem,
			.Assets = {TargetA, TargetB}, .OpenMethod = EAssetOpenMethod::View,
			.ToolkitMode = EToolkitMode::WorldCentric,
			.InstanceRole = "RestoreInspection", .bPrimary = false, .bCreateSingleEditor = true}));
		ASSERT_EQ(1u, Durin::Testing::GetReflectedEditors(AssetEditorSubsystem).size());
		EXPECT_EQ(2u, Durin::Testing::GetReflectedEditors(AssetEditorSubsystem).front()->GetEditingObjects().size());
		const auto Path = (Testing::GetTestWorkDirectory() / "AssetEditorRestore.yaml").generic_string();
		ASSERT_TRUE(AssetEditorSubsystem->SaveEditorState(Path));
		FYamlDocument Saved;
		ASSERT_TRUE(Saved.LoadFromFile(Path));
		EXPECT_EQ(2, Saved.GetRootView().GetView("Version").GetInt());
		const auto Nodes = Saved.GetRootView().GetView("OpenAssets");
		ASSERT_EQ(2u, Nodes.Num());
		EXPECT_FALSE(Nodes.GetView(size_t{0}).GetView("Class").IsValid());
		const auto RecentNodes = Saved.GetRootView().GetView("Recent");
		ASSERT_EQ(2u, RecentNodes.Num());
		EXPECT_FALSE(RecentNodes.GetView(size_t{0}).GetView("Class").IsValid());
		ASSERT_TRUE(AssetEditorSubsystem->CloseAllAssetEditors());
		const auto PackagePath = Package->GetPackagePathIdentity();
		Package.Reset();
		ASSERT_TRUE(UnloadPackage(PackagePath));
		ASSERT_TRUE(AssetEditorSubsystem->LoadEditorState(Path));
		Package.Reset(FindPackage(PackagePath.ToString()));
		ASSERT_TRUE(Package);
		const auto Restored = AssetEditorSubsystem->CaptureEditorState();
		ASSERT_EQ(2u, Restored.size());
		for (const auto& Toolkit : FToolkitManager::Get().GetToolkits(AssetEditorSubsystem))
		{
			EXPECT_EQ(EAssetOpenMethod::View, Toolkit->GetOpenMethod());
			EXPECT_EQ(EToolkitMode::Standalone, Toolkit->GetToolkitMode());
			EXPECT_TRUE(Toolkit->GetInstanceKey().empty());
			EXPECT_TRUE(Toolkit->IsPrimaryEditor());
		}
		const std::vector<FAssetEditorRestoreEntry> Mixed{{.AssetPath = PathA}, {.AssetPath = MissingPath}};
		const auto Result = AssetEditorSubsystem->RestoreEditorState(Mixed);
		EXPECT_FALSE(Result);
		EXPECT_FALSE(Durin::FToolkitManager::Get().GetToolkits(AssetEditorSubsystem).empty());
		EXPECT_TRUE(AssetEditorSubsystem->CloseAllAssetEditors());
		Saved.GetMutableRoot().SetChildValue("Version", 0);
		ASSERT_TRUE(Saved.SaveToFile(Path));
		EXPECT_TRUE(AssetEditorSubsystem->LoadEditorState(Path));
		EXPECT_TRUE(FToolkitManager::Get().GetToolkits(AssetEditorSubsystem).empty());
		Saved.GetMutableRoot().SetChildValue("Version", 2);
		ASSERT_TRUE(Saved.SaveToFile(Path));
		Registration.Reset();
		const auto MissingProvider = AssetEditorSubsystem->LoadEditorState(Path);
		EXPECT_FALSE(MissingProvider);
		EXPECT_TRUE(Durin::Testing::GetReflectedEditors(AssetEditorSubsystem).empty());
		FYamlDocument Snapshot;
		ASSERT_TRUE(Snapshot.LoadFromFile(Path));
		Snapshot.GetMutableRoot().SetChildValue("Project", "AnotherProject.dproject");
		ASSERT_TRUE(Snapshot.SaveToFile(Path));
		const auto WrongProject = AssetEditorSubsystem->LoadEditorState(Path);
		EXPECT_FALSE(WrongProject);
	}

	TEST_F(FAssetEditorLifecycleTests, RestorationUsesOrdinaryFocusWithoutRefocusingOnLaterTicks)
	{
		auto* Definition = NewObject<FGenericEditorTestDefinition>();
		auto Registration = FAssetDefinitionRegistry::Get().RegisterAssetDefinition(*Definition);
		ASSERT_TRUE(Registration);
		auto* Object = Asset("OrdinaryRestoreFocus");
		FSoftObjectPath Path; ASSERT_TRUE(FSoftObjectPath::TryCreate(Object->GetObjectPath(), Path));
		ASSERT_TRUE(SavePackage(Package.Get()));
		const std::vector<FAssetEditorRestoreEntry> Entries{{.AssetPath = Path},
			{.AssetPath = Path, .Method = EAssetOpenMethod::View}};
		ASSERT_TRUE(AssetEditorSubsystem->RestoreEditorState(Entries));
		auto* Edit = Durin::Testing::FindReflectedEditor(AssetEditorSubsystem, Object, EAssetOpenMethod::Edit);
		auto* View = Durin::Testing::FindReflectedEditor(AssetEditorSubsystem, Object, EAssetOpenMethod::View);
		ASSERT_NE(nullptr, Edit); ASSERT_NE(nullptr, View);
		EXPECT_EQ(View->GetToolkit(), AssetEditorSubsystem->GetActiveAssetToolkit());
		Edit->FocusWindow();
		TickHost();
		EXPECT_EQ(Edit->GetToolkit(), AssetEditorSubsystem->GetActiveAssetToolkit());
		TickHost();
		EXPECT_EQ(Edit->GetToolkit(), AssetEditorSubsystem->GetActiveAssetToolkit());
	}

	TEST_F(FAssetEditorLifecycleTests, HostFactoryIsEditorLocalAndFailedPresentationDoesNotPublish)
	{
		int Created = 0;
		std::vector<std::shared_ptr<IToolkitHost>> PresentationHosts;
		AssetEditorSubsystem->SetToolkitHostFactory([&](const FAssetOpenArgs& Args) -> std::shared_ptr<IToolkitHost> {
			++Created;
			if (Args.ToolkitMode == EToolkitMode::WorldCentric) return nullptr;
			auto Presentation = std::make_shared<FNonWindowToolkitHost>();
			PresentationHosts.push_back(Presentation);
			return Presentation;
		});
		EXPECT_EQ(nullptr, Open({Asset("NoWorldHost")}, EAssetOpenMethod::Edit, true, {}, {}, EToolkitMode::WorldCentric));
		EXPECT_TRUE(Durin::Testing::GetReflectedEditors(AssetEditorSubsystem).empty());
		ASSERT_NE(nullptr, Open({Asset("HasStandaloneHost")}));
		EXPECT_EQ(2, Created);
		EXPECT_EQ(1u, AssetEditorSubsystem->GetAllOpenEditors().size());
		AssetEditorSubsystem->SetToolkitHostFactory({});
	}

	TEST_F(FAssetEditorLifecycleTests, FallbackHostsAreReclaimedAfterClose)
	{
		auto* First = Open({Asset("FallbackFirst")});
		auto* Second = Open({Asset("FallbackSecond")});
		ASSERT_NE(nullptr, First);
		ASSERT_NE(nullptr, Second);
		std::weak_ptr<IToolkitHost> FirstHost = First->GetToolkitHost();
		std::weak_ptr<IToolkitHost> SecondHost = Second->GetToolkitHost();
		TickHost();
		EXPECT_FALSE(FirstHost.expired());
		EXPECT_FALSE(SecondHost.expired());
		ASSERT_TRUE(First->CloseWindow(EAssetEditorCloseReason::AssetEditorHostClosed));
		TickHost();
		EXPECT_TRUE(FirstHost.expired());
		EXPECT_FALSE(SecondHost.expired());
		ASSERT_TRUE(Second->CloseWindow(EAssetEditorCloseReason::AssetEditorHostClosed));
		TickHost();
		EXPECT_TRUE(SecondHost.expired());
	}

	TEST_F(FAssetEditorLifecycleTests, FailedInitializationDoesNotRetainAnUnusedFallbackHost)
	{
		class FRejectingToolkit final : public FLifecycleTestToolkit
		{
		public:
			explicit FRejectingToolkit(std::weak_ptr<IToolkitHost>& InHost) : ObservedHost(InHost) {}
			auto OnOpenAsset(DObject&) -> bool override
			{ ObservedHost = GetToolkitHost(); return false; }
			std::weak_ptr<IToolkitHost>& ObservedHost;
		};
		std::weak_ptr<IToolkitHost> UnusedHost;
		FLifecycleTestEditor::Factory = [&] { return std::make_shared<FRejectingToolkit>(UnusedHost); };
		const auto* Failed = Open({Asset("RejectedFallbackDocument")});
		FLifecycleTestEditor::Factory = {};
		EXPECT_EQ(nullptr, Failed);
		EXPECT_FALSE(UnusedHost.expired());
		TickHost();
		EXPECT_TRUE(UnusedHost.expired());
		EXPECT_TRUE(FToolkitManager::Get().GetToolkits(AssetEditorSubsystem).empty());
	}

	TEST_F(FAssetEditorLifecycleTests, ReflectedAndDirectEditorFamiliesHaveDistinctIdentities)
	{
		auto* Object = Asset("SharedToolkitId");
		auto* Reflected = Open({Object});
		ASSERT_NE(nullptr, Reflected);
		const auto Direct = std::make_shared<FReadOnlyDirectTestToolkit>();
		ASSERT_EQ(Reflected->GetToolkit()->GetToolkitId(), Direct->GetToolkitId());
		const std::vector<DObject*> Assets{Object};
		ASSERT_TRUE(AssetEditorSubsystem->InitializeDirectToolkit(Direct,
			{.AssetEditors = AssetEditorSubsystem}, Assets));
		EXPECT_EQ(nullptr, Open({Object}));
		const auto Duplicate = std::make_shared<FReadOnlyDirectTestToolkit>();
		EXPECT_FALSE(AssetEditorSubsystem->InitializeDirectToolkit(Duplicate,
			{.AssetEditors = AssetEditorSubsystem}, Assets));
		EXPECT_EQ(2u, FToolkitManager::Get().GetToolkits(AssetEditorSubsystem).size());
	}

	TEST_F(FAssetEditorLifecycleTests, DefaultDefinitionCreatesAndReusesGenericEditAndViewEditors)
	{
		auto* Definition = NewObject<FGenericEditorTestDefinition>();
		auto Registration = FAssetDefinitionRegistry::Get().RegisterAssetDefinition(*Definition);
		ASSERT_TRUE(Registration);
		auto* Object = Asset("GenericAsset");
		FSoftObjectPath Path;
		ASSERT_TRUE(FSoftObjectPath::TryCreate(Object->GetObjectPath(), Path));
		FAssetOpenArgs Args{.AssetEditors = AssetEditorSubsystem, .Assets = {{Path, Object->GetClass()->GetQualifiedName().ToString()}}, .OpenMethod = EAssetOpenMethod::View};
		const auto Flags = Object->GetObjectFlags();
		ASSERT_TRUE(AssetEditorSubsystem->OpenAssets(Args));
		auto* View = Durin::Testing::FindReflectedEditor(AssetEditorSubsystem, Object, EAssetOpenMethod::View);
		ASSERT_NE(nullptr, View);
		EXPECT_EQ("GenericAssetEditor", View->GetEditorName().ToString());
		EXPECT_TRUE(View->GetToolkit()->UsesNativeWindow());
		EXPECT_EQ(Flags, Object->GetObjectFlags());
		EXPECT_FALSE(View->GetToolkit()->CanSaveCurrent());
		EXPECT_FALSE(View->GetToolkit()->SaveCurrent());
		EXPECT_TRUE(AssetEditorSubsystem->OpenAssets(Args));
		EXPECT_EQ(1u, Durin::Testing::GetReflectedEditors(AssetEditorSubsystem).size());
		Args.OpenMethod = EAssetOpenMethod::Edit;
		ASSERT_TRUE(AssetEditorSubsystem->OpenAssets(Args));
		auto* Edit = Durin::Testing::FindReflectedEditor(AssetEditorSubsystem, Object, EAssetOpenMethod::Edit);
		ASSERT_NE(nullptr, Edit);
		EXPECT_NE(View, Edit);
		EXPECT_TRUE(Edit->GetToolkit()->CanSaveCurrent());
		Package->MarkDirty();
		Package->MarkAsNewlyCreated();
		EXPECT_TRUE(Edit->GetToolkit()->RequestCloseAsset(*Object));
		EXPECT_FALSE(AssetEditorSubsystem->GetNextCloseToolkit());
		EXPECT_TRUE(Package->IsNewlyCreated());
		EXPECT_TRUE(Package->IsDirty());
		ASSERT_TRUE(AssetEditorSubsystem->OpenAssets(Args));
		Edit = Durin::Testing::FindReflectedEditor(AssetEditorSubsystem, Object, EAssetOpenMethod::Edit);
		ASSERT_NE(nullptr, Edit);
		EXPECT_TRUE(Edit->GetToolkit()->SaveCurrent());
		EXPECT_FALSE(Package->IsDirty());
		Package->MarkDirty();
		EXPECT_TRUE(Edit->CloseWindow(EAssetEditorCloseReason::AssetEditorHostClosed));
		EXPECT_TRUE(Package->IsDirty());
		EXPECT_FALSE(AssetEditorSubsystem->GetNextCloseToolkit());
		EXPECT_TRUE(View->CloseWindow(EAssetEditorCloseReason::AssetEditorHostClosed));
		EXPECT_TRUE(Durin::Testing::GetReflectedEditors(AssetEditorSubsystem).empty());
	}

	TEST_F(FAssetEditorLifecycleTests, GenericEditorPreventsEditsOnReadOnlyMount)
	{
		Testing::RegisterMountPointForTests("/AssetEditorLifecycle/", Testing::GetTestWorkDirectory().generic_string(), true, false);
		auto* Definition = NewObject<FGenericEditorTestDefinition>();
		auto Registration = FAssetDefinitionRegistry::Get().RegisterAssetDefinition(*Definition);
		ASSERT_TRUE(Registration);
		auto* Object = Asset("ReadOnlyWaves");
		FSoftObjectPath Path;
		ASSERT_TRUE(FSoftObjectPath::TryCreate(Object->GetObjectPath(), Path));
		const auto Flags = Object->GetObjectFlags();
		ASSERT_TRUE(AssetEditorSubsystem->OpenAssets({.AssetEditors = AssetEditorSubsystem,
			.Assets = {{Path, Object->GetClass()->GetQualifiedName().ToString()}}}));
		auto* Editor = Durin::Testing::FindReflectedEditor(AssetEditorSubsystem, Object, EAssetOpenMethod::Edit);
		ASSERT_NE(nullptr, Editor);
		EXPECT_EQ(Flags, Object->GetObjectFlags());
		EXPECT_TRUE(Editor->GetToolkit()->IsReadOnly());
		EXPECT_FALSE(Editor->GetToolkit()->CanSaveCurrent());
		EXPECT_FALSE(Editor->GetToolkit()->SaveCurrent());
	}

	TEST_F(FAssetEditorLifecycleTests, TransactionScopesRestoreTheirOwnerWithoutChangingTheProcessEditor)
	{
		const auto ProcessEditor = GEditor;
		const TStrongObjectPtr<DEditorEngine> Other(NewObject<DEditorEngine>());
		EXPECT_EQ(ProcessEditor, GetTransactionEditor());
		{
			FScopedEditorTransactionContext Scope(Other.Get());
			EXPECT_EQ(Other.Get(), GetTransactionEditor());
			EXPECT_EQ(ProcessEditor, GEditor);
			{
				FScopedEditorTransactionContext Nested(nullptr);
				EXPECT_EQ(nullptr, GetTransactionEditor());
			}
			EXPECT_EQ(Other.Get(), GetTransactionEditor());
		}
		EXPECT_EQ(ProcessEditor, GetTransactionEditor());
		FAssetEditorSession Documents;
		Documents.BindEditor(nullptr);
		EXPECT_EQ(nullptr, Documents.GetEditor());
		EXPECT_FALSE(Documents.CanUndo());
		MarkObjectHierarchyAsGarbage(Other.Get());
	}

	TEST_F(FAssetEditorLifecycleTests, SameTypeCreatesIndependentEditorsAndIndexesEachOnlyOnce)
	{
		auto* FirstAsset = Asset("First");
		auto* SecondAsset = Asset("Second");
		auto* First = Open({FirstAsset});
		auto* Second = Open({SecondAsset});
		ASSERT_NE(nullptr, First);
		ASSERT_NE(nullptr, Second);
		EXPECT_NE(First, Second);
		EXPECT_NE(First->GetToolkit(), Second->GetToolkit());
		EXPECT_NE(First->GetInstanceId(), Second->GetInstanceId());
		EXPECT_EQ(2u, AssetEditorSubsystem->GetAllOpenEditors().size());
		EXPECT_EQ(First, AssetEditorSubsystem->FindEditorForAsset(FirstAsset, false));
		EXPECT_EQ(Second, AssetEditorSubsystem->FindEditorForAsset(SecondAsset, false));
		EXPECT_EQ(1u, AssetEditorSubsystem->FindEditorsForAsset(FirstAsset).size());
	}

	TEST_F(FAssetEditorLifecycleTests, GroupedAndSecondaryEditorsDoNotAssumeOneDocumentPerInstance)
	{
		auto* A = Asset("A");
		auto* B = Asset("B");
		auto* Primary = Open({A, B});
		ASSERT_NE(nullptr, Primary);
		EXPECT_EQ(1u, AssetEditorSubsystem->GetAllOpenEditors().size());
		EXPECT_EQ(2u, Primary->GetEditingObjects().size());
		EXPECT_EQ(Primary, AssetEditorSubsystem->FindEditorForAsset(A, false));
		EXPECT_EQ(Primary, AssetEditorSubsystem->FindEditorForAsset(B, false));
		auto* Secondary = Open({A}, EAssetOpenMethod::Edit, false);
		ASSERT_NE(nullptr, Secondary);
		EXPECT_EQ(2u, AssetEditorSubsystem->FindEditorsForAsset(A).size());
		EXPECT_EQ(Primary, AssetEditorSubsystem->FindEditorForAsset(A, true));
		EXPECT_EQ(Primary->GetToolkit(), AssetEditorSubsystem->GetActiveAssetToolkit());
	}

	TEST_F(FAssetEditorLifecycleTests, ViewGuardsCommandsAndDoesNotPromptForAnotherEditorsDirtyAsset)
	{
		auto* EditorInstance = Open({Asset("A")}, EAssetOpenMethod::View);
		ASSERT_NE(nullptr, EditorInstance);
		auto Toolkit = std::dynamic_pointer_cast<FLifecycleTestToolkit>(EditorInstance->GetToolkit());
		ASSERT_TRUE(Toolkit);
		Toolkit->bDirty = true;
		EXPECT_TRUE(Toolkit->IsReadOnly());
		EXPECT_FALSE(Toolkit->CanSaveCurrent());
		EXPECT_FALSE(Toolkit->SaveCurrent());
		EXPECT_FALSE(Toolkit->CanUndo());
		EXPECT_FALSE(Toolkit->Undo());
		EXPECT_FALSE(Toolkit->SaveAsset(*Toolkit->GetActiveAsset()));
		EXPECT_FALSE(Toolkit->DiscardAsset(*Toolkit->GetActiveAsset()));
		EXPECT_EQ(0, Toolkit->Saves);
		EXPECT_EQ(0, Toolkit->Undos);
		EXPECT_TRUE(EditorInstance->CloseWindow(EAssetEditorCloseReason::AssetEditorHostClosed));
		EXPECT_TRUE(AssetEditorSubsystem->GetAllOpenEditors().empty());
	}

	TEST_F(FAssetEditorLifecycleTests, LastAssetClosesItsToolkitAndDirtyQueriesUseCurrentState)
	{
		auto* Object = Asset("HeadlessAsset");
		auto* EditorInstance = Open({Object});
		ASSERT_NE(nullptr, EditorInstance);
		const auto Toolkit = std::dynamic_pointer_cast<FLifecycleTestToolkit>(EditorInstance->GetToolkit());
		Toolkit->bDirty = true;
		EXPECT_TRUE(Toolkit->IsAssetDirty(*Object));
		Toolkit->bDirty = false;
		EXPECT_FALSE(Toolkit->IsAssetDirty(*Object));
		ASSERT_TRUE(Toolkit->RequestCloseAsset(*Object));
		EXPECT_TRUE(EditorInstance->IsClosed());
		EXPECT_TRUE(Durin::Testing::GetReflectedEditors(AssetEditorSubsystem).empty());
	}

	TEST_F(FAssetEditorLifecycleTests, CommandTargetSurvivesVetoButExpiresAcrossReactivation)
	{
		auto* First = Open({Asset("CommandA")});
		auto* Second = Open({Asset("CommandB")});
		ASSERT_TRUE(First && Second);
		const auto A = std::dynamic_pointer_cast<FLifecycleTestToolkit>(First->GetToolkit());
		const auto B = std::dynamic_pointer_cast<FLifecycleTestToolkit>(Second->GetToolkit());
		ASSERT_TRUE(A && B);
		ASSERT_EQ(AssetEditorSubsystem->GetActiveAssetToolkit(), B);
		const auto& Keys = B->GetHistoryCommands();
		const auto Menu = B->CaptureCommandTarget();
		B->bDirty = true;
		B->bCanDeactivate = false;
		EXPECT_FALSE(AssetEditorSubsystem->ActivateAssetToolkit(*A));
		EXPECT_TRUE(Menu());
		EXPECT_FALSE(A->GetHistoryCommands().Actions->CanExecuteAction(A->GetHistoryCommands().Save));
		EXPECT_TRUE(Keys.Actions->CanExecuteAction(Keys.Save, Menu));
		EXPECT_EQ(Keys.Actions->Dispatch(Keys.Save, Menu), EMonaCommandResult::Executed);
		EXPECT_EQ(B->Saves, 1);
		EXPECT_EQ(Keys.Actions->DispatchChord(Keys.Save->ActiveChord, true), EMonaCommandResult::Blocked);
		EXPECT_EQ(B->Saves, 1);
		EXPECT_EQ(Keys.Actions->DispatchChord(Keys.Undo->ActiveChord, false), EMonaCommandResult::Executed);
		EXPECT_EQ(B->Undos, 1);
		B->Deactivate = [&] {
			EXPECT_FALSE(AssetEditorSubsystem->ActivateAssetToolkit(*A));
			return true;
		};
		ASSERT_TRUE(AssetEditorSubsystem->ActivateAssetToolkit(*A));
		B->Deactivate = {};
		B->bCanDeactivate = true;
		ASSERT_TRUE(AssetEditorSubsystem->ActivateAssetToolkit(*B));
		EXPECT_FALSE(Menu());
		EXPECT_EQ(Keys.Actions->Dispatch(Keys.Undo, Menu), EMonaCommandResult::Blocked);
		EXPECT_EQ(B->Undos, 1);
		EXPECT_EQ(A->Undos, 0);
		EXPECT_TRUE(Keys.Actions->TryExecuteAction(Keys.Undo));
		EXPECT_EQ(B->Undos, 2);
	}

	TEST_F(FAssetEditorLifecycleTests, ExitSaveTraversesGroupedAssetsWithoutClosingTheToolkit)
	{
		auto* First = Asset("ExitFirst");
		auto* Second = Asset("ExitSecond");
		auto* Editor = Open({First, Second});
		ASSERT_NE(nullptr, Editor);
		const auto Toolkit = std::dynamic_pointer_cast<FLifecycleTestToolkit>(Editor->GetToolkit());
		Toolkit->DirtyAssets = {FObjectKey(First), FObjectKey(Second)};
		Toolkit->bCanDeactivate = false;
		EXPECT_FALSE(Toolkit->PrepareForExit());
		Toolkit->bCanDeactivate = true;
		Toolkit->bSaveSucceeds = false;
		EXPECT_FALSE(Toolkit->SaveForExit());
		EXPECT_EQ(Toolkit->GetUnsavedChanges().size(), 2u);
		Toolkit->bSaveSucceeds = true;
		EXPECT_TRUE(Toolkit->SaveForExit());
		EXPECT_TRUE(Toolkit->GetUnsavedChanges().empty());
		EXPECT_EQ(Toolkit->GetEditingObjects(), (std::vector<DObject*>{First, Second}));
		EXPECT_TRUE(Toolkit->IsEditorOpen());
	}

	TEST_F(FAssetEditorLifecycleTests, ShellQueriesCurrentDirtyAssetsWithoutTickPolling)
	{
		class FEditorFrame final : public IMainFrameModule
		{
		public:
			std::function<void()> Observe;
			auto CreateDefaultMainFrame(DEditorEngine&, std::shared_ptr<MWindow>) -> bool override { return true; }
			auto DestroyMainFrame() -> void override {}
			auto LoadWorkspaceModules() -> bool override { return true; }
			auto InitializeWorkspaces(std::string&) -> bool override { return true; }
			auto TickMainFrame(float) -> void override { Observe(); }
		};
		auto* EditorInstance = Open({Asset("ShellRefresh")});
		ASSERT_NE(nullptr, EditorInstance);
		const auto Toolkit = std::dynamic_pointer_cast<FLifecycleTestToolkit>(EditorInstance->GetToolkit());

		int Queries = 0;
		Toolkit->DirtyQuery = [&] { ++Queries; };
		Toolkit->bDirty = true;
		FEditorFrame Frame;
		int ShellTicks = 0;
		Frame.Observe = [&] {
			++ShellTicks;
			EXPECT_EQ(0, Queries);
			EXPECT_EQ(1u, Toolkit->GetUnsavedChanges().size());
		};
		auto* Previous = FEditorEngineTestAccess::BindMainFrameModule(*Host, &Frame);
		TickHost();
		FEditorEngineTestAccess::BindMainFrameModule(*Host, Previous);
		EXPECT_EQ(1, Queries);
		EXPECT_EQ(1, ShellTicks);
		Toolkit->DirtyQuery = {};
	}

	TEST_F(FAssetEditorLifecycleTests, DirtyQueryCanRequestShutdownWithoutClosingEditors)
	{
		auto* First = Open({Asset("RefreshShutdown")});
		auto* Later = Open({Asset("AfterRefreshShutdown")});
		ASSERT_NE(nullptr, First); ASSERT_NE(nullptr, Later);
		const auto Toolkit = std::dynamic_pointer_cast<FLifecycleTestToolkit>(First->GetToolkit());
		const auto LaterToolkit = std::dynamic_pointer_cast<FLifecycleTestToolkit>(Later->GetToolkit());
		int LaterQueries = 0;
		Toolkit->bDirty = true;
		LaterToolkit->DirtyQuery = [&] { ++LaterQueries; };
		Toolkit->DirtyQuery = [&] {
			Host->RequestShutdown();
			Host->ForceGarbageCollection();
			EXPECT_EQ(AssetEditorSubsystem, Host->GetEditorSubsystem<DAssetEditorSubsystem>());
			EXPECT_FALSE(First->IsClosed());
		};
		EXPECT_EQ(1u, Toolkit->GetUnsavedChanges().size());
		EXPECT_TRUE(Host->IsShutdownRequested());
		EXPECT_TRUE(IsGarbageCollectionRequested());
		EXPECT_EQ(0, LaterQueries);
		EXPECT_EQ(AssetEditorSubsystem, Host->GetEditorSubsystem<DAssetEditorSubsystem>());
		EXPECT_FALSE(First->IsClosed());
		Toolkit->DirtyQuery = {};
		LaterToolkit->DirtyQuery = {};
		Host->PreExit();
		EXPECT_TRUE(First->IsClosed());
		EXPECT_TRUE(Later->IsClosed());
	}

	TEST_F(FAssetEditorLifecycleTests, CloseCallbackCanCloseAnotherEditor)
	{
		auto* First = Open({Asset("ReentrantClose")});
		auto* Other = Open({Asset("OtherClose")});
		ASSERT_NE(nullptr, First); ASSERT_NE(nullptr, Other);
		const auto Toolkit = std::dynamic_pointer_cast<FLifecycleTestToolkit>(First->GetToolkit());
		Toolkit->CloseRequest = [&](DObject&) {
			EXPECT_TRUE(Other->CloseWindow(EAssetEditorCloseReason::CloseOtherEditors));
			return true;
		};
		EXPECT_TRUE(First->CloseWindow(EAssetEditorCloseReason::CloseAllAssetEditors));
		EXPECT_TRUE(First->IsClosed());
		EXPECT_TRUE(Other->IsClosed());
		EXPECT_TRUE(Durin::Testing::GetReflectedEditors(AssetEditorSubsystem).empty());
	}

	TEST_F(FAssetEditorLifecycleTests, HeadlessCloseShutdownCompletesCurrentCloseAndSkipsLaterEditors)
	{
		auto* First = Open({Asset("CloseShutdownA"), Asset("CloseShutdownB"), Asset("CloseShutdownC")});
		auto* Later = Open({Asset("AfterCloseShutdown")});
		ASSERT_NE(nullptr, First); ASSERT_NE(nullptr, Later);
		const auto Toolkit = std::dynamic_pointer_cast<FLifecycleTestToolkit>(First->GetToolkit());
		const auto LaterToolkit = std::dynamic_pointer_cast<FLifecycleTestToolkit>(Later->GetToolkit());
		Toolkit->bDirty = true;
		ASSERT_FALSE(First->CloseWindow(EAssetEditorCloseReason::CloseAllAssetEditors));

		ASSERT_TRUE(ResolveClose(EAssetEditorCloseResponse::Discard));
		ASSERT_EQ(2u, Toolkit->GetEditingObjects().size());
		int CloseCalls = 0;
		int LaterQueries = 0;
		LaterToolkit->DirtyQuery = [&] { ++LaterQueries; };
		Toolkit->CloseRequest = [&](DObject&) {
			++CloseCalls;
			Host->RequestShutdown();
			EXPECT_EQ(AssetEditorSubsystem, Host->GetEditorSubsystem<DAssetEditorSubsystem>());
			return true;
		};
		TickHost();
		EXPECT_TRUE(Host->IsShutdownRequested());
		EXPECT_EQ(2, CloseCalls);
		EXPECT_TRUE(First->IsClosed());
		EXPECT_FALSE(Later->IsClosed());
		EXPECT_EQ(0, LaterQueries);
		EXPECT_EQ(AssetEditorSubsystem, Host->GetEditorSubsystem<DAssetEditorSubsystem>());
		LaterToolkit->DirtyQuery = {};
		Host->PreExit();
		EXPECT_TRUE(Later->IsClosed());
	}

	TEST_F(FAssetEditorLifecycleTests, ToolkitClosePublishesCapturedViewIdentityAndReleasesReflectedOwner)
	{
		auto* EditorInstance = Open({Asset("ViewClose")}, EAssetOpenMethod::View);
		ASSERT_NE(nullptr, EditorInstance);
		const TStrongObjectPtr<DAssetEditor> KeepAlive(EditorInstance);
		const auto Toolkit = EditorInstance->GetToolkit();
		const auto EditorKey = FObjectKey(EditorInstance);
		const std::string InstanceId(EditorInstance->GetInstanceId());
		int Closed = 0;
		auto Subscription = AssetEditorSubsystem->Subscribe([&](const FAssetEditorEvent& Event) {
			if (Event.Type != EAssetEditorEvent::Closed) return;
			++Closed;
			EXPECT_EQ(EditorKey, Event.Editor);
			EXPECT_EQ(InstanceId, Event.InstanceId);
			EXPECT_EQ(EAssetOpenMethod::View, Event.Method);
			EXPECT_TRUE(EditorInstance->IsClosed());
			EXPECT_EQ(nullptr, EditorInstance->GetToolkit());
			EXPECT_FALSE(FToolkitManager::Get().Contains(*Toolkit));
		});
		EXPECT_TRUE(Toolkit->CloseWindow(EAssetEditorCloseReason::CloseAllAssetEditors));
		EXPECT_TRUE(EditorInstance->CloseWindow(EAssetEditorCloseReason::CloseAllAssetEditors));
		EXPECT_EQ(1, Closed);
		EXPECT_TRUE(Toolkit->IsClosed());
		EXPECT_TRUE(AssetEditorSubsystem->GetAllOpenEditors().empty());
	}

	TEST_F(FAssetEditorLifecycleTests, DirectPendingCloseCancellationStopsWholeWindowContinuation)
	{
		auto Toolkit = std::make_shared<FReadOnlyDirectTestToolkit>();

		std::vector<DObject*> Assets{Asset("DirectA"), Asset("DirectB")};
		ASSERT_TRUE(AssetEditorSubsystem->InitializeDirectToolkit(Toolkit, {.AssetEditors = AssetEditorSubsystem}, Assets));
		int Requests = 0;
		Toolkit->bConfirmClose = true;
		Toolkit->CloseRequest = [&](DObject&) {
			++Requests; return true;
		};
		EXPECT_FALSE(Toolkit->CloseWindow(EAssetEditorCloseReason::CloseAllAssetEditors));
		EXPECT_EQ(1, Requests);
		(void)ResolveClose(EAssetEditorCloseResponse::Cancel);
		TickHost();
		EXPECT_EQ(1, Requests);
		EXPECT_EQ(2u, Toolkit->GetEditingObjects().size());
		EXPECT_TRUE(FToolkitManager::Get().Contains(*Toolkit));
		Toolkit->CloseRequest = {};
		Toolkit->bConfirmClose = false;
		EXPECT_TRUE(Toolkit->CloseWindow(EAssetEditorCloseReason::CloseAllAssetEditors));
		EXPECT_TRUE(Toolkit->IsClosed());
		EXPECT_TRUE(AssetEditorSubsystem->GetAllOpenEditors().empty());
	}

	TEST_F(FAssetEditorLifecycleTests, FailedSaveAndDiscardRetainPendingCloseUntilResolution)
	{
		auto* EditorInstance = Open({Asset("A")});
		ASSERT_NE(nullptr, EditorInstance);
		auto Toolkit = std::dynamic_pointer_cast<FLifecycleTestToolkit>(EditorInstance->GetToolkit());
		Toolkit->bDirty = true;
		Toolkit->bSaveSucceeds = false;
		Toolkit->bDiscardSucceeds = false;
		int Requests = 0;
		auto Subscription = AssetEditorSubsystem->Subscribe([&](const FAssetEditorEvent& Event) {
			if (Event.Type == EAssetEditorEvent::CloseRequested) ++Requests;
		});
		Toolkit->RequestCloseWindow(EAssetEditorCloseReason::AssetEditorHostClosed);
		EXPECT_FALSE(Toolkit->IsClosed());
		const auto Prompt = Toolkit->GetPendingClosePrompt();
		ASSERT_TRUE(Prompt);
		EXPECT_FALSE(EditorInstance->CloseWindow(EAssetEditorCloseReason::AssetEditorHostClosed));
		EXPECT_EQ(1, Requests);

		EXPECT_FALSE(Toolkit->ResolvePendingClose(Prompt->RequestId, EAssetEditorCloseResponse::Apply));
		EXPECT_FALSE(Toolkit->ResolvePendingClose(Prompt->RequestId, EAssetEditorCloseResponse::Save));
		EXPECT_FALSE(Toolkit->ResolvePendingClose(Prompt->RequestId, EAssetEditorCloseResponse::Discard));
		ASSERT_TRUE(Toolkit->GetPendingClosePrompt());
		EXPECT_EQ(Prompt->RequestId, Toolkit->GetPendingClosePrompt()->RequestId);
		EXPECT_EQ(1u, Durin::Testing::GetReflectedEditors(AssetEditorSubsystem).size());
		EXPECT_EQ(1u, Toolkit->GetEditingObjects().size());
		Toolkit->bSaveSucceeds = true;
		EXPECT_TRUE(ResolveClose(EAssetEditorCloseResponse::Save));
		TickHost();
		EXPECT_TRUE(Durin::Testing::GetReflectedEditors(AssetEditorSubsystem).empty());
		EXPECT_TRUE(AssetEditorSubsystem->GetAllOpenEditors().empty());
	}

	TEST_F(FAssetEditorLifecycleTests, ForcedCloseRetiresPendingRequestAndAssetRoot)
	{
		auto* Object = Asset("ForcedClose");
		const auto Roots = GDObjectArray.GetStrongReferenceCount(Object);
		auto* Editor = Open({Object});
		ASSERT_NE(nullptr, Editor);
		const auto Toolkit = std::dynamic_pointer_cast<FLifecycleTestToolkit>(Editor->GetToolkit());

		Toolkit->bDirty = true;
		EXPECT_FALSE(Editor->CloseWindow(EAssetEditorCloseReason::CloseAllAssetEditors));
		const auto Prompt = Toolkit->GetPendingClosePrompt();
		ASSERT_TRUE(Prompt);
		EXPECT_GT(GDObjectArray.GetStrongReferenceCount(Object), Roots);
		FToolkitManager::Get().CloseToolkit(*Toolkit);
		EXPECT_TRUE(Toolkit->IsClosed());
		EXPECT_TRUE(Toolkit->GetEditingObjects().empty());
		EXPECT_EQ(Roots, GDObjectArray.GetStrongReferenceCount(Object));
		EXPECT_FALSE(AssetEditorSubsystem->GetNextCloseToolkit());
		EXPECT_FALSE(Toolkit->ResolvePendingClose(Prompt->RequestId, EAssetEditorCloseResponse::Save));
		EXPECT_EQ(1, Toolkit->Closes);
	}

	TEST_F(FAssetEditorLifecycleTests, GroupCloseContinuesAfterSaveAndStopsAfterCancel)
	{
		auto* EditorInstance = Open({Asset("GroupA"), Asset("GroupB")});
		ASSERT_NE(nullptr, EditorInstance);
		const auto Toolkit = std::dynamic_pointer_cast<FLifecycleTestToolkit>(EditorInstance->GetToolkit());

		const auto Assets = Toolkit->GetEditingObjects();
		ASSERT_EQ(2u, Assets.size());
		auto& First = *Assets[0];
		auto& Second = *Assets[1];
		Toolkit->DirtyAssets.emplace(&First);
		Toolkit->DirtyAssets.emplace(&Second);
		ASSERT_TRUE(Toolkit->ActivateAsset(Second));
		EXPECT_TRUE(Toolkit->CanSaveCurrent());
		ASSERT_TRUE(Toolkit->SaveCurrent());
		EXPECT_TRUE(Toolkit->IsAssetDirty(First));
		EXPECT_FALSE(Toolkit->IsAssetDirty(Second));
		Toolkit->DirtyAssets.emplace(&Second);

		EXPECT_FALSE(EditorInstance->CloseWindow(EAssetEditorCloseReason::CloseAllAssetEditors));
		const auto InitialPrompt = Toolkit->GetPendingClosePrompt();
		ASSERT_TRUE(InitialPrompt);
		const auto Sequence = InitialPrompt->RequestId;
		EXPECT_FALSE(Toolkit->RequestCloseAsset(First));
		EXPECT_FALSE(Toolkit->RequestCloseAsset(Second));
		Toolkit->bSaveSucceeds = false;
		EXPECT_FALSE(ResolveClose(EAssetEditorCloseResponse::Save));
		TickHost();
		const auto RetryPrompt = Toolkit->GetPendingClosePrompt();
		ASSERT_TRUE(RetryPrompt);
		EXPECT_EQ(Sequence, RetryPrompt->RequestId);
		Toolkit->bSaveSucceeds = true;
		EXPECT_TRUE(ResolveClose(EAssetEditorCloseResponse::Save));
		EXPECT_FALSE(Toolkit->GetPendingClosePrompt());
		EXPECT_FALSE(AssetEditorSubsystem->GetNextCloseToolkit());
		EXPECT_FALSE(Toolkit->ResolvePendingClose(Sequence, EAssetEditorCloseResponse::Cancel));
		EXPECT_FALSE(Toolkit->RequestCloseAsset(Second));
		TickHost();
		const auto NextPrompt = Toolkit->GetPendingClosePrompt();
		ASSERT_TRUE(NextPrompt);
		EXPECT_NE(Sequence, NextPrompt->RequestId);
		EXPECT_FALSE(Toolkit->ResolvePendingClose(Sequence, EAssetEditorCloseResponse::Discard));
		EXPECT_EQ(1u, Toolkit->GetEditingObjects().size());
		EXPECT_EQ(&Second, Toolkit->GetActiveAsset());
		EXPECT_TRUE(Toolkit->IsAssetDirty(Second));
		EXPECT_TRUE(ResolveClose(EAssetEditorCloseResponse::Cancel));
		TickHost();
		EXPECT_FALSE(AssetEditorSubsystem->GetNextCloseToolkit());
		EXPECT_FALSE(EditorInstance->IsClosed());
		EXPECT_FALSE(EditorInstance->CloseWindow(EAssetEditorCloseReason::CloseAllAssetEditors));
		EXPECT_TRUE(ResolveClose(EAssetEditorCloseResponse::Save));
		TickHost();
		EXPECT_TRUE(Durin::Testing::GetReflectedEditors(AssetEditorSubsystem).empty());
	}

	TEST_F(FAssetEditorLifecycleTests, CanonicalPrimarySelectionFollowsExplicitFocus)
	{
		auto* A = Asset("PrimaryA");
		auto* Group = Open({A, Asset("PrimaryB")});
		auto* Single = Open({A});
		ASSERT_NE(nullptr, Group); ASSERT_NE(nullptr, Single);
		ASSERT_NE(nullptr, Open({A}, EAssetOpenMethod::Edit, true, {}, "Inspection"));
		EXPECT_EQ(Single, Durin::Testing::FindReflectedEditor(AssetEditorSubsystem, A, EAssetOpenMethod::Edit, EToolkitMode::Standalone));
		Group->FocusWindow(A);
		EXPECT_EQ(Group, Durin::Testing::FindReflectedEditor(AssetEditorSubsystem, A, EAssetOpenMethod::Edit, EToolkitMode::Standalone));
		EXPECT_TRUE(AssetEditorSubsystem->OpenEditorForAsset(A));
		EXPECT_EQ(Group->GetToolkit(), AssetEditorSubsystem->GetActiveAssetToolkit());
	}

	TEST_F(FAssetEditorLifecycleTests, NonWindowHostClosesAfterDirtyCloseConfirmation)
	{
		const auto ToolkitHost = std::make_shared<FNonWindowToolkitHost>();
		auto* EditorInstance = Open({Asset("A")}, EAssetOpenMethod::Edit, true, ToolkitHost);
		ASSERT_NE(nullptr, EditorInstance);
		const auto Toolkit = std::dynamic_pointer_cast<FLifecycleTestToolkit>(EditorInstance->GetToolkit());
		Toolkit->bDirty = true;
		EXPECT_EQ(ToolkitHost, EditorInstance->GetToolkitHost());
		EXPECT_EQ(1u, Durin::Testing::GetReflectedEditors(AssetEditorSubsystem).size());
		EXPECT_FALSE(ToolkitHost->RequestClose());
		EXPECT_TRUE(ToolkitHost->IsAvailable());
		EXPECT_FALSE(EditorInstance->IsClosed());
		EXPECT_TRUE(ResolveClose(EAssetEditorCloseResponse::Discard));
		TickHost();
		EXPECT_TRUE(Durin::Testing::GetReflectedEditors(AssetEditorSubsystem).empty());
		EXPECT_FALSE(ToolkitHost->IsAvailable());
	}

	TEST_F(FAssetEditorLifecycleTests, CancelledHostCloseLeavesRemainingToolkitsAndHostAvailable)
	{
		const auto Host = std::make_shared<FNonWindowToolkitHost>(EToolkitMode::WorldCentric);
		auto* First = Open({Asset("First")}, EAssetOpenMethod::Edit, true, Host, {}, EToolkitMode::WorldCentric);
		auto* Second = Open({Asset("Second")}, EAssetOpenMethod::Edit, true, Host, {}, EToolkitMode::WorldCentric);
		ASSERT_NE(nullptr, First);
		ASSERT_NE(nullptr, Second);
		const auto FirstToolkit = std::dynamic_pointer_cast<FLifecycleTestToolkit>(First->GetToolkit());
		const auto SecondToolkit = std::dynamic_pointer_cast<FLifecycleTestToolkit>(Second->GetToolkit());
		FirstToolkit->bDirty = SecondToolkit->bDirty = true;

		EXPECT_FALSE(Host->RequestClose());
		EXPECT_EQ(FirstToolkit, AssetEditorSubsystem->GetNextCloseToolkit());
		EXPECT_FALSE(SecondToolkit->GetPendingClosePrompt());
		EXPECT_TRUE(ResolveClose(EAssetEditorCloseResponse::Discard));
		TickHost();
		EXPECT_TRUE(FirstToolkit->IsClosed());
		EXPECT_TRUE(Host->IsAvailable());
		EXPECT_EQ(SecondToolkit, AssetEditorSubsystem->GetNextCloseToolkit());

		EXPECT_TRUE(ResolveClose(EAssetEditorCloseResponse::Cancel));
		TickHost();
		EXPECT_TRUE(SecondToolkit->IsEditorOpen());
		EXPECT_TRUE(Host->IsAvailable());
		EXPECT_FALSE(AssetEditorSubsystem->GetNextCloseToolkit());
		SecondToolkit->bDirty = false;
		SecondToolkit->RequestCloseWindow(EAssetEditorCloseReason::AssetEditorHostClosed);
		EXPECT_TRUE(SecondToolkit->IsClosed());
		EXPECT_TRUE(Host->IsAvailable());
		EXPECT_NE(nullptr, Open({Asset("Third")}, EAssetOpenMethod::Edit, true, Host, {}, EToolkitMode::WorldCentric));
	}

	TEST_F(FAssetEditorLifecycleTests, ClosingOneTabKeepsItsHostAvailable)
	{
		const auto ToolkitHost = std::make_shared<FNonWindowToolkitHost>();
		auto* Editor = Open({Asset("DirtyTab")}, EAssetOpenMethod::Edit, true, ToolkitHost);
		ASSERT_NE(nullptr, Editor);
		const auto Toolkit = std::dynamic_pointer_cast<FLifecycleTestToolkit>(Editor->GetToolkit());
		Toolkit->bDirty = true;

		Toolkit->RequestCloseWindow(EAssetEditorCloseReason::AssetEditorHostClosed);
		EXPECT_TRUE(Toolkit->IsEditorOpen());
		EXPECT_TRUE(ResolveClose(EAssetEditorCloseResponse::Cancel));
		TickHost();
		EXPECT_TRUE(Toolkit->IsEditorOpen());

		Toolkit->RequestCloseWindow(EAssetEditorCloseReason::AssetEditorHostClosed);
		EXPECT_TRUE(ResolveClose(EAssetEditorCloseResponse::Discard));
		TickHost();
		EXPECT_TRUE(Toolkit->IsClosed());
		EXPECT_TRUE(ToolkitHost->IsAvailable());
	}

	TEST_F(FAssetEditorLifecycleTests, FailedHostAttachmentPublishesNoInstanceOrToolkit)
	{
		class FRejectingHost : public FNonWindowToolkitHost
		{
		public:
			auto AttachToolkit(std::shared_ptr<FAssetEditorToolkit>) -> bool override { return false; }
			auto OnToolkitHostingFinished(FAssetEditorToolkit&) -> void override { ++Finished; }
			auto DetachToolkit(FAssetEditorToolkit& Toolkit) -> void override
			{
				++Detached;
				FNonWindowToolkitHost::DetachToolkit(Toolkit);
			}
			int Finished = 0;
			int Detached = 0;
		};
		const auto Host = std::make_shared<FRejectingHost>();
		const auto Escaped = std::make_shared<FLifecycleTestToolkit>();
		FLifecycleTestEditor::Factory = [Escaped] { return Escaped; };
		EXPECT_EQ(nullptr, Open({Asset("A")}, EAssetOpenMethod::Edit, true, Host));
		EXPECT_EQ(0, Host->Finished);
		EXPECT_EQ(0, Host->Detached);
		EXPECT_TRUE(Escaped->IsClosed());
		EXPECT_FALSE(Escaped->IsEditorOpen());
		EXPECT_FALSE(Escaped->SaveCurrent());
		EXPECT_FALSE(Escaped->Undo());
		EXPECT_TRUE(Durin::Testing::GetReflectedEditors(AssetEditorSubsystem).empty());
		EXPECT_TRUE(AssetEditorSubsystem->GetAllOpenEditors().empty());
	}

	TEST_F(FAssetEditorLifecycleTests, RejectedAttachmentLeavesOccupiedStandaloneHostIntact)
	{
		class FSingleToolkitHost : public FNonWindowToolkitHost
		{
		public:
			auto AttachToolkit(std::shared_ptr<FAssetEditorToolkit> Toolkit) -> bool override
			{
				if (!Attached.expired() || !FNonWindowToolkitHost::AttachToolkit(Toolkit)) return false;
				Attached = Toolkit;
				return true;
			}
			auto DetachToolkit(FAssetEditorToolkit& Toolkit) -> void override
			{
				EXPECT_EQ(Attached.lock().get(), &Toolkit);
				++DetachCalls;
				Attached.reset();
				FNonWindowToolkitHost::DetachToolkit(Toolkit);
			}
			std::weak_ptr<FAssetEditorToolkit> Attached;
			int DetachCalls = 0;
		};
		const auto Host = std::make_shared<FSingleToolkitHost>();
		auto* First = Open({Asset("First")}, EAssetOpenMethod::Edit, true, Host);
		ASSERT_NE(nullptr, First);
		const auto Toolkit = std::dynamic_pointer_cast<FLifecycleTestToolkit>(First->GetToolkit());
		EXPECT_EQ(nullptr, Open({Asset("Rejected")}, EAssetOpenMethod::Edit, true, Host));
		EXPECT_EQ(0, Host->DetachCalls);
		EXPECT_EQ(Toolkit, Host->Attached.lock());
		EXPECT_TRUE(Toolkit->IsEditorOpen());

		Toolkit->bDirty = true;
		EXPECT_FALSE(Host->RequestClose());
		EXPECT_EQ(Toolkit, AssetEditorSubsystem->GetNextCloseToolkit());
		EXPECT_TRUE(ResolveClose(EAssetEditorCloseResponse::Discard));
		TickHost();
		EXPECT_TRUE(Toolkit->IsClosed());
		EXPECT_EQ(1, Host->DetachCalls);
		EXPECT_FALSE(Host->IsAvailable());
	}

	TEST_F(FAssetEditorLifecycleTests, DeactivationVetoKeepsCurrentEditorAndRejectsNewEditorCreation)
	{
		auto* First = Open({Asset("First")});
		ASSERT_NE(nullptr, First);
		const auto Toolkit = std::dynamic_pointer_cast<FLifecycleTestToolkit>(First->GetToolkit());
		Toolkit->bCanDeactivate = false;
		EXPECT_EQ(nullptr, Open({Asset("Second")}));
		EXPECT_EQ(1u, Durin::Testing::GetReflectedEditors(AssetEditorSubsystem).size());
		EXPECT_EQ(Toolkit, AssetEditorSubsystem->GetActiveAssetToolkit());
		Toolkit->bCanDeactivate = true;
	}

	TEST_F(FAssetEditorLifecycleTests, ShutdownDuringDeactivationCannotPublishAnotherEditor)
	{
		auto* First = Open({Asset("First")});
		ASSERT_NE(nullptr, First);
		const auto Toolkit = std::dynamic_pointer_cast<FLifecycleTestToolkit>(First->GetToolkit());
		bool Requested = false;
		Toolkit->Deactivate = [&] {
			if (!Requested)
			{
				Requested = true;
				Host->RequestShutdown();
				Host->ForceGarbageCollection();
				EXPECT_TRUE(IsGarbageCollectionRequested());
			}
			return true;
		};
		EXPECT_EQ(nullptr, Open({Asset("Second")}));
		EXPECT_TRUE(Requested);
		EXPECT_TRUE(Host->IsShutdownRequested());
		Host->PreExit();
		if (auto* Remaining = AssetEditorSubsystemLifetime.Get()) EXPECT_TRUE(Remaining->IsReadyForFinishDestroy());
	}

	class FRetainedTestToolkit final : public FMonaAssetEditorToolkit
	{
	public:
		auto GetToolkitId() const -> const FAssetEditorToolkitId& override { return Type; }
		auto Attach(FMonaWidgetRoot& Surface, std::function<void()> DuringMount = {}) -> bool
		{
			return TryOpenWorkspace([&](const auto& Candidate, const auto& Content) {
				Panel = Candidate;
				if (!Surface.SetContent(Panel) || !Panel->SetContent(Content)) return false;
				if (DuringMount) DuringMount();
				return true;
			});
		}
		auto CreatePanels() -> FAssetEditorPanels override
		{
			return {.Preview = std::make_shared<MVerticalBox>()};
		}
		auto SetError(std::string) -> void override { ++Errors; }
		auto NeedsCloseConfirmation(const DObject&) const -> bool override { return Dirty; }
		auto OnIsAssetDirty(const DObject&) const -> bool override { return Dirty; }
		auto OnCanSaveAsset(const DObject&) const -> bool override { return true; }
		auto OnSaveAsset(DObject&) -> bool override { ++Saves; Dirty = false; return true; }
		auto OnDiscardAsset(DObject&) -> bool override { ++Discards; Dirty = false; return true; }
		FAssetEditorToolkitId Type{"RetainedTest"};
		std::shared_ptr<MWindow> Panel;
		int Errors = 0, Saves = 0, Discards = 0;
		bool Dirty = false;
	};

	TEST_F(FAssetEditorLifecycleTests, RetainedWindowRecoversOnFocusAndRoutesOnlyActiveCommands)
	{
		auto Toolkit = std::make_shared<FRetainedTestToolkit>();
		FLifecycleTestEditor::Factory = [Toolkit] { return Toolkit; };
		auto* First = Asset("RetainedFirst");
		auto* Second = Asset("RetainedSecond");
		auto* Editor = Open({First, Second});
		ASSERT_TRUE(Editor);
		const auto Id = std::string(Toolkit->GetWindowId());
		FMonaWidgetRoot Surface, Occupied;
		ASSERT_TRUE(Surface.SetSurface({1280, 820}, 1));
		ASSERT_TRUE(Occupied.SetContent(Toolkit->GetWorkspaceContent()));
		EXPECT_FALSE(Toolkit->Attach(Surface));
		auto Failed = Toolkit->Panel;
		EXPECT_FALSE(Failed->GetCommandList());
		EXPECT_TRUE(Toolkit->GetWorkspaceContent()->IsMounted());
		ASSERT_TRUE(Occupied.SetContent(nullptr));
		EXPECT_FALSE(Toolkit->Attach(Surface));
		EXPECT_EQ(1, Toolkit->Errors);
		Editor->FocusWindow(Second);
		ASSERT_TRUE(Toolkit->Attach(Surface));
		EXPECT_EQ(Toolkit->GetActiveAsset(), Second);
		EXPECT_EQ(Id, Toolkit->GetWindowId());
		EXPECT_EQ(1u, FToolkitManager::Get().GetToolkits(AssetEditorSubsystem).size());
		const auto Commands = Toolkit->Panel->GetCommandList();
		ASSERT_EQ(Toolkit->GetHistoryCommands().Actions, Commands);
		const auto Save = Toolkit->GetHistoryCommands().Save;
		const auto Guard = Toolkit->CaptureCommandTarget();
		ASSERT_TRUE(Guard());
		FLifecycleTestEditor::Factory = {};
		auto* Legacy = Open({Asset("Legacy")});
		ASSERT_TRUE(Legacy);
		EXPECT_FALSE(Toolkit->Panel->GetCommandList());
		EXPECT_FALSE(Failed->GetCommandList());
		Toolkit->Dirty = true;
		EXPECT_FALSE(Commands->TryExecuteAction(Save));
		EXPECT_FALSE(Toolkit->IsActiveEditor());
		ASSERT_TRUE(Toolkit->Panel->RequestActivation());
		EXPECT_FALSE(Guard());
		EXPECT_TRUE(Toolkit->IsActiveEditor());
		EXPECT_EQ(Commands->Dispatch(Save, Guard), EMonaCommandResult::Blocked);
		EXPECT_TRUE(Commands->TryExecuteAction(Save));
		EXPECT_EQ(1, Toolkit->Saves);
		Toolkit->Dirty = true;
		Toolkit->Panel->RequestCloseWindow();
		Toolkit->Panel->RequestCloseWindow();
		ASSERT_TRUE(ResolveClose(EAssetEditorCloseResponse::Cancel));
		EXPECT_FALSE(AssetEditorSubsystem->GetNextCloseToolkit());
		Toolkit->Panel->RequestCloseWindow();
		ASSERT_TRUE(ResolveClose(EAssetEditorCloseResponse::Save));
		TickHost();
		EXPECT_EQ(2, Toolkit->Saves);
		EXPECT_TRUE(Toolkit->IsClosed());
		EXPECT_FALSE(Commands->TryExecuteAction(Save));
		EXPECT_FALSE(Toolkit->Panel->GetCommandList());
		EXPECT_TRUE(Legacy->GetToolkit()->IsEditorOpen());
	}

	TEST_F(FAssetEditorLifecycleTests, RetainedWindowFollowsActivationAndCloseWithoutToolkitTick)
	{
		auto Toolkit = std::make_shared<FRetainedTestToolkit>();
		FLifecycleTestEditor::Factory = [Toolkit] { return Toolkit; };
		auto* First = Asset("FirstDocument");
		auto* Second = Asset("SecondDocument");
		ASSERT_TRUE(Open({First, Second}));
		FMonaWidgetRoot Surface;
		ASSERT_TRUE(Surface.SetSurface({420, 300}, 1));
		ASSERT_TRUE(Toolkit->Attach(Surface));
		ASSERT_TRUE(Toolkit->ActivateAsset(*First));
		Surface.Update();
		EXPECT_EQ(Toolkit->Panel->GetTitle(), First->GetName());
		ASSERT_TRUE(Toolkit->ActivateAsset(*Second));
		Surface.Update();
		EXPECT_EQ(Toolkit->Panel->GetTitle(), Second->GetName());
		ASSERT_TRUE(Toolkit->RequestCloseAsset(*Second));
		Surface.Update();
		EXPECT_EQ(Toolkit->Panel->GetTitle(), First->GetName());
	}

	TEST_F(FAssetEditorLifecycleTests, RetainedMountRollsBackWhenCloseStartsDuringAttachment)
	{
		auto Toolkit = std::make_shared<FRetainedTestToolkit>();
		FLifecycleTestEditor::Factory = [Toolkit] { return Toolkit; };
		ASSERT_TRUE(Open({Asset("MountClose")}));
		FMonaWidgetRoot Surface;
		Toolkit->Dirty = true;
		EXPECT_FALSE(Toolkit->Attach(Surface, [&] {
			Toolkit->RequestCloseWindow(EAssetEditorCloseReason::AssetEditorHostClosed);
		}));
		EXPECT_FALSE(Toolkit->GetWorkspaceContent()->IsMounted());
		EXPECT_FALSE(Toolkit->Panel->GetCommandList());
		EXPECT_FALSE(Toolkit->Attach(Surface));
		ASSERT_TRUE(ResolveClose(EAssetEditorCloseResponse::Discard));
		EXPECT_FALSE(Toolkit->Attach(Surface));
		TickHost();
		EXPECT_EQ(1, Toolkit->Discards);
		EXPECT_TRUE(Toolkit->IsClosed());
	}

	TEST_F(FAssetEditorLifecycleTests, NativeToolkitTicksAndResumesClose)
	{
		auto Toolkit = std::make_shared<FLifecycleTestToolkit>();
		Toolkit->Native = true;
		FLifecycleTestEditor::Factory = [Toolkit] { return Toolkit; };
		auto* Editor = Open({Asset("Native")});
		ASSERT_NE(nullptr, Editor);
		TickHost();
		EXPECT_EQ(1, Toolkit->ActiveTicks);
		Toolkit->bDirty = true;
		EXPECT_FALSE(Editor->CloseWindow(EAssetEditorCloseReason::AssetEditorHostClosed));
		ASSERT_TRUE(ResolveClose(EAssetEditorCloseResponse::Cancel));
		TickHost();
		EXPECT_EQ(2, Toolkit->ActiveTicks);
		EXPECT_FALSE(Editor->CloseWindow(EAssetEditorCloseReason::AssetEditorHostClosed));
		Toolkit->bSaveSucceeds = false;
		EXPECT_FALSE(ResolveClose(EAssetEditorCloseResponse::Save));
		ASSERT_TRUE(ResolveClose(EAssetEditorCloseResponse::Discard));
		TickHost();
		EXPECT_EQ(1, Toolkit->Saves);
		EXPECT_EQ(1, Toolkit->Closes);
		TickHost();
		EXPECT_EQ(2, Toolkit->ActiveTicks);
		EXPECT_FALSE(AssetEditorSubsystem->GetNextCloseToolkit());
	}

	TEST_F(FAssetEditorLifecycleTests, CloseConfirmationKeepsRequestOrderAcrossToolkits)
	{
		auto* A = Open({Asset("A")});
		auto* B = Open({Asset("B")});
		ASSERT_NE(nullptr, A);
		ASSERT_NE(nullptr, B);
		std::dynamic_pointer_cast<FLifecycleTestToolkit>(A->GetToolkit())->bDirty = true;
		std::dynamic_pointer_cast<FLifecycleTestToolkit>(B->GetToolkit())->bDirty = true;
		EXPECT_FALSE(B->CloseWindow(EAssetEditorCloseReason::AssetEditorHostClosed));
		EXPECT_FALSE(A->CloseWindow(EAssetEditorCloseReason::AssetEditorHostClosed));
		const auto FirstToolkit = AssetEditorSubsystem->GetNextCloseToolkit();
		ASSERT_EQ(B->GetToolkit(), FirstToolkit);
		const auto First = FirstToolkit->GetPendingClosePrompt();
		ASSERT_TRUE(First);
		EXPECT_EQ(B->GetInstanceId(), First->WindowId);
		EXPECT_FALSE(B->GetToolkit()->PrepareForExit());
		EXPECT_TRUE(FirstToolkit->ResolvePendingClose(First->RequestId, EAssetEditorCloseResponse::Cancel));
		const auto SecondToolkit = AssetEditorSubsystem->GetNextCloseToolkit();
		ASSERT_EQ(A->GetToolkit(), SecondToolkit);
		const auto Second = SecondToolkit->GetPendingClosePrompt();
		ASSERT_TRUE(Second);
		EXPECT_EQ(A->GetInstanceId(), Second->WindowId);
		EXPECT_FALSE(SecondToolkit->ResolvePendingClose(First->RequestId, EAssetEditorCloseResponse::Save));
		EXPECT_TRUE(SecondToolkit->ResolvePendingClose(Second->RequestId, EAssetEditorCloseResponse::Discard));
		EXPECT_FALSE(AssetEditorSubsystem->GetNextCloseToolkit());
	}

	TEST_F(FAssetEditorLifecycleTests, CloseDecisionDefaultsToCancelAndCannotResolveRetiredRequests)
	{
		Testing::FModalTestHost Host;
		auto* Editor = Open({Asset("HiddenDocument")});
		ASSERT_TRUE(Editor);
		auto Toolkit = std::dynamic_pointer_cast<FLifecycleTestToolkit>(Editor->GetToolkit());
		ASSERT_TRUE(Toolkit);
		Toolkit->bDirty = true;
		ASSERT_FALSE(Editor->CloseWindow(EAssetEditorCloseReason::AssetEditorHostClosed));
		auto Prompt = Toolkit->GetPendingClosePrompt();
		ASSERT_TRUE(Prompt);
		auto Choose = [&](int Tabs, EKey Key) {
			int Pumps = 0;
			Host.Native->Pump = [&] {
				auto Window = Host.App.GetActiveModalWindow();
				if (++Pumps > 1) return Window->RequestDestroyWindow();
				for (int I = 0; I < Tabs; ++I) Host.Key(Window->GetNativeWindow(), EKey::Tab);
				Host.Key(Window->GetNativeWindow(), Key);
			};
			auto Result = ShowEditorDecision("Close", Prompt->Label, "Save", "Discard",
				[&](const auto& Window, const auto& Content) { return Host.Mount(Window, Content); });
			Host.Native->Pump = {};
			EXPECT_EQ(Pumps, 1);
			return Result;
		};
		EXPECT_EQ(Choose(0, EKey::Enter), EEditorDecision::Cancel);
		EXPECT_EQ(Choose(1, EKey::Escape), EEditorDecision::Cancel);
		EXPECT_EQ(Choose(1, EKey::Enter), EEditorDecision::Secondary);
		EXPECT_EQ(Choose(2, EKey::Enter), EEditorDecision::Primary);
		EXPECT_TRUE(Toolkit->ResolvePendingClose(Prompt->RequestId, EAssetEditorCloseResponse::Cancel));
		EXPECT_TRUE(Toolkit->IsEditorOpen());
		EXPECT_FALSE(Toolkit->GetPendingClosePrompt());
		EXPECT_FALSE(Toolkit->ResolvePendingClose(Prompt->RequestId, EAssetEditorCloseResponse::Save));
		EXPECT_EQ(0, Toolkit->Saves);
	}

	TEST_F(FAssetEditorLifecycleTests, AdditionalEditorsRequireDistinctStableRoles)
	{
		auto* Object = Asset("A");
		auto* Primary = Open({Object});
		ASSERT_NE(nullptr, Primary);
		EXPECT_EQ(nullptr, Open({Object}));
		auto* Secondary = Open({Object}, EAssetOpenMethod::Edit, false);
		auto* Comparison = Open({Object}, EAssetOpenMethod::Edit, false, {}, "Comparison");
		ASSERT_NE(nullptr, Secondary);
		ASSERT_NE(nullptr, Comparison);
		EXPECT_NE(Secondary->GetToolkit()->GetPresentationRootKey("Editor"), Comparison->GetToolkit()->GetPresentationRootKey("Editor"));
		EXPECT_NE(Primary->GetWindowId(), Secondary->GetWindowId());
		EXPECT_EQ(Primary->GetToolkit()->GetLayoutProfileKey(), Secondary->GetToolkit()->GetLayoutProfileKey());
		auto* World = Open({Object}, EAssetOpenMethod::Edit, true, {}, {}, EToolkitMode::WorldCentric);
		auto* View = Open({Object}, EAssetOpenMethod::View);
		ASSERT_NE(nullptr, World);
		ASSERT_NE(nullptr, View);
		EXPECT_EQ(Primary->GetToolkit()->GetLayoutProfileKey(), World->GetToolkit()->GetLayoutProfileKey());
		EXPECT_NE(Primary->GetToolkit()->GetLayoutProfileKey(), View->GetToolkit()->GetLayoutProfileKey());
	}

	TEST_F(FAssetEditorLifecycleTests, ScopedTestHostClosesNewDirectToolkitsAndKeepsExistingOnes)
	{
		const auto Existing = std::make_shared<FReadOnlyDirectTestToolkit>();
		const std::vector<DObject*> ExistingAssets{Asset("ExistingDirectScope")};
		ASSERT_TRUE(AssetEditorSubsystem->InitializeDirectToolkit(Existing,
			{.AssetEditors = AssetEditorSubsystem}, ExistingAssets));
		const auto Created = std::make_shared<FReadOnlyDirectTestToolkit>();
		{
			Testing::FScopedAssetEditorTestHost Scope;
			ASSERT_EQ(Scope.GetAssetEditorSubsystem(), AssetEditorSubsystem);
			const std::vector<DObject*> CreatedAssets{Asset("CreatedDirectScope")};
			ASSERT_TRUE(AssetEditorSubsystem->InitializeDirectToolkit(Created,
				{.AssetEditors = AssetEditorSubsystem}, CreatedAssets));
			EXPECT_EQ(FToolkitManager::Get().GetToolkits(AssetEditorSubsystem).size(), 2u);
		}
		EXPECT_TRUE(Created->IsClosed());
		EXPECT_TRUE(Existing->IsEditorOpen());
		EXPECT_EQ(FToolkitManager::Get().GetToolkits(AssetEditorSubsystem).size(), 1u);
	}
}
