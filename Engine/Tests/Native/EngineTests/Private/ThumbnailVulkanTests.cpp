#include "../../TestShaderCode.h"
#include "AssetForge/Builtins/PBRSurfaceMaterial.h"
#include "EngineTestEnvironment.h"
#include "NativeDObjectTestSupport.h"
#include "NativeAssetBuildEnvironment.h"
#include "NativeAuthoredShaderEnvironment.h"
#include "RenderingTest.h"
#include "Engine/Engine.h"
#include "DObject/AssetPath.h"
#include "NativeTaskEnvironment.h"
#include "RHIGlobals.h"
#include "Materials/Material.h"
#include "AssetRegistry/Publication.h"
#include "Texture/TextureCube.h"
#include "Texture/Texture2D.h"
#include "RHITransition.h"
#include "Tasks/TaskScheduler.h"
#include "DObject/PackageFormat.h"
#include "FileHelpers.h"
#include "NativeAssetBaseline.h"
#include "Materials/MaterialExpressionVector.h"
#include "Materials/MaterialExpressionScene.h"
#include "ThumbnailManagerTestSupport.h"
#include "Image/ImageDecoder.h"
#include "Image/ImageEncoder.h"
#include "DObject/PrimaryAssetId.h"
#include "Engine/StreamableManager.h"
#include "Asset/Load.h"
#include "Thumbnail/ThumbnailManager.h"
#include "NativePackageUnloadTestSupport.h"
#include "RenderResource.h"
#include "Components/PrimitiveComponent.h"
#include "Engine/Actor.h"
#include "PSOPrecacheMaterial.h"
#include "VertexFactory.h"
#include "Shader/ShaderCompilingManager.h"

#include "StaticMeshTestAccess.h"
#include "AssetForge/Builtins/PBRMaterialParameters.h"
#include "NativeAssetTestSupport.h"
#include "Misc/MountPathTestSupport.h"
#include "Misc/Paths.h"
#include "Materials/MaterialTestSupport.h"
#include "Materials/MaterialCompileLifecycle.h"
#include "Texture/TextureFactoryTestSupport.h"
#include "Asset/AssetCompilingManager.h"
#include "AssetForge/Builtins/TextureCubeImport.h"
#include "Texture/TextureCubeFactoryTestSupport.h"
#include "DynamicRHI.h"
#include "Modules/ModuleManager.h"
#include "MonaUIBackend.h"
#include "MonaTestFixtures.h"
#include "NativeTestSupport.h"
#include "Preview/PreviewMeshPaths.h"
#include "RHICommandList.h"
#include "StaticMesh/StaticMeshBuild.h"
#include "Thumbnail/ThumbnailPreviewScene.h"
#include "Thumbnail/ThumbnailRenderTarget.h"
#include "Thumbnail/AssetThumbnailTestFixtures.h"
#include "Thumbnail/MaterialThumbnailRenderer.h"
#include "Components/DirectionalLightComponent.h"
#include "Engine/Level.h"
#include "Rendering/LightSceneProxy.h"
#include "Thumbnail/AssetThumbnailPool.h"
#include "Thumbnail/AssetThumbnail.h"
#include "Thumbnail/ThumbnailRenderer.h"
#include "Thumbnail/StaticMeshThumbnailRenderer.h"
#include "Thumbnail/TextureCubeThumbnailRenderer.h"
#include "Thumbnail/TextureThumbnailRenderer.h"
#include "Preview/TexturePreview.h"
#include "VolumeTexturePreview.h"
#include "Texture/VolumeTextureData.h"
#include "Shader/ShaderMapPreparation.h"
#include "Shader/GlobalShader.h"
#include "Console/ConsoleCommand.h"
#include "Shader/Shader.h"
#include "PipelineStateCache.h"
#include "Threading/ThreadEvent.h"
#include "AssetForge/Builtins/Texture2DImport.h"

#include <vulkan/vulkan.hpp>
#include "VulkanRHIPrivate.h"

namespace Durin::Testing
{
	static TAssetBuildTestEnvironments<FGameThreadTaskEnvironment, FAuthoredShaderEnvironment> Environments;
}

namespace
{

	class FReadbackProbeRenderer final : public Durin::DThumbnailRenderer
	{
		DURIN_TEST_THUMBNAIL_RENDERER(FReadbackProbeRenderer)
	public:
		auto CanVisualizeAsset(Durin::DObject*) const -> bool override { return true; }
		bool bPrepared = false;
		int Submissions = 0;
		auto PrepareDraw(Durin::DObject*, Durin::FThumbnailDrawContext&) -> std::expected<bool, std::string> override
		{
			return bPrepared;
		}
		auto Draw(Durin::DObject*, Durin::FThumbnailDrawContext& Context) -> void override
		{
			++Submissions;
			Context.SubmitViewFamily(GetPreviewScene(), {});
		}
	};

	class FRefreshProbeRenderer final : public Durin::DThumbnailRenderer
	{
		DURIN_TEST_THUMBNAIL_RENDERER(FRefreshProbeRenderer)
	public:
		std::byte Value{32};
		int AssetRevision = 0;
		int Submissions = 0;
		int PendingPreparations = 0;
		auto PrepareDraw(Durin::DObject*, Durin::FThumbnailDrawContext&) -> std::expected<bool, std::string> override
		{
			if (!PendingPreparations) return true;
			--PendingPreparations;
			return false;
		}
		auto CanVisualizeAsset(Durin::DObject*) const -> bool override { return true; }
		auto Draw(Durin::DObject*, Durin::FThumbnailDrawContext& Context) -> void override
		{
			++Submissions;
			Context.SetValidation([this, Revision = AssetRevision] { return Revision == AssetRevision; });
			Context.SubmitImage([Value = Value](Durin::FRHICommandListImmediate& Commands, const Durin::FTextureRHIRef& Output) {
				using namespace Durin;
				const auto W = Output->GetSizeX(), H = Output->GetSizeY();
				const FByteBuffer Pixels(size_t(W) * H * 4, Value);
				Commands.UpdateTexture2D(Output, 0, 0, FUpdateTextureRegion2D(0, 0, 0, 0, W, H), W * 4, Pixels);
				Commands.Transition({Output, ERHIAccess::TransferWrite, ERHIAccess::GraphicsShaderRead});
				return true;
			});
		}
	};

	// Render completion precedes the task-scheduled GameThread publication receipt.
	// Pump until the consumer's state changes, including any queued successor upload.
	template<typename FPredicate>
	auto WaitForResourcePublication(FPredicate&& IsComplete) -> testing::AssertionResult
	{
		const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
		for (;;)
		{
			Durin::Tests::BeginThumbnailTestFrame();
			Durin::FlushRenderingCommands();
			Durin::ProcessThreadUntilIdle();
			if (IsComplete()) return testing::AssertionSuccess();
			if (std::chrono::steady_clock::now() >= Deadline)
				return testing::AssertionFailure() << "Timed out waiting for render resource publication.";
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		}
	}

	auto FinishSceneCapture(Durin::FThumbnailRenderTarget& Output, Durin::FThumbnailPreviewScene& Scene,
		Durin::FByteBuffer& Pixels, std::string& Error) -> bool
	{
		auto Submitted = Output.SubmitViewFamily(Scene, {});
		if (!Submitted) { Error = Submitted.error(); return false; }
		auto Finished = WaitForResourcePublication([&] {
			Durin::FAssetCompilingManager::Get().ProcessAsyncTasks();
			auto Result = Submitted->PollCapture();
			if (!Result) { Error = Result.error(); return true; }
			if (!*Result) return false;
			Pixels = std::move(**Result);
			return true;
		});
		if (!Finished) Error = Finished.message();
		return Finished && Error.empty();
	}

	void DrawTextureThumbnail(Durin::DThumbnailRenderer& Renderer, Durin::DObject* Object,
		Durin::FThumbnailDrawContext& Context, Durin::FThumbnailRenderTarget& Output, Durin::FByteBuffer& Pixels)
	{
		using namespace Durin;
		std::expected<bool, std::string> Ready = false;
		ASSERT_TRUE(WaitForResourcePublication([&] {
			Ready = Renderer.PrepareDraw(Object, Context);
			return !Ready || *Ready;
		}));
		ASSERT_TRUE(Ready) << Ready.error();
		FThumbnailManagerTestAccess::DrawPrepared(Renderer, Object, Context, Output);
		ASSERT_TRUE(FThumbnailManagerTestAccess::HasSubmitted(Context)) << FThumbnailManagerTestAccess::GetDiagnostic(Context);
		std::string Error;
		ASSERT_TRUE(Tests::FinishThumbnailCapture(FThumbnailManagerTestAccess::Result(Context), Pixels, Error)) << Error;
		ASSERT_TRUE(FThumbnailManagerTestAccess::Validate(Context));
	}

	class FThumbnailVulkanTests : public Durin::Testing::FRenderingTest
	{
	protected:
		virtual auto HostType() const -> Durin::EWorldType { return Durin::EWorldType::Game; }
		auto SetUp() -> void override
		{
			Durin::FMountPaths::InitDefaultMountPoints();
			const auto Root = Durin::Testing::CreateTestFixtureDirectory("ThumbnailVulkan");
			std::vector<Durin::FMountPoint> Mounts(
				Durin::FMountPaths::GetRegisteredMountPoints().begin(),
				Durin::FMountPaths::GetRegisteredMountPoints().end()
			);
			Mounts.push_back({.VirtualRoot = "/ThumbnailVulkan/", .Owner = Durin::EMountOwner::Test, .Root = Root, .bAutoScan = true, .bContentWritable = true});
			MountRegistry.emplace(Mounts);
			ASSERT_TRUE(MountRegistry->IsValid()) << MountRegistry->GetError();
			ASSERT_TRUE(Durin::RefreshAssetRegistry());
			for (const auto Name : {Durin::FThumbnailVisualContract::SphereAssetPath, Durin::PreviewMeshPaths::BoxAssetPath, Contract.EnvironmentCubePath})
			{
				Durin::FSoftObjectPath Path;
				ASSERT_TRUE(Durin::FSoftObjectPath::TryCreate(Name, Path)) << Name;
				if (!Durin::FindResidentPackage(Path.GetPackagePath()))
					PreviewPackages.push_back(Path.GetPackagePath());
			}
			ASSERT_TRUE(EngineEnv.InitForRendering(Rendering->GetRenderer(), HostType()));
			Durin::EnqueueRenderCommand("BeginThumbnailFrame", [](Durin::FRHICommandListImmediate& List) {
				List.SwitchPipeline(Durin::ERHIPipeline::Graphics);
				List.GetExecutor().SubmitBeginFrame();
			});
			bFrameStarted = true;
			Contract.Output.Width = 64;
			Contract.Output.Height = 64;
		}

		auto TearDown() -> void override
		{
			using namespace Durin;
			FAssetCompilingManager::Get().FinishAllCompilation();
			if (bFrameStarted)
			{
				// Retired renderers can still hold the preview assets until GC.
				CollectGarbage(EObjectFlags::Standalone);
				for (const auto& Path : Packages)
				{
					EXPECT_TRUE(Testing::EnsurePackageNotResident(Path, EAssetPackageUnloadPolicy::DiscardUnsaved)) << Path.ToString();
					EXPECT_TRUE(Testing::RemoveAssetPackageForTests(Path));
				}
				for (const auto& Path : PreviewPackages)
					EXPECT_TRUE(Testing::EnsurePackageNotResident(Path, EAssetPackageUnloadPolicy::DiscardUnsaved)) << Path.ToString();
				EnqueueRenderCommand("EndThumbnailFrame", [](FRHICommandListImmediate& List) {
					List.GetExecutor().SubmitEndFrame();
				});
				FlushRenderingCommands();
				FTexturePreview::ReleaseSharedResources();
			}
			EngineEnv.Reset();
			CollectGarbage(EObjectFlags::NoFlags);
			FRenderingTest::TearDown();
		}

		auto Package(const char* Name) -> Durin::FPackagePath
		{
			Durin::FPackagePath Path;
			EXPECT_TRUE(Durin::FPackagePath::TryCreate(std::string("/ThumbnailVulkan/") + Name, Path));
			Packages.push_back(Path);
			return Path;
		}
		auto ImportTexture() -> Durin::DTexture2D*
		{
			const auto Source = Durin::Testing::GetTestWorkDirectory() / "Preview.png";
			WriteMaterialTextureFixture(Source);
			const auto Result = Durin::AssetForge::Builtins::ImportTexture2DForTest(
				Source.generic_string(), Package("T_Preview").ToString()
			);
			EXPECT_TRUE(Result) << Result.Message;
			return Result.Asset;
		}
		auto ImportCube() -> Durin::DTextureCube*
		{
			const auto Result = Durin::AssetForge::Builtins::ImportTextureCubeFacesForTest(
				Durin::Tests::GetThumbnailDirectionalCubeFaces(), Package("TC_Preview").ToString()
			);
			EXPECT_TRUE(Result) << Result.Message;
			if (Result.Asset) Durin::FAssetCompilingManager::Get().FinishCompilationForObject(*Result.Asset);
			return Result.Asset;
		}
		void ReloadPreviewShaders(std::initializer_list<std::string_view> Names,
			std::vector<std::weak_ptr<Durin::FShaderMapBase>>& StartupSections)
		{
			using namespace Durin;
			std::vector<const FGlobalShaderType*> Types;
			for (const auto Name : Names)
			{
				const auto& Registered = FGlobalShaderType::GetTypeList();
				const auto It = std::ranges::find_if(Registered, [Name](const auto* Type) { return Type->GetName() == Name; });
				ASSERT_NE(It, Registered.end()) << Name;
				Types.push_back(*It);
			}
			EnqueueRenderCommand("ObserveStartupPreviewShaders", [&](FRHICommandListImmediate&) {
				for (const auto* Type : Types) StartupSections.emplace_back(GetGlobalShaderMap().FindSection(*Type));
			});
			FlushRenderingCommands();
			for (const auto& Section : StartupSections) ASSERT_FALSE(Section.expired());
			ASSERT_TRUE(FConsoleCommandRegistry::Get().Execute("renderer.reload-shaders changed").bSuccess);
			ASSERT_TRUE(WaitForResourcePublication([&] {
				bool bPublished = true;
				EnqueueRenderCommand("PublishReloadedPreviewShaders", [&](FRHICommandListImmediate& Commands) {
					Rendering->GetRenderer().BeginFrame_RenderThread(Commands);
					for (size_t Index = 0; Index < Types.size(); ++Index)
					{
						const auto Section = GetGlobalShaderMap().FindSection(*Types[Index]);
						if (!Section || Section == StartupSections[Index].lock()) bPublished = false;
					}
				});
				FlushRenderingCommands();
				return bPublished;
			}));
		}
		Durin::Testing::FScopedMountRegistryFixture SavedMountRegistry;
		std::optional<Durin::Testing::FScopedMountRegistryFixture> MountRegistry;
		std::vector<Durin::FPackagePath> Packages;
		std::vector<Durin::FPackagePath> PreviewPackages;
		Durin::Testing::FEngineTestEnvironment EngineEnv;
		bool bFrameStarted = false;
		Durin::FThumbnailVisualContract Contract;
		std::string Error;
	};

	class FEditorThumbnailVulkanTests : public FThumbnailVulkanTests
	{
		auto HostType() const -> Durin::EWorldType override { return Durin::EWorldType::Editor; }
	};
} // namespace

