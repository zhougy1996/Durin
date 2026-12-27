#include <gtest/gtest.h>
#include "AssetForgeBuiltinsEnvironment.h"
#include "NativeTestEnvironments.h"
#include "NativeDerivedDataCacheEnvironment.h"
#include "NativeAssetRuntimeTestSupport.h"
#include "NativeRenderingThreadEnvironment.h"
#include "NativeTaskEnvironment.h"
#include "NativeAssetBaseline.h"
#include "Misc/PackageWriter.h"
#include "MeshDescription/MeshDescription.h"
#include "Materials/MaterialExpressionParameter.h"
#include "Texture/Texture2D.h"
#include "DObject/Class.h"
#include "DObject/Package.h"
#include "Materials/MaterialExpressionInputs.h"
#include "AssetForge/Builtins/SceneImportOptions.h"
#include "Materials/MaterialExpression.h"
#include "Materials/MaterialExpressionFunctionCall.h"
#include "Misc/Paths.h"
#include "Materials/MaterialExpressionIO.h"
#include "Materials/MaterialExpressionArithmetic.h"
#include "Materials/MaterialExpressionTextureSample.h"
#include "SceneImportTaskTestSupport.h"
using Durin::Testing::FSceneTaskHarness;
using Durin::Testing::ImportSceneForTest;
#include "Misc/FeedbackContext.h"
#include "Asset/Load.h"
#include "AssetRegistry/Catalog.h"
#include "Misc/UnifiedError.h"
#include "NativeAssetBuildTestSupport.h"
#include "NativePackageUnloadTestSupport.h"
#include "StaticMesh/StaticMeshImportSettings.h"
#include "StaticMesh/StaticMeshResources.h"
#include "AssetForge/Builtins/PBRMaterialParameters.h"
#include "Misc/MountPathTestSupport.h"
#include "NativeDObjectTestSupport.h"
#include "TextureTestSupport.h"
#include "TextureDDSFixtures.h"

#include "Asset/PackageSerialization.h"
#include "Asset/PackageInventory.h"
#include "Asset/PackageReload.h"
#include "Asset/Mutation.h"
#include "Asset/AssetCook.h"
#include "Asset/Cook.h"
#include "NativeCookFixture.h"
#include "AssetTools/IAssetTools.h"
#include "Materials/MaterialInstance.h"
#include "Modules/ModuleManager.h"
#include "RenderingThread.h"
#include "AssetForge/Builtins/AssetImport.h"
#include "AssetForge/Builtins/SceneImportDialogState.h"
#include "Import/ImportDialogSupport.h"
#include "AssetForge/Builtins/SceneImportData.h"
#include "Asset/SceneAssetImportData.h"
#include "AssetForge/Builtins/StaticMeshFactory.h"
#include "AssetForge/Builtins/Texture2DFactory.h"
#include "AssetForge/Builtins/Texture2DImport.h"
#include "ContentBrowser/ContentBrowserContracts.h"
#include "AssetForge/Builtins/StandardMaterialFunctions.h"
#include "AssetForge/Builtins/ImportedSurfaceRecipe.h"
#include "AssetForge/Builtins/PBRSurfaceMaterial.h"
#include "Hash/XxHash.h"
#include "Materials/Material.h"
#include "DObject/StrongObjectPtr.h"
#include "Import/EditorReimportHandler.h"
#include "StaticMesh/StaticMeshFactoryTestSupport.h"
#include "Asset/AssetCompilingManager.h"
#include "StaticMesh/StaticMesh.h"
#include "Components/StaticMeshComponent.h"
#include "Tasks/Task.h"
#include "Tasks/TaskScheduler.h"

namespace
{
	class FSceneImportTestEnvironment final : public testing::Environment
	{
	public:
		auto SetUp() -> void override
		{
			Tasks.emplace(Durin::Testing::FTaskEnvironmentOptions{.bGameThreadExecutor = true});
			Durin::Testing::LoadAssetBuildModulesForTests();
			Durin::Testing::InitializeAssetSystemForTests();
			Durin::InitializeAssetCompilingManager();
		}
		auto TearDown() -> void override
		{
			Durin::FAssetCompilingManager::Get().FinishAllCompilation();
			{
				Durin::Testing::FScopedRenderingThread Queue;
				Durin::FModuleManager::Get().UnloadModule("Renderer", true);
			}
			Durin::ShutdownAssetCompilingManager();
			Tasks.reset();
		}

	private:
		std::optional<Durin::Testing::FScopedTaskEnvironment> Tasks;
	};
	static Durin::Testing::TTestEnvironments<Durin::Testing::FDerivedDataCacheEnvironment,
		FSceneImportTestEnvironment, Durin::Testing::FAssetForgeBuiltinsEnvironment> Environments;

	auto MakeAssetPath(std::string_view Value) -> Durin::FPackagePath
	{
		Durin::FPackagePath Result;
		EXPECT_TRUE(Durin::FPackagePath::TryCreate(Value, Result));
		return Result;
	}

	struct FSceneFixture
	{
		std::unique_ptr<Durin::Testing::FScopedRenderingThread> RenderingThread;
		std::unique_ptr<Durin::Testing::FScopedMountRegistryFixture> Mounts;
		std::string Source;
		Durin::FPackagePath DestinationDirectory;

		FSceneFixture() = default;
		~FSceneFixture() { Durin::FAssetCompilingManager::Get().FinishAllCompilation(); }
		FSceneFixture(FSceneFixture&& Other) noexcept
			: RenderingThread(std::move(Other.RenderingThread)),
			Mounts(std::move(Other.Mounts)), Source(std::move(Other.Source)),
			DestinationDirectory(std::move(Other.DestinationDirectory)) {}
	};

	auto MountSceneContent(const std::filesystem::path& Root) -> FSceneFixture
	{
		Durin::FModuleManager::Get().LoadModuleChecked("ShaderBuild");
		Durin::FModuleManager::Get().LoadModuleChecked("Renderer");
		auto RenderingThread =
			std::make_unique<Durin::Testing::FScopedRenderingThread>();
		auto Mounts = std::make_unique<Durin::Testing::FScopedMountRegistryFixture>(
			std::vector<Durin::FMountPoint>{
				{.VirtualRoot = "/Engine/", .Owner = Durin::EMountOwner::Test,
					.Root = Root / "Engine/Content", .bAutoScan = true,
					.bContentWritable = true},
				{.VirtualRoot = "/SceneImportTests/", .Owner = Durin::EMountOwner::Test,
					.Root = Root / "Project/Content", .bAutoScan = true,
					.bContentWritable = true, .Dependencies = {"/Engine/"}}});
		EXPECT_TRUE(Mounts->IsValid()) << Mounts->GetError();
		EXPECT_TRUE(Durin::RefreshAssetRegistry());
		FSceneFixture Fixture;
		Fixture.RenderingThread = std::move(RenderingThread);
		Fixture.Mounts = std::move(Mounts);
		return Fixture;
	}

	auto InitializeFixture(std::string_view Name,
		std::string_view FixturePath = "StaticModelMaterials/RenderedOpaqueDataUri.gltf")
		-> FSceneFixture
	{
		const std::filesystem::path Root = Durin::Testing::GetTestWorkDirectory()
			/ "SceneAssetForge" / std::string(Name);
		Durin::Testing::RemoveTestWorkDirectory(Root);
		std::filesystem::create_directories(Root / "Engine/Content");
		std::filesystem::create_directories(Root / "Project/Content/Scenes");
		auto Fixture = MountSceneContent(Root);
		const std::filesystem::path Input = std::filesystem::path(DURIN_TEST_DATA_DIR)
			/ FixturePath;
		const std::string Extension = Input.extension().generic_string();
		std::filesystem::copy_file(Input,
			Root / "Project/Content/Scenes" / (std::string(Name) + Extension),
			std::filesystem::copy_options::overwrite_existing);
		Fixture.Source = (Root / "Project/Content/Scenes"
			/ (std::string(Name) + Extension)).generic_string();
		Fixture.DestinationDirectory = MakeAssetPath(std::format(
			"/SceneImportTests/SceneImport/{}", Name));
		return Fixture;
	}

	auto RunScene(const FSceneFixture& Fixture)
		-> Durin::FAssetImportReport
	{
		auto Result = Durin::Testing::ImportSceneForTest(Fixture.Source, Fixture.DestinationDirectory,
			Durin::FStaticMeshImportSettings::MakeDurin(),
			{.MeshMode = Durin::AssetForge::Builtins::EAssetImportMeshMode::Combined}, {}, {}, Durin::FAssetPackageSaveArgs{});
		EXPECT_TRUE(Result) << Result.Message;
		return Result;
	}
}

namespace
{
	template<typename TPreviewHost>
	auto TickSceneSession(TPreviewHost& Session) -> void
	{
		Durin::ProcessThreadUntilIdle();
		Durin::FAssetCompilingManager::Get().ProcessAsyncTasks(false);
		Session.Tick();
	}

	template<typename TPreviewHost>
	auto AdvanceSceneSession(TPreviewHost& Session,
		Durin::EAssetImportPhase Target) -> bool
	{
		const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
		while (std::chrono::steady_clock::now() < Deadline)
		{
			TickSceneSession(Session);
			if (Session.GetProgress().Phase == Target) return true;
			if (Session.GetProgress().Phase == Durin::EAssetImportPhase::Completed) return false;
			std::this_thread::yield();
		}
		return false;
	}
}

TEST(FSceneImportTests, ReopensSavedScenesFromPreviousProcess)
{
	using namespace Durin;
	const char* Previous = std::getenv("DURIN_ASSET_REOPEN_ROOT");
	if (!Previous) GTEST_SKIP() << "Requires a preserved SceneImportTests writer run";

	// Mount only saved content. The writer owns its sandbox and all source files.
	const auto Root = Testing::GetTestWorkDirectory() / "Reopen";
	const auto Content = Root / "Project/Content/SceneImport";
	std::filesystem::create_directories(Root / "Engine/Content");
	std::filesystem::create_directories(Content);
	const std::pair<const char*, size_t> Scenes[] = {
		{"IndexedPreparation", 3}, {"SplitPartial", 5}, {"AsyncStagedCancel", 20},
		{"FbxLayout", 5}, {"PackedGLTF", 7}, {"PackedFBX", 9}};
	for (const auto& [Name, Count] : Scenes)
	{
		const auto From = std::filesystem::path(Previous) / "SceneAssetForge" / Name
			/ "Project/Content/SceneImport" / Name;
		ASSERT_TRUE(std::filesystem::is_directory(From)) << From;
		std::filesystem::copy(From, Content / Name, std::filesystem::copy_options::recursive);
	}

	const auto Fixture = MountSceneContent(Root);
	const auto Catalog = CaptureAssetQuerySnapshot(EAssetQuerySource::OnDisk);
	for (const auto& [Name, Count] : Scenes)
	{
		const auto Prefix = std::format("/SceneImportTests/SceneImport/{}/", Name);
		std::vector<DObject*> Assets;
		for (const auto& [Path, Data] : Catalog.Packages)
		{
			if (!Path.GetView().starts_with(Prefix)) continue;
			SCOPED_TRACE(std::string(Path.GetView()));
			auto* Asset = LoadObject<DObject>(Testing::MakePackageLeafAssetObjectPathForTests(Path));
			ASSERT_NE(Asset, nullptr);
			Assets.push_back(Asset);
		}
		ASSERT_EQ(Assets.size(), Count) << Name;
		FAssetCompilingManager::Get().FinishCompilationForObjects(Assets);
		for (auto* Asset : Assets)
		{
			SCOPED_TRACE(Asset->GetObjectPath());
			EXPECT_FALSE(Asset->GetPackage()->IsDirty());
			if (auto* Mesh = Cast<DStaticMesh>(Asset))
			{
				EXPECT_NE(Mesh->GetRenderData(), nullptr);
				for (const auto& Slot : Mesh->GetMaterialSlots()) EXPECT_NE(Slot.DefaultMaterial.Get(), nullptr);
			}
			else if (auto* Material = Cast<DMaterialInterface>(Asset))
			{
				auto* Owner = Material->ResolveShaderResourceOwner();
				ASSERT_NE(Owner, nullptr);
				EXPECT_TRUE(Owner->GetMaterialCompileStatus().IsCurrent());
				EXPECT_TRUE(Material->GetGameThreadShaderMap());
				if (auto* Instance = Cast<DMaterialInstance>(Asset)) EXPECT_NE(Instance->GetParent(), nullptr);
			}
			else
			{
				auto* Texture = Cast<DTexture2D>(Asset);
				ASSERT_NE(Texture, nullptr);
				EXPECT_TRUE(Texture->GetSource().IsValid());
			}
		}
	}
}

TEST(FSceneImportTests, GltfImportExtensionDoesNotRequireLevelEditorWorkspace)
{
	const auto Extensions = Durin::ContentBrowser::CaptureExtensions(Durin::ContentBrowser::EExtensionCategory::Import);
	const auto Extension = std::ranges::find(Extensions, std::string("gltf.import-assets"),
		&Durin::ContentBrowser::FExtensionDescriptor::Id);
	ASSERT_NE(Extension, Extensions.end());
	EXPECT_TRUE(Extension->Invoke);
	EXPECT_TRUE(Extension->PresentHost);
	EXPECT_EQ(Extension->Mutation, Durin::ContentBrowser::EContentMutation::MutatesContent);
}

TEST(FSceneImportTests, OutputSelectionReplansDecodedDocument)
{
	using namespace Durin;
	using namespace Durin::AssetForge::Builtins;
	const auto Fixture = InitializeFixture("Replan", "StaticModelMaterials/PrimitiveProjection.gltf");
	std::filesystem::copy_file(std::filesystem::path(DURIN_TEST_DATA_DIR) / "StaticModelMaterials/Triangle.bin",
		std::filesystem::path(Fixture.Source).parent_path() / "Triangle.bin");
	FSceneTaskHarness Session(Fixture.Source, Fixture.DestinationDirectory, FStaticMeshImportSettings::MakeDurin(), {});
	ASSERT_TRUE(AdvanceSceneSession(Session, EAssetImportPhase::Ready));
	ASSERT_EQ(Session.GetSourceMeshes().size(), 2u);
	EXPECT_TRUE(Session.GetReport().Outputs.empty());
	ASSERT_EQ(Session.GetSourceScenes().size(), 1u);
	ASSERT_TRUE(Session.SetOptions({.SelectedMeshes = {1}, .bCreateMaterials = false}));
	EXPECT_TRUE(AdvanceSceneSession(Session, EAssetImportPhase::Ready));
	const auto Preview = Session.PreviewOutputs(Fixture.DestinationDirectory);
	ASSERT_TRUE(Preview.bSucceeded) << Preview.Message;
	ASSERT_EQ(Preview.Outputs.size(), 1u);
	ASSERT_TRUE(Session.BeginImport(Fixture.DestinationDirectory, {}));
	ASSERT_TRUE(AdvanceSceneSession(Session, EAssetImportPhase::Completed));
	ASSERT_TRUE(Session.GetReport()) << Session.GetReport().Message;
	EXPECT_EQ(Session.GetReport().Outputs[0].AssetPath, Preview.Outputs[0].AssetPath);
}

TEST(FSceneImportTests, SplitOutputsReuseInstancesAndBindOnlyTheirOwnMaterials)
{
	using namespace Durin;
	using namespace Durin::AssetForge;
	using namespace Durin::AssetForge::Builtins;
	const auto Fixture = InitializeFixture("Split", "StaticModelMaterials/ResourceInstances.gltf");
	std::filesystem::copy_file(std::filesystem::path(DURIN_TEST_DATA_DIR) / "StaticModelMaterials/Triangle.bin",
		std::filesystem::path(Fixture.Source).parent_path() / "Triangle.bin");
	const auto Result = ImportSceneForTest(Fixture.Source, Fixture.DestinationDirectory);
	ASSERT_TRUE(Result) << Result.Message;
	EXPECT_EQ(Result.Outputs.size(), 3u); // One shared source mesh and its two materials.
	EXPECT_EQ(Result.ImportedPackages.size(), 3u);
	EXPECT_FALSE(Result.SaveResult);
	for (const auto& Path : Result.ImportedPackages)
	{
		auto* Package = FindResidentPackage(Path);
		ASSERT_NE(Package, nullptr);
		EXPECT_TRUE(Package->IsDirty());
		EXPECT_TRUE(Package->IsNewlyCreated());
		EXPECT_FALSE(FindPackageExact(Path));
		const auto Physical = FMountPaths::ResolveAssetPath(Path.GetView());
		ASSERT_TRUE(Physical);
		EXPECT_FALSE(std::filesystem::exists(Physical->PhysicalPath.generic_string() + ".dasset"));
	}
	const auto MeshRow = std::ranges::find(Result.Outputs, std::string("StaticMesh"), &FImportOutputSummary::Role);
	ASSERT_NE(MeshRow, Result.Outputs.end());
	auto* Mesh = LoadObject<DStaticMesh>(Testing::MakePackageLeafAssetObjectPathForTests(MeshRow->AssetPath));
	ASSERT_NE(Mesh, nullptr);
	ASSERT_EQ(Mesh->GetNumMaterialSlots(), 2u);
	EXPECT_EQ(Mesh->GetMaterialSlots()[0].SourceMaterialIndex, 0u);
	EXPECT_EQ(Mesh->GetMaterialSlots()[1].SourceMaterialIndex, 2u);
	for (const auto& Slot : Mesh->GetMaterialSlots()) EXPECT_NE(Slot.DefaultMaterial.Get(), nullptr);
	EXPECT_TRUE(std::ranges::all_of(Result.Outputs, [](const auto& Row) { return Row.State == EImportOutputState::Imported; }));
	const auto All = ImportSceneForTest(Fixture.Source, MakeAssetPath("/SceneImportTests/AllResources"),
		FStaticMeshImportSettings::MakeYUpNegativeZForward(), {.bIncludeUnusedResources = true});
	ASSERT_TRUE(All) << All.Message;
	EXPECT_EQ(std::ranges::count(All.Outputs, std::string("StaticMesh"), &FImportOutputSummary::Role), 2);
	EXPECT_EQ(All.Outputs.size(), 6u);
	EXPECT_EQ(Mesh->GetSource().GetMeshCount(), 2u);
	const auto Combined = ImportSceneForTest(Fixture.Source, MakeAssetPath("/SceneImportTests/CombinedInstances"),
		FStaticMeshImportSettings::MakeDurin(), {.MeshMode = EAssetImportMeshMode::Combined});
	ASSERT_TRUE(Combined) << Combined.Message;
	const auto CombinedRow = std::ranges::find(Combined.Outputs, std::string("StaticMesh"), &FImportOutputSummary::Role);
	ASSERT_NE(CombinedRow, Combined.Outputs.end());
	auto* CombinedMesh = LoadObject<DStaticMesh>(Testing::MakePackageLeafAssetObjectPathForTests(CombinedRow->AssetPath));
	ASSERT_NE(CombinedMesh, nullptr);
	EXPECT_EQ(CombinedMesh->GetSource().GetMeshCount(), 4u);

}

TEST(FSceneImportTests, LevelPivotAndScalePreserveSharedMeshWorldPositions)
{
	using namespace Durin;
	using namespace Durin::AssetForge::Builtins;
	const auto Fixture = InitializeFixture("PivotScale", "StaticModelMaterials/ResourceInstances.gltf");
	std::filesystem::copy_file(std::filesystem::path(DURIN_TEST_DATA_DIR) / "StaticModelMaterials/Triangle.bin",
		std::filesystem::path(Fixture.Source).parent_path() / "Triangle.bin");
	std::ifstream Input(Fixture.Source);
	std::string Source((std::istreambuf_iterator<char>(Input)), {});
	Input.close();
	const auto Nodes = Source.find("\"nodes\"");
	const auto Scenes = Source.find("\"scenes\"");
	ASSERT_LT(Nodes, Scenes);
	Source.replace(Nodes, Scenes - Nodes, R"("nodes":[
		{"translation":[10,20,30],"rotation":[0.70710678,0,0,0.70710678],"scale":[0.016,0.016,0.016],"children":[1,2]},
		{"mesh":0,"translation":[1,2,3]}, {"mesh":0,"translation":[-1,0,2]}, {"mesh":1}],)");
	ASSERT_TRUE(std::ofstream(Fixture.Source, std::ios::trunc) << Source);
	FSceneTaskHarness Session(Fixture.Source, Fixture.DestinationDirectory, FStaticMeshImportSettings::MakeDurin());
	ASSERT_TRUE(AdvanceSceneSession(Session, EAssetImportPhase::Ready));
	const auto Original = Session.GetMeshInstances();
	ASSERT_TRUE(Original);
	ASSERT_EQ(Original->size(), 2u);
	ASSERT_TRUE(Session.SetOptions({.Geometry = {.Pivot = ESceneMeshPivot::BoundsBottomCenter,
		.bBakeUniformScale = true, .UniformScale = 2.0}}));
	ASSERT_TRUE(AdvanceSceneSession(Session, EAssetImportPhase::Ready)) << Session.GetReport().Message;
	const auto Layout = Session.GetMeshInstances();
	ASSERT_TRUE(Layout) << Layout.error();
	ASSERT_EQ(Layout->size(), 2u);
	EXPECT_EQ(Layout->front().MeshIdentity, Layout->back().MeshIdentity);
	ASSERT_TRUE(Session.BeginImport(Fixture.DestinationDirectory, {}));
	ASSERT_TRUE(AdvanceSceneSession(Session, EAssetImportPhase::Completed));
	const auto& Report = Session.GetReport();
	ASSERT_TRUE(Report) << Report.Message;
	const auto Row = std::ranges::find(Report.Outputs, Layout->front().MeshIdentity, &FImportOutputSummary::StableIdentity);
	ASSERT_NE(Row, Report.Outputs.end());
	auto* Mesh = LoadObject<DStaticMesh>(Testing::MakePackageLeafAssetObjectPathForTests(Row->AssetPath));
	ASSERT_NE(Mesh, nullptr);
	const auto Geometry = Mesh->GetSource().AcquireGeometry();
	ASSERT_TRUE(Geometry);
	const std::array Vertices{FVector3(0,0,0), FVector3(1,0,0), FVector3(0,1,0)};
	ASSERT_EQ((*Geometry)->Sections.size(), 2u);
	for (size_t I = 0; I < Layout->size(); ++I)
	{
		const auto& Transform = (*Layout)[I].WorldTransform;
		EXPECT_NEAR(glm::length(Transform.Scale3D - FVector3(1.0)), 0.0, 1.e-5);
		const auto Before = (*Original)[I].WorldTransform.ToMatrix();
		const auto ExpectedPivot = FVector3(Before * FVector4(0.5, 0, 0, 1)) * 2.0;
		EXPECT_NEAR(glm::length(Transform.Translation - ExpectedPivot), 0.0, 1.e-5);
		for (const auto& Section : (*Geometry)->Sections)
		{
			ASSERT_EQ(Section.Positions.size(), Vertices.size());
			for (size_t V = 0; V < Vertices.size(); ++V)
			{
				const auto Expected = FVector3(Before * FVector4(Vertices[V], 1.0)) * 2.0;
				const auto Actual = FVector3(Transform.ToMatrix() * FVector4(FVector3(Section.Positions[V]), 1.0));
				EXPECT_NEAR(glm::length(Actual - Expected), 0.0, 1.e-5);
			}
		}
	}
}

