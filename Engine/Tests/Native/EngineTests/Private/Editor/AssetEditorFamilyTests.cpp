#include "Modules/ModuleTestSupport.h"
#include "NativeTaskEnvironment.h"
#include "NativeAssetBuildEnvironment.h"
#include "NativeAuthoredShaderEnvironment.h"
#include "ObjectTools.h"
#include "Texture/Texture2D.h"
#include "Texture/TextureSource.h"
#include "Image/Image.h"
#include "PackageTools.h"
#include "Transactions/Transactor.h"
#include "Thumbnail/AssetThumbnailTestFixtures.h"
#include "Editor/AssetEditorTestQueries.h"
#include "Asset/PackageReload.h"
#include "Asset/Load.h"
#include "Asset/AssetCompilingManager.h"
#include "Toolkits/ToolkitManager.h"
#include "Widgets/MWidget.h"
#include "Editor/EditorEngineTestSupport.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "Toolkits/AssetEditor.h"
#include "Toolkits/AssetEditorToolkit.h"
#include "Toolkits/MonaAssetEditorToolkit.h"
#include "Widgets/MonaWidgetRoot.h"
#include "AssetDefinition/AssetDefinition.h"
#include "AssetDefinition/AssetDefinitionRegistry.h"
#include "MaterialEditorModule.h"
#include "FMaterialEditor.h"
#include "Editor/ContentConfirmationTestHost.h"
#include "PropertyEditor/PropertyHandle.h"
#include "DObject/Property.h"
#include "StaticMeshEditorModule.h"
#include "TextureEditorModule.h"
#include "PropertyEditor/DetailTextRows.h"
#include "PropertyEditor/DetailCustomization.h"
#include "PropertyEditor/RetainedPropertyLayout.h"
#include "Materials/MaterialFunction.h"
#include "Materials/MaterialInstance.h"
#include "Materials/MaterialParameterCollection.h"
#include "Texture/VolumeTexture.h"
#include "AssetTools/IAssetTools.h"
#include "Asset/PackageSerialization.h"
#include "DObject/Class.h"
#include "DObject/DObjectArray.h"
#include "DObject/Package.h"
#include "FileHelpers.h"
#include "Materials/Material.h"
#include "Widgets/MButton.h"
#include "Widgets/MComboBox.h"
#include "Widgets/MLabel.h"
#include <gtest/gtest.h>

namespace Durin::Testing
{
	static TAssetBuildTestEnvironments<FTaskEnvironment, FAuthoredShaderEnvironment> Environments;
}

namespace
{
	using namespace Durin;

	class FAssetEditorFamilyTests : public testing::Test
	{
	protected:
		auto SetUp() -> void override
		{
			std::string Error;
			ASSERT_TRUE(Tests::CreateAssetThumbnailFixtures(Fixtures, Error)) << Error;
			Testing::RegisterMountPointForTests("/EditorFamilies/", (Testing::GetTestWorkDirectory() / "Families").generic_string() + "/");
			TextureHarness = std::make_unique<FModuleTestHarness>("TextureEditor"); TextureHarness->Start(TextureModule);
			MaterialHarness = std::make_unique<FModuleTestHarness>("MaterialEditor"); MaterialHarness->Start(MaterialModule);
			MeshHarness = std::make_unique<FModuleTestHarness>("StaticMeshEditor"); MeshHarness->Start(MeshModule);
			Host.Reset(NewObject<DEditorEngine>());
			ASSERT_NO_THROW(FEditorEngineTestAccess::StartEditorWithInitializedAssets(*Host));
			AssetEditorSubsystem = Host->GetEditorSubsystem<DAssetEditorSubsystem>();
		}
		auto TearDown() -> void override
		{
			(void)FAssetCompilingManager::Get().FinishAllCompilation();
			if (Host) Host->PreExit();
			if (CollectionWorld) { CollectionWorld->CleanupWorld(); MarkObjectHierarchyAsGarbage(CollectionWorld.Get()); CollectionWorld.Reset(); }
			CollectionSubsystemRegistration.reset();
			if (Host) { MarkObjectHierarchyAsGarbage(Host.Get()); Host.Reset(); }
			if (MeshHarness) MeshHarness->Shutdown();
			if (MaterialHarness) MaterialHarness->Shutdown();
			if (TextureHarness) TextureHarness->Shutdown();
			CollectGarbage(Durin::EObjectFlags::Standalone);
		}
		auto Open(DObject& Object, EAssetOpenMethod Method = EAssetOpenMethod::Edit) -> bool
		{
			FSoftObjectPath Path;
			if (!FSoftObjectPath::TryCreate(Object.GetObjectPath(), Path)) return {};
			return AssetEditorSubsystem->OpenAssets({.AssetEditors = AssetEditorSubsystem, .Assets = {{Path, Object.GetClass()->GetQualifiedName().ToString()}}, .OpenMethod = Method});
		}
		template<class T> auto Create(const char* Name) -> T*
		{
			FPackagePath Path;
			if (!FPackagePath::TryCreate(std::string("/EditorFamilies/") + Name, Path)) return nullptr;
			return NewObject<T>(CreatePackage(Path), Name);
		}
		auto Duplicate(DObject& Source) -> DObject*
		{
			FSoftObjectPath Path;
			if (!FSoftObjectPath::TryCreate(Source.GetObjectPath(), Path)) return nullptr;
			std::string ResultError;
			Durin::FFeedbackContext ResultFeedback({}, [&](Durin::ELogLevel Level, std::string_view Message) {
				if (Level >= Durin::ELogLevel::Error) { if (!ResultError.empty()) ResultError += "\n"; ResultError += Message; }
			});
			const auto Result = ([&] { Durin::FScopedFeedbackContext Scope(*(&ResultFeedback)); auto* Source = Durin::LoadObject(Path.GetAssetPath(), nullptr); std::vector<Durin::DObject*> Copies; Durin::ObjectTools::DuplicateObjects(std::span{&Source, 1}, {}, "/EditorFamilies", false, &Copies); return Copies.empty() ? nullptr : Copies.front(); }());
			return Result && SavePackage(Result->GetPackage()) ? Result : nullptr;
		}
		Tests::FAssetThumbnailFixtureSet Fixtures;
		FTextureEditorModule TextureModule;
		FMaterialEditorModule MaterialModule;
		FStaticMeshEditorModule MeshModule;
		std::unique_ptr<FModuleTestHarness> TextureHarness, MaterialHarness, MeshHarness;
		TStrongObjectPtr<DEditorEngine> Host;
		DAssetEditorSubsystem* AssetEditorSubsystem = nullptr;
		TStrongObjectPtr<DWorld> CollectionWorld;
		std::unique_ptr<FWorldSubsystemRegistration> CollectionSubsystemRegistration;
	};

	TEST_F(FAssetEditorFamilyTests, DiagnosticSearchTracksChangesToUnmatchedFields)
	{
		using namespace Durin;
		struct FDiagnostics final : IDetailCustomization
		{
			int Version = 0;
			auto CustomizeDetails(IDetailLayoutBuilder& Builder) -> void override
			{
				auto& Section = Builder.EditCategory("Storage");
				Section.SetInitiallyCollapsed(true);
				AddDetailTextRows(Section, {}, [this](const FDetailTextSink& Emit) {
					Emit("State", Version ? "Ready" : "Pending");
					Emit("Bytes", "123");
				}, DetailTextChanges([this] { return Version; }));
			}
		} Diagnostics;
		auto* Texture = Create<DTexture2D>("Diagnostic");
		auto Layout = CreateDetailLayoutBuilder();
		Layout->ApplyCustomization(Texture, Diagnostics);
		ASSERT_EQ(Layout->GetVisibleRowCount(), 1u);
		Layout->SetSearchText("Pending");
		EXPECT_EQ(Layout->GetVisibleRowCount(), 1u);
		++Diagnostics.Version;
		EXPECT_TRUE(Layout->RefreshSearchData());
		EXPECT_EQ(Layout->GetVisibleRowCount(), 0u);
		Layout->SetSearchText("Ready");
		EXPECT_EQ(Layout->GetVisibleRowCount(), 1u);
		EXPECT_FALSE(Layout->RefreshSearchData());
	}