#if DURIN_THUMBNAIL_WATER_TESTS
TEST_F(FThumbnailVulkanTests, WaterZoneSurfaceCaptureCompletesOnPreviewSphere)
{
	using namespace Durin;
	const auto RegisteredMounts = FMountPaths::GetRegisteredMountPoints();
	std::vector<FMountPoint> Mounts(RegisteredMounts.begin(), RegisteredMounts.end());
	if (std::ranges::none_of(Mounts, [](const FMountPoint& Mount) { return Mount.VirtualRoot == "/Plugins/Water/"; }))
	{
		Mounts.push_back({.VirtualRoot = "/Plugins/Water/", .Owner = EMountOwner::Extension,
			.Root = std::filesystem::path(FPaths::EngineDir()) / "Plugins/Water/Content", .bAutoScan = true});
	}
	Testing::FScopedMountRegistryFixture WaterMount(Mounts);
	ASSERT_TRUE(WaterMount.IsValid()) << WaterMount.GetError();
	ASSERT_NE(FModuleManager::Get().LoadModule("Water"), nullptr);
	ASSERT_TRUE(RefreshAssetRegistry());
	FPackagePath MaterialPath;
	ASSERT_TRUE(FPackagePath::TryCreate("/Plugins/Water/Materials/WaterZoneSurface", MaterialPath));
	const auto Catalog = FindPackageExact(MaterialPath);
	ASSERT_TRUE(Catalog);
	ASSERT_EQ(Catalog->TopLevelAssets.size(), 1u);
	const auto& Asset = Catalog->TopLevelAssets.front();
	const FAssetData Fingerprint{.AssetPath = Asset.AssetPath, .AssetClassName = Asset.AssetClassName};
	DThumbnailManager Manager;
	auto Registration = Manager.RegisterCustomRenderer(DMaterial::StaticClass(),
		MaterialEditor::DMaterialThumbnailRenderer::StaticClass());
	ASSERT_TRUE(Registration);
	Tests::FThumbnailTestUIBackend Backend;
	Tests::FScopedActiveUIBackend BackendScope(Backend);
	FAssetThumbnailPool Pool(Manager, {.MaximumResourceWaitFrames = 0},
		{.CacheRoot = Testing::GetTestWorkDirectory() / "WaterZoneSurfaceThumbnail"});
	ASSERT_TRUE(WaitForResourcePublication([&] {
		ProcessAsyncLoading();
		FAssetCompilingManager::Get().ProcessAsyncTasks();
		Pool.AccessTexture(Fingerprint, EAssetThumbnailPriority::Visible);
		Pool.Tick();
		const auto State = Pool.Find(Fingerprint.AssetPath).State;
		return State == EAssetThumbnailState::Ready || State == EAssetThumbnailState::Failed;
	}));
	const auto Result = Pool.Find(Fingerprint.AssetPath);
	ASSERT_EQ(Result.State, EAssetThumbnailState::Ready) << Result.Diagnostic;
	EXPECT_NE(Result.Texture, nullptr);
	EXPECT_EQ(Pool.GetStats().Generation.Readbacks, 0u);

	Tests::FAssetThumbnailTestPool Capture(Contract);
	ASSERT_TRUE(Capture.IsAvailable()) << Capture.GetDiagnostic();
	FByteBuffer Background, SpherePixels;
	std::string Error;
	ASSERT_TRUE(Capture.BeginCapture(true));
	ASSERT_TRUE(Capture.FinishCapture(Background, Error)) << Error;
	Capture.Reset();
	auto* Mesh = Capture.GetSphereMesh();
	auto* Material = LoadObject<DMaterial>(Asset.AssetPath);
	ASSERT_TRUE(Mesh && Material);
	FAssetCompilingManager::Get().FinishCompilationForObject(*Mesh);
	FTransform Transform;
	Transform.Scale3D = FVector3(1.65);
	ASSERT_TRUE(Capture.SetMaterial(Mesh, Material, Transform));
	ASSERT_TRUE(Capture.BeginCapture(true));
	ASSERT_TRUE(Capture.FinishCapture(SpherePixels, Error)) << Error;
	ASSERT_EQ(SpherePixels.size(), Background.size());
	ASSERT_EQ(Background.size(), size_t(Contract.Output.Width) * Contract.Output.Height * 4);
	const size_t Center = (Contract.Output.Height / 2 * Contract.Output.Width + Contract.Output.Width / 2) * 4;
	auto Pixel = [](const FByteBuffer& Image, size_t Offset) { return std::span(Image).subspan(Offset,4); };
	EXPECT_EQ(Background[Center+3], std::byte{255});
	EXPECT_TRUE(std::ranges::equal(Pixel(SpherePixels,0), Pixel(Background,0)));
	EXPECT_FALSE(std::ranges::equal(Pixel(SpherePixels,Center).first(3), Pixel(Background,Center).first(3)));
}
#endif

TEST_F(FThumbnailVulkanTests, CaptureWaitsForPreparedShadersAndHandlesInvalidation)
{
	using namespace Durin;
	ClearShaderMapPreparations();
	std::vector<const FShaderType*> Types;
	ASSERT_TRUE(GetShaderRuntimeRequestBuildTypes(
		{.Owner = "DurinEd", .Name = "DurinEd.TextureCubeDisplay"}, Types));
	FShaderMapBase Map;
	auto Resolve = [&] { return InitializeShaderMapFromTypes(Map, Types, FShaderCompileOptions(VulkanShaderTarget)); };
	{
		FPreparedShaderMapScope Scope;
		EXPECT_EQ(Resolve().Status, EShaderMapStatus::Pending);
	}
	auto First = FShaderMapPreparation::Request("DurinEd", {"DurinEd.TextureCubeDisplay"});
	auto Second = FShaderMapPreparation::Request("DurinEd", {"DurinEd.TextureCubeDisplay"});
	ASSERT_TRUE(WaitForResourcePublication([&] {
		return First.Poll().Status != EShaderMapStatus::Pending;
	}));
	ASSERT_TRUE(First.Poll().Status == EShaderMapStatus::Ready);
	ASSERT_TRUE(Second.Poll().Status == EShaderMapStatus::Ready);
	std::ranges::reverse(Types);
	{
		FPreparedShaderMapScope Scope;
		ASSERT_TRUE(Resolve());
		for (const auto* Type : Types) EXPECT_NE(Map.GetShader(Type), nullptr);
	}
	InvalidateShaderMapPreparations();
	ASSERT_TRUE(WaitForResourcePublication([&] { return First.Poll().Status == EShaderMapStatus::Ready; }));
	ClearShaderMapPreparations();
	auto Invalid = FShaderMapPreparation::Request("DurinEd", {"Missing.Program"});
	EXPECT_EQ(Invalid.Poll().Status, EShaderMapStatus::Failed);
}

TEST_F(FThumbnailVulkanTests, SharedImageTargetReturnsIndependentReadbacksWhileNativeObservationIsPending)
{
	using namespace Durin;
	FThreadEvent Entered, Release;
	FRHIPipelineStateCache Cache(*GDynamicRHI->RHIGetCapabilities(), {
		.FindGraphics = [](const auto&) -> FGraphicsPipelineStateRHIRef { return {}; },
		.FindCompute = [](const auto&) -> FComputePipelineStateRHIRef { return {}; },
		.CreateGraphics = [](const auto&, const auto&) -> FGraphicsPipelineStateRHIRef { return {}; },
		.CreateCompute = [&](const auto&, const auto&) -> FComputePipelineStateRHIRef {
			Entered.Trigger(); Release.Wait();
			return MakeRefCount<FRHIComputePipelineState>();
		},
	});
	struct FReleaseOnExit { FThreadEvent& Event; ~FReleaseOnExit() { Event.Trigger(); } } Unlock{Release};
	auto Shader = MakeRefCount<FRHIShader>(Durin::Testing::MakeTestShaderCode(EShaderFrequency::Compute, {}));
	FComputePipelineStateInitializer Initializer; Initializer.ComputeShader = Shader;
	auto Pending = Cache.GetCompute(Initializer, "thumbnail observation");
	ASSERT_TRUE(Pending);
	ASSERT_TRUE(Entered.WaitFor(5.0));
	std::atomic<uint32> ImageCalls = 0;
	std::atomic<uint32> FailedDrawCalls = 0;
	FThumbnailRenderTarget Capture(Contract.Output);
	auto FailedSubmission = Capture.SubmitImage([&FailedDrawCalls](FRHICommandListImmediate&, const FTextureRHIRef&) {
		++FailedDrawCalls;
		return false;
	});
	ASSERT_TRUE(FailedSubmission);
	FByteBuffer MissingPixels;
	std::string DrawError;
	EXPECT_FALSE(Tests::FinishThumbnailCapture(*FailedSubmission, MissingPixels, DrawError));
	EXPECT_EQ(DrawError, "The thumbnail image renderer did not produce an output.");
	EXPECT_TRUE(MissingPixels.empty());
	EXPECT_EQ(FailedDrawCalls.load(), 1u);
	auto Submit = [&](std::byte Value) {
		return Capture.SubmitImage([&ImageCalls, Value](FRHICommandListImmediate& Commands, const FTextureRHIRef& Output) {
			++ImageCalls;
			auto W = Output->GetSizeX(), H = Output->GetSizeY();
			const FByteBuffer Pixels(static_cast<size_t>(W) * H * 4, Value);
			Commands.UpdateTexture2D(Output, 0, 0, FUpdateTextureRegion2D(0, 0, 0, 0, W, H), W * 4, Pixels);
			Commands.Transition({Output, ERHIAccess::TransferWrite, ERHIAccess::GraphicsShaderRead});
			return true;
		});
	};
	auto First = Submit(std::byte{127});
	auto Second = Submit(std::byte{63});
	ASSERT_TRUE(First);
	ASSERT_TRUE(Second);
	FByteBuffer Pixels;
	ASSERT_TRUE(Tests::FinishThumbnailCapture(*Second, Pixels, Error)) << Error;
	EXPECT_EQ(Pixels, FByteBuffer(size_t(Contract.Output.Width) * Contract.Output.Height * 4, std::byte{63}));
	ASSERT_TRUE(Tests::FinishThumbnailCapture(*First, Pixels, Error)) << Error;
	EXPECT_EQ(Pixels, FByteBuffer(size_t(Contract.Output.Width) * Contract.Output.Height * 4, std::byte{127}));
	EXPECT_EQ(ImageCalls.load(), 2u);
	EXPECT_EQ(Pending->GetState(), ERHIPipelineState::Pending);
}

TEST_F(FThumbnailVulkanTests, MaterialThumbnailSizesRefreshAndReleaseIndependently)
{
	using namespace Durin;
	DMaterial* Material = nullptr;
	const auto Path = Package("M_UnsavedThumbnail");
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Material));
	auto Recipe = Durin::AssetForge::Builtins::MakePBRSurfaceMaterialMRExpressions();
	ASSERT_TRUE(Recipe.Apply(*Material));
	const auto Color = AssetForge::Builtins::MaterialParameters::BaseColorName();
	ASSERT_TRUE(Material->SetVectorParameterValue(Color, FVector3(1, 0.01, 0.01)));
	ASSERT_TRUE(RequestMaterialRecompile(*Material));
	FAssetCompilingManager::Get().FinishCompilationForObject(*Material);
	ASSERT_TRUE(SavePackage(Material->GetPackage()));
	ASSERT_TRUE(RefreshAssetRegistry(EAssetRegistryScanMode::FullValidation));
	const auto Asset = FindAssetExact(Testing::MakePackageLeafTopLevelAssetPathForTests(Path));
	ASSERT_TRUE(Asset);
	DThumbnailManager Manager;
	auto Registration = Manager.RegisterCustomRenderer(DMaterial::StaticClass(), MaterialEditor::DMaterialThumbnailRenderer::StaticClass());
	ASSERT_TRUE(Registration);
	Tests::FThumbnailTestUIBackend Backend;
	Tests::FScopedActiveUIBackend Scope(Backend);
	const auto Root = Testing::GetTestWorkDirectory() / "UnsavedMaterialThumbnail";
	Testing::RemoveTestWorkDirectory(Root);
	FAssetThumbnailPool Pool(Manager, {.MaximumResourceWaitFrames = 0}, {.CacheRoot = Root});
	std::optional<FAssetThumbnail> Small(std::in_place, *Asset.Asset, 64, 64, &Pool);
	FAssetThumbnail Large(*Asset.Asset, 256, 256, &Pool);
	Small->AccessTexture();
	Large.AccessTexture();
	EXPECT_EQ(Pool.GetStats().QueuedJobs, 2u);
	auto Pump = [&] {
		ProcessAsyncLoading();
		FAssetCompilingManager::Get().ProcessAsyncTasks();
		Pool.Tick();
	};
	ASSERT_TRUE(WaitForResourcePublication([&] {
		Pump();
		return Pool.GetStats().TexturesPublished == 2 && Pool.GetStats().Generation.CacheWrites == 2;
	}));
	EXPECT_EQ(Pool.GetStats().CaptureOutputCreations, 2u);
	std::vector<uint32> CachedSizes;
	for (const auto& Entry : std::filesystem::recursive_directory_iterator(Root))
		if (Entry.path().extension() == ".png")
		{
			auto Decoded = Image::DecodeImageFromFile(Entry.path().generic_string());
			ASSERT_TRUE(Decoded);
			EXPECT_EQ(Decoded->Width, Decoded->Height);
			CachedSizes.push_back(Decoded->Width);
		}
	std::ranges::sort(CachedSizes);
	EXPECT_EQ(CachedSizes, (std::vector<uint32>{64, 256}));
	FThumbnailRenderTarget ReadDisplay(Contract.Output);
	auto ReadCenter = [&](const FAssetThumbnail& Thumbnail, bool bRed) {
		const auto View = Thumbnail.GetView();
		const FTextureRHIRef Display = View.Texture;
		EXPECT_EQ(View.Width, Thumbnail.GetWidth());
		EXPECT_EQ(View.Height, Thumbnail.GetHeight());
		ASSERT_NE(Display, nullptr);
		EXPECT_EQ(Display->GetSizeX(), Thumbnail.GetWidth());
		EXPECT_EQ(Display->GetSizeY(), Thumbnail.GetHeight());
		auto Capture = ReadDisplay.SubmitImage([Display](FRHICommandListImmediate& Commands, const FTextureRHIRef& Output) {
			return RenderTexturePreview(Commands, Display, Output->GetSizeX(), Output->GetSizeY(), {}, Output) != nullptr;
		});
		ASSERT_TRUE(Capture);
		FByteBuffer Pixels;
		ASSERT_TRUE(Tests::FinishThumbnailCapture(*Capture, Pixels, Error)) << Error;
		const size_t Center = 4 * (Contract.Output.Width * (Contract.Output.Height / 2) + Contract.Output.Width / 2);
		ASSERT_GT(Pixels.size(), Center + 1);
		if (bRed) EXPECT_GT(Pixels[Center], Pixels[Center + 1]);
		else EXPECT_GT(Pixels[Center + 1], Pixels[Center]);
	};
	ASSERT_NO_FATAL_FAILURE(ReadCenter(*Small, true));
	ASSERT_NO_FATAL_FAILURE(ReadCenter(Large, true));
	const FTextureRHIRef InitialSmall = Small->GetView().Texture;
	const FTextureRHIRef InitialLarge = Large.GetView().Texture;
	Small->RefreshThumbnail();
	ASSERT_TRUE(WaitForResourcePublication([&] {
		Pump();
		return Pool.GetStats().TexturesPublished == 3 && Pool.GetStats().Generation.CacheWrites == 3;
	}));
	EXPECT_NE(Small->GetView().Texture, InitialSmall.GetReference());
	EXPECT_EQ(Large.GetView().Texture, InitialLarge.GetReference());
	Material->PostEditChangeProperty({.ChangeType = EPropertyChangeType::Interactive});
	Pool.Tick(false);
	EXPECT_EQ(Pool.GetStats().QueuedJobs, 0u);
	const auto SavedStats = Pool.GetStats().Generation;
	ASSERT_TRUE(Material->SetParameterValueEditorOnly(Color, FMaterialParameterMetadata(
		FMaterialParameterValue::MakeVector4(FVector4(0.01, 1, 0.01, 0)))));
	ASSERT_TRUE(Material->GetPackage()->IsDirty());
	ASSERT_TRUE(WaitForResourcePublication([&] { Pump(); return Pool.GetStats().TexturesPublished == 5; }));
	EXPECT_NE(Large.GetView().Texture, InitialLarge.GetReference());
	EXPECT_FALSE(EnumHasAnyFlags(Small->GetView().Texture->GetFlags(), ETextureCreateFlags::CPUReadback));
	EXPECT_FALSE(EnumHasAnyFlags(Large.GetView().Texture->GetFlags(), ETextureCreateFlags::CPUReadback));
	EXPECT_EQ(Pool.GetStats().SubmittedDraws, 0u);
	EXPECT_EQ(Pool.GetStats().Generation.Readbacks, SavedStats.Readbacks);
	EXPECT_EQ(Pool.GetStats().Generation.CacheWrites, SavedStats.CacheWrites);
	ASSERT_NO_FATAL_FAILURE(ReadCenter(*Small, false));
	ASSERT_NO_FATAL_FAILURE(ReadCenter(Large, false));
	ASSERT_TRUE(Material->SetVectorParameterValue(Color, FVector3(1, 0.01, 0.01)));
	ASSERT_TRUE(WaitForResourcePublication([&] { Pump(); return Pool.GetStats().TexturesPublished == 7; }));
	ASSERT_NO_FATAL_FAILURE(ReadCenter(*Small, true));
	ASSERT_NO_FATAL_FAILURE(ReadCenter(Large, true));
	EXPECT_EQ(Pool.GetStats().SubmittedDraws, 0u);
	const auto Before = Pool.GetStats();
	Large.RefreshThumbnail();
	ASSERT_TRUE(WaitForResourcePublication([&] { Pump(); return Pool.GetStats().CapturesStarted > Before.CapturesStarted; }));
	ASSERT_EQ(Pool.GetStats().SubmittedDraws, 1u);
	ASSERT_EQ(Pool.GetStats().Generation.Readbacks, Before.Generation.Readbacks);
	Small.reset();
	EXPECT_EQ(Pool.GetStats().Referencers, 1u);
	ASSERT_TRUE(WaitForResourcePublication([&] { Pump(); return Pool.GetStats().TexturesPublished == Before.TexturesPublished + 1; }));
	EXPECT_EQ(Pool.GetStats().CapturesStarted, Before.CapturesStarted + 1);
	ASSERT_NO_FATAL_FAILURE(ReadCenter(Large, true));
	EXPECT_EQ(Pool.GetStats().Generation.CacheWrites, 3u);
	EXPECT_TRUE(Material->GetPackage()->IsDirty());

	Small.emplace(*Asset.Asset, 64, 64, &Pool);
	const auto Warm = Pool.GetStats();
	for (int Pair = 0; Pair != 4; ++Pair)
	{
		for (auto* Thumbnail : {&*Small, &Large})
		{
			ASSERT_NE(Thumbnail->AccessTexture().Texture, nullptr);
			Pump();
		}
	}
	EXPECT_EQ(Pool.GetStats().CapturesStarted, Warm.CapturesStarted);
	EXPECT_EQ(Pool.GetStats().CaptureOutputCreations, Warm.CaptureOutputCreations);
	for (int Pair = 0; Pair != 4; ++Pair)
	{
		for (auto* Thumbnail : {&*Small, &Large})
		{
			const auto Uploads = Pool.GetStats().TexturesPublished;
			Thumbnail->RefreshThumbnail();
			ASSERT_TRUE(WaitForResourcePublication([&] { Pump(); return Pool.GetStats().TexturesPublished == Uploads + 1; }));
		}
	}
	const auto After = Pool.GetStats();
	EXPECT_EQ(After.CapturesStarted - Warm.CapturesStarted, 8u);
	EXPECT_EQ(After.CaptureOutputCreations, Warm.CaptureOutputCreations + 8);
	ASSERT_NO_FATAL_FAILURE(ReadCenter(*Small, true));
	ASSERT_NO_FATAL_FAILURE(ReadCenter(Large, true));

	// Every redraw owns a distinct display candidate, including repeated sizes.
	FAssetThumbnail Medium(*Asset.Asset, 128, 128, &Pool);
	Medium.AccessTexture();
	ASSERT_TRUE(WaitForResourcePublication([&] { Pump(); return Pool.GetStats().TexturesPublished == After.TexturesPublished + 1; }));
	EXPECT_EQ(Pool.GetStats().CaptureOutputCreations, After.CaptureOutputCreations + 1);
	Large.RefreshThumbnail();
	ASSERT_TRUE(WaitForResourcePublication([&] { Pump(); return Pool.GetStats().TexturesPublished == After.TexturesPublished + 2; }));
	EXPECT_EQ(Pool.GetStats().CaptureOutputCreations, After.CaptureOutputCreations + 2);
	Small->RefreshThumbnail();
	ASSERT_TRUE(WaitForResourcePublication([&] { Pump(); return Pool.GetStats().TexturesPublished == After.TexturesPublished + 3; }));
	EXPECT_EQ(Pool.GetStats().CaptureOutputCreations, After.CaptureOutputCreations + 3);
}