TEST(FSceneImportTests, SessionDefaultsToSplitAndCombinesOnlyWithExplicitOptions)
{
	using namespace Durin;
	using namespace Durin::AssetForge;
	using namespace Durin::AssetForge::Builtins;
	const auto Fixture = InitializeFixture("SessionMeshModes", "StaticModelMaterials/ResourceInstances.gltf");
	std::filesystem::copy_file(std::filesystem::path(DURIN_TEST_DATA_DIR) / "StaticModelMaterials/Triangle.bin",
		std::filesystem::path(Fixture.Source).parent_path() / "Triangle.bin");
	const auto Settings = FStaticMeshImportSettings::MakeDurin();
	FSceneTaskHarness Session(Fixture.Source, Fixture.DestinationDirectory, Settings);
	ASSERT_TRUE(AdvanceSceneSession(Session, EAssetImportPhase::Ready));
	const auto Split = Session.PreviewOutputs(Fixture.DestinationDirectory);
	ASSERT_TRUE(Split.bSucceeded) << Split.Message;
	ASSERT_EQ(Split.Outputs.size(), 3u);
	const auto Instances = Session.GetMeshInstances();
	ASSERT_TRUE(Instances) << Instances.error();
	ASSERT_EQ(Instances->size(), 2u);
	EXPECT_EQ(Instances->front().MeshIdentity, Instances->back().MeshIdentity);
	const auto Mirrored = Instances->front().WorldTransform.ToMatrix();
	EXPECT_NEAR(Mirrored[0][0], -2.0, 1.e-5);
	EXPECT_NEAR(Mirrored[1][1], 3.0, 1.e-5);
	EXPECT_NEAR(Mirrored[2][2], 4.0, 1.e-5);
	EXPECT_EQ(Instances->front().WorldTransform.Translation, FVector3(11, 22, 33));
	EXPECT_EQ(Instances->back().WorldTransform.Translation, FVector3(9, 20, 32));
	ASSERT_TRUE(Session.BeginImport(Fixture.DestinationDirectory, {}));
	ASSERT_TRUE(AdvanceSceneSession(Session, EAssetImportPhase::Completed));
	ASSERT_TRUE(Session.GetReport()) << Session.GetReport().Message;
	EXPECT_FALSE(Session.GetReport().SaveResult);
	const auto MeshRow = std::ranges::find(Session.GetReport().Outputs, std::string("StaticMesh"), &FImportOutputSummary::Role);
	ASSERT_NE(MeshRow, Session.GetReport().Outputs.end());
	EXPECT_EQ(Instances->front().MeshIdentity, MeshRow->StableIdentity);
	auto* Mesh = LoadObject<DStaticMesh>(Testing::MakePackageLeafAssetObjectPathForTests(MeshRow->AssetPath));
	ASSERT_NE(Mesh, nullptr);
	EXPECT_EQ(Mesh->GetSource().GetMeshCount(), 2u);

	const auto Destination = MakeAssetPath("/SceneImportTests/SessionCombined");
	FSceneTaskHarness Combined(Fixture.Source, Destination, Settings, {.MeshMode = EAssetImportMeshMode::Combined});
	ASSERT_TRUE(AdvanceSceneSession(Combined, EAssetImportPhase::Ready));
	EXPECT_FALSE(Combined.GetMeshInstances());
	const auto Preview = Combined.PreviewOutputs(Destination);
	ASSERT_TRUE(Preview.bSucceeded) << Preview.Message;
	ASSERT_TRUE(Combined.BeginImport(Destination, {}));
	ASSERT_TRUE(AdvanceSceneSession(Combined, EAssetImportPhase::Completed));
	ASSERT_TRUE(Combined.GetReport()) << Combined.GetReport().Message;
	const auto CombinedRow = std::ranges::find(Combined.GetReport().Outputs, std::string("StaticMesh"), &FImportOutputSummary::Role);
	ASSERT_NE(CombinedRow, Combined.GetReport().Outputs.end());
	EXPECT_EQ(CombinedRow->StableIdentity, "scene:mesh:combined");
	auto* CombinedMesh = LoadObject<DStaticMesh>(Testing::MakePackageLeafAssetObjectPathForTests(CombinedRow->AssetPath));
	ASSERT_NE(CombinedMesh, nullptr);
	EXPECT_EQ(CombinedMesh->GetSource().GetMeshCount(), 4u);
}

TEST(FSceneImportTests, CombinedPreviewAndBuildUseOnlyInstancesInSelectedScene)
{
	using namespace Durin;
	using namespace Durin::AssetForge::Builtins;
	const auto Fixture = InitializeFixture("CombinedSelection", "StaticModelMaterials/ResourceInstances.gltf");
	std::filesystem::copy_file(std::filesystem::path(DURIN_TEST_DATA_DIR) / "StaticModelMaterials/Triangle.bin",
		std::filesystem::path(Fixture.Source).parent_path() / "Triangle.bin");
	FSceneTaskHarness Session(Fixture.Source, Fixture.DestinationDirectory, FStaticMeshImportSettings::MakeDurin(),
		{.MeshMode = EAssetImportMeshMode::Combined, .SelectedMeshes = {0, 1}, .SelectedScenes = {1}});
	ASSERT_TRUE(AdvanceSceneSession(Session, EAssetImportPhase::Ready));
	const auto Preview = Session.PreviewOutputs(Fixture.DestinationDirectory);
	ASSERT_TRUE(Preview.bSucceeded) << Preview.Message;
	ASSERT_EQ(Preview.Outputs.size(), 2u);
	ASSERT_EQ(Preview.Materials.size(), 1u);
	EXPECT_EQ(Preview.Materials.front().SourceName, "One");
	ASSERT_TRUE(Session.BeginImport(Fixture.DestinationDirectory, {}));
	ASSERT_TRUE(AdvanceSceneSession(Session, EAssetImportPhase::Completed));
	const auto& Report = Session.GetReport();
	ASSERT_TRUE(Report) << Report.Message;
	ASSERT_EQ(Report.Outputs.size(), Preview.Outputs.size());
	const auto Row = std::ranges::find(Report.Outputs, std::string("StaticMesh"), &FImportOutputSummary::Role);
	ASSERT_NE(Row, Report.Outputs.end());
	auto* Mesh = LoadObject<DStaticMesh>(Testing::MakePackageLeafAssetObjectPathForTests(Row->AssetPath));
	ASSERT_NE(Mesh, nullptr);
	auto Geometry = Mesh->GetSource().AcquireGeometry();
	ASSERT_TRUE(Geometry);
	ASSERT_EQ((*Geometry)->Sections.size(), 1u);
	EXPECT_EQ((*Geometry)->Sections.front().SourceMaterialIndex, 1u);
}

TEST(FSceneImportTests, ExplicitSelectionAndGeometryOnlyHaveClosedDependencies)
{
	using namespace Durin;
	using namespace Durin::AssetForge;
	using namespace Durin::AssetForge::Builtins;
	const auto Fixture = InitializeFixture("Selection", "StaticModelMaterials/PrimitiveProjection.gltf");
	std::filesystem::copy_file(std::filesystem::path(DURIN_TEST_DATA_DIR) / "StaticModelMaterials/Triangle.bin",
		std::filesystem::path(Fixture.Source).parent_path() / "Triangle.bin");
	const auto Selected = ImportSceneForTest(Fixture.Source, Fixture.DestinationDirectory,
		FStaticMeshImportSettings::MakeDurin(), {.SelectedMeshes = {1}});
	ASSERT_TRUE(Selected) << Selected.Message;
	EXPECT_EQ(Selected.Outputs.size(), 2u);
	const auto Geometry = ImportSceneForTest(Fixture.Source, MakeAssetPath("/SceneImportTests/GeometryOnly"),
		FStaticMeshImportSettings::MakeDurin(), {.bCreateMaterials = false, .bCreateTextures = false});
	ASSERT_TRUE(Geometry) << Geometry.Message;
	EXPECT_EQ(Geometry.Outputs.size(), 2u);
	for (const auto& Row : Geometry.Outputs)
	{
		auto* Mesh = LoadObject<DStaticMesh>(Testing::MakePackageLeafAssetObjectPathForTests(Row.AssetPath));
		ASSERT_NE(Mesh, nullptr);
		for (const auto& Slot : Mesh->GetMaterialSlots()) EXPECT_EQ(Slot.DefaultMaterial.Get(), nullptr);
	}
}

TEST(FSceneImportTests, SharedImageUsageAndDisabledTexturesProduceExplicitProducts)
{
	using namespace Durin;
	using namespace Durin::AssetForge;
	using namespace Durin::AssetForge::Builtins;
	const auto Fixture = InitializeFixture("SharedUsage", "StaticModelMaterials/SharedImageUsage.gltf");
	for (const auto File : {"Triangle.bin", "Red.png"})
		std::filesystem::copy_file(std::filesystem::path(DURIN_TEST_DATA_DIR) / "StaticModelMaterials" / File,
			std::filesystem::path(Fixture.Source).parent_path() / File);
	const auto Result = ImportSceneForTest(Fixture.Source, Fixture.DestinationDirectory);
	ASSERT_TRUE(Result) << Result.Message;
	EXPECT_EQ(std::ranges::count_if(Result.Outputs, [](const auto& Output) { return Output.Role.starts_with("Texture2D."); }), 2);
	const auto Fallback = ImportSceneForTest(Fixture.Source, MakeAssetPath("/SceneImportTests/WithoutTextures"),
		FStaticMeshImportSettings::MakeDurin(), {.bCreateTextures = false});
	ASSERT_TRUE(Fallback) << Fallback.Message;
	EXPECT_TRUE(std::ranges::none_of(Fallback.Outputs, [](const auto& Output) { return Output.Role.starts_with("Texture2D."); }));
	EXPECT_TRUE(std::ranges::any_of(Fallback.Diagnostics, [](const auto& Diagnostic) { return Diagnostic.Severity == EImportDiagnosticSeverity::Warning; }));
}

TEST(FSceneImportTests, SameImageAndUsageKeepDistinctSamplerVariantsAcrossReload)
{
	using namespace Durin;
	const auto Fixture = InitializeFixture("SamplerVariants", "StaticModelMaterials/SharedImageUsage.gltf");
	for (const auto File : {"Triangle.bin", "Red.png"})
		std::filesystem::copy_file(std::filesystem::path(DURIN_TEST_DATA_DIR) / "StaticModelMaterials" / File,
			std::filesystem::path(Fixture.Source).parent_path() / File);
	std::ifstream Input(Fixture.Source);
	std::string Source((std::istreambuf_iterator<char>(Input)), {});
	Input.close();
	const auto Position = Source.find(R"("pbrMetallicRoughness":)");
	ASSERT_NE(Position, std::string::npos);
	// Occlusion and metallic/roughness both use the same unmodified data mask.
	Source.insert(Position, R"("occlusionTexture":{"index":0},)");
	std::ofstream(Fixture.Source, std::ios::trunc) << Source;
	const auto Result = RunScene(Fixture);
	ASSERT_TRUE(Result) << Result.Message;
	for (const std::string_view Class : {"Durin::DStaticMesh", "Durin::DMaterial", "Durin::DTexture2D"})
		for (const auto& Output : Result.Outputs)
			if (Output.AssetClassName == Class && FindResidentPackage(Output.AssetPath))
				ASSERT_TRUE(UnloadPackage(Output.AssetPath));
	CollectGarbage(EObjectFlags::Standalone);
	int Variants = 0;
	for (const auto& Output : Result.Outputs)
	{
		if (Output.Role != "Texture2D.AmbientOcclusion" && Output.Role != "Texture2D.MetallicRoughness") continue;
		auto* Asset = LoadObject<DTexture2D>(Testing::MakePackageLeafAssetObjectPathForTests(Output.AssetPath), EObjectLoadFlags::NoWarn);
		ASSERT_TRUE(Asset);
		const bool Point = Output.Role == "Texture2D.AmbientOcclusion";
		EXPECT_EQ(Asset->Filter, Point ? ETextureFilter::Nearest : ETextureFilter::Trilinear);
		EXPECT_EQ(Asset->AddressX, Point ? ETextureAddress::Clamp : ETextureAddress::Wrap);
		EXPECT_EQ(Asset->AddressY, Point ? ETextureAddress::Mirror : ETextureAddress::Wrap);
		++Variants;
	}
	EXPECT_EQ(Variants, 2);

	const auto Filter = Source.find(R"("magFilter": 9728)");
	ASSERT_NE(Filter, std::string::npos);
	Source.replace(Filter, sizeof(R"("magFilter": 9728)") - 1, R"("magFilter": 9729)");
	std::ofstream(Fixture.Source, std::ios::trunc) << Source;
	const auto Unsupported = ImportSceneForTest(Fixture.Source, MakeAssetPath("/SceneImportTests/MixedFilters"));
	EXPECT_FALSE(Unsupported);
	EXPECT_NE(Unsupported.Message.find("Independent minification"), std::string::npos) << Unsupported.Message;
}

TEST(FSceneImportTests, ExistingMaterialMappingPublishesOnlyMeshAndPreservesMappedAsset)
{
	using namespace Durin;
	using namespace Durin::AssetForge;
	using namespace Durin::AssetForge::Builtins;
	const auto Fixture = InitializeFixture("MaterialMapping");
	const auto Original = ImportSceneForTest(Fixture.Source, Fixture.DestinationDirectory,
		FStaticMeshImportSettings::MakeDurin(), {.bCreateMeshes = false});
	ASSERT_TRUE(Original) << Original.Message;
	const auto Row = std::ranges::find(Original.Outputs, std::string("Material"), &FImportOutputSummary::Role);
	ASSERT_NE(Row, Original.Outputs.end());
	auto* Material = LoadObject<DMaterial>(Testing::MakePackageLeafAssetObjectPathForTests(Row->AssetPath));
	ASSERT_NE(Material, nullptr);
	const auto Revision = Material->GetMaterialContentRevision();
	const auto Result = ImportSceneForTest(Fixture.Source, MakeAssetPath("/SceneImportTests/MappedMesh"),
		FStaticMeshImportSettings::MakeDurin(), {}, {.Default = {.Mode = ESceneMaterialImportMode::UseExisting,
			.ExistingMaterialPath = Material->GetObjectPath()}});
	ASSERT_TRUE(Result) << Result.Message;
	EXPECT_EQ(Result.ImportedPackages.size(), 1u);
	EXPECT_EQ(std::ranges::count(Result.Outputs, EImportOutputState::Preserved, &FImportOutputSummary::State), 1);
	EXPECT_EQ(Material->GetMaterialContentRevision(), Revision);
	const auto MeshRow = std::ranges::find(Result.Outputs, std::string("StaticMesh"), &FImportOutputSummary::Role);
	ASSERT_NE(MeshRow, Result.Outputs.end());
	auto* Mesh = LoadObject<DStaticMesh>(Testing::MakePackageLeafAssetObjectPathForTests(MeshRow->AssetPath));
	ASSERT_NE(Mesh, nullptr);
	EXPECT_EQ(Mesh->GetMaterialSlots()[0].DefaultMaterial.Get(), Material);
	const auto PreservedOnly = ImportSceneForTest(Fixture.Source, MakeAssetPath("/SceneImportTests/PreservedOnly"),
		FStaticMeshImportSettings::MakeDurin(), {.bCreateMeshes = false, .bCreateTextures = false},
		{.Default = {.Mode = ESceneMaterialImportMode::UseExisting, .ExistingMaterialPath = Material->GetObjectPath()}},
		{}, FAssetPackageSaveArgs{});
	ASSERT_TRUE(PreservedOnly) << PreservedOnly.Message;
	EXPECT_TRUE(PreservedOnly.ImportedPackages.empty());
	ASSERT_TRUE(PreservedOnly.SaveResult);
	EXPECT_TRUE(*PreservedOnly.SaveResult);
	EXPECT_TRUE(PreservedOnly.SaveResult->Outcomes.empty());
	EXPECT_TRUE(std::ranges::all_of(PreservedOnly.Outputs, [](const auto& Row) { return Row.State == EImportOutputState::Preserved; }));

	const auto PendingPath = MakeAssetPath("/SceneImportTests/MappedMaterialEdit");
	FSceneTaskHarness Pending(Fixture.Source, PendingPath, FStaticMeshImportSettings::MakeDurin());
	ASSERT_TRUE(AdvanceSceneSession(Pending, EAssetImportPhase::Ready));
	ASSERT_TRUE(Pending.BeginImport(PendingPath, {.Default = {.Mode = ESceneMaterialImportMode::UseExisting,
		.ExistingMaterialPath = Material->GetObjectPath()}}));
	ASSERT_TRUE(AdvanceSceneSession(Pending, EAssetImportPhase::Preparing));
	auto Properties = Material->GetStaticProperties();
	Properties.BlendMode = EMaterialBlendMode::Masked;
	ASSERT_TRUE(Material->SetStaticProperties(Properties));
	ASSERT_NE(Material->GetMaterialContentRevision(), Revision);
	ASSERT_TRUE(AdvanceSceneSession(Pending, EAssetImportPhase::Completed));
	const auto& Report = Pending.GetReport();
	ASSERT_TRUE(Report) << Report.Message;
	ASSERT_EQ(Report.ImportedPackages.size(), 1u);
	const auto ImportedMesh = std::ranges::find(Report.Outputs, std::string("StaticMesh"), &FImportOutputSummary::Role);
	ASSERT_NE(ImportedMesh, Report.Outputs.end());
	auto* EditedMesh = LoadObject<DStaticMesh>(Testing::MakePackageLeafAssetObjectPathForTests(ImportedMesh->AssetPath));
	ASSERT_NE(EditedMesh, nullptr);
	ASSERT_FALSE(EditedMesh->GetMaterialSlots().empty());
	EXPECT_EQ(EditedMesh->GetMaterialSlots()[0].DefaultMaterial.Get(), Material);
	EXPECT_EQ(Material->GetStaticProperties().BlendMode, EMaterialBlendMode::Masked);
}

TEST(FSceneImportTests, UseExistingRejectsReplacementAtMappedPathBeforePublishingMesh)
{
	using namespace Durin;
	using namespace Durin::AssetForge;
	using namespace Durin::AssetForge::Builtins;
	const auto Fixture = InitializeFixture("MappedMaterialReplacement");
	auto* Package = CreatePackage(MakeAssetPath("/SceneImportTests/ReplaceableMaterial"));
	ASSERT_NE(Package, nullptr);
	const FName Name("ReplaceableMaterial");
	const auto Flags = EObjectFlags::Public | EObjectFlags::Standalone;
	auto* Original = NewObject<DMaterial>(Package, Name, Flags);
	ASSERT_NE(Original, nullptr);
	const FSceneMaterialImportOptions Options{.Default = {.Mode = ESceneMaterialImportMode::UseExisting,
		.ExistingMaterialPath = Original->GetObjectPath()}};
	FSceneTaskHarness Session(Fixture.Source, Fixture.DestinationDirectory, FStaticMeshImportSettings::MakeDurin());
	ASSERT_TRUE(AdvanceSceneSession(Session, EAssetImportPhase::Ready));
	const auto Preview = Session.PreviewOutputs(Fixture.DestinationDirectory, Options);
	ASSERT_TRUE(Preview.bSucceeded) << Preview.Message;
	const auto Mesh = std::ranges::find(Preview.Outputs, std::string("StaticMesh"), &FImportOutputSummary::Role);
	ASSERT_NE(Mesh, Preview.Outputs.end());
	const auto Mapping = std::ranges::find(Preview.Outputs, EImportOutputDisposition::Preserve, &FImportOutputSummary::Disposition);
	ASSERT_NE(Mapping, Preview.Outputs.end());
	ASSERT_TRUE(Session.BeginImport(Fixture.DestinationDirectory, Options));
	ASSERT_TRUE(AdvanceSceneSession(Session, EAssetImportPhase::Preparing));

	ASSERT_TRUE(Original->Rename(FName("PreviousMaterial")));
	auto* Replacement = NewObject<DMaterial>(Package, Name, Flags);
	ASSERT_NE(Replacement, nullptr);
	ASSERT_NE(Replacement, Original);
	ASSERT_EQ(Replacement->GetObjectPath(), Options.Default.ExistingMaterialPath);
	ASSERT_EQ(Package->FindTopLevelAsset(Name), Replacement);

	ASSERT_TRUE(AdvanceSceneSession(Session, EAssetImportPhase::Completed));
	const auto& Report = Session.GetReport();
	EXPECT_FALSE(Report);
	const auto Conflict = std::ranges::find_if(Report.Diagnostics, [&](const FImportDiagnostic& Diagnostic) {
		return Diagnostic.Severity == EImportDiagnosticSeverity::Error && Diagnostic.Category == EImportDiagnosticCategory::Collision
			&& Diagnostic.OutputIdentity == Mapping->StableIdentity;
	});
	ASSERT_NE(Conflict, Report.Diagnostics.end());
	EXPECT_TRUE(Conflict->Message.contains(Mapping->AssetPath.ToString()));
	EXPECT_TRUE(Report.ImportedPackages.empty());
	EXPECT_FALSE(FindResidentPackage(Mesh->AssetPath));
	EXPECT_EQ(Package->FindTopLevelAsset(Name), Replacement);
}

TEST(FSceneImportTests, PreviewAndExecutionRejectDestinationChanges)
{
	using namespace Durin;
	using namespace Durin::AssetForge;
	using namespace Durin::AssetForge::Builtins;
	const auto Fixture = InitializeFixture("PreviewRace");
	FSceneTaskHarness Session(Fixture.Source, Fixture.DestinationDirectory,
		FStaticMeshImportSettings::MakeYUpNegativeZForward(), {.bCreateMaterials = false});
	ASSERT_TRUE(AdvanceSceneSession(Session, EAssetImportPhase::Ready));
	const auto Preview = Session.PreviewOutputs(Fixture.DestinationDirectory);
	ASSERT_TRUE(Preview.bSucceeded) << Preview.Message;
	ASSERT_FALSE(Preview.Outputs.empty());
	const auto IsMaterialWarning = [](const FImportDiagnostic& Diagnostic) {
		return Diagnostic.Severity == EImportDiagnosticSeverity::Warning && Diagnostic.Phase == "asset-plan"
			&& Diagnostic.Message.contains("Material outputs disabled");
	};
	EXPECT_EQ(std::ranges::count_if(Preview.Diagnostics, IsMaterialWarning), 1);
	// Another completed import occupies the previewed outputs before this session executes.
	const auto Other = ImportSceneForTest(Fixture.Source, Fixture.DestinationDirectory);
	ASSERT_TRUE(Other) << Other.Message;
	ASSERT_TRUE(Session.BeginImport(Fixture.DestinationDirectory, {}));
	ASSERT_TRUE(AdvanceSceneSession(Session, EAssetImportPhase::Completed));
	EXPECT_FALSE(Session.GetReport());
	EXPECT_TRUE(Session.GetReport().ImportedPackages.empty());
	const auto& Report = Session.GetReport();
	EXPECT_EQ(std::ranges::count_if(Report.Diagnostics, IsMaterialWarning), 1);
	const auto Collision = std::ranges::find(Report.Diagnostics, EImportDiagnosticCategory::Collision,
		&FImportDiagnostic::Category);
	ASSERT_NE(Collision, Report.Diagnostics.end());
	EXPECT_EQ(Report.Message, Collision->Message);
}