	TEST_F(FAssetEditorFamilyTests, ReflectedDefinitionsDiscoverAllFamiliesWithoutToolkitBatches)
	{
		for (auto* Class : {DTexture2D::StaticClass(), DVolumeTexture::StaticClass(), DStaticMesh::StaticClass(),
			DMaterial::StaticClass(), DMaterialInstanceConstant::StaticClass(), DMaterialFunction::StaticClass(), DMaterialParameterCollection::StaticClass()})
		{
			const auto* Definition = FAssetDefinitionRegistry::Get().GetAssetDefinitionForClass(Class);
			ASSERT_NE(nullptr, Definition) << Class->GetName();
			EXPECT_FALSE(Definition->GetAssetDisplayName().empty());
			EXPECT_FALSE(Definition->GetAssetCategories().empty());
		}
		EXPECT_TRUE(Durin::Testing::GetReflectedEditors(AssetEditorSubsystem).empty());
	}

	TEST_F(FAssetEditorFamilyTests, InstanceOverrideSurvivesHistorySaveAndReload)
	{
		auto* Instance = Cast<DMaterialInstance>(Duplicate(*Fixtures.MaterialInstance));
		ASSERT_TRUE(Instance && Open(*Instance));
		const FScopedEditorTransactionContext Context(Host.Get());
		auto Toolkit = AssetEditorSubsystem->GetActiveAssetToolkit();
		ASSERT_TRUE(Toolkit);
		const bool Original = Instance->GetPropertyOverrides().bOverrideTwoSided;
		auto* Overrides = Instance->GetClass()->FindPropertyByName("PropertyOverrides");
		ASSERT_TRUE(Overrides);
		ASSERT_TRUE(Durin::PropertyEditor::MakePropertyHandle(FPropertyEditTarget::ForMember(Instance, Overrides))->SetValueFromCallback([Original](FProperty* Property, void* Storage, uint32 Index) {
				Property->ContainerPtrToValuePtr<FMaterialPropertyOverrides>(Storage, Index)->bOverrideTwoSided = !Original;
			}) == Durin::PropertyEditor::FPropertyAccess::Success);
		EXPECT_NE(Instance->GetPropertyOverrides().bOverrideTwoSided, Original);
		ASSERT_TRUE(Toolkit->Undo());
		EXPECT_EQ(Instance->GetPropertyOverrides().bOverrideTwoSided, Original);
		ASSERT_TRUE(Toolkit->Redo());
		EXPECT_NE(Instance->GetPropertyOverrides().bOverrideTwoSided, Original);
		ASSERT_TRUE(Toolkit->SaveCurrent());
		Instance->MarkPackageDirty();
		ASSERT_TRUE(Toolkit->DiscardAsset(*Instance));
		auto* Reopened = Cast<DMaterialInstance>(Toolkit->GetActiveAsset());
		ASSERT_TRUE(Reopened);
		EXPECT_NE(Reopened->GetPropertyOverrides().bOverrideTwoSided, Original);
	}

	TEST_F(FAssetEditorFamilyTests, SelectingGraphNodeKeepsParameterControlsMounted)
	{
		auto* Material = Cast<DMaterial>(Duplicate(*Fixtures.Material));
		ASSERT_TRUE(Material && Open(*Material));
		auto Toolkit = std::dynamic_pointer_cast<FMonaAssetEditorToolkit>(AssetEditorSubsystem->GetActiveAssetToolkit());
		ASSERT_TRUE(Toolkit);
		FMonaWidgetRoot Root;
		ASSERT_TRUE(Root.SetSurface({1440, 1800}, 1));
		ASSERT_TRUE(Root.SetContent(Toolkit->GetWorkspaceContent()));
		auto Frame = [&] {
			Toolkit->Tick(0.f);
			Root.TickWidgets();
			Root.Update();
		};
		Frame();
		std::shared_ptr<MButton> Find;
		std::shared_ptr<MComboBox> Domain;
		FVector2f Point;
		for (float Y = 8; Y < 1800 && !Find; Y += 10)
			for (float X = 980; X < 1440 && !Find; X += 24)
				for (const auto& Entry : Root.GetBubblePath({X, Y}))
				{
					if (Entry.Widget->GetName() == FName("Domain")) Domain = std::dynamic_pointer_cast<MComboBox>(Entry.Widget);
					if (auto Button = std::dynamic_pointer_cast<MButton>(Entry.Widget); Button && Button->GetCaption() == "Find")
					{
						Find = Button;
						Point = {X, Y};
					}
				}
		ASSERT_TRUE(Find && Domain);
		ASSERT_TRUE(Root.Dispatch({EMonaInput::Down, Point}));
		ASSERT_TRUE(Root.Dispatch({EMonaInput::Up, Point}));
		Frame();
		EXPECT_FALSE(Domain->IsMounted());
		EXPECT_TRUE(Find->IsMounted());
	}

	TEST_F(FAssetEditorFamilyTests, InstanceParameterEditPreservesRenderingControls)
	{
		auto* Instance = Cast<DMaterialInstanceConstant>(Duplicate(*Fixtures.MaterialInstance));
		ASSERT_TRUE(Instance);
		ASSERT_TRUE(Open(*Instance));
		auto Toolkit = std::dynamic_pointer_cast<FMonaAssetEditorToolkit>(AssetEditorSubsystem->GetActiveAssetToolkit());
		ASSERT_TRUE(Toolkit);
		FMonaWidgetRoot Root;
		ASSERT_TRUE(Root.SetSurface({1280, 900}, 1));
		ASSERT_TRUE(Root.SetContent(Toolkit->GetWorkspaceContent()));
		Root.TickWidgets();
		Root.Update();
		auto FindRendering = [&]() -> std::shared_ptr<MWidget> {
			for (float Y = 6; Y < 900; Y += 10)
				for (float X = 880; X < 1280; X += 36)
					for (const auto& Entry : Root.GetBubblePath({X, Y}))
						if (Entry.Widget->GetName() == FName("Override Two sided")) return Entry.Widget;
			return {};
		};
		const auto Toggle = FindRendering();
		ASSERT_TRUE(Toggle);
		ASSERT_TRUE(Instance->SetScalarParameterValue(AssetForge::Builtins::MaterialParameters::OpacityName(), 0.375f));
		Root.TickWidgets();
		Root.Update();
		EXPECT_EQ(Toggle, FindRendering());
		Instance->GetPackage()->ClearDirty();
	}