TEST_F(FThumbnailVulkanTests, MaterialSphereRetainsReadyPSOsAndIsolatesConsecutiveDraws)
{
	using namespace Durin;
	DMaterial* Red = nullptr;
	DMaterial* Green = nullptr;
	auto MakeMaterial = [&](const char* Name, FVector3 Color, DMaterial*& Material) {
		ASSERT_TRUE(CreatePackageLeafAssetForTesting(Package(Name), Material));
		auto Recipe = Durin::AssetForge::Builtins::MakePBRSurfaceMaterialMRExpressions();
		ASSERT_TRUE(Recipe.Apply(*Material));
		ASSERT_TRUE(Material->SetVectorParameterValue(AssetForge::Builtins::MaterialParameters::BaseColorName(), Color));
		ASSERT_TRUE(RequestMaterialRecompile(*Material));
		FAssetCompilingManager::Get().FinishCompilationForObject(*Material);
		ASSERT_TRUE(SavePackage(Material->GetPackage()));
	};
	ASSERT_NO_FATAL_FAILURE(MakeMaterial("M_RedSphere", FVector3(1, 0.01, 0.01), Red));
	ASSERT_NO_FATAL_FAILURE(MakeMaterial("M_GreenSphere", FVector3(0.01, 1, 0.01), Green));
	auto Renderer = MakeThumbnailRenderer<MaterialEditor::DMaterialThumbnailRenderer>();
	FThumbnailDrawContext ContextA(Red), ContextB(Green);
	FThumbnailRenderTarget SharedTarget(Contract.Output);
	auto Prepare = [&](DMaterial* Material, FThumbnailDrawContext& Context) {
		std::expected<bool, std::string> Ready = false;
		ASSERT_TRUE(WaitForResourcePublication([&] {
			ProcessAsyncLoading();
			FAssetCompilingManager::Get().ProcessAsyncTasks();
			Ready = Renderer->PrepareDraw(Material, Context);
			auto* Actor = Renderer->GetPreviewScene().GetPreviewActor();
			auto* Component = Actor ? Actor->FindComponentByExactClass<DStaticMeshComponent>() : nullptr;
			if (Component && Component->GetStaticMesh())
			{
				EXPECT_TRUE(Component->GetOverrideMaterials().empty());
			}
			return !Ready || *Ready;
		}));
		ASSERT_TRUE(Ready) << Ready.error();
	};
	auto Draw = [&](DMaterial* Material, FThumbnailDrawContext& Context, FThumbnailRenderTarget& Output) {
		FThumbnailManagerTestAccess::DrawPrepared(*Renderer, Material, Context, Output);
		ASSERT_TRUE(FThumbnailManagerTestAccess::HasSubmitted(Context)) << FThumbnailManagerTestAccess::GetDiagnostic(Context);
		auto* Component = Renderer->GetPreviewScene().GetPreviewActor()->FindComponentByExactClass<DStaticMeshComponent>();
		ASSERT_NE(Component, nullptr);
		EXPECT_NE(Component->GetStaticMesh(), nullptr);
		EXPECT_TRUE(Component->GetOverrideMaterials().empty());
	};
	ASSERT_NO_FATAL_FAILURE(Prepare(Red, ContextA));
	ASSERT_NO_FATAL_FAILURE(Prepare(Green, ContextB));
	ASSERT_NO_FATAL_FAILURE(Draw(Red, ContextA, SharedTarget));
	FByteBuffer GreenReference, RedReference;
	ASSERT_NO_FATAL_FAILURE(Draw(Green, ContextB, SharedTarget));
	ASSERT_TRUE(Tests::FinishThumbnailCapture(FThumbnailManagerTestAccess::Result(ContextB), GreenReference, Error)) << Error;
	ASSERT_TRUE(Tests::FinishThumbnailCapture(FThumbnailManagerTestAccess::Result(ContextA), RedReference, Error)) << Error;
	const size_t Center = 4 * (Contract.Output.Width * (Contract.Output.Height / 2) + Contract.Output.Width / 2);
	ASSERT_EQ(RedReference.size(), size_t(Contract.Output.Width) * Contract.Output.Height * 4);
	ASSERT_EQ(GreenReference.size(), RedReference.size());
	EXPECT_GT(RedReference[Center], RedReference[Center + 1]);
	EXPECT_GT(GreenReference[Center + 1], GreenReference[Center]);

	// The first captures must already include the same studio lighting as warm draws.
	ASSERT_TRUE(FThumbnailManagerTestAccess::Validate(ContextA));
	ASSERT_TRUE(FThumbnailManagerTestAccess::Validate(ContextB));
	ASSERT_NE(RedReference, GreenReference);

	// Submit both families before polling either output, then consume in reverse order.
	ASSERT_NO_FATAL_FAILURE(Draw(Red, ContextA, SharedTarget));
	ASSERT_TRUE(FThumbnailManagerTestAccess::HasSubmitted(ContextA));
	ASSERT_NO_FATAL_FAILURE(Draw(Green, ContextB, SharedTarget));
	ASSERT_TRUE(FThumbnailManagerTestAccess::HasSubmitted(ContextB));
	FByteBuffer GreenPixels, RedPixels;
	ASSERT_TRUE(Tests::FinishThumbnailCapture(FThumbnailManagerTestAccess::Result(ContextB), GreenPixels, Error)) << Error;
	ASSERT_TRUE(Tests::FinishThumbnailCapture(FThumbnailManagerTestAccess::Result(ContextA), RedPixels, Error)) << Error;
	EXPECT_EQ(RedPixels, RedReference);
	EXPECT_EQ(GreenPixels, GreenReference);

	// Removing any one studio light must change the deferred material sphere.
	std::vector<DDirectionalLightComponent*> Lights;
	for (const auto& Actor : Renderer->GetPreviewScene().GetWorld()->GetPersistentLevel()->GetActors())
		if (auto* Light = Actor->FindComponentByExactClass<DDirectionalLightComponent>())
			Lights.push_back(Light);
	ASSERT_EQ(Lights.size(), 3u);
	for (auto* Light : Lights)
	{
		const auto Data = Light->GetSceneData();
		SCOPED_TRACE(Data.Intensity);
		Light->SetIntensity(0.0f);
		ASSERT_NO_FATAL_FAILURE(Draw(Red, ContextA, SharedTarget));
		FByteBuffer WithoutLight;
		ASSERT_TRUE(Tests::FinishThumbnailCapture(FThumbnailManagerTestAccess::Result(ContextA), WithoutLight, Error)) << Error;
		EXPECT_NE(WithoutLight, RedReference);
		Light->SetIntensity(Data.Intensity);
	}

	// Translucency uses the forward shader even in a deferred family.
	auto Properties = Green->GetStaticProperties();
	Properties.BlendMode = EMaterialBlendMode::Translucent;
	ASSERT_TRUE(Green->SetStaticProperties(Properties));
	ASSERT_TRUE(RequestMaterialRecompile(*Green));
	FAssetCompilingManager::Get().FinishCompilationForObject(*Green);
	FThumbnailDrawContext ForwardContext(Green);
	ASSERT_NO_FATAL_FAILURE(Prepare(Green, ForwardContext));
	auto CaptureForward = [&](FByteBuffer& Pixels) {
		ASSERT_NO_FATAL_FAILURE(Draw(Green, ForwardContext, SharedTarget));
		ASSERT_TRUE(Tests::FinishThumbnailCapture(FThumbnailManagerTestAccess::Result(ForwardContext), Pixels, Error)) << Error;
	};
	FByteBuffer AllLights, MainOnly, NoLights;
	ASSERT_NO_FATAL_FAILURE(CaptureForward(AllLights));
	DDirectionalLightComponent* Main = nullptr;
	for (auto* Light : Lights)
	{
		if (Light->GetSceneData().ForwardShadingPriority == 2) Main = Light;
		else Light->SetIntensity(0.0f);
	}
	ASSERT_NE(Main, nullptr);
	ASSERT_NO_FATAL_FAILURE(CaptureForward(MainOnly));
	EXPECT_EQ(MainOnly, AllLights);
	Main->SetIntensity(0.0f);
	ASSERT_NO_FATAL_FAILURE(CaptureForward(NoLights));
	EXPECT_NE(NoLights, MainOnly);
}

namespace
{
	auto MakeThumbnailTetrahedron() -> Durin::FMeshDescription
	{
		using namespace Durin;
		FMeshDescription Geometry;
		Geometry.PolygonGroups.push_back({.Name = "Default", .SourceMaterialIndex = 0, .SourceName = "Default"});
		auto& Section = Geometry.Sections.emplace_back();
		Section.Name = "Tetrahedron";
		Section.Positions = {FVector3f(-0.6f, -0.5f, -0.4f), FVector3f(0.7f, -0.4f, -0.3f),
			FVector3f(0.0f, 0.8f, -0.2f), FVector3f(0.1f, 0.0f, 0.9f)};
		Section.Indices = {0, 2, 1, 0, 1, 3, 1, 2, 3, 2, 0, 3};
		return Geometry;
	}
}

TEST_F(FThumbnailVulkanTests, StaticMeshDrawWaitsForMaterialPublication)
{
	using namespace Durin;
	DStaticMesh* Mesh = nullptr;
	const auto MeshPath = Package("SM_MaterialPublication");
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(MeshPath, Mesh));
	auto Geometry = MakeThumbnailTetrahedron();
	ASSERT_TRUE(FStaticMeshTestAccess::Build(Mesh, std::move(Geometry)));
	Mesh->RequestRenderDataAndResources();
	ASSERT_TRUE(WaitForResourcePublication([&] {
		return Mesh->GetRenderResourceStatus().Readiness == EStaticMeshRenderResourceReadiness::Ready;
	}));
	DMaterial* Material = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Package("M_MaterialPublication"), Material));
	auto Recipe = Durin::AssetForge::Builtins::MakePBRSurfaceMaterialMRExpressions();
	ASSERT_TRUE(Recipe.Apply(*Material));
	ASSERT_TRUE(Material->SetVectorParameterValue(AssetForge::Builtins::MaterialParameters::BaseColorName(), FVector3(1, 0.01, 0.01)));
	ASSERT_TRUE(RequestMaterialRecompile(*Material));
	Mesh->SetMaterialSlotDefaultMaterial(0, Material);
	ASSERT_TRUE(SavePackage(Material->GetPackage()));
	ASSERT_TRUE(SavePackage(Mesh->GetPackage()));
	ASSERT_FALSE(Material->GetGameThreadShaderMap());

	const auto AssetPath = Testing::MakePackageLeafAssetObjectPathForTests(MeshPath);
	auto ExtensionOwner = Durin::MakeThumbnailRenderer<StaticMeshEditor::DStaticMeshThumbnailRenderer>();
	auto& Extension = *ExtensionOwner;
	const auto Catalog = FindPackageExact(MeshPath);
	ASSERT_TRUE(Catalog);
	auto Context = std::make_unique<FThumbnailDrawContext>(Mesh);
	auto Load = GetStreamableManager().RequestAsyncLoad(AssetPath, {}, DStaticMesh::StaticClass());
	// Deliberately withhold material completion publication, while mesh resources
	// and asynchronous loading finish. This needs no sleeps or worker gate.
	ASSERT_TRUE(WaitForResourcePublication([&] {
		ProcessAsyncLoading();
		return Load->IsComplete();
	}));
	ASSERT_FALSE(Material->GetGameThreadShaderMap());
	for (int Frame = 0; Frame < 3; ++Frame)
	{
		EXPECT_EQ(Extension.PrepareDraw(Mesh, *Context), false);
		GEngine->Tick(1.0f / 60.0f, false);
		Tests::BeginThumbnailTestFrame();
		FlushRenderingCommands();
		EXPECT_FALSE(Material->GetGameThreadShaderMap());
	}
	ASSERT_TRUE(FThumbnailManagerTestAccess::IsWaiting(*Context));
	EXPECT_TRUE(FThumbnailManagerTestAccess::GetDiagnostic(*Context).empty());

	FAssetCompilingManager::Get().FinishCompilationForObject(*Material);
	ASSERT_TRUE(Material->GetMaterialCompileStatus().IsCurrent());
	ASSERT_EQ(Extension.PrepareDraw(Mesh, *Context), false);
	std::expected<bool, std::string> Ready = false;
	ASSERT_TRUE(WaitForResourcePublication([&] {
		// The studio cubemap is compiled asynchronously after the preview scene is created.
		FAssetCompilingManager::Get().ProcessAsyncTasks();
		Ready = Extension.PrepareDraw(Mesh, *Context);
		return !Ready || *Ready;
	}));
	ASSERT_TRUE(Ready) << Ready.error();
	FThumbnailRenderTarget Preview(Contract.Output);
	auto Draw = [&] {
		FThumbnailManagerTestAccess::DrawPrepared(Extension, Mesh, *Context, Preview);
		auto* Component = Extension.GetPreviewScene().GetPreviewActor()->FindComponentByExactClass<DStaticMeshComponent>();
		EXPECT_NE(Component, nullptr);
		if (Component) EXPECT_EQ(Component->GetStaticMesh(), nullptr);
	};
	Draw();
	ASSERT_TRUE(FThumbnailManagerTestAccess::HasSubmitted(*Context)) << FThumbnailManagerTestAccess::GetDiagnostic(*Context);
	FByteBuffer ColdPixels;
	ASSERT_TRUE(Tests::FinishThumbnailCapture(FThumbnailManagerTestAccess::Result(*Context), ColdPixels, Error)) << Error;
	ASSERT_EQ(ColdPixels.size(), Contract.Output.Width * Contract.Output.Height * 4u);
	size_t RedMeshPixels = 0;
	for (size_t Alpha = 3; Alpha < ColdPixels.size(); Alpha += 4)
		if (ColdPixels[Alpha] == std::byte{255} && ColdPixels[Alpha - 3] > ColdPixels[Alpha - 2]
			&& ColdPixels[Alpha - 3] > ColdPixels[Alpha - 1]) ++RedMeshPixels;
	EXPECT_GT(RedMeshPixels, 0u);
	FShaderCompilingManager::Get().FinishAllCompilation();
	FlushRenderingCommands();
	Draw();
	FByteBuffer WarmPixels;
	ASSERT_TRUE(Tests::FinishThumbnailCapture(FThumbnailManagerTestAccess::Result(*Context), WarmPixels, Error)) << Error;
	EXPECT_EQ(WarmPixels, ColdPixels);
	// A uniform edit can invalidate captured pixels without replacing the compiled program.
	const auto Program = Material->GetGameThreadShaderMap();
	const auto Color = AssetForge::Builtins::MaterialParameters::BaseColorName();
	ASSERT_TRUE(Material->SetVectorParameterValue(Color, FVector3(0.01, 1, 0.01)));
	ASSERT_EQ(Material->GetGameThreadShaderMap(), Program);
	EXPECT_FALSE(FThumbnailManagerTestAccess::Validate(*Context));
	ASSERT_TRUE(Material->SetVectorParameterValue(Color, FVector3(1, 0.01, 0.01)));
	ASSERT_TRUE(FThumbnailManagerTestAccess::Validate(*Context));

	auto Properties = Material->GetStaticProperties();
	Properties.bTwoSided = !Properties.bTwoSided;
	ASSERT_TRUE(Material->SetStaticProperties(Properties));
	EXPECT_FALSE(FThumbnailManagerTestAccess::Validate(*Context));
	// Cancellation of a recompile can retain a current accepted program. Use
	// a cold material to exercise a terminal failure with no renderable fallback.
	DMaterial* Uncompiled = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Package("M_CanceledThumbnail"), Uncompiled));
	ASSERT_TRUE(SavePackage(Uncompiled->GetPackage()));
	Mesh->SetMaterialSlotDefaultMaterial(0, Uncompiled);
	ASSERT_TRUE(RequestMaterialRecompile(*Uncompiled));
	ASSERT_FALSE(Uncompiled->GetMaterialCompileStatus().IsCurrent());
	FAssetCompilingManager::Get().MarkCompilationAsCanceled(*Uncompiled);
	ASSERT_FALSE(Uncompiled->GetGameThreadShaderMap());

	Context.reset();
	Context = std::make_unique<FThumbnailDrawContext>(Mesh);
	const auto Failed = Extension.PrepareDraw(Mesh, *Context);
	ASSERT_FALSE(Failed.has_value());
	EXPECT_FALSE(Failed.error().empty());
	Context.reset();
	auto* PreviewActor = Extension.GetPreviewScene().GetPreviewActor();
	ASSERT_NE(PreviewActor, nullptr);
	auto* PreviewComponent = PreviewActor->FindComponentByExactClass<DStaticMeshComponent>();
	ASSERT_NE(PreviewComponent, nullptr);
	EXPECT_EQ(PreviewComponent->GetStaticMesh(), nullptr);
}