TEST(FSceneImportTests, CombinedPreviewChecksOccupancyInSelectedDirectory)
{
	using namespace Durin;
	using namespace Durin::AssetForge;
	using namespace Durin::AssetForge::Builtins;
	const auto Fixture = InitializeFixture("CombinedPreviewCollision");
	FSceneTaskHarness Session(Fixture.Source, Fixture.DestinationDirectory, FStaticMeshImportSettings::MakeDurin(),
		{.MeshMode = EAssetImportMeshMode::Combined});
	ASSERT_TRUE(AdvanceSceneSession(Session, EAssetImportPhase::Ready));
	const auto Preview = Session.PreviewOutputs(Fixture.DestinationDirectory);
	ASSERT_TRUE(Preview.bSucceeded) << Preview.Message;
	const auto Mesh = std::ranges::find(Preview.Outputs, std::string("StaticMesh"), &FImportOutputSummary::Role);
	ASSERT_NE(Mesh, Preview.Outputs.end());
	const auto Existing = ImportSceneForTest(Fixture.Source, Fixture.DestinationDirectory, FStaticMeshImportSettings::MakeDurin(),
		{.MeshMode = EAssetImportMeshMode::Combined, .bCreateMaterials = false, .bCreateTextures = false});
	ASSERT_TRUE(Existing) << Existing.Message;
	ASSERT_EQ(Existing.Outputs.size(), 1u);
	EXPECT_EQ(Existing.Outputs[0].AssetPath, Mesh->AssetPath);
	const auto Conflict = Session.PreviewOutputs(Fixture.DestinationDirectory);
	EXPECT_FALSE(Conflict.bSucceeded);
	EXPECT_TRUE(std::ranges::any_of(Conflict.Outputs, [&](const auto& Output) {
		return Output.AssetPath == Mesh->AssetPath && Output.Disposition == EImportOutputDisposition::Conflict;
	}));
	EXPECT_TRUE(std::ranges::any_of(Conflict.Diagnostics, [&](const auto& Diagnostic) {
		return Diagnostic.Category == EImportDiagnosticCategory::Collision && Diagnostic.Message.contains(Mesh->AssetPath.ToString());
	}));
	EXPECT_FALSE(Session.BeginImport(Fixture.DestinationDirectory, {}));
	const auto Rebased = Session.PreviewOutputs(MakeAssetPath("/SceneImportTests/UnoccupiedCombinedPreview"));
	ASSERT_TRUE(Rebased.bSucceeded) << Rebased.Message;
	EXPECT_EQ(Rebased.Outputs.size(), Preview.Outputs.size());
	EXPECT_EQ(Rebased.Materials.size(), Preview.Materials.size());
}

TEST(FSceneImportTests, PreparedOutputsKeepPreviewIdentitiesAndReportProgress)
{
	using namespace Durin;
	using namespace Durin::AssetForge::Builtins;
	const auto Fixture = InitializeFixture("IndexedPreparation");
	ASSERT_TRUE(Testing::AwaitAssetBaselineCapture());
	FSceneTaskHarness Session(Fixture.Source, Fixture.DestinationDirectory, FStaticMeshImportSettings::MakeDurin(),
		{.MeshMode = EAssetImportMeshMode::Combined});
	ASSERT_TRUE(AdvanceSceneSession(Session, EAssetImportPhase::Ready));
	const auto Preview = Session.PreviewOutputs(Fixture.DestinationDirectory);
	ASSERT_TRUE(Preview.bSucceeded) << Preview.Message;
	ASSERT_GT(Preview.Outputs.size(), 1u);
	ASSERT_TRUE(Session.BeginImport(Fixture.DestinationDirectory, {}, FAssetPackageSaveArgs{}));
	using Clock = std::chrono::steady_clock;
	const auto Start = Clock::now();
	double LongestTick = 0;
	double Compiling = 0;
	while (Session.GetProgress().Phase != EAssetImportPhase::Completed)
	{
		const auto Before = Clock::now();
		ASSERT_LT(Before - Start, std::chrono::seconds(30));
		const auto Phase = Session.GetProgress().Phase;
		const auto Completed = Session.GetProgress().Completed;
		TickSceneSession(Session);
		const double Ms = std::chrono::duration<double, std::milli>(Clock::now() - Before).count();
		LongestTick = std::max(LongestTick, Ms);
		if (Phase == EAssetImportPhase::Compiling) Compiling += Ms;
		const auto& Progress = Session.GetProgress();
		if (Progress.Phase == Phase && Progress.Total)
		{
			EXPECT_GE(Progress.Completed, Completed);
			EXPECT_LE(Progress.Completed, Progress.Total);
		}
		std::this_thread::yield();
	}
	const double Elapsed = std::chrono::duration<double, std::milli>(Clock::now() - Start).count();
	const auto& Report = Session.GetReport();
	ASSERT_TRUE(Report) << Report.Message;
	ASSERT_TRUE(Report.SaveResult && *Report.SaveResult);
	ASSERT_EQ(Report.Outputs.size(), Preview.Outputs.size());
	ASSERT_EQ(Report.ImportedPackages.size(), Preview.Outputs.size());
	for (size_t Index = 0; Index < Preview.Outputs.size(); ++Index)
	{
		const auto& Path = Preview.Outputs[Index].AssetPath;
		EXPECT_EQ(Report.Outputs[Index].AssetPath, Path);
		EXPECT_EQ(Preview.Outputs[Index].State, EImportOutputState::Unexecuted);
		EXPECT_EQ(Report.Outputs[Index].State, EImportOutputState::Imported);
		EXPECT_EQ(std::ranges::count(Report.ImportedPackages, Path), 1);
		EXPECT_TRUE(FindPackageExact(Path));
	}
	std::printf("[AssetScene] outputs=%zu elapsed_ms=%.3f longest_tick_ms=%.3f compiling_ticks_ms=%.3f\n",
		Report.Outputs.size(), Elapsed, LongestTick, Compiling);
}

TEST(FSceneImportTests, AsyncSessionPublishesIndependentImports)
{
	using namespace Durin;
	using namespace Durin::AssetForge::Builtins;
	const auto Fixture = InitializeFixture("AsyncSession");
	for (int Pass = 0; Pass != 2; ++Pass)
	{
		const auto Destination = MakeAssetPath(Fixture.DestinationDirectory.ToString() + std::format("/Pass{}", Pass));
		FSceneTaskHarness Session(Fixture.Source, Destination, FStaticMeshImportSettings::MakeDurin(), {.MeshMode = EAssetImportMeshMode::Combined});
		ASSERT_TRUE(AdvanceSceneSession(Session, EAssetImportPhase::Ready)) << Session.GetReport().Message;
		ASSERT_TRUE(Session.PreviewOutputs(Destination, {}).bSucceeded);
		ASSERT_TRUE(Session.PreviewOutputs(Destination, {}).bSucceeded);
		ASSERT_TRUE(Session.BeginImport(Destination, {}, FAssetPackageSaveArgs{}));
		ASSERT_TRUE(AdvanceSceneSession(Session, EAssetImportPhase::Saving)) << Session.GetReport().Message;
		// Normal editor frames may create unrelated objects while disk staging runs.
		TStrongObjectPtr<DStaticMeshComponent> Unrelated(NewObject<DStaticMeshComponent>(Durin::GetTransientPackage(),
			FName(Pass == 0 ? "AsyncUnrelatedFirst" : "AsyncUnrelatedSecond")));
		ASSERT_TRUE(AdvanceSceneSession(Session, EAssetImportPhase::Completed));
		ASSERT_TRUE(Session.GetReport()) << Session.GetReport().Message;
		ASSERT_TRUE(Session.GetReport().SaveResult);
		EXPECT_TRUE(*Session.GetReport().SaveResult);
		EXPECT_FALSE(Session.GetReport().ImportedPackages.empty());
	}
}

TEST(FSceneImportTests, IndependentImportPublishesWhileFirstTaskIsSaving)
{
	using namespace Durin;
	using namespace Durin::AssetForge::Builtins;
	const auto Fixture = InitializeFixture("PeerDuringSave");
	const auto PeerDestination = MakeAssetPath(Fixture.DestinationDirectory.ToString() + "/Peer");
	const auto Settings = FStaticMeshImportSettings::MakeDurin();
	FSceneTaskHarness First(Fixture.Source, Fixture.DestinationDirectory, Settings);
	FSceneTaskHarness Peer(Fixture.Source, PeerDestination, Settings);
	ASSERT_TRUE(AdvanceSceneSession(Peer, EAssetImportPhase::Ready));
	ASSERT_TRUE(AdvanceSceneSession(First, EAssetImportPhase::Ready));
	ASSERT_TRUE(First.BeginImport(Fixture.DestinationDirectory, {}, FAssetPackageSaveArgs{}));
	ASSERT_TRUE(AdvanceSceneSession(First, EAssetImportPhase::Saving));

	ASSERT_TRUE(Peer.BeginImport(PeerDestination, {}));
	// GetObjects drives only Peer, leaving First suspended at its save await.
	EXPECT_FALSE(Peer.GetTask()->GetObjects().empty()) << Peer.GetReport().Message;
	EXPECT_EQ(First.GetProgress().Phase, EAssetImportPhase::Saving);
	ASSERT_TRUE(AdvanceSceneSession(First, EAssetImportPhase::Completed));
	ASSERT_TRUE(First.GetReport().SaveResult);
	EXPECT_TRUE(*First.GetReport().SaveResult);
}

TEST(FSceneImportTests, CompetingImportsHaveOneDestinationOwner)
{
	using namespace Durin;
	using namespace Durin::AssetForge::Builtins;
	const auto Fixture = InitializeFixture("CompetingImports");
	const auto Settings = FStaticMeshImportSettings::MakeDurin();
	FSceneTaskHarness First(Fixture.Source, Fixture.DestinationDirectory, Settings);
	FSceneTaskHarness Peer(Fixture.Source, Fixture.DestinationDirectory, Settings);
	ASSERT_TRUE(AdvanceSceneSession(Peer, EAssetImportPhase::Ready));
	ASSERT_TRUE(AdvanceSceneSession(First, EAssetImportPhase::Ready));
	ASSERT_TRUE(First.BeginImport(Fixture.DestinationDirectory, {}));
	ASSERT_TRUE(AdvanceSceneSession(First, EAssetImportPhase::Preparing));

	ASSERT_TRUE(Peer.BeginImport(Fixture.DestinationDirectory, {}));
	// The editor host advances all submitted tasks on every tick.
	ASSERT_TRUE(AdvanceSceneSession(First, EAssetImportPhase::Completed));
	ASSERT_TRUE(AdvanceSceneSession(Peer, EAssetImportPhase::Completed));
	const bool FirstWon = !First.GetReport().ImportedPackages.empty();
	const auto& Winner = FirstWon ? First.GetReport() : Peer.GetReport();
	const auto& Loser = FirstWon ? Peer.GetReport() : First.GetReport();
	ASSERT_TRUE(Winner) << Winner.Message;
	ASSERT_GT(Winner.ImportedPackages.size(), 1u);
	EXPECT_EQ(Winner.ImportedPackages.size(), Winner.Outputs.size());
	EXPECT_TRUE(Loser.ImportedPackages.empty());
	EXPECT_TRUE(std::ranges::any_of(Loser.Diagnostics, [&](const auto& Diagnostic) {
		return Diagnostic.Category == EImportDiagnosticCategory::Collision &&
			std::ranges::any_of(Winner.ImportedPackages, [&](const auto& Path) {
				return Diagnostic.Message.contains(Path.ToString());
			});
	}));
}

TEST(FSceneImportTests, MissingSourceUsesParserDiagnosticAsSummary)
{
	using namespace Durin;
	const auto Fixture = InitializeFixture("MissingSceneSource");
	FSceneTaskHarness Session(Fixture.Source + ".missing.gltf", Fixture.DestinationDirectory,
		FStaticMeshImportSettings::MakeDurin());
	ASSERT_TRUE(AdvanceSceneSession(Session, EAssetImportPhase::Completed));
	const auto& Report = Session.GetReport();
	EXPECT_FALSE(Report);
	ASSERT_EQ(Report.Diagnostics.size(), 1u);
	const auto& Error = Report.Diagnostics.front();
	EXPECT_EQ(Error.Severity, EImportDiagnosticSeverity::Error);
	EXPECT_EQ(Error.Category, EImportDiagnosticCategory::InvalidSource);
	EXPECT_EQ(Error.SourceIdentity, "root");
	EXPECT_EQ(Error.Phase, "scene-parse");
	EXPECT_FALSE(Error.Message.empty());
	EXPECT_EQ(Report.Message, Error.Message);
}

TEST(FSceneImportTests, GltfIgnoresMetadataUrisAndRequiresReferencedBuffers)
{
	using namespace Durin;
	const auto Fixture = InitializeFixture("MetadataUri", "StaticModelMaterials/PrimitiveProjection.gltf");
	std::ifstream Input(Fixture.Source);
	std::string Source((std::istreambuf_iterator<char>(Input)), {});
	Input.close();
	const auto Root = Source.find('{');
	ASSERT_NE(Root, std::string::npos);
	Source.insert(Root + 1, R"("extras":{"uri":"unrelated.bin"},)");
	ASSERT_TRUE(std::ofstream(Fixture.Source, std::ios::trunc) << Source);

	const auto Missing = ImportSceneForTest(Fixture.Source, Fixture.DestinationDirectory);
	EXPECT_FALSE(Missing);
	EXPECT_TRUE(Missing.Message.contains("Triangle.bin")) << Missing.Message;
	EXPECT_TRUE(Missing.ImportedPackages.empty());
	std::filesystem::copy_file(std::filesystem::path(DURIN_TEST_DATA_DIR) / "StaticModelMaterials/Triangle.bin",
		std::filesystem::path(Fixture.Source).parent_path() / "Triangle.bin");
	const auto Imported = ImportSceneForTest(Fixture.Source, Fixture.DestinationDirectory);
	EXPECT_TRUE(Imported) << Imported.Message;
}

TEST(FSceneImportTests, ChangedPreviewRootStopsPublication)
{
	using namespace Durin;
	const auto Fixture = InitializeFixture("ChangedPreviewRoot");
	FSceneTaskHarness Session(Fixture.Source, Fixture.DestinationDirectory, FStaticMeshImportSettings::MakeDurin());
	ASSERT_TRUE(AdvanceSceneSession(Session, EAssetImportPhase::Ready));
	ASSERT_TRUE(std::ofstream(Fixture.Source, std::ios::app) << " ");
	ASSERT_TRUE(Session.BeginImport(Fixture.DestinationDirectory, {}));
	ASSERT_TRUE(AdvanceSceneSession(Session, EAssetImportPhase::Completed));
	const auto& Report = Session.GetReport();
	EXPECT_FALSE(Report);
	EXPECT_TRUE(Report.ImportedPackages.empty());
	EXPECT_TRUE(std::ranges::contains(Report.Diagnostics, EImportDiagnosticCategory::InvalidSource, &FImportDiagnostic::Category));
}

TEST(FSceneImportTests, MissingOrChangedExternalTextureBlocksConsumers)
{
	using namespace Durin;
	using namespace Durin::AssetForge::Builtins;
	for (bool bRemove : {true, false})
	{
		const auto Fixture = InitializeFixture(bRemove ? "MissingImage" : "ChangedImage", "StaticModelMaterials/DDS.fbx");
		const auto Path = std::filesystem::path(Fixture.Source).parent_path() / "shared.dds";
		ASSERT_TRUE(Testing::WriteTextureDDS(Path, 28, 2, 2, 2, FByteBuffer(20, std::byte{255})));
		FSceneTaskHarness Session(Fixture.Source, Fixture.DestinationDirectory, FStaticMeshImportSettings::MakeDurin());
		ASSERT_TRUE(AdvanceSceneSession(Session, EAssetImportPhase::Ready));
		if (bRemove)
		{
			ASSERT_TRUE(std::filesystem::remove(Path));
		}
		else
		{
			ASSERT_TRUE(Testing::WriteTextureDDS(Path, 28, 2, 2, 2, FByteBuffer(20, std::byte{0})));
		}
		ASSERT_TRUE(Session.BeginImport(Fixture.DestinationDirectory, {}));
		ASSERT_TRUE(AdvanceSceneSession(Session, EAssetImportPhase::Completed));
		const auto& Report = Session.GetReport();
		EXPECT_FALSE(Report);
		EXPECT_TRUE(Report.Message.contains("shared.dds")) << Report.Message;
		const auto Failed = std::ranges::find(Report.Outputs, EImportOutputState::Failed, &FImportOutputSummary::State);
		ASSERT_NE(Failed, Report.Outputs.end());
		EXPECT_TRUE(Failed->Role.starts_with("Texture2D."));
		EXPECT_TRUE(std::ranges::contains(Report.Diagnostics, Failed->StableIdentity, &FImportDiagnostic::OutputIdentity));
		EXPECT_TRUE(std::ranges::contains(Report.Outputs, EImportOutputState::Blocked, &FImportOutputSummary::State));
		for (const auto& Output : Report.Outputs)
			EXPECT_EQ(FindResidentPackage(Output.AssetPath) != nullptr, Output.State == EImportOutputState::Imported);
	}
}

TEST(FSceneImportTests, CancelBeforePublicationReleasesDestinationClaims)
{
	using namespace Durin;
	using namespace Durin::AssetForge::Builtins;
	const auto Fixture = InitializeFixture("AsyncCancel");
	FSceneTaskHarness Peer(Fixture.Source, Fixture.DestinationDirectory,
		FStaticMeshImportSettings::MakeDurin(), {.MeshMode = EAssetImportMeshMode::Combined});
	ASSERT_TRUE(AdvanceSceneSession(Peer, EAssetImportPhase::Ready));
	FSceneTaskHarness Session(Fixture.Source, Fixture.DestinationDirectory,
		FStaticMeshImportSettings::MakeDurin(),
		{.MeshMode = EAssetImportMeshMode::Combined});
	ASSERT_TRUE(AdvanceSceneSession(Session, EAssetImportPhase::Ready));
	ASSERT_TRUE(Session.BeginImport(Fixture.DestinationDirectory, {}));
	ASSERT_TRUE(AdvanceSceneSession(Session, EAssetImportPhase::Preparing));
	ASSERT_GT(Session.GetProgress().Total, 1u);
	ASSERT_TRUE(Peer.BeginImport(Fixture.DestinationDirectory, {}));
	Session.Cancel();
	ASSERT_TRUE(AdvanceSceneSession(Session, EAssetImportPhase::Completed));
	EXPECT_FALSE(Session.GetReport());
	EXPECT_TRUE(Session.GetReport().ImportedPackages.empty());
	EXPECT_TRUE(Session.GetTask()->GetObjects().empty());
	EXPECT_EQ(std::ranges::count(Session.GetReport().Diagnostics, EImportDiagnosticSeverity::Error,
		&FImportDiagnostic::Severity), 1);
	EXPECT_EQ(std::ranges::count(Session.GetReport().Diagnostics, EImportDiagnosticCategory::Canceled,
		&FImportDiagnostic::Category), 1);
	ASSERT_TRUE(AdvanceSceneSession(Peer, EAssetImportPhase::Completed));
	EXPECT_TRUE(Peer.GetReport()) << Peer.GetReport().Message;
}

TEST(FSceneImportTests, CancelAfterPublicationKeepsSuccessAndSkipsRemainingWork)
{
	using namespace Durin;
	using namespace Durin::AssetForge::Builtins;
	const auto Fixture = InitializeFixture("CancelAfterPublication");
	const auto Settings = FStaticMeshImportSettings::MakeDurin();
	FSceneTaskHarness Session(Fixture.Source, Fixture.DestinationDirectory, Settings);
	ASSERT_TRUE(AdvanceSceneSession(Session, EAssetImportPhase::Ready));
	const auto Preview = Session.PreviewOutputs(Fixture.DestinationDirectory);
	ASSERT_TRUE(Session.BeginImport(Fixture.DestinationDirectory, {}));
	const auto Handle = OnAssetPackagesChanged().AddLambda([&](const FPackagePath* Path) {
		if (Path && std::ranges::contains(Preview.Outputs, *Path, &FImportOutputSummary::AssetPath)) Session.Cancel();
	});
	const bool Done = AdvanceSceneSession(Session, EAssetImportPhase::Completed);
	OnAssetPackagesChanged().Remove(Handle);
	ASSERT_TRUE(Done);
	const auto& Report = Session.GetReport();
	EXPECT_FALSE(Report);
	ASSERT_EQ(Report.ImportedPackages.size(), 1u);
	EXPECT_NE(FindResidentPackage(Report.ImportedPackages.front()), nullptr);
	EXPECT_EQ(std::ranges::count(Report.Outputs, EImportOutputState::Skipped,
		&FImportOutputSummary::State), Report.Outputs.size() - 1);
	EXPECT_EQ(std::ranges::count(Report.Diagnostics, EImportDiagnosticCategory::Canceled,
		&FImportDiagnostic::Category), 1);
	const auto Fresh = ImportSceneForTest(Fixture.Source, Fixture.DestinationDirectory, Settings);
	EXPECT_FALSE(Fresh);
	EXPECT_TRUE(Fresh.ImportedPackages.empty());
}

static auto AddUnusedMaterials(const FSceneFixture& Fixture) -> void
{
	std::ifstream Input(Fixture.Source);
	std::string Source((std::istreambuf_iterator<char>(Input)), {});
	Input.close();
	const auto Materials = Source.find("\"materials\"");
	ASSERT_NE(Materials, std::string::npos);
	const auto End = Source.find("\n  ]", Materials);
	ASSERT_NE(End, std::string::npos);
	for (int Index = 0; Index < 17; ++Index)
		Source.insert(End, std::format(R"(,{{"name":"Material{}"}})", Index));
	ASSERT_TRUE(std::ofstream(Fixture.Source, std::ios::trunc) << Source);
}

TEST(FSceneImportTests, IndependentMeshPublishesWhileMaterialDeliveryIsStalled)
{
	using namespace Durin;
	using namespace Durin::AssetForge::Builtins;
	const auto Fixture = InitializeFixture("BranchDelivery", "StaticModelMaterials/PrimitiveProjection.gltf");
	// Fill the material compile window while the mapped branch needs no new shader map.
	AddUnusedMaterials(Fixture);
	std::filesystem::copy_file(std::filesystem::path(DURIN_TEST_DATA_DIR) / "StaticModelMaterials/Triangle.bin",
		std::filesystem::path(Fixture.Source).parent_path() / "Triangle.bin");
	FSceneTaskHarness Session(Fixture.Source, Fixture.DestinationDirectory, FStaticMeshImportSettings::MakeDurin(),
		{.bIncludeUnusedResources = true});
	ASSERT_TRUE(AdvanceSceneSession(Session, EAssetImportPhase::Ready));
	const auto Preview = Session.PreviewOutputs(Fixture.DestinationDirectory);
	const auto One = std::ranges::find(Preview.Materials, "One", &FSceneMaterialPreview::SourceName);
	const auto Zero = std::ranges::find(Preview.Materials, "Zero", &FSceneMaterialPreview::SourceName);
	ASSERT_NE(One, Preview.Materials.end());
	ASSERT_NE(Zero, Preview.Materials.end());
	auto* Package = CreatePackage(MakeAssetPath("/SceneImportTests/BranchParent"));
	auto* Existing = NewObject<DMaterial>(Package, "BranchParent", EObjectFlags::Public | EObjectFlags::Standalone);
	FSceneMaterialImportOptions Options;
	Options.Overrides.push_back({One->StableIdentity,
		{.Mode = ESceneMaterialImportMode::UseExisting, .ExistingMaterialPath = Existing->GetObjectPath()}});
	ASSERT_TRUE(Session.BeginImport(Fixture.DestinationDirectory, Options));
	ASSERT_TRUE(AdvanceSceneSession(Session, EAssetImportPhase::Preparing));
	const auto Independent = MakeAssetPath(Fixture.DestinationDirectory.ToString() + "/Meshes/One");
	const auto Dependent = MakeAssetPath(Fixture.DestinationDirectory.ToString() + "/Meshes/TwoThenZero");
	const auto Physical = FMountPaths::ResolveAssetPath(Zero->AssetPath.GetView());
	ASSERT_TRUE(Physical);
	const auto File = std::filesystem::path(Physical->PhysicalPath.generic_string() + ".dasset");
	std::filesystem::create_directories(File.parent_path());
	ASSERT_TRUE(std::ofstream(File) << "occupied");

	// Drive editor operations but withhold the engine loop's shader result delivery.
	const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
	while (!FindResidentPackage(Independent) && std::chrono::steady_clock::now() < Deadline)
	{
		Session.Tick();
		std::this_thread::yield();
	}
	ASSERT_NE(FindResidentPackage(Independent), nullptr);
	EXPECT_EQ(Session.GetProgress().Phase, EAssetImportPhase::Compiling);
	EXPECT_EQ(FindResidentPackage(Dependent), nullptr);
	ASSERT_TRUE(AdvanceSceneSession(Session, EAssetImportPhase::Completed));
	const auto& Report = Session.GetReport();
	EXPECT_FALSE(Report);
	ASSERT_TRUE(std::ranges::contains(Report.ImportedPackages, Independent));
	const auto& Objects = Session.GetTask()->GetImportResult()->GetImportedObjects();
	EXPECT_EQ(Objects.size(), Report.ImportedPackages.size());
	EXPECT_TRUE(std::ranges::any_of(Objects, [&](auto* Object) {
		return Object->GetPackage() == FindResidentPackage(Independent);
	}));
	EXPECT_FALSE(FindResidentPackage(Zero->AssetPath));
	std::string Contents;
	std::ifstream(File) >> Contents;
	EXPECT_EQ(Contents, "occupied");
	const auto Blocked = std::ranges::find(Report.Outputs, Dependent, &FImportOutputSummary::AssetPath);
	ASSERT_NE(Blocked, Report.Outputs.end());
	EXPECT_EQ(Blocked->State, EImportOutputState::Blocked);
	EXPECT_EQ(FindResidentPackage(Dependent), nullptr);
}

