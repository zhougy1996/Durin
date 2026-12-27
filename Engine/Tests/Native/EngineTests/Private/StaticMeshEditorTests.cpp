#include "DObject/Class.h"
#include "ThumbnailManagerTestSupport.h"
#include "Toolkits/ToolkitManager.h"
#include "Editor/AssetEditorTestQueries.h"
#include "Editor/AssetEditorTestHost.h"
#include "Thumbnail/ThumbnailManager.h"
#include "Toolkits/AssetEditorToolkit.h"
#include "AssetDefinition/AssetDefinition.h"
#include "AssetDefinition/AssetDefinitionRegistry.h"
#include "DObject/ObjectKey.h"
#include "DObject/ObjectLifecycle.h"
#include "Misc/Paths.h"
#include "Misc/MountPathTestSupport.h"
#include "Modules/ModuleTestSupport.h"
#include "NativeTestSupport.h"
#include "Preview/OrbitAssetPreview.h"
#include "SceneView.h"
#include "Import/StaticMeshImportDialog.h"
#include "Widgets/MonaWidgetRoot.h"
#include "Asset/AssetCompilingManager.h"
#include "StaticMesh/StaticMesh.h"
#include "AssetForge/Builtins/StaticMeshImport.h"
#include "StaticMesh/StaticMeshFactoryTestSupport.h"
#include "StaticMeshEditorModule.h"
#include "Thumbnail/AssetThumbnailPool.h"
#include "Thumbnail/StaticMeshThumbnailRenderer.h"

#include <gtest/gtest.h>

TEST(FStaticMeshEditorTests, PreviewControllerFramesAndNavigatesDeterministically)
{
	Durin::FOrbitAssetPreviewController Controller;
	const Durin::FBox Bounds(Durin::FVector3(-2.0, -1.0, 3.0), Durin::FVector3(6.0, 5.0, 11.0));
	ASSERT_TRUE(Controller.FrameBounds(Bounds));
	const Durin::FVector3 InitialTarget = Controller.GetTarget();
	const double InitialDistance = Controller.GetDistance();
	EXPECT_DOUBLE_EQ(InitialTarget.x, 2.0);
	EXPECT_DOUBLE_EQ(InitialTarget.y, 2.0);
	EXPECT_DOUBLE_EQ(InitialTarget.z, 7.0);
	EXPECT_GT(InitialDistance, 4.0);

	Controller.Orbit(20.0f, 0.0f);
	EXPECT_DOUBLE_EQ(Controller.GetYawDegrees(), -40.0);
	EXPECT_DOUBLE_EQ(Controller.GetPitchDegrees(), 25.0);
	Controller.Orbit(0.0f, 10.0f);
	EXPECT_DOUBLE_EQ(Controller.GetYawDegrees(), -40.0);
	EXPECT_DOUBLE_EQ(Controller.GetPitchDegrees(), 27.5);
	Controller.Orbit(0.0f, 1000.0f);
	EXPECT_DOUBLE_EQ(Controller.GetPitchDegrees(), 85.0);
	Controller.ApplyInput(Durin::FAssetPreviewViewportInput{
		.MouseWheel = 1.0f});
	EXPECT_LT(Controller.GetDistance(), InitialDistance);
	Controller.Pan(12.0f, -8.0f);
	EXPECT_NE(Controller.GetTarget(), InitialTarget);

	Controller.Reset();
	EXPECT_EQ(Controller.GetTarget(), InitialTarget);
	EXPECT_DOUBLE_EQ(Controller.GetDistance(), InitialDistance);
	EXPECT_DOUBLE_EQ(Controller.GetYawDegrees(), -45.0);
	EXPECT_DOUBLE_EQ(Controller.GetPitchDegrees(), 25.0);
}

