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
#include "Editor/EditorEngineTestSupport.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "Toolkits/AssetEditor.h"
#include "Toolkits/AssetEditorToolkit.h"
#include "AssetDefinition/AssetDefinition.h"
#include "AssetDefinition/AssetDefinitionRegistry.h"
#include "MaterialEditorModule.h"
#include "FMaterialEditor.h"
#include "Editor/ContentConfirmationTestHost.h"
#include "Widgets/MControls.h"
#include "Settings/EditorSettings.h"
#include "StaticMeshEditorModule.h"
#include "Toolkits/MonaAssetEditorToolkit.h"
#include "TextureEditorModule.h"
#include "FTextureEditorToolkit.h"
#include "Workspace/TextureWorkspace.h"
#include "Workspace/MTextureEditorViewport.h"
#include "Widgets/MonaWidgetRoot.h"
#include "PropertyEditor/DetailTextRows.h"
#include "PropertyEditor/DetailCustomization.h"
#include "PropertyEditor/RetainedPropertyLayout.h"
#include "Materials/MaterialFunction.h"
#include "Materials/MaterialExpression.h"
#include "Materials/MaterialParameterCollection.h"
#include "Texture/VolumeTexture.h"
#include "AssetTools/IAssetTools.h"
#include "Asset/PackageSerialization.h"
#include "DObject/Class.h"
#include "DObject/DObjectArray.h"
#include "DObject/Package.h"
#include "FileHelpers.h"
#include "Materials/Material.h"
#include <gtest/gtest.h>

namespace Durin::Testing
{
	static TAssetBuildTestEnvironments<FTaskEnvironment, FAuthoredShaderEnvironment> Environments;
}

namespace Durin::TextureEditor
{
	struct FTextureEditorToolkitTestAccess
	{
		static auto Mount(FAssetEditorToolkit& Base, FMonaWidgetRoot& Root) -> void
		{
			auto& Toolkit = static_cast<FTextureEditorToolkit&>(Base);
			ASSERT_TRUE(Root.SetSurface({1280, 820}, 1));
			ASSERT_TRUE(Root.SetContent(Toolkit.GetWorkspaceContent()));
		}
		static auto Check(FAssetEditorToolkit& Base, FMonaWidgetRoot& Root, DObject& Object) -> void
		{
			auto& Toolkit = static_cast<FTextureEditorToolkit&>(Base);
			auto& Workspace = *Toolkit.WorkspaceView;
			Toolkit.RefreshWorkspace();
			Root.Update();
			EXPECT_EQ(&Object, Workspace.Target.ResolveObjectPtr());
			EXPECT_TRUE(Workspace.Viewport->IsMounted());
			EXPECT_TRUE(Toolkit.GetDetailsView()->AsWidget()->IsMounted());
			EXPECT_EQ(Workspace.Save->IsEnabled(), !Toolkit.IsReadOnly() && Cast<DTexture>(&Object)->IsAsyncCacheComplete());
			EXPECT_EQ(bool(Workspace.Axis), bool(Cast<DVolumeTexture>(&Object)));
			EXPECT_EQ(bool(Workspace.Source), bool(Cast<DTexture2D>(&Object)));
			EXPECT_TRUE(Workspace.Status->IsMounted());
			EXPECT_GE(Workspace.Status->GetArrangedGeometry().Bounds.Min.y,
				Toolkit.GetDetailsView()->AsWidget()->GetArrangedGeometry().Bounds.Max.y);
			EXPECT_EQ(Workspace.Status->GetText().find(Object.GetObjectPath()), std::string::npos);
			EXPECT_EQ(bool(Workspace.SourceMenu), bool(Cast<DTexture2D>(&Object)));
			EXPECT_NE(Workspace.Cancel->IsCollapsed(), Workspace.Reload->IsCollapsed());
			EXPECT_TRUE(Workspace.Caption->IsMounted());
		}
		static auto CancelSourceMenu(FAssetEditorToolkit& Base, FMonaWidgetRoot& Root) -> void
		{
			auto& Toolkit = static_cast<FTextureEditorToolkit&>(Base);
			auto& Workspace = *Toolkit.WorkspaceView;
			ASSERT_TRUE(Workspace.SourceMenu && Workspace.SourceMenu->IsEnabled());
			ASSERT_TRUE(Root.SetFocus(Workspace.SourceMenu));
			ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Down}));
			Root.Update();
			ASSERT_TRUE(Workspace.SourceMenu->IsOpen());
			ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Escape}));
			Root.Update();
			EXPECT_FALSE(Workspace.SourceMenu->IsOpen());
			EXPECT_EQ(Root.GetFocus(), Workspace.SourceMenu);
			EXPECT_FALSE(Root.GetCapture());
			EXPECT_FALSE(Toolkit.IsAssetDirty(*Toolkit.GetActiveAsset()));
		}
		static auto ToggleSRGB(FAssetEditorToolkit& Base, FMonaWidgetRoot& Root) -> void
		{
			auto& Toolkit = static_cast<FTextureEditorToolkit&>(Base);
			Toolkit.GetDetailsView()->FocusSearch();
			for (int Step = 0; Step < 20; ++Step)
			{
				ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Tab}));
				if (!std::dynamic_pointer_cast<MCheckBox>(Root.GetFocus())) continue;
				ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Enter}));
				Root.Dispatch({EMonaInput::KeyUp, {}, EKey::Enter});
				return;
			}
			FAIL() << "Missing sRGB setting";
		}
		static auto ZoomCallback(FAssetEditorToolkit& Base)
		{
			return static_cast<FTextureEditorToolkit&>(Base).WorkspaceView->Viewport->OnZoom;
		}
		static auto CheckVolumeControls(FAssetEditorToolkit& Base, EVolumeTexturePreviewAxis Axis, int32 Slice,
			ETexturePreviewChannel Channel) -> void
		{
			auto& Workspace = *static_cast<FTextureEditorToolkit&>(Base).WorkspaceView;
			EXPECT_EQ(Workspace.Axis->GetSelection(), size_t(Axis));
			EXPECT_EQ(Workspace.Channel->GetSelection(), size_t(Channel));
			ASSERT_TRUE(Workspace.SliceValue);
			EXPECT_EQ(Workspace.SliceValue->GetValue(), Slice);
		}
		static auto SelectVolume(FAssetEditorToolkit& Toolkit, const std::string& Resource) -> void
		{
			auto& State = static_cast<FTextureEditorToolkit&>(Toolkit).VolumePreviewStates.at(Resource);
			State.Axis = EVolumeTexturePreviewAxis::XZ;
			State.Slice = 1;
			State.Channel = ETexturePreviewChannel::Red;
			State.Zoom = 2.0f;
		}
		static auto VolumeSelection(FAssetEditorToolkit& Toolkit, const std::string& Resource)
		{
			const auto& State = static_cast<FTextureEditorToolkit&>(Toolkit).VolumePreviewStates.at(Resource);
			return std::tuple{State.Axis, State.Slice, State.Mip, State.Channel, State.Zoom};
		}
		static auto Select2D(FAssetEditorToolkit& Toolkit, const std::string& Resource) -> void
		{
			auto& State = static_cast<FTextureEditorToolkit&>(Toolkit).PreviewStates.at(Resource);
			State.bPreviewSource = true;
			State.Zoom = 3.0f;
		}
		static auto Selection2D(FAssetEditorToolkit& Toolkit, const std::string& Resource)
		{
			const auto& State = static_cast<FTextureEditorToolkit&>(Toolkit).PreviewStates.at(Resource);
			return std::pair{State.bPreviewSource, State.Zoom};
		}
	};
}