	TEST_F(FAssetEditorFamilyTests, MaterialAndInstanceOwnSeparateToolkitsAndSaveThroughTheirEditors)
	{
		for (auto* Source : {static_cast<DObject*>(Fixtures.Material), static_cast<DObject*>(Fixtures.MaterialInstance)})
		{
			auto* Object = Duplicate(*Source);
			ASSERT_NE(nullptr, Object);
			ASSERT_TRUE(Open(*Object));
			auto* EditorInstance = Durin::Testing::FindReflectedEditor(AssetEditorSubsystem, Object, EAssetOpenMethod::Edit);
			ASSERT_NE(nullptr, EditorInstance);
			const auto Opacity = AssetForge::Builtins::MaterialParameters::OpacityName();
			auto* Instance = Cast<DMaterialInstanceConstant>(Object);
			if (Instance) ASSERT_TRUE(Instance->SetScalarParameterValue(Opacity, 0.375f));
			ASSERT_TRUE(EditorInstance->GetToolkit()->SaveCurrent());
			if (Instance) ASSERT_TRUE(Instance->SetScalarParameterValue(Opacity, 0.75f));
			Object->MarkPackageDirty();
			ASSERT_TRUE(EditorInstance->GetToolkit()->DiscardAsset(*Object));
			Object = EditorInstance->GetEditingObjects().front();
			if (Source == Fixtures.MaterialInstance)
			{
				auto* Reopened = Cast<DMaterialInstance>(Object);
				ASSERT_TRUE(Reopened);
				float Value = 0;
				ASSERT_TRUE(Reopened->GetScalarParameterValue(Opacity, Value));
				EXPECT_FLOAT_EQ(Value, 0.375f);
			}
			EXPECT_FALSE(Open(*Object, EAssetOpenMethod::View));
			EXPECT_EQ(nullptr, AssetEditorSubsystem->OpenAssetEditor(EditorInstance->GetClass(), {
				.OpenArgs = {.AssetEditors = AssetEditorSubsystem, .OpenMethod = EAssetOpenMethod::View, .InstanceRole = "BypassAttempt"}, .Assets = {Object}}));
			EXPECT_TRUE(Open(*Object));
		}
		const auto EditorInstances = Durin::Testing::GetReflectedEditors(AssetEditorSubsystem);
		ASSERT_EQ(2u, EditorInstances.size());
		EXPECT_NE(EditorInstances.front()->GetToolkit(), EditorInstances.back()->GetToolkit());
	}

	TEST_F(FAssetEditorFamilyTests, MaterialExitReportsSourceAndIgnoresDiscardedPreview)
	{
		auto* Source = Create<DMaterial>("MaterialExitSource");
		ASSERT_NE(nullptr, Source);
		auto* SourcePackage = Source->GetPackage();
		ASSERT_TRUE(SavePackage(SourcePackage));
		ASSERT_TRUE(Open(*Source));
		const auto Toolkit = AssetEditorSubsystem->GetActiveAssetToolkit();
		ASSERT_TRUE(Toolkit);

		const auto Objects = GDObjectArray.GetObjectsOfClass<DMaterial>(EObjectQueryScope::LiveOnly);
		const auto Preview = std::ranges::find_if(Objects, [&](DObject* Object) {
			return Object->GetFName() == Source->GetFName()
				&& Object->HasAnyObjectFlags(EObjectFlags::Transient);
		});
		ASSERT_NE(Preview, Objects.end());
		auto* Working = *Preview;
		auto* PreviewPackage = Working->GetPackage();
		ASSERT_NE(nullptr, PreviewPackage);

		const auto OriginalPosition = Source->GetRootPosition();
		Working->SetRootPosition(OriginalPosition.first + 32, OriginalPosition.second);
		ASSERT_TRUE(PreviewPackage->IsDirty());
		EXPECT_FALSE(SourcePackage->IsDirty());
		EXPECT_FALSE(std::ranges::contains(FEditorFileUtils::GetDirtyPackages(true, true), PreviewPackage));
		const auto DraftChanges = Toolkit->GetUnsavedChanges();
		ASSERT_EQ(1u, DraftChanges.size());
		EXPECT_EQ(Source->GetName(), DraftChanges.front().Label);
		EXPECT_EQ(Source->GetObjectPath(), DraftChanges.front().ResourcePath);
		ASSERT_TRUE(AssetEditorSubsystem->SaveAllEditedAssets());
		EXPECT_EQ(Working->GetRootPosition(), Source->GetRootPosition());
		EXPECT_FALSE(SourcePackage->IsDirty());

		Source->MarkPackageDirty();
		const auto SourceChanges = Toolkit->GetUnsavedChanges();
		ASSERT_EQ(1u, SourceChanges.size());
		EXPECT_EQ(Source->GetName(), SourceChanges.front().Label);
		EXPECT_TRUE(std::ranges::contains(FEditorFileUtils::GetDirtyPackages(true, true), SourcePackage));
		ASSERT_TRUE(AssetEditorSubsystem->SaveAllEditedAssets());

		const auto SavedPosition = Source->GetRootPosition();
		Working->SetRootPosition(OriginalPosition.first, OriginalPosition.second);
		EXPECT_FALSE(Toolkit->CloseWindow(EAssetEditorCloseReason::AssetEditorHostClosed));
		EXPECT_TRUE(Toolkit->IsEditorOpen());
		ASSERT_TRUE(Toolkit->DiscardAsset(*Source));
		ASSERT_TRUE(Toolkit->CloseWindow(EAssetEditorCloseReason::AssetEditorHostClosed));
		EXPECT_TRUE(Toolkit->IsClosed());
		EXPECT_TRUE(Toolkit->GetUnsavedChanges().empty());
		EXPECT_EQ(SavedPosition, Source->GetRootPosition());
		const auto DirtyPackages = FEditorFileUtils::GetDirtyPackages(true, true);
		EXPECT_FALSE(std::ranges::contains(DirtyPackages, PreviewPackage));
		EXPECT_FALSE(std::ranges::contains(DirtyPackages, SourcePackage));
	}

	TEST_F(FAssetEditorFamilyTests, MaterialFamiliesRejectGroupingAndOpenOneToolkitPerAsset)
	{
		const std::array Families{
			std::array<DObject*, 2>{Duplicate(*Fixtures.Material), Duplicate(*Fixtures.Material)},
			std::array<DObject*, 2>{Duplicate(*Fixtures.MaterialInstance), Duplicate(*Fixtures.MaterialInstance)},
			std::array<DObject*, 2>{Create<DMaterialFunction>("FirstFunction"), Create<DMaterialFunction>("SecondFunction")}};
		for (const auto& Assets : Families)
		{
			FAssetOpenArgs Args{.AssetEditors = AssetEditorSubsystem, .bCreateSingleEditor = true};
			for (auto* Asset : Assets)
			{
				ASSERT_NE(nullptr, Asset);
				FSoftObjectPath Path;
				ASSERT_TRUE(FSoftObjectPath::TryCreate(Asset->GetObjectPath(), Path));
				Args.Assets.push_back({Path, Asset->GetClass()->GetQualifiedName().ToString()});
			}
			EXPECT_FALSE(AssetEditorSubsystem->OpenAssets(Args));
			EXPECT_TRUE(FToolkitManager::Get().GetToolkits(AssetEditorSubsystem).empty());

			Args.bCreateSingleEditor = false;
			ASSERT_TRUE(AssetEditorSubsystem->OpenAssets(Args));
			const auto Toolkits = FToolkitManager::Get().GetToolkits(AssetEditorSubsystem);
			ASSERT_EQ(2u, Toolkits.size());
			for (const auto& Toolkit : Toolkits) EXPECT_EQ(1u, Toolkit->GetEditingObjects().size());
			const auto* Editor = Toolkits.front()->GetOwningAssetEditor();
			ASSERT_NE(nullptr, Editor);
			Args.InstanceRole = "DirectGroup";
			EXPECT_EQ(nullptr, AssetEditorSubsystem->OpenAssetEditor(Editor->GetClass(),
				{.OpenArgs = Args, .Assets = {Assets.begin(), Assets.end()}}));
			ASSERT_TRUE(AssetEditorSubsystem->CloseAllAssetEditors());
		}
	}