TEST_F(FThumbnailVulkanTests, PreparedParkedJobsSubmitWithinTheVisibleFrameBudget)
{
	using namespace Durin;
	DThumbnailManager Manager;
	auto Background = MakeThumbnailRenderer<FReadbackProbeRenderer>();
	auto Visible = MakeThumbnailRenderer<FReadbackProbeRenderer>();
	auto BackgroundRegistration = FThumbnailManagerTestAccess::RegisterScoped(Manager, Background.Get(), "DBackgroundThumbnail");
	auto VisibleRegistration = FThumbnailManagerTestAccess::RegisterScoped(Manager, Visible.Get(), "DVisibleThumbnail");
	ASSERT_TRUE(BackgroundRegistration);
	ASSERT_TRUE(VisibleRegistration);
	FAssetRegistryDelta Delta{.ExpectedRevision = GetAssetCatalogRevision()};
	auto MakeAsset = [&](const char* Path, const char* Class) {
		FPackagePath PackagePath;
		EXPECT_TRUE(FPackagePath::TryCreate(Path, PackagePath));
		FAssetData Asset{.AssetPath = Testing::MakePackageLeafTopLevelAssetPathForTests(PackagePath), .AssetClassName = Class};
		Delta.Adds.push_back({.PackagePath = PackagePath, .TopLevelAssets = {Asset},
			.FormatVersion = 1, .ObjectCount = 1, .FileSize = 1, .LastWriteTimeTicks = 1});
		return Asset;
	};
	const auto Older = MakeAsset("/ThumbnailVulkan/Older", "DBackgroundThumbnail");
	const auto A = MakeAsset("/ThumbnailVulkan/VisibleA", "DVisibleThumbnail");
	const auto B = MakeAsset("/ThumbnailVulkan/VisibleB", "DVisibleThumbnail");
	ASSERT_TRUE(PublishAssetRegistryDelta(std::move(Delta)));
	FAssetThumbnailPool Pool(Manager, {.MaximumRendersPerFrame = 2, .ResourcePollIntervalFrames = 1},
		{.CacheRoot = Testing::GetTestWorkDirectory() / "ParkedSubmissionBudget"});
	Pool.Prefetch(Older);
	ASSERT_TRUE(WaitForResourcePublication([&] { Pool.Tick(); return Pool.GetStats().ParkedResourceWaits == 1; }));
	Pool.AccessTexture(A, EAssetThumbnailPriority::Visible);
	Pool.AccessTexture(B, EAssetThumbnailPriority::Visible);
	ASSERT_TRUE(WaitForResourcePublication([&] { Pool.Tick(); return Pool.GetStats().ParkedResourceWaits == 3; }));
	Visible->bPrepared = Background->bPrepared = true;
	Pool.AccessTexture(A, EAssetThumbnailPriority::Visible);
	Pool.AccessTexture(B, EAssetThumbnailPriority::Visible);
	Pool.Tick();
	EXPECT_EQ(Visible->Submissions, 2);
	EXPECT_EQ(Background->Submissions, 0);
	EXPECT_EQ(Pool.GetStats().ParkedResourceWaits, 1u);
	EXPECT_EQ(Pool.GetStats().CapturesStarted, 2u);
	EXPECT_EQ(Pool.GetStats().Generation.Readbacks, 0u);
	EXPECT_EQ(Pool.Find(A.AssetPath).State, EAssetThumbnailState::Pending);
	Pool.Tick();
	EXPECT_EQ(Background->Submissions, 1);
}

TEST_F(FThumbnailVulkanTests, PausedAdmissionsDeliverCacheHitsAndBudgetColdDraws)
{
	using namespace Durin;
	DThumbnailManager Manager;
	auto Probe = MakeThumbnailRenderer<FReadbackProbeRenderer>();
	auto Registration = FThumbnailManagerTestAccess::RegisterScoped(Manager, Probe.Get(), "DCacheAdmissionProbe");
	ASSERT_TRUE(Registration);
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/ThumbnailVulkan/CacheAdmissionProbe", Path));
	const FAssetData Asset{.AssetPath = Testing::MakePackageLeafTopLevelAssetPathForTests(Path), .AssetClassName = "DCacheAdmissionProbe"};
	FAssetRegistryDelta Delta{.ExpectedRevision = GetAssetCatalogRevision()};
	Delta.Adds.push_back({.PackagePath = Path, .TopLevelAssets = {Asset}, .FormatVersion = 1,
		.ObjectCount = 1, .FileSize = 1, .LastWriteTimeTicks = 1});
	ASSERT_TRUE(PublishAssetRegistryDelta(std::move(Delta)));
	Tests::FThumbnailTestUIBackend Backend;
	Tests::FScopedActiveUIBackend Scope(Backend);
	const auto Root = Testing::GetTestWorkDirectory() / "PausedCacheAdmissions";
	Testing::RemoveTestWorkDirectory(Root);
	{
		FAssetThumbnailPool Seed(Manager, {}, {.CacheRoot = Root});
		Probe->bPrepared = true;
		Seed.AccessTexture(Asset, EAssetThumbnailPriority::Visible, 64, 64);
		ASSERT_TRUE(WaitForResourcePublication([&] {
			Seed.Tick();
			return Seed.GetStats().Generation.CacheWrites == 1;
		}));
	}
	FAssetThumbnailBudgets Budgets;
	Budgets.MaximumAdmissionsPerFrame = 3;
	Budgets.MaximumParkedRenderedJobs = 2;
	Budgets.MaximumRendersPerFrame = 1;
	Budgets.ResourcePollIntervalFrames = 1;
	Budgets.FrameTimeAllowanceSeconds = 1.0;
	FAssetThumbnailPool Pool(Manager, Budgets, {.CacheRoot = Root});
	Probe->bPrepared = false;
	for (uint32 Size : {32u, 48u, 64u, 96u})
		Pool.AccessTexture(Asset, EAssetThumbnailPriority::Visible, Size, Size);
	Pool.Tick();
	ASSERT_EQ(Pool.GetStats().Generation.Jobs, 3u);
	ASSERT_EQ(Pool.GetStats().UploadsQueued, 0u);
	ASSERT_EQ(Pool.GetStats().QueuedJobs, 1u);

	// Two disk misses occupy both preparation slots. The third read hits disk.
	ASSERT_TRUE(WaitForResourcePublication([&] {
		Pool.Tick(false);
		return Pool.GetStats().ParkedResourceWaits == 2 && Pool.Find(Asset.AssetPath, 64, 64).Texture;
	}));
	EXPECT_EQ(Pool.GetStats().Generation.DiskHits, 1u);
	EXPECT_EQ(Pool.GetStats().Generation.Loads, 2u);
	EXPECT_EQ(Pool.GetStats().CapturesStarted, 0u);
	Probe->bPrepared = true;
	Pool.Tick(false);
	EXPECT_EQ(Pool.GetStats().CapturesStarted, 1u);
	Pool.Tick(false);
	EXPECT_EQ(Pool.GetStats().CapturesStarted, 2u);
	ASSERT_TRUE(WaitForResourcePublication([&] {
		Pool.Tick(false);
		return Pool.GetStats().TexturesPublished == 3;
	}));
	EXPECT_EQ(Pool.GetStats().QueuedJobs, 1u);
	EXPECT_EQ(Pool.GetStats().Generation.Jobs, 3u);
	EXPECT_EQ(Pool.Find(Asset.AssetPath, 96, 96).Texture, nullptr);
	ASSERT_TRUE(WaitForResourcePublication([&] { Pool.Tick(); return Pool.GetStats().QueuedJobs == 0; }));
	EXPECT_EQ(Pool.GetStats().Generation.Jobs, 4u);
}

TEST_F(FThumbnailVulkanTests, SameSizeDrawsPublishIndependentUITexturesBeforePixelConsumption)
{
	using namespace Durin;
	DThumbnailManager Manager;
	auto Probe = MakeThumbnailRenderer<FRefreshProbeRenderer>();
	auto Registration = FThumbnailManagerTestAccess::RegisterScoped(Manager, Probe.Get(), "DDisplayProbe");
	ASSERT_TRUE(Registration);
	FAssetRegistryDelta Delta{.ExpectedRevision = GetAssetCatalogRevision()};
	auto Add = [&](const char* Name) {
		FPackagePath Path;
		EXPECT_TRUE(FPackagePath::TryCreate(std::string("/ThumbnailVulkan/") + Name, Path));
		FAssetData Asset{.AssetPath = Testing::MakePackageLeafTopLevelAssetPathForTests(Path), .AssetClassName = "DDisplayProbe"};
		Delta.Adds.push_back({.PackagePath = Path, .TopLevelAssets = {Asset}, .FormatVersion = 1,
			.ObjectCount = 1, .FileSize = 1, .LastWriteTimeTicks = 1});
		return Asset;
	};
	const auto A = Add("DisplayA"), B = Add("DisplayB");
	ASSERT_TRUE(PublishAssetRegistryDelta(std::move(Delta)));
	Tests::FThumbnailTestUIBackend Backend;
	Tests::FScopedActiveUIBackend Scope(Backend);
	const auto Root = Testing::GetTestWorkDirectory() / "IndependentDisplay";
	Testing::RemoveTestWorkDirectory(Root);
	FAssetThumbnailPool Pool(Manager, {}, {.CacheRoot = Root});
	auto Draw = [&](const FAssetData& Asset, std::byte Value) {
		Probe->Value = Value;
		Pool.AccessTexture(Asset, EAssetThumbnailPriority::Visible, 64, 64);
		ASSERT_TRUE(WaitForResourcePublication([&] { Pool.Tick(); return Pool.Find(Asset.AssetPath, 64, 64).Texture != nullptr; }));
	};
	ASSERT_NO_FATAL_FAILURE(Draw(A, std::byte{32}));
	ASSERT_EQ(Pool.GetStats().Generation.Readbacks, 0u);
	ASSERT_EQ(Backend.NumRegistered(), 1u);
	ASSERT_NO_FATAL_FAILURE(Draw(B, std::byte{191}));
	const FTextureRHIRef First = Pool.Find(A.AssetPath, 64, 64).Texture;
	const FTextureRHIRef Second = Pool.Find(B.AssetPath, 64, 64).Texture;
	ASSERT_NE(First, Second.GetReference());
	ASSERT_EQ(Backend.NumRegistered(), 2u);
	EXPECT_EQ(Pool.GetStats().UploadsQueued, 0u);
	ENQUEUE_RENDER_COMMAND(CheckPublishedThumbnails)([First, Second](FRHICommandListImmediate& Commands) {
		FByteBuffer Pixels;
		ASSERT_TRUE(GDynamicRHI->RHIReadTexture2D(Commands, Second, 0, 0, Pixels));
		EXPECT_EQ(Pixels, FByteBuffer(64 * 64 * 4, std::byte{191}));
		ASSERT_TRUE(GDynamicRHI->RHIReadTexture2D(Commands, First, 0, 0, Pixels));
		EXPECT_EQ(Pixels, FByteBuffer(64 * 64 * 4, std::byte{32}));
	});
	FlushRenderingCommands();
}

TEST_F(FThumbnailVulkanTests, SupersededReadbackNeverPublishesOrPersists)
{
	using namespace Durin;
	DThumbnailManager Manager;
	auto Probe = MakeThumbnailRenderer<FRefreshProbeRenderer>();
	auto Registration = FThumbnailManagerTestAccess::RegisterScoped(Manager, Probe.Get(), "DRefreshProbe");
	ASSERT_TRUE(Registration);
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/ThumbnailVulkan/RefreshProbe", Path));
	const FAssetData Asset{.AssetPath = Testing::MakePackageLeafTopLevelAssetPathForTests(Path), .AssetClassName = "DRefreshProbe"};
	FAssetRegistryDelta Delta{.ExpectedRevision = GetAssetCatalogRevision()};
	Delta.Adds.push_back({.PackagePath = Path, .TopLevelAssets = {Asset}, .FormatVersion = 1,
		.ObjectCount = 1, .FileSize = 1, .LastWriteTimeTicks = 1});
	ASSERT_TRUE(PublishAssetRegistryDelta(std::move(Delta)));
	Tests::FThumbnailTestUIBackend Backend;
	Tests::FScopedActiveUIBackend Scope(Backend);
	for (const std::string Cause : {"Catalog", "RendererValidation", "ShaderReload", "AfterDisplay"})
	{
		SCOPED_TRACE(Cause);
		const auto Root = Testing::GetTestWorkDirectory() / "SupersededReadback" / Cause;
		Testing::RemoveTestWorkDirectory(Root);
		FAssetThumbnailPool Pool(Manager, {}, {.CacheRoot = Root, .ObjectExtension = ".png"});
		Probe->Value = std::byte{32};
		Pool.AccessTexture(Asset);
		ASSERT_TRUE(WaitForResourcePublication([&] { Pool.Tick(); return Pool.GetStats().CapturesStarted == 1; }));
		FlushRenderingCommands();
		ASSERT_EQ(Pool.GetStats().Generation.Readbacks, 0u);
		Probe->Value = std::byte{255};
		if (Cause == "Catalog" || Cause == "AfterDisplay")
		{
			if (Cause == "AfterDisplay")
			{
				ASSERT_TRUE(WaitForResourcePublication([&] { Pool.Tick(false); return Pool.Find(Asset.AssetPath).Texture != nullptr; }));
				ASSERT_EQ(Pool.GetStats().SubmittedDraws, 1u);
				ASSERT_EQ(Pool.GetStats().Generation.Readbacks, 0u);
				ASSERT_EQ(Pool.GetStats().Generation.CacheWrites, 0u);
			}
			for (int Notification = 0; Notification < 8; ++Notification)
				Pool.ApplyContentChanges({.Changes = {{.Kind = EContentChangeKind::Modified, .NewAssetPath = Path.ToString()}}});
			EXPECT_EQ(Pool.GetStats().SubmittedDraws, 0u);
			EXPECT_EQ(Pool.GetStats().QueuedJobs, 1u);
			EXPECT_EQ(Pool.GetStats().Generation.Cancellations, 1u);
		}
		else if (Cause == "RendererValidation")
			++Probe->AssetRevision;
		else
		{
			std::vector<std::weak_ptr<FShaderMapBase>> Sections;
			ASSERT_NO_FATAL_FAILURE(ReloadPreviewShaders({"FTexturePreviewFragmentShader"}, Sections));
		}
		ASSERT_TRUE(WaitForResourcePublication([&] {
			Pool.Tick();
			const auto Stats = Pool.GetStats();
			return Stats.TexturesPublished && Stats.Generation.CacheWrites;
		}));
		const auto Stats = Pool.GetStats();
		EXPECT_EQ(Stats.SubmittedDraws, 0u);
		EXPECT_EQ(Stats.CapturesStarted, 2u);
		EXPECT_EQ(Stats.Generation.Readbacks, 1u);
		EXPECT_EQ(Stats.UploadsQueued, 0u);
		EXPECT_EQ(Stats.TexturesPublished, Cause == "AfterDisplay" ? 2u : 1u);
		EXPECT_EQ(Stats.Generation.CacheWrites, 1u);
		size_t Objects = 0;
		for (const auto& Entry : std::filesystem::recursive_directory_iterator(Root))
			if (Entry.path().extension() == ".png")
			{
				++Objects;
				auto Decoded = Image::DecodeImageFromFile(Entry.path().generic_string());
				ASSERT_TRUE(Decoded);
				EXPECT_EQ(Decoded->Pixels, FByteBuffer(size_t(Decoded->Width) * Decoded->Height * 4, std::byte{255}));
			}
		EXPECT_EQ(Objects, 1u);
	}
}