namespace
{
	using namespace Durin;
	auto ToolkitType(const FAssetEditorToolkit& Toolkit) -> const std::type_info&
	{
		return typeid(Toolkit);
	}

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

	TEST_F(FAssetEditorFamilyTests, DiagnosticSearchTracksChangesWithoutReadingCollapsedSections)
	{
		using namespace Durin;
		struct FDiagnostics final : IDetailCustomization
		{
			int Reads = 0;
			int Version = 0;
			auto CustomizeDetails(IDetailLayoutBuilder& Builder) -> void override
			{
				auto& Section = Builder.EditCategory("Storage");
				Section.SetInitiallyCollapsed(true);
				AddDetailTextRows(Section, {}, [this](const FDetailTextSink& Emit) {
					++Reads;
					Emit("State", Version ? "Ready" : "Pending");
					Emit("Bytes", "123");
				}, DetailTextChanges([this] { return Version; }));
			}
		} Diagnostics;
		auto* Texture = Create<DTexture2D>("Diagnostic");
		auto Layout = CreateDetailLayoutBuilder();
		Layout->ApplyCustomization(Texture, Diagnostics);
		const auto Rows = PropertyEditor::BuildVisibleDetailRows(*Layout);
		ASSERT_EQ(Rows.size(), 1u);
		auto Content = std::get<PropertyEditor::FRetainedCustomRow>(Rows.front()).Content.Create({.IsCurrent = [] { return true; }});
		auto Body = std::make_shared<MVerticalBox>();
		Body->SetCollapsed(true);
		ASSERT_TRUE(Body->AddChild(Content.Widget));
		ASSERT_TRUE(Content.Refresh());
		EXPECT_EQ(Diagnostics.Reads, 0);
		Body->SetCollapsed(false);
		ASSERT_TRUE(Content.Refresh());
		ASSERT_TRUE(Content.Refresh());
		EXPECT_EQ(Diagnostics.Reads, 1);
		Layout->SetSearchText("Pending");
		EXPECT_EQ(Layout->GetVisibleRowCount(), 1u);
		++Diagnostics.Version;
		EXPECT_TRUE(Layout->RefreshSearchData());
		EXPECT_EQ(Layout->GetVisibleRowCount(), 0u);
		Layout->SetSearchText("Ready");
		EXPECT_EQ(Layout->GetVisibleRowCount(), 1u);
		EXPECT_FALSE(Layout->RefreshSearchData());
		EXPECT_EQ(Diagnostics.Reads, 2);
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

	TEST_F(FAssetEditorFamilyTests, MaterialPreferencesFollowTheOwningSession)
	{
		struct FPreferences final : ISettingsForm
		{
			std::vector<std::string> Labels;
			std::function<bool(bool)> Diagnostics;
			bool Visible = false;
			auto Toggle(std::string Label, bool Value, std::function<bool(bool)> Save) -> void override
			{
				Labels.push_back(Label);
				if (Label == "Show diagnostics")
				{
					Visible = Value;
					Diagnostics = std::move(Save);
				}
			}
			auto Note(std::string, std::string_view) -> void override {}
			auto Choice(std::string, std::vector<std::string>, size_t, std::function<bool(size_t)>) -> void override {}
			auto Number(std::string, double, double, double, std::function<bool(double)>, bool) -> void override {}
			auto Asset(std::string, const DClass*, std::string, const FSoftObjectPath&,
				std::function<bool(const FSoftObjectPath&)>) -> void override {}
			auto Action(std::string, bool, std::function<bool(std::string&)>) -> void override {}
		};
		auto Pages = [] {
			auto Result = FEditorSettingsRegistry::Get().GetPages();
			std::erase_if(Result, [](const auto& Page) { return !Page.Id.starts_with("editor.material."); });
			return Result;
		};
		for (auto* Source : {static_cast<DObject*>(Fixtures.Material), static_cast<DObject*>(Fixtures.MaterialInstance)})
		{
			auto* Asset = Duplicate(*Source);
			ASSERT_TRUE(Asset && Open(*Asset));
			auto Registered = Pages();
			ASSERT_EQ(Registered.size(), 1u);
			FPreferences Before;
			Registered.front().Describe(Before);
			ASSERT_EQ(Before.Labels.size(), 5u);
			ASSERT_TRUE(Before.Diagnostics);
			ASSERT_TRUE(Before.Diagnostics(!Before.Visible));
			ASSERT_TRUE(AssetEditorSubsystem->CloseAllAssetEditors());
			EXPECT_TRUE(Pages().empty());
			ASSERT_TRUE(Open(*Asset));
			Registered = Pages();
			ASSERT_EQ(Registered.size(), 1u);
			FPreferences After;
			Registered.front().Describe(After);
			EXPECT_NE(After.Visible, Before.Visible);
			ASSERT_TRUE(Registered.front().Reset());
			ASSERT_TRUE(AssetEditorSubsystem->CloseAllAssetEditors());
		}
	}

	TEST_F(FAssetEditorFamilyTests, MonaMaterialGraphPublishesOnlyOnSaveAndReopens)
	{
		auto* Source = Duplicate(*Fixtures.Material);
		ASSERT_TRUE(Source && Open(*Source));
		auto Toolkit = std::dynamic_pointer_cast<FMonaAssetEditorToolkit>(AssetEditorSubsystem->GetActiveAssetToolkit());
		ASSERT_TRUE(Toolkit && Toolkit->UsesNativeWindow());
		const auto Count = [&] { return Cast<DMaterial>(Source)->GetExpressionCollection().Expressions.size(); };
		const auto Before = Count();
		{
			FMonaWidgetRoot Root;
			ASSERT_TRUE(Root.SetSurface({1280, 820}, 1));
			ASSERT_TRUE(Root.SetContent(Toolkit->GetWorkspaceContent()));
			Toolkit->RefreshWorkspace();
			Root.Update();
			ASSERT_TRUE(Root.Dispatch({EMonaInput::Down, {550, 425}}));
			ASSERT_TRUE(Root.Dispatch({EMonaInput::Up, {550, 425}}));
			ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Num1}));
			Toolkit->RefreshWorkspace();
			Root.Update();
			EXPECT_TRUE(Toolkit->IsAssetDirty(*Source));
			EXPECT_EQ(Count(), Before);
			ASSERT_TRUE(Toolkit->Undo());
			ASSERT_TRUE(Toolkit->Redo());
			ASSERT_TRUE(Toolkit->SaveCurrent()) << Toolkit->GetLastOperationError();
			EXPECT_EQ(Count(), Before + 1);
		}
		ASSERT_TRUE(AssetEditorSubsystem->CloseAllAssetEditors());
		ASSERT_TRUE(Open(*Source));
		auto Reopened = AssetEditorSubsystem->GetActiveAssetToolkit();
		ASSERT_TRUE(Reopened && Reopened != Toolkit);
		EXPECT_FALSE(Reopened->IsAssetDirty(*Source));
		EXPECT_EQ(Count(), Before + 1);
	}

	TEST_F(FAssetEditorFamilyTests, MonaSamplingEditsStayInDraftUntilSaved)
	{
		auto* Material = Cast<DMaterial>(Duplicate(*Fixtures.Material));
		ASSERT_TRUE(Material && Open(*Material));
		auto Toolkit = std::dynamic_pointer_cast<FMonaAssetEditorToolkit>(AssetEditorSubsystem->GetActiveAssetToolkit());
		ASSERT_TRUE(Toolkit);
		auto Levels = [](DMaterial& Asset) {
			return std::ranges::count_if(Asset.GetExpressionCollection().Expressions, [](const auto& Expression) {
				auto* Mode = Expression->GetTextureSampleReadMode();
				return Mode && *Mode == EMaterialTextureReadMode::Level;
			});
		};
		const auto Before = Levels(*Material);
		FMonaWidgetRoot Root;
		ASSERT_TRUE(Root.SetSurface({1280, 820}, 1));
		ASSERT_TRUE(Root.SetContent(Toolkit->GetWorkspaceContent()));
		auto Refresh = [&] { Toolkit->RefreshWorkspace(); Root.Update(); };
		Refresh();
		ASSERT_TRUE(Root.Dispatch({EMonaInput::Down, {550, 425}}));
		ASSERT_TRUE(Root.Dispatch({EMonaInput::Up, {550, 425}}));
		ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::T}));
		Refresh();
		auto FocusSampling = [&](size_t Expected) {
			const FName Name("Sampling");
			for (int I = 0; I < 64 && (!Root.GetFocus() || Root.GetFocus()->GetName() != Name); ++I)
				ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Tab}));
			auto Field = std::dynamic_pointer_cast<MComboBox>(Root.GetFocus());
			ASSERT_TRUE(Field && Field->GetName() == Name);
			EXPECT_EQ(Field->GetSelection(), Expected);
		};
		ASSERT_NO_FATAL_FAILURE(FocusSampling(0));
		for (auto Key : {EKey::Down, EKey::Down, EKey::Enter})
		{
			ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, Key}));
			Root.Dispatch({EMonaInput::KeyUp, {}, Key});
			Root.Update();
		}
		Refresh();
		ASSERT_NO_FATAL_FAILURE(FocusSampling(1));
		ASSERT_TRUE(Toolkit->Undo());
		Refresh();
		ASSERT_NO_FATAL_FAILURE(FocusSampling(0));
		ASSERT_TRUE(Toolkit->Redo());
		Refresh();
		EXPECT_EQ(Levels(*Material), Before);
		ASSERT_TRUE(Toolkit->SaveCurrent()) << Toolkit->GetLastOperationError();
		EXPECT_EQ(Levels(*Material), Before + 1);
		Material->MarkPackageDirty();
		ASSERT_TRUE(Toolkit->DiscardAsset(*Material)) << Toolkit->GetLastOperationError();
		Refresh();
		auto* Reloaded = Cast<DMaterial>(Toolkit->GetActiveAsset());
		ASSERT_TRUE(Reloaded);
		EXPECT_EQ(Levels(*Reloaded), Before + 1);
	}

	TEST_F(FAssetEditorFamilyTests, MonaInstanceOverrideSurvivesHistorySaveAndReload)
	{
		auto* Instance = Cast<DMaterialInstance>(Duplicate(*Fixtures.MaterialInstance));
		ASSERT_TRUE(Instance && Open(*Instance));
		auto Toolkit = std::dynamic_pointer_cast<FMonaAssetEditorToolkit>(AssetEditorSubsystem->GetActiveAssetToolkit());
		ASSERT_TRUE(Toolkit && Toolkit->UsesNativeWindow());
		FMonaWidgetRoot Root;
		ASSERT_TRUE(Root.SetSurface({1280, 820}, 1));
		ASSERT_TRUE(Root.SetContent(Toolkit->GetWorkspaceContent()));
		auto Refresh = [&] { Toolkit->RefreshWorkspace(); Root.Update(); };
		Refresh();
		const bool Original = Instance->GetPropertyOverrides().bOverrideTwoSided;
		const FName Target("Override Two sided");
		for (int I = 0; I < 64 && (!Root.GetFocus() || Root.GetFocus()->GetName() != Target); ++I)
			ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Tab}));
		ASSERT_TRUE(Root.GetFocus() && Root.GetFocus()->GetName() == Target);
		ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Enter}));
		Root.Dispatch({EMonaInput::KeyUp, {}, EKey::Enter});
		Refresh();
		EXPECT_NE(Instance->GetPropertyOverrides().bOverrideTwoSided, Original);
		ASSERT_TRUE(Toolkit->Undo());
		Refresh();
		EXPECT_EQ(Instance->GetPropertyOverrides().bOverrideTwoSided, Original);
		ASSERT_TRUE(Toolkit->Redo());
		Refresh();
		EXPECT_NE(Instance->GetPropertyOverrides().bOverrideTwoSided, Original);
		ASSERT_TRUE(Toolkit->SaveCurrent()) << Toolkit->GetLastOperationError();
		Instance->MarkPackageDirty();
		ASSERT_TRUE(Toolkit->DiscardAsset(*Instance)) << Toolkit->GetLastOperationError();
		Refresh();
		auto* Reopened = Cast<DMaterialInstance>(Toolkit->GetActiveAsset());
		ASSERT_TRUE(Reopened);
		EXPECT_NE(Reopened->GetPropertyOverrides().bOverrideTwoSided, Original);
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
			auto* Instance = Cast<DMaterialInstance>(Object);
			if (Instance) ASSERT_TRUE(Instance->SetScalarParameterValue(Opacity, 0.375f));
			ASSERT_TRUE(EditorInstance->GetToolkit()->SaveCurrent());
			if (Instance) ASSERT_TRUE(Instance->SetScalarParameterValue(Opacity, 0.75f));
			Object->MarkPackageDirty();
			ASSERT_TRUE(EditorInstance->GetToolkit()->DiscardAsset(*Object)) << EditorInstance->GetToolkit()->GetLastOperationError();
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
		ASSERT_TRUE(Toolkit->SaveForExit());
		EXPECT_EQ(Working->GetRootPosition(), Source->GetRootPosition());
		EXPECT_FALSE(SourcePackage->IsDirty());

		Source->MarkPackageDirty();
		const auto SourceChanges = Toolkit->GetUnsavedChanges();
		ASSERT_EQ(1u, SourceChanges.size());
		EXPECT_EQ(Source->GetName(), SourceChanges.front().Label);
		EXPECT_TRUE(std::ranges::contains(FEditorFileUtils::GetDirtyPackages(true, true), SourcePackage));
		ASSERT_TRUE(Toolkit->SaveForExit());

		const auto SavedPosition = Source->GetRootPosition();
		Working->SetRootPosition(OriginalPosition.first, OriginalPosition.second);
		EXPECT_FALSE(Toolkit->CloseWindow(EAssetEditorCloseReason::AssetEditorHostClosed));
		const auto Prompt = Toolkit->GetPendingClosePrompt();
		ASSERT_TRUE(Prompt);
		ASSERT_TRUE(Toolkit->ResolvePendingClose(Prompt->RequestId, EAssetEditorCloseResponse::Discard));
		FEditorEngineTestAccess::SetStartupState(*Host, EHostStartupState::Ready);
		Host->Tick(0.0f, false);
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
		std::unordered_set<DClass*> EditorClasses;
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
			EditorClasses.insert(Editor->GetClass());
			Args.InstanceRole = "DirectGroup";
			EXPECT_EQ(nullptr, AssetEditorSubsystem->OpenAssetEditor(Editor->GetClass(),
				{.OpenArgs = Args, .Assets = {Assets.begin(), Assets.end()}}));
			ASSERT_TRUE(AssetEditorSubsystem->CloseAllAssetEditors());
		}
		EXPECT_EQ(3u, EditorClasses.size());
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

	TEST_F(FAssetEditorFamilyTests, DirectMeshDefinitionFocusesNewAndReusedInspectorsExactlyOnce)
	{
		int Opened = 0, Focused = 0;
		auto Subscription = AssetEditorSubsystem->Subscribe([&](const auto& Event) {
			if (Event.Type == EAssetEditorEvent::Opened) ++Opened;
			if (Event.Type == EAssetEditorEvent::Focused) ++Focused;
		});
		ASSERT_TRUE(Open(*Fixtures.StaticMesh));
		EXPECT_EQ(1, Opened); EXPECT_EQ(1, Focused);
		const auto Toolkit = AssetEditorSubsystem->GetActiveAssetToolkit();
		ASSERT_TRUE(Open(*Fixtures.StaticMesh));
		EXPECT_EQ(1, Opened); EXPECT_EQ(2, Focused);
		EXPECT_EQ(Toolkit, AssetEditorSubsystem->GetActiveAssetToolkit());
		EXPECT_EQ(1u, Durin::FToolkitManager::Get().GetToolkits(AssetEditorSubsystem).size());
		EXPECT_TRUE(Durin::Testing::GetReflectedEditors(AssetEditorSubsystem).empty());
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
				ASSERT_TRUE(Toolkit && Toolkit->UsesNativeWindow());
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
		EXPECT_TRUE(Mesh->GetPresentationRootKey("StaticMeshEditor").starts_with("StaticMeshEditor.Window."));
		const auto MeshToolkit = std::dynamic_pointer_cast<FBaseAssetToolkit>(Mesh);
		int Mutations = 0;
		auto Tool = MeshToolkit->RegisterUIExtension({.Commands = {{.Id = "MutateMesh", .Label = "Mutate mesh", .Execute = [&] { ++Mutations; }}}});
		ASSERT_TRUE(Tool);
		EXPECT_FALSE(MeshToolkit->InvokeCommand("MutateMesh"));
		EXPECT_EQ(0, Mutations);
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
		EXPECT_EQ("MaterialFunctionEditor", EditorInstance->GetEditorName().ToString());
		EXPECT_TRUE(EditorInstance->GetToolkit()->CanSaveCurrent());
		EXPECT_FALSE(Open(*Function, EAssetOpenMethod::View));
		EXPECT_TRUE(EditorInstance->CloseWindow(EAssetEditorCloseReason::AssetEditorHostClosed));
	}

	TEST_F(FAssetEditorFamilyTests, SharedMaterialControllerPreservesFamilyProfilesAndRestoration)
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
		EXPECT_TRUE(ToolkitType(*MaterialToolkit) == ToolkitType(*FunctionToolkit));
		EXPECT_EQ("MaterialEditor", MaterialToolkit->GetToolkitId().GetValue());
		EXPECT_EQ("MaterialFunctionEditor", FunctionToolkit->GetToolkitId().GetValue());
		EXPECT_EQ(4u, MaterialToolkit->GetLayoutVersion());
		EXPECT_EQ(5u, FunctionToolkit->GetLayoutVersion());
		const auto MaterialProfile = MaterialToolkit->GetLayoutProfileKey();
		const auto FunctionProfile = FunctionToolkit->GetLayoutProfileKey();
		EXPECT_NE(MaterialProfile, FunctionProfile);
		Function->MarkPackageDirty();
		EXPECT_TRUE(FunctionToolkit->IsAssetDirty(*Function));
		EXPECT_EQ(FunctionToolkit->GetUnsavedChanges().size(), 1u);
		ASSERT_TRUE(FunctionToolkit->SaveForExit());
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
			EXPECT_TRUE(ToolkitType(*FunctionToolkit) == ToolkitType(*Restored->GetToolkit()));
		}
	}

	TEST_F(FAssetEditorFamilyTests, MonaMeshWorkspaceKeepsWireframePerDocument)
	{
		auto* First = Duplicate(*Fixtures.StaticMesh);
		auto* Second = Duplicate(*Fixtures.StaticMesh);
		ASSERT_TRUE(First && Second);
		std::vector<FAssetOpenTarget> Targets;
		for (auto* Asset : {First, Second})
		{
			FSoftObjectPath Path;
			ASSERT_TRUE(FSoftObjectPath::TryCreate(Asset->GetObjectPath(), Path));
			Targets.push_back({Path, Asset->GetClass()->GetQualifiedName().ToString()});
		}
		ASSERT_TRUE(AssetEditorSubsystem->OpenAssets({.AssetEditors = AssetEditorSubsystem, .Assets = Targets,
			.bCreateSingleEditor = true}));
		auto Toolkit = std::dynamic_pointer_cast<FMonaAssetEditorToolkit>(AssetEditorSubsystem->GetActiveAssetToolkit());
		ASSERT_TRUE(Toolkit && Toolkit->IsReadOnly());
		FMonaWidgetRoot Root;
		ASSERT_TRUE(Root.SetSurface({1280, 820}, 1));
		ASSERT_TRUE(Root.SetContent(Toolkit->GetWorkspaceContent()));
		auto Activate = [&](DObject* Object) {
			ASSERT_TRUE(Toolkit->ActivateAsset(*Object));
			Toolkit->RefreshWorkspace();
			Root.Update();
			EXPECT_TRUE(Toolkit->GetDetailsView()->AsWidget()->IsMounted());
		};
		Activate(First);
		for (int Step = 0; Step < 12; ++Step)
		{
			ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Tab}));
			if (Root.GetFocus() && Root.GetFocus()->GetName() == FName("MeshWireframe")) break;
		}
		auto Toggle = std::dynamic_pointer_cast<MCheckBox>(Root.GetFocus());
		ASSERT_TRUE(Toggle);
		ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Enter}));
		Root.Dispatch({EMonaInput::KeyUp, {}, EKey::Enter});
		ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Tab}));
		auto Stats = std::dynamic_pointer_cast<MCheckBox>(Root.GetFocus());
		ASSERT_TRUE(Stats && Stats->GetName() == FName("MeshStats"));
		EXPECT_TRUE(Stats->IsChecked());
		ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Enter}));
		Root.Dispatch({EMonaInput::KeyUp, {}, EKey::Enter});
		Activate(Second);
		EXPECT_TRUE(Stats->IsChecked());
		EXPECT_FALSE(Toggle->IsChecked());
		Activate(First);
		EXPECT_FALSE(Stats->IsChecked());
		EXPECT_TRUE(Toggle->IsChecked());
		ASSERT_TRUE(Root.SetSurface({720, 420}, 1.5f));
		Toolkit->ResetLayout();
		Toolkit->RefreshWorkspace();
		Root.Update();
		EXPECT_TRUE(Stats->IsChecked());
		EXPECT_TRUE(Toggle->IsChecked());
		EXPECT_FALSE(Toolkit->CanSaveCurrent());
		ASSERT_TRUE(Toolkit->RequestCloseAsset(*First));
		Activate(Second);
		EXPECT_FALSE(Toggle->IsChecked());
	}

	TEST_F(FAssetEditorFamilyTests, DocumentOverflowSelectsAndClosesByIdentityWithDuplicateNames)
	{
		std::vector<FAssetOpenTarget> Targets;
		for (int I = 0; I < 8; ++I)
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
		auto Toolkit = std::dynamic_pointer_cast<FMonaAssetEditorToolkit>(AssetEditorSubsystem->GetActiveAssetToolkit());
		ASSERT_TRUE(Toolkit);
		const auto Objects = Toolkit->GetEditingObjects();
		ASSERT_EQ(Objects.size(), Targets.size());
		FMonaWidgetRoot Root;
		ASSERT_TRUE(Root.SetSurface({420, 420}, 1.5f));
		ASSERT_TRUE(Root.SetContent(Toolkit->GetWorkspaceContent()));
		auto Refresh = [&] { Toolkit->RefreshWorkspace(); Root.Update(); };
		Refresh();
		Refresh();
		auto Key = [&](EKey Code) { return Root.Dispatch({EMonaInput::KeyDown, {}, Code}); };
		for (int Step = 0; Step < 5; ++Step)
		{
			ASSERT_TRUE(Key(EKey::Tab));
			if (Root.GetFocus()->GetName() == FName("Documents")) break;
		}
		ASSERT_EQ(Root.GetFocus()->GetName(), FName("Documents"));
		ASSERT_TRUE(Key(EKey::Enter));
		Root.Update();
		for (size_t I = 1; I < Objects.size(); ++I) ASSERT_TRUE(Key(EKey::Down));
		ASSERT_TRUE(Key(EKey::Enter));
		Refresh();
		ASSERT_EQ(Toolkit->GetActiveAsset(), Objects.back());
		ASSERT_TRUE(Root.GetFocus());
		ASSERT_EQ(Root.GetFocus()->GetName(), FName("ActiveDocument"));
		Toolkit->GetDetailsView()->FocusSearch();
		const auto Search = Root.GetFocus();
		ASSERT_TRUE(Search && Toolkit->GetDetailsView()->AsWidget()->HasFocusWithin());
		Root.SetSurface({1280, 820}, 1);
		Root.Update();
		Refresh();
		EXPECT_EQ(Root.GetFocus(), Search);
		Root.SetSurface({420, 420}, 1.5f);
		Root.Update();
		Refresh();
		EXPECT_EQ(Root.GetFocus(), Search);
		ASSERT_TRUE(Root.SetFocus(nullptr));
		ASSERT_TRUE(Key(EKey::Tab));
		ASSERT_TRUE(Root.GetFocus());
		ASSERT_EQ(Root.GetFocus()->GetName(), FName("ActiveDocument"));
		ASSERT_TRUE(Key(EKey::Tab));
		ASSERT_EQ(Root.GetFocus()->GetName(), FName("CloseDocument"));
		ASSERT_TRUE(Key(EKey::Enter));
		Refresh();
		EXPECT_FALSE(std::ranges::contains(Toolkit->GetEditingObjects(), Objects.back()));
		EXPECT_EQ(Toolkit->GetEditingObjects().size(), Objects.size() - 1);
	}

	TEST_F(FAssetEditorFamilyTests, MonaTextureWorkspaceFollowsActiveAssetAndViewPolicy)
	{
		using Access = TextureEditor::FTextureEditorToolkitTestAccess;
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
		FMonaWidgetRoot Root;
		Access::Mount(*Toolkit, Root);
		for (auto* Asset : {First, Second, First})
		{
			ASSERT_TRUE(Toolkit->ActivateAsset(*Asset));
			Access::Check(*Toolkit, Root, *Asset);
		}
		Access::CancelSourceMenu(*Toolkit, Root);
		const auto FirstZoom = Access::ZoomCallback(*Toolkit);
		FirstZoom(2.f);
		const bool Original = Second->IsSRGB();
		ASSERT_TRUE(Toolkit->ActivateAsset(*Second));
		Access::Check(*Toolkit, Root, *Second);
		FirstZoom(4.f);
		EXPECT_EQ(Access::Selection2D(*Toolkit, First->GetObjectPath()).second, 2.f);
		EXPECT_EQ(Access::Selection2D(*Toolkit, Second->GetObjectPath()).second, 0.f);
		Access::ToggleSRGB(*Toolkit, Root);
		ASSERT_NE(Second->IsSRGB(), Original) << Toolkit->GetLastOperationError();
		EXPECT_EQ(First->IsSRGB(), Original);
		ASSERT_TRUE(Toolkit->Undo());
		EXPECT_EQ(Second->IsSRGB(), Original);
		ASSERT_TRUE(Toolkit->Redo());
		EXPECT_NE(Second->IsSRGB(), Original);
		ASSERT_TRUE(Second->FinishCachePlatformData());
		ASSERT_TRUE(Toolkit->SaveCurrent()) << Toolkit->GetLastOperationError();
		EXPECT_FALSE(Second->GetPackage()->IsDirty());
		ASSERT_TRUE(Toolkit->RequestCloseAsset(*First));
		Access::Check(*Toolkit, Root, *Second);

		const auto SecondZoom = Access::ZoomCallback(*Toolkit);
		auto* Volume = Create<DVolumeTexture>("ReadonlyVolume");
		ASSERT_TRUE(Volume && Open(*Volume, EAssetOpenMethod::View));
		const auto ReadOnly = AssetEditorSubsystem->GetActiveAssetToolkit();
		ASSERT_TRUE(ReadOnly && ReadOnly->IsReadOnly());
		FMonaWidgetRoot Other;
		Access::Mount(*ReadOnly, Other);
		Access::Check(*ReadOnly, Other, *Volume);
		SecondZoom(3.f);
		EXPECT_EQ(Access::Selection2D(*Toolkit, Second->GetObjectPath()).second, 0.f);
		ASSERT_TRUE(Toolkit->CloseWindow(EAssetEditorCloseReason::AssetEditorHostClosed));
		SecondZoom(4.f);
		ASSERT_TRUE(Open(*Second));
		auto Reopened = AssetEditorSubsystem->GetActiveAssetToolkit();
		ASSERT_TRUE(Reopened && Reopened != Toolkit);
		ASSERT_EQ(Reopened->GetActiveAsset(), Second);
		FMonaWidgetRoot ReopenedSurface;
		Access::Mount(*Reopened, ReopenedSurface);
		Access::Check(*Reopened, ReopenedSurface, *Second);
		Access::ToggleSRGB(*Reopened, ReopenedSurface);
		ASSERT_EQ(Second->IsSRGB(), Original);
		ASSERT_TRUE(Reopened->DiscardAsset(*Second)) << Reopened->GetLastOperationError();
		auto* Reloaded = Cast<DTexture2D>(Reopened->GetActiveAsset());
		ASSERT_TRUE(Reloaded && Reloaded != Second);
		EXPECT_NE(Reloaded->IsSRGB(), Original);
		Access::Check(*Reopened, ReopenedSurface, *Reloaded);
	}

	TEST_F(FAssetEditorFamilyTests, SharedTextureControllerKeepsVolumeAnd2DFamiliesIndependent)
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
		EXPECT_TRUE(ToolkitType(*TextureToolkit) == ToolkitType(*VolumeToolkit));
		EXPECT_EQ("TextureEditor", TextureToolkit->GetToolkitId().GetValue());
		EXPECT_EQ("VolumeTextureEditor", VolumeToolkit->GetToolkitId().GetValue());
		const auto TextureProfile = TextureToolkit->GetLayoutProfileKey();
		const auto VolumeProfile = VolumeToolkit->GetLayoutProfileKey();
		EXPECT_NE(TextureProfile, VolumeProfile);
		using FPreviewAccess = TextureEditor::FTextureEditorToolkitTestAccess;
		const auto TextureResource = Texture->GetObjectPath();
		const auto VolumeResource = Volume->GetObjectPath();
		FPreviewAccess::Select2D(*TextureToolkit, TextureResource);
		FPreviewAccess::SelectVolume(*VolumeToolkit, VolumeResource);
		const auto TextureSelection = FPreviewAccess::Selection2D(*TextureToolkit, TextureResource);
		FMonaWidgetRoot Surface;
		FPreviewAccess::Mount(*VolumeToolkit, Surface);
		for (auto Size : {FVector2f(1280, 820), FVector2f(720, 420), FVector2f(1440, 900)})
		{
			ASSERT_TRUE(Surface.SetSurface(Size, 1.5f));
			FPreviewAccess::Check(*VolumeToolkit, Surface, *Volume);
			FPreviewAccess::CheckVolumeControls(*VolumeToolkit, TextureEditor::EVolumeTexturePreviewAxis::XZ, 1,
				ETexturePreviewChannel::Red);
		}
		VolumeToolkit->ResetLayout();
		FPreviewAccess::Check(*VolumeToolkit, Surface, *Volume);
		FPreviewAccess::CheckVolumeControls(*VolumeToolkit, TextureEditor::EVolumeTexturePreviewAxis::XY, 0,
			ETexturePreviewChannel::RGBA);
		EXPECT_EQ(TextureSelection, FPreviewAccess::Selection2D(*TextureToolkit, TextureResource));
		EXPECT_EQ((std::tuple{TextureEditor::EVolumeTexturePreviewAxis::XY, 0u, 0u,
			ETexturePreviewChannel::RGBA, 0.0f}), FPreviewAccess::VolumeSelection(*VolumeToolkit, VolumeResource));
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
			EXPECT_TRUE(ToolkitType(*VolumeToolkit) == ToolkitType(*Restored->GetToolkit()));
		}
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
		auto Toolkit = std::dynamic_pointer_cast<FMonaAssetEditorToolkit>(AssetEditorSubsystem->GetActiveAssetToolkit());
		ASSERT_TRUE(Toolkit);
		FMonaWidgetRoot Root;
		ASSERT_TRUE(Root.SetSurface({840, 620}, 1));
		ASSERT_TRUE(Root.SetContent(Toolkit->GetWorkspaceContent()));
		Toolkit->RefreshWorkspace();
		Root.Update();
		ASSERT_TRUE(Toolkit->GetDetailsView()->AsWidget()->IsMounted());
		ASSERT_TRUE(Collection->SetDefaultValue(Declaration.Id, FVector4(3)));
		EXPECT_TRUE(EditorInstance->GetToolkit()->IsAssetDirty(*Collection));
		EXPECT_TRUE(WorldState->SetValue(*Collection, Declaration.Name, FVector4(8)));
		ASSERT_TRUE(EditorInstance->GetToolkit()->DiscardAsset(*Collection)) << EditorInstance->GetToolkit()->GetLastOperationError();
		const auto Objects = EditorInstance->GetEditingObjects();
		ASSERT_EQ(1u, Objects.size());
		EXPECT_NE(Collection, Objects.front());
		EXPECT_EQ(EditorInstance, AssetEditorSubsystem->FindEditorForAsset(Objects.front(), false));
		EXPECT_TRUE(AssetEditorSubsystem->FindEditorsForAsset(Collection).empty());
		Toolkit->RefreshWorkspace();
		Root.Update();
		EXPECT_EQ(Toolkit->GetActiveAsset(), Objects.front());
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
		const auto Window = Edit->GetPresentationRootKey("StaticMeshEditor");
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
		EXPECT_EQ(Window, Edit->GetPresentationRootKey("StaticMeshEditor"));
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
			EXPECT_EQ(EAssetEditorOpenLocation::MainWindow, Toolkit->GetOpenLocation());
			EXPECT_TRUE(Toolkit->IsPrimaryEditor());
			EXPECT_TRUE(Toolkit->GetInstanceKey().empty());
			if (Toolkit->GetOpenMethod() == EAssetOpenMethod::Edit)
			{
				EXPECT_EQ(Profile, Toolkit->GetLayoutProfileKey());
				EXPECT_NE(Window, Toolkit->GetPresentationRootKey("StaticMeshEditor"));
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
		const auto Window = EditorInstance->GetToolkit()->GetPresentationRootKey("MaterialEditor");
		const auto Profile = EditorInstance->GetToolkit()->GetLayoutProfileKey();
		FSoftObjectPath Source;
		ASSERT_TRUE(FSoftObjectPath::TryCreate(Object->GetObjectPath(), Source));
		FPackagePath Destination;
		ASSERT_TRUE(FPackagePath::TryCreate(Source.GetPackagePath().ToString() + "Moved", Destination));
		const auto TargetText = Destination.ToString();
		const FAssetRenameData Rename{TWeakObjectPtr<DObject>(Object), TargetText.substr(0, TargetText.find_last_of('/')), Destination.GetPackageName()};
		ASSERT_TRUE(IAssetTools::Get().RenameAssets(std::span{&Rename, 1}));
		EXPECT_EQ(Object->GetObjectPath(), EditorInstance->GetToolkit()->GetActiveAsset()->GetObjectPath());
		EXPECT_EQ(Window, EditorInstance->GetToolkit()->GetPresentationRootKey("MaterialEditor"));
		EXPECT_EQ(Profile, EditorInstance->GetToolkit()->GetLayoutProfileKey());
		EXPECT_TRUE(EditorInstance->GetToolkit()->CanSaveCurrent());
		EXPECT_TRUE(EditorInstance->GetToolkit()->SaveCurrent());
		const auto Snapshot = AssetEditorSubsystem->CaptureEditorState();
		ASSERT_TRUE(AssetEditorSubsystem->CloseAllAssetEditors());
		ASSERT_TRUE(AssetEditorSubsystem->RestoreEditorState(Snapshot));
		auto* Restored = Durin::Testing::FindReflectedEditor(AssetEditorSubsystem, Object, EAssetOpenMethod::Edit);
		ASSERT_NE(nullptr, Restored);
		EXPECT_EQ(Profile, Restored->GetToolkit()->GetLayoutProfileKey());
		EXPECT_NE(Window, Restored->GetToolkit()->GetPresentationRootKey("MaterialEditor"));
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
		ASSERT_NE(Original, Current) << Toolkit->GetLastOperationError();
		Current->GetPackage()->MarkDirty();
		Toolkit->RequestReload();
		ASSERT_EQ(Toolkit->GetActiveAsset(), Current);
		EXPECT_TRUE(Current->GetPackage()->IsDirty());
		Modal.Choice = Testing::FContentConfirmationTestHost::EChoice::Accept;
		Toolkit->RequestReload();
		EXPECT_EQ(Modal.Prompts, 2);
		ASSERT_NE(nullptr, Toolkit->GetActiveAsset());
		ASSERT_NE(Current, Toolkit->GetActiveAsset()) << Toolkit->GetLastOperationError();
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
		EXPECT_NE(Toolkit->GetLastOperationError().find("session changed"), std::string::npos);

		Modal.AfterDecision = [&] { EXPECT_EQ(Toolkit->GetActiveAsset(), Original); };
		Toolkit->RequestReload();
		EXPECT_EQ(Modal.Prompts, 5);
		EXPECT_TRUE(Toolkit->GetLastOperationError().empty());
		ASSERT_NE(nullptr, Toolkit->GetActiveAsset());
		ASSERT_NE(Toolkit->GetActiveAsset(), Original) << Toolkit->GetLastOperationError();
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
		using FPreviewAccess = TextureEditor::FTextureEditorToolkitTestAccess;
		const auto Resource = Volume->GetObjectPath();
		FPreviewAccess::SelectVolume(*EditorInstance->GetToolkit(), Resource);
		const auto Selection = FPreviewAccess::VolumeSelection(*EditorInstance->GetToolkit(), Resource);
		ASSERT_TRUE(SetSource(std::byte{39}));
		ASSERT_TRUE(EditorInstance->GetToolkit()->DiscardAsset(*Volume)) << EditorInstance->GetToolkit()->GetLastOperationError();
		auto* Replacement = EditorInstance->GetEditingObjects().front();
		EXPECT_NE(Volume, Replacement);
		EXPECT_EQ(View->GetEditingObjects(), std::vector<DObject*>{Replacement});
		EXPECT_EQ(AssetEditorSubsystem->FindEditorsForAsset(Replacement).size(), 2u);
		EXPECT_EQ(Selection, FPreviewAccess::VolumeSelection(*EditorInstance->GetToolkit(), Resource));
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