	TEST_F(FAssetEditorFamilyTests, MixedDirectMeshAndGenericInspectorGroupsRejectBothInputOrders)
	{
		FSoftObjectPath CubePath, MeshPath;
		ASSERT_TRUE(FSoftObjectPath::TryCreate(Fixtures.DirectionalCube->GetObjectPath(), CubePath));
		ASSERT_TRUE(FSoftObjectPath::TryCreate(Fixtures.StaticMesh->GetObjectPath(), MeshPath));
		std::vector<FAssetOpenTarget> Targets{
			{CubePath, Fixtures.DirectionalCube->GetClass()->GetQualifiedName().ToString()},
			{MeshPath, Fixtures.StaticMesh->GetClass()->GetQualifiedName().ToString()}};
		for (int Order = 0; Order != 2; ++Order)
		{
			const auto Result = AssetEditorSubsystem->OpenAssets({.AssetEditors = AssetEditorSubsystem, .Assets = Targets,
				.OpenMethod = EAssetOpenMethod::View, .bCreateSingleEditor = true});
			EXPECT_FALSE(Result);
			EXPECT_TRUE(Durin::FToolkitManager::Get().GetToolkits(AssetEditorSubsystem).empty());
			EXPECT_TRUE(AssetEditorSubsystem->GetAllOpenEditors().empty());
			std::ranges::reverse(Targets);
		}
	}

	TEST_F(FAssetEditorFamilyTests, RepeatedOpensReleaseNativeDocumentHostsAndAssociations)
	{
		auto* Volume = Create<DVolumeTexture>("RepeatedVolume");
		for (DObject* Asset : std::array<DObject*, 3>{Fixtures.ParentTexture, Volume, Fixtures.StaticMesh})
		{
			ASSERT_TRUE(Asset);
			SCOPED_TRACE(Asset->GetObjectPath());
			for (int Cycle = 0; Cycle < 3; ++Cycle)
			{
				ASSERT_TRUE(Open(*Asset));
				auto Toolkit = AssetEditorSubsystem->GetActiveAssetToolkit();
				ASSERT_TRUE(Toolkit);
				ASSERT_TRUE(Open(*Asset));
				EXPECT_EQ(AssetEditorSubsystem->GetActiveAssetToolkit(), Toolkit);
				ASSERT_EQ(FToolkitManager::Get().GetToolkits(AssetEditorSubsystem).size(), 1u);
				ASSERT_TRUE(Toolkit->CloseWindow(EAssetEditorCloseReason::AssetEditorHostClosed));
				EXPECT_TRUE(Toolkit->IsClosed());
				EXPECT_FALSE(AssetEditorSubsystem->FindEditorForAsset(Asset, false));
				EXPECT_TRUE(FToolkitManager::Get().GetToolkits(AssetEditorSubsystem).empty());
				std::weak_ptr<FAssetEditorToolkit> Retired = Toolkit;
				Toolkit.reset();
				EXPECT_TRUE(Retired.expired());
			}
		}
	}

	TEST_F(FAssetEditorFamilyTests, MeshIsReadOnlyAndVolumeAndCollectionSupportView)
	{
		ASSERT_TRUE(Open(*Fixtures.StaticMesh));
		const auto Mesh = Durin::FToolkitManager::Get().GetToolkits(AssetEditorSubsystem).front();
		EXPECT_TRUE(Durin::Testing::GetReflectedEditors(AssetEditorSubsystem).empty());
		EXPECT_EQ(nullptr, Mesh->GetOwningAssetEditor());
		EXPECT_EQ(Mesh.get(), AssetEditorSubsystem->FindEditorForAsset(Fixtures.StaticMesh, false));
		EXPECT_FALSE(Mesh->CanSaveCurrent());
		EXPECT_FALSE(Mesh->SaveCurrent());
		EXPECT_FALSE(Mesh->CanUndo());
		EXPECT_TRUE(Mesh->IsReadOnly());
		EXPECT_FALSE(Mesh->Undo());
		auto* Volume = Create<DVolumeTexture>("Volume");
		auto* Collection = Create<DMaterialParameterCollection>("Collection");
		ASSERT_NE(nullptr, Volume); ASSERT_NE(nullptr, Collection);
		for (auto* Object : {static_cast<DObject*>(Volume), static_cast<DObject*>(Collection)})
		{
			ASSERT_TRUE(Open(*Object, EAssetOpenMethod::View));
			auto* View = Durin::Testing::FindReflectedEditor(AssetEditorSubsystem, Object, EAssetOpenMethod::View);
			ASSERT_NE(nullptr, View);
			EXPECT_FALSE(View->GetToolkit()->SaveCurrent());
			ASSERT_TRUE(Open(*Object));
			EXPECT_NE(View, Durin::Testing::FindReflectedEditor(AssetEditorSubsystem, Object, EAssetOpenMethod::Edit));
		}
	}

	TEST_F(FAssetEditorFamilyTests, FunctionDefinitionOpensThroughTheSameEditorPipeline)
	{
		auto* Function = Create<DMaterialFunction>("Function");
		ASSERT_NE(nullptr, Function);
		ASSERT_TRUE(Open(*Function));
		auto* EditorInstance = Durin::Testing::FindReflectedEditor(AssetEditorSubsystem, Function, EAssetOpenMethod::Edit);
		ASSERT_NE(nullptr, EditorInstance);
		EXPECT_TRUE(EditorInstance->GetToolkit()->CanSaveCurrent());
		EXPECT_FALSE(Open(*Function, EAssetOpenMethod::View));
		EXPECT_TRUE(EditorInstance->CloseWindow(EAssetEditorCloseReason::AssetEditorHostClosed));
	}

	TEST_F(FAssetEditorFamilyTests, MaterialAndFunctionRestoreSeparateProfiles)
	{
		auto* Material = Duplicate(*Fixtures.Material);
		auto* Function = Create<DMaterialFunction>("ConsolidatedFunction");
		ASSERT_NE(nullptr, Material);
		ASSERT_NE(nullptr, Function);
		ASSERT_TRUE(SavePackage(Function->GetPackage()));
		ASSERT_TRUE(Open(*Material));
		const auto MaterialToolkit = AssetEditorSubsystem->GetActiveAssetToolkit();
		ASSERT_TRUE(Open(*Function));
		const auto FunctionToolkit = AssetEditorSubsystem->GetActiveAssetToolkit();
		ASSERT_NE(MaterialToolkit, FunctionToolkit);
		const auto MaterialProfile = MaterialToolkit->GetLayoutProfileKey();
		const auto FunctionProfile = FunctionToolkit->GetLayoutProfileKey();
		EXPECT_NE(MaterialProfile, FunctionProfile);
		Function->MarkPackageDirty();
		EXPECT_TRUE(FunctionToolkit->IsAssetDirty(*Function));
		EXPECT_EQ(FunctionToolkit->GetUnsavedChanges().size(), 1u);
		ASSERT_TRUE(AssetEditorSubsystem->SaveAllEditedAssets());
		EXPECT_FALSE(FunctionToolkit->IsAssetDirty(*Function));
		ASSERT_TRUE(Open(*Material));
		EXPECT_EQ(MaterialToolkit, AssetEditorSubsystem->GetActiveAssetToolkit());
		const auto Snapshot = AssetEditorSubsystem->CaptureEditorState();
		ASSERT_TRUE(AssetEditorSubsystem->CloseAllAssetEditors());
		ASSERT_TRUE(AssetEditorSubsystem->RestoreEditorState(Snapshot));
		for (const auto& [Asset, Profile] : std::array{
			std::pair{Material, MaterialProfile}, std::pair{static_cast<DObject*>(Function), FunctionProfile}})
		{
			auto* Restored = Testing::FindReflectedEditor(AssetEditorSubsystem, Asset, EAssetOpenMethod::Edit);
			ASSERT_NE(nullptr, Restored);
			EXPECT_EQ(Profile, Restored->GetToolkit()->GetLayoutProfileKey());
		}
	}