TEST_F(FEditorThumbnailVulkanTests, MeshBatchSavesWithoutWaitingForPreviews)
{
	using namespace Durin;
	ASSERT_TRUE(Testing::AwaitAssetBaselineCapture());
	auto Registration = GetDefaultThumbnailManager().RegisterCustomRenderer(DStaticMesh::StaticClass(),
		StaticMeshEditor::DStaticMeshThumbnailRenderer::StaticClass());
	ASSERT_TRUE(Registration);
	std::vector<DPackage*> Packages;
	std::vector<TStrongObjectPtr<DStaticMesh>> Meshes;
	for (int Index = 0; Index < 10; ++Index)
	{
		DStaticMesh* Mesh = nullptr;
		ASSERT_TRUE(CreatePackageLeafAssetForTesting(Package(std::format("SM_Batch{}", Index).c_str()), Mesh));
		ASSERT_TRUE(FStaticMeshTestAccess::Build(Mesh, MakeThumbnailTetrahedron()));
		Meshes.emplace_back(Mesh);
		Packages.push_back(Mesh->GetPackage());
	}
	Tests::FThumbnailTestUIBackend Backend;
	Tests::FScopedActiveUIBackend Scope(Backend);
	FAssetThumbnailPool Pool(GetDefaultThumbnailManager(), {}, {.CacheRoot = Testing::GetTestWorkDirectory() / "MeshPreviews"});
	for (const std::string_view Pass : {"disabled", "cold", "cached"})
	{
		const auto Before = Pool.GetStats().Generation;
		const auto Start = std::chrono::steady_clock::now();
		if (Pass == "disabled")
		{
			ASSERT_TRUE(SavePackages(Packages));
		}
		else
		{
			ASSERT_TRUE(DEditorLoadingAndSavingUtils::SavePackages(Packages, false));
		}
		const double Ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - Start).count();
		std::printf("[AssetPreview] count=%zu pass=%s ms=%.3f\n", Packages.size(), Pass.data(), Ms);
		EXPECT_EQ(Pool.GetStats().Generation.DrawCalls, Before.DrawCalls);
		EXPECT_EQ(Pool.GetStats().Generation.Readbacks, Before.Readbacks);
		for (auto* Owner : Packages)
		{
			EXPECT_FALSE(Owner->HasThumbnailMap());
			EXPECT_FALSE(Owner->IsDirty());
		}
		if (Pass != "cold") continue;

		// Produce real warm previews between measurements, outside both saves.
		const auto PreviewStart = std::chrono::steady_clock::now();
		for (auto* Owner : Packages)
		{
			const auto Record = FindPackageExact(Owner->GetPackagePathIdentity());
			ASSERT_TRUE(Record);
			Pool.AccessTexture(Record->TopLevelAssets.front());
		}
		ASSERT_TRUE(WaitForResourcePublication([&] {
			ProcessAsyncLoading();
			FAssetCompilingManager::Get().ProcessAsyncTasks();
			Pool.Tick();
			const auto Stats = Pool.GetStats();
			const auto& Generated = Stats.Generation;
			return Stats.TexturesPublished == Packages.size() && Generated.Readbacks == Packages.size()
				&& Generated.CacheWrites + Generated.CacheWritesSkipped + Generated.CacheWriteFailures == Packages.size();
		}));
		const auto Generated = Pool.GetStats().Generation;
		std::printf("[AssetPreview] count=%zu pass=pool ms=%.3f writes=%llu skipped=%llu\n", Packages.size(),
			std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - PreviewStart).count(),
			static_cast<unsigned long long>(Generated.CacheWrites), static_cast<unsigned long long>(Generated.CacheWritesSkipped));
		EXPECT_EQ(Generated.CacheWriteFailures, 0u);
		EXPECT_EQ(Generated.Failures, 0u);
		for (auto* Owner : Packages) EXPECT_FALSE(Owner->IsDirty());
	}
}

TEST_F(FThumbnailVulkanTests, SavedEditsRefreshThroughPoolWithoutChangingPackage)
{
	using namespace Durin;
	auto* Asset = ImportTexture();
	ASSERT_NE(Asset, nullptr);
	auto* Owner = Asset->GetPackage();
	Tests::FThumbnailTestUIBackend Backend;
	Tests::FScopedActiveUIBackend Scope(Backend);
	auto& Manager = GetDefaultThumbnailManager();
	auto Probe = MakeThumbnailRenderer<FRefreshProbeRenderer>();
	auto Registration = FThumbnailManagerTestAccess::RegisterScoped(Manager, Probe.Get(),
		Asset->GetClass()->GetQualifiedName().ToString());
	ASSERT_TRUE(Registration);
	struct FResetPool { ~FResetPool() { GetDefaultThumbnailManager().ResetSharedPool(); } } Reset;
	auto& Pool = Manager.GetSharedPool();
	Probe->PendingPreparations = 1000;
	ASSERT_TRUE(DEditorLoadingAndSavingUtils::SavePackages(std::array{Owner}, false));
	EXPECT_EQ(Probe->PendingPreparations, 1000);
	EXPECT_EQ(Probe->Submissions, 0);
	const auto File = FindPackageExact(Owner->GetPackagePathIdentity());
	ASSERT_TRUE(File);
	const auto AssetData = File->TopLevelAssets.front();
	const auto Path = File->PhysicalPath;
	Probe->PendingPreparations = 0;
	auto WaitForPreview = [&](uint64 Writes) {
		const auto Stamp = std::filesystem::last_write_time(Path);
		EXPECT_TRUE(WaitForResourcePublication([&] {
			ProcessAsyncLoading();
			Pool.Tick();
			return Pool.GetStats().Generation.CacheWrites == Writes;
		}));
		EXPECT_EQ(std::filesystem::last_write_time(Path), Stamp);
		EXPECT_FALSE(Owner->HasThumbnailMap());
		EXPECT_FALSE(Owner->IsDirty());
		EXPECT_EQ(Pool.Find(AssetData.AssetPath).State, EAssetThumbnailState::Ready);
	};
	WaitForPreview(1);
	Probe->Value = std::byte{128};
	Asset->PostEditChange();
	ASSERT_TRUE(DEditorLoadingAndSavingUtils::SavePackage(Owner));
	EXPECT_EQ(Probe->Submissions, 1);
	WaitForPreview(2);
	EXPECT_EQ(Probe->Submissions, 2);
}

TEST_F(FThumbnailVulkanTests, BrowserRendersMissingPackageThumbnailWithoutWritingIt)
{
	using namespace Durin;
	auto* Texture = ImportTexture();
	ASSERT_NE(Texture, nullptr);
	const auto Data = FindPackageExact(Texture->GetPackage()->GetPackagePathIdentity());
	ASSERT_TRUE(Data);
	const auto Asset = Data->TopLevelAssets.front();
	DThumbnailManager Manager;
	Tests::FThumbnailTestUIBackend Backend;
	Tests::FScopedActiveUIBackend BackendScope(Backend);
	FAssetThumbnailPool Pool(Manager);
	Pool.AccessTexture(Asset);
	ASSERT_TRUE(WaitForResourcePublication([&] {
		Pool.Tick();
		return Pool.Find(Asset.AssetPath).State == EAssetThumbnailState::None;
	}));
	EXPECT_EQ(Pool.GetStats().Generation.Loads, 0u);
	EXPECT_EQ(Pool.GetStats().Generation.Failures, 0u);
	EXPECT_EQ(Pool.AccessTexture(Asset).State, EAssetThumbnailState::None);

	auto Probe = MakeThumbnailRenderer<FRefreshProbeRenderer>();
	auto Registration = FThumbnailManagerTestAccess::RegisterScoped(Manager, Probe.Get(), Asset.AssetClassName);
	ASSERT_TRUE(Registration);
	Pool.AccessTexture(Asset);
	ASSERT_TRUE(WaitForResourcePublication([&] {
		Pool.Tick();
		return Pool.Find(Asset.AssetPath).State == EAssetThumbnailState::Ready;
	}));
	EXPECT_EQ(Probe->Submissions, 1);
	EXPECT_EQ(Pool.GetStats().Generation.DiskHits, 0u);
	EXPECT_EQ(Pool.GetStats().Generation.Readbacks, 0u);
	EXPECT_EQ(Pool.GetStats().Generation.CacheWrites, 0u);
	FThumbnailMap Saved;
	const std::array Names{Texture->GetName()};
	ASSERT_TRUE(ObjectPackage::LoadThumbnailsFromPackage(Data->PhysicalPath, Names, Saved));
	EXPECT_TRUE(Saved.empty());
}

TEST_F(FThumbnailVulkanTests, BrowserReadsSavedThumbnailWithoutLoadingAssetOrRenderer)
{
	using namespace Durin;
	auto* Texture = ImportTexture();
	ASSERT_NE(Texture, nullptr);
	auto* Owner = Texture->GetPackage();
	const auto PackagePath = Owner->GetPackagePathIdentity();
	const auto Data = FindPackageExact(PackagePath);
	ASSERT_TRUE(Data);
	const auto Asset = Data->TopLevelAssets.front();
	FObjectThumbnail Image{2, 2, {}};
	ASSERT_TRUE(Image::EncodeRgba8Png(FByteBuffer(16, std::byte{127}), 2, 2, Image.CompressedImageData));
	const auto Name = Texture->GetName();
	Owner->SetThumbnailMap(std::make_unique<FThumbnailMap>(FThumbnailMap{{Name, Image}}));
	auto Probe = MakeThumbnailRenderer<FRefreshProbeRenderer>();
	auto Registration = FThumbnailManagerTestAccess::RegisterScoped(GetDefaultThumbnailManager(), Probe.Get(), Asset.AssetClassName);
	ASSERT_TRUE(Registration);
	Texture->PostEditChange();
	ASSERT_TRUE(DEditorLoadingAndSavingUtils::SavePackages(std::array{Owner}, false));
	EXPECT_EQ(Probe->Submissions, 0);
	ASSERT_TRUE(Testing::EnsurePackageNotResident(PackagePath));
	auto* Reloaded = LoadPackage(PackagePath);
	ASSERT_NE(Reloaded, nullptr);
	ASSERT_TRUE(Reloaded->HasThumbnailMap());
	ASSERT_EQ(Reloaded->GetThumbnailMap().at(Name), Image);
	ASSERT_TRUE(Testing::EnsurePackageNotResident(PackagePath));
	DThumbnailManager Manager;
	Tests::FThumbnailTestUIBackend Backend;
	Tests::FScopedActiveUIBackend BackendScope(Backend);
	FAssetThumbnailPool Pool(Manager);
	Pool.AccessTexture(Asset, EAssetThumbnailPriority::Visible, 32, 32);
	ASSERT_TRUE(WaitForResourcePublication([&] {
		Pool.Tick();
		return Pool.Find(Asset.AssetPath, 32, 32).State == EAssetThumbnailState::Ready;
	}));
	const auto View = Pool.Find(Asset.AssetPath, 32, 32);
	EXPECT_EQ(View.Width, 32u);
	EXPECT_NE(View.Texture, nullptr);
	EXPECT_EQ(Pool.GetStats().Generation.DiskHits, 1u);
	EXPECT_EQ(Pool.GetStats().Generation.Loads, 0u);
	EXPECT_EQ(Pool.GetStats().Generation.CacheWrites, 0u);
	EXPECT_EQ(FindPackage(PackagePath.GetView()), nullptr);

	// Destruction drains the newly admitted file read even after its UI request is retired.
	Pool.Clear();
	Pool.AccessTexture(Asset, EAssetThumbnailPriority::Visible, 64, 64);
	Pool.Tick();
	EXPECT_EQ(Pool.GetStats().Generation.Jobs, 2u);
}