TEST(FStaticMeshEditorTests, OrbitViewRejectsDegenerateBoundsAndFitsNarrowSurfaces)
{
	using namespace Durin;
	FOrbitAssetPreviewViewportClient Client;
	auto& Controller = Client.GetController();
	ASSERT_TRUE(Controller.FrameBounds(FBox(FVector3(-1.0), FVector3(1.0))));
	const double FramedDistance = Controller.GetDistance();
	EXPECT_FALSE(Controller.FrameBounds(FBox{}));
	EXPECT_FALSE(Controller.FrameBounds(FBox(FVector3(2.0), FVector3(2.0))));
	Controller.Zoom(1.f);
	Controller.Reset();
	EXPECT_DOUBLE_EQ(Controller.GetDistance(), FramedDistance);
	EXPECT_EQ(Controller.GetTarget(), FVector3(0.0));

	FSceneViewInitOptions Wide, Narrow;
	EXPECT_FALSE(Client.CalcSceneViewInitOptions(800, 400, Wide));
	Client.SetPreviewEnabled(true);
	ASSERT_TRUE(Client.CalcSceneViewInitOptions(800, 400, Wide));
	ASSERT_TRUE(Client.CalcSceneViewInitOptions(400, 800, Narrow));
	EXPECT_GT(Math::Dot(Narrow.ViewLocation, Narrow.ViewLocation), Math::Dot(Wide.ViewLocation, Wide.ViewLocation));
	EXPECT_DOUBLE_EQ(Controller.GetDistance(), FramedDistance);
	Client.SetPreviewEnabled(false);
	EXPECT_FALSE(Client.CalcSceneViewInitOptions(400, 800, Narrow));
}

TEST(FStaticMeshEditorTests, ModulePublishesMetadataAndRendererWithoutCreatingASharedToolkit)
{
	auto& Thumbnails = Durin::GetDefaultThumbnailManager();
	Durin::FStaticMeshEditorModule Module;
	Durin::FModuleTestHarness Harness("StaticMeshEditor");
	Harness.Start(Module);
	const auto Class = Durin::DStaticMesh::StaticClass()->GetQualifiedName().ToString();
	EXPECT_TRUE(Thumbnails.Find(Class));
	const auto* Definition = Durin::FAssetDefinitionRegistry::Get().GetAssetDefinitionForClass(Class);
	ASSERT_NE(nullptr, Definition);
	EXPECT_EQ("StaticMesh", Definition->GetAssetDisplayName());
	EXPECT_TRUE(Durin::FToolkitManager::Get().GetToolkits().empty());
	Harness.Shutdown();
	EXPECT_FALSE(Thumbnails.Find(Class));
}


TEST(FStaticMeshEditorTests, ThumbnailConflictDoesNotAffectEditorDiscovery)
{
	Durin::DThumbnailManager ThumbnailManager;
	std::string Error;
	auto Existing = ThumbnailManager.RegisterCustomRenderer(Durin::DStaticMesh::StaticClass(), Durin::StaticMeshEditor::DStaticMeshThumbnailRenderer::StaticClass());
	ASSERT_TRUE(Existing);
	const std::string ClassName =
		Durin::DStaticMesh::StaticClass()->GetQualifiedName().ToString();
	const auto* ExistingRenderer = ThumbnailManager.Find(ClassName);

	Durin::FStaticMeshEditorModule Module;
	Durin::FModuleTestHarness ModuleHarness("StaticMeshEditor");
	ModuleHarness.Start(Module);
	EXPECT_FALSE(ThumbnailManager.RegisterCustomRenderer(Durin::DStaticMesh::StaticClass(), Durin::StaticMeshEditor::DStaticMeshThumbnailRenderer::StaticClass()));
	EXPECT_NE(nullptr, Durin::FAssetDefinitionRegistry::Get().GetAssetDefinitionForClass(ClassName));
	EXPECT_TRUE(Durin::FToolkitManager::Get().GetToolkits().empty());
	EXPECT_EQ(ThumbnailManager.Find(ClassName), ExistingRenderer);
	ModuleHarness.Shutdown();
}