	TEST_F(FAssetEditorFamilyTests, SameNamedDocumentsActivateAndCloseIndependently)
	{
		std::vector<FAssetOpenTarget> Targets;
		for (int I = 0; I < 2; ++I)
		{
			FPackagePath Package;
			ASSERT_TRUE(FPackagePath::TryCreate(std::format("/EditorFamilies/Group{}/Same", I), Package));
			auto* Texture = NewObject<DTexture2D>(CreatePackage(Package), "Same");
			ASSERT_TRUE(Texture);
			FSoftObjectPath Path;
			ASSERT_TRUE(FSoftObjectPath::TryCreate(Texture->GetObjectPath(), Path));
			Targets.push_back({Path, Texture->GetClass()->GetQualifiedName().ToString()});
		}
		ASSERT_TRUE(AssetEditorSubsystem->OpenAssets({.AssetEditors = AssetEditorSubsystem, .Assets = Targets,
			.bCreateSingleEditor = true}));
		auto Toolkit = AssetEditorSubsystem->GetActiveAssetToolkit();
		ASSERT_TRUE(Toolkit);
		const auto Objects = Toolkit->GetEditingObjects();
		ASSERT_EQ(Objects.size(), Targets.size());
		ASSERT_TRUE(Toolkit->ActivateAsset(*Objects.back()));
		EXPECT_EQ(Toolkit->GetActiveAsset(), Objects.back());
		ASSERT_TRUE(Toolkit->RequestCloseAsset(*Objects.back()));
		EXPECT_EQ(Toolkit->GetEditingObjects(), std::vector<DObject*>{Objects.front()});
		EXPECT_EQ(Toolkit->GetActiveAsset(), Objects.front());
	}

	TEST_F(FAssetEditorFamilyTests, TextureHistoryAndSaveFollowTheActiveDocument)
	{
		const FScopedEditorTransactionContext Context(Host.Get());
		auto* First = Create<DTexture2D>("FirstTexture");
		auto* Second = Create<DTexture2D>("SecondTexture");
		ASSERT_TRUE(First && Second);
		auto Image = Durin::Image::FImage::TryCreate({.Width = 2, .Height = 2,
			.Format = Durin::Image::ERawImageFormat::RGBA8}, FByteBuffer(16, std::byte{42}));
		ASSERT_TRUE(Image);
		FTextureSource Source;
		ASSERT_TRUE(Source.Init2D(Image->GetView(), 4, 0, ETextureSourceCompression::Raw));
		Second->SetSource(std::move(Source));
		std::vector<FAssetOpenTarget> Targets;
		for (auto* Asset : {First, Second})
		{
			FSoftObjectPath Path;
			ASSERT_TRUE(FSoftObjectPath::TryCreate(Asset->GetObjectPath(), Path));
			Targets.push_back({Path, Asset->GetClass()->GetQualifiedName().ToString()});
		}
		ASSERT_TRUE(AssetEditorSubsystem->OpenAssets({.AssetEditors = AssetEditorSubsystem, .Assets = Targets,
			.bCreateSingleEditor = true}));
		const auto Toolkit = AssetEditorSubsystem->GetActiveAssetToolkit();
		ASSERT_TRUE(Toolkit);
		ASSERT_EQ(Toolkit->GetEditingObjects().size(), 2u);
		const bool Unedited = First->IsSRGB();
		const bool Original = Second->IsSRGB();
		ASSERT_TRUE(Toolkit->ActivateAsset(*Second));
		ASSERT_EQ(Toolkit->GetActiveAsset(), Second);
		auto* SRGB = Second->GetClass()->FindPropertyByName("bSRGB");
		ASSERT_TRUE(SRGB);
		auto SetSRGB = [&](bool Value) {
			return Durin::PropertyEditor::MakePropertyHandle(FPropertyEditTarget::ForMember(Second, SRGB))->SetValue(Value) == Durin::PropertyEditor::FPropertyAccess::Success;
		};
		ASSERT_TRUE(SetSRGB(!Original));
		ASSERT_NE(Second->IsSRGB(), Original);
		EXPECT_EQ(First->IsSRGB(), Unedited);
		ASSERT_TRUE(Toolkit->Undo());
		EXPECT_EQ(Second->IsSRGB(), Original);
		ASSERT_TRUE(Toolkit->Redo());
		EXPECT_NE(Second->IsSRGB(), Original);
		ASSERT_TRUE(Second->FinishCachePlatformData());
		ASSERT_TRUE(Toolkit->SaveCurrent());
		EXPECT_FALSE(Second->GetPackage()->IsDirty());
		ASSERT_TRUE(Toolkit->RequestCloseAsset(*First));
		ASSERT_EQ(Toolkit->GetActiveAsset(), Second);
		ASSERT_TRUE(SetSRGB(Original));
		ASSERT_EQ(Second->IsSRGB(), Original);
		ASSERT_TRUE(Second->FinishCachePlatformData());
		ASSERT_TRUE(Toolkit->DiscardAsset(*Second));
		auto* Reloaded = Cast<DTexture2D>(Toolkit->GetActiveAsset());
		ASSERT_TRUE(Reloaded && Reloaded != Second);
		EXPECT_NE(Reloaded->IsSRGB(), Original);
	}

	TEST_F(FAssetEditorFamilyTests, VolumeAnd2DTexturesRestoreSeparateProfiles)
	{
		auto* Texture = Duplicate(*Fixtures.ParentTexture);
		auto* Volume = Create<DVolumeTexture>("ConsolidatedVolume");
		ASSERT_NE(nullptr, Texture);
		ASSERT_NE(nullptr, Volume);
		FVolumeTextureSourceData Source{.Width = 2, .Height = 2, .Depth = 2,
			.Format = EVolumeTextureFormat::R8_UNORM};
		ASSERT_TRUE(Source.SetVoxelBytes(FByteBuffer(8, std::byte{17})));
		auto Prepared = PrepareVolumeTextureSource(Source);
		ASSERT_TRUE(Prepared);
		Volume->SetSource(std::move(*Prepared));
		(void)FAssetCompilingManager::Get().FinishCompilationForObject(*Volume);
		ASSERT_TRUE(SavePackage(Volume->GetPackage()));
		ASSERT_TRUE(Open(*Texture));
		const auto TextureToolkit = AssetEditorSubsystem->GetActiveAssetToolkit();
		ASSERT_TRUE(Open(*Volume));
		const auto VolumeToolkit = AssetEditorSubsystem->GetActiveAssetToolkit();
		ASSERT_NE(TextureToolkit, VolumeToolkit);
		const auto TextureProfile = TextureToolkit->GetLayoutProfileKey();
		const auto VolumeProfile = VolumeToolkit->GetLayoutProfileKey();
		EXPECT_NE(TextureProfile, VolumeProfile);
		Volume->MarkPackageDirty();
		EXPECT_TRUE(VolumeToolkit->IsAssetDirty(*Volume));
		EXPECT_FALSE(TextureToolkit->IsAssetDirty(*TextureToolkit->GetActiveAsset()));
		ASSERT_TRUE(VolumeToolkit->SaveAsset(*Volume));
		const auto Snapshot = AssetEditorSubsystem->CaptureEditorState();
		ASSERT_TRUE(AssetEditorSubsystem->CloseAllAssetEditors());
		ASSERT_TRUE(AssetEditorSubsystem->RestoreEditorState(Snapshot));
		for (const auto& [Asset, Profile] : std::array{
			std::pair{Texture, TextureProfile}, std::pair{static_cast<DObject*>(Volume), VolumeProfile}})
		{
			auto* Restored = Testing::FindReflectedEditor(AssetEditorSubsystem, Asset, EAssetOpenMethod::Edit);
			ASSERT_NE(nullptr, Restored);
			EXPECT_EQ(Profile, Restored->GetToolkit()->GetLayoutProfileKey());
		}
	}