TEST(FSceneImportTests, AsyncSessionReportsImportAndSaveResultsSeparately)
{
	using namespace Durin;
	using namespace Durin::AssetForge;
	using namespace Durin::AssetForge::Builtins;
	const auto Fixture = InitializeFixture("SplitPartial", "StaticModelMaterials/PrimitiveProjection.gltf");
	std::filesystem::copy_file(std::filesystem::path(DURIN_TEST_DATA_DIR) / "StaticModelMaterials/Triangle.bin",
		std::filesystem::path(Fixture.Source).parent_path() / "Triangle.bin");
	FSceneTaskHarness Session(Fixture.Source, Fixture.DestinationDirectory, FStaticMeshImportSettings::MakeDurin(), {});
	ASSERT_TRUE(AdvanceSceneSession(Session, EAssetImportPhase::Ready));
	const auto Preview = Session.PreviewOutputs(Fixture.DestinationDirectory);
	ASSERT_TRUE(Preview.bSucceeded) << Preview.Message;
	ASSERT_EQ(Preview.Outputs.size(), 5u);
	const auto Mesh = std::ranges::find(Preview.Outputs, "StaticMesh", &FImportOutputSummary::Role);
	ASSERT_NE(Mesh, Preview.Outputs.end());
	const auto Physical = FMountPaths::ResolveAssetPath(Mesh->AssetPath.GetView());
	ASSERT_TRUE(Physical);
	auto Access = FPackageFileAccess::TryReadPackage(Physical->PhysicalPath.generic_string() + ".dasset");
	ASSERT_TRUE(Access);
	ASSERT_TRUE(Session.BeginImport(Fixture.DestinationDirectory, {}, FAssetPackageSaveArgs{}));
	ASSERT_TRUE(AdvanceSceneSession(Session, EAssetImportPhase::Completed));
	Access.reset();
	const auto& Result = Session.GetReport();
	ASSERT_TRUE(Result);
	ASSERT_TRUE(Result.SaveResult);
	EXPECT_FALSE(*Result.SaveResult);
	ASSERT_NE(Session.GetTask(), nullptr);
	const auto& Objects = Session.GetTask()->GetObjects();
	ASSERT_EQ(Objects.size(), Result.ImportedPackages.size());
	for (size_t Index = 0; Index < Objects.size(); ++Index)
		EXPECT_EQ(Objects[Index]->GetPackage()->GetPackagePathIdentity(), Result.ImportedPackages[Index]);

	ASSERT_EQ(Result.ImportedPackages.size(), 5u);
	const auto& Batch = *Result.SaveResult;
	ASSERT_EQ(Batch.Outcomes.size(), Result.ImportedPackages.size());
	ASSERT_NE(Batch.FirstFailure(), nullptr);
	EXPECT_EQ(Batch.FirstFailure()->Path, Mesh->AssetPath);
	EXPECT_EQ(Batch.FirstFailure()->Result.State, EPackageWriteState::NotCommitted);
	for (const auto& Row : Batch.Outcomes)
		EXPECT_EQ(IsPackageSaveCommitted(Row.Result), Row.Path != Mesh->AssetPath);
	EXPECT_EQ(std::ranges::count(Result.Outputs, EImportOutputState::Imported, &FImportOutputSummary::State), 5);
	std::vector<DPackage*> Packages;
	for (const auto& Path : Result.ImportedPackages)
	{
		auto* Package = FindResidentPackage(Path);
		ASSERT_NE(Package, nullptr);
		EXPECT_FALSE(Package->IsGraphPrivate());
		EXPECT_EQ(Package->IsDirty(), Path == Mesh->AssetPath);
		if (Package->IsDirty()) Packages.push_back(Package);
	}
	ASSERT_TRUE(SavePackages(Packages));
	for (const auto& Path : Result.ImportedPackages) EXPECT_TRUE(FindPackageExact(Path));
}

TEST(FSceneImportTests, BatchCancellationDrainsSubmittedSavesAndPreservesUnsubmittedPackages)
{
	using namespace Durin;
	using namespace Durin::AssetForge::Builtins;
	const auto Fixture = InitializeFixture("AsyncStagedCancel");
	AddUnusedMaterials(Fixture);
	FSceneTaskHarness Session(Fixture.Source, Fixture.DestinationDirectory,
		FStaticMeshImportSettings::MakeDurin(), {.bIncludeUnusedResources = true});
	ASSERT_TRUE(AdvanceSceneSession(Session, EAssetImportPhase::Ready));
	const auto Preview = Session.PreviewOutputs(Fixture.DestinationDirectory);
	ASSERT_TRUE(Preview.bSucceeded);
	ASSERT_TRUE(Session.BeginImport(Fixture.DestinationDirectory, {}, FAssetPackageSaveArgs{}));
	ASSERT_TRUE(AdvanceSceneSession(Session, EAssetImportPhase::Saving));
	Session.Cancel();
	ASSERT_TRUE(AdvanceSceneSession(Session, EAssetImportPhase::Completed));
	const auto& Result = Session.GetReport();
	ASSERT_TRUE(Result);
	ASSERT_TRUE(Result.SaveResult);
	ASSERT_EQ(Result.ImportedPackages.size(), Preview.Outputs.size());
	ASSERT_EQ(Result.SaveResult->Outcomes.size(), Result.ImportedPackages.size());
	EXPECT_FALSE(Result.SaveResult->Succeeded());
	EXPECT_EQ(Result.SaveResult->FirstFailure(), nullptr);
	EXPECT_FALSE(std::ranges::any_of(Result.Diagnostics, [](const auto& Diagnostic) {
		return Diagnostic.Category == EImportDiagnosticCategory::PersistenceFailure;
	}));
	std::vector<DPackage*> Retry;
	for (const auto& Row : Result.SaveResult->Outcomes)
	{
		auto* Package = FindResidentPackage(Row.Path);
		ASSERT_NE(Package, nullptr);
		if (IsPackageSaveCommitted(Row.Result))
		{
			EXPECT_FALSE(Package->IsDirty());
			const auto Metadata = FindPackageExact(Row.Path).Data;
			ASSERT_TRUE(Metadata);
			EXPECT_TRUE(std::filesystem::is_regular_file(Metadata->PhysicalPath));
			continue;
		}
		ASSERT_TRUE(Row.Result.Error);
		EXPECT_TRUE(Row.Result.Error->Is(AssetWriteErrors::Cancelled));
		EXPECT_TRUE(Package->IsDirty());
		EXPECT_FALSE(FindPackageExact(Row.Path));
		Retry.push_back(Package);
	}
	EXPECT_FALSE(Retry.empty());
	EXPECT_LT(Retry.size(), Result.ImportedPackages.size());
	EXPECT_TRUE(SavePackages(Retry));
}

TEST(FSceneImportTests, AsyncSessionDestructionDrainsPreparation)
{
	using namespace Durin;
	using namespace Durin::AssetForge::Builtins;
	const auto Fixture = InitializeFixture("AsyncDestruction");
	{
		FSceneTaskHarness Session(Fixture.Source, Fixture.DestinationDirectory,
			FStaticMeshImportSettings::MakeDurin(),
			{.MeshMode = EAssetImportMeshMode::Combined});
		Session.Tick();
	}
	EXPECT_TRUE(RunScene(Fixture));
}

TEST(FSceneImportTests, AssetForgePublishesHeterogeneousGraph)
{
	const FSceneFixture Fixture = InitializeFixture("Heterogeneous");
	const auto Imported = RunScene(Fixture);
	ASSERT_TRUE(Imported) << Imported.Message;
	ASSERT_EQ(Imported.Outputs.size(), 3u);
	bool bSawTexture = false;
	for (const auto& Output : Imported.Outputs)
	{
		Durin::DObject* Object = nullptr;
		{
			auto LoadedValue = Durin::LoadObject<Durin::DObject>(Durin::Testing::MakePackageLeafAssetObjectPathForTests(Output.AssetPath), Durin::EObjectLoadFlags::NoWarn);
			Object = LoadedValue;
			EXPECT_TRUE(LoadedValue);
		}
		EXPECT_NE(Object, nullptr);
		if (auto* Material = Durin::Cast<Durin::DMaterial>(Object))
		{
			auto* Parent = Material;
			ASSERT_NE(Parent, nullptr);
			EXPECT_TRUE(Parent->GetPackage()->GetPackagePath().starts_with(Fixture.DestinationDirectory.ToString() + "/Materials/M_"));
			const auto* ImportData = Durin::Cast<Durin::DSceneAssetImportData>(Material->GetAssetImportData());
			ASSERT_TRUE(ImportData);
			EXPECT_EQ(ImportData->OutputIdentity, Output.StableIdentity);
			const auto* Source = ImportData->GetSourceData().FindByRole("source");
			ASSERT_TRUE(Source);
			EXPECT_EQ(Source->Hint, ImportData->SourceIdentity);
			EXPECT_GT(Source->ByteCount, 0u);
			EXPECT_EQ(std::ranges::count_if(Parent->GetExpressionCollection().Expressions,
				[](const auto& Expression) { return Durin::Cast<Durin::DMaterialExpressionTextureSampleParameter2D>(Expression.Get()) != nullptr; }), 1);
			EXPECT_TRUE(Material->GetMaterialCompileStatus().IsCurrent());
			EXPECT_TRUE(Material->GetGameThreadShaderMap());

		}
		if (const auto* Texture = Durin::Cast<Durin::DTexture2D>(Object))
		{
			bSawTexture = true;
			ASSERT_NE(Texture->GetAssetImportData(), nullptr);
			const Durin::FSourceFile* Source = Texture->GetAssetImportData()
				->GetSourceData().FindByRole("source");
			ASSERT_NE(Source, nullptr);
			EXPECT_FALSE(Source->GetContentHash().IsZero());
			EXPECT_NE(Source->GetContentHash(), Texture->GetSource().GetIdentity());
		}
	}
	EXPECT_TRUE(bSawTexture);
	// The family-only geometry route must also retain authored material slots.
	const auto ReimportMesh = Durin::AssetForge::Builtins::ImportStaticMeshForTest(
		Fixture.Source, "/SceneImportTests/ReimportGeometry");
	ASSERT_TRUE(ReimportMesh) << ReimportMesh.Message;
	Durin::DMaterial* Instance = nullptr;
	for (const auto& Output : Imported.Outputs)
	{
		Durin::DObject* Object = nullptr;
		{
			auto LoadedValue = Durin::LoadObject<Durin::DObject>(Durin::Testing::MakePackageLeafAssetObjectPathForTests(Output.AssetPath), Durin::EObjectLoadFlags::NoWarn);
			Object = LoadedValue;
			ASSERT_TRUE(LoadedValue);
		}
		if (auto* Candidate = Durin::Cast<Durin::DMaterial>(Object)) Instance = Candidate;
	}
	ASSERT_NE(Instance, nullptr);
	ASSERT_GT(ReimportMesh.Asset->GetNumMaterialSlots(), 0u);
	ReimportMesh.Asset->SetMaterialSlotDefaultMaterial(0, Instance);
	const auto Slots = std::vector(ReimportMesh.Asset->GetMaterialSlots().begin(), ReimportMesh.Asset->GetMaterialSlots().end());
	Durin::FReimportResult Reimported;
	Durin::FReimportManager::Reimport(*ReimportMesh.Asset, {}, [&](Durin::FReimportResult Result) { Reimported = std::move(Result); });
	Durin::FAssetCompilingManager::Get().FinishCompilationForObject(*ReimportMesh.Asset);
	EXPECT_EQ(Reimported.Status, Durin::EReimportResult::Failed);
	EXPECT_TRUE(std::ranges::equal(ReimportMesh.Asset->GetMaterialSlots(), Slots));

}

TEST(FSceneImportTests, SavedGltfOutputsReloadWithoutSourcesAndRejectEveryReimportRoute)
{
	using namespace Durin;
	using namespace Durin::AssetForge::Builtins;
	const auto Fixture = InitializeFixture("OneTimeReload");
	const auto Initial = ImportSceneForTest(Fixture.Source, Fixture.DestinationDirectory,
		FStaticMeshImportSettings::MakeDurin(), {}, {}, {}, FAssetPackageSaveArgs{});
	ASSERT_TRUE(Initial) << Initial.Message;
	for (const std::string_view Class : {"Durin::DStaticMesh", "Durin::DMaterial", "Durin::DTexture2D"})
		for (const auto& Output : Initial.Outputs)
			if (Output.AssetClassName == Class && FindResidentPackage(Output.AssetPath))
				ASSERT_TRUE(UnloadPackage(Output.AssetPath));
	CollectGarbage(Durin::EObjectFlags::Standalone);
	for (const auto& Output : Initial.Outputs) EXPECT_EQ(FindResidentPackage(Output.AssetPath), nullptr);
	ASSERT_TRUE(std::filesystem::remove(Fixture.Source));
	auto* MeshFactory = Cast<DStaticMeshFactory>(DStaticMeshFactory::StaticClass()->GetDefaultObject());
	auto* TextureFactory = Cast<DTexture2DFactory>(DTexture2DFactory::StaticClass()->GetDefaultObject());
	for (const auto& Output : Initial.Outputs)
	{
		std::optional<Durin::UnifiedError::FError> LoadedError;
		auto Loaded = LoadObject<DObject>(Testing::MakePackageLeafAssetObjectPathForTests(Output.AssetPath), &LoadedError);
		ASSERT_TRUE(Loaded) << (*LoadedError);
		auto* Object = Loaded;
		EXPECT_TRUE(IsOneTimeModelImportedAsset(*Object));
		const auto Capabilities = FReimportManager::GetCapabilities(*Object);
		EXPECT_FALSE(Capabilities.bCanReimport);
		EXPECT_FALSE(Capabilities.bCanReimportFromFile);
		FReimportResult Reimported;
		FReimportManager::Reimport(*Object, {}, [&](auto Result) { Reimported = std::move(Result); });
		EXPECT_EQ(Reimported.Status, EReimportResult::Failed);
		const std::array Files{Fixture.Source};
		FReimportManager::ReimportFromFiles(*Object, Files, {}, [&](auto Result) { Reimported = std::move(Result); });
		EXPECT_EQ(Reimported.Status, EReimportResult::Failed);
		if (auto* Mesh = Cast<DStaticMesh>(Object))
		{
			FAssetCompilingManager::Get().FinishCompilationForObject(*Mesh);
			EXPECT_NE(Mesh->GetRenderData(), nullptr);
			EXPECT_FALSE(MeshFactory->GetReimportCapabilities(*Mesh).bCanReimportFromFile);
			MeshFactory->ReimportFromFiles(*Mesh, Files, [&](auto Result) { Reimported = std::move(Result); });
			EXPECT_EQ(Reimported.Status, EReimportResult::Failed);
			EXPECT_FALSE(ReimportStaticMesh(*Mesh).Message.empty());
			EXPECT_FALSE(ReimportStaticMeshFromFile(*Mesh, "Triangle.obj").Message.empty());
		}
		if (auto* Texture = Cast<DTexture2D>(Object))
		{
			const auto* Data = Cast<DSceneAssetImportData>(Texture->GetAssetImportData());
			ASSERT_TRUE(Data);
			EXPECT_EQ(Data->GetOuter(), Texture);
			EXPECT_EQ(std::filesystem::path(Data->SourceIdentity).filename(), "OneTimeReload.gltf");
			EXPECT_EQ(Data->OutputIdentity, Output.StableIdentity);
			ASSERT_EQ(Data->GetSourceData().Sources.size(), 1u);
			EXPECT_GT(Data->GetSourceData().Sources.front().ByteCount, 0u);
			EXPECT_TRUE(Texture->GetSource().IsValid());
			EXPECT_FALSE(TextureFactory->GetReimportCapabilities(*Texture).bCanReimportFromFile);
			TextureFactory->Reimport(*Texture, [&](auto Result) { Reimported = std::move(Result); });
			EXPECT_EQ(Reimported.Status, EReimportResult::Failed);
			TextureFactory->ReimportFromFiles(*Texture, Files, [&](auto Result) { Reimported = std::move(Result); });
			EXPECT_EQ(Reimported.Status, EReimportResult::Failed);
			EXPECT_FALSE(ReimportTexture2D(*Texture).Message.empty());
			EXPECT_FALSE(ReimportTexture2DFromFile(*Texture, "Red.png").Message.empty());
		}
		if (auto* Material = Cast<DMaterial>(Object))
		{
			auto Properties = Material->GetStaticProperties();
			Properties.bTwoSided = !Properties.bTwoSided;
			ASSERT_TRUE(Material->SetStaticProperties(Properties));
			EXPECT_EQ(Material->GetStaticProperties(), Properties);
			EXPECT_TRUE(Material->GetPackage()->IsDirty());
		}
	}
}

TEST(FSceneImportTests, FbxSharedAndEmbeddedDDSPreserveMipChains)
{
	using namespace Durin;
	using namespace Durin::AssetForge::Builtins;
	const auto Fixture = InitializeFixture("FbxDDS", "StaticModelMaterials/DDS.fbx");
	const auto Path = std::filesystem::path(Fixture.Source).parent_path() / "shared.dds";
	for (bool Malformed : {false, true})
	{
		if (Malformed) std::ofstream(Path) << "DDS ";
		const auto Failed = ImportSceneForTest(Fixture.Source, Fixture.DestinationDirectory);
		EXPECT_FALSE(Failed);
		EXPECT_TRUE(Failed.ImportedPackages.empty());
	}
	ASSERT_TRUE(Testing::WriteTextureDDS(Path, 28, 2, 2, 2, FByteBuffer(20, std::byte{255})));
	const auto Direct = PrepareTexture2DImport(Path.generic_string());
	ASSERT_TRUE(Direct);
	const auto Result = RunScene(Fixture);
	ASSERT_TRUE(Result) << Result.Message;
	ASSERT_TRUE(Result.SaveResult && *Result.SaveResult);
	FCookContext Cook(GetHostCookPlatform(), ECookTargetProfile::Game);
	uint32 Count = 0;
	bool SawExternal = false;
	for (const auto& Output : Result.Outputs)
	{
		if (!Output.Role.starts_with("Texture2D.")) continue;
		++Count;
		auto* Texture = LoadObject<DTexture2D>(Testing::MakePackageLeafAssetObjectPathForTests(Output.AssetPath));
		ASSERT_TRUE(Texture);
		EXPECT_TRUE(IsOneTimeModelImportedAsset(*Texture));
		const auto* Data = Texture->GetAssetImportData();
		ASSERT_TRUE(Data);
		const auto* Receipt = Data->GetSourceData().FindByRole("source");
		ASSERT_TRUE(Receipt);
		EXPECT_TRUE(std::filesystem::path(Receipt->Hint).is_relative());
		EXPECT_EQ(std::filesystem::path(Receipt->Hint).extension(), ".dds");
		EXPECT_EQ(Texture->GetSource().GetIdentity(), Direct->Source.GetIdentity());
		EXPECT_EQ(Texture->GetBuildSettings(), Direct->ResolveSettings({.Usage = Direct->InferUsage()}));
		if (Receipt->DisplayLabel == "shared.dds")
		{
			SawExternal = true;
			EXPECT_EQ(Receipt->GetContentHash(), Direct->ContentHash);
			EXPECT_EQ(Receipt->ByteCount, Direct->ByteCount);
		}
		ASSERT_TRUE(Cook.AddPackage(Texture->GetPackage()));
	}
	EXPECT_EQ(Count, 2u);
	EXPECT_TRUE(SawExternal);
	ASSERT_TRUE(Testing::PublishCookFixture(Cook, Testing::GetTestWorkDirectory() / "FbxDDSCook"));
}

TEST(FSceneImportTests, BistroUsesDDSAlphaWithoutDerivingAnImage)
{
	using namespace Durin;
	using namespace Durin::AssetForge::Builtins;
	const auto Fixture = InitializeFixture("DDSAlpha", "StaticModelMaterials/DDS.fbx");
	const auto Path = std::filesystem::path(Fixture.Source).parent_path() / "shared.dds";
	FByteBuffer Pixels;
	for (int I = 0; I < 5; ++I)
		Pixels.insert(Pixels.end(), {std::byte{210}, std::byte{90}, std::byte{40}, std::byte{10}});
	ASSERT_TRUE(Testing::WriteTextureDDS(Path, 28, 2, 2, 2, Pixels));
	const auto Result = ImportSceneForTest(Fixture.Source, Fixture.DestinationDirectory,
		FStaticMeshImportSettings::MakeDurin(), {.bBistroSurface = true}, {}, {}, {});
	ASSERT_TRUE(Result) << Result.Message;
	EXPECT_EQ(std::ranges::count_if(Result.Outputs, [](const auto& Row) { return Row.Role.starts_with("Texture2D."); }), 2);
	int Masked = 0;
	for (const auto& Row : Result.Outputs)
	{
		if (Row.Role != "Material") continue;
		auto* Material = LoadObject<DMaterial>(Testing::MakePackageLeafAssetObjectPathForTests(Row.AssetPath));
		ASSERT_TRUE(Material);
		if (Material->GetStaticProperties().BlendMode != EMaterialBlendMode::Masked) continue;
		++Masked;
		const auto Roots = Material->CaptureRootInputs();
		const auto& Mask = Roots.Get(EMaterialProperty::MP_OpacityMask).Connection;
		EXPECT_EQ(Mask.OutputIndex, 5);
		EXPECT_EQ(Mask.GetExpressionId(), Roots.Get(EMaterialProperty::MP_BaseColor).Connection.GetExpressionId());
	}
	EXPECT_GE(Masked, 2);
}