TEST_F(FThumbnailVulkanTests, ColdGenerationReadsBackOnceAndWarmCacheSkipsRendering)
{
	auto ProbeRegistration = Durin::FThumbnailManagerTestAccess::RegisterScoped(Durin::GetDefaultThumbnailManager(),
		Durin::MakeThumbnailRenderer<FReadbackProbeRenderer>().Get(), "DReadbackProbe");
	ASSERT_TRUE(ProbeRegistration);
	Durin::FPackagePath ProbePackage;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/ThumbnailVulkan/ReadbackProbe", ProbePackage));
	const Durin::FAssetData Probe{
		.AssetPath = Durin::Testing::MakePackageLeafTopLevelAssetPathForTests(ProbePackage), .AssetClassName = "DReadbackProbe"};

	auto Registration = Durin::GetDefaultThumbnailManager().RegisterCustomRenderer(Durin::DStaticMesh::StaticClass(), Durin::StaticMeshEditor::DStaticMeshThumbnailRenderer::StaticClass());
	ASSERT_TRUE(Registration);
	const auto StaticMeshFixturePath = Package("SM_Preview");
	const auto StaticMeshMaterialPath = Package("M_Preview");
	Durin::DStaticMesh* StaticMeshFixture = nullptr;
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(
		StaticMeshFixturePath, StaticMeshFixture
	)) << Error;
	ASSERT_NE(StaticMeshFixture, nullptr);
	Durin::FMeshDescription ImportedMesh;
	ImportedMesh.PolygonGroups.push_back({.Name = "Default", .SourceMaterialIndex = 0, .SourceName = "Default"});
	Durin::FMeshDescriptionSection& ImportedSection =
		ImportedMesh.Sections.emplace_back();
	ImportedSection.Name = "ThumbnailTetrahedron";
	ImportedSection.Positions = {
		Durin::FVector3f(-0.6f, -0.5f, -0.4f),
		Durin::FVector3f(0.7f, -0.4f, -0.3f),
		Durin::FVector3f(0.0f, 0.8f, -0.2f),
		Durin::FVector3f(0.1f, 0.0f, 0.9f)
	};
	ImportedSection.Indices = {
		0, 2, 1,
		0, 1, 3,
		1, 2, 3,
		2, 0, 3
	};
	ImportedSection.SourceMaterialIndex = 0;
	const auto SynchronousBuild1 = Durin::FStaticMeshTestAccess::Build(StaticMeshFixture, std::move(ImportedMesh));
	ASSERT_TRUE(SynchronousBuild1) << SynchronousBuild1.error();
	Durin::DMaterial* StaticMeshAssetMaterial = nullptr;
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(
		StaticMeshMaterialPath,
		StaticMeshAssetMaterial
	));
	ASSERT_NE(StaticMeshAssetMaterial, nullptr);
	auto Recipe = Durin::AssetForge::Builtins::MakePBRSurfaceMaterialMRExpressions();
	// Exercise environment inputs through shader compilation, vertex linkage and thumbnail rendering.
	Durin::TStrongObjectPtr<Durin::DMaterialExpressionWorldPosition> Position(Durin::NewObject<Durin::DMaterialExpressionWorldPosition>());
	Durin::TStrongObjectPtr<Durin::DMaterialExpressionTime> Time(Durin::NewObject<Durin::DMaterialExpressionTime>());
	Position->Id = Durin::FGuid::NewGuid(); Time->Id = Durin::FGuid::NewGuid();
	Recipe.Expressions.emplace_back(Position.Get()); Recipe.Expressions.emplace_back(Time.Get());
	Recipe.Outputs.Get(EMaterialProperty::MP_EmissiveColor) = {Position.Get()}; Recipe.Outputs.Get(EMaterialProperty::MP_Roughness) = {Time.Get()};
	ASSERT_TRUE(Recipe.Apply(*StaticMeshAssetMaterial));
	ASSERT_TRUE(StaticMeshAssetMaterial->SetVectorParameterValue(
		Durin::AssetForge::Builtins::MaterialParameters::BaseColorName(),
		Durin::FVector3(0.85, 0.12, 0.18)
	));
	ASSERT_TRUE(Durin::SavePackage(StaticMeshAssetMaterial->GetPackage()));
	StaticMeshFixture->SetMaterialSlotDefaultMaterial(0, StaticMeshAssetMaterial);
	ASSERT_TRUE(Durin::SavePackage(StaticMeshFixture->GetPackage()));
	ASSERT_TRUE(Durin::RefreshAssetRegistry(
		Durin::EAssetRegistryScanMode::FullValidation
	));
	const Durin::FPackageCatalogEntry StaticMeshAssetData =
		Durin::FindPackageExact(StaticMeshFixturePath);
	ASSERT_NE(StaticMeshAssetData, nullptr);
	const auto StaticMeshExport = Durin::FindAssetExact(
		Durin::Testing::MakePackageLeafTopLevelAssetPathForTests(StaticMeshFixturePath));
	ASSERT_TRUE(StaticMeshExport);
	Durin::FAssetRegistryDelta ProbeDelta{.ExpectedRevision = Durin::GetAssetCatalogRevision()};
	ProbeDelta.Adds.push_back({.PackagePath = Probe.AssetPath.GetPackagePath(), .TopLevelAssets = {Probe},
		.FormatVersion = 1, .ObjectCount = 1, .FileSize = 1, .LastWriteTimeTicks = 1});
	ASSERT_TRUE(Durin::PublishAssetRegistryDelta(std::move(ProbeDelta)));

	const Durin::FAssetData StaticMeshFingerprint = {
		.AssetPath = Durin::Testing::MakePackageLeafTopLevelAssetPathForTests(
			StaticMeshAssetData->PackagePath
		),
		.AssetClassName = StaticMeshExport.Asset->AssetClassName
	};
	const std::filesystem::path ThumbnailCacheRoot =
		Durin::Testing::GetTestWorkDirectory() / "StaticMeshRenderedCacheVulkan";
	Durin::Testing::RemoveTestWorkDirectory(ThumbnailCacheRoot);
	ASSERT_EQ(Durin::Mona::GetActiveUIBackend(), nullptr);
	Durin::Tests::FThumbnailTestUIBackend ThumbnailUIBackend;
	Durin::Tests::FScopedActiveUIBackend ThumbnailBackendScope(ThumbnailUIBackend);
	auto PumpCacheToReady = [&](Durin::FAssetThumbnailPool& Cache, bool bProbeAdmission = true) {
		Durin::FAssetThumbnailView View;
		bool bProbed = !bProbeAdmission;
		const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
		while (std::chrono::steady_clock::now() < Deadline)
		{
			Durin::ProcessThreadUntilIdle();
			Durin::FAssetCompilingManager::Get().ProcessAsyncTasks(true);
			Durin::ProcessAsyncLoading();
			Durin::Tests::BeginThumbnailTestFrame();

			Cache.AccessTexture(
				StaticMeshFingerprint,
				Durin::EAssetThumbnailPriority::Visible
			);
			View = Cache.Find(StaticMeshFingerprint.AssetPath);
			Cache.Tick();
			if (!bProbed && Cache.GetStats().Generation.Renders == 1)
			{
				bProbed = true;
				// Do not poll capture completion: a real render/readback owns the
				// slot throughout this interval. Other rendered assets must still load.
				Cache.AddReferencer(Probe.AssetPath);
				Cache.AccessTexture(Probe, Durin::EAssetThumbnailPriority::Visible);
				const auto ProbeDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
				while (Cache.GetStats().ParkedResourceWaits == 0 && std::chrono::steady_clock::now() < ProbeDeadline)
				{
					Cache.Tick();
					std::this_thread::sleep_for(std::chrono::milliseconds(1));
				}
				EXPECT_EQ(Cache.GetStats().Generation.Loads, 2u);
				EXPECT_EQ(Cache.GetStats().Generation.Readbacks, 0u);
				Cache.RemoveReferencer(Probe.AssetPath);
			}
			Durin::FlushRenderingCommands();
			std::this_thread::yield();
			if (View.State == Durin::EAssetThumbnailState::Ready
				&& View.Texture != nullptr)
				break;
		}
		return View;
	};
	{
		// This fixture pumps faster than real frames; its wall-clock deadline owns timeout.
		Durin::FAssetThumbnailPool Cache({.MaximumResourceWaitFrames = 0}, {.CacheRoot = ThumbnailCacheRoot, .ObjectExtension = ".png"});
		const Durin::FAssetThumbnailView Ready = PumpCacheToReady(Cache);
		ASSERT_EQ(Ready.State, Durin::EAssetThumbnailState::Ready)
			<< Ready.Diagnostic;
		ASSERT_NE(Ready.Texture, nullptr);

		const Durin::FAssetThumbnailPoolStats Stats = Cache.GetStats();
		EXPECT_EQ(Stats.Generation.Loads, 2u);
		EXPECT_EQ(Stats.Generation.Renders, 1u);
		EXPECT_EQ(Stats.UploadsQueued, 0u);
		EXPECT_EQ(Stats.Generation.DiskHits, 0u);
		EXPECT_EQ(Stats.CaptureOutputCreations, 1u);
		EXPECT_EQ(Stats.CapturesStarted, 1u);
		EXPECT_EQ(Stats.TexturesPublished, 1u);
		EXPECT_EQ(Stats.LiveGpuTextures, 1u);
		EXPECT_EQ(ThumbnailUIBackend.NumRegistered(), 1u);
		// Display readiness no longer implies persistent publication. Let the
		// optional save finish before clearing requests and testing a warm reopen.
		ASSERT_TRUE(WaitForResourcePublication([&] {
			Cache.Tick();
			return Cache.GetStats().Generation.CacheWrites == 1;
		}));
		Cache.Clear();
		EXPECT_EQ(Cache.GetStats().LiveGpuTextures, 0u);
		EXPECT_EQ(ThumbnailUIBackend.NumRegistered(), 0u);
	}
	{
		Durin::FAssetThumbnailPool WarmCache({.MaximumResourceWaitFrames = 0}, {.CacheRoot = ThumbnailCacheRoot, .ObjectExtension = ".png"});
		const Durin::FAssetThumbnailView Ready = PumpCacheToReady(WarmCache);
		ASSERT_EQ(Ready.State, Durin::EAssetThumbnailState::Ready)
			<< Ready.Diagnostic;
		const Durin::FAssetThumbnailPoolStats Stats = WarmCache.GetStats();
		EXPECT_EQ(Stats.Generation.DiskHits, 1u);
		EXPECT_EQ(Stats.Generation.Loads, 0u);
		EXPECT_EQ(Stats.Generation.Renders, 0u);
		EXPECT_EQ(Stats.Generation.Readbacks, 0u);
		EXPECT_EQ(Stats.CaptureOutputCreations, 0u);
		EXPECT_EQ(Stats.CapturesStarted, 0u);
		EXPECT_EQ(Stats.TexturesPublished, 1u);

		WarmCache.CancelPendingRequests();
		const Durin::FAssetThumbnailView Retained =
			WarmCache.Find(StaticMeshFingerprint.AssetPath);
		EXPECT_EQ(Retained.State, Durin::EAssetThumbnailState::Ready);
		EXPECT_EQ(Retained.Texture, Ready.Texture);

		WarmCache.AccessTexture(
			StaticMeshFingerprint,
			Durin::EAssetThumbnailPriority::Visible
		);
		const Durin::FAssetThumbnailView Revisited =
			WarmCache.Find(StaticMeshFingerprint.AssetPath);
		WarmCache.Tick();
		EXPECT_EQ(Revisited.State, Durin::EAssetThumbnailState::Ready);
		EXPECT_EQ(Revisited.Texture, Ready.Texture);
		const Durin::FAssetThumbnailPoolStats RevisitedStats =
			WarmCache.GetStats();
		EXPECT_EQ(RevisitedStats.Generation.DiskHits, Stats.Generation.DiskHits);
		EXPECT_EQ(RevisitedStats.UploadsQueued, Stats.UploadsQueued);
		auto Metadata = StaticMeshFingerprint;
		ASSERT_TRUE(Durin::FPrimaryAssetId::TryParse("ThumbnailTest:Metadata", Metadata.PrimaryAssetId));
		WarmCache.AccessTexture(Metadata);
		EXPECT_EQ(WarmCache.Find(Metadata.AssetPath).Texture, Ready.Texture);
		EXPECT_EQ(WarmCache.GetStats().Generation.Jobs, RevisitedStats.Generation.Jobs);
		// Refresh coalesces visible demand and keeps accepted pixels until the
		// replacement upload completes, even though internal work is pending.
		WarmCache.RefreshThumbnailsFor(Metadata.AssetPath);
		WarmCache.RefreshThumbnailsFor(Metadata.AssetPath);
		EXPECT_EQ(WarmCache.Find(Metadata.AssetPath).State, Durin::EAssetThumbnailState::Ready);
		EXPECT_EQ(WarmCache.Find(Metadata.AssetPath).Texture, Ready.Texture);
		WarmCache.AccessTexture(Metadata);
		WarmCache.CancelPendingRequests();
		WarmCache.Tick();
		EXPECT_EQ(WarmCache.GetStats().QueuedJobs, 0u);
		EXPECT_EQ(WarmCache.GetStats().Generation.Jobs, RevisitedStats.Generation.Jobs);
		EXPECT_EQ(WarmCache.Find(Metadata.AssetPath).Texture, Ready.Texture);
		WarmCache.AccessTexture(Metadata);
		EXPECT_EQ(WarmCache.GetStats().QueuedJobs, 1u);
		ASSERT_TRUE(WaitForResourcePublication([&] {
			Durin::FAssetCompilingManager::Get().ProcessAsyncTasks();
			Durin::ProcessAsyncLoading();
			WarmCache.Tick();
			return WarmCache.GetStats().CapturesStarted > RevisitedStats.CapturesStarted;
		}));
		ASSERT_EQ(WarmCache.GetStats().SubmittedDraws, 1u);
		WarmCache.CancelPendingRequests();
		Durin::FlushRenderingCommands();
		WarmCache.Tick();
		EXPECT_EQ(WarmCache.GetStats().TexturesPublished, RevisitedStats.TexturesPublished);
		EXPECT_EQ(WarmCache.Find(Metadata.AssetPath).Texture, Ready.Texture);
		EXPECT_EQ(WarmCache.GetStats().QueuedJobs, 0u);
		WarmCache.AccessTexture(Metadata);
		const auto ReplacementDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
		while (WarmCache.GetStats().TexturesPublished == RevisitedStats.TexturesPublished
			&& std::chrono::steady_clock::now() < ReplacementDeadline)
		{
			Durin::ProcessThreadUntilIdle();
			Durin::FAssetCompilingManager::Get().ProcessAsyncTasks();
			Durin::ProcessAsyncLoading();
			Durin::Tests::BeginThumbnailTestFrame();
			Durin::FlushRenderingCommands();
			WarmCache.Tick();
			const auto Visible = WarmCache.Find(Metadata.AssetPath);
			EXPECT_EQ(Visible.State, Durin::EAssetThumbnailState::Ready);
			EXPECT_NE(Visible.Texture, nullptr);
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		}
		EXPECT_EQ(WarmCache.GetStats().TexturesPublished, RevisitedStats.TexturesPublished + 1) << WarmCache.Find(Metadata.AssetPath).Diagnostic << " parked=" << WarmCache.GetStats().ParkedResourceWaits << " renders=" << WarmCache.GetStats().Generation.Renders;
		EXPECT_EQ(WarmCache.GetStats().Generation.Jobs, RevisitedStats.Generation.Jobs + 2);
		EXPECT_EQ(WarmCache.GetStats().Generation.Renders, RevisitedStats.Generation.Renders + 2);
		EXPECT_EQ(WarmCache.GetStats().Generation.DiskHits, RevisitedStats.Generation.DiskHits);
		EXPECT_NE(WarmCache.Find(Metadata.AssetPath).Texture, Ready.Texture);
		ASSERT_TRUE(WaitForResourcePublication([&] { WarmCache.Tick(); return WarmCache.GetStats().Generation.CacheWrites == 1; }));
		WarmCache.ApplyContentChanges({.Changes = {{.Kind = Durin::EContentChangeKind::Removed,
			.OldAssetPath = Metadata.AssetPath.ToString()}}});
		EXPECT_EQ(WarmCache.Find(Metadata.AssetPath).Texture, nullptr);
		WarmCache.Clear();
	}
	// An upload can finish after its consumer is removed. Reusing the same asset
	// path must not let those pixels publish into a later request or registration.
	for (int Action = 0; Action < 4; ++Action)
	{
		SCOPED_TRACE(Action);
		Durin::FAssetThumbnailPool Pending({.MaximumResourceWaitFrames = 0},
			{.CacheRoot = ThumbnailCacheRoot, .ObjectExtension = ".png"});
		Pending.AccessTexture(StaticMeshFingerprint);
		const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
		while (Pending.GetStats().UploadsQueued == 0 && std::chrono::steady_clock::now() < Deadline)
		{
			Pending.Tick();
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		}
		ASSERT_EQ(Pending.GetStats().UploadsQueued, 1u);
		ASSERT_EQ(Pending.GetStats().TexturesPublished, 0u);
		if (Action == 0) Pending.RefreshThumbnailsFor(StaticMeshFingerprint.AssetPath);
		else if (Action == 1) Pending.Clear();
		else if (Action == 2) Pending.CancelPendingRequests();
		else
		{
			Registration.Reset();
			Registration = Durin::GetDefaultThumbnailManager().RegisterCustomRenderer(
				Durin::DStaticMesh::StaticClass(), Durin::StaticMeshEditor::DStaticMeshThumbnailRenderer::StaticClass());
			ASSERT_TRUE(Registration);
		}
		Durin::FlushRenderingCommands();
		Pending.Tick(false);
		EXPECT_EQ(Pending.GetStats().TexturesPublished, 0u);
		EXPECT_EQ(Pending.Find(StaticMeshFingerprint.AssetPath).Texture, nullptr);
		EXPECT_EQ(ThumbnailUIBackend.NumRegistered(), 0u);
		const auto Ready = PumpCacheToReady(Pending, false);
		ASSERT_EQ(Ready.State, Durin::EAssetThumbnailState::Ready) << Ready.Diagnostic;
		EXPECT_EQ(Pending.GetStats().TexturesPublished, 1u);
		if (Pending.GetStats().CapturesStarted)
			ASSERT_TRUE(WaitForResourcePublication([&] { Pending.Tick(); return Pending.GetStats().Generation.CacheWrites == 1; }));
		Pending.Clear();
		EXPECT_EQ(ThumbnailUIBackend.NumRegistered(), 0u);
	}
	// Once readback has accepted valid pixels, withdrawing display demand must
	// keep the published texture while allowing the independent save to finish.
	const auto DetachedRoot = ThumbnailCacheRoot / "DetachedAfterReadback";
	Durin::FAssetThumbnailPool Detached({.MaximumResourceWaitFrames = 0},
		{.CacheRoot = DetachedRoot, .ObjectExtension = ".png"});
	Detached.AccessTexture(StaticMeshFingerprint);
	const auto DetachedDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
	while (Detached.GetStats().Generation.Readbacks == 0 && std::chrono::steady_clock::now() < DetachedDeadline)
	{
		Durin::ProcessThreadUntilIdle();
		Durin::FAssetCompilingManager::Get().ProcessAsyncTasks(true);
		Durin::ProcessAsyncLoading();
		Durin::Tests::BeginThumbnailTestFrame();
		Detached.Tick();
		Durin::FlushRenderingCommands();
		std::this_thread::sleep_for(std::chrono::milliseconds(1));
	}
	ASSERT_EQ(Detached.GetStats().Generation.Readbacks, 1u) << Detached.Find(StaticMeshFingerprint.AssetPath).Diagnostic;
	ASSERT_EQ(Detached.GetStats().TexturesPublished, 1u);
	Detached.CancelPendingRequests();
	const auto SaveDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
	while (Detached.GetStats().Generation.CacheWrites == 0 && std::chrono::steady_clock::now() < SaveDeadline)
	{
		Detached.Tick(false);
		std::this_thread::sleep_for(std::chrono::milliseconds(1));
	}
	ASSERT_EQ(Detached.GetStats().Generation.CacheWrites, 1u);
	EXPECT_EQ(Detached.Find(StaticMeshFingerprint.AssetPath).State, Durin::EAssetThumbnailState::Ready);
	EXPECT_EQ(Detached.GetStats().TexturesPublished, 1u);
	const auto DetachedReady = PumpCacheToReady(Detached, false);
	ASSERT_EQ(DetachedReady.State, Durin::EAssetThumbnailState::Ready) << DetachedReady.Diagnostic;
	EXPECT_EQ(Detached.GetStats().Generation.Renders, 1u);
	EXPECT_EQ(Detached.GetStats().Generation.DiskHits, 0u);
	Detached.Clear();
}

TEST_F(FThumbnailVulkanTests, TextureCubeThumbnailPreservesDirectionalPreview)
{
	using namespace Durin;
	auto* Cube = ImportCube();
	ASSERT_NE(Cube, nullptr);
	auto Renderer = MakeThumbnailRenderer<TextureEditor::DTextureCubeThumbnailRenderer>();
	FThumbnailDrawContext Context(Cube);
	// Hold the next upload behind a render command so the pending state is deterministic.
	auto ReleaseUpload = std::make_shared<FThreadEvent>();
	EnqueueRenderCommand("HoldCubeThumbnailUpload", [ReleaseUpload](FRHICommandListImmediate&) { ReleaseUpload->Wait(); });
	Cube->UpdateResource();
	EXPECT_TRUE(Cube->HasPendingRenderResourceInitialization());
	EXPECT_EQ(Renderer->PrepareDraw(Cube, Context), false);
	EXPECT_TRUE(FThumbnailManagerTestAccess::IsWaiting(Context));
	ReleaseUpload->Trigger();

	std::expected<bool, std::string> Ready = false;
	ASSERT_TRUE(WaitForResourcePublication([&] {
		Ready = Renderer->PrepareDraw(Cube, Context);
		return !Ready || *Ready;
	}));
	ASSERT_TRUE(Ready) << Ready.error();
	FThumbnailRenderTarget Capture(Contract.Output);
	FByteBuffer Pixels;
	ASSERT_NO_FATAL_FAILURE(DrawTextureThumbnail(*Renderer, Cube, Context, Capture, Pixels));
	ASSERT_EQ(Pixels.size(), 64u * 64u * 4u);
	// Sample the former scene capture, allowing rounding differences between GPUs.
	const std::array<int, 5> Locations{0, 63, 32 * 64 + 32, 63 * 64, 4095};
	const std::array<std::array<int, 3>, 5> Colors{{
		{39, 211, 39}, {110, 11, 11}, {56, 54, 10}, {11, 38, 131}, {11, 38, 131}}};
	for (size_t Sample = 0; Sample < Locations.size(); ++Sample)
		for (size_t Channel = 0; Channel < 3; ++Channel)
			EXPECT_NEAR(std::to_integer<int>(Pixels[Locations[Sample] * 4 + Channel]), Colors[Sample][Channel], 1);
	for (size_t Offset = 3; Offset < Pixels.size(); Offset += 4)
		ASSERT_EQ(Pixels[Offset], std::byte{255});

	std::vector<std::weak_ptr<FShaderMapBase>> StartupSections;
	ASSERT_NO_FATAL_FAILURE(ReloadPreviewShaders({"FCubePreviewFragmentShader", "FCubePreviewDisplayShader"}, StartupSections));
	FByteBuffer ReloadedPixels;
	ASSERT_NO_FATAL_FAILURE(DrawTextureThumbnail(*Renderer, Cube, Context, Capture, ReloadedPixels));
	EXPECT_EQ(ReloadedPixels, Pixels);
	for (const auto& Section : StartupSections) EXPECT_TRUE(Section.expired());

	Cube->UpdateResource();
	ASSERT_TRUE(WaitForResourcePublication([&] { return !Cube->HasPendingRenderResourceInitialization(); }));
	EXPECT_FALSE(FThumbnailManagerTestAccess::Validate(Context));
}