	TEST_F(FAssetEditorFamilyTests, CollectionToolbarTracksDefaultsWithoutToolkitTick)
	{
		auto* Collection = Create<DMaterialParameterCollection>("ToolbarCollection");
		ASSERT_TRUE(Collection);
		const FMaterialParameterCollectionDeclaration Declaration{.Id = FGuid::NewGuid(), .Name = FName("Parameter"), .DefaultValue = FVector4(1)};
		ASSERT_TRUE(Collection->SetDeclarations(std::span{&Declaration, 1}));
		ASSERT_TRUE(SavePackage(Collection->GetPackage()));
		ASSERT_TRUE(Open(*Collection));
		auto Toolkit = std::dynamic_pointer_cast<FMonaAssetEditorToolkit>(AssetEditorSubsystem->GetActiveAssetToolkit());
		ASSERT_TRUE(Toolkit);
		FMonaWidgetRoot Root;
		ASSERT_TRUE(Root.SetSurface({1280, 720}, 1));
		ASSERT_TRUE(Root.SetContent(Toolkit->GetWorkspaceContent()));
		Root.TickWidgets();
		Root.Update();
		auto FindDescription = [&]() -> std::shared_ptr<MLabel> {
			for (float Y = 6; Y < 160; Y += 8)
				for (float X = 6; X < 1280; X += 32)
					if (auto Label = std::dynamic_pointer_cast<MLabel>(Root.Pick({X, Y})); Label && Label->GetText().contains("uniform bytes"))
						return Label;
			return {};
		};
		const auto Description = FindDescription();
		ASSERT_TRUE(Description);
		const auto Previous = Description->GetText();
		ASSERT_TRUE(Collection->SetDefaultValue(Declaration.Id, FVector4(3)));
		Root.Update();
		EXPECT_NE(Description->GetText(), Previous);
		EXPECT_TRUE(Description->GetText().ends_with(std::format("Defaults {}", Collection->GetDefaultsRevision())));
		Collection->GetPackage()->ClearDirty();
	}

	TEST_F(FAssetEditorFamilyTests, CollectionDiscardPublishesReplacementRootsAndAssociations)
	{
		auto* Collection = Create<DMaterialParameterCollection>("ReloadCollection");
		ASSERT_NE(nullptr, Collection);
		const FMaterialParameterCollectionDeclaration Declaration{.Id = FGuid::NewGuid(), .Name = FName("Parameter"), .DefaultValue = FVector4(1)};
		ASSERT_TRUE(Collection->SetDeclarations(std::span{&Declaration, 1}));
		ASSERT_TRUE(SavePackage(Collection->GetPackage()));
		CollectionSubsystemRegistration = std::make_unique<FWorldSubsystemRegistration>(FSubsystemDescriptor{.Type = DMaterialParameterCollectionSubsystem::StaticClass()});
		CollectionWorld.Reset(NewObject<DWorld>());
		ASSERT_TRUE(CollectionWorld->InitWorld());
		auto* WorldState = CollectionWorld->GetSubsystem<DMaterialParameterCollectionSubsystem>();
		ASSERT_NE(nullptr, WorldState);
		ASSERT_TRUE(WorldState->SetValue(*Collection, Declaration.Name, FVector4(7)));
		ASSERT_TRUE(Open(*Collection));
		auto* EditorInstance = Durin::Testing::FindReflectedEditor(AssetEditorSubsystem, Collection, EAssetOpenMethod::Edit);
		ASSERT_NE(nullptr, EditorInstance);
		ASSERT_TRUE(Collection->SetDefaultValue(Declaration.Id, FVector4(3)));
		EXPECT_TRUE(EditorInstance->GetToolkit()->IsAssetDirty(*Collection));
		EXPECT_TRUE(WorldState->SetValue(*Collection, Declaration.Name, FVector4(8)));
		ASSERT_TRUE(EditorInstance->GetToolkit()->DiscardAsset(*Collection));
		const auto Objects = EditorInstance->GetEditingObjects();
		ASSERT_EQ(1u, Objects.size());
		EXPECT_NE(Collection, Objects.front());
		EXPECT_EQ(EditorInstance, AssetEditorSubsystem->FindEditorForAsset(Objects.front(), false));
		EXPECT_TRUE(AssetEditorSubsystem->FindEditorsForAsset(Collection).empty());
		EXPECT_EQ(EditorInstance->GetToolkit()->GetActiveAsset(), Objects.front());
		auto* Replacement = Cast<DMaterialParameterCollection>(Objects.front());
		ASSERT_NE(nullptr, Replacement);
		FVector4 Override;
		EXPECT_TRUE(WorldState->GetValue(*Replacement, Declaration.Name, Override));
		EXPECT_EQ(FVector4(1, 0, 0, 0), Override);
		EXPECT_TRUE(WorldState->SetValue(*Replacement, Declaration.Name, FVector4(9)));
	}