TEST(FSceneImportTests, SharedDDSColorAndMaskRolesKeepSeparateTransfersAndFetches)
{
	using namespace Durin;
	using namespace Durin::AssetForge::Builtins;
	const auto Fixture = InitializeFixture("DDSRoles");
	const auto Path = std::filesystem::path(Fixture.Source).parent_path() / "roles.dds";
	ASSERT_TRUE(Testing::WriteTextureDDS(Path, 29, 2, 2, 2, FByteBuffer(20, std::byte{255})));
	const auto Prepared = PrepareTexture2DImport(Path.generic_string());
	ASSERT_TRUE(Prepared);
	using P = EMaterialProperty;
	FImportedSurface Surface;
	auto* Texture = NewObject<DTexture2D>();
	for (const auto Property : {P::MP_Roughness, P::MP_BaseColor, P::MP_Metallic})
	{
		const bool IsColor = Property == P::MP_BaseColor;
		const auto Settings = Prepared->ResolveSettings({.Usage = IsColor ? ETextureUsage::Color : ETextureUsage::DataMask});
		EXPECT_EQ(Settings.bSRGB, IsColor);
		Surface.Values.Get(Property).Literal = IsColor ? FMaterialProgramLiteral{1, 1, 1} : FMaterialProgramLiteral{1};
		Surface.Samples[Property] = {.Texture = Texture, .Usage = Settings.Usage,
			.OutputIndex = static_cast<uint8>(IsColor ? 1 : Property == P::MP_Metallic ? 4 : 3)};
	}
	const auto Recipe = MakeImportedSurfaceRecipe(Surface);
	const auto& Color = Recipe.Outputs.Get(EMaterialProperty::MP_BaseColor).Connection;
	const auto& Metallic = Recipe.Outputs.Get(EMaterialProperty::MP_Metallic).Connection;
	const auto& Roughness = Recipe.Outputs.Get(EMaterialProperty::MP_Roughness).Connection;
	ASSERT_TRUE(Color.IsConnected());
	ASSERT_TRUE(Metallic.IsConnected());
	ASSERT_TRUE(Roughness.IsConnected());
	EXPECT_NE(Color.GetExpressionId(), Metallic.GetExpressionId());
	EXPECT_EQ(Metallic.GetExpressionId(), Roughness.GetExpressionId());
	EXPECT_NE(Metallic.OutputIndex, Roughness.OutputIndex);
}

TEST(FSceneImportTests, GltfDoesNotAdmitFbxDDSEncoding)
{
	using namespace Durin;
	const auto Fixture = InitializeFixture("GltfDDS", "StaticModelMaterials/SharedImageUsage.gltf");
	const auto Directory = std::filesystem::path(Fixture.Source).parent_path();
	std::filesystem::copy_file(std::filesystem::path(DURIN_TEST_DATA_DIR) / "StaticModelMaterials/Triangle.bin",
		Directory / "Triangle.bin");
	std::ifstream Input(Fixture.Source);
	std::string Source((std::istreambuf_iterator<char>(Input)), {});
	Input.close();
	const auto Position = Source.find("Red.png");
	ASSERT_NE(Position, std::string::npos);
	Source.replace(Position, 7, "Red.dds");
	std::ofstream(Fixture.Source, std::ios::trunc) << Source;
	ASSERT_TRUE(Testing::WriteTextureDDS(Directory / "Red.dds", 29, 2, 2, 2, FByteBuffer(20)));
	const auto Result = ImportSceneForTest(Fixture.Source, Fixture.DestinationDirectory);
	EXPECT_FALSE(Result);
	EXPECT_TRUE(Result.ImportedPackages.empty());
}

TEST(FSceneImportTests, CombinedFbxConvertsCentimetersOnceAndAllowsRawUnits)
{
	using namespace Durin;
	using namespace Durin::AssetForge::Builtins;
	const auto Fixture = InitializeFixture("FbxUnits", "StaticModelMaterials/PhongMaterial.fbx");
	const auto Settings = FStaticMeshImportSettings::MakeDurin();
	FAssetImportOptions Options{.MeshMode = EAssetImportMeshMode::Combined, .bCreateMaterials = false,
		.bCreateTextures = false};
	Options.Geometry.UniformScale = 0.0;
	const auto Invalid = ImportSceneForTest(Fixture.Source, Fixture.DestinationDirectory, Settings, Options);
	EXPECT_FALSE(Invalid);
	EXPECT_TRUE(Invalid.ImportedPackages.empty());

	Options.Geometry.UniformScale = 2.0;
	const auto Converted = ImportSceneForTest(Fixture.Source, Fixture.DestinationDirectory, Settings, Options);
	ASSERT_TRUE(Converted) << Converted.Message;
	Options.Geometry = {.bConvertSceneUnit = false};
	const auto Raw = ImportSceneForTest(Fixture.Source, MakeAssetPath("/SceneImportTests/RawFbxUnits"), Settings, Options);
	ASSERT_TRUE(Raw) << Raw.Message;
	const auto LoadMesh = [](const auto& Report) -> DStaticMesh*
	{
		const auto Row = std::ranges::find(Report.Outputs, std::string("StaticMesh"), &FImportOutputSummary::Role);
		return Row == Report.Outputs.end() ? nullptr :
			LoadObject<DStaticMesh>(Testing::MakePackageLeafAssetObjectPathForTests(Row->AssetPath));
	};
	auto* RawMesh = LoadMesh(Raw);
	auto* ConvertedMesh = LoadMesh(Converted);
	ASSERT_NE(RawMesh, nullptr);
	ASSERT_NE(ConvertedMesh, nullptr);
	const auto Before = RawMesh->GetSource().AcquireGeometry();
	const auto After = ConvertedMesh->GetSource().AcquireGeometry();
	ASSERT_TRUE(Before && After);
	ASSERT_EQ((*Before)->Sections.size(), (*After)->Sections.size());
	bool bHasExtent = false;
	for (size_t I = 0; I < (*Before)->Sections.size(); ++I)
	{
		const auto& Source = (*Before)->Sections[I].Positions;
		const auto& Result = (*After)->Sections[I].Positions;
		ASSERT_EQ(Source.size(), Result.size());
		for (size_t V = 0; V < Source.size(); ++V)
		{
			bHasExtent |= glm::length(Source[V]) > 0.0f;
			EXPECT_NEAR(glm::length(Result[V] - Source[V] * 0.02f), 0.0f, 1.e-5f);
		}
	}
	EXPECT_TRUE(bHasExtent);
}

TEST(FSceneImportTests, FbxSplitSharesGeometryAndReloadsAuthoredSections)
{
	using namespace Durin;
	using namespace Durin::AssetForge::Builtins;
	const auto Fixture = InitializeFixture("FbxLayout", "StaticModelMaterials/SharedGeometry.fbx");
	FPackagePath SharedPath;
	{
		FSceneTaskHarness Session(Fixture.Source, Fixture.DestinationDirectory,
			FStaticMeshImportSettings::MakeDurin(), {.MeshMode = EAssetImportMeshMode::Combined});
		ASSERT_TRUE(AdvanceSceneSession(Session, EAssetImportPhase::Ready));
		const auto Preview = Session.PreviewOutputs(Fixture.DestinationDirectory);
		ASSERT_EQ(Preview.SourceMetersPerUnit, 1.0);
		EXPECT_EQ(std::ranges::count(Preview.Outputs, "StaticMesh", &FImportOutputSummary::Role), 1);
		ASSERT_TRUE(Session.SetOptions({.MeshMode = EAssetImportMeshMode::Split,
			.Geometry = {.Pivot = ESceneMeshPivot::BoundsBottomCenter}}));
		ASSERT_TRUE(AdvanceSceneSession(Session, EAssetImportPhase::Ready));
		const auto Layout = Session.GetMeshInstances();
		ASSERT_TRUE(Layout) << Layout.error();
		ASSERT_EQ(Layout->size(), 3u);
		const auto Green = std::ranges::find_if(Preview.Outputs, [](const auto& Row) {
			return Row.AssetPath.GetPackageName() == "M_Green";
		});
		ASSERT_NE(Green, Preview.Outputs.end());
		EXPECT_TRUE(Layout->at(0).MaterialOverrides.empty());
		EXPECT_TRUE(Layout->at(1).MaterialOverrides.empty());
		const auto& Overrides = Layout->at(2).MaterialOverrides;
		ASSERT_EQ(Overrides.size(), 1u);
		EXPECT_EQ(Overrides.front().Slot, 0u);
		EXPECT_EQ(Overrides.front().MaterialIdentity, Green->StableIdentity);
		ASSERT_TRUE(Session.BeginImport(Fixture.DestinationDirectory, {}, FAssetPackageSaveArgs{}));
		ASSERT_TRUE(AdvanceSceneSession(Session, EAssetImportPhase::Completed));
		const auto& Report = Session.GetReport();
		ASSERT_TRUE(Report) << Report.Message;
		ASSERT_TRUE(Report.SaveResult && *Report.SaveResult);
		ASSERT_EQ(std::ranges::count(Report.Outputs, "StaticMesh", &FImportOutputSummary::Role), 2);
		for (const auto& Row : Report.Outputs)
		{
			if (Row.Role != "StaticMesh") continue;
			std::vector<double> Origins;
			for (const auto& Instance : *Layout)
				if (Instance.MeshIdentity == Row.StableIdentity)
					Origins.push_back(Instance.WorldTransform.Translation.x);
			std::ranges::sort(Origins);
			ASSERT_FALSE(Origins.empty());
			EXPECT_DOUBLE_EQ(Origins.front(), 10.5);
			if (Origins.size() == 2)
			{
				EXPECT_DOUBLE_EQ(Origins.back(), 20.5);
				SharedPath = Row.AssetPath;
			}
		}
	}
	ASSERT_TRUE(SharedPath.IsValid());
	ASSERT_TRUE(UnloadPackage(SharedPath));
	CollectGarbage(EObjectFlags::Standalone);
	ASSERT_EQ(FindResidentPackage(SharedPath), nullptr);
	auto* Mesh = LoadObject<DStaticMesh>(Testing::MakePackageLeafAssetObjectPathForTests(SharedPath));
	ASSERT_NE(Mesh, nullptr);
	const auto Geometry = Mesh->GetSource().AcquireGeometry();
	ASSERT_TRUE(Geometry);
	ASSERT_EQ((*Geometry)->Sections.size(), 2u);
	ASSERT_EQ(Mesh->GetNumMaterialSlots(), 2u);
	FAssetCompilingManager::Get().FinishCompilationForObject(*Mesh);
	ASSERT_NE(Mesh->GetRenderData(), nullptr);
	const auto& Sections = Mesh->GetRenderData()->LODResources[0].Sections;
	ASSERT_EQ(Sections.size(), 2u);
	for (uint32 Slot = 0; Slot < 2; ++Slot)
	{
		EXPECT_EQ(Sections[Slot].MaterialSlotIndex, Slot);
		ASSERT_NE(Mesh->GetMaterialSlots()[Slot].DefaultMaterial.Get(), nullptr);
		EXPECT_EQ(Mesh->GetMaterialSlots()[Slot].DefaultMaterial->GetFName(), FName(Slot ? "M_Blue" : "M_Red"));
		EXPECT_EQ((*Geometry)->Sections[Slot].SourceMaterialIndex, Slot ? 2u : 0u);
		EXPECT_FLOAT_EQ((*Geometry)->Sections[Slot].Positions.front().x, -0.5f);
	}
}

TEST(FSceneImportTests, FbxSceneImportRejectsImplicitUpdates)
{
	using namespace Durin;
	using namespace Durin::AssetForge::Builtins;
	const auto Fixture = InitializeFixture("OneTimeFbx", "StaticModelMaterials/PhongMaterial.fbx");
	const auto Imported = ImportSceneForTest(Fixture.Source, Fixture.DestinationDirectory,
		FStaticMeshImportSettings::MakeDurin(),
		{.MeshMode = EAssetImportMeshMode::Combined});
	ASSERT_TRUE(Imported) << Imported.Message;
	EXPECT_FALSE(Imported.ImportedPackages.empty());
	const auto Repeated = ImportSceneForTest(Fixture.Source, Fixture.DestinationDirectory,
		FStaticMeshImportSettings::MakeDurin(),
		{.MeshMode = EAssetImportMeshMode::Combined});
	EXPECT_FALSE(Repeated);
	EXPECT_TRUE(Repeated.ImportedPackages.empty());
	for (const auto& Output : Imported.Outputs)
	{
		auto Loaded = LoadObject<DObject>(Testing::MakePackageLeafAssetObjectPathForTests(Output.AssetPath), Durin::EObjectLoadFlags::NoWarn);
		ASSERT_TRUE(Loaded);
		EXPECT_TRUE(IsOneTimeModelImportedAsset(*Loaded));
		EXPECT_FALSE(FReimportManager::GetCapabilities(*Loaded).bCanReimport);
	}
}

TEST(FSceneImportTests, LegacyStandaloneModelReceiptsRemainReadableWithoutReimport)
{
	using namespace Durin;
	using namespace Durin::AssetForge::Builtins;
	for (const bool bFbx : {false, true})
	{
		const auto Fixture = InitializeFixture(bFbx ? "LegacyFbx" : "LegacyGltf", bFbx
				? "StaticModelMaterials/PhongMaterial.fbx" : "StaticModelMaterials/RenderedOpaqueDataUri.gltf");
		const auto Imported = ImportStaticMeshForTest(Fixture.Source, bFbx ? "/SceneImportTests/LegacyFbxGeometry" : "/SceneImportTests/LegacyGltfGeometry");
		ASSERT_TRUE(Imported) << Imported.Message;
		EXPECT_TRUE(IsOneTimeModelImportedAsset(*Imported.Asset));
		auto* Factory = Cast<DStaticMeshFactory>(DStaticMeshFactory::StaticClass()->GetDefaultObject());
		EXPECT_FALSE(Factory->GetReimportCapabilities(*Imported.Asset).bCanReimport);
		const std::array Files{std::string("Triangle.obj")};
		FReimportResult Result;
		Factory->ReimportFromFiles(*Imported.Asset, Files, [&](auto Value) { Result = std::move(Value); });
		EXPECT_EQ(Result.Status, EReimportResult::Failed);
		EXPECT_FALSE(ReimportStaticMesh(*Imported.Asset).Message.empty());
		EXPECT_TRUE(Imported.Asset->GetAssetImportData()->Validate());
		const auto Path = Imported.Asset->GetPackage()->GetPackagePathIdentity();
		ASSERT_TRUE(UnloadPackage(Path));
		CollectGarbage(Durin::EObjectFlags::Standalone);
		ASSERT_TRUE(std::filesystem::remove(Fixture.Source));
		auto Reloaded = LoadObject<DStaticMesh>(Testing::MakePackageLeafAssetObjectPathForTests(Path), Durin::EObjectLoadFlags::NoWarn);
		ASSERT_TRUE(Reloaded);
		FAssetCompilingManager::Get().FinishCompilationForObject(*Reloaded);
		EXPECT_NE(Reloaded->GetRenderData(), nullptr);
		EXPECT_TRUE(IsOneTimeModelImportedAsset(*Reloaded));

	}
}

TEST(FSceneImportTests, StandaloneMeshReplacementCannotIntroduceGltfOrFbxSources)
{
	using namespace Durin;
	using namespace Durin::AssetForge::Builtins;
	const auto Fixture = InitializeFixture("ReplacementFormats");
	const auto Imported = ImportStaticMeshForTest((std::filesystem::path(DURIN_TEST_DATA_DIR) / "Triangle.obj").generic_string(), "/SceneImportTests/ObjReplacement");
	ASSERT_TRUE(Imported) << Imported.Message;
	auto* Factory = Cast<DStaticMeshFactory>(DStaticMeshFactory::StaticClass()->GetDefaultObject());
	EXPECT_TRUE(Factory->GetReimportCapabilities(*Imported.Asset).bCanReimport);
	for (const auto* Source : {"replacement.GLTF", "replacement.GLB", "replacement.FBX"})
	{
		const std::array Files{std::string(Source)};
		FReimportResult Result;
		Factory->ReimportFromFiles(*Imported.Asset, Files, [&](auto Value) { Result = std::move(Value); });
		EXPECT_EQ(Result.Status, EReimportResult::Failed);
		EXPECT_FALSE(ReimportStaticMeshFromFile(*Imported.Asset, Source).Message.empty());
	}
	const auto Dialogs = Factory->GetSourceFileDialogs(*Imported.Asset);
	ASSERT_EQ(Dialogs.size(), 1u);
	EXPECT_EQ(Dialogs.front().Pattern.find("*.fbx"), std::string::npos);
	EXPECT_EQ(Dialogs.front().Pattern.find("*.gltf"), std::string::npos);
}

TEST(FSceneImportTests, SourceTransformsMaskFactorAndTexturelessEmissiveArePublished)
{
	using namespace Durin;
	const auto Fixture = InitializeFixture("SourceValues");
	std::ifstream Input(Fixture.Source);
	std::string Source((std::istreambuf_iterator<char>(Input)), {});
	Input.close();
	const auto Replace = [&](std::string_view Old, std::string_view New) {
		const auto Position = Source.find(Old);
		if (Position == std::string::npos) return false;
		Source.replace(Position, Old.size(), New);
		return true;
	};
	ASSERT_TRUE(Replace("\"baseColorTexture\": {\"index\": 0}",
		R"("baseColorTexture": {"index":0,"texCoord":1,"extensions":{"KHR_texture_transform":{"offset":[0.25,0.5],"scale":[2,3],"rotation":0.4}}})"));
	ASSERT_TRUE(Replace("[0.5, 0.75, 0.25, 1.0]", "[0.5, 0.75, 0.25, 0.4]"));
	ASSERT_TRUE(Replace("\"textures\": [{\"source\": 0}]",
		R"("samplers":[{"minFilter":9728,"magFilter":9728,"wrapS":33071,"wrapT":33648}],"textures":[{"source":0,"sampler":0}])"));
	ASSERT_TRUE(Replace("\"pbrMetallicRoughness\":", "\"alphaMode\":\"MASK\",\"emissiveFactor\":[2,3,4],\"pbrMetallicRoughness\":"));
	std::ofstream OutputFile(Fixture.Source, std::ios::trunc);
	OutputFile << Source;
	OutputFile.close();
	const auto Imported = RunScene(Fixture);
	ASSERT_TRUE(Imported) << Imported.Message;
	DMaterial* Instance = nullptr;
	for (const auto& Output : Imported.Outputs)
		if (Output.Role == "Material")
			{
				auto LoadedValue = LoadObject<DMaterial>(Testing::MakePackageLeafAssetObjectPathForTests(Output.AssetPath), Durin::EObjectLoadFlags::NoWarn);
				Instance = LoadedValue;
				ASSERT_TRUE(LoadedValue);
			}
	ASSERT_NE(Instance, nullptr);
	FResolvedMaterialParameter Parameter;
	const auto Resolve = [&](FName Name) {
		const auto* Definition = Instance->FindParameterDefinition(Name);
		return Definition && Instance->ResolveParameterValueByInfo(Definition->GetParameterInfo(), Parameter);
	};
	ASSERT_TRUE(Resolve("BaseColorTexture"));
	EXPECT_EQ(Parameter.Value.GetTexture().SamplerSource, ESamplerSourceMode::FromTextureAsset);
	auto* Texture = Cast<DTexture2D>(Parameter.Value.GetTexture().Texture.Get());
	ASSERT_TRUE(Texture);
	EXPECT_EQ(Texture->Filter, ETextureFilter::NearestNoMip);
	EXPECT_EQ(Texture->AddressX, ETextureAddress::Clamp);
	EXPECT_EQ(Texture->AddressY, ETextureAddress::Mirror);
	ASSERT_TRUE(Resolve("BaseColorUVChannel"));
	EXPECT_EQ(Parameter.Value.GetScalar(), 1);
	ASSERT_TRUE(Resolve("BaseColorUVScale"));
	EXPECT_EQ(FVector2(Parameter.Value.GetVector4()), FVector2(2, 3));
	ASSERT_TRUE(Resolve("BaseColorUVOffset"));
	EXPECT_EQ(FVector2(Parameter.Value.GetVector4()), FVector2(.25, .5));
	ASSERT_TRUE(Resolve("BaseColorUVRotation"));
	EXPECT_FLOAT_EQ(Parameter.Value.GetScalar(), .4f);
	const auto CheckRotation = [&]<class T>() {
		for (const auto& Expression : Instance->GetExpressionCollection().Expressions)
			if (const auto* Operation = Cast<T>(Expression.Get()))
				if (const auto* Angle = Cast<DMaterialExpressionParameter>(Operation->Input.Expression.Get());
					Angle && Angle->Metadata.Name == FName("BaseColorUVRotation"))
				{
					EXPECT_FLOAT_EQ(Operation->Period, 0.f);
					return;
				}
		FAIL() << "Missing trigonometric node connected to the imported rotation";
	};
	CheckRotation.operator()<DMaterialExpressionSine>();
	CheckRotation.operator()<DMaterialExpressionCosine>();
	ASSERT_TRUE(Resolve("OpacityMask"));
	EXPECT_FLOAT_EQ(Parameter.Value.GetScalar(), .4f);
	ASSERT_TRUE(Resolve("Emissive"));
	EXPECT_EQ(FVector3(Parameter.Value.GetVector4()), FVector3(2, 3, 4));
	EXPECT_EQ(Instance->FindParameterDefinition("EmissiveTexture"), nullptr);
	EXPECT_EQ(Instance->FindParameterDefinition("Opacity"), nullptr);
}

TEST(FSceneImportTests, PackedSourceChannelsPublishOneLinearSampleOwner)
{
	using namespace Durin;
	const auto Fixture = InitializeFixture("PackedChannels");
	std::ifstream Input(Fixture.Source);
	std::string Source((std::istreambuf_iterator<char>(Input)), {});
	Input.close();
	const std::string TextureField = "\"baseColorTexture\": {\"index\": 0}";
	const auto TexturePosition = Source.find(TextureField);
	ASSERT_NE(TexturePosition, std::string::npos);
	Source.replace(TexturePosition, TextureField.size(), "\"metallicRoughnessTexture\": {\"index\": 0}");
	const auto MaterialPosition = Source.find("\"pbrMetallicRoughness\":");
	ASSERT_NE(MaterialPosition, std::string::npos);
	Source.insert(MaterialPosition, "\"occlusionTexture\": {\"index\": 0}, ");
	std::ofstream OutputFile(Fixture.Source, std::ios::trunc);
	OutputFile << Source;
	OutputFile.close();
	const auto Imported = RunScene(Fixture);
	ASSERT_TRUE(Imported) << Imported.Message;
	DMaterial* Instance = nullptr;
	uint32 TextureCount = 0;
	for (const auto& Output : Imported.Outputs)
	{
		if (Output.AssetClassName == "Durin::DTexture2D") ++TextureCount;
		if (Output.Role == "Material")
		{
			Instance = LoadObject<DMaterial>(Testing::MakePackageLeafAssetObjectPathForTests(Output.AssetPath));
			ASSERT_NE(Instance, nullptr);
			const auto Entry = FindPackageExact(Output.AssetPath);
			ASSERT_TRUE(Entry);
			const auto Package = ReadAssetPackageInventory(Entry->PhysicalPath, Output.AssetPath);
			ASSERT_TRUE(Package);
			const auto& Body = Instance->GetExpressionCollection().Expressions;
			for (const auto& Object : Package->Exports)
			{
				if (!Object.ClassName.starts_with("Durin::DMaterialExpression")) continue;
				EXPECT_NE(Object.ClassName, "Durin::DMaterialExpressionMaterialOutput");
				EXPECT_TRUE(std::ranges::any_of(Body, [&](const auto& Expression) {
					return Expression->GetName() == Object.ObjectName;
				})) << Object.ObjectPath;
			}
		}
	}
	ASSERT_NE(Instance, nullptr);
	EXPECT_EQ(TextureCount, 1u);
	const auto* Parent = Instance;
	ASSERT_NE(Parent, nullptr);
	EXPECT_EQ(std::ranges::count_if(Parent->GetExpressionCollection().Expressions,
		[](const auto& Expression) { return Cast<DMaterialExpressionTextureSampleParameter2D>(Expression.Get()) != nullptr; }), 1);
	const auto& Outputs = Parent->CaptureRootInputs();
	EXPECT_EQ(Outputs.Get(EMaterialProperty::MP_Metallic).Connection.GetExpressionId(), Outputs.Get(EMaterialProperty::MP_Roughness).Connection.GetExpressionId());
	EXPECT_EQ(Outputs.Get(EMaterialProperty::MP_Metallic).Connection.GetExpressionId(), Outputs.Get(EMaterialProperty::MP_AmbientOcclusion).Connection.GetExpressionId());
	EXPECT_EQ(Outputs.Get(EMaterialProperty::MP_Metallic).Connection.OutputIndex, 4);
	EXPECT_EQ(Outputs.Get(EMaterialProperty::MP_Roughness).Connection.OutputIndex, 3);
	EXPECT_EQ(Outputs.Get(EMaterialProperty::MP_AmbientOcclusion).Connection.OutputIndex, 2);
	EXPECT_EQ(Instance->GetParameterDefinitions().size(), 2u);
	const auto* ImportData = Cast<DSceneAssetImportData>(Instance->GetAssetImportData());
	ASSERT_TRUE(ImportData);
	EXPECT_FALSE(ImportData->OutputIdentity.empty());
	DTexture* Texture = nullptr;
	ASSERT_TRUE(Instance->GetTextureParameterValue(Durin::AssetForge::Builtins::MaterialParameters::MetallicTextureName(), Texture));
	ASSERT_NE(Texture, nullptr);
	ASSERT_NE(Cast<DTexture2D>(Texture), nullptr);
	EXPECT_EQ(Cast<DTexture2D>(Texture)->GetUsage(), ETextureUsage::DataMask);
}