TEST_F(FThumbnailVulkanTests, Texture2DThumbnailUsesBuiltNormalAndRejectsReplacedAllocation)
{
	using namespace Durin;
	using namespace Durin::TextureEditor;
	auto* Asset = ImportTexture();
	ASSERT_NE(Asset, nullptr);
	FAssetCompilingManager::Get().FinishCompilationForObject(*Asset);
	Asset->SetSource({});
	Asset->SetBuildSettings(ETextureUsage::Normal, false, 0, ETextureCompressionQuality::Normal,
		ETextureAlphaMipMode::Average, 0.5f);
	// No source art is present: the built BC5 allocation is the only preview input.
	auto Platform = std::make_unique<FTexturePlatformData>();
	Platform->PixelFormat = EPixelFormat::BC5_UNORM;
	FTexture2DMipData Mip;
	Mip.Width = Mip.Height = 4;
	Mip.RowPitch = 16;
	FByteBuffer MipPixels(16, std::byte{0});
	MipPixels[0] = MipPixels[1] = MipPixels[8] = MipPixels[9] = std::byte{128};
	Mip.Pixels = FSharedByteBuffer::Take(std::move(MipPixels));
	Platform->Mips.push_back(std::move(Mip));
	Asset->SetPlatformData(std::move(Platform));
	ASSERT_FALSE(Asset->GetSource().IsValid());
	const auto Data = FindPackageExact(Packages.back());
	ASSERT_TRUE(Data);
	const auto AssetData = FindAssetExact(Testing::MakePackageLeafTopLevelAssetPathForTests(Packages.back()));
	ASSERT_TRUE(AssetData);
	auto RendererOwner = Durin::MakeThumbnailRenderer<DTextureThumbnailRenderer>();
	auto& Renderer = *RendererOwner;
	auto Context = std::make_unique<FThumbnailDrawContext>(Asset);
	auto ReleaseUpload = std::make_shared<FThreadEvent>();
	EnqueueRenderCommand("HoldTextureThumbnailUpload", [ReleaseUpload](FRHICommandListImmediate&) { ReleaseUpload->Wait(); });
	Asset->UpdateResource();
	EXPECT_TRUE(Asset->HasPendingRenderResourceInitialization());
	EXPECT_EQ(Renderer.PrepareDraw(Asset, *Context), false);
	EXPECT_TRUE(FThumbnailManagerTestAccess::IsWaiting(*Context));
	ReleaseUpload->Trigger();

	std::expected<bool, std::string> Ready = false;
	ASSERT_TRUE(WaitForResourcePublication([&] {
		Ready = Renderer.PrepareDraw(Asset, *Context);
		return !Ready || *Ready;
	}));
	ASSERT_TRUE(Ready) << Ready.error();
	FThumbnailRenderTarget Pool(Contract.Output);
	FByteBuffer Pixels;
	ASSERT_NO_FATAL_FAILURE(DrawTextureThumbnail(Renderer, Asset, *Context, Pool, Pixels));
	ASSERT_EQ(Pixels.size(), 64u * 64u * 4u);
	const auto Consumed = FThumbnailManagerTestAccess::Result(*Context).PollCapture();
	ASSERT_TRUE(Consumed);
	EXPECT_FALSE(Consumed->has_value());
	const size_t Center = (32 * 64 + 32) * 4;
	EXPECT_NEAR(std::to_integer<int>(Pixels[Center]), 128, 1);
	EXPECT_NEAR(std::to_integer<int>(Pixels[Center + 1]), 128, 1);
	EXPECT_NEAR(std::to_integer<int>(Pixels[Center + 2]), 255, 1);
	EXPECT_EQ(Pixels[Center + 3], std::byte{255});
	std::vector<std::weak_ptr<FShaderMapBase>> StartupSections;
	ASSERT_NO_FATAL_FAILURE(ReloadPreviewShaders({"FTexturePreviewFragmentShader"}, StartupSections));
	FByteBuffer ReloadedPixels;
	ASSERT_NO_FATAL_FAILURE(DrawTextureThumbnail(Renderer, Asset, *Context, Pool, ReloadedPixels));
	EXPECT_EQ(ReloadedPixels, Pixels);
	for (const auto& Section : StartupSections) EXPECT_TRUE(Section.expired());

	// Exercise the complete cold/warm scheduler path, not only the renderer session.
	auto Registration = GetDefaultThumbnailManager().RegisterCustomRenderer(DTexture2D::StaticClass(), DTextureThumbnailRenderer::StaticClass());
	ASSERT_TRUE(Registration);
	Tests::FThumbnailTestUIBackend Backend;
	Tests::FScopedActiveUIBackend BackendScope(Backend);
	const auto CacheRoot = Testing::GetTestWorkDirectory() / "BuiltTextureThumbnailCache";
	for (const bool Warm : {false, true})
	{
		FAssetThumbnailPool Cache({}, {.CacheRoot = CacheRoot, .ObjectExtension = ".png"});
		FAssetThumbnailView View;
		ASSERT_TRUE(WaitForResourcePublication([&] {
			Durin::ProcessAsyncLoading();
			Durin::Tests::BeginThumbnailTestFrame();

			Cache.AccessTexture((*AssetData.Asset), EAssetThumbnailPriority::Visible);
			View = Cache.Find((*AssetData.Asset).AssetPath);
			Cache.Tick();
			return View.State == EAssetThumbnailState::Ready || View.State == EAssetThumbnailState::Failed;
		}));
		ASSERT_EQ(View.State, EAssetThumbnailState::Ready) << View.Diagnostic;
		ASSERT_NE(View.Texture, nullptr);
		const auto Stats = Cache.GetStats().Generation;
		EXPECT_EQ(Stats.DrawCalls, Warm ? 0u : 1u);
		EXPECT_EQ(Stats.Renders, Warm ? 0u : 1u);
		EXPECT_EQ(Cache.GetStats().UploadsQueued, Warm ? 1u : 0u);
		EXPECT_EQ(Stats.Loads, Warm ? 0u : 1u);
		EXPECT_EQ(Stats.DiskHits, Warm ? 1u : 0u);
		if (!Warm)
			ASSERT_TRUE(WaitForResourcePublication([&] {
				Durin::ProcessAsyncLoading();
				Durin::Tests::BeginThumbnailTestFrame();
			Cache.Tick();
				return Cache.GetStats().Generation.CacheWrites == 1;
			}));
	}

	Asset->UpdateResource();
	EXPECT_FALSE(FThumbnailManagerTestAccess::Validate(*Context));
	ASSERT_TRUE(WaitForResourcePublication([&] { return !Asset->HasPendingRenderResourceInitialization(); }));
	EXPECT_FALSE(FThumbnailManagerTestAccess::Validate(*Context));
	Context.reset();
}

TEST_F(FThumbnailVulkanTests, RetainedVolumePreviewShowsSelectedPlaneAndChannel)
{
	using namespace Durin;
	using namespace Durin::TextureEditor;
	FVolumeTextureMipData Mip;
	Mip.Width = Mip.Height = Mip.Depth = 2;
	Mip.RowPitch = 8;
	Mip.DepthPitch = 16;
	FByteBuffer Voxels;
	for (uint32 Index = 0; Index < 8; ++Index)
	{
		for (uint32 Mask : {1u, 2u, 4u})
			Voxels.push_back(Index & Mask ? std::byte{255} : std::byte{0});
		Voxels.push_back(std::byte{255});
	}
	Mip.Voxels = FSharedByteBuffer::Take(std::move(Voxels));

	FTexturePreview Preview(FTexturePreview::EPresentation::Retained);
	FThumbnailRenderTarget Pool(Contract.Output);
	for (const auto Axis : {EVolumeTexturePreviewAxis::XY, EVolumeTexturePreviewAxis::XZ, EVolumeTexturePreviewAxis::YZ})
	{
		const auto Slice = ExtractVolumeTexturePreviewSlice(Mip, EPixelFormat::RGBA8_UNORM, Axis, 1);
		ASSERT_TRUE(Slice.IsValid());
		ASSERT_TRUE(WaitForResourcePublication([&] {
			Preview.UploadRGBA8(Slice.Width, Slice.Height, Slice.Pixels);
			return Preview.IsValid();
		}));
		for (const auto Channel : {ETexturePreviewChannel::Red, ETexturePreviewChannel::Green, ETexturePreviewChannel::Blue})
		{
			Preview.SetOptions({.Channel = Channel});
			const auto Display = Preview.GetDisplayTexture();
			ASSERT_TRUE(Display);
			auto Capture = Pool.SubmitImage([Display](FRHICommandListImmediate& Commands, const FTextureRHIRef& Target) {
				return RenderTexturePreview(Commands, Display, Target->GetSizeX(), Target->GetSizeY(), {}, Target) != nullptr;
			});
			ASSERT_TRUE(Capture);
			FByteBuffer Pixels;
			std::string Error;
			ASSERT_TRUE(Tests::FinishThumbnailCapture(*Capture, Pixels, Error)) << Error;
			ASSERT_EQ(Pixels.size(), 64u * 64u * 4u);
			for (uint32 Y : {8u, 55u})
				for (uint32 X : {8u, 55u})
				{
					// R, G and B encode the original X, Y and Z coordinates.
					const bool U = X > 32, V = Y > 32;
					const auto XYZ = Axis == EVolumeTexturePreviewAxis::XY ? std::array{U, V, true}
						: Axis == EVolumeTexturePreviewAxis::XZ ? std::array{U, true, V} : std::array{true, U, V};
					const bool High = XYZ[size_t(Channel) - size_t(ETexturePreviewChannel::Red)];
					for (uint32 C = 0; C < 3; ++C)
						EXPECT_EQ(Pixels[4 * (Y * 64 + X) + C], High ? std::byte{255} : std::byte{0});
				}
		}
	}
	Preview.Release();
	EXPECT_FALSE(Preview.GetDisplayTexture());
}

TEST_F(FThumbnailVulkanTests, TexturePreviewPreservesRawChannelsSrgbAndAspectRatio)
{
	using namespace Durin;
	using namespace Durin::TextureEditor;
	FTextureRHIRef Input;
	ENQUEUE_RENDER_COMMAND(CreatePreviewTestInput)([&Input](FRHICommandListImmediate& Commands) {
		auto Desc = FRHITextureCreateDesc::Create2D("PreviewTestInput", 2, 1, EPixelFormat::SRGBA8_UNORM);
		Desc.AddFlags(ETextureCreateFlags::ShaderResource);
		Input = GDynamicRHI->RHICreateTexture(Commands, Desc);
		const FByteBuffer Pixels{std::byte{128}, std::byte{64}, std::byte{32}, std::byte{128},
			std::byte{128}, std::byte{64}, std::byte{32}, std::byte{128}};
		if (Input)
		{
			Commands.UpdateTexture2D(Input, 0, 0,
				FUpdateTextureRegion2D(0, 0, 0, 0, 2, 1), 8, Pixels);
			Commands.Transition({Input, {Durin::ERHITextureAspect::Color, 0, 1, 0, 1},
				Durin::ERHIAccess::TransferWrite, Durin::ERHIAccess::GraphicsShaderRead});
		}
	});
	FlushRenderingCommands();
	ASSERT_NE(Input, nullptr);
	{
		FTexturePreview Preview;
		Preview.SetTexture(Input, 64, 64);
		ASSERT_FALSE(Preview.IsValid());
		FTexturePreview Retained(FTexturePreview::EPresentation::Retained);
		ASSERT_TRUE(WaitForResourcePublication([&] {
			Retained.SetTexture(Input, 64, 64);
			return Retained.IsValid();
		}));
		ASSERT_NE(Retained.GetDisplayTexture(), nullptr);
		Tests::FThumbnailTestUIBackend Backend;
		Tests::FScopedActiveUIBackend BackendScope(Backend);
		ASSERT_TRUE(WaitForResourcePublication([&] {
			Preview.SetTexture(Input, 64, 64);
			return Preview.IsValid();
		}));
		EXPECT_EQ(Backend.NumRegistered(), 1u);
		Retained.SetOptions({.Channel = ETexturePreviewChannel::Blue});
		EXPECT_TRUE(Retained.IsValid());
		EXPECT_EQ(Backend.NumRegistered(), 1u);
		Preview.Release();
		EXPECT_EQ(Backend.NumRegistered(), 0u);
	}
	std::vector<std::weak_ptr<FShaderMapBase>> StartupSections;
	ASSERT_NO_FATAL_FAILURE(ReloadPreviewShaders({"FTexturePreviewFragmentShader"}, StartupSections));
	FThumbnailRenderTarget Pool(Contract.Output);
	for (const auto Channel : {ETexturePreviewChannel::RGBA, ETexturePreviewChannel::Blue, ETexturePreviewChannel::Alpha})
	{
		auto DrawChannel = [Input, Channel](FRHICommandListImmediate& Commands, const FTextureRHIRef& Target) {
			auto W = Target->GetSizeX(), H = Target->GetSizeY();
			const FTexturePreviewOptions Options{
				.Usage = ETextureUsage::Normal, .Interpretation = Channel == ETexturePreviewChannel::RGBA
					? ETexturePreviewInterpretation::Raw : ETexturePreviewInterpretation::Auto, .Channel = Channel};
			auto Capture = RenderTexturePreview(Commands, Input, W, H, Options, Target);
			if (!Capture) return false;
			EXPECT_TRUE(EnumHasAnyFlags(Capture->GetFlags(), ETextureCreateFlags::CPUReadback));
			auto Interactive = RenderTexturePreview(Commands, Input, W, H, Options);
			EXPECT_NE(Interactive, nullptr);
			if (Interactive) EXPECT_FALSE(EnumHasAnyFlags(Interactive->GetFlags(), ETextureCreateFlags::CPUReadback));
			return true;
		};
		auto Submitted = Pool.SubmitImage(DrawChannel);
		ASSERT_TRUE(Submitted);
		FlushRenderingCommands();
		FByteBuffer Pixels;
		ASSERT_TRUE(Tests::FinishThumbnailCapture(*Submitted, Pixels, Error)) << Error;
		EXPECT_TRUE(StartupSections.front().expired());
		ASSERT_EQ(Pixels.size(), 64u * 64u * 4u);
		EXPECT_EQ(Pixels[3], std::byte{0}); // Aspect-fit margin stays transparent.
		const size_t Center = (32 * 64 + 32) * 4;
		const int Expected = Channel == ETexturePreviewChannel::Blue ? 32 : 128;
		EXPECT_NEAR(std::to_integer<int>(Pixels[Center]), Expected, 1);
		EXPECT_NEAR(std::to_integer<int>(Pixels[Center + 1]), Channel == ETexturePreviewChannel::RGBA ? 64 : Expected, 1);
		EXPECT_NEAR(std::to_integer<int>(Pixels[Center + 2]), Channel == ETexturePreviewChannel::RGBA ? 32 : Expected, 1);
		EXPECT_EQ(Pixels[Center + 3], Channel == ETexturePreviewChannel::RGBA ? std::byte{128} : std::byte{255});

	}
}

TEST_F(FEditorThumbnailVulkanTests, CaptureSucceedsWithComponentPSOPrecachingDisabled)
{
	using namespace Durin;
	FThumbnailPreviewScene Scene(Contract);
	FThumbnailRenderTarget Pool(Contract.Output);
	ASSERT_TRUE(Pool.IsAvailable()) << Pool.GetDiagnostic();
	auto* Actor = Scene.GetPreviewActor();
	ASSERT_NE(Actor, nullptr);
	auto* Component = Cast<DStaticMeshComponent>(Actor->AddInstanceComponent(
		DStaticMeshComponent::StaticClass(), "DisabledPSOPrecacheComponent"));
	ASSERT_NE(Component, nullptr);
	ASSERT_TRUE(Component->IsVisible());
	ASSERT_FALSE(Component->IsPSOPrecaching());

	FByteBuffer Pixels;
	std::string Error;
	ASSERT_EQ(FinishSceneCapture(Pool, Scene, Pixels, Error), true) << Error;
	EXPECT_FALSE(Pixels.empty());
	EXPECT_FALSE(Component->GetPSOPrecacheComponentData().IsPSOPrecacheCalled());
}

TEST_F(FThumbnailVulkanTests, SubmittedOutputsDoNotRetainTheRendererScene)
{
    using namespace Durin;
    auto First = MakeThumbnailRenderer<StaticMeshEditor::DStaticMeshThumbnailRenderer>();
    auto Second = MakeThumbnailRenderer<StaticMeshEditor::DStaticMeshThumbnailRenderer>();
    auto& Scene = First->GetPreviewScene();
    auto& OtherScene = Second->GetPreviewScene();
    ASSERT_TRUE(Scene.IsAvailable()) << Scene.GetDiagnostic();
    ASSERT_TRUE(OtherScene.IsAvailable()) << OtherScene.GetDiagnostic();
    EXPECT_NE(Scene.GetWorld(), OtherScene.GetWorld());
    auto* Actor = Scene.GetPreviewActor();
    ASSERT_NE(Actor, nullptr);
    TWeakObjectPtr<DWorld> World(Scene.GetWorld());
    FThumbnailRenderTarget Capture(Contract.Output);

    FByteBuffer Warm;
    ASSERT_TRUE(FinishSceneCapture(Capture, Scene, Warm, Error)) << Error;
    // Queue both families before either draw executes.
    FThreadEvent Release;
    EnqueueRenderCommand("HoldFirstThumbnailFamily", [&](FRHICommandListImmediate&) { Release.Wait(); });
    auto FirstSubmission = Capture.SubmitViewFamily(Scene, {});
    FThumbnailPreviewView DifferentView;
    DifferentView.ClearRed = 1.f;
    auto SecondFamily = Capture.SubmitViewFamily(Scene, DifferentView);
    Release.Trigger();
    FlushRenderingCommands();
    ASSERT_TRUE(FirstSubmission);
    ASSERT_TRUE(SecondFamily);
    EXPECT_EQ(Scene.GetPreviewActor(), Actor);
    First.Reset();
    CollectGarbage(EObjectFlags::Standalone);
    EXPECT_FALSE(World.IsValid());
    FByteBuffer Pixels;
    ASSERT_TRUE(Tests::FinishThumbnailCapture(*SecondFamily, Pixels, Error)) << Error;
    EXPECT_NE(Pixels, Warm);
    ASSERT_TRUE(Tests::FinishThumbnailCapture(*FirstSubmission, Pixels, Error)) << Error;
    EXPECT_EQ(Pixels, Warm);
    EXPECT_TRUE(OtherScene.IsAvailable());
}