	TEST_F(FAssetEditorFamilyTests, DirectMeshRelocationRestoreAndUnsupportedReloadPreserveTheInspector)
	{
		auto* Object = Duplicate(*Fixtures.StaticMesh);
		ASSERT_NE(nullptr, Object);
		(void)FAssetCompilingManager::Get().FinishCompilationForObject(*Object);
		ASSERT_TRUE(Open(*Object));
		const auto Edit = AssetEditorSubsystem->GetActiveAssetToolkit();
		ASSERT_TRUE(Edit);
		EXPECT_EQ(nullptr, Edit->GetOwningAssetEditor());
		EXPECT_TRUE(AssetEditorSubsystem->OpenEditorForAsset(Object));
		EXPECT_EQ(Edit, AssetEditorSubsystem->GetActiveAssetToolkit());
		FSoftObjectPath Source;
		ASSERT_TRUE(FSoftObjectPath::TryCreate(Object->GetObjectPath(), Source));
		ASSERT_TRUE(AssetEditorSubsystem->OpenAssets({.AssetEditors = AssetEditorSubsystem,
			.Assets = {{Source, Object->GetClass()->GetQualifiedName().ToString()}}, .OpenMethod = EAssetOpenMethod::View,
			.ToolkitMode = EToolkitMode::WorldCentric, .InstanceRole = "Inspection", .bPrimary = false}));
		const auto View = AssetEditorSubsystem->GetActiveAssetToolkit();
		ASSERT_NE(Edit, View);
		EXPECT_TRUE(Durin::Testing::GetReflectedEditors(AssetEditorSubsystem).empty());
		for (const auto& Toolkit : {Edit, View})
		{
			EXPECT_TRUE(Toolkit->IsReadOnly());
			EXPECT_FALSE(Toolkit->SaveCurrent());
			EXPECT_FALSE(Toolkit->Undo());
		}
		const auto Profile = Edit->GetLayoutProfileKey();
		FPackageReloadRequest Request{.Packages = {Object->GetPackage()}};
		ASSERT_TRUE(AssetEditorSubsystem->GetEditor()->PreparePackageReload(Request));
		const auto Reload = ReloadPackages(Request).Wait();
		EXPECT_EQ(EPackageReloadStatus::Failed, Reload.Status);
		EXPECT_EQ(EPackageReloadFailure::Unsupported, Reload.Failure);
		EXPECT_EQ(Edit.get(), AssetEditorSubsystem->FindEditorForAsset(Object, false));
		FPackagePath Destination;
		ASSERT_TRUE(FPackagePath::TryCreate(Source.GetPackagePath().ToString() + "Moved", Destination));
		const auto TargetText = Destination.ToString();
		const FAssetRenameData Rename{TWeakObjectPtr<DObject>(Object), TargetText.substr(0, TargetText.find_last_of('/')), Destination.GetPackageName()};
		ASSERT_TRUE(IAssetTools::Get().RenameAssets(std::span{&Rename, 1}));
		for (const auto& Toolkit : {Edit, View})
			EXPECT_EQ(Object->GetObjectPath(), Toolkit->GetActiveAsset()->GetObjectPath());
		EXPECT_EQ(Profile, Edit->GetLayoutProfileKey());
		CollectGarbage(Durin::EObjectFlags::Standalone);
		EXPECT_EQ(Edit.get(), AssetEditorSubsystem->FindEditorForAsset(Object, false));
		auto* Second = Duplicate(*Fixtures.StaticMesh);
		ASSERT_NE(nullptr, Second);
		FSoftObjectPath MovedPath, SecondPath;
		ASSERT_TRUE(FSoftObjectPath::TryCreate(Object->GetObjectPath(), MovedPath));
		ASSERT_TRUE(FSoftObjectPath::TryCreate(Second->GetObjectPath(), SecondPath));
		ASSERT_TRUE(AssetEditorSubsystem->OpenAssets({.AssetEditors = AssetEditorSubsystem,
			.Assets = {{MovedPath, Object->GetClass()->GetQualifiedName().ToString()}, {SecondPath, Second->GetClass()->GetQualifiedName().ToString()}},
			.OpenMethod = EAssetOpenMethod::View, .ToolkitMode = EToolkitMode::WorldCentric,
			.InstanceRole = "GroupInspection", .bPrimary = false, .bCreateSingleEditor = true}));
		EXPECT_EQ(2u, AssetEditorSubsystem->GetActiveAssetToolkit()->GetEditingObjects().size());
		const auto Group = AssetEditorSubsystem->GetActiveAssetToolkit();
		ASSERT_TRUE(AssetEditorSubsystem->OpenAssets({.AssetEditors = AssetEditorSubsystem,
			.Assets = {{SecondPath, Second->GetClass()->GetQualifiedName().ToString()}, {MovedPath, Object->GetClass()->GetQualifiedName().ToString()}},
			.OpenMethod = EAssetOpenMethod::View, .ToolkitMode = EToolkitMode::WorldCentric,
			.InstanceRole = "GroupInspection", .bPrimary = false, .bCreateSingleEditor = true}));
		EXPECT_EQ(Group, AssetEditorSubsystem->GetActiveAssetToolkit());
		const auto Snapshot = AssetEditorSubsystem->CaptureEditorState();
		ASSERT_EQ(3u, Snapshot.size());
		ASSERT_TRUE(AssetEditorSubsystem->CloseAllAssetEditors());
		EXPECT_TRUE(Edit->IsClosed()); EXPECT_TRUE(View->IsClosed());
		ASSERT_TRUE(AssetEditorSubsystem->RestoreEditorState(Snapshot));
		EXPECT_TRUE(Durin::Testing::GetReflectedEditors(AssetEditorSubsystem).empty());
		ASSERT_EQ(3u, Durin::FToolkitManager::Get().GetToolkits(AssetEditorSubsystem).size());
		for (const auto& Toolkit : Durin::FToolkitManager::Get().GetToolkits(AssetEditorSubsystem))
		{
			EXPECT_EQ(1u, Toolkit->GetEditingObjects().size());
			EXPECT_TRUE(Toolkit->IsPrimaryEditor());
			EXPECT_TRUE(Toolkit->GetInstanceKey().empty());
			if (Toolkit->GetOpenMethod() == EAssetOpenMethod::Edit)
			{
				EXPECT_EQ(Profile, Toolkit->GetLayoutProfileKey());
			}
		}
	}

	TEST_F(FAssetEditorFamilyTests, MaterialRelocationRekeysWorkingEditorAndRetainsSave)
	{
		auto* Object = Duplicate(*Fixtures.Material);
		ASSERT_NE(nullptr, Object);
		(void)FAssetCompilingManager::Get().FinishCompilationForObject(*Object);
		ASSERT_TRUE(Open(*Object));
		auto* EditorInstance = Durin::Testing::FindReflectedEditor(AssetEditorSubsystem, Object, EAssetOpenMethod::Edit);
		ASSERT_NE(nullptr, EditorInstance);
		const auto Profile = EditorInstance->GetToolkit()->GetLayoutProfileKey();
		FSoftObjectPath Source;
		ASSERT_TRUE(FSoftObjectPath::TryCreate(Object->GetObjectPath(), Source));
		FPackagePath Destination;
		ASSERT_TRUE(FPackagePath::TryCreate(Source.GetPackagePath().ToString() + "Moved", Destination));
		const auto TargetText = Destination.ToString();
		const FAssetRenameData Rename{TWeakObjectPtr<DObject>(Object), TargetText.substr(0, TargetText.find_last_of('/')), Destination.GetPackageName()};
		ASSERT_TRUE(IAssetTools::Get().RenameAssets(std::span{&Rename, 1}));
		EXPECT_EQ(Object->GetObjectPath(), EditorInstance->GetToolkit()->GetActiveAsset()->GetObjectPath());
		EXPECT_EQ(Profile, EditorInstance->GetToolkit()->GetLayoutProfileKey());
		EXPECT_TRUE(EditorInstance->GetToolkit()->CanSaveCurrent());
		EXPECT_TRUE(EditorInstance->GetToolkit()->SaveCurrent());
		const auto Snapshot = AssetEditorSubsystem->CaptureEditorState();
		ASSERT_TRUE(AssetEditorSubsystem->CloseAllAssetEditors());
		ASSERT_TRUE(AssetEditorSubsystem->RestoreEditorState(Snapshot));
		auto* Restored = Durin::Testing::FindReflectedEditor(AssetEditorSubsystem, Object, EAssetOpenMethod::Edit);
		ASSERT_NE(nullptr, Restored);
		EXPECT_EQ(Profile, Restored->GetToolkit()->GetLayoutProfileKey());
	}

	TEST_F(FAssetEditorFamilyTests, CleanMaterialSkipsConfirmationAndDirtyMaterialReloadsOnlyAfterAcceptance)
	{
		const FScopedEditorTransactionContext Context(Host.Get());
		auto* Original = Create<DMaterial>("ConfirmReloadMaterial");
		ASSERT_NE(nullptr, Original);
		ASSERT_TRUE(SavePackage(Original->GetPackage()));
		ASSERT_TRUE(Open(*Original));
		auto Toolkit = std::static_pointer_cast<MaterialEditor::FMaterialEditor>(AssetEditorSubsystem->GetActiveAssetToolkit());
		ASSERT_TRUE(Toolkit);
		Testing::FContentConfirmationTestHost Modal("Reload Packages");
		Toolkit->RequestReload();
		EXPECT_EQ(Modal.Prompts, 0);
		auto* Current = Toolkit->GetActiveAsset();
		ASSERT_NE(nullptr, Current);
		ASSERT_NE(Original, Current);
		Current->GetPackage()->MarkDirty();
		Toolkit->RequestReload();
		ASSERT_EQ(Toolkit->GetActiveAsset(), Current);
		EXPECT_TRUE(Current->GetPackage()->IsDirty());
		Modal.Choice = Testing::FContentConfirmationTestHost::EChoice::Accept;
		Toolkit->RequestReload();
		EXPECT_EQ(Modal.Prompts, 2);
		ASSERT_NE(nullptr, Toolkit->GetActiveAsset());
		ASSERT_NE(Current, Toolkit->GetActiveAsset());
		EXPECT_FALSE(Toolkit->GetActiveAsset()->GetPackage()->IsDirty());
	}