TEST(FSceneImportTests, ExplicitParentsReuseAcrossDestinationsAndAcceptGraphEdits)
{
	using namespace Durin;
	using namespace Durin::AssetForge::Builtins;
	const auto Fixture = InitializeFixture("ParentReuse");
	const auto First = RunScene(Fixture);
	ASSERT_TRUE(First) << First.Message;
	DMaterial* Instance = nullptr;
	for (const auto& Output : First.Outputs)
		if (Output.Role == "Material")
			{
				auto LoadedValue = LoadObject<DMaterial>(Testing::MakePackageLeafAssetObjectPathForTests(Output.AssetPath), Durin::EObjectLoadFlags::NoWarn);
				Instance = LoadedValue;
				ASSERT_TRUE(LoadedValue);
			}
	ASSERT_NE(Instance, nullptr);
	auto* Parent = Instance;
	ASSERT_NE(Parent, nullptr);
	const auto* Color = Parent->FindParameterDefinition(MaterialParameters::BaseColorName());
	ASSERT_NE(Color, nullptr);
	const auto ColorId = Color->Id;
	EXPECT_NE(ColorId, MaterialParameters::GetPBRParameterId("BaseColor"));
	const bool bWasDirty = Parent->GetPackage()->IsDirty();
	FSceneMaterialImportOptions Options;
	Options.Default = {ESceneMaterialImportMode::CreateInstances, Parent->GetObjectPath()};
	auto Second = ImportSceneForTest(Fixture.Source, MakeAssetPath("/SceneImportTests/Second"),
		FStaticMeshImportSettings::MakeDurin(),
		{.MeshMode = EAssetImportMeshMode::Combined}, Options, {}, {});
	ASSERT_TRUE(Second) << Second.Message;
	for (const auto& Output : Second.Outputs)
		if (Output.Role == "MaterialInstance")
		{
			DMaterialInstance* Reused = nullptr;
			{
				auto LoadedValue = LoadObject<DMaterialInstance>(Testing::MakePackageLeafAssetObjectPathForTests(Output.AssetPath), Durin::EObjectLoadFlags::NoWarn);
				Reused = LoadedValue;
				ASSERT_TRUE(LoadedValue);
			}
			EXPECT_EQ(Reused->GetParent(), Parent);
			EXPECT_FALSE(Reused->HasLocalParameterValueByInfo({.Name = MaterialParameters::BaseColorName()}));
			FResolvedMaterialParameter Value;
			ASSERT_TRUE(Reused->ResolveParameterValueByInfo(Color->GetParameterInfo(), Value));
			EXPECT_EQ(Value.Value, Color->Value);
		}
	EXPECT_EQ(Parent->GetPackage()->IsDirty(), bWasDirty);
	EXPECT_FALSE(Parent->GetPackage()->IsDirty());
	const auto Original = Parent->CaptureRootInputs();
	const auto ApplyOutputs = [&](const FMaterialRootInputs& Outputs) {
		std::vector<DMaterialExpression*> Expressions;
		for (const auto& Expression : Parent->GetExpressionCollection().Expressions) Expressions.push_back(Expression.Get());
		return Parent->SetMaterialExpressions(Expressions, Outputs);
	};
	const auto PendingPath = MakeAssetPath("/SceneImportTests/ParentEditedDuringImport");
	FSceneTaskHarness Pending(Fixture.Source, PendingPath, FStaticMeshImportSettings::MakeDurin(),
		{.MeshMode = EAssetImportMeshMode::Combined});
	ASSERT_TRUE(AdvanceSceneSession(Pending, EAssetImportPhase::Ready));
	ASSERT_TRUE(Pending.BeginImport(PendingPath, Options));
	ASSERT_TRUE(AdvanceSceneSession(Pending, EAssetImportPhase::Preparing));
	auto Changed = Original;
	Changed.Get(EMaterialProperty::MP_AmbientOcclusion).SetConstant({.3f});
	const auto ExpectedBindings = CaptureMaterialOutputBindings(Changed);
	ASSERT_TRUE(ApplyOutputs(Changed));
	ASSERT_TRUE(AdvanceSceneSession(Pending, EAssetImportPhase::Completed));
	const auto& PendingReport = Pending.GetReport();
	ASSERT_TRUE(PendingReport) << PendingReport.Message;
	EXPECT_EQ(CaptureMaterialOutputBindings(*Parent), ExpectedBindings);
	auto Restored = Parent->CaptureRootInputs();
	auto& AO = Restored.Get(EMaterialProperty::MP_AmbientOcclusion);
	AO.Constant = Original.Get(EMaterialProperty::MP_AmbientOcclusion).Constant;
	AO.UseConstant = Original.Get(EMaterialProperty::MP_AmbientOcclusion).UseConstant;
	ASSERT_TRUE(ApplyOutputs(Restored));
}

TEST(FSceneImportTests, RepeatedGltfImportRejectsOccupiedOutputsAndPreservesEdits)
{
	using namespace Durin;
	using namespace Durin::AssetForge::Builtins;
	const auto Fixture = InitializeFixture("PreserveEdits");
	const auto First = RunScene(Fixture);
	DMaterial* Material = nullptr;
	DStaticMesh* Mesh = nullptr;
	for (const auto& Output : First.Outputs)
	{
		auto* Object = LoadObject<DObject>(Testing::MakePackageLeafAssetObjectPathForTests(Output.AssetPath));
		if (auto* Value = Cast<DMaterial>(Object)) Material = Value;
		if (auto* Value = Cast<DStaticMesh>(Object)) Mesh = Value;
	}
	ASSERT_NE(Material, nullptr);
	ASSERT_NE(Mesh, nullptr);
	const auto* ColorDefinition = Material->FindParameterDefinition(MaterialParameters::BaseColorName());
	ASSERT_NE(ColorDefinition, nullptr);
	ASSERT_TRUE(Material->SetParameterValueByInfo(ColorDefinition->GetParameterInfo(), FMaterialParameterValue::MakeVector4({.2, .3, .4, 0})));
	auto Properties = Material->GetStaticProperties();
	Properties.bTwoSided = true;
	ASSERT_TRUE(Material->SetStaticProperties(Properties));
	FTopLevelAssetPath CustomPath;
	ASSERT_TRUE(FTopLevelAssetPath::TryCreate(MakeAssetPath("/SceneImportTests/Custom/PreservedBinding"), "PreservedBinding", CustomPath));
	std::string CreatedError;
	Durin::FFeedbackContext CreatedFeedback({}, [&](Durin::ELogLevel Level, std::string_view Message) {
		if (Level >= Durin::ELogLevel::Error) { if (!CreatedError.empty()) CreatedError += "\n"; CreatedError += Message; }
	});
	const auto Created = ([&] { Durin::FScopedFeedbackContext Scope(*(&CreatedFeedback)); const auto& PackagePath = (CustomPath).GetPackagePath(); const auto Text = PackagePath.ToString(); return Durin::IAssetTools::Get().CreateAsset((CustomPath).GetAssetName(), Text.substr(0, Text.find_last_of('/')), DMaterialInstanceConstant::StaticClass(), nullptr); }());
	ASSERT_TRUE(Created) << CreatedError;
	auto* Custom = Cast<DMaterialInstanceConstant>(Created);
	ASSERT_NE(Custom, nullptr);
	ASSERT_TRUE(Custom->SetParentEditorOnly(Material));
	FAssetCompilingManager::Get().FinishAllCompilation();
	ASSERT_TRUE(SavePackage(Custom->GetPackage()));
	Mesh->SetMaterialSlotDefaultMaterial(0, Custom);
	DTexture* PreviousTexture = nullptr;
	ASSERT_TRUE(Material->GetTextureParameterValue(MaterialParameters::BaseColorTextureName(), PreviousTexture));
	const auto MaterialPath = Material->GetPackage()->GetPackagePathIdentity();
	const auto MeshPath = Mesh->GetPackage()->GetPackagePathIdentity();
	const auto Revision = Material->GetMaterialContentRevision();
	const auto Reimport = ImportSceneForTest(Fixture.Source, Fixture.DestinationDirectory,
		FStaticMeshImportSettings::MakeDurin(),
		{.MeshMode = EAssetImportMeshMode::Combined});
	EXPECT_FALSE(Reimport);
	EXPECT_TRUE(Reimport.ImportedPackages.empty());
	EXPECT_EQ(Material->GetMaterialContentRevision(), Revision);
	EXPECT_EQ(LoadObject<DMaterial>(Testing::MakePackageLeafAssetObjectPathForTests(MaterialPath)), Material);
	EXPECT_EQ(LoadObject<DStaticMesh>(Testing::MakePackageLeafAssetObjectPathForTests(MeshPath)), Mesh);
	EXPECT_EQ(Mesh->GetMaterialSlots()[0].DefaultMaterial.Get(), Custom);
	DTexture* CurrentTexture = nullptr;
	ASSERT_TRUE(Material->GetTextureParameterValue(MaterialParameters::BaseColorTextureName(), CurrentTexture));
	EXPECT_EQ(CurrentTexture, PreviousTexture);
	EXPECT_TRUE(Material->GetStaticProperties().bTwoSided);
}

TEST(FSceneImportTests, MaterialPreviewShowsPlanningConflictForOutputWithSourceDiagnostic)
{
	using namespace Durin;
	using namespace Durin::AssetForge::Builtins;
	const auto Fixture = InitializeFixture("CrossPhaseMaterialConflict");
	const auto Settings = FStaticMeshImportSettings::MakeDurin();
	std::string MaterialId;
	{
		FSceneImportPreview Original(Fixture.Source, Fixture.DestinationDirectory, Settings);
		ASSERT_TRUE(AdvanceSceneSession(Original, EAssetImportPhase::Ready));
		const auto Preview = Original.PreviewOutputs(Fixture.DestinationDirectory);
		ASSERT_TRUE(Preview.bSucceeded) << Preview.Message;
		ASSERT_EQ(Preview.Materials.size(), 1u);
		MaterialId = Preview.Materials.front().StableIdentity;
	}

	// The glTF reader uses an unsupported optional extension's name as the diagnostic subject.
	std::ifstream Input(Fixture.Source);
	std::string Source((std::istreambuf_iterator<char>(Input)), {});
	Input.close();
	const auto Root = Source.find('{');
	ASSERT_NE(Root, std::string::npos);
	Source.insert(Root + 1, std::format(R"("extensionsUsed":["{}"],)", MaterialId));
	ASSERT_TRUE(std::ofstream(Fixture.Source, std::ios::trunc) << Source);

	FSceneImportPreview Session(Fixture.Source, Fixture.DestinationDirectory, Settings);
	ASSERT_TRUE(AdvanceSceneSession(Session, EAssetImportPhase::Ready));
	const auto& SourceDiagnostics = Session.GetReport().Diagnostics;
	const auto Warning = std::ranges::find(SourceDiagnostics, MaterialId, &FImportDiagnostic::OutputIdentity);
	ASSERT_NE(Warning, SourceDiagnostics.end());
	ASSERT_EQ(Warning->Severity, EImportDiagnosticSeverity::Warning);

	const auto Preview = Session.PreviewOutputs(Fixture.DestinationDirectory,
		{.Default = {.Mode = ESceneMaterialImportMode::CreateInstances}});
	ASSERT_FALSE(Preview.bSucceeded);
	ASSERT_EQ(Preview.Materials.size(), 1u);
	ASSERT_GT(Preview.Diagnostics.size(), SourceDiagnostics.size());
	const auto All = std::span(Preview.Diagnostics);
	EXPECT_TRUE(std::ranges::equal(All.first(SourceDiagnostics.size()), SourceDiagnostics));
	const auto Planning = All.subspan(SourceDiagnostics.size());
	const auto Conflict = std::ranges::find(Planning, MaterialId, &FImportDiagnostic::OutputIdentity);
	ASSERT_NE(Conflict, Planning.end());
	ASSERT_EQ(Conflict->Severity, EImportDiagnosticSeverity::Error);
	EXPECT_EQ(Conflict->Category, EImportDiagnosticCategory::InvalidPlan);
	const auto& Row = Preview.Materials.front();
	EXPECT_EQ(Row.StableIdentity, MaterialId);
	EXPECT_FALSE(Row.bCompatible);
	EXPECT_NE(Row.Message, Warning->Message);
	EXPECT_EQ(Row.Message, Conflict->Message);
}

TEST(FSceneImportTests, PerMaterialOverridesMissingParentsAndTypeChangesAreExplicit)
{
	using namespace Durin;
	using namespace Durin::AssetForge::Builtins;
	const auto Fixture = InitializeFixture("MixedModes", "MultiSection.gltf");
	const auto First = RunScene(Fixture);
	DMaterial* Parent = nullptr;
	for (const auto& Output : First.Outputs)
		if (Output.Role == "Material") Parent = LoadObject<DMaterial>(Testing::MakePackageLeafAssetObjectPathForTests(Output.AssetPath));
	ASSERT_NE(Parent, nullptr);
	const auto Destination = MakeAssetPath("/SceneImportTests/MixedOutput");
	FSceneTaskHarness Session(Fixture.Source, Destination, FStaticMeshImportSettings::MakeDurin(),
		{.MeshMode = EAssetImportMeshMode::Combined});
	ASSERT_TRUE(AdvanceSceneSession(Session, EAssetImportPhase::Ready));
	auto Preview = Session.PreviewOutputs(Destination);
	ASSERT_TRUE(Preview.bSucceeded) << Preview.Message;
	ASSERT_EQ(Preview.Materials.size(), 2u);
	FSceneMaterialImportOptions Options;
	Options.Default.Mode = ESceneMaterialImportMode::CreateInstances;
	auto InvalidOptions = Options;
	InvalidOptions.Overrides.push_back({Preview.Materials[1].StableIdentity, {ESceneMaterialImportMode::UseExisting}});
	auto Rejected = ImportSceneForTest(Fixture.Source, Destination,
		FStaticMeshImportSettings::MakeDurin(),
		{.MeshMode = EAssetImportMeshMode::Combined}, InvalidOptions, {}, {});
	EXPECT_FALSE(Rejected);
	EXPECT_TRUE(Rejected.ImportedPackages.empty());
	for (const auto& Output : Rejected.Outputs) EXPECT_FALSE(FindPackageExact(Output.AssetPath));
	const auto InvalidPreview = Session.PreviewOutputs(Destination, InvalidOptions);
	ASSERT_FALSE(InvalidPreview.bSucceeded);
	ASSERT_EQ(InvalidPreview.Materials.size(), 2u);
	EXPECT_NE(InvalidPreview.Materials[0].Message, InvalidPreview.Materials[1].Message);
	EXPECT_EQ(InvalidPreview.Message, InvalidPreview.Materials[0].Message);
	EXPECT_EQ(Rejected.Message, InvalidPreview.Message);
	EXPECT_EQ(InvalidPreview.Diagnostics, Rejected.Diagnostics);
	for (const auto& Row : InvalidPreview.Materials)
	{
		EXPECT_FALSE(Row.bCompatible);
		const auto Error = std::ranges::find_if(Rejected.Diagnostics, [&](const FImportDiagnostic& Diagnostic) {
			return Diagnostic.Category == EImportDiagnosticCategory::InvalidPlan && Diagnostic.OutputIdentity == Row.StableIdentity;
		});
		ASSERT_NE(Error, Rejected.Diagnostics.end());
		EXPECT_FALSE(Error->Message.empty());
		EXPECT_EQ(Row.Message, Error->Message);
	}
	Options.Default.ParentMaterialPath = Parent->GetObjectPath();
	Options.Overrides.push_back({Preview.Materials[0].StableIdentity, {ESceneMaterialImportMode::CreateMaterials}});
	Preview = Session.PreviewOutputs(Destination, Options);
	ASSERT_TRUE(Preview.bSucceeded) << Preview.Message;
	EXPECT_TRUE(Preview.Materials[0].AssetPath.GetPackageName().starts_with("M_"));
	EXPECT_TRUE(Preview.Materials[1].AssetPath.GetPackageName().starts_with("MI_"));
	auto DuplicateOptions = Options;
	DuplicateOptions.Overrides.push_back(Options.Overrides.front());
	const auto Duplicate = Session.PreviewOutputs(Destination, DuplicateOptions);
	EXPECT_FALSE(Duplicate.bSucceeded);
	EXPECT_NE(Duplicate.Message.find("duplicate"), std::string::npos);
	ASSERT_TRUE(Session.BeginImport(Destination, Options));
	ASSERT_TRUE(AdvanceSceneSession(Session, EAssetImportPhase::Completed));
	const auto& Imported = Session.GetReport();
	ASSERT_TRUE(Imported) << Imported.Message;
	ASSERT_EQ(Imported.Outputs.size(), Preview.Outputs.size());
	for (size_t Index = 0; Index < Preview.Outputs.size(); ++Index)
	{
		EXPECT_EQ(Imported.Outputs[Index].StableIdentity, Preview.Outputs[Index].StableIdentity);
		EXPECT_EQ(Imported.Outputs[Index].AssetPath, Preview.Outputs[Index].AssetPath);
	}
	EXPECT_EQ(std::ranges::count(Imported.Outputs, "Material", &Durin::FImportOutputSummary::Role), 1);
	EXPECT_EQ(std::ranges::count(Imported.Outputs, "MaterialInstance", &Durin::FImportOutputSummary::Role), 1);
	const auto Repeated = ImportSceneForTest(Fixture.Source, Destination,
		FStaticMeshImportSettings::MakeDurin(),
		{.MeshMode = EAssetImportMeshMode::Combined});
	EXPECT_FALSE(Repeated);
	EXPECT_TRUE(Repeated.ImportedPackages.empty());
}

TEST(FSceneImportTests, DuplicateSourceNamesDoNotPermitImplicitGltfUpdates)
{
	using namespace Durin;
	const auto Fixture = InitializeFixture("DuplicateSlotNames", "MultiSection.gltf");
	std::ifstream Input(Fixture.Source);
	std::string Source((std::istreambuf_iterator<char>(Input)), {});
	Input.close();
	const auto Name = Source.find("\"Blue\"");
	ASSERT_NE(Name, std::string::npos);
	Source.replace(Name, 6, "\"Red\"");
	std::ofstream(Fixture.Source, std::ios::trunc) << Source;
	const auto First = RunScene(Fixture);
	DStaticMesh* Mesh = nullptr;
	FPackagePath MeshPath;
	for (const auto& Output : First.Outputs)
		if (Output.Role == "StaticMesh")
		{
			MeshPath = Output.AssetPath;
			Mesh = LoadObject<DStaticMesh>(Testing::MakePackageLeafAssetObjectPathForTests(MeshPath));
		}
	ASSERT_NE(Mesh, nullptr);
	ASSERT_EQ(Mesh->GetMaterialSlots().size(), 2u);
	auto* FirstMaterial = Mesh->GetMaterialSlots()[0].DefaultMaterial.Get();
	auto* SecondMaterial = Mesh->GetMaterialSlots()[1].DefaultMaterial.Get();
	ASSERT_NE(FirstMaterial, SecondMaterial);
	Mesh->SetMaterialSlotDefaultMaterial(0, SecondMaterial);
	Mesh->SetMaterialSlotDefaultMaterial(1, FirstMaterial);
	const auto Reimport = Durin::Testing::ImportSceneForTest(Fixture.Source, Fixture.DestinationDirectory,
		FStaticMeshImportSettings::MakeDurin(),
		{.MeshMode = Durin::AssetForge::Builtins::EAssetImportMeshMode::Combined});
	EXPECT_FALSE(Reimport);
	EXPECT_TRUE(Reimport.ImportedPackages.empty());
	Mesh = LoadObject<DStaticMesh>(Testing::MakePackageLeafAssetObjectPathForTests(MeshPath));
	ASSERT_NE(Mesh, nullptr);
	EXPECT_EQ(Mesh->GetMaterialSlots()[0].DefaultMaterial.Get(), SecondMaterial);
	EXPECT_EQ(Mesh->GetMaterialSlots()[1].DefaultMaterial.Get(), FirstMaterial);
}

TEST(FSceneImportTests, InstanceParentsReportPartialMappingsAndRejectEmptyMatches)
{
	using namespace Durin;
	using namespace Durin::AssetForge::Builtins;
	const auto Fixture = InitializeFixture("PartialParent", "StaticModelMaterials/ImportedPbrContract.gltf");
	for (const auto* File : {"Red.png", "Triangle.bin"})
		std::filesystem::copy_file(std::filesystem::path(DURIN_TEST_DATA_DIR) / "StaticModelMaterials" / File,
			std::filesystem::path(Fixture.Source).parent_path() / File);
	for (const bool bMatchRoughness : {true, false})
	{
		const auto Name = bMatchRoughness ? "PartialParent" : "UnmatchedParent";
		auto* Package = CreatePackage(MakeAssetPath(std::string("/SceneImportTests/Shared/") + Name));
		ASSERT_NE(Package, nullptr);
		auto* Parent = NewObject<DMaterial>(Package, FName(Name), EObjectFlags::Public | EObjectFlags::Standalone);
		ASSERT_NE(Parent, nullptr);
		Parent->SetEditCompileMode(EMaterialEditCompileMode::Manual);
		auto Graph = MakePBRSurfaceMaterialMRExpressions();
		for (const auto& Expression : Graph.Expressions)
		{
			if (auto* Texture = Cast<DMaterialExpressionTextureSampleParameter2D>(Expression.Get()))
			{
				Texture->Metadata.Name = FName("Custom" + Texture->Metadata.Name.ToString());
				continue;
			}
			auto* Parameter = Cast<DMaterialExpressionParameter>(Expression.Get());
			if (!Parameter) continue;
			auto& ParameterName = Parameter->Metadata.Name;
			// A reachable UV scale alone cannot bind a surface input.
			if (ParameterName == FName("BaseColorUVScale")) continue;
			if (bMatchRoughness && ParameterName == MaterialParameters::RoughnessName()) continue;
			// Give a vector the name of an imported scalar to exercise a type mismatch.
			ParameterName = ParameterName == MaterialParameters::BaseColorName()
				? MaterialParameters::MetallicName() : FName("Custom" + ParameterName.ToString());
		}
		ASSERT_TRUE(Graph.Apply(*Parent));
		ASSERT_TRUE(Parent->CompileEdits());
		FAssetCompilingManager::Get().FinishAllCompilation();
		ASSERT_TRUE(SavePackage(Package));
		const FSceneMaterialImportOptions Options{.Default = {ESceneMaterialImportMode::CreateInstances, Parent->GetObjectPath()}};
		const auto Result = ImportSceneForTest(Fixture.Source, MakeAssetPath(std::string("/SceneImportTests/Instances/") + Name),
			FStaticMeshImportSettings::MakeDurin(), {.MeshMode = EAssetImportMeshMode::Combined}, Options, {}, {});
		EXPECT_TRUE(std::ranges::any_of(Result.Diagnostics, [](const auto& D) {
			return D.SourceIdentity == "Metallic" && D.Severity == EImportDiagnosticSeverity::Warning;
		}));
		if (!bMatchRoughness)
		{
			EXPECT_FALSE(Result);
			EXPECT_TRUE(Result.ImportedPackages.empty());
			EXPECT_FALSE(Package->IsDirty());
			continue;
		}
		ASSERT_TRUE(Result) << Result.Message;
		const auto Row = std::ranges::find(Result.Outputs, "MaterialInstance", &FImportOutputSummary::Role);
		ASSERT_NE(Row, Result.Outputs.end());
		auto* Instance = LoadObject<DMaterialInstance>(Testing::MakePackageLeafAssetObjectPathForTests(Row->AssetPath));
		ASSERT_NE(Instance, nullptr);
		EXPECT_EQ(Instance->GetParent(), Parent);
		EXPECT_FALSE(Instance->HasLocalParameterValueByInfo({.Name = FName("BaseColorUVScale")}));
		EXPECT_EQ(Instance->HasLocalParameterValueByInfo({.Name = MaterialParameters::RoughnessName()}), bMatchRoughness);
		EXPECT_FALSE(Package->IsDirty());
	}
}