TEST(FStaticMeshEditorTests, ReusesOneDocumentPerMeshAndSupportsCloseReopen)
{
	const std::filesystem::path Root = Durin::Testing::GetTestWorkDirectory() / "StaticMeshEditorDocuments";
	Durin::Testing::RemoveTestWorkDirectory(Root);
	std::filesystem::create_directories(Root / "Content");
	Durin::Testing::RegisterMountPointForTests(
		"/StaticMeshEditorTests/", (Root / "Content").generic_string() + "/");
	const std::filesystem::path Source = std::filesystem::path(DURIN_TEST_DATA_DIR) / "MultiSection.gltf";
	const Durin::Testing::TFactoryImportResult<Durin::DStaticMesh> First = Durin::AssetForge::Builtins::ImportStaticMeshForTest(
		Source.generic_string(), "/StaticMeshEditorTests/First");
	const Durin::Testing::TFactoryImportResult<Durin::DStaticMesh> Second = Durin::AssetForge::Builtins::ImportStaticMeshForTest(
		Source.generic_string(), "/StaticMeshEditorTests/Second");
	ASSERT_TRUE(First) << First.Message;
	ASSERT_TRUE(Second) << Second.Message;

	Durin::FStaticMeshEditorModule Module;
	Durin::FModuleTestHarness ModuleHarness("StaticMeshEditor");
	ModuleHarness.Start(Module);
	Durin::Testing::FScopedAssetEditorTestHost TestHost;
	auto* AssetEditorSubsystem = TestHost.GetAssetEditorSubsystem();
	ASSERT_NE(nullptr, AssetEditorSubsystem);
	const std::string ClassName = Durin::DStaticMesh::StaticClass()->GetQualifiedName().ToString();
	const std::string FirstPath = "/StaticMeshEditorTests/First.First";
	const std::string SecondPath = "/StaticMeshEditorTests/Second.Second";
	ASSERT_TRUE(TestHost.Open(FirstPath, ClassName));
	ASSERT_TRUE(TestHost.Open(FirstPath, ClassName));
	ASSERT_EQ(1u, Durin::FToolkitManager::Get().GetToolkits(AssetEditorSubsystem).size());
	const auto FirstToolkit = Durin::FToolkitManager::Get().GetToolkits(AssetEditorSubsystem).front();
	ASSERT_TRUE(TestHost.Open(SecondPath, ClassName));
	ASSERT_EQ(2u, Durin::FToolkitManager::Get().GetToolkits(AssetEditorSubsystem).size());
	const auto ActiveBeforeUnsupported = AssetEditorSubsystem->GetActiveAssetToolkit();
	EXPECT_EQ(SecondPath, ActiveBeforeUnsupported->GetActiveAsset()->GetObjectPath());
	EXPECT_FALSE(TestHost.Open(FirstPath, "Durin::DTexture2D"));
	EXPECT_EQ(ActiveBeforeUnsupported, AssetEditorSubsystem->GetActiveAssetToolkit());
	EXPECT_TRUE(FirstToolkit->CloseWindow(Durin::EAssetEditorCloseReason::AssetEditorHostClosed));
	EXPECT_EQ(1u, Durin::FToolkitManager::Get().GetToolkits(AssetEditorSubsystem).size());
	ASSERT_TRUE(TestHost.Open(FirstPath, ClassName));
	EXPECT_EQ(2u, Durin::FToolkitManager::Get().GetToolkits(AssetEditorSubsystem).size());
	for (const auto& Toolkit : Durin::FToolkitManager::Get().GetToolkits(AssetEditorSubsystem))
		for (const auto* Asset : Toolkit->GetEditingObjects())
			EXPECT_FALSE(Toolkit->IsAssetDirty(*Asset));
	EXPECT_TRUE(AssetEditorSubsystem->CloseAllAssetEditors());
	EXPECT_TRUE(Durin::FToolkitManager::Get().GetToolkits(AssetEditorSubsystem).empty());
	TestHost.Shutdown();
	ModuleHarness.Shutdown();
}