TEST_F(FThumbnailVulkanTests, ManagerShutdownReleasesPreviewSceneBeforeRendererGC)
{
    using namespace Durin;
    DThumbnailManager Manager;
    auto Owner = MakeThumbnailRenderer<StaticMeshEditor::DStaticMeshThumbnailRenderer>();
    auto Registration = FThumbnailManagerTestAccess::RegisterScoped(Manager, Owner.Get(), "DStaticMesh");
    ASSERT_TRUE(Registration);
    auto& Scene = Owner->GetPreviewScene();
    ASSERT_TRUE(Scene.IsAvailable()) << Scene.GetDiagnostic();
    TWeakObjectPtr<DWorld> World(Scene.GetWorld());

    Manager.Shutdown();
    Manager.Shutdown();
    FlushRenderingCommands();
    // The renderer is deliberately retained: releasing its scene cannot rely on GC.
    EXPECT_TRUE(Owner.IsValid());
    EXPECT_TRUE(Manager.IsShuttingDown());
    EXPECT_EQ(Manager.Num(), 0u);
    CollectGarbage(EObjectFlags::Standalone);
    EXPECT_FALSE(World.IsValid());
}

TEST_F(FThumbnailVulkanTests, EditorPreviewCleanupPreservesRegistrationsForNextEditor)
{
    using namespace Durin;
    DThumbnailManager Manager;
    auto Owner = MakeThumbnailRenderer<StaticMeshEditor::DStaticMeshThumbnailRenderer>();
    auto Registration = FThumbnailManagerTestAccess::RegisterScoped(Manager, Owner.Get(), "DStaticMesh");
    ASSERT_TRUE(Registration);
    auto& First = Owner->GetPreviewScene();
    ASSERT_TRUE(First.IsAvailable()) << First.GetDiagnostic();
    TWeakObjectPtr<DWorld> FirstWorld(First.GetWorld());

    Manager.ReleasePreviewResources();
    Manager.ReleasePreviewResources();
    FlushRenderingCommands();
    CollectGarbage(EObjectFlags::Standalone);
    EXPECT_FALSE(FirstWorld.IsValid());
    EXPECT_FALSE(Manager.IsShuttingDown());
    EXPECT_EQ(Owner.Get(), Manager.Find("DStaticMesh"));
    auto& Second = Owner->GetPreviewScene();
    EXPECT_TRUE(Second.IsAvailable()) << Second.GetDiagnostic();
    Manager.Shutdown();
}

TEST_F(FThumbnailVulkanTests, CaptureValidatesConfigurationAtSubmission)
{
	using namespace Durin;
	FThumbnailPreviewScene Scene(Contract);
	FThumbnailRenderTarget Capture(Contract.Output);
	FThumbnailPreviewView View;
	View.VerticalFieldOfViewDegrees = 0.0;
	auto InvalidView = Capture.SubmitViewFamily(Scene, View);
	ASSERT_FALSE(InvalidView);
	EXPECT_NE(InvalidView.error().find("view is invalid"), std::string::npos);
	FByteBuffer Pixels;
	std::string Error;
	EXPECT_EQ(FinishSceneCapture(Capture, Scene, Pixels, Error), true) << Error;
}

TEST_F(FThumbnailVulkanTests, SceneCaptureRequiresEverySelectedMeshSection)
{
	using namespace Durin;
	const auto PackagePath = Package("SM_CompleteSections");
	DStaticMesh* Mesh = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(PackagePath, Mesh));
	auto Geometry = MakeThumbnailTetrahedron();
	Geometry.PolygonGroups.push_back({.Name = "Second", .SourceMaterialIndex = 1, .SourceName = "Second"});
	auto& Section = Geometry.Sections.front();
	auto Other = Section;
	Other.Name = "SecondTetrahedron";
	Other.SourceMaterialIndex = 1;
	// Separate the sections along camera right so each has an identifiable silhouette.
	for (auto& Position : Section.Positions) Position -= FVector3f(1.6f, 1.2f, 0.f);
	for (auto& Position : Other.Positions) Position += FVector3f(1.6f, 1.2f, 0.f);
	Geometry.Sections.push_back(std::move(Other));
	ASSERT_TRUE(FStaticMeshTestAccess::Build(Mesh, std::move(Geometry)));
	DMaterial* Material = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Package("M_CompleteSections"), Material));
	ASSERT_TRUE(RequestMaterialRecompile(*Material));
	FAssetCompilingManager::Get().FinishCompilationForObject(*Material);
	Mesh->SetMaterialSlotDefaultMaterial(0, Material);
	Mesh->RequestRenderDataAndResources();
	ASSERT_TRUE(WaitForResourcePublication([&] {
		return Mesh->GetRenderResourceStatus().Readiness == EStaticMeshRenderResourceReadiness::Ready;
	}));
	DMaterial* SecondMaterial = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Package("M_SecondSection"), SecondMaterial));
	ASSERT_TRUE(RequestMaterialRecompile(*SecondMaterial));
	Mesh->SetMaterialSlotDefaultMaterial(1, SecondMaterial);
	ASSERT_TRUE(SavePackage(SecondMaterial->GetPackage()));
	ASSERT_TRUE(SavePackage(Material->GetPackage()));
	ASSERT_TRUE(SavePackage(Mesh->GetPackage()));
	const auto Catalog = FindPackageExact(PackagePath);
	ASSERT_TRUE(Catalog);
	const auto& Asset = Catalog->TopLevelAssets.front();
	const FAssetData Fingerprint{
		.AssetPath = Asset.AssetPath, .AssetClassName = Asset.AssetClassName};
	DThumbnailManager Manager;
	auto Registration = Manager.RegisterCustomRenderer(DStaticMesh::StaticClass(),
		StaticMeshEditor::DStaticMeshThumbnailRenderer::StaticClass());
	ASSERT_TRUE(Registration);
	Tests::FThumbnailTestUIBackend Backend;
	Tests::FScopedActiveUIBackend BackendScope(Backend);
	const auto Root = Testing::GetTestWorkDirectory() / "CompleteSections";
	FAssetThumbnailPool Pool(Manager, {.MaximumResourceWaitFrames = 0}, {.CacheRoot = Root, .ObjectExtension = ".png"});
	auto Tick = [&](FAssetThumbnailPool& Cache) {
		ProcessAsyncLoading();
		Cache.AccessTexture(Fingerprint, EAssetThumbnailPriority::Visible);
		Cache.Tick();
	};
	ASSERT_TRUE(WaitForResourcePublication([&] { Tick(Pool); return Pool.GetStats().ParkedResourceWaits != 0; }));
	ASSERT_FALSE(SecondMaterial->GetGameThreadShaderMap());
	EXPECT_EQ(Pool.GetStats().Generation.DrawCalls, 0u);
	EXPECT_EQ(Pool.GetStats().CapturesStarted, 0u);
	EXPECT_EQ(Pool.Find(Fingerprint.AssetPath).State, EAssetThumbnailState::Pending);
	EXPECT_EQ(Pool.GetStats().Generation.Readbacks, 0u);
	EXPECT_EQ(Pool.GetStats().Generation.CacheWrites, 0u);

	FAssetCompilingManager::Get().FinishCompilationForObject(*SecondMaterial);
	ASSERT_TRUE(WaitForResourcePublication([&] {
		FAssetCompilingManager::Get().ProcessAsyncTasks();
		Tick(Pool);
		return Pool.GetStats().Generation.CacheWrites == 1;
	}));
	ASSERT_EQ(Pool.Find(Fingerprint.AssetPath).State, EAssetThumbnailState::Ready);
	EXPECT_GE(Pool.GetStats().Generation.DrawCalls, 1u);
	EXPECT_EQ(Pool.GetStats().Generation.Readbacks, 1u);
	std::filesystem::path Object;
	for (const auto& Entry : std::filesystem::recursive_directory_iterator(Root))
		if (Entry.path().extension() == ".png") Object = Entry.path();
	ASSERT_FALSE(Object.empty());
	auto Decoded = Image::DecodeImageFromFile(Object.generic_string());
	ASSERT_TRUE(Decoded);
	ASSERT_EQ(Decoded->Pixels.size(), size_t(Decoded->Width) * Decoded->Height * 4);
	std::array<size_t, 2> Opaque{};
	for (uint32 Y = 0; Y < Decoded->Height; ++Y)
		for (uint32 X = 0; X < Decoded->Width; ++X)
			if (Decoded->Pixels[(size_t(Y) * Decoded->Width + X) * 4 + 3] == std::byte{255})
				++Opaque[X >= Decoded->Width / 2];
	EXPECT_GT(Opaque[0], 0u);
	EXPECT_GT(Opaque[1], 0u);

	DMaterial* FailedMaterial = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Package("M_FailedSection"), FailedMaterial));
	ASSERT_TRUE(SavePackage(FailedMaterial->GetPackage()));
	ASSERT_TRUE(RequestMaterialRecompile(*FailedMaterial));
	FAssetCompilingManager::Get().MarkCompilationAsCanceled(*FailedMaterial);
	ASSERT_FALSE(FailedMaterial->GetGameThreadShaderMap());
	Mesh->SetMaterialSlotDefaultMaterial(1, FailedMaterial);
	FAssetThumbnailPool Failed(Manager, {.MaximumResourceWaitFrames = 0}, {.CacheRoot = Root / "Failed"});
	ASSERT_TRUE(WaitForResourcePublication([&] {
		Tick(Failed);
		return Failed.Find(Fingerprint.AssetPath).State == EAssetThumbnailState::Failed;
	}));
	EXPECT_EQ(Failed.GetStats().Generation.DrawCalls, 0u);
	EXPECT_EQ(Failed.GetStats().CapturesStarted, 0u);
	EXPECT_EQ(Failed.GetStats().Generation.Readbacks, 0u);
	EXPECT_EQ(Failed.GetStats().Generation.CacheWrites, 0u);
}

TEST_F(FEditorThumbnailVulkanTests, IndependentPoolsSubmitDistinctMeshesBeforeFirstReadback)
{
	using namespace Durin;
	const auto PackagePath = Package("SM_IndependentPools");
	DStaticMesh* Mesh = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(PackagePath, Mesh));
	auto Geometry = MakeThumbnailTetrahedron();
	DStaticMesh* MeshB = nullptr;
	const auto PathB = Package("SM_IndependentPoolsTall");
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(PathB, MeshB));
	auto Tall = Geometry;
	for (auto& Position : Tall.Sections.front().Positions) Position.z *= 5.f;
	ASSERT_TRUE(FStaticMeshTestAccess::Build(MeshB, std::move(Tall)));
	ASSERT_TRUE(FStaticMeshTestAccess::Build(Mesh, std::move(Geometry)));
	DMaterial* Material = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Package("M_IndependentPools"), Material));
	ASSERT_TRUE(RequestMaterialRecompile(*Material));
	FAssetCompilingManager::Get().FinishCompilationForObject(*Material);
	Mesh->SetMaterialSlotDefaultMaterial(0, Material);
	MeshB->SetMaterialSlotDefaultMaterial(0, Material);
	ASSERT_TRUE(SavePackage(MeshB->GetPackage()));
	const auto CatalogB = FindPackageExact(PathB);
	ASSERT_TRUE(CatalogB);
	const auto FingerprintB = CatalogB->TopLevelAssets.front();
	ASSERT_TRUE(SavePackage(Material->GetPackage()));
	ASSERT_TRUE(SavePackage(Mesh->GetPackage()));
	const auto Catalog = FindPackageExact(PackagePath);
	ASSERT_TRUE(Catalog);
	const auto& Asset = Catalog->TopLevelAssets.front();
	const FAssetData Fingerprint{
		.AssetPath = Asset.AssetPath, .AssetClassName = Asset.AssetClassName};
	DThumbnailManager Manager;
	auto Registration = Manager.RegisterCustomRenderer(DStaticMesh::StaticClass(),
		StaticMeshEditor::DStaticMeshThumbnailRenderer::StaticClass());
	ASSERT_TRUE(Registration);
	Tests::FThumbnailTestUIBackend Backend;
	Tests::FScopedActiveUIBackend BackendScope(Backend);
	const auto Root = Testing::GetTestWorkDirectory() / "IndependentPools";
	FAssetThumbnailPool First(Manager, {.MaximumResourceWaitFrames = 0}, {.CacheRoot = Root / "First", .ObjectExtension = ".png"});
	FAssetThumbnailPool Second(Manager, {.MaximumResourceWaitFrames = 0}, {.CacheRoot = Root / "Second", .ObjectExtension = ".png"});
	auto Pump = [&](FAssetThumbnailPool& Pool) {
		ProcessAsyncLoading();
		FAssetCompilingManager::Get().ProcessAsyncTasks();

		Pool.AccessTexture(&Pool == &First ? Fingerprint : FingerprintB, EAssetThumbnailPriority::Visible);
		Pool.Tick();
	};
	ASSERT_TRUE(WaitForResourcePublication([&] { Pump(First); return First.GetStats().CapturesStarted == 1; }));
	// Leave A unconsumed while B submits through the same renderer.
	ASSERT_TRUE(WaitForResourcePublication([&] { Pump(Second); return Second.GetStats().CapturesStarted > 0; }));
	EXPECT_EQ(First.GetStats().Generation.Readbacks, 0u);
	ASSERT_TRUE(WaitForResourcePublication([&] {
		Pump(First); Pump(Second);
		return First.Find(Fingerprint.AssetPath).State == EAssetThumbnailState::Ready
			&& Second.Find(FingerprintB.AssetPath).State == EAssetThumbnailState::Ready;
	}));
	ASSERT_TRUE(WaitForResourcePublication([&] {
		Pump(First); Pump(Second);
		return First.GetStats().Generation.CacheWrites && Second.GetStats().Generation.CacheWrites;
	}));
	EXPECT_EQ(First.GetStats().Generation.Readbacks, 1u);
	EXPECT_EQ(Second.GetStats().Generation.Readbacks, 1u);
	auto ReadReference = [&](const std::filesystem::path& Directory, FByteBuffer& Pixels) {
		for (const auto& Entry : std::filesystem::recursive_directory_iterator(Directory))
		{
			if (Entry.path().extension() != ".png") continue;
			auto Image = Image::DecodeImageFromFile(Entry.path().generic_string());
			ASSERT_TRUE(Image);
			Pixels = std::move(Image->Pixels);
			return;
		}
		FAIL() << "Missing reference image in " << Directory;
	};
	FByteBuffer ExpectedA, ExpectedB;
	ASSERT_NO_FATAL_FAILURE(ReadReference(Root / "First", ExpectedA));
	ASSERT_NO_FATAL_FAILURE(ReadReference(Root / "Second", ExpectedB));
	ASSERT_NE(ExpectedA, ExpectedB);
	// Queue both families back-to-back, before either output is polled.
	auto* Renderer = Manager.Find(Fingerprint.AssetClassName);
	ASSERT_NE(Renderer, nullptr);
	FThumbnailRenderTarget SharedTarget;
	FThumbnailDrawContext ContextA(Mesh), ContextB(MeshB);
	auto Submit = [&](DStaticMesh* Asset, FThumbnailDrawContext& Context, FThumbnailRenderTarget& Output) {
		ASSERT_EQ(Renderer->PrepareDraw(Asset, Context), true);
		FThumbnailManagerTestAccess::DrawPrepared(*Renderer, Asset, Context, Output);
		ASSERT_TRUE(FThumbnailManagerTestAccess::HasSubmitted(Context)) << FThumbnailManagerTestAccess::GetDiagnostic(Context);
		auto* Component = Renderer->GetPreviewScene().GetPreviewActor()->FindComponentByExactClass<DStaticMeshComponent>();
		ASSERT_NE(Component, nullptr);
		EXPECT_EQ(Component->GetStaticMesh(), nullptr);
	};
	// Compare geometry against the cold cache output, then compare full RGBA
	// against isolated draws with the same warmed studio lighting and PSO mode.
	FByteBuffer IsolatedA, IsolatedB;
	ASSERT_NO_FATAL_FAILURE(Submit(Mesh, ContextA, SharedTarget));
	ASSERT_TRUE(Tests::FinishThumbnailCapture(FThumbnailManagerTestAccess::Result(ContextA), IsolatedA, Error)) << Error;
	ASSERT_NO_FATAL_FAILURE(Submit(MeshB, ContextB, SharedTarget));
	ASSERT_TRUE(Tests::FinishThumbnailCapture(FThumbnailManagerTestAccess::Result(ContextB), IsolatedB, Error)) << Error;
	auto Coverage = [](const FByteBuffer& Pixels) {
		FByteBuffer Alpha;
		for (size_t Index = 3; Index < Pixels.size(); Index += 4) Alpha.push_back(Pixels[Index]);
		return Alpha;
	};
	const auto CoverageA = Coverage(IsolatedA), CoverageB = Coverage(IsolatedB);
	ASSERT_NE(CoverageA, CoverageB);
	EXPECT_EQ(CoverageA, Coverage(ExpectedA));
	EXPECT_EQ(CoverageB, Coverage(ExpectedB));
	ASSERT_NO_FATAL_FAILURE(Submit(Mesh, ContextA, SharedTarget));
	ASSERT_NO_FATAL_FAILURE(Submit(MeshB, ContextB, SharedTarget));
	FByteBuffer PixelsA, PixelsB;
	ASSERT_TRUE(Tests::FinishThumbnailCapture(FThumbnailManagerTestAccess::Result(ContextB), PixelsB, Error)) << Error;
	ASSERT_TRUE(Tests::FinishThumbnailCapture(FThumbnailManagerTestAccess::Result(ContextA), PixelsA, Error)) << Error;
	EXPECT_EQ(PixelsA, IsolatedA);
	EXPECT_EQ(PixelsB, IsolatedB);
}