TEST(FSceneImportTests, SharedParentAndSurfaceBindingsReloadWithoutSourceFiles)
{
	using namespace Durin;
	using namespace Durin::AssetForge::Builtins;
	for (const bool FBX : {true, false})
	{
		const auto Fixture = InitializeFixture(FBX ? "PackedFBX" : "PackedGLTF",
			FBX ? "StaticModelMaterials/PackedSurface.fbx" : "StaticModelMaterials/ImportedPbrContract.gltf");
		const auto Directory = std::filesystem::path(Fixture.Source).parent_path();
		for (const auto* File : {"Red.png", "Triangle.bin"})
			std::filesystem::copy_file(std::filesystem::path(DURIN_TEST_DATA_DIR) / "StaticModelMaterials" / File, Directory / File);
		std::vector<FImportOutputSummary> Outputs;
		{
			FSceneTaskHarness Session(Fixture.Source, Fixture.DestinationDirectory, FStaticMeshImportSettings::MakeDurin(), {});
			ASSERT_TRUE(AdvanceSceneSession(Session, EAssetImportPhase::Ready));
			if (FBX)
			{
				const auto Ordinary = Session.PreviewOutputs(Fixture.DestinationDirectory);
				ASSERT_TRUE(Ordinary.bSucceeded) << Ordinary.Message;
				EXPECT_TRUE(std::ranges::any_of(Ordinary.Diagnostics, [](const auto& D) {
					return D.Message.contains("SpecularColor");
				}));
				EXPECT_TRUE(std::ranges::any_of(Ordinary.Diagnostics, [](const auto& D) {
					return D.OutputIdentity == "AmbientColor";
				}));
				EXPECT_FALSE(std::ranges::any_of(Ordinary.Diagnostics, [](const auto& D) {
					return D.OutputIdentity == "DiffuseColor" || D.OutputIdentity == "3dsMax|Parameters|metalness_map";
				}));
				EXPECT_EQ(std::ranges::count(Ordinary.Outputs, "Texture2D.MetallicRoughness", &FImportOutputSummary::Role), 0);
				ASSERT_TRUE(Session.SetOptions({.bBistroSurface = true}));
				ASSERT_TRUE(AdvanceSceneSession(Session, EAssetImportPhase::Ready));
			}
			FSceneMaterialImportOptions Options;
			Options.Default.Mode = ESceneMaterialImportMode::CreateSharedInstances;
			const auto Preview = Session.PreviewOutputs(Fixture.DestinationDirectory, Options);
			ASSERT_TRUE(Preview.bSucceeded) << Preview.Message;
			EXPECT_EQ(std::ranges::count(Preview.Outputs, "MaterialParent", &FImportOutputSummary::Role), FBX ? 2 : 1);
			EXPECT_EQ(std::ranges::count(Preview.Outputs, "MaterialInstance", &FImportOutputSummary::Role), FBX ? 3 : 1);
			if (FBX) EXPECT_EQ(std::ranges::count(Preview.Outputs, "Texture2D.MetallicRoughness", &FImportOutputSummary::Role), 1);
			ASSERT_TRUE(Session.BeginImport(Fixture.DestinationDirectory, Options, FAssetPackageSaveArgs{}));
			ASSERT_TRUE(AdvanceSceneSession(Session, EAssetImportPhase::Completed)) << Session.GetReport().Message;
			const auto& Report = Session.GetReport();
			ASSERT_TRUE(Report) << Report.Message;
			ASSERT_TRUE(Report.SaveResult && *Report.SaveResult);
			Outputs = Report.Outputs;
		}
		for (const auto& File : {std::filesystem::path(Fixture.Source), Directory / "Red.png", Directory / "Triangle.bin"})
			ASSERT_TRUE(std::filesystem::remove(File));
		for (const std::string_view Role : {"StaticMesh", "MaterialInstance", "MaterialParent", "Texture2D."})
			for (const auto& Row : Outputs)
				if (Row.Role.starts_with(Role) && FindResidentPackage(Row.AssetPath)) ASSERT_TRUE(UnloadPackage(Row.AssetPath));
		CollectGarbage(EObjectFlags::Standalone);
		for (const auto& Row : Outputs) ASSERT_EQ(FindResidentPackage(Row.AssetPath), nullptr);
		DMaterialInterface* PackedParent = nullptr;
		DTexture* Independent = nullptr;
		DTexture* Packed = nullptr;
		int Textured = 0;
		for (const auto& Row : Outputs)
		{
			if (Row.Role != "MaterialInstance") continue;
			auto* Instance = LoadObject<DMaterialInstance>(Testing::MakePackageLeafAssetObjectPathForTests(Row.AssetPath));
			ASSERT_NE(Instance, nullptr);
			ASSERT_NE(Instance->GetParent(), nullptr);
			if (Instance->FindParameterDefinition(FName("RoughnessRedTexture")))
			{
				ASSERT_TRUE(Instance->GetTextureParameterValue(FName("RoughnessRedTexture"), Independent));
				ASSERT_NE(Independent, nullptr);
				EXPECT_FALSE(Instance->HasLocalParameterValueByInfo({.Name = FName("MetallicRedTexture")}));
				continue;
			}
			if (!PackedParent) PackedParent = Instance->GetParent();
			EXPECT_EQ(Instance->GetParent(), PackedParent);
			if (!Instance->HasLocalParameterValueByInfo({.Name = MaterialParameters::BaseColorTextureName()})) continue;
			EXPECT_EQ(Instance->GetStaticProperties().BlendMode, FBX ? EMaterialBlendMode::Opaque : EMaterialBlendMode::Masked);
			++Textured;
			FResolvedMaterialParameter Channel;
			ASSERT_TRUE(Instance->ResolveParameterValueByInfo({.Name = FName("BaseColorUVChannel")}, Channel));
			EXPECT_EQ(Channel.Value.GetScalar(), 1);
			const auto Texture = [&](FName Name) {
				DTexture* Value = nullptr;
				EXPECT_TRUE(Instance->GetTextureParameterValue(Name, Value));
				EXPECT_NE(Value, nullptr) << Name.ToString();
				return Value;
			};
			Packed = Texture(MaterialParameters::MetallicTextureName());
			EXPECT_EQ(Packed, Texture(MaterialParameters::RoughnessTextureName()));
			if (FBX) EXPECT_FALSE(Instance->HasLocalParameterValueByInfo({.Name = MaterialParameters::AmbientOcclusionTextureName()}));
			EXPECT_NE(Packed, Texture(MaterialParameters::NormalTextureName()));
			EXPECT_NE(Packed, Texture(MaterialParameters::BaseColorTextureName()));
			EXPECT_EQ(Instance->FindParameterDefinition(FName("OpacityMaskTexture")), nullptr);
			Texture(MaterialParameters::EmissiveTextureName());
		}
		EXPECT_EQ(Textured, 1);
		if (FBX) EXPECT_EQ(Independent, Packed);
	}
}

TEST(FSceneImportTests, StandardPBRParentMapsPackedChannelsUVsEmissiveAndOpacity)
{
	using namespace Durin;
	using namespace Durin::AssetForge::Builtins;
	const auto Fixture = InitializeFixture("StandardPBR", "StaticModelMaterials/ImportedPbrContract.gltf");
	for (const auto* Dependency : {"Triangle.bin", "Red.png"})
		std::filesystem::copy_file(std::filesystem::path(DURIN_TEST_DATA_DIR) / "StaticModelMaterials" / Dependency,
			std::filesystem::path(Fixture.Source).parent_path() / Dependency, std::filesystem::copy_options::overwrite_existing);
	FTopLevelAssetPath ParentPath;
	ASSERT_TRUE(FTopLevelAssetPath::TryCreate(MakeAssetPath("/SceneImportTests/Shared/StandardPBR"), "StandardPBR", ParentPath));
	std::string CreatedError;
	Durin::FFeedbackContext CreatedFeedback({}, [&](Durin::ELogLevel Level, std::string_view Message) {
		if (Level >= Durin::ELogLevel::Error) { if (!CreatedError.empty()) CreatedError += "\n"; CreatedError += Message; }
	});
	const auto Created = ([&] { Durin::FScopedFeedbackContext Scope(*(&CreatedFeedback)); const auto& PackagePath = (ParentPath).GetPackagePath(); const auto Text = PackagePath.ToString(); return Durin::IAssetTools::Get().CreateAsset((ParentPath).GetAssetName(), Text.substr(0, Text.find_last_of('/')), DMaterial::StaticClass(), nullptr); }());
	ASSERT_TRUE(Created) << CreatedError;
	auto* Parent = Cast<DMaterial>(Created);
	ASSERT_NE(Parent, nullptr);
	Parent->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	auto StandardGraph = MakePBRSurfaceMaterialMRExpressions();
	const auto UVScaleId = FGuid::NewGuid();
	for (const auto& Expression : StandardGraph.Expressions)
		if (auto* Parameter = Cast<DMaterialExpressionParameter>(Expression.Get());
			Parameter && Parameter->Metadata.Name == FName("BaseColorUVScale"))
			Parameter->Metadata.Id = UVScaleId;
		else if (auto* Texture = Cast<DMaterialExpressionTextureSampleParameter2D>(Expression.Get());
			Texture && Texture->Metadata.Name == MaterialParameters::BaseColorTextureName())
			Texture->DefaultValue.TextureFallback = EMaterialTextureFallback::Black;
	ASSERT_TRUE(StandardGraph.Apply(*Parent));
	ASSERT_TRUE(Parent->CompileEdits());
	FAssetCompilingManager::Get().FinishAllCompilation();
	ASSERT_TRUE(SavePackage(Parent->GetPackage()));
	const bool bParentWasDirty = Parent->GetPackage()->IsDirty();
	FSceneMaterialImportOptions Options;
	Options.Default = {ESceneMaterialImportMode::CreateInstances, Parent->GetObjectPath()};
	FSceneTaskHarness PreviewSession(Fixture.Source, Fixture.DestinationDirectory, FStaticMeshImportSettings::MakeDurin(),
		{.MeshMode = EAssetImportMeshMode::Combined});
	ASSERT_TRUE(AdvanceSceneSession(PreviewSession, EAssetImportPhase::Ready));
	const auto Preview = PreviewSession.PreviewOutputs(Fixture.DestinationDirectory, Options);
	ASSERT_TRUE(Preview.bSucceeded) << Preview.Message;
	EXPECT_EQ(Preview.Materials[0].Message, "Create instance with matching parent parameters");
	for (const bool bTranslucent : {false, true})
	{
		if (bTranslucent)
		{
			std::ifstream Input(Fixture.Source);
			std::string Source((std::istreambuf_iterator<char>(Input)), {});
			Input.close();
			const auto Mode = Source.find("\"MASK\"");
			ASSERT_NE(Mode, std::string::npos);
			Source.replace(Mode, 6, "\"BLEND\"");
			std::ofstream(Fixture.Source, std::ios::trunc) << Source;
		}
		const auto Destination = bTranslucent ? MakeAssetPath("/SceneImportTests/StandardTranslucent") : Fixture.DestinationDirectory;
		const auto Imported = ImportSceneForTest(Fixture.Source, Destination,
			FStaticMeshImportSettings::MakeDurin(),
			{.MeshMode = EAssetImportMeshMode::Combined}, Options, {}, {});
		ASSERT_TRUE(Imported) << Imported.Message;
		DMaterialInstance* Instance = nullptr;
		for (const auto& Output : Imported.Outputs)
			if (Output.Role == "MaterialInstance") Instance = LoadObject<DMaterialInstance>(Testing::MakePackageLeafAssetObjectPathForTests(Output.AssetPath));
		ASSERT_NE(Instance, nullptr);
		EXPECT_EQ(Instance->GetParent(), Parent);
		EXPECT_FALSE(Instance->HasLocalParameterValueByInfo({.Name = FName("NormalUVScale")}));
		EXPECT_TRUE(Instance->GetMaterialCompileStatus().IsCurrent());
		EXPECT_EQ(Instance->GetStaticProperties().BlendMode, bTranslucent ? EMaterialBlendMode::Translucent : EMaterialBlendMode::Masked);
		FResolvedMaterialParameter Value;
		ASSERT_TRUE(Instance->ResolveParameterValueByInfo(Instance->FindParameterDefinition(UVScaleId)->GetParameterInfo(), Value));
		EXPECT_EQ(FVector2(Value.Value.GetVector4()), FVector2(2, 3));
		ASSERT_TRUE(Instance->ResolveParameterValueByInfo({.Name = MaterialParameters::EmissiveName()}, Value));
		EXPECT_EQ(FVector3f(Value.Value.GetVector4()), FVector3f(.1f, .2f, .3f));
		ASSERT_TRUE(Instance->ResolveParameterValueByInfo({.Name = MaterialParameters::BaseColorTextureName()}, Value));
		EXPECT_EQ(Value.Value.GetTexture().TextureFallback, EMaterialTextureFallback::Black);
		DTexture* Metallic = nullptr;
		DTexture* Roughness = nullptr;
		ASSERT_TRUE(Instance->GetTextureParameterValue(MaterialParameters::MetallicTextureName(), Metallic));
		ASSERT_TRUE(Instance->GetTextureParameterValue(MaterialParameters::RoughnessTextureName(), Roughness));
		ASSERT_NE(Metallic, nullptr);
		EXPECT_EQ(Metallic, Roughness);
		DTexture* BaseColor = nullptr;
		DTexture* Emissive = nullptr;
		ASSERT_TRUE(Instance->GetTextureParameterValue(MaterialParameters::BaseColorTextureName(), BaseColor));
		ASSERT_TRUE(Instance->GetTextureParameterValue(MaterialParameters::EmissiveTextureName(), Emissive));
		EXPECT_EQ(Emissive, BaseColor);
		ASSERT_TRUE(Instance->ResolveParameterValueByInfo({.Name = bTranslucent ? MaterialParameters::OpacityName()
			: MaterialParameters::OpacityMaskName()}, Value));
		EXPECT_FLOAT_EQ(Value.Value.GetScalar(), .5f);
	}
	EXPECT_EQ(Parent->GetPackage()->IsDirty(), bParentWasDirty);
	EXPECT_FALSE(Parent->GetPackage()->IsDirty());
}

TEST(FSceneImportTests, AssetForgeRejectsUnsupportedSceneFeaturesWithoutPartialPublication)
{
	FSceneFixture Fixture = InitializeFixture("Unsupported");
	std::ofstream Source(Fixture.Source, std::ios::trunc);
	ASSERT_TRUE(Source.is_open());
	Source << R"({"asset":{"version":"2.0"},"materials":[{"name":"MustNotPublish"}],"skins":[]})";
	Source.close();
	auto Imported = Durin::Testing::ImportSceneForTest(Fixture.Source, Fixture.DestinationDirectory,
		Durin::FStaticMeshImportSettings::MakeDurin(),
		{.MeshMode = Durin::AssetForge::Builtins::EAssetImportMeshMode::Combined});
	EXPECT_FALSE(Imported);
	EXPECT_FALSE(Imported.Diagnostics.empty());
	EXPECT_TRUE(Imported.Outputs.empty());
	EXPECT_FALSE(Durin::FindPackageExact(MakeAssetPath(
		"/SceneImportTests/SceneImport/Unsupported/Materials/MustNotPublish")));
}

TEST(FSceneImportTests, DirectImportHonorsCancellationBeforePublication)
{
	const FSceneFixture Fixture = InitializeFixture("Scheduled");
	uint32 CancellationChecks = 0;
	auto Result = Durin::Testing::ImportSceneForTest(Fixture.Source, Fixture.DestinationDirectory,
		Durin::FStaticMeshImportSettings::MakeDurin(),
		{.MeshMode = Durin::AssetForge::Builtins::EAssetImportMeshMode::Combined}, {}, [&] { return ++CancellationChecks == 1; });
	EXPECT_FALSE(Result);
	EXPECT_EQ(CancellationChecks, 1u);
	ASSERT_FALSE(Result.Diagnostics.empty());
	EXPECT_EQ(Result.Diagnostics.back().Category, Durin::EImportDiagnosticCategory::Canceled);
	EXPECT_FALSE(Durin::FindPackageExact(
		MakeAssetPath("/SceneImportTests/SceneImport/Scheduled/StaticMeshes/Scheduled")));
}

TEST(FSceneImportTests, RuntimeOutputsDoNotReflectSceneOwnershipState)
{
	for (Durin::DClass* Class : {Durin::DStaticMesh::StaticClass(),
		Durin::DMaterialInstanceConstant::StaticClass(), Durin::DTexture2D::StaticClass()})
		EXPECT_EQ(Class->FindPropertyByName("ImportOwnership"), nullptr);
}

TEST(FSceneImportTests, StandardFunctionLibraryPreservesEditsAndRejectsIncompatibleInterfaces)
{
	using namespace Durin;
	using namespace Durin::AssetForge::Builtins;
	const auto Content = Testing::GetTestWorkDirectory() / "StandardLibrary";
	Testing::RemoveTestWorkDirectory(Content);
	std::filesystem::create_directories(Content / "Materials/Functions");
	const std::array Mounts{FMountPoint{.VirtualRoot = "/Engine/", .Owner = EMountOwner::Test,
		.Root = Content, .bAutoScan = true, .bContentWritable = true}};
	Testing::FScopedMountRegistryFixture Registry(Mounts);
	ASSERT_TRUE(Registry.IsValid()) << Registry.GetError();
	ASSERT_TRUE(RefreshAssetRegistry());
	std::string Error;
	FStandardMaterialFunctions Functions;
	// An empty Engine mount must fail without synthesizing any packages.
	ASSERT_FALSE(LoadStandardMaterialFunctions(Functions, Error));
	EXPECT_NE(Error.find("Missing standard function"), std::string::npos);
	EXPECT_FALSE(FindPackageExact(MakeAssetPath("/Engine/Materials/Functions/UVTransform")));
	EXPECT_EQ(FindResidentPackage(MakeAssetPath("/Engine/Materials/Functions/UVTransform")), nullptr);

	for (const auto Name : {"UVTransform.dasset", "SampleNormal.dasset", "SampleORM.dasset"})
	{
		const auto Relative = std::filesystem::path("Materials/Functions") / Name;
		std::filesystem::copy_file(std::filesystem::path(FPaths::EngineContentDir()) / Relative, Content / Relative);
	}
	ASSERT_TRUE(RefreshAssetRegistry(EAssetRegistryScanMode::FullValidation));
	ASSERT_TRUE(LoadStandardMaterialFunctions(Functions, Error)) << Error;
	TStrongObjectPtr<DMaterialExpressionFunctionCall> Call(NewObject<DMaterialExpressionFunctionCall>());
	ASSERT_TRUE(Call->SetMaterialFunction(Functions.SampleNormal.Get()));

	auto Edited = MakeStandardMaterialFunctionExpressions(EStandardMaterialFunction::SampleNormal);
	DMaterialExpressionLerp* NormalBlend = nullptr;
	for (const auto& Expression : Edited.Expressions)
		if (auto* Lerp = Cast<DMaterialExpressionLerp>(Expression.Get())) { NormalBlend = Lerp; break; }
	ASSERT_NE(NormalBlend, nullptr);
	std::swap(NormalBlend->A, NormalBlend->B);
	ASSERT_TRUE(Edited.Apply(*Functions.SampleNormal));
	ASSERT_TRUE(SavePackage(Functions.SampleNormal->GetPackage()));
	ASSERT_TRUE(LoadStandardMaterialFunctions(Functions, Error)) << Error;
	EXPECT_TRUE(Edited.Matches(*Functions.SampleNormal));

	const auto Incompatible = MakeStandardMaterialFunctionExpressions(EStandardMaterialFunction::SampleORM);
	ASSERT_TRUE(Incompatible.Apply(*Functions.SampleNormal));
	EXPECT_FALSE(LoadStandardMaterialFunctions(Functions, Error));
	EXPECT_NE(Error.find("interface"), std::string::npos);
	EXPECT_TRUE(Incompatible.Matches(*Functions.SampleNormal));

	ASSERT_TRUE(Edited.Apply(*Functions.SampleNormal));
	auto Reload = ReloadPackages({.Packages = {Functions.SampleNormal->GetPackage()}});
	const auto Reloaded = Reload.Wait();
	ASSERT_TRUE(Reloaded) << (Reloaded.Diagnostics.empty() ? "no diagnostic" : FormatPackageReloadDiagnostic(Reloaded.Diagnostics.front()));
	ASSERT_TRUE(LoadStandardMaterialFunctions(Functions, Error)) << Error;
	EXPECT_TRUE(Edited.Matches(*Functions.SampleNormal));
	EXPECT_EQ(Call->Function.Get(), Functions.SampleNormal.Get());
}

TEST(FSceneImportTests, CancellationRemainsVisibleAfterCleanupReplacesProgress)
{
	using namespace Durin;
	using namespace Durin::AssetForge::Builtins;
	const auto Fixture = InitializeFixture("FeedbackCancel", "StaticModelMaterials/PrimitiveProjection.gltf");
	std::filesystem::copy_file(std::filesystem::path(DURIN_TEST_DATA_DIR) / "StaticModelMaterials/Triangle.bin",
		std::filesystem::path(Fixture.Source).parent_path() / "Triangle.bin");
	FSceneTaskHarness Session(Fixture.Source, Fixture.DestinationDirectory, FStaticMeshImportSettings::MakeDurin(), {});
	Session.Cancel();
	ASSERT_TRUE(AdvanceSceneSession(Session, EAssetImportPhase::Completed));
	EXPECT_TRUE(Session.IsCanceled());
	EXPECT_FALSE(Session.GetReport());
	EXPECT_TRUE(Session.GetReport().ImportedPackages.empty());
}