namespace Durin::StaticMeshEditor
{
	struct FStaticMeshImportDialogTestAccess
	{
		static auto ExerciseImport() -> void
		{
			using Dialog = FStaticMeshImportDialog;
			const auto Root = Testing::GetTestWorkDirectory() / "MonaMeshImport";
			Testing::RemoveTestWorkDirectory(Root);
			std::filesystem::create_directories(Root / "Content");
			Testing::RegisterMountPointForTests("/MonaMeshImport/", (Root / "Content").generic_string() + "/");
			std::string Created;
			auto Form = std::make_shared<Dialog>(FImportDialogCallbacks{
				.ReportError = [](std::string Error) { ADD_FAILURE() << Error; },
				.AssetCreated = [&](std::string Path) { Created = std::move(Path); }});
			Form->Open("/MonaMeshImport/Models");
			FMonaWidgetRoot Surface;
			ASSERT_TRUE(Surface.SetSurface({560, 340}, 1));
			ASSERT_TRUE(Surface.SetContent(Form->CreateContent()));
			ASSERT_TRUE(Form->RefreshForm(true));
			Surface.Update();
			EXPECT_FALSE(Form->Submit->IsEnabled());
			Form->SelectSource((std::filesystem::path(DURIN_TEST_DATA_DIR) / "AsymmetricAxes.obj").generic_string());
			ASSERT_TRUE(Form->RefreshForm(true));
			ASSERT_TRUE(Form->Submit->IsEnabled()) << Form->Status->GetText();
			EXPECT_TRUE(Form->Axes->IsCollapsed());
			EXPECT_EQ(Form->Coordinates.GetPreset(), FMeshCoordinateImportModel::EPreset::YUpNegativeZForward);
			Form->Coordinates.SetPreset(FMeshCoordinateImportModel::EPreset::Custom);
			auto& Settings = Form->Coordinates.GetSettings();
			Settings.ForwardAxis = Settings.RightAxis;
			ASSERT_TRUE(Form->RefreshForm(true));
			Surface.Update();
			EXPECT_FALSE(Form->Axes->IsCollapsed());
			EXPECT_TRUE(Form->Cancel->GetArrangedGeometry().IsArranged());
			ASSERT_TRUE(Surface.SetFocus(Form->Cancel));
			ASSERT_TRUE(Surface.Dispatch({EMonaInput::KeyDown, {}, EKey::Escape}));
			ASSERT_TRUE(Form->bCloseRequested);
			EXPECT_FALSE(Form->Tick(true, {}));
			Form->bCloseRequested = false;
			EXPECT_FALSE(Form->Submit->IsEnabled());
			Form->Coordinates.Reset();
			Form->Request = Dialog::ERequest::Import;
			ASSERT_TRUE(Form->RefreshForm(false));
			EXPECT_FALSE(Form->Submit->IsEnabled());
			ASSERT_TRUE(Form->RefreshForm(true));
			ASSERT_FALSE(Form->Operation);
			Form->Request = Dialog::ERequest::Import;
			ASSERT_TRUE(Form->RefreshForm(true));
			ASSERT_TRUE(Form->Operation);
			EXPECT_FALSE(Form->Cancel->IsEnabled());
			const auto Active = Form->Operation;
			Form->Request = Dialog::ERequest::Import;
			EXPECT_TRUE(Form->RefreshForm(false));
			EXPECT_EQ(Active, Form->Operation);
			FAssetCompilingManager::Get().FinishAllCompilation();
			EXPECT_TRUE(Form->RefreshForm(false));
			EXPECT_TRUE(Form->RefreshForm(true, [] { return false; }));
			EXPECT_TRUE(Created.empty());
			EXPECT_FALSE(Form->RefreshForm(true));
			EXPECT_EQ(Created, "/MonaMeshImport/Models/AsymmetricAxes");
			EXPECT_TRUE(std::filesystem::exists(Root / "Content/Models/AsymmetricAxes.dasset"));

			Created.clear();
			std::string Error;
			auto BeginImport = [&](const std::string& Name) {
				auto Pending = std::make_shared<Dialog>(FImportDialogCallbacks{
					.ReportError = [&](std::string Text) { Error = std::move(Text); },
					.AssetCreated = [&](std::string Path) { Created = std::move(Path); }});
				Pending->Open("/MonaMeshImport/Models");
				Surface.SetContent(Pending->CreateContent());
				Pending->SelectSource(Form->SourcePath);
				EXPECT_TRUE(Pending->Destination.SetPath("/MonaMeshImport/Models/" + Name));
				Pending->Request = Dialog::ERequest::Import;
				EXPECT_TRUE(Pending->RefreshForm(true));
				return Pending;
			};
			{
				auto Pending = BeginImport("Retired");
				ASSERT_TRUE(Pending->Operation) << Pending->Status->GetText();
			}
			EXPECT_FALSE(std::filesystem::exists(Root / "Content/Models/Retired.dasset"));
			EXPECT_TRUE(Created.empty());
			EXPECT_TRUE(Error.empty()) << Error;
			auto Failed = BeginImport("Blocked");
			ASSERT_TRUE(Failed->Operation) << Failed->Status->GetText();
			// Occupy the file destination after admission to force a real write failure.
			ASSERT_TRUE(std::filesystem::create_directory(Root / "Content/Models/Blocked.dasset"));
			FAssetCompilingManager::Get().FinishAllCompilation();
			ASSERT_TRUE(Failed->RefreshForm(true));
			EXPECT_FALSE(Failed->Operation);
			EXPECT_FALSE(Error.empty());
			EXPECT_EQ(Failed->Status->GetText(), "Error: " + Error);
			EXPECT_FALSE(Failed->Submit->IsEnabled());
			EXPECT_TRUE(Failed->Cancel->IsEnabled());
			Failed->Request = Dialog::ERequest::Import;
			EXPECT_TRUE(Failed->RefreshForm(true));
			EXPECT_FALSE(Failed->Operation);
			EXPECT_TRUE(Created.empty());
		}
	};
}

TEST(FStaticMeshEditorTests, MonaImportRechecksPlayBeforeImportAndSave)
{
	Durin::StaticMeshEditor::FStaticMeshImportDialogTestAccess::ExerciseImport();
}