	TEST_F(FAssetEditorFamilyTests, DirtyFunctionReloadRequiresAnExplicitMonaDecision)
	{
		const FScopedEditorTransactionContext Context(Host.Get());
		auto* Original = Create<DMaterialFunction>("ConfirmReloadFunction");
		ASSERT_NE(nullptr, Original);
		ASSERT_TRUE(SavePackage(Original->GetPackage()));
		ASSERT_TRUE(Open(*Original));
		auto Toolkit = std::static_pointer_cast<MaterialEditor::FMaterialEditor>(AssetEditorSubsystem->GetActiveAssetToolkit());
		ASSERT_TRUE(Toolkit);
		Original->GetPackage()->MarkDirty();
		Toolkit->RequestReload();
		ASSERT_EQ(Toolkit->GetActiveAsset(), Original);
		ASSERT_TRUE(Original->GetPackage()->IsDirty());

		Testing::FContentConfirmationTestHost Modal("Reload Packages");
		using EChoice = Testing::FContentConfirmationTestHost::EChoice;
		Modal.AfterDecision = [&] { EXPECT_EQ(Toolkit->GetActiveAsset(), Original); };
		for (auto Choice : {EChoice::Cancel, EChoice::Escape, EChoice::Close})
		{
			Modal.Choice = Choice;
			Toolkit->RequestReload();
			ASSERT_EQ(Toolkit->GetActiveAsset(), Original);
			EXPECT_TRUE(Original->GetPackage()->IsDirty());
		}
		EXPECT_EQ(Modal.Prompts, 3);
		Modal.Choice = EChoice::Accept;
		Modal.AfterDecision = [&] { EXPECT_TRUE(Toolkit->OnDiscardAsset(*Original)); };
		Toolkit->RequestReload();
		ASSERT_EQ(Toolkit->GetActiveAsset(), Original);
		EXPECT_TRUE(Original->GetPackage()->IsDirty());

		Modal.AfterDecision = [&] { EXPECT_EQ(Toolkit->GetActiveAsset(), Original); };
		Toolkit->RequestReload();
		EXPECT_EQ(Modal.Prompts, 5);
		ASSERT_NE(nullptr, Toolkit->GetActiveAsset());
		ASSERT_NE(Toolkit->GetActiveAsset(), Original);
		EXPECT_FALSE(Toolkit->GetActiveAsset()->GetPackage()->IsDirty());
	}

	TEST_F(FAssetEditorFamilyTests, ExplicitReloadPublishesTheNewAssociationBeforeFunctionObservers)
	{
		const FScopedEditorTransactionContext Context(Host.Get());
		auto* Original = Create<DMaterialFunction>("ExplicitReloadFunction");
		ASSERT_NE(nullptr, Original);
		ASSERT_TRUE(SavePackage(Original->GetPackage()));
		ASSERT_TRUE(Open(*Original));
		const auto Toolkit = AssetEditorSubsystem->GetActiveAssetToolkit();
		const auto PackagePath = Original->GetPackage()->GetPackagePathIdentity();
		auto* EditorInstance = Toolkit->GetEditorInstance();
		ASSERT_NE(nullptr, EditorInstance);
		std::string Error;
		DObject* Published = nullptr;
		const auto Observer = GetMaterialFunctionChangedEvent().AddLambda([&](const DMaterialFunctionInterface& Function) {
			if (Function.GetPackage()->GetPackagePathIdentity() != PackagePath) return;
			Published = const_cast<DMaterialFunctionInterface*>(&Function);
			EXPECT_EQ(AssetEditorSubsystem->FindEditorForAsset(Published, false), EditorInstance);
			EXPECT_EQ(Toolkit->GetEditingObjects(), std::vector<DObject*>{Published});
		});
		const bool bReloaded = DPackageTools::ReloadPackages(std::array{Original->GetPackage()}, Error);
		GetMaterialFunctionChangedEvent().Remove(Observer);
		ASSERT_TRUE(bReloaded) << Error;
		ASSERT_NE(nullptr, Published);
		EXPECT_NE(Original, Published);
		ASSERT_TRUE(Open(*Published));
		EXPECT_EQ(Toolkit, AssetEditorSubsystem->GetActiveAssetToolkit());
	}

	TEST_F(FAssetEditorFamilyTests, VolumeDiscardReloadsItsSavedSourceThroughTheOwnedEditor)
	{
		auto* Volume = Create<DVolumeTexture>("ReloadVolume");
		ASSERT_NE(nullptr, Volume);
		auto SetSource = [&](std::byte Value) {
			FVolumeTextureSourceData Source{.Width = 2, .Height = 2, .Depth = 2, .Format = EVolumeTextureFormat::R8_UNORM};
			if (!Source.SetVoxelBytes(FByteBuffer(8, Value))) return false;
			auto Prepared = PrepareVolumeTextureSource(Source);
			if (!Prepared) return false;
			Volume->SetSource(std::move(*Prepared));
			return true;
		};
		ASSERT_TRUE(SetSource(std::byte{17}));
		(void)FAssetCompilingManager::Get().FinishCompilationForObject(*Volume);
		ASSERT_TRUE(SavePackage(Volume->GetPackage()));
		ASSERT_TRUE(Open(*Volume));
		auto* EditorInstance = Durin::Testing::FindReflectedEditor(AssetEditorSubsystem, Volume, EAssetOpenMethod::Edit);
		ASSERT_NE(nullptr, EditorInstance);
		ASSERT_TRUE(Open(*Volume, EAssetOpenMethod::View));
		auto* View = Testing::FindReflectedEditor(AssetEditorSubsystem, Volume, EAssetOpenMethod::View);
		ASSERT_NE(nullptr, View);
		ASSERT_TRUE(SetSource(std::byte{39}));
		ASSERT_TRUE(EditorInstance->GetToolkit()->DiscardAsset(*Volume));
		auto* Replacement = EditorInstance->GetEditingObjects().front();
		EXPECT_NE(Volume, Replacement);
		EXPECT_EQ(View->GetEditingObjects(), std::vector<DObject*>{Replacement});
		EXPECT_EQ(AssetEditorSubsystem->FindEditorsForAsset(Replacement).size(), 2u);
		EXPECT_TRUE(EditorInstance->GetToolkit()->SaveCurrent());
	}

	TEST_F(FAssetEditorFamilyTests, RetiredVolumeToolkitDoesNotCancelReopenedEditorsBuild)
	{
		auto* Volume = Create<DVolumeTexture>("ReviewReopenedVolume");
		ASSERT_NE(nullptr, Volume);
		auto SetSource = [&](std::byte Value) {
			FVolumeTextureSourceData Source{.Width = 2, .Height = 2, .Depth = 2, .Format = EVolumeTextureFormat::R8_UNORM};
			if (!Source.SetVoxelBytes(FByteBuffer(8, Value))) return false;
			auto Prepared = PrepareVolumeTextureSource(Source);
			if (!Prepared) return false;
			Volume->SetSource(std::move(*Prepared));
			return true;
		};
		ASSERT_TRUE(SetSource(std::byte{17}));
		(void)FAssetCompilingManager::Get().FinishCompilationForObject(*Volume);
		ASSERT_TRUE(SavePackage(Volume->GetPackage()));
		ASSERT_TRUE(Open(*Volume));
		auto Retired = AssetEditorSubsystem->GetActiveAssetToolkit();
		FToolkitManager::Get().CloseToolkit(*Retired);
		ASSERT_TRUE(Retired->IsClosed());
		ASSERT_EQ(nullptr, Retired->GetOwningAssetEditor());
		ASSERT_TRUE(Open(*Volume));
		const auto Current = AssetEditorSubsystem->GetActiveAssetToolkit();
		ASSERT_NE(Retired, Current);
		ASSERT_TRUE(SetSource(std::byte{39}));
		Volume->CachePlatformData(true);
		EXPECT_FALSE(Volume->IsAsyncCacheComplete());
		Retired.reset();
		EXPECT_TRUE(Volume->FinishCachePlatformData()) << "Destroying a closed toolkit canceled the new editor's build";
		Volume->GetPackage()->ClearDirty();
	}
}