TEST(FSceneImportTests, AsyncTasksPollWithoutAdvancingAndGetObjectsWaitsForMultipleManagedOutputs)
{
	using namespace Durin;
	using namespace Durin::AssetForge::Builtins;
	const auto Fixture = InitializeFixture("TaskAsyncManaged");
	TStrongObjectPtr<DAssetImportTask> Task(NewObject<DAssetImportTask>(Durin::GetTransientPackage(), Durin::NAME_None, EObjectFlags::Transient));
	Task->Inputs.Filename = Fixture.Source; Task->Inputs.DestinationPath = Fixture.DestinationDirectory.ToString(); Task->Inputs.bAsync = true;
	Task->Inputs.Options = NewObject<DSceneImportOptions>(Durin::GetTransientPackage(), Durin::NAME_None, EObjectFlags::Transient);
	IAssetTools::Get().ImportAssetTasks(std::array{Task.Get()});
	for (int Index = 0; Index < 100; ++Index) EXPECT_FALSE(Task->IsAsyncImportComplete());
	const auto& Objects = Task->GetObjects();
	ASSERT_TRUE(Task->IsAsyncImportComplete()); ASSERT_GT(Objects.size(), 1u);
	ASSERT_EQ(Objects.size(), Task->ImportedObjectPaths.size());
	CollectGarbage(EObjectFlags::NoFlags);
	for (size_t Index = 0; Index < Task->GetObjects().size(); ++Index)
	{
		auto* Object = Task->GetObjects()[Index]; ASSERT_TRUE(IsValid(Object));
		EXPECT_EQ(Object->GetObjectPath(), Task->ImportedObjectPaths[Index]); EXPECT_TRUE(Object->GetPackage()->IsDirty());
	}
}

TEST(FSceneImportTests, FileListSceneAdapterReturnsAllOutputsAndSupportsExplicitPrimaryName)
{
	using namespace Durin;
	const auto Fixture = InitializeFixture("TaskFileList");
	const std::array<std::string, 1> Files{Fixture.Source};
	const auto Objects = IAssetTools::Get().ImportAssets(Files, Fixture.DestinationDirectory.ToString(), nullptr, false, nullptr, true, true);
	ASSERT_GT(Objects.size(), 1u);
	for (auto* Object : Objects) EXPECT_TRUE(IsValid(Object));
	TStrongObjectPtr<DAssetImportTask> Task(NewObject<DAssetImportTask>(Durin::GetTransientPackage(), Durin::NAME_None, EObjectFlags::Transient));
	Task->Inputs.Filename = Fixture.Source; Task->Inputs.DestinationPath = "/SceneImportTests/NamedTask"; Task->Inputs.DestinationName = "ExplicitMesh";
	IAssetTools::Get().ImportAssetTasks(std::array{Task.Get()});
	ASSERT_GT(Task->GetObjects().size(), 1u);
	EXPECT_TRUE(std::ranges::any_of(Task->GetObjects(), [](DObject* Object) { return Cast<DStaticMesh>(Object) && Object->GetFName() == FName("ExplicitMesh"); }));
}

TEST(FSceneImportTests, ExplicitMeshNameResolvesTheSameOutputAndConflictInPreviewAndExecution)
{
	using namespace Durin;
	using namespace Durin::AssetForge::Builtins;
	const auto Fixture = InitializeFixture("NamedMeshPlanning", "StaticModelMaterials/ResourceInstances.gltf");
	std::filesystem::copy_file(std::filesystem::path(DURIN_TEST_DATA_DIR) / "StaticModelMaterials/Triangle.bin",
		std::filesystem::path(Fixture.Source).parent_path() / "Triangle.bin");
	FSceneImportPreview Session(Fixture.Source, Fixture.DestinationDirectory, FStaticMeshImportSettings::MakeDurin(),
		{.MeshMode = EAssetImportMeshMode::Combined, .bCreateMaterials = false, .bCreateTextures = false});
	ASSERT_TRUE(AdvanceSceneSession(Session, EAssetImportPhase::Ready));
	TStrongObjectPtr<DAssetImportTask> Task(NewObject<DAssetImportTask>(GetTransientPackage(), NAME_None, EObjectFlags::Transient));
	Task->Inputs.DestinationName = "CustomMesh";
	const auto Preview = Session.PreviewOutputs(Fixture.DestinationDirectory, {}, Task->Inputs.DestinationName);
	ASSERT_TRUE(Preview.bSucceeded) << Preview.Message;
	ASSERT_EQ(Preview.Outputs.size(), 1u);
	EXPECT_EQ(Preview.Outputs.front().AssetPath.ToString(), Fixture.DestinationDirectory.ToString() + "/Meshes/CustomMesh");
	ASSERT_TRUE(Session.ConfigureTask(*Task, Fixture.DestinationDirectory));
	auto Submit = [&] { return IAssetTools::Get().ImportAssetAsync(*Task); };
	const auto Imported = Submit();
	ASSERT_TRUE(Imported) << Imported.error();
	(*Imported)->WaitUntilDone();
	ASSERT_TRUE((*Imported)->GetReport()) << (*Imported)->GetReport().Message;
	ASSERT_EQ((*Imported)->GetReport().ImportedPackages.size(), 1u);
	EXPECT_EQ((*Imported)->GetReport().ImportedPackages.front(), Preview.Outputs.front().AssetPath);

	const auto Conflict = Session.PreviewOutputs(Fixture.DestinationDirectory, {}, Task->Inputs.DestinationName);
	ASSERT_FALSE(Conflict.bSucceeded);
	ASSERT_EQ(Conflict.Outputs.size(), 1u);
	EXPECT_EQ(Conflict.Outputs.front().Disposition, EImportOutputDisposition::Conflict);
	const auto Occupied = Submit();
	ASSERT_TRUE(Occupied) << Occupied.error();
	(*Occupied)->WaitUntilDone();
	EXPECT_FALSE((*Occupied)->GetReport());
	EXPECT_EQ((*Occupied)->GetReport().Diagnostics, Conflict.Diagnostics);
	EXPECT_TRUE(Session.PreviewOutputs(Fixture.DestinationDirectory).bSucceeded);

	ASSERT_TRUE(Session.SetOptions({.bIncludeUnusedResources = true}));
	ASSERT_TRUE(AdvanceSceneSession(Session, EAssetImportPhase::Ready));
	const auto Split = Session.PreviewOutputs(Fixture.DestinationDirectory);
	ASSERT_GT(std::ranges::count(Split.Outputs, "StaticMesh", &FImportOutputSummary::Role), 1);
	const auto Ambiguous = Session.PreviewOutputs(Fixture.DestinationDirectory, {}, Task->Inputs.DestinationName);
	ASSERT_FALSE(Ambiguous.bSucceeded);
	EXPECT_TRUE(Ambiguous.Message.contains("requires one mesh"));
	ASSERT_TRUE(Session.ConfigureTask(*Task, Fixture.DestinationDirectory));
	const auto Invalid = Submit();
	ASSERT_TRUE(Invalid) << Invalid.error();
	(*Invalid)->WaitUntilDone();
	EXPECT_FALSE((*Invalid)->GetReport());
	EXPECT_EQ((*Invalid)->GetReport().Diagnostics, Ambiguous.Diagnostics);
}

TEST(FSceneImportTests, PreparedTaskUsesCapturedCoordinatesAndResourceSelection)
{
	using namespace Durin;
	using namespace Durin::AssetForge::Builtins;
	const auto Fixture = InitializeFixture("TaskPreparedOptions");
	FSceneImportPreview Preview(Fixture.Source, Fixture.DestinationDirectory, FStaticMeshImportSettings::MakeDurin(),
		{.bCreateMaterials = false, .bCreateTextures = false});
	ASSERT_TRUE(AdvanceSceneSession(Preview, EAssetImportPhase::Ready));
	TStrongObjectPtr<DAssetImportTask> Task(NewObject<DAssetImportTask>(Durin::GetTransientPackage(), Durin::NAME_None, EObjectFlags::Transient));
	ASSERT_TRUE(Preview.ConfigureTask(*Task, Fixture.DestinationDirectory));
	for (int Index = 0; Index < 3; ++Index) Preview.Tick();
	EXPECT_EQ(Preview.GetProgress().Phase, EAssetImportPhase::Ready);
	auto* Options = Cast<DSceneImportOptions>(Task->Inputs.Options.Get()); ASSERT_NE(Options, nullptr);
	// A file import would reject these axes and omit meshes with this selection.
	Options->MeshSettings.UpAxis = Options->MeshSettings.ForwardAxis;
	Options->Assets.bCreateMeshes = false;
	Task->Inputs.Filename = Fixture.Source + ".other.gltf";
	std::string Error;
	FFeedbackContext Feedback({}, [&](ELogLevel Level, std::string_view Message) { if (Level >= ELogLevel::Error) Error += Message; });
	FScopedFeedbackContext Scope(Feedback);
	IAssetTools::Get().ImportAssetTasks(std::array{Task.Get()});
	EXPECT_TRUE(Task->IsAsyncImportComplete()); EXPECT_TRUE(Task->GetObjects().empty());
	EXPECT_NE(Error.find("another source"), std::string::npos);
	const auto Rejected = IAssetTools::Get().ImportAssetAsync(*Task);
	ASSERT_FALSE(Rejected);
	EXPECT_TRUE(Rejected.error().contains("another source"));
	Task->Inputs.Filename = Fixture.Source;
	const auto Accepted = IAssetTools::Get().ImportAssetAsync(*Task);
	ASSERT_TRUE(Accepted) << Accepted.error();
	EXPECT_FALSE(Task->IsAsyncImportComplete());
	const auto Execution = *Accepted;
	ASSERT_TRUE(Execution);
	EXPECT_EQ(Execution, Task->GetImportResult());
	const auto Busy = IAssetTools::Get().ImportAssetAsync(*Task);
	ASSERT_FALSE(Busy);
	EXPECT_TRUE(Busy.error().contains("already running"));
	EXPECT_EQ(Task->GetImportResult(), Execution);
	const auto AcceptedPhase = Execution->GetProgress().Phase;
	EXPECT_EQ(AcceptedPhase, EAssetImportPhase::Building);
	EXPECT_TRUE(Preview.SetOptions({}));
	for (int Index = 0; Index < 100; ++Index)
	{
		Preview.Tick();
		EXPECT_FALSE(Task->IsAsyncImportComplete());
	}
	EXPECT_EQ(Execution->GetProgress().Phase, AcceptedPhase);
	Preview.Cancel();
	EXPECT_FALSE(Task->IsAsyncImportComplete());
	EXPECT_TRUE(Task->ImportedObjectPaths.empty());
	ASSERT_EQ(Task->GetObjects().size(), 1u); EXPECT_NE(Cast<DStaticMesh>(Task->GetObjects().front()), nullptr);
}

TEST(FSceneImportTests, ConfiguredSelectionsOutlivePreviewAndHaveIndependentExecution)
{
	using namespace Durin;
	using namespace Durin::AssetForge::Builtins;
	const auto Fixture = InitializeFixture("DetachedSelections");
	const auto Other = MakeAssetPath(Fixture.DestinationDirectory.ToString() + "/Other");
	TStrongObjectPtr<DAssetImportTask> Mesh(NewObject<DAssetImportTask>(GetTransientPackage(), NAME_None, EObjectFlags::Transient));
	TStrongObjectPtr<DAssetImportTask> All(NewObject<DAssetImportTask>(GetTransientPackage(), NAME_None, EObjectFlags::Transient));
	{
		FSceneImportPreview Preview(Fixture.Source, Fixture.DestinationDirectory, FStaticMeshImportSettings::MakeDurin(),
			{.bCreateMaterials = false, .bCreateTextures = false});
		ASSERT_TRUE(AdvanceSceneSession(Preview, EAssetImportPhase::Ready));
		ASSERT_TRUE(Preview.ConfigureTask(*Mesh, Fixture.DestinationDirectory));
		ASSERT_TRUE(Preview.SetOptions({}));
		ASSERT_TRUE(AdvanceSceneSession(Preview, EAssetImportPhase::Ready));
		ASSERT_TRUE(Preview.ConfigureTask(*All, Other));
	}
	Mesh->Inputs.bAsync = All->Inputs.bAsync = true;
	IAssetTools::Get().ImportAssetTasks(std::array{Mesh.Get(), All.Get()});
	auto MeshStatus = Mesh->GetImportResult();
	auto AllStatus = All->GetImportResult();
	ASSERT_TRUE(MeshStatus && AllStatus);
	EXPECT_NE(MeshStatus, AllStatus);
	int CanceledCalls = 0;
	AllStatus->OnDone([&](const FImportResult& Done) {
		EXPECT_TRUE(Done.GetImportedObjects().empty());
		EXPECT_EQ(Done.GetProgress().Phase, EAssetImportPhase::Completed);
		++CanceledCalls;
	});
	AllStatus->Cancel();
	EXPECT_TRUE(All->GetObjects().empty());
	EXPECT_TRUE(AllStatus->IsCanceled());
	EXPECT_EQ(CanceledCalls, 1);
	ASSERT_EQ(Mesh->GetObjects().size(), 1u) << MeshStatus->GetReport().Message;
	EXPECT_TRUE(Cast<DStaticMesh>(Mesh->GetObjects().front()));
	EXPECT_TRUE(MeshStatus->GetReport());
}

TEST(FSceneImportTests, SharedOptionsGiveEachTaskItsOwnResults)
{
	using namespace Durin;
	using namespace Durin::AssetForge::Builtins;
	const auto Fixture = InitializeFixture("SharedTaskOptions");
	FSceneImportPreview Preview(Fixture.Source, Fixture.DestinationDirectory, FStaticMeshImportSettings::MakeDurin(),
		{.bCreateMaterials = false, .bCreateTextures = false});
	ASSERT_TRUE(AdvanceSceneSession(Preview, EAssetImportPhase::Ready));
	TStrongObjectPtr<DAssetImportTask> First(NewObject<DAssetImportTask>(GetTransientPackage(), NAME_None, EObjectFlags::Transient));
	TStrongObjectPtr<DAssetImportTask> Second(NewObject<DAssetImportTask>(GetTransientPackage(), NAME_None, EObjectFlags::Transient));
	ASSERT_TRUE(Preview.ConfigureTask(*First, Fixture.DestinationDirectory));
	Second->Inputs = First->Inputs;
	Second->Inputs.DestinationPath += "/Other";
	First->Inputs.bAsync = Second->Inputs.bAsync = true;
	IAssetTools::Get().ImportAssetTasks(std::array{First.Get(), Second.Get()});
	const auto Canceled = First->GetImportResult();
	auto Imported = Second->GetImportResult();
	ASSERT_TRUE(Canceled && Imported);
	ASSERT_NE(Canceled, Imported);
	EXPECT_FALSE(Imported->IsDone());
	EXPECT_TRUE(Imported->GetImportedObjects().empty());
	int Callbacks = 0;
	Canceled->OnDone([&](const FImportResult& Done) {
		EXPECT_TRUE(Done.IsDone());
		EXPECT_TRUE(First->IsAsyncImportComplete());
		EXPECT_TRUE(Done.GetImportedObjects().empty());
		EXPECT_TRUE(Done.IsCanceled());
		++Callbacks;
	});
	Canceled->Cancel();
	EXPECT_TRUE(First->GetObjects().empty());
	EXPECT_EQ(Callbacks, 1);
	Imported->OnDone([&](const FImportResult& Done) {
		EXPECT_TRUE(Done.IsDone());
		EXPECT_TRUE(Second->IsAsyncImportComplete());
		const auto Reentered = IAssetTools::Get().ImportAssetAsync(*Second);
		ASSERT_FALSE(Reentered);
		EXPECT_TRUE(Reentered.error().contains("already running"));
		EXPECT_EQ(Second->GetImportResult(), Imported);
		ASSERT_EQ(Done.GetImportedObjects().size(), 1u);
		EXPECT_EQ(Done.GetImportedObjects().front(), Second->GetObjects().front());
		++Callbacks;
	});
	Imported->WaitUntilDone();
	ASSERT_EQ(Second->GetObjects().size(), 1u) << Imported->GetReport().Message;
	Imported->OnDone([&](const FImportResult& Done) {
		EXPECT_TRUE(Done.GetReport());
		++Callbacks;
	});
	EXPECT_EQ(Callbacks, 3);
	auto* Original = Imported->GetImportedObjects().front();

	Second->Inputs.DestinationPath += "/Retry";
	const auto Resubmitted = IAssetTools::Get().ImportAssetAsync(*Second);
	ASSERT_TRUE(Resubmitted) << Resubmitted.error();
	const auto Retry = *Resubmitted;
	ASSERT_TRUE(Retry);
	ASSERT_NE(Retry, Imported);
	ASSERT_FALSE(Retry->IsDone());
	const auto Phase = Retry->GetProgress().Phase;
	const auto Completed = Retry->GetProgress().Completed;
	Imported->WaitUntilDone();
	EXPECT_TRUE(Imported->GetReport());
	EXPECT_EQ(Imported->GetImportedObjects().front(), Original);
	EXPECT_EQ(Retry->GetProgress().Phase, Phase);
	EXPECT_EQ(Retry->GetProgress().Completed, Completed);
	EXPECT_FALSE(Retry->IsDone());
	ASSERT_EQ(Second->GetObjects().size(), 1u);
	EXPECT_NE(Second->GetObjects().front(), Original);
	ASSERT_EQ(Imported->GetImportedObjects().size(), 1u);
	EXPECT_EQ(Imported->GetImportedObjects().front(), Original);
	const auto OriginalPackage = Original->GetPackage()->GetPackagePathIdentity();
	MarkAsGarbage(Second.Get());
	Second.Reset();
	Imported->OnDone([&](const FImportResult& Done) {
		Imported.reset();
		ASSERT_EQ(Done.GetImportedObjects().size(), 1u);
		EXPECT_EQ(Done.GetImportedObjects().front(), Original);
		EXPECT_FALSE(UnloadPackage(OriginalPackage, EAssetPackageUnloadPolicy::DiscardUnsaved));
	});
	EXPECT_TRUE(UnloadPackage(OriginalPackage, EAssetPackageUnloadPolicy::DiscardUnsaved));
	EXPECT_TRUE(Canceled->IsDone());
	EXPECT_FALSE(Canceled->GetReport());
}

TEST(FSceneImportTests, DialogKeepsCompletionUntilTheHostHandlesIt)
{
	using namespace Durin;
	using namespace Durin::AssetForge::Builtins;
	const auto Fixture = InitializeFixture("DialogCompletion");
	Testing::FSceneImportTickHost Editor;
	FSceneImportDialogState Dialog;
	ASSERT_TRUE(Dialog.TryOpen());
	Dialog.Session = std::make_unique<FSceneImportPreview>(Fixture.Source, Fixture.DestinationDirectory,
		FStaticMeshImportSettings::MakeDurin(), FAssetImportOptions{.bCreateMaterials = false, .bCreateTextures = false});
	ASSERT_TRUE(AdvanceSceneSession(*Dialog.Session, EAssetImportPhase::Ready));
	Dialog.OutputPreview = Dialog.Session->PreviewOutputs(Fixture.DestinationDirectory);
	ASSERT_TRUE(Dialog.OutputPreview.bSucceeded);
	Dialog.bPreviewDirty = false;
	Dialog.Submit(Fixture.DestinationDirectory, {});
	ASSERT_TRUE(Dialog.Execution);
	ASSERT_FALSE(Dialog.TryOpen());

	const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
	while (!Dialog.Execution->IsDone() && std::chrono::steady_clock::now() < Deadline)
	{
		Editor.Tick();
		std::this_thread::yield();
	}
	ASSERT_TRUE(Dialog.Execution->IsDone());
	ASSERT_TRUE(Dialog.Tick()->GetReport()) << Dialog.Execution->GetReport().Message;
	ASSERT_FALSE(Dialog.TryOpen());
	ASSERT_TRUE(std::exchange(Dialog.bCompletionPending, false));
	ASSERT_TRUE(Dialog.TryOpen());
	EXPECT_EQ(Dialog.Tick(), nullptr);
	EXPECT_TRUE(Dialog.bPreviewDirty);
	EXPECT_TRUE(Dialog.OutputPreview.Outputs.empty());
}

TEST(FSceneImportTests, EditorTickFinishesImportAfterTheHostReleasesAllHandles)
{
	using namespace Durin;
	using namespace Durin::AssetForge::Builtins;
	const auto Fixture = InitializeFixture("BackgroundImport");
	Testing::FSceneImportTickHost Editor;
	FPackagePath MeshPath;
	{
		FSceneImportPreview Preview(Fixture.Source, Fixture.DestinationDirectory, FStaticMeshImportSettings::MakeDurin(),
			{.bCreateMaterials = false, .bCreateTextures = false});
		ASSERT_TRUE(AdvanceSceneSession(Preview, EAssetImportPhase::Ready));
		const auto Outputs = Preview.PreviewOutputs(Fixture.DestinationDirectory);
		ASSERT_TRUE(Outputs.bSucceeded);
		ASSERT_EQ(Outputs.Outputs.size(), 1u);
		MeshPath = Outputs.Outputs.front().AssetPath;
		TStrongObjectPtr<DAssetImportTask> Task(NewObject<DAssetImportTask>(GetTransientPackage(), NAME_None, EObjectFlags::Transient));
		ASSERT_TRUE(Preview.ConfigureTask(*Task, Fixture.DestinationDirectory));
		Task->Inputs.bAsync = true;
		IAssetTools::Get().ImportAssetTasks(std::array{Task.Get()});
		const auto Run = Task->GetImportResult();
		ASSERT_TRUE(Run);
		Run->OnDone([](const FImportResult&) { ADD_FAILURE() << "Detached observer ran"; });
		Run->OnDone({});
		ASSERT_FALSE(Task->IsAsyncImportComplete());
	}
	EXPECT_FALSE(FindResidentPackage(MeshPath));
	CollectGarbage(EObjectFlags::NoFlags);
	const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
	while (!FindResidentPackage(MeshPath) && std::chrono::steady_clock::now() < Deadline)
	{
		Editor.Tick();
		std::this_thread::yield();
	}
	auto* Package = FindResidentPackage(MeshPath);
	ASSERT_TRUE(Package);
	EXPECT_TRUE(Package->IsDirty());
}

static auto CheckSceneImportProviderShutdown() -> void
{
	using namespace Durin;
	const auto Fixture = InitializeFixture("TaskProviderShutdown");
	Testing::FSceneImportTickHost TickHost;
	TStrongObjectPtr<DAssetImportTask> Task(NewObject<DAssetImportTask>(Durin::GetTransientPackage(), Durin::NAME_None, EObjectFlags::Transient));
	Task->Inputs.Filename = Fixture.Source; Task->Inputs.DestinationPath = Fixture.DestinationDirectory.ToString(); Task->Inputs.bAsync = true;
	IAssetTools::Get().ImportAssetTasks(std::array{Task.Get()});
	TickHost.Tick(); // Queue scene parsing through the owning editor lane before the provider safe point.
	ASSERT_FALSE(Task->IsAsyncImportComplete());
	ASSERT_TRUE(FModuleManager::Get().UnloadModule("AssetForgeBuiltins", true));
	EXPECT_TRUE(Task->IsAsyncImportComplete()); EXPECT_TRUE(Task->GetObjects().empty());
	const std::array<std::string, 1> Files{Fixture.Source};
	EXPECT_TRUE(IAssetTools::Get().ImportAssets(Files, Fixture.DestinationDirectory.ToString(), nullptr, false, nullptr, false, true).empty());
}

TEST(FSceneImportTests, ProviderShutdownCancelsAndDrainsActiveTaskBeforeRetiringAdapter)
{
	// Shutdown leaves the provider stopped for the lifetime of the process.
	GTEST_FLAG_SET(death_test_style, "threadsafe");
	EXPECT_EXIT({
		CheckSceneImportProviderShutdown();
		Durin::ShutdownTaskSystem();
		std::_Exit(testing::Test::HasFailure() ? 1 : 0);
	}, testing::ExitedWithCode(0), "");
}
