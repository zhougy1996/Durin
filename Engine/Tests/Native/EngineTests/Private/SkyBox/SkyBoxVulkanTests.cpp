#include "NativeAssetBuildTestSupport.h"
#include "SceneViewProjection.h"
#include "SceneViewExtension.h"
#include "RDG/RDGTextureTransfer.h"
#include "../TextureCopyReadbackTestSupport.h"
#include "NativeTestSupport.h"
#include "NativePackageUnloadTestSupport.h"
#include "RenderResource.h"
#include "AssetForge/Builtins/PBRMaterialParameters.h"
#include "../Materials/ExplicitMaterialProgramTestFixture.h"
#include "SkyMeshTestSupport.h"
#include "Resources/RendererResourceCoordinator.h"
#include "Actors/SkyLightActor.h"
#include "Components/SkyLightComponent.h"
#include <glm/gtc/packing.hpp>
#include "Threading/TaskRuntime.h"
#include "RenderResourcePreparation.h"
#include "NativeAssetTestSupport.h"
#include "Misc/MountPathTestSupport.h"
#include "VulkanEngineTestSupport.h"
#include "SkyBoxTestSupport.h"
#include "../LightSceneTestSupport.h"
#include "Asset/AssetCompilingManager.h"
#include "Asset/Load.h"
#include "Materials/DefaultMaterialService.h"
#include "Materials/MaterialInstance.h"
#include "Materials/MaterialExpressionTextureCoordinates.h"
#include "Materials/MaterialExpressionConstant.h"
#include "Materials/MaterialExpressionVector.h"
#include "Client/SceneViewport.h"
#include "Modules/ModuleTestSupport.h"
#include "Misc/FileHelper.h"
#include "Rendering/PrimitiveSceneProxy.h"
#include "Rendering/PrimitiveDrawInterface.h"
#include "Renderers/SceneVisibility.h"
#include "Renderers/SceneRendererProfiling.h"
#include "Renderers/SceneViewState.h"
#include "AssetForge/Builtins/TextureCubeImport.h"
#include "Texture/TextureCubeFactoryTestSupport.h"
#include "Texture/TextureCubeBuilder.h"

namespace Durin::Tests
{
	struct FCaptureExtension final : ISceneViewExtension
	{
		FByteBuffer Pixels;
		std::vector<int> Stages;
		void SetupViewFamily(FSceneViewRenderOptions&) override { Stages.push_back(1); }
		void SetupView(const FSceneViewFamily&, FSceneView&) override { Stages.push_back(2); }
		void PreRenderViewFamily_RenderThread(FRDGBuilder&, const FSceneViewFamily&) override { Stages.push_back(3); }
		void PreRenderView_RenderThread(FRDGBuilder&, const FSceneView&) override { Stages.push_back(4); }
		auto PrePostProcessPass_RenderThread(FRDGBuilder& Graph, const FSceneView&,
			FRDGTextureRef Color, FRDGTextureRef Depth) -> FRDGTextureRef override
		{
			Stages.push_back(5);
			EXPECT_NE(Depth, nullptr);
			return Color;
		}
		auto PreDisplay_RenderThread(FRDGBuilder& Graph, const FPreDisplayInputs& Inputs) -> FRDGPassHandle override
		{
			Stages.push_back(6);
			return AddEnqueueCopyPass(Graph, RDG_EVENT_NAME("Test.ExtensionCapture"),
				{Inputs.DisplayInput, {ERHITextureAspect::Color, 0, 1, 0, 1}},
				[this](FRHICommandListImmediate& Commands, FRHITexture* Source, FRHITextureSubresourceRange) {
					Tests::ReadCopySourcePixels(Commands, Source, Pixels);
				});
		}
		void PostRenderView_RenderThread(FRDGBuilder&, const FSceneView&, FRDGTextureRef) override { Stages.push_back(7); }
		void PostRenderViewFamily_RenderThread(FRDGBuilder&, const FSceneViewFamily&, FRDGTextureRef) override { Stages.push_back(8); }
	};
}

namespace
{
	// A visible dynamic proxy sees each main-view collection, including preparation retries.
	struct FCollectionProbe final : Durin::FPrimitiveSceneProxy
	{
		mutable size_t Collections = 0;
		std::function<void()> OnCollect;
		auto GetLocalBounds() const -> Durin::FBox override { return Durin::FBox(Durin::FVector3(-10), Durin::FVector3(10)); }
		auto CollectMeshBatches(const Durin::FMeshCollectionContext&, Durin::FMeshBatchCollector&) const -> void override { ++Collections; if (OnCollect) OnCollect(); }
	};

	class FSkyValidationFrame final
	{
	public:
		explicit FSkyValidationFrame(Durin::FRHICommandListImmediate& InCommands) : Commands(InCommands)
		{
			++Durin::GRenderFrameCounterRenderThread;
			Commands.SwitchPipeline(Durin::ERHIPipeline::Graphics);
			Commands.GetExecutor().SubmitBeginFrame();
		}
		~FSkyValidationFrame()
		{
			Commands.GetExecutor().SubmitEndFrame();
		}
	private:
		Durin::FRHICommandListImmediate& Commands;
	};

	// The host pumps loading frames; render commands never wait for shader compilation.
	auto RenderPreparedSkyView(Durin::FRendererModule& Renderer, Durin::FScene& Scene,
		const Durin::FSceneViewInitOptions& View, const Durin::FTextureRHIRef& Color,
		const Durin::FSceneViewRenderOptions& Options, Durin::FSceneViewStatistics* Statistics,
		const std::function<void(Durin::FRHICommandListImmediate&)>& AfterDraw,
		std::shared_ptr<const Durin::FRDGCapture>* OutGraph = nullptr) -> Durin::ERenderViewResult
	{
		using namespace Durin;
		const auto Preparation = FRenderResourcePreparation::Create();
		auto Result = ERenderViewResult::RendererResourcesPending;
		const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
		do
		{
			ProcessThreadUntilIdle();
			EnqueueRenderCommand("PrepareSkyValidationView", [&](FRHICommandListImmediate& Commands) {
				FSkyValidationFrame Frame(Commands);
				const auto DrawsBefore = Commands.GetNumRecordedDrawCommands();
				FSceneViewFamily Family(&Scene, View, Options);
				Family.StatisticsScope = Statistics ? EViewStatisticsScope::PrimaryView : EViewStatisticsScope::None;
				Renderer.PrepareViewFamilyResources(Commands, Family, Color, Preparation);
				EXPECT_EQ(Commands.GetNumRecordedDrawCommands(), DrawsBefore);
				const auto State = Preparation.GetProgress().State;
				if (State == ERenderResourcePreparationState::Pending) return;
				if (State != ERenderResourcePreparationState::Ready)
				{ Result = ERenderViewResult::RendererResourcesUnavailable; return; }
				Family.bCaptureGraph = OutGraph != nullptr;
				const auto Outcome = Renderer.RenderViewFamily_RenderThread(Commands, Family, Color);
				Result = Outcome.Result;
				if (OutGraph) *OutGraph = Outcome.GraphCapture;
				if (Statistics) *Statistics = Outcome.PerViewStatistics.empty() ? FSceneViewStatistics{} : Outcome.PerViewStatistics.front();
				if (Result == ERenderViewResult::Success) AfterDraw(Commands);
			});
			FlushRenderingCommands();
			if (Result != ERenderViewResult::RendererResourcesPending || testing::Test::HasFatalFailure()) break;
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		} while (std::chrono::steady_clock::now() < Deadline);
		if (Result == ERenderViewResult::RendererResourcesPending)
		{
			Preparation.RequestCancel();
			EnqueueRenderCommand("RetireSkyValidationPreparation", [&](FRHICommandListImmediate&) {
				Preparation.Retire_RenderThread(ERenderResourcePreparationState::Canceled);
			});
			FlushRenderingCommands();
		}
		return Result;
	}

	void CreateOcclusionTriangle(Durin::DStaticMesh*& OcclusionMesh, Durin::DMaterial*& OcclusionMaterial,
		Durin::DStaticMeshComponent*& OcclusionComponent)
	{
		OcclusionMesh = Durin::DStaticMesh::CreateDebugTriangle();
		OcclusionMaterial = Durin::NewObject<Durin::DMaterial>();
		const auto OcclusionMaterialValidation = Durin::Testing::MakePBRMaterialExpressionsForTest().Apply(*OcclusionMaterial);
		ASSERT_TRUE(OcclusionMaterialValidation);
		Durin::FMaterialStaticProperties OcclusionProperties;
		OcclusionProperties.bTwoSided = true;
		ASSERT_TRUE(OcclusionMaterial->SetStaticProperties(OcclusionProperties));
		ASSERT_TRUE(OcclusionMaterial->SetVectorParameterValue(Durin::AssetForge::Builtins::MaterialParameters::BaseColorName(), {1.0, 0.0, 0.0}));
		Durin::DObject* OcclusionMaterialCompilationObject = OcclusionMaterial;
		Durin::FAssetCompilingManager::Get().FinishCompilationForObjects(
			std::span<Durin::DObject* const>(&OcclusionMaterialCompilationObject, 1));
		ASSERT_TRUE(OcclusionMaterial->GetMaterialCompileStatus().IsCurrent());
		OcclusionComponent = Durin::NewObject<Durin::DStaticMeshComponent>();
		OcclusionComponent->SetStaticMesh(OcclusionMesh);
		OcclusionComponent->SetMaterial(OcclusionMaterial);
	}

	auto ProjectPanoramaFixture(
		const std::filesystem::path& Path,
		const Durin::AssetForge::Builtins::FTextureCubePanoramaImportSettings& Settings,
		Durin::FTextureCubeFaceImages& OutSource,
		std::string& OutError
	) -> bool
	{
		auto EncodedBytes = Durin::FFileHelper::LoadFileToArray(Path);
		if (!EncodedBytes)
		{
			OutError = "Failed to read the panorama fixture.";
			return false;
		}
		Durin::AssetForge::Builtins::FTextureCubePanoramaSourceData Panorama;
		if (!Durin::AssetForge::Builtins::TranslateTextureCubePanoramaSource(
				*EncodedBytes, Path.extension().generic_string(), Panorama, OutError))
			return false;
		return std::visit([&](const auto& Source) {
			auto Result = Durin::TextureCubeBuilder::ProjectEquirectangularTextureCube(
				Source, {Settings.FaceDimension, Settings.ExposureEV}, OutSource);
			if (!Result) OutError = Result.error().Diagnostic;
			return Result.has_value();
		}, Panorama);
	}
} // namespace

static void ValidateDynamicSkyLighting(Durin::FRendererModule& Renderer, Durin::DTextureCube& SpecifiedCube,
    const std::filesystem::path& CaptureDirectory);

class FSkyBoxVulkanTests : public testing::Test
{
protected:
	static void SetUpTestSuite()
	{
		using namespace Durin;
		InitializeDObjectSystem();
		if (!IsTaskSchedulerRunning()) ASSERT_TRUE(InitializeTaskScheduler(2));
		ASSERT_TRUE(InitializeGameThreadTaskExecutor());
		InitializeAssetCompilingManager();
		FModuleManager::Get().LoadModuleChecked("RenderCore");
		ASSERT_TRUE(RHIInit(Tests::GetVulkanEngineTestInitializationContext()));
		InitRenderingThread();
	}

	static void TearDownTestSuite()
	{
		using namespace Durin;
		ShutdownAssetCompilingManager();
		ShutdownRenderingThread();
		RHIExit();
		ShutdownTaskSystem();
	}
};

TEST_F(FSkyBoxVulkanTests, SamplesPanoramaFacesMipsBoundariesAndHdrWithoutParallax)
{
	ASSERT_TRUE(Durin::FMountPaths::InitDefaultMountPoints());
	ASSERT_TRUE(Durin::RefreshAssetRegistry());
	std::vector<Durin::FMountPoint> MountDefinitions(
		Durin::FMountPaths::GetRegisteredMountPoints().begin(),
		Durin::FMountPaths::GetRegisteredMountPoints().end()
	);
	const std::filesystem::path AssetRoot =
		Durin::Testing::GetTestWorkDirectory() / "SkyBoxAssets";
	Durin::Testing::RemoveTestWorkDirectory(AssetRoot);
	std::filesystem::create_directories(AssetRoot);
	MountDefinitions.push_back({.VirtualRoot = "/SkyBoxAssetTests/", .Owner = Durin::EMountOwner::Test, .Root = AssetRoot, .bAutoScan = true, .bContentWritable = true});
	Durin::Testing::FScopedMountRegistryFixture Mounts(MountDefinitions);
	ASSERT_TRUE(Mounts.IsValid()) << Mounts.GetError();
	Durin::FModuleManager::Get().LoadModuleChecked("TextureCompressor");
	Durin::FModuleManager::Get().LoadModuleChecked("AssetForgeBuiltins");

	Durin::FRendererModule Renderer;
	Durin::FScenePtr SceneOwner = Renderer.CreateScene();
	auto& Scene = static_cast<Durin::FScene&>(*SceneOwner);
	Durin::EnqueueRenderCommand("BeginSkyBoxValidationFrame", [](Durin::FRHICommandListImmediate& CommandList) {
		CommandList.SwitchPipeline(Durin::ERHIPipeline::Graphics);
		CommandList.GetExecutor().SubmitBeginFrame();
	});
	Durin::FModuleTestHarness RendererLifecycle("SkyBoxRendererTest");
	RendererLifecycle.Start(Renderer);
	ASSERT_TRUE(Durin::InitializeDefaultMaterialService());
	Durin::FPackagePath CubeMaterialPath, ProceduralMaterialPath;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/Engine/Materials/DefaultCubeSky", CubeMaterialPath));
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/Engine/Materials/DefaultProceduralSky", ProceduralMaterialPath));
	EXPECT_EQ(Durin::FindResidentPackage(CubeMaterialPath), nullptr);
	EXPECT_EQ(Durin::FindResidentPackage(ProceduralMaterialPath), nullptr);
	Durin::FSceneViewStateOwner ViewStateOwner = Renderer.CreateViewState();
	ASSERT_TRUE(ViewStateOwner);
	const Durin::FSceneViewStateId ViewStateId = ViewStateOwner.GetId();
	Durin::FSceneViewStateOwner StaleViewStateOwner = Renderer.CreateViewState();
	ASSERT_TRUE(StaleViewStateOwner);
	const Durin::FSceneViewStateId StaleViewStateId =
		StaleViewStateOwner.GetId();
	StaleViewStateOwner.Reset();
	auto BackloggedViewport = Durin::FSceneViewport::CreateOffscreen(nullptr);
	BackloggedViewport->InitializeViewState(&Renderer);
	std::weak_ptr<Durin::FSceneViewport> BackloggedViewportWeak =
		BackloggedViewport;
	Durin::EnqueueRenderCommand("RetainBackloggedSceneViewport",
		[BackloggedViewport](Durin::FRHICommandListImmediate&) {});
	BackloggedViewport.reset();

	Durin::Testing::TFactoryImportResult<Durin::DTextureCube> CubeResult = Durin::AssetForge::Builtins::ImportTextureCubePanoramaForTest(
		GetSkyBoxPanoramaFixture("AnalyticalLDR.tga").generic_string(),
		"/SkyBoxAssetTests/VulkanPanoramaLdr",
		{.FaceDimension = 64}
	);
	ASSERT_TRUE(CubeResult) << CubeResult.Message;
	auto CubeReference = CubeResult.Asset->GetTextureReferenceRHI();
	ASSERT_NE(CubeReference, nullptr);
	auto PlatformData = std::make_shared<Durin::FTextureCubePlatformData>(*CubeResult.Asset->GetPlatformData());
	Durin::Testing::TFactoryImportResult<Durin::DTextureCube> HdrCubeResult = Durin::AssetForge::Builtins::ImportTextureCubePanoramaForTest(
		GetSkyBoxPanoramaFixture("AnalyticalHDR.hdr").generic_string(),
		"/SkyBoxAssetTests/VulkanPanoramaHdr",
		{.FaceDimension = 64, .ExposureEV = 1.0f, .Output = Durin::ETextureCubeOutput::HDR}
	);
	ASSERT_TRUE(HdrCubeResult) << HdrCubeResult.Message;
	ASSERT_EQ(HdrCubeResult.Asset->GetPixelFormat(), Durin::EPixelFormat::RGBA32_FLOAT);
	auto HdrCubeReference = HdrCubeResult.Asset->GetTextureReferenceRHI();
	ASSERT_NE(HdrCubeReference, nullptr);
	auto HdrPlatformData = std::make_shared<Durin::FTextureCubePlatformData>(*HdrCubeResult.Asset->GetPlatformData());
	Durin::FTextureCubeFaceImages SourceData;
	std::string ProjectionError;
	ASSERT_TRUE(ProjectPanoramaFixture(
		GetSkyBoxPanoramaFixture("AnalyticalLDR.tga"),
		{.FaceDimension = 64}, SourceData, ProjectionError)) << ProjectionError;
	std::array<std::array<uint8, 4>, Durin::TextureCubeFaceCount> SourceColors;
	std::array<std::array<uint8, 4>, Durin::TextureCubeFaceCount> HdrSourceColors;
	const Durin::FVector3f HdrTint{0.5f, 0.25f, 1.0f};
	constexpr float HdrIntensity = 2.0f;
	const auto CaptureDirectory = Durin::Testing::CreateTestFixtureDirectory("SkyParity");
	for (size_t FaceIndex = 0; FaceIndex < Durin::TextureCubeFaceCount; ++FaceIndex)
	{
		SourceColors[FaceIndex] = GetSourceColor(
			SourceData, static_cast<Durin::ETextureCubeFace>(FaceIndex), 32, 32
		);
		std::array<float, 4> Linear;
		std::memcpy(Linear.data(), HdrPlatformData->Faces[FaceIndex].Mips[0].Pixels.data()
			+ (32 * 64 + 32) * 16, 16);
		const auto Mapped = Durin::DisplayMapping::MapSceneLinearToDisplayLinear(
			Durin::FVector3f(Linear[0], Linear[1], Linear[2]) * HdrTint * HdrIntensity, 0.0f);
		for (uint32 Channel = 0; Channel < 3; ++Channel)
		{
			const float Value = Mapped[Channel];
			const float Encoded = Value <= 0.0031308f ? Value * 12.92f
				: 1.055f * std::pow(Value, 1.0f / 2.4f) - 0.055f;
			HdrSourceColors[FaceIndex][Channel] = static_cast<uint8>(std::lround(std::clamp(Encoded, 0.0f, 1.0f) * 255.0f));
		}
		HdrSourceColors[FaceIndex][3] = 255;
		SourceColors[FaceIndex] =
			MapSrgbReferenceThroughDisplay(SourceColors[FaceIndex]);
	}
	Durin::DStaticMesh* OcclusionMesh = nullptr;
	Durin::DMaterial* OcclusionMaterial = nullptr;
	Durin::DStaticMeshComponent* OcclusionComponent = nullptr;
	ASSERT_NO_FATAL_FAILURE(CreateOcclusionTriangle(OcclusionMesh, OcclusionMaterial, OcclusionComponent));
	auto OcclusionProxy = std::make_shared<std::unique_ptr<Durin::FPrimitiveSceneProxy>>(
		OcclusionComponent->CreateSceneProxy()
	);
	ASSERT_NE(*OcclusionProxy, nullptr);

	std::optional<Durin::FViewEnvironmentOverride> Environment = Durin::FViewEnvironmentOverride{.TextureReference = CubeReference};

	Durin::EnqueueRenderCommand("EndSkyBoxValidationSetupFrame", [](Durin::FRHICommandListImmediate& CommandList) {
		CommandList.GetExecutor().SubmitEndFrame();
	});
	Durin::FlushRenderingCommands();
	EXPECT_TRUE(BackloggedViewportWeak.expired());

	auto ObservedCubeTarget =
		std::make_shared<std::atomic<Durin::FRHITexture*>>(nullptr);
	Durin::EnqueueRenderCommand("ObserveInitialCubeTarget",
		[CubeReference, ObservedCubeTarget](
			Durin::FRHICommandListImmediate&
		) {
			ObservedCubeTarget->store(
				CubeReference->GetReferencedTexture_RenderThread(),
				std::memory_order_release
			);
		}
	);
	Durin::FlushRenderingCommands();
	Durin::FRHITexture* InitialCubeTarget =
		ObservedCubeTarget->load(std::memory_order_acquire);
	ASSERT_NE(InitialCubeTarget, nullptr);
	Durin::ProcessThreadUntilIdle();
	ASSERT_FALSE(CubeResult.Asset->HasPendingRenderResourceInitialization());

	CubeResult.Asset->PostEditChange();
	ASSERT_TRUE(CubeResult.Asset->FinishCachePlatformData());
	EXPECT_EQ(CubeResult.Asset->GetTextureReferenceRHI(), CubeReference);
	Durin::FlushRenderingCommands();
	Durin::ProcessThreadUntilIdle();
	ASSERT_NE(CubeResult.Asset->GetResource(), nullptr);
	EXPECT_TRUE(CubeResult.Asset->GetResource()->GetTextureRHI_GameThread());
	EXPECT_FALSE(CubeResult.Asset->HasPendingRenderResourceInitialization());
	Durin::EnqueueRenderCommand("ObserveReplacementCubeTarget",
		[CubeReference, ObservedCubeTarget](
			Durin::FRHICommandListImmediate&
		) {
			ObservedCubeTarget->store(
				CubeReference->GetReferencedTexture_RenderThread(),
				std::memory_order_release
			);
		}
	);
	Durin::FlushRenderingCommands();
	Durin::FRHITexture* ReplacementCubeTarget =
		ObservedCubeTarget->load(std::memory_order_acquire);
	ASSERT_NE(ReplacementCubeTarget, nullptr);
	EXPECT_NE(ReplacementCubeTarget, InitialCubeTarget);

	struct FValidationResult
	{
		bool bSucceeded = true;
		std::string Error;
		std::array<Durin::FByteBuffer, Durin::TextureCubeFaceCount> PrincipalAxes;
		std::array<Durin::FByteBuffer, Durin::TextureCubeFaceCount> HdrPrincipalAxes;
		std::array<Durin::FByteBuffer, 2> LongitudeSeam;
		std::array<Durin::FByteBuffer, 2> FaceBoundary;
		Durin::FByteBuffer Translated;
		Durin::FByteBuffer Perspective;
		Durin::FByteBuffer MeshPrototype;
		Durin::FByteBuffer Transparent;
		Durin::FByteBuffer StatefulNoConsumer;
		Durin::FByteBuffer StaleStateNoConsumer;
		Durin::FByteBuffer StatefulLitNoConsumer;
		Durin::FByteBuffer StatefulLetterboxedNoConsumer;
		Durin::FByteBuffer EnvironmentRotated;
		Durin::FByteBuffer ExplicitOverride;
		Durin::FByteBuffer Letterboxed;
		Durin::FByteBuffer Occluded;
		Durin::FByteBuffer ForwardLitSky;
		Durin::FByteBuffer HybridLitSky;
		std::shared_ptr<const Durin::FRDGCapture> HybridSkyGraph;
		Durin::ERenderViewResult InvalidOutputResult =
			Durin::ERenderViewResult::Success;
		Durin::ERenderViewResult MissingEnvironmentResult =
			Durin::ERenderViewResult::Success;
		Durin::FSceneViewStatistics FirstViewStatistics;
		bool bCapturedFirstViewStatistics = false;
		bool bTypedHistoryCandidateCommitted = false;
		bool bTypedHistoryAbortRetainedCommitted = false;
		bool bTypedHistoryResetReleased = false;
	};
	auto Result = std::make_shared<FValidationResult>();
	Durin::FTextureRHIRef Color;

	Durin::EnqueueRenderCommand("RenderSkyBoxValidationFrame",
		[&Color, CubeReference, PlatformData, HdrCubeReference, HdrPlatformData, Result](Durin::FRHICommandListImmediate& CommandList) mutable {
			FSkyValidationFrame Frame(CommandList);

			Durin::FRHITexture* CubeTexture =
				CubeReference->GetReferencedTexture_RenderThread();
			if (CubeTexture == nullptr)
			{
				Result->bSucceeded = false;
				Result->Error = "Cube render resource was not ready.";
				return;
			}
			for (uint32 FaceIndex = 0; FaceIndex < Durin::TextureCubeFaceCount; ++FaceIndex)
			{
				for (uint32 MipIndex = 0; MipIndex < PlatformData->Faces[FaceIndex].Mips.size(); ++MipIndex)
				{
					Durin::FByteBuffer MipPixels;
					if (!Durin::GDynamicRHI->RHIReadTexture2D(
							CommandList, CubeTexture, MipIndex, FaceIndex, MipPixels
						)
						|| !std::ranges::equal(MipPixels, PlatformData->Faces[FaceIndex].Mips[MipIndex].Pixels))
					{
						Result->bSucceeded = false;
						Result->Error = std::format(
							"Cube readback mismatch for face {} mip {}.", FaceIndex, MipIndex
						);
						return;
					}
				}
			}
			Durin::FRHITexture* HdrCubeTexture =
				HdrCubeReference->GetReferencedTexture_RenderThread();
			if (HdrCubeTexture == nullptr)
			{
				Result->bSucceeded = false;
				Result->Error = "HDR cube render resource was not ready.";
				return;
			}
			for (uint32 FaceIndex = 0; FaceIndex < Durin::TextureCubeFaceCount; ++FaceIndex)
			{
				for (uint32 MipIndex = 0; MipIndex < HdrPlatformData->Faces[FaceIndex].Mips.size(); ++MipIndex)
				{
					Durin::FByteBuffer MipPixels;
					if (!Durin::GDynamicRHI->RHIReadTexture2D(
							CommandList, HdrCubeTexture, MipIndex, FaceIndex, MipPixels
						)
						|| !std::ranges::equal(MipPixels, HdrPlatformData->Faces[FaceIndex].Mips[MipIndex].Pixels))
					{
						Result->bSucceeded = false;
						Result->Error = std::format(
							"HDR-derived cube readback mismatch for face {} mip {}.", FaceIndex, MipIndex
						);
						return;
					}
				}
			}

			Durin::FRHITextureCreateDesc ColorDesc = Durin::FRHITextureCreateDesc::Create2D(
														 "SkyBoxValidationColor", 17, 17, Durin::EPixelFormat::SRGBA8_UNORM
			)
														 .SetFlags(Durin::ETextureCreateFlags::RenderTargetable | Durin::ETextureCreateFlags::ShaderResource | Durin::ETextureCreateFlags::CPUReadback);
			Color = Durin::GDynamicRHI->RHICreateTexture(CommandList, ColorDesc);
			if (Color == nullptr)
			{
				Result->bSucceeded = false;
				Result->Error = "Failed to create the validation output target.";
				return;
			}
			Durin::FVolumetricCloudViewHistory History;
			(void)History.Begin({}, 1, false);
			History.SetPending(Color, 1, 1);
			History.Commit();
			Result->bTypedHistoryCandidateCommitted =
				History.CommittedPolicyKey == 1
				&& History.CommittedTexture == Color;
			(void)History.Begin({}, 2, false);
			History.SetPending(Color, 2, 1);
			History.Abort();
			Result->bTypedHistoryAbortRetainedCommitted =
				History.CommittedPolicyKey == 1
				&& History.CommittedTexture == Color
				&& History.PendingTexture == nullptr;
			History.Reset();
			Result->bTypedHistoryResetReleased =
				History.CommittedPolicyKey == 0
				&& History.CommittedTexture == nullptr;

		});
	Durin::FlushRenderingCommands();
	auto ValidateViews = [&]() {
		if (!Result->bSucceeded) return;
		auto MakePerspectiveCamera = [](const Durin::FVector3& Direction, const Durin::FVector3& Location) {
			Durin::FSceneViewInitOptions Camera;
			Camera.ViewLocation = Location;
			Camera.ViewMatrix = MakePrincipalAxisViewMatrix(Direction, Location);
			Camera.ProjectionMatrix = glm::perspectiveLH_ZO(glm::half_pi<double>(), 1.0, 0.1, 1000.0);
			return Camera;
		};
		auto RenderWithOptions = [&](const Durin::FSceneViewInitOptions& View, Durin::FByteBuffer& OutPixels,
			const Durin::FSceneViewRenderOptions& Options,
			Durin::ERenderMode RenderMode = Durin::ERenderMode::Unlit, Durin::FSceneViewStatistics* OutStatistics = nullptr,
			std::shared_ptr<const Durin::FRDGCapture>* OutGraph = nullptr) {
			Durin::FSceneViewInitOptions RenderView = View;
			// Standalone reference images use the entire validation texture.
			RenderView.UnconstrainedViewRect = {};
			RenderView.Settings.Mode.RenderMode = RenderMode;

			Durin::FSceneViewStatistics Statistics;
			bool bReadback = false;
			auto ViewOptions = Options;
			std::unique_ptr<Durin::FCubeSkyCaptureMaterial> SkyMaterial;
			if (!ViewOptions.Environment && Environment)
			{
				auto Created = Durin::FCubeSkyCaptureMaterial::Create(*Environment);
				if (!Created) { Result->bSucceeded = false; Result->Error = Created.error(); return false; }
				SkyMaterial = std::move(*Created);
				ViewOptions.Environment = SkyMaterial->GetEnvironment();
			}
			const auto Outcome = RenderPreparedSkyView(Renderer, Scene, RenderView, Color, ViewOptions, &Statistics,
				[&](Durin::FRHICommandListImmediate& Commands) {
					bReadback = Durin::GDynamicRHI->RHIReadTexture2D(Commands, Color, 0, 0, OutPixels);
				}, OutGraph);
			if (Outcome != Durin::ERenderViewResult::Success || !bReadback)
			{
				Result->bSucceeded = false;
				Result->Error = std::format("Validation view failed: result={}, readback={}", uint8(Outcome), bReadback);
				return false;
			}
			if (OutStatistics) *OutStatistics = Statistics;
			if (!Result->bCapturedFirstViewStatistics)
			{
				Result->FirstViewStatistics = Statistics;
				Result->bCapturedFirstViewStatistics = true;
			}
			return true;
		};
		auto Render = [&](const Durin::FSceneViewInitOptions& View,
						  Durin::FByteBuffer& OutPixels) {
			return RenderWithOptions(View, OutPixels, {});
		};

		constexpr std::array<Durin::FVector3, Durin::TextureCubeFaceCount> Directions = {
			Durin::FVector3(1.0, 0.0, 0.0),
			Durin::FVector3(-1.0, 0.0, 0.0),
			Durin::FVector3(0.0, 1.0, 0.0),
			Durin::FVector3(0.0, -1.0, 0.0),
			Durin::FVector3(0.0, 0.0, 1.0),
			Durin::FVector3(0.0, 0.0, -1.0)
		};
		for (size_t FaceIndex = 0; FaceIndex < Directions.size(); ++FaceIndex)
		{
			if (!Render(MakePrincipalAxisView(Directions[FaceIndex], {}, 17, 17), Result->PrincipalAxes[FaceIndex])) return;
		}
		{
			using namespace Durin;
			// Compare every texel, including both sides of the seam, with independent camera renders.
			auto Sky = FCubeSkyCaptureMaterial::Create(*Environment);
			ASSERT_TRUE(Sky);
			auto OtherState = Renderer.CreateViewState();
			FSceneViewFamily Family;
			Family.Scene = &Scene;
			Family.Options.Environment = (*Sky)->GetEnvironment();
			Family.StatisticsScope = EViewStatisticsScope::AllViews;
			Family.bCaptureGraph = true;
			auto Single = Family;
			FSceneViewInitOptions SingleOptions(Single);
			SingleOptions.ViewState = ViewStateId;
			SingleOptions.ViewMatrix = MakePrincipalAxisViewMatrix(Directions[0], {});
			SingleOptions.Settings.Mode.RenderMode = ERenderMode::Unlit;
			AddSceneView(std::move(SingleOptions));
			for (uint32 Eye = 0; Eye < 2; ++Eye)
			{
				FSceneViewInitOptions Options(Family);
				Options.ViewMatrix = MakePrincipalAxisViewMatrix(Directions[Eye], {});
				Options.ViewState = Eye == 0 ? ViewStateId : OtherState.GetId();
				Options.UnconstrainedViewRect = {17 * Eye, 0, 17, 17};
				Options.Settings.Mode.RenderMode = ERenderMode::Unlit;
				if (Eye == 1) Options.ClearColor = {0.125f, 0.25f, 0.375f, 1.f};
				AddSceneView(std::move(Options));
			}
			// A queued singleton resolves its implicit rectangle and matches synchronous RenderView.
			size_t Finishes = 0;
			Single.RenderTarget = Color;
			ENQUEUE_RENDER_COMMAND(BeginSingleViewTestFrame)([](FRHICommandListImmediate& Commands) {
				++GRenderFrameCounterRenderThread;
				Commands.GetExecutor().SubmitBeginFrame();
			});
			auto Extension = FSceneViewExtensions::NewExtension<Tests::FCaptureExtension>();
			auto Local = std::make_shared<Tests::FCaptureExtension>();
			Single.AddViewExtension(Local);
			Renderer.BeginRenderingViewFamily(std::move(Single), [&](FSceneViewFamilyResult Outcome) {
				++Finishes;
				EXPECT_EQ(Outcome.Result, ERenderViewResult::Success);
				EXPECT_EQ(Outcome.PerViewStatistics.size(), 1u);
				ASSERT_TRUE(Outcome.GraphCapture);
				const auto& Capture = *Outcome.GraphCapture;
				const auto Display = std::ranges::find(Capture.Passes, "Scene.PostProcess", &FRDGPassCapture::Name);
				ASSERT_NE(Display, Capture.Passes.end());
				size_t Captures = 0;
				for (const auto& Pass : Capture.Passes)
				{
					if (Pass.Name != "Test.ExtensionCapture") continue;
					++Captures;
					EXPECT_TRUE(std::ranges::any_of(Capture.Dependencies, [&](const auto& Edge) {
						return Edge.BeforePass == Pass.DeclarationIndex && Edge.AfterPass == Display->DeclarationIndex;
					}));
				}
				EXPECT_EQ(Captures, 2u);
			});
			FSceneViewExtensions::UnregisterExtension(Extension);
			ENQUEUE_RENDER_COMMAND(ReadSingleViewOutput)([&](FRHICommandListImmediate& Commands) {
				FByteBuffer Pixels;
				EXPECT_TRUE(GDynamicRHI->RHIReadTexture2D(Commands, Color, 0, 0, Pixels));
				EXPECT_EQ(Pixels, Result->PrincipalAxes.front());
				Commands.GetExecutor().SubmitEndFrame();
			});
			FlushRenderingCommands();
			EXPECT_EQ(Finishes, 1u);
			EXPECT_EQ(Extension->Stages, (std::vector<int>{1, 2, 3, 4, 5, 6, 7, 8}));
			EXPECT_EQ(Local->Stages, Extension->Stages);
			EXPECT_FALSE(Extension->Pixels.empty());
			EXPECT_EQ(Local->Pixels, Extension->Pixels);

			// Reject a bad second slot before preparing the valid first view.
			auto Invalid = Family;
			Invalid.GetViews()[0].UnconstrainedViewRect = {0, 0, 8, 17};
			FViewFamilyOutput InvalidOutput;
			InvalidOutput.AcquireOutput = [&](FRHICommandListImmediate&) { return Color; };
			uint32 InvalidPrepares = 0, InvalidFinishes = 0;
			Invalid.GetViewPreparations = [&](std::span<FViewPreparationRequest>) { ++InvalidPrepares; };
			InvalidOutput.FinishOutput = [&](FRHICommandListImmediate&, FRHITexture*, FSceneViewFamilyResult Outcome) {
				++InvalidFinishes;
				EXPECT_EQ(Outcome.Result, ERenderViewResult::InvalidOutput);
			};
			for (const auto BadRect : {FSceneViewRect{7, 0, 9, 17}, FSceneViewRect{16, 0, 2, 17}, FSceneViewRect{}})
			{
				Invalid.GetViews()[1].UnconstrainedViewRect = BadRect;
				Renderer.BeginRenderingViewFamily(Invalid, InvalidOutput);
			}
			FlushRenderingCommands();
			EXPECT_EQ(InvalidPrepares, 0u);
			EXPECT_EQ(InvalidFinishes, 3u);

			std::array<FRenderResourcePreparation, 2> Preparations;
			Family.GetViewPreparations = [&, RightState = OtherState.GetId()](std::span<FViewPreparationRequest> Views) {
				ASSERT_EQ(Views.size(), Preparations.size());
				for (size_t Index = 0; Index < Views.size(); ++Index)
				{
					const auto& View = Views[Index].View;
					EXPECT_TRUE(View.SimpleElements.IsSealed());
					EXPECT_EQ(View.ViewStateId, Index == 0 ? ViewStateId : RightState);
					const uint32 X = 17u * uint32(Index);
					EXPECT_EQ(View.UnconstrainedViewRect, (FSceneViewRect{X, 0, 17, 17}));
					const bool bConstrained = View.AspectRatioConstraint == 0.5f;
					EXPECT_EQ(View.ViewRect, (bConstrained ? FSceneViewRect{X + 4, 0, 9, 17} : FSceneViewRect{X, 0, 17, 17}));
					Views[Index].Handle = Preparations[Index];
				}
			};
			size_t Completions = 0;
			FByteBuffer SplitPixels;
			FTextureRHIRef SplitTarget;
			size_t ExpectedStatistics = 2;
			FViewFamilyOutput Output;
			Output.AcquireOutput = [&](FRHICommandListImmediate& Commands) {
				++GRenderFrameCounterRenderThread;
				Commands.GetExecutor().SubmitBeginFrame();
				if (SplitTarget) return SplitTarget;
				SplitTarget = GDynamicRHI->RHICreateTexture(Commands, FRHITextureCreateDesc::Create2D(
					"SplitScreenValidation", 34, 17, EPixelFormat::SRGBA8_UNORM)
					.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource | ETextureCreateFlags::CPUReadback));
				return SplitTarget;
			};
			for (const uint32 Count : {4u, 5u})
			{
				FSceneViewFamily Batched;
				Batched.Scene = Family.Scene;
				Batched.Options = Family.Options;
				Batched.bCaptureGraph = true;
				for (uint32 Index = 0; Index < Count; ++Index)
				{
					FSceneViewInitOptions View(Batched);
					const uint32 Start = Index * 34 / Count;
					View.UnconstrainedViewRect = {Start, 0, (Index + 1) * 34 / Count - Start, 17};
					View.Settings.Mode.RenderMode = ERenderMode::Unlit;
					View.Settings.PostProcess.bEnableBloom = true;
					View.ViewMatrix = MakePrincipalAxisViewMatrix(Directions[Index], {});
					AddSceneView(std::move(View));
				}
				Output.FinishOutput = [Count](FRHICommandListImmediate& Commands, FRHITexture*, FSceneViewFamilyResult Outcome) {
					Commands.GetExecutor().SubmitEndFrame();
					EXPECT_EQ(Outcome.Result, ERenderViewResult::Success);
					ASSERT_TRUE(Outcome.GraphCapture);
					EXPECT_EQ(std::ranges::count_if(Outcome.GraphCapture->Passes, [](const auto& Pass) {
						return Pass.Name.ends_with("/ViewFamily.CheckSceneColor");
					}), 0);
					const auto& Capture = *Outcome.GraphCapture;
					for (uint32 Index = 0; Index < Count; ++Index)
					{
						const auto Scope = std::format("View[{}]/", Index);
						for (const auto Stage : {"Scene.PostProcess", "Scene.Bloom.Extract"})
						{
							const auto Pass = std::ranges::find(Capture.Passes, Scope + Stage, &FRDGPassCapture::Name);
							ASSERT_NE(Pass, Capture.Passes.end());
							EXPECT_TRUE(std::ranges::any_of(Capture.Parameters, [&](const FRDGParameterCapture& P) {
								return P.PassDeclarationIndex == Pass->DeclarationIndex && P.bPresent
									&& P.Kind == ERDGParameterMemberKind::TextureSRV
									&& P.ShaderBindingName == (std::string_view(Stage) == "Scene.PostProcess" ? "SceneColor" : "BloomSource");
							}));
						}
					}
				};
				Renderer.BeginRenderingViewFamily(std::move(Batched), Output);
				FlushRenderingCommands();
			}
			Output.FinishOutput = [&](FRHICommandListImmediate& Commands, FRHITexture* Target, FSceneViewFamilyResult Outcome) {
				++Completions;
				EXPECT_EQ(Outcome.Result, ERenderViewResult::Success);
				EXPECT_EQ(Outcome.PerViewStatistics.size(), ExpectedStatistics);
				for (const auto& Stats : Outcome.PerViewStatistics) EXPECT_GT(Stats.Summary.DrawCalls, 0u);
				if (Outcome.GraphCapture)
				{
					const auto& Capture = *Outcome.GraphCapture;
					auto ExpectUse = [&](std::string_view PassName, std::string_view TextureName, ERHIAccess Access, std::optional<bool> Discard = {}) {
						const auto Pass = std::ranges::find(Capture.Passes, PassName, &FRDGPassCapture::Name);
						const auto Texture = std::ranges::find(Capture.Resources, TextureName, &FRDGResourceCapture::Name);
						ASSERT_NE(Pass, Capture.Passes.end()) << PassName;
						ASSERT_NE(Texture, Capture.Resources.end()) << TextureName;
						EXPECT_EQ(Texture->TextureExtent, FIntPoint(34, 17));
						EXPECT_TRUE(std::ranges::any_of(Capture.Parameters, [&](const FRDGParameterCapture& Use) {
							return Use.PassDeclarationIndex == Pass->DeclarationIndex && Use.ResourceId == Texture->ResourceId && Use.Access == Access
								&& (!Discard || Use.bDiscard == *Discard);
						})) << PassName << " / " << TextureName;
					};
					if (std::ranges::all_of(Family.GetViews(), [](const auto& Entry) { return Entry.Settings.Mode.RenderMode == ERenderMode::Lit; }))
					{
						// Capture.Passes lists the live passes in compiled execution order.
						auto Next = Capture.Passes.begin();
						for (const auto Stage : {"Scene.GBuffer", "Scene.ProductionDeferred", "Scene.PostProcess"})
							for (size_t Index = 0; Index < Family.GetViews().size(); ++Index)
							{
								const auto Name = std::format("View[{}]/{}", Index, Stage);
								Next = std::ranges::find(Next, Capture.Passes.end(), Name, &FRDGPassCapture::Name);
								EXPECT_NE(Next, Capture.Passes.end()) << "Missing or out-of-order pass: " << Name;
								if (Next != Capture.Passes.end()) ++Next;
							}
					}
					bool bFirstDeferredView = true;
					for (size_t Index = 0; Index < 2; ++Index)
					{
						const auto Scope = std::format("View[{}]/", Index);
						const auto GeometryPass = Scope + (Family.GetViews()[Index].Settings.Mode.RenderMode == ERenderMode::Lit ? "Scene.GBuffer" : "Scene.Forward");
						if (Family.GetViews()[Index].Settings.Mode.RenderMode == ERenderMode::Lit)
						{
							const auto LightingPass = Scope + "Scene.ProductionDeferred";
							for (const auto Name : {"Scene.GBuffer.Material", "Scene.GBuffer.Normals", "Scene.GBuffer.Surface"})
							{
								ExpectUse(GeometryPass, Name, ERHIAccess::ColorAttachmentReadWrite, bFirstDeferredView);
								ExpectUse(LightingPass, Name, ERHIAccess::GraphicsShaderRead);
							}
							ExpectUse(LightingPass, "Scene.Color", ERHIAccess::ColorAttachmentReadWrite);
							bFirstDeferredView = false;
						}
						ExpectUse(GeometryPass, "Scene.Color", ERHIAccess::ColorAttachmentReadWrite);
						ExpectUse(GeometryPass, "Scene.Depth", ERHIAccess::DepthStencilReadWrite);
						ExpectUse(Scope + "Scene.PostProcess", "Scene.Color", ERHIAccess::GraphicsShaderRead);
						ExpectUse(Scope + "Scene.PostProcess", "Scene.Output", ERHIAccess::ColorAttachmentReadWrite, Index == 0);
					}
					EXPECT_TRUE(std::ranges::none_of(Capture.Passes, [](const auto& P) { return P.Name.ends_with("EditorAssistance.CopyDepth"); }));
					if (Family.GetViews()[1].EditorGrid.bVisible)
					{
						ExpectUse("View[1]/Scene.EditorAssistance", "Scene.Depth", ERHIAccess::DepthStencilRead, false);
						ExpectUse("View[1]/Scene.EditorAssistance", "Scene.Output", ERHIAccess::ColorAttachmentReadWrite, false);
						const auto Overlay = std::ranges::find(Capture.Passes, "View[1]/Scene.EditorAssistance", &FRDGPassCapture::Name);
						const auto Output = std::ranges::find(Capture.Passes, "View[1]/Scene.PostProcess", &FRDGPassCapture::Name);
						ASSERT_NE(Overlay, Capture.Passes.end());
						EXPECT_TRUE(Overlay->bRaster);
						ASSERT_NE(Output, Capture.Passes.end());
						EXPECT_LT(Output, Overlay);
						const auto& Decisions = Capture.CullingDecisions;
						auto ExpectOutputRoot = [&](std::string_view Name) {
							const auto Decision = std::ranges::find(Decisions, Name, &FRDGCullingDecision::Name);
							ASSERT_NE(Decision, Decisions.end()) << Name;
							EXPECT_FALSE(Decision->bCulled) << Name;
							EXPECT_EQ(Decision->Reason, "external write") << Name;
						};
						ExpectOutputRoot("View[0]/Scene.PostProcess");
						ExpectOutputRoot("View[1]/Scene.PostProcess");
						ExpectOutputRoot("View[1]/Scene.EditorAssistance");
						EXPECT_FALSE(std::ranges::any_of(Capture.Resources, [](const auto& Resource) {
							return Resource.Name.ends_with("Scene.PostProcessValue");
						}));
					}
				}
				else ADD_FAILURE() << "Expected one shared family graph capture";
				if (Outcome.Result == ERenderViewResult::Success)
					EXPECT_TRUE(GDynamicRHI->RHIReadTexture2D(Commands, Target, 0, 0, SplitPixels));
				Commands.GetExecutor().SubmitEndFrame();
			};
			Renderer.BeginRenderingViewFamily(Family, Output);
			FlushRenderingCommands();
			EXPECT_EQ(Completions, 1u);
			ASSERT_EQ(SplitPixels.size(), 34u * 17u * 4u);
			ASSERT_NE(Result->PrincipalAxes[0], Result->PrincipalAxes[1]);
			for (size_t Row = 0; Row < 17; ++Row)
				for (size_t Eye = 0; Eye < 2; ++Eye)
					EXPECT_TRUE(std::ranges::equal(std::span(SplitPixels).subspan((Row * 34 + Eye * 17) * 4, 17 * 4),
						std::span(Result->PrincipalAxes[Eye]).subspan(Row * 17 * 4, 17 * 4))) << Row << ", " << Eye;

			// A depth-tested overlay in the right rectangle must match its standalone render.
			auto GridView = MakePerspectiveCamera({-1.0, 0.0, -0.5}, {-5.0, -5.0, 3.0});
			GridView.UnconstrainedViewRect = {17, 0, 17, 17};
			GridView.ViewState = OtherState.GetId();
			GridView.Settings.Mode.RenderMode = ERenderMode::Unlit;

			FByteBuffer Plain, WithGrid;
			ASSERT_TRUE(Render(GridView, Plain));
			GridView.EditorGrid.bVisible = true;
			ASSERT_TRUE(Render(GridView, WithGrid));
			EXPECT_NE(WithGrid, Plain);
			// A single partial view also uses a shared-sized output. Compare both halves
			// with the grid disabled and enabled to catch an attachment clear or spill.
			FByteBuffer PartialPlain;
			for (const bool bGrid : {false, true})
			{
				auto PartialView = GridView;
				PartialView.EditorGrid.bVisible = bGrid;
				FSceneViewFamily Partial(&Scene, PartialView, Family.Options);
				Partial.bCaptureGraph = true;
				auto PartialOutput = Output;
				PartialOutput.FinishOutput = [&](FRHICommandListImmediate& Commands, FRHITexture* Target, FSceneViewFamilyResult Outcome) {
					EXPECT_EQ(Outcome.Result, ERenderViewResult::Success);
					FByteBuffer Pixels;
					const bool bRead = GDynamicRHI->RHIReadTexture2D(Commands, Target, 0, 0, Pixels);
					Commands.GetExecutor().SubmitEndFrame();
					ASSERT_TRUE(bRead);
					ASSERT_EQ(Pixels.size(), 34u * 17u * 4u);
					const auto& Reference = bGrid ? WithGrid : Plain;
					for (size_t Row = 0; Row < 17; ++Row)
					{
						EXPECT_TRUE(std::ranges::equal(std::span(Pixels).subspan((Row * 34 + 17) * 4, 17 * 4),
							std::span(Reference).subspan(Row * 17 * 4, 17 * 4)));
						if (bGrid)
							EXPECT_TRUE(std::ranges::equal(std::span(Pixels).subspan(Row * 34 * 4, 17 * 4),
								std::span(PartialPlain).subspan(Row * 34 * 4, 17 * 4)));
					}
					if (!bGrid) PartialPlain = std::move(Pixels);
					else
					{
						ASSERT_TRUE(Outcome.GraphCapture);
						const auto& Capture = *Outcome.GraphCapture;
						const auto Texture = std::ranges::find(Capture.Resources, "Scene.Output", &FRDGResourceCapture::Name);
						ASSERT_NE(Texture, Capture.Resources.end());
						EXPECT_EQ(std::ranges::count_if(Capture.Transitions, [&](const auto& Transition) {
							return Transition.ResourceId == Texture->ResourceId && Transition.bFinal
								&& Transition.Before == ERHIAccess::ColorAttachmentReadWrite
								&& Transition.After == ERHIAccess::GraphicsShaderRead;
						}), 1);
					}
				};
				Renderer.BeginRenderingViewFamily(std::move(Partial), std::move(PartialOutput));
				FlushRenderingCommands();
				ASSERT_EQ(PartialPlain.size(), 34u * 17u * 4u);
			}
			Family.StatisticsScope = EViewStatisticsScope::PrimaryView;
			ExpectedStatistics = 1;
			Family.GetViews()[1] = FSceneView(GridView);
			Renderer.BeginRenderingViewFamily(Family, Output);
			FlushRenderingCommands();
			EXPECT_EQ(Completions, 2u);
			ASSERT_EQ(SplitPixels.size(), 34u * 17u * 4u);
			for (size_t Row = 0; Row < 17; ++Row)
			{
				EXPECT_TRUE(std::ranges::equal(std::span(SplitPixels).subspan(Row * 34 * 4, 17 * 4),
					std::span(Result->PrincipalAxes[0]).subspan(Row * 17 * 4, 17 * 4)));
				EXPECT_TRUE(std::ranges::equal(std::span(SplitPixels).subspan((Row * 34 + 17) * 4, 17 * 4),
					std::span(WithGrid).subspan(Row * 17 * 4, 17 * 4)));
			}

			{
				auto MixedFamily = Family;
				MixedFamily.GetViews()[1].Settings.Mode.RenderMode = ERenderMode::Lit;
				MixedFamily.GetViewPreparations = [](std::span<FViewPreparationRequest>) {
					ADD_FAILURE() << "A mixed-route family reached view preparation";
				};
				EnqueueRenderCommand("RejectMixedSceneColorRoutes", [&](FRHICommandListImmediate& Commands) {
					FSkyValidationFrame Frame(Commands);
					const auto DrawsBefore = Commands.GetNumRecordedDrawCommands();
					const auto Outcome = Renderer.RenderViewFamily_RenderThread(Commands, MixedFamily, SplitTarget);
					EXPECT_EQ(Outcome.Result, ERenderViewResult::InvalidOutput);
					EXPECT_FALSE(Outcome.GraphCapture);
					const auto Preparation = FRenderResourcePreparation::Create();
					EXPECT_EQ(Renderer.PrepareViewFamilyResources(Commands, MixedFamily, SplitTarget, Preparation).State,
						ERenderResourcePreparationState::Failed);
					EXPECT_EQ(Commands.GetNumRecordedDrawCommands(), DrawsBefore);
				});
				FlushRenderingCommands();
			}

			// The constrained right view has its own clear values and depth convention.
			GridView.EditorGrid.bVisible = false;
			GridView.AspectRatioConstraint = 0.5f;
			GridView.ClearColor = {0.0625f, 0.25f, 0.5f, 1.f};
			GridView.DepthConvention = ESceneDepthConvention::ReversedZ;
			ASSERT_TRUE(SceneViewProjection::BuildPerspectiveProjection(90.0, 0.5, GridView.NearClipDistance,
				GridView.FarClipDistance, GridView.DepthConvention, GridView.ProjectionMatrix));

			FByteBuffer Constrained;
			ASSERT_TRUE(Render(GridView, Constrained));
			Family.StatisticsScope = EViewStatisticsScope::None;
			ExpectedStatistics = 0;
			Family.GetViews()[1] = FSceneView(GridView);
			Renderer.BeginRenderingViewFamily(Family, Output);
			FlushRenderingCommands();
			ASSERT_EQ(Completions, 3u);
			ASSERT_EQ(SplitPixels.size(), 34u * 17u * 4u);
			for (size_t Row = 0; Row < 17; ++Row)
			{
				EXPECT_TRUE(std::ranges::equal(std::span(SplitPixels).subspan(Row * 34 * 4, 17 * 4),
					std::span(Result->PrincipalAxes[0]).subspan(Row * 17 * 4, 17 * 4)));
				EXPECT_TRUE(std::ranges::equal(std::span(SplitPixels).subspan((Row * 34 + 17) * 4, 17 * 4),
					std::span(Constrained).subspan(Row * 17 * 4, 17 * 4)));
			}

			{
				auto WarmupFamily = Family;
				for (auto& View : WarmupFamily.GetViews())
					View.Settings.Mode.RenderMode = ERenderMode::Lit;
				// The first view's AO retry must survive preparation of the other view.
				WarmupFamily.GetViews()[0].Settings.AmbientOcclusion.bEnabled = true;
				WarmupFamily.GetViews()[1].Settings.AmbientOcclusion.bEnabled = false;
				WarmupFamily.GetViewPreparations = [](std::span<FViewPreparationRequest>) {
					ADD_FAILURE() << "Family warmup requested a per-draw preparation handle";
				};
				const auto Preparation = FRenderResourcePreparation::Create();
				EnqueueRenderCommand("WarmupSplitViews", [&](FRHICommandListImmediate& Commands) {
					FSkyValidationFrame Frame(Commands);
					FScopedRendererQualificationPolicy PendingAO({.Faults = {.PendingFeature = EScenePreparationPending::AmbientOcclusion}});
					// With no sky light, servicing the scene consumes this pending update without drawing.
					Scene.SkyLighting->bUpdatePending = true;
					const auto DrawsBefore = Commands.GetNumRecordedDrawCommands();
					const auto Progress = Renderer.PrepareViewFamilyResources(Commands, WarmupFamily, SplitTarget, Preparation);
					EXPECT_EQ(Progress.State, ERenderResourcePreparationState::Pending);
					EXPECT_TRUE(Preparation.NeedsPreparation());
					EXPECT_EQ(Commands.GetNumRecordedDrawCommands(), DrawsBefore);
					EXPECT_TRUE(Scene.SkyLighting->bUpdatePending);
				});
				FlushRenderingCommands();
			}

			// Both cameras see the same opaque triangle at different positions in their rectangles.
			const FPrimitiveComponentId SplitTriangle(4);
			FSceneInterfaceTestAccess::AddPrimitiveProxy(Scene, SplitTriangle, OcclusionComponent->CreateSceneProxy(),
				glm::rotate(glm::translate(FMatrix(1.0), FVector3(0, 0, 1.5)), glm::pi<double>(), FVectorConstants::Right));
			FDirectionalLightSceneData Sun;
			Sun.Direction = {0, 0, -1};
			Sun.Intensity = 1;
			Sun.bCastShadows = false;
			auto* SplitLight = PublishLightForTest<FDirectionalLightSceneProxy>(Scene, FLightComponentId(4), Sun);
			ASSERT_NE(SplitLight, nullptr);
			std::array<FByteBuffer, 2> References;
			std::array<FSceneViewInitOptions, 2> Cameras;
			for (size_t Eye = 0; Eye < 2; ++Eye)
			{
				const auto State = Family.GetViews()[Eye].ViewStateId;
				auto& Camera = Cameras[Eye];
				Camera = MakePerspectiveCamera(Directions[4], FVector3(Eye * 0.25, 0, 0));
				Camera.UnconstrainedViewRect = {17u * uint32(Eye), 0, 17, 17};

				Camera.ViewState = State;
				Camera.Settings.PostProcess.bEnableBloom = true;
				Camera.Settings.Mode.RenderMode = ERenderMode::Lit;
				Family.GetViews()[Eye] = FSceneView(Camera);
				FSceneViewStatistics Stats;
				ASSERT_TRUE(RenderWithOptions(Camera, References[Eye], Family.Options, ERenderMode::Lit, &Stats));
				EXPECT_GT(Stats.StaticMesh.DrawCalls, 0u);
			}
			EnqueueRenderCommand("CheckSkyUpdateAfterDraw", [&](FRHICommandListImmediate&) {
				EXPECT_FALSE(Scene.SkyLighting->bUpdatePending);
			});
			FlushRenderingCommands();
			EXPECT_NE(References[0], References[1]);
			auto Probe = std::make_unique<FCollectionProbe>();
			auto* CollectionProbe = Probe.get();
			const FPrimitiveComponentId ProbeId(5);
			FSceneInterfaceTestAccess::AddPrimitiveProxy(Scene, ProbeId, std::move(Probe), FMatrix(1));
			for (auto& Preparation : Preparations) Preparation = FRenderResourcePreparation::Create();
			const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
			size_t ExpectedCompletions = Completions;
			size_t ExpectedCollections = 0;
			const auto GetPreparation = Family.GetViewPreparations;
			bool bWithholdLeftTriangle = true;
			std::optional<FScopedRendererQualificationPolicy> PendingLeft;
			size_t HandleCollections = 0;
			CollectionProbe->OnCollect = [&] { PendingLeft.reset(); };
			Family.GetViewPreparations = [&](std::span<FViewPreparationRequest> Views) {
				++HandleCollections;
				EXPECT_EQ(CollectionProbe->Collections, ExpectedCollections);
				if (bWithholdLeftTriangle)
					PendingLeft.emplace(FRendererQualificationPolicy{.Faults = {.PendingMesh = FPendingMesh{SplitTriangle.Value}}});
				GetPreparation(Views);
			};
			do
			{
				Renderer.BeginRenderingViewFamily(Family, Output);
				FlushRenderingCommands();
				ASSERT_EQ(Completions, ++ExpectedCompletions);
				ExpectedCollections += Family.GetViews().size();
				EXPECT_EQ(HandleCollections * Family.GetViews().size(), ExpectedCollections);
				EXPECT_EQ(CollectionProbe->Collections, ExpectedCollections);
				if (bWithholdLeftTriangle)
				{
					EXPECT_TRUE(Preparations[0].NeedsPreparation());
					EXPECT_FALSE(Preparations[1].NeedsPreparation());
					ASSERT_EQ(SplitPixels.size(), 34u * 17u * 4u);
					bool bLeftChanged = false;
					for (size_t Row = 0; Row < 17; ++Row)
					{
						bLeftChanged |= !std::ranges::equal(std::span(SplitPixels).subspan(Row * 34 * 4, 17 * 4),
							std::span(References[0]).subspan(Row * 17 * 4, 17 * 4));
						EXPECT_TRUE(std::ranges::equal(std::span(SplitPixels).subspan((Row * 34 + 17) * 4, 17 * 4),
							std::span(References[1]).subspan(Row * 17 * 4, 17 * 4)));
					}
					EXPECT_TRUE(bLeftChanged);
					bWithholdLeftTriangle = false;
				}
			} while (std::ranges::any_of(Preparations, [](const auto& Handle) {
				return Handle.GetProgress().State == ERenderResourcePreparationState::Pending;
			}) && std::chrono::steady_clock::now() < Deadline);
			for (const auto& Handle : Preparations)
			{
				const auto Progress = Handle.GetProgress();
				ASSERT_EQ(Progress.State, ERenderResourcePreparationState::Ready);
				EXPECT_GT(Progress.PipelineRequests, 0u);
			}
			ASSERT_EQ(SplitPixels.size(), 34u * 17u * 4u);
			for (size_t Row = 0; Row < 17; ++Row)
				for (size_t Eye = 0; Eye < 2; ++Eye)
					EXPECT_TRUE(std::ranges::equal(std::span(SplitPixels).subspan((Row * 34 + Eye * 17) * 4, 17 * 4),
						std::span(References[Eye]).subspan(Row * 17 * 4, 17 * 4))) << Row << ", " << Eye;
			CollectionProbe->OnCollect = {};
			ASSERT_TRUE(FSceneInterfaceTestAccess::TryRemoveLightProxy(Scene, SplitLight));
			EXPECT_TRUE(FFileHelper::SaveArrayToFile(SplitPixels, Testing::GetTestWorkDirectory() / "hybrid-bloom.rgba"));
			FByteBuffer WithoutLight;
			ASSERT_TRUE(RenderWithOptions(Cameras[1], WithoutLight, Family.Options, ERenderMode::Lit));
			EXPECT_NE(WithoutLight, References[1]);
			FSceneInterfaceTestAccess::RemovePrimitiveProxy(Scene, SplitTriangle);
			FByteBuffer HealthyLeft;
			Cameras[0].EditorGrid.bVisible = true;
			ASSERT_TRUE(RenderWithOptions(Cameras[0], HealthyLeft, Family.Options, ERenderMode::Lit));
			ASSERT_NE(HealthyLeft, References[0]);
			std::optional<FScopedRendererQualificationPolicy> InjectedFailure;
			Family.GetViewPreparations = {};
			Family.StatisticsScope = EViewStatisticsScope::AllViews;
			CollectionProbe->OnCollect = [&] {
				// The first view already snapshotted its policy. Fail the second view.
				if (!InjectedFailure)
					InjectedFailure.emplace(FRendererQualificationPolicy{.Faults = {.RasterFailure = ESceneRasterFailure::ProductionDeferred}});
			};
			Family.GetViews()[0].EditorGrid.bVisible = true;
			Output.FinishOutput = [&](FRHICommandListImmediate& Commands, FRHITexture* Target, FSceneViewFamilyResult Outcome) {
				++Completions;
				EXPECT_EQ(Outcome.Result, ERenderViewResult::Success);
				ASSERT_EQ(Outcome.PerViewStatistics.size(), 2u);
				EXPECT_GT(Outcome.PerViewStatistics[0].Summary.DrawCalls, 0u);
				EXPECT_EQ(Outcome.PerViewStatistics[1].Summary.DrawCalls, 0u);
				if (Outcome.GraphCapture)
				{
					const auto& Graph = *Outcome.GraphCapture;
					const auto& Passes = Graph.Passes;
					const auto Extract = std::ranges::find(Passes, "View[0]/Scene.Bloom.Extract", &FRDGPassCapture::Name);
					ASSERT_NE(Extract, Passes.end());
					EXPECT_TRUE(std::ranges::any_of(Graph.Parameters, [&](const FRDGParameterCapture& Parameter) {
						return Parameter.PassDeclarationIndex == Extract->DeclarationIndex && Parameter.bPresent
							&& Parameter.Kind == ERDGParameterMemberKind::TextureSRV && Parameter.ShaderBindingName == "BloomSource";
					}));
					EXPECT_FALSE(std::ranges::any_of(Passes, [](const auto& Pass) {
						return Pass.Name.starts_with("View[1]/Scene.Bloom.");
					}));
					EXPECT_EQ(std::ranges::count(Passes, "View[0]/Scene.ProductionDeferred", &FRDGPassCapture::Name), 1);
					EXPECT_EQ(std::ranges::count(Passes, "View[1]/Scene.PostProcess", &FRDGPassCapture::Name), 0);
					EXPECT_EQ(std::ranges::count(Passes, "View[1]/Scene.ProductionDeferred", &FRDGPassCapture::Name), 0);
				}
				EXPECT_TRUE(Outcome.GraphCapture);
				InjectedFailure.reset();
				FByteBuffer AfterFailure;
				EXPECT_TRUE(GDynamicRHI->RHIReadTexture2D(Commands, Target, 0, 0, AfterFailure));
				ASSERT_EQ(AfterFailure.size(), SplitPixels.size());
				for (size_t Row = 0; Row < 17; ++Row)
					EXPECT_TRUE(std::ranges::equal(std::span(AfterFailure).subspan(Row * 34 * 4, 17 * 4),
						std::span(HealthyLeft).subspan(Row * 17 * 4, 17 * 4))) << Row;
				Commands.GetExecutor().SubmitEndFrame();
				SplitTarget = {};
			};
			Renderer.BeginRenderingViewFamily(std::move(Family), std::move(Output));
			FlushRenderingCommands();
			FSceneInterfaceTestAccess::RemovePrimitiveProxy(Scene, ProbeId);
			EXPECT_EQ(Completions, ExpectedCompletions + 1);
		}
		Durin::FSceneViewInitOptions StatefulView =
			MakePrincipalAxisView(Directions[0], {}, 17, 17);
		StatefulView.ViewState = ViewStateId;
		if (!Render(StatefulView, Result->StatefulNoConsumer)) return;
		Durin::FSceneViewInitOptions StaleStateView =
			MakePrincipalAxisView(Directions[0], {}, 17, 17);
		StaleStateView.ViewState = StaleViewStateId;
		if (!Render(StaleStateView, Result->StaleStateNoConsumer)) return;
		constexpr double EdgeOffset = 0.02;
		if (!Render(MakePrincipalAxisView({-1.0, EdgeOffset, 0.0}, {}, 17, 17), Result->LongitudeSeam[0])) return;
		if (!Render(MakePrincipalAxisView({-1.0, -EdgeOffset, 0.0}, {}, 17, 17), Result->LongitudeSeam[1])) return;
		if (!Render(MakePrincipalAxisView({1.0, 1.0 - EdgeOffset, 0.0}, {}, 17, 17), Result->FaceBoundary[0])) return;
		if (!Render(MakePrincipalAxisView({1.0 - EdgeOffset, 1.0, 0.0}, {}, 17, 17), Result->FaceBoundary[1])) return;
		if (!Render(MakePrincipalAxisView(Directions[0], {1.e9 + 19.0, -1.e9 - 7.0, 4.0}, 17, 17), Result->Translated)) return;
		auto Perspective = MakePerspectiveCamera(Directions[0], {});
		if (!Render(Perspective, Result->Perspective)) return;

		Durin::FViewEnvironmentOverride RotatedSky;
		RotatedSky.TextureReference = CubeReference;
		RotatedSky.Rotation = glm::angleAxis(glm::half_pi<double>(), Durin::FVectorConstants::Up);
		Environment = RotatedSky;
		if (!Render(MakePrincipalAxisView(Directions[0], {}, 17, 17), Result->EnvironmentRotated)) return;

		RotatedSky.TextureReference = HdrCubeReference;
		RotatedSky.Tint = HdrTint;
		RotatedSky.Intensity = HdrIntensity;
		RotatedSky.Rotation = glm::identity<Durin::FQuat>();
		Environment = RotatedSky;
		Durin::FSceneViewRenderOptions OverrideOptions;
		auto OverrideMaterial = Durin::FCubeSkyCaptureMaterial::Create({.TextureReference = CubeReference});
		ASSERT_TRUE(OverrideMaterial) << OverrideMaterial.error();
		OverrideOptions.Environment = (*OverrideMaterial)->GetEnvironment();
		if (!RenderWithOptions(
				MakePrincipalAxisView(Directions[0], {}, 17, 17),
				Result->ExplicitOverride,
				OverrideOptions
			)) return;
		Durin::EnqueueRenderCommand("ValidateRejectedSkyViews", [&](Durin::FRHICommandListImmediate& CommandList) {
			FSkyValidationFrame Frame(CommandList);
			Durin::FSceneViewFamily InvalidFamily(&Scene, MakePrincipalAxisView(Directions[0], {}, 17, 17));
			InvalidFamily.StatisticsScope = Durin::EViewStatisticsScope::PrimaryView;
			const auto Invalid = Renderer.RenderViewFamily_RenderThread(CommandList, InvalidFamily, nullptr);
			Result->InvalidOutputResult = Invalid.Result;
			EXPECT_TRUE(Invalid.PerViewStatistics.empty());
			Durin::FSceneViewRenderOptions MissingEnvironment;
			MissingEnvironment.Environment = std::make_shared<Durin::FCubeSkyViewEnvironment>();
			Result->MissingEnvironmentResult = Renderer.RenderViewFamily_RenderThread(CommandList, Durin::FSceneViewFamily(&Scene, MakePrincipalAxisView(Directions[0], {}, 17, 17), MissingEnvironment), Color).Result;
		});
		Durin::FlushRenderingCommands();
		for (size_t FaceIndex = 0; FaceIndex < Directions.size(); ++FaceIndex)
		{
			if (!Render(MakePrincipalAxisView(Directions[FaceIndex], {}, 17, 17), Result->HdrPrincipalAxes[FaceIndex])) return;
		}

		auto HdrMaterial = Durin::FCubeSkyCaptureMaterial::Create(RotatedSky);
		ASSERT_TRUE(HdrMaterial) << HdrMaterial.error();
		const Durin::FSceneViewRenderOptions HdrOptions{.Environment = (*HdrMaterial)->GetEnvironment()};
		ASSERT_NE(HdrOptions.Environment->Material, OverrideOptions.Environment->Material);
		ASSERT_NE(Result->HdrPrincipalAxes[0], Result->ExplicitOverride);
		Durin::EnqueueRenderCommand("DrawIndependentCubeCaptures", [&](Durin::FRHICommandListImmediate& Commands) {
			FSkyValidationFrame Frame(Commands);
			auto View = MakePrincipalAxisView(Directions[0], {}, 17, 17);
			View.Settings.Mode.RenderMode = Durin::ERenderMode::Unlit;
			auto CheckCapture = [&](const Durin::FSceneViewRenderOptions& Options, const Durin::FByteBuffer& Expected) {
				ASSERT_EQ(Renderer.RenderViewFamily_RenderThread(Commands, Durin::FSceneViewFamily(&Scene, View, Options), Color).Result, Durin::ERenderViewResult::Success);
				Durin::FByteBuffer Pixels;
				ASSERT_TRUE(Durin::GDynamicRHI->RHIReadTexture2D(Commands, Color, 0, 0, Pixels));
				EXPECT_EQ(Pixels, Expected);
			};
			CheckCapture(HdrOptions, Result->HdrPrincipalAxes[0]);
			CheckCapture(OverrideOptions, Result->ExplicitOverride);
			auto Mismatched = std::make_shared<Durin::FCubeSkyViewEnvironment>(*HdrOptions.Environment);
			Mismatched->TextureReference = CubeReference;
			const Durin::FSceneViewRenderOptions MismatchedOptions{.Environment = Mismatched};
			EXPECT_NE(Renderer.RenderViewFamily_RenderThread(Commands, Durin::FSceneViewFamily(&Scene, View, MismatchedOptions), Color).Result,
				Durin::ERenderViewResult::Success);
		});
		Durin::FlushRenderingCommands();

		RotatedSky.TextureReference = CubeReference;
		RotatedSky.Tint = Durin::FVector3f(1.0f);
		RotatedSky.Intensity = 1.0f;
		Environment.reset();
		auto EmptyView = MakePrincipalAxisView(Directions[0], {}, 17, 17);
		EmptyView.ClearColor = Durin::FVector4f(0.0f);
		if (!Render(EmptyView, Result->Transparent)) return;
		if (Durin::Testing::IsTestWorkDirectoryKept() && Durin::ShouldSampleRHIGPUTiming())
		{
			using namespace Durin;
			// Time the same forward base pass with and without its per-view background.
			// The synchronous pixel readback occurs after the timed interval.
			static FGPUTimingQueryRHIRef Query;
			auto SceneColorSampling = RendererSamples::SceneColor.Observe(+[](const FGPUTimingQueryRHIRef& Value) { Query = Value; });
			std::string Samples = "round,empty_ns,cube_ns\n";
			for (int Round = -4; Round < 32; ++Round)
			{
				std::array<uint64, 2> Durations{};
				for (int Index = 0; Index < 2; ++Index)
				{
					const int WithSky = (Index + (Round & 1)) % 2;
					FByteBuffer Pixels;
					if (!RenderWithOptions(EmptyView, Pixels, WithSky ? OverrideOptions : FSceneViewRenderOptions{})) break;
					EnqueueRenderCommand("ReadSkyBaselineTiming", [&](FRHICommandListImmediate&) {
						if (Query)
						{
							const auto Timing = GDynamicRHI->RHIGetGPUTimingResult(Query);
							EXPECT_EQ(Timing.State, ERHIGPUTimingResultState::Ready);
							Durations[WithSky] = Timing.DurationNanoseconds;
						}
						else ADD_FAILURE() << "Missing base pass timestamp";
						Query = {};
					});
					FlushRenderingCommands();
				}
				if (!Result->bSucceeded) break;
				if (Round >= 0) Samples += std::format("{},{},{}\n", Round, Durations[0], Durations[1]);
			}
			SceneColorSampling.Stop();
			EXPECT_TRUE(FFileHelper::SaveArrayToFile(std::as_bytes(std::span(Samples)), CaptureDirectory / "draw.csv"));
		}
		Environment = RotatedSky;
		Durin::FSceneViewInitOptions LetterboxView = MakePrincipalAxisView(Directions[0], {}, 17, 17);
		LetterboxView.AspectRatioConstraint = 0.5f;
		if (!Render(LetterboxView, Result->Letterboxed)) return;
		LetterboxView.ViewState = ViewStateId;
		if (!Render(
				LetterboxView,
				Result->StatefulLetterboxedNoConsumer)) return;

		RotatedSky.Rotation = glm::identity<Durin::FQuat>();
		Environment = RotatedSky;
		const Durin::FSceneViewInitOptions HybridSkyView =
			MakePrincipalAxisView(Directions[4], {}, 17, 17);
		if (!RenderWithOptions(HybridSkyView, Result->ForwardLitSky, {}, Durin::ERenderMode::Lit)) return;
		Durin::FSceneViewInitOptions StatefulHybridSkyView = HybridSkyView;
		StatefulHybridSkyView.ViewState = ViewStateId;
		if (!RenderWithOptions(
				StatefulHybridSkyView, Result->StatefulLitNoConsumer,
				{}, Durin::ERenderMode::Lit)) return;
		Durin::FSceneViewRenderOptions HybridSkyOptions;
		const bool bRenderedHybridSky = RenderWithOptions(HybridSkyView, Result->HybridLitSky, HybridSkyOptions, Durin::ERenderMode::Lit, nullptr, &Result->HybridSkyGraph);
		if (!bRenderedHybridSky) return;
		// Exercise ordinary component geometry with an authored sky material.
		auto PrototypeDome = [&]() {
			using namespace Durin;
			FSoftObjectPath Path;
			ASSERT_TRUE(FSoftObjectPath::TryCreate("/Engine/Models/Sphere.Sphere", Path));
			auto* Sphere = LoadObject<DStaticMesh>(Path);
			ASSERT_NE(Sphere, nullptr);
			FAssetCompilingManager::Get().FinishCompilationForObject(*Sphere);
			auto* Material = NewObject<DMaterial>();
			FMaterialRootInputs Outputs;
			Outputs.Get(EMaterialProperty::MP_EmissiveColor).SetConstant({0.f, 4.f, 0.f});
			ASSERT_TRUE(Material->SetMaterialExpressions({}, Outputs));
			ASSERT_TRUE(Material->SetStaticProperties({.ShadingModel = EMaterialShadingModel::Unlit, .bTwoSided = true}));
			FAssetCompilingManager::Get().FinishCompilationForObject(*Material);
			ASSERT_TRUE(Material->GetMaterialCompileStatus().IsCurrent());
			auto SkyProperties = Material->GetStaticProperties();
			SkyProperties.bIsSky = true;
			ASSERT_TRUE(Material->SetStaticProperties(SkyProperties));
			auto* Triangle = NewObject<DStaticMeshComponent>();
			Triangle->SetStaticMesh(OcclusionMesh);
			Triangle->SetMaterial(Material);
			const FPrimitiveComponentId TriangleId(3);
			auto TriangleProxy = Triangle->CreateSceneProxy();
			ASSERT_TRUE(TriangleProxy);
			FSceneInterfaceTestAccess::AddPrimitiveProxy(Scene, TriangleId, std::move(TriangleProxy),
				glm::translate(FMatrix(1), FVector3(0, 0, 0.5)));
			for (const auto Mode : {ERenderMode::Unlit, ERenderMode::Lit})
			{
				FByteBuffer Pixels;
				FSceneViewStatistics Statistics;
				ASSERT_TRUE(RenderWithOptions(HybridSkyView, Pixels, {}, Mode, &Statistics));
				EXPECT_EQ(Statistics.StaticMesh.DrawCalls, 1u);
				EXPECT_GT(int(Pixels[(8 * 17 + 8) * 4 + 1]), 200);
				EXPECT_LT(int(Pixels[1]), 8);
			}
			FSceneInterfaceTestAccess::RemovePrimitiveProxy(Scene, TriangleId);
			FlushRenderingCommands();
			auto* Dome = NewObject<DStaticMeshComponent>();
			Dome->SetStaticMesh(Sphere);
			Dome->SetMaterial(Material);
			auto Proxy = Dome->CreateSceneProxy();
			ASSERT_TRUE(Proxy);
			const FPrimitiveComponentId Id(2);
			FSceneInterfaceTestAccess::AddPrimitiveProxy(Scene, Id, std::move(Proxy), glm::scale(FMatrix(1), FVector3(-4)));
			const bool Drawn = Render(Perspective, Result->MeshPrototype);
			FSceneInterfaceTestAccess::RemovePrimitiveProxy(Scene, Id);
			FlushRenderingCommands();
			Sphere->ReleaseResources();
			ASSERT_TRUE(Drawn);
			EXPECT_TRUE(FFileHelper::SaveArrayToFile(Result->MeshPrototype, CaptureDirectory / "mesh-interior.rgba8"));
			const auto Center = (8 * 17 + 8) * 4;
			EXPECT_GT(int(Result->MeshPrototype[Center + 1]), 200);
			EXPECT_LT(int(Result->MeshPrototype[Center]), 8);
			FSoftObjectPath MaterialPath;
			ASSERT_TRUE(FSoftObjectPath::TryCreate("/Engine/Materials/DefaultCubeSky.DefaultCubeSky", MaterialPath));
			auto* CubeParent = LoadObject<DMaterial>(MaterialPath);
			ASSERT_NE(CubeParent, nullptr);
			ASSERT_TRUE(CubeParent->GetStaticProperties().bIsSky);
			auto* CubeMaterial = NewObject<DMaterialInstanceConstant>();
			ASSERT_NE(CubeMaterial, nullptr);
			ASSERT_TRUE(CubeMaterial->SetParentEditorOnly(CubeParent));
			ASSERT_TRUE(CubeMaterial->SetTextureParameterValue("SkyTexture", HdrCubeResult.Asset));
			ASSERT_TRUE(CubeMaterial->SetVectorParameterValue("SkyTint", FVector3(HdrTint)));
			ASSERT_TRUE(CubeMaterial->SetScalarParameterValue("SkyIntensity", HdrIntensity));
			EXPECT_TRUE(CubeMaterial->GetStaticProperties().bIsSky);
			FAssetCompilingManager::Get().FinishCompilationForObject(*CubeMaterial);
			ASSERT_TRUE(CubeMaterial->GetMaterialCompileStatus().IsCurrent());
			ASSERT_TRUE(Dome->SetMaterial(CubeMaterial));
			auto MaterialProxy = Dome->CreateSceneProxy();
			ASSERT_TRUE(MaterialProxy);
			FSceneInterfaceTestAccess::AddPrimitiveProxy(Scene, Id, std::move(MaterialProxy), glm::scale(FMatrix(1), FVector3(-4)));
			// The editor uses a reversed-Z perspective view for the lit sky pass.
			auto EditorView = Perspective;
			EditorView.DepthConvention = ESceneDepthConvention::ReversedZ;
			ASSERT_TRUE(SceneViewProjection::BuildPerspectiveProjection(90.0, 1.0,
				EditorView.NearClipDistance, EditorView.FarClipDistance, EditorView.DepthConvention, EditorView.ProjectionMatrix));
			FByteBuffer MaterialPixels, EditorPixels;
			const bool MaterialDrawn = Render(Perspective, MaterialPixels)
				&& RenderWithOptions(EditorView, EditorPixels, {}, ERenderMode::Lit);
			FSceneInterfaceTestAccess::RemovePrimitiveProxy(Scene, Id);
			FlushRenderingCommands();
			Sphere->ReleaseResources();
			ASSERT_TRUE(MaterialDrawn);
			ExpectRgbNear(MaterialPixels, 17, 8, 8, HdrSourceColors[0], 12);
			ExpectRgbNear(EditorPixels, 17, 8, 8, HdrSourceColors[0], 12);
			auto* UVMaterial = NewObject<DMaterial>();
			auto* UV = NewObject<DMaterialExpressionTextureCoordinates>(UVMaterial, "DomeUV");
			auto* RGB = NewObject<DMaterialExpressionAppendVector>(UVMaterial, "UVColor");
			UV->Id = FGuid::NewGuid();
			UV->Channel.SetConstant({0.f});
			RGB->Id = FGuid::NewGuid();
			RGB->A = {UV};
			auto* Blue = NewObject<DMaterialExpressionScalarConstant>(UVMaterial, "Blue");
			Blue->Id = FGuid::NewGuid();
			RGB->B = {Blue};
			FMaterialRootInputs UVOutputs;
			UVOutputs.Get(EMaterialProperty::MP_EmissiveColor) = {RGB};
			const std::array<DMaterialExpression*, 3> UVExpressions{UV, Blue, RGB};
			ASSERT_TRUE(UVMaterial->SetMaterialExpressions(UVExpressions, UVOutputs));
			ASSERT_TRUE(UVMaterial->SetStaticProperties({.ShadingModel = EMaterialShadingModel::Unlit, .bTwoSided = true, .bIsSky = true}));
			FAssetCompilingManager::Get().FinishCompilationForObject(*UVMaterial);
			ASSERT_TRUE(UVMaterial->GetMaterialCompileStatus().IsCurrent());
			Dome->SetMaterial(UVMaterial);
			auto UVProxy = Dome->CreateSceneProxy();
			ASSERT_TRUE(UVProxy);
			FSceneInterfaceTestAccess::AddPrimitiveProxy(Scene, Id, std::move(UVProxy), glm::scale(FMatrix(1), FVector3(4)));
			FByteBuffer East, West;
			auto EastView = Perspective;
			auto WestView = Perspective;
			EastView.ViewMatrix = MakePrincipalAxisViewMatrix(Directions[2], {});
			WestView.ViewMatrix = MakePrincipalAxisViewMatrix(Directions[3], {});
			const bool DrewUV = Render(EastView, East) && Render(WestView, West);
			FSceneInterfaceTestAccess::RemovePrimitiveProxy(Scene, Id);
			FlushRenderingCommands();
			Sphere->ReleaseResources();
			ASSERT_TRUE(DrewUV);
			EXPECT_GT(std::abs(int(West[Center]) - int(East[Center])), 20);
			EXPECT_NEAR(int(East[Center + 1]), int(West[Center + 1]), 2);
		};
		Environment.reset();
		PrototypeDome();
		Environment = RotatedSky;
		Durin::FMatrix OccluderTransform = glm::translate(
			Durin::FMatrix(1.0), Durin::FVector3(0.0, 0.0, 0.5)
		);
		OccluderTransform = glm::rotate(
			OccluderTransform, glm::pi<double>(), Durin::FVectorConstants::Right
		);
		Durin::FSceneInterfaceTestAccess::ReplacePrimitiveProxy(Scene, Durin::FPrimitiveComponentId(1), std::move(*OcclusionProxy), OccluderTransform);
		Render(MakePrincipalAxisView(Directions[4], {}, 17, 17), Result->Occluded);
	};
	ValidateViews();
	Durin::EnqueueRenderCommand("ReleaseSkyValidationColor", [&Color](Durin::FRHICommandListImmediate&) { Color = {}; });
	Durin::FlushRenderingCommands();
	ViewStateOwner.Reset();
	Durin::FlushRenderingCommands();

	EXPECT_TRUE(Result->bSucceeded) << Result->Error;
	if (Result->bSucceeded)
	{
		EXPECT_EQ(
			Result->InvalidOutputResult,
			Durin::ERenderViewResult::InvalidOutput
		);
		EXPECT_EQ(
			Result->MissingEnvironmentResult,
			Durin::ERenderViewResult::RequiredEnvironmentUnavailable
		);
		EXPECT_TRUE(Result->bCapturedFirstViewStatistics);
		EXPECT_TRUE(Result->bTypedHistoryCandidateCommitted);
		EXPECT_TRUE(Result->bTypedHistoryAbortRetainedCommitted);
		EXPECT_TRUE(Result->bTypedHistoryResetReleased);
		EXPECT_EQ(Result->FirstViewStatistics.Visibility.VisiblePrimitives, 0u);
		EXPECT_EQ(Result->FirstViewStatistics.Summary.Triangles, 0u);
		EXPECT_GT(Result->FirstViewStatistics.Summary.DrawCalls, 0u);
		EXPECT_EQ(Result->ExplicitOverride, Result->PrincipalAxes[0]);
		EXPECT_EQ(Result->StatefulNoConsumer, Result->PrincipalAxes[0]);
		EXPECT_EQ(Result->StaleStateNoConsumer, Result->PrincipalAxes[0]);
		EXPECT_EQ(Result->StatefulLitNoConsumer, Result->ForwardLitSky);
		EXPECT_EQ(
			Result->StatefulLetterboxedNoConsumer,
			Result->Letterboxed);
		EXPECT_EQ(Result->HybridLitSky, Result->ForwardLitSky);
		ASSERT_TRUE(Result->HybridSkyGraph);
		const auto& Decisions = Result->HybridSkyGraph->CullingDecisions;
		const auto Deferred = std::ranges::find(Decisions, "Scene.ProductionDeferred", &Durin::FRDGCullingDecision::Name);
		ASSERT_NE(Deferred, Decisions.end()) << "Missing Scene.ProductionDeferred";
		EXPECT_FALSE(Deferred->bCulled) << Deferred->Reason;
		for (size_t FaceIndex = 0; FaceIndex < Durin::TextureCubeFaceCount; ++FaceIndex)
		{
			SCOPED_TRACE(std::format("principal face {}", FaceIndex));
			EXPECT_TRUE(Durin::FFileHelper::SaveArrayToFile(Result->PrincipalAxes[FaceIndex],
				CaptureDirectory / std::format("cube-{}.rgba8", FaceIndex)));
			EXPECT_TRUE(Durin::FFileHelper::SaveArrayToFile(Result->HdrPrincipalAxes[FaceIndex],
				CaptureDirectory / std::format("hdr-tinted-{}.rgba8", FaceIndex)));
			ExpectRgbNear(
				Result->PrincipalAxes[FaceIndex],
				17,
				8,
				8,
				SourceColors[FaceIndex],
				12
			);
			ExpectRgbNear(
				Result->HdrPrincipalAxes[FaceIndex],
				17,
				8,
				8,
				HdrSourceColors[FaceIndex],
				12
			);
		}
		ExpectRgbMatch(Result->LongitudeSeam[0], Result->LongitudeSeam[1], 17, 8, 8, 12);
		ExpectRgbMatch(Result->FaceBoundary[0], Result->FaceBoundary[1], 17, 8, 8, 16);
		ExpectRgbMatch(Result->Translated, Result->PrincipalAxes[0], 17, 8, 8);
		ExpectRgbMatch(Result->Perspective, Result->PrincipalAxes[0], 17, 8, 8);
		EXPECT_EQ(Result->Transparent, Durin::FByteBuffer(17 * 17 * 4));
		EXPECT_TRUE(Durin::FFileHelper::SaveArrayToFile(Result->Transparent, CaptureDirectory / "empty.rgba8"));
		EXPECT_TRUE(Durin::FFileHelper::SaveArrayToFile(Result->ExplicitOverride, CaptureDirectory / "override.rgba8"));
		EXPECT_TRUE(Durin::FFileHelper::SaveArrayToFile(Result->Translated, CaptureDirectory / "translated.rgba8"));
		EXPECT_TRUE(Durin::FFileHelper::SaveArrayToFile(Result->Perspective, CaptureDirectory / "perspective.rgba8"));
		EXPECT_EQ(FindClosestCenterRgb(Result->EnvironmentRotated, Result->PrincipalAxes, 17), 3u);
		ExpectRgbNear(Result->Letterboxed, 17, 1, 8, {0, 0, 0, 255}, 2);
		EXPECT_EQ(FindClosestCenterRgb(Result->Letterboxed, Result->PrincipalAxes, 17), 0u);
		ExpectRgbNear(Result->Occluded, 17, 8, 8, MapSrgbReferenceThroughDisplay({255, 0, 0, 255}), 8);
	}

	Durin::FSceneInterfaceTestAccess::ReleaseScene(SceneOwner);
	Durin::FlushRenderingCommands();
	Durin::MarkAsGarbage(OcclusionComponent);
	Durin::MarkAsGarbage(OcclusionMesh);
	Durin::MarkAsGarbage(OcclusionMaterial);
	Environment.reset();
	EXPECT_EQ(Durin::FindResidentPackage(ProceduralMaterialPath), nullptr);
	ValidateDynamicSkyLighting(Renderer, *HdrCubeResult.Asset, CaptureDirectory);
	Durin::FPackagePath CubePath;
	if (Durin::FPackagePath::TryCreate("/SkyBoxAssetTests/VulkanPanoramaLdr", CubePath))
	{
		EXPECT_TRUE(Durin::UnloadPackage(
			CubePath, Durin::EAssetPackageUnloadPolicy::DiscardUnsaved));
		const auto DeleteResult = Durin::Testing::RemoveAssetPackageForTests(CubePath);
		EXPECT_TRUE(DeleteResult) << (DeleteResult.error().ToString());
	}
	else
	{
		ADD_FAILURE() << "Failed to create the Vulkan cube cleanup path.";
	}
	Durin::FPackagePath HdrCubePath;
	if (Durin::FPackagePath::TryCreate("/SkyBoxAssetTests/VulkanPanoramaHdr", HdrCubePath))
	{
		EXPECT_TRUE(Durin::UnloadPackage(
			HdrCubePath, Durin::EAssetPackageUnloadPolicy::DiscardUnsaved));
		const auto DeleteResult = Durin::Testing::RemoveAssetPackageForTests(HdrCubePath);
		EXPECT_TRUE(DeleteResult) << (DeleteResult.error().ToString());
	}
	else
	{
		ADD_FAILURE() << "Failed to create the Vulkan HDR cube cleanup path.";
	}
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
	Durin::EnqueueRenderCommand("RetireSkyBoxValidationResource",
		[Reference = std::move(CubeReference),
		 HdrReference = std::move(HdrCubeReference)](
			Durin::FRHICommandListImmediate&
		) {}
	);
	Durin::FlushRenderingCommands();
	EXPECT_NE(Durin::FindResidentPackage(CubeMaterialPath), nullptr);
	EXPECT_EQ(Durin::FindResidentPackage(ProceduralMaterialPath), nullptr);
	Durin::ShutdownDefaultMaterialService();
	Durin::CollectGarbage(Durin::EObjectFlags::NoFlags);
	RendererLifecycle.Shutdown();
	Durin::FlushRenderingCommands();
}

TEST_F(FSkyBoxVulkanTests, PreservesSplitViewDepthOcclusionAcrossBufferGrowth)
{
	using namespace Durin;
	ASSERT_TRUE(FMountPaths::InitDefaultMountPoints());
	ASSERT_TRUE(RefreshAssetRegistry());
	FModuleManager::Get().LoadModuleChecked("AssetForgeBuiltins");
	FRendererModule Renderer;
	FModuleTestHarness Lifecycle("SplitViewOverlayRendererTest");
	Lifecycle.Start(Renderer);
	auto SceneOwner = Renderer.CreateScene();
	auto& Scene = static_cast<FScene&>(*SceneOwner);
	DStaticMesh* Mesh = nullptr;
	DMaterial* Material = nullptr;
	DStaticMeshComponent* Component = nullptr;

	const auto CheckPixels = [&] {
		ASSERT_TRUE(InitializeDefaultMaterialService());
		ASSERT_NO_FATAL_FAILURE(CreateOcclusionTriangle(Mesh, Material, Component));
		FSceneInterfaceTestAccess::AddPrimitiveProxy(Scene, FPrimitiveComponentId(1), Component->CreateSceneProxy(),
			glm::rotate(glm::translate(FMatrix(1.0), FVector3(0, 0, 1.5)), glm::pi<double>(), FVectorConstants::Right));
		FDirectionalLightSceneData Sun;
		Sun.Direction = {0, 0, -1};
		Sun.Intensity = 1;
		Sun.bCastShadows = false;
		ASSERT_NE(PublishLightForTest<FDirectionalLightSceneProxy>(Scene, FLightComponentId(1), Sun), nullptr);

		FTextureRHIRef ReferenceTarget, SplitTarget;
		EnqueueRenderCommand("CreateOverlayValidationTargets", [&](FRHICommandListImmediate& Commands) {
			FSkyValidationFrame Frame(Commands);
			auto MakeTarget = [&](const char* Name, uint32 Width) {
				return GDynamicRHI->RHICreateTexture(Commands, FRHITextureCreateDesc::Create2D(
					Name, Width, 17, EPixelFormat::SRGBA8_UNORM).SetFlags(ETextureCreateFlags::RenderTargetable |
						ETextureCreateFlags::ShaderResource | ETextureCreateFlags::CPUReadback));
			};
			ReferenceTarget = MakeTarget("OverlayReference", 17);
			SplitTarget = MakeTarget("SplitViewOverlay", 34);
		});
		FlushRenderingCommands();
		ASSERT_TRUE(ReferenceTarget && SplitTarget);
		auto RenderReference = [&](FSceneViewInitOptions View, FByteBuffer& Pixels) {
			View.UnconstrainedViewRect = {};
			bool bRead = false;
			const auto Result = RenderPreparedSkyView(Renderer, Scene, View, ReferenceTarget, {}, nullptr,
				[&](FRHICommandListImmediate& Commands) {
					bRead = GDynamicRHI->RHIReadTexture2D(Commands, ReferenceTarget, 0, 0, Pixels);
				});
			return Result == ERenderViewResult::Success && bRead;
		};
		FSceneViewFamily Family;
		Family.Scene = &Scene;
		std::array<FByteBuffer, 2> References;
		std::array<FSceneViewInitOptions, 2> Cameras;
		for (size_t Eye = 0; Eye < Cameras.size(); ++Eye)
		{
			auto& Camera = Cameras[Eye];
			Camera.ViewLocation = FVector3(Eye * 0.25, 0, 0);
			Camera.ViewMatrix = MakePrincipalAxisViewMatrix({0, 0, 1}, Camera.ViewLocation);
			Camera.ProjectionMatrix = glm::perspectiveLH_ZO(glm::half_pi<double>(), 1.0, 0.1, 1000.0);
			Camera.Settings.Mode.RenderMode = ERenderMode::Lit;
			Camera.UnconstrainedViewRect = {17u * uint32(Eye), 0, 17, 17};
			Camera.ViewFamily = &Family;
			AddSceneView(Camera);
			ASSERT_TRUE(RenderReference(Camera, References[Eye]));
		}
		ASSERT_NE(References[0], References[1]);
		FByteBuffer SplitPixels;
		FViewFamilyOutput Output;
		Output.AcquireOutput = [&](FRHICommandListImmediate& Commands) {
			++GRenderFrameCounterRenderThread;
			Commands.GetExecutor().SubmitBeginFrame();
			return SplitTarget;
		};
		Output.FinishOutput = [&](FRHICommandListImmediate& Commands, FRHITexture* Target, FSceneViewFamilyResult Outcome) {
			EXPECT_EQ(Outcome.Result, ERenderViewResult::Success);
			if (Outcome.Result == ERenderViewResult::Success)
				EXPECT_TRUE(GDynamicRHI->RHIReadTexture2D(Commands, Target, 0, 0, SplitPixels));
			Commands.GetExecutor().SubmitEndFrame();
		};
		// The first overlay ends a render pass covering the full shared depth attachment.
		// Both halves must still reject the part of the point behind the opaque triangle.
		std::array<FByteBuffer, 2> OverlayReferences;
		for (size_t Eye = 0; Eye < Cameras.size(); ++Eye)
		{
			FByteBuffer Foreground;
			for (const auto Group : {ESceneDepthPriorityGroup::Foreground, ESceneDepthPriorityGroup::World})
			{
				auto Camera = Cameras[Eye];
				FViewPrimitiveDrawInterface PDI(Camera);
				const double PointX = Eye == 0 ? -0.5 : 0.5;
				PDI.DrawPoint(Camera.ViewLocation + FVector3(PointX, 0, 3), {0, 1, 0, 1}, 15.f, Group);
				auto& Pixels = Group == ESceneDepthPriorityGroup::World ? OverlayReferences[Eye] : Foreground;
				ASSERT_TRUE(RenderReference(Camera, Pixels));
				if (Group == ESceneDepthPriorityGroup::World) Family.GetViews()[Eye] = FSceneView(Camera);
			}
			ASSERT_NE(OverlayReferences[Eye], References[Eye]) << Eye;
			ASSERT_NE(OverlayReferences[Eye], Foreground) << Eye;
		}
		Renderer.BeginRenderingViewFamily(Family, Output);
		FlushRenderingCommands();
		auto ExpectSplitMatches = [&](const std::array<FByteBuffer, 2>& Expected)
		{
			ASSERT_EQ(SplitPixels.size(), 34u * 17u * 4u);
			for (size_t Eye = 0; Eye < Expected.size(); ++Eye)
			{
				ASSERT_EQ(Expected[Eye].size(), 17u * 17u * 4u);
				for (size_t Row = 0; Row < 17; ++Row)
					EXPECT_TRUE(std::ranges::equal(std::span(SplitPixels).subspan((Row * 34 + Eye * 17) * 4, 17 * 4),
						std::span(Expected[Eye]).subspan(Row * 17 * 4, 17 * 4))) << Eye << ", " << Row;
			}
		};
		ExpectSplitMatches(OverlayReferences);

		// Both upload pairs were sized for one point (4 vertices, 6 indices).
		// Grow the right pair to 256 vertices and 384 indices while the left draw is pending.
		auto DenseRight = Cameras[1];
		{
			FViewPrimitiveDrawInterface PDI(DenseRight);
			for (int Y = 0; Y < 8; ++Y)
				for (int X = 0; X < 8; ++X)
					PDI.DrawPoint(DenseRight.ViewLocation + FVector3((X - 3.5) * 0.65, (Y - 3.5) * 0.65, 3),
						{1, 0, 1, 1}, 1.5f, ESceneDepthPriorityGroup::Foreground);
		}
		Family.GetViews()[1] = FSceneView(DenseRight);
		SplitPixels.clear();
		Renderer.BeginRenderingViewFamily(Family, Output);
		FlushRenderingCommands();

		// Render the large standalone reference afterwards so it cannot pre-grow the pool.
		ASSERT_TRUE(RenderReference(DenseRight, OverlayReferences[1]));
		ASSERT_EQ(OverlayReferences[1].size(), References[1].size());
		size_t ChangedPixels = 0;
		for (size_t Byte = 0; Byte < References[1].size(); Byte += 4)
			if (!std::ranges::equal(std::span(OverlayReferences[1]).subspan(Byte, 4), std::span(References[1]).subspan(Byte, 4)))
				++ChangedPixels;
		EXPECT_GE(ChangedPixels, 64u);
		ExpectSplitMatches(OverlayReferences);
	};
	CheckPixels();
	FSceneInterfaceTestAccess::ReleaseScene(SceneOwner);
	FlushRenderingCommands();
	if (Component) MarkAsGarbage(Component);
	if (Mesh) MarkAsGarbage(Mesh);
	if (Material) MarkAsGarbage(Material);
	ShutdownDefaultMaterialService();
	CollectGarbage(EObjectFlags::NoFlags);
	Lifecycle.Shutdown();
	FlushRenderingCommands();
}

static void ValidateDynamicSkyLighting(Durin::FRendererModule& Renderer, Durin::DTextureCube& SpecifiedCube,
    const std::filesystem::path& CaptureDirectory)
{
    using namespace Durin;
    struct FRestoreSampling
    {
        bool Previous = IsRHIGPUTimingSamplingEnabled();
        ~FRestoreSampling() { SetRHIGPUTimingSamplingEnabled(Previous); }
    } RestoreSampling;
    EnqueueRenderCommand("BeginSkySetup",[](FRHICommandListImmediate& Cmd) { Cmd.GetExecutor().SubmitBeginFrame(); });
    auto SceneOwner=Renderer.CreateScene();
    auto& Scene=static_cast<FScene&>(*SceneOwner);
    auto* World=NewObject<DWorld>();
    AddToRoot(World);
    EXPECT_NO_THROW(World->InitializeSubsystems());
    World->SetRenderScene(&Scene);
    EXPECT_TRUE(World->SetRootLevel(NewObject<DLevel>(World,"SkyLevel")));
    Durin::Testing::FSkyMeshFixture Sky;
    ASSERT_TRUE(Sky.Initialize(*World));
    auto* Light=World->SpawnActor<ASkyLightActor>("Light")->GetSkyLightComponent();
    auto OtherSceneOwner=Renderer.CreateScene();
    auto& OtherScene=static_cast<FScene&>(*OtherSceneOwner);
    auto* OtherWorld=NewObject<DWorld>();
    AddToRoot(OtherWorld); EXPECT_NO_THROW(OtherWorld->InitializeSubsystems());
    OtherWorld->SetRenderScene(&OtherScene);
    EXPECT_TRUE(OtherWorld->SetRootLevel(NewObject<DLevel>(OtherWorld,"OtherSkyLevel")));
    Testing::FSkyMeshFixture OtherSky;
    ASSERT_TRUE(OtherSky.Initialize(*OtherWorld));
    OtherSky.SetRadianceColors({1,3,5},{1,3,5},{1,3,5},{0,0,0});
    auto* OtherLight=OtherWorld->SpawnActor<ASkyLightActor>("OtherLight")->GetSkyLightComponent();
    OtherLight->SetSource(ESkyLightSourceMode::CapturedSky,nullptr);
    OtherLight->SetRefreshPolicy(true,0.25f);
    ASSERT_TRUE(Sky.Material->SetScalarParameterValue("ExposureEV", 4));
    Light->SetSource(ESkyLightSourceMode::CapturedSky,nullptr);
    Light->SetRefreshPolicy(true,60.0f);
    EnqueueRenderCommand("EndSkySetup",[](FRHICommandListImmediate& Cmd) { Cmd.GetExecutor().SubmitEndFrame(); });
    FlushRenderingCommands();
    bool Ready=false;
    uint64 Revision=0;
    uint64 PublishedRequest=0;
    FByteBuffer Before,After;
    const auto Pump=[&](bool Read, bool TickWorlds = true) {
        EnqueueRenderCommand("BeginSkyTick",[](FRHICommandListImmediate& Cmd) { ++GRenderFrameCounterRenderThread; Cmd.GetExecutor().SubmitBeginFrame(); });
        if (TickWorlds)
        {
            World->Tick({.DeltaSeconds=0.02f});
            OtherWorld->Tick({.DeltaSeconds=0.02f});
        }
        EnqueueRenderCommand("EndSkyTick",[&](FRHICommandListImmediate& Cmd) {
            Renderer.BeginFrame_RenderThread(Cmd);
            Ready=bool(Scene.SkyLighting->Published);
            if (Ready)
            {
                const auto& G=*Scene.SkyLighting->Published;
                Revision=G.Revision;
                PublishedRequest=G.Request;
                if (G.Radiance) EXPECT_EQ(G.Radiance->GetNumMips(),8u);
                EXPECT_EQ(G.Prefiltered->GetNumMips(),8u);
                EXPECT_EQ(G.Irradiance->GetSizeX(),16u);
                if (Read && G.Radiance) EXPECT_TRUE(GDynamicRHI->RHIReadTexture2D(Cmd,G.Radiance,0,4,After));
            }
            Cmd.GetExecutor().SubmitEndFrame();
        });
        FlushRenderingCommands();
    };
    const auto WaitForSelectedSkyCapture = [&] {
        Light->Recapture();
        uint64 ExpectedRequest = 0;
        EnqueueRenderCommand("ObserveRequestedCapture", [&](FRHICommandListImmediate&) {
            if (const auto Selected = Scene.GetSkyLight_RenderThread()) ExpectedRequest = Selected->RequestSerial;
        });
        FlushRenderingCommands();
        if (!ExpectedRequest) return false;
        for (int Poll = 0; Poll < 100; ++Poll)
        {
            Pump(false);
            if (Ready && PublishedRequest == ExpectedRequest) return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        return false;
    };
    const auto ReadFilterOutputs = [&](bool bCaptured) {
        EnqueueRenderCommand("ReadSkyFilterSubresources", [&](FRHICommandListImmediate& Cmd) {
            FSkyValidationFrame Frame(Cmd);
            ASSERT_TRUE(Scene.SkyLighting->Published);
            const auto& Generation = *Scene.SkyLighting->Published;
            const auto Read = [&](const FTextureRHIRef& Texture, const char* Product, uint32 Size, uint32 Mips, uint32 Faces) {
                ASSERT_TRUE(Texture) << Product;
                ASSERT_EQ(Texture->GetFormat(), EPixelFormat::RGBA16_FLOAT);
                ASSERT_EQ(Texture->GetNumMips(), Mips);
                ASSERT_EQ(Texture->GetSizeX(), Size);
                ASSERT_EQ(Texture->GetSizeY(), Size);
                for (uint32 Mip = 0; Mip < Mips; ++Mip)
                {
                    const uint32 Extent = std::max(Size >> Mip, 1u);
                    for (uint32 Face = 0; Face < Faces; ++Face)
                    {
                        const auto Name = std::format("{}-{}-mip{}-face{}.rgba16f",
                            bCaptured ? "captured" : "specified", Product, Mip, Face);
                        SCOPED_TRACE(Name);
                        FByteBuffer Pixels;
                        ASSERT_TRUE(GDynamicRHI->RHIReadTexture2D(Cmd, Texture, Mip, Face, Pixels));
                        ASSERT_EQ(Pixels.size(), size_t(Extent) * Extent * 8);
                        EXPECT_TRUE(FFileHelper::SaveArrayToFile(Pixels, CaptureDirectory / Name));
                    }
                }
            };
            if (bCaptured) Read(Generation.Radiance, "radiance", 128, 8, 6);
            else
            {
                EXPECT_FALSE(Generation.Radiance);
                EXPECT_EQ(Generation.Source.GetReference(), SpecifiedCube.GetTextureReferenceRHI()->GetReferencedTexture_RenderThread());
                ASSERT_TRUE(Generation.Source);
                EXPECT_GT(Generation.Source->GetNumMips(), 1u);
            }
            Read(Generation.Irradiance, "irradiance", 16, 1, 6);
            Read(Generation.Prefiltered, "prefiltered", 128, 8, 6);
            Read(Generation.BrdfLut, "brdf", 128, 1, 1);
        });
        FlushRenderingCommands();
    };
    for(int i=0;i<150 && !Ready;++i) { Pump(false, false); std::this_thread::sleep_for(std::chrono::milliseconds(20)); }
    EXPECT_TRUE(Ready) << "Registration must drive first lighting without World Tick, views, or refresh-interval waits";
    EXPECT_LT(Light->GetUpdateStatus()->UpdateMilliseconds.load(), 0.0);
    Light->SetGPUTimeMeasurementEnabled(true);
    SetRHIGPUTimingSamplingEnabled(true);
    Light->SetRefreshPolicy(true,0.25f);
    if(Ready)
    {
        Pump(true);
        Before=After;
        const uint64 FirstRevision=Revision;
        const auto Half=[&](const FByteBuffer& Bytes,size_t Index) {
            if (Bytes.size() < Index*2+2) return 0.0f;
            uint16 Bits; std::memcpy(&Bits,Bytes.data()+Index*2,2);
            return glm::unpackHalf2x16(uint32(Bits)).x;
        };
        EXPECT_GT(Half(Before,(64*128+64)*4),1.0f);
        Sky.SetColor("ToSun", FVector3f(0,0,1));
        for (int Poll = 0; Poll < 100 && After == Before; ++Poll)
        {
            Pump(true);
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        EXPECT_GT(Revision,FirstRevision);
        EXPECT_GE(Light->GetUpdateStatus()->UpdateMilliseconds.load(), 0.0);
        std::cout << "Measured sky capture update: " << Light->GetUpdateStatus()->UpdateMilliseconds.load() << " ms\n";
        if (Testing::IsTestWorkDirectoryKept())
        {
            std::string Samples = "round,capture_ms\n";
            for (int Round = -2; Round < 16; ++Round)
            {
                const auto PreviousRequest = PublishedRequest;
                Light->Recapture();
                for (int Poll = 0; Poll < 100 && PreviousRequest == PublishedRequest; ++Poll)
                {
                    Pump(false);
                    std::this_thread::sleep_for(std::chrono::milliseconds(5));
                }
                EXPECT_GT(PublishedRequest, PreviousRequest);
                const double Milliseconds = Light->GetUpdateStatus()->UpdateMilliseconds.load();
                EXPECT_GE(Milliseconds, 0.0);
                if (Round >= 0) Samples += std::format("{},{}\n", Round, Milliseconds);
            }
            EXPECT_TRUE(FFileHelper::SaveArrayToFile(std::as_bytes(std::span(Samples)), CaptureDirectory / "capture.csv"));
        }
        Pump(true);
        EXPECT_TRUE(FFileHelper::SaveArrayToFile(After, CaptureDirectory / "capture-positive-z.rgba16f"));
        EXPECT_NE(Before,After);
        ASSERT_TRUE(Sky.Material->SetScalarParameterValue("ExposureEV", 0));
        Sky.SetRadianceColors({0,0,0},{0,0,0},{0,0,0},{16,8,4});
        ASSERT_TRUE(WaitForSelectedSkyCapture());
        EnqueueRenderCommand("ValidateSkyHotspot",[&](FRHICommandListImmediate& Cmd) {
            Cmd.GetExecutor().SubmitBeginFrame();
            const auto& G=*Scene.SkyLighting->Published;
            FByteBuffer Pixels;
            EXPECT_TRUE(GDynamicRHI->RHIReadTexture2D(Cmd,G.Irradiance,0,4,Pixels));
            // Analytic hemisphere integral of 16*cos(theta)^16*cos(theta).
            EXPECT_NEAR(Half(Pixels,(8*16+8)*4),16.f*2.f*3.14159265f/18.f,0.20f);
            std::array<float,8> Peaks{};
            for(uint32 Mip=0;Mip<8;++Mip)
            {
                EXPECT_TRUE(GDynamicRHI->RHIReadTexture2D(Cmd,G.Prefiltered,Mip,4,Pixels));
                for(size_t Pixel=0;Pixel<Pixels.size()/8;++Pixel) Peaks[Mip]=std::max(Peaks[Mip],Half(Pixels,Pixel*4));
            }
            EXPECT_GT(Peaks[0],15.f);
            EXPECT_GT(Peaks[0],Peaks[2]);
            EXPECT_GT(Peaks[2],Peaks[4]);
            EXPECT_GT(Peaks[4],Peaks[7]);
            EXPECT_LT(Peaks[7],3.f);
            Cmd.GetExecutor().SubmitEndFrame();
        });
        FlushRenderingCommands();
        // Visible sky uses the same radiance, then display mapping. Prepare on the host
        // before reading a target, since a Pending draw has not initialized it.
        FTextureRHIRef VisibleColor;
        EnqueueRenderCommand("CreateVisibleSkyTarget", [&](FRHICommandListImmediate& Cmd) {
            FSkyValidationFrame Frame(Cmd);
            VisibleColor=GDynamicRHI->RHICreateTexture(Cmd,FRHITextureCreateDesc::Create2D("VisibleAnalyticSky",17,17,EPixelFormat::SRGBA8_UNORM)
                .SetFlags(ETextureCreateFlags::RenderTargetable|ETextureCreateFlags::ShaderResource|ETextureCreateFlags::CPUReadback));
        });
        FlushRenderingCommands();
        EXPECT_TRUE(VisibleColor);
        const auto SkyView = [](const FVector3& Direction) {
            auto View = MakePrincipalAxisView(Direction, {}, 17, 17);
            View.ViewProjectionMatrixOverride.reset();
            View.ViewMatrix = MakePrincipalAxisViewMatrix(Direction, {});
            View.ProjectionMatrix = glm::perspectiveLH_ZO(glm::half_pi<double>(), 1.0, 0.1, 1000.0);
            return View;
        };
        if (VisibleColor)
        {
            const auto Outcome=RenderPreparedSkyView(Renderer,Scene,SkyView({0,0,1}),VisibleColor,{},nullptr,
                [&](FRHICommandListImmediate& Cmd) {
                    FByteBuffer Pixels;
                    if (!GDynamicRHI->RHIReadTexture2D(Cmd,VisibleColor,0,0,Pixels))
                    { ADD_FAILURE() << "Failed to read the prepared dynamic sky view."; return; }
                    EXPECT_TRUE(FFileHelper::SaveArrayToFile(Pixels, CaptureDirectory / "procedural-sun.rgba8"));
                    const auto Mapped=DisplayMapping::MapSceneLinearToDisplayLinear({16,8,4},0);
                    std::array<uint8,4> Expected{0,0,0,255};
                    for(uint32 C=0;C<3;++C) Expected[C]=uint8(std::lround((1.055f*std::pow(Mapped[C],1.f/2.4f)-0.055f)*255));
                    ExpectRgbNear(Pixels,17,8,8,Expected,4);
                });
            EXPECT_EQ(Outcome,ERenderViewResult::Success);
            Sky.SetRadianceColors({0,0,0},{0.5f,1.f,2.f},{0,0,0},{16,8,4});
            const auto Horizon = RenderPreparedSkyView(Renderer, Scene, SkyView({1,0,0}),
                VisibleColor, {}, nullptr, [&](FRHICommandListImmediate& Cmd) {
                    FByteBuffer Pixels;
                    ASSERT_TRUE(GDynamicRHI->RHIReadTexture2D(Cmd, VisibleColor, 0, 0, Pixels));
                    EXPECT_TRUE(FFileHelper::SaveArrayToFile(Pixels, CaptureDirectory / "procedural-horizon.rgba8"));
                    const auto Mapped = DisplayMapping::MapSceneLinearToDisplayLinear({0.5f,1.f,2.f},0);
                    std::array<uint8,4> Expected{0,0,0,255};
                    for (uint32 C=0; C<3; ++C)
                        Expected[C]=uint8(std::lround((1.055f*std::pow(Mapped[C],1.f/2.4f)-0.055f)*255));
                    ExpectRgbNear(Pixels,17,8,8,Expected,4);
                });
            EXPECT_EQ(Horizon, ERenderViewResult::Success);
        }
        EnqueueRenderCommand("ReleaseVisibleSkyTarget", [&](FRHICommandListImmediate&) { VisibleColor={}; });
        FlushRenderingCommands();
        Sky.SetRadianceColors({2,4,8},{2,4,8},{2,4,8},{0,0,0});
        ASSERT_TRUE(WaitForSelectedSkyCapture());
        EnqueueRenderCommand("ValidateSkyEnergy",[&](FRHICommandListImmediate& Cmd) {
            Cmd.GetExecutor().SubmitBeginFrame();
            EXPECT_TRUE(OtherScene.SkyLighting->Published);
            if (OtherScene.SkyLighting->Published)
            {
                FByteBuffer OtherPixels;
                EXPECT_TRUE(GDynamicRHI->RHIReadTexture2D(Cmd,OtherScene.SkyLighting->Published->Irradiance,0,4,OtherPixels));
                EXPECT_NEAR(Half(OtherPixels,(8*16+8)*4),3.14159265f,0.01f);
                EXPECT_NE(OtherScene.SkyLighting->Published->Owner,Scene.SkyLighting->Published->Owner);
            }
            const auto& G=*Scene.SkyLighting->Published;
            for(uint32 Face=0;Face<6;++Face)
            {
                FByteBuffer Pixels;
                EXPECT_TRUE(GDynamicRHI->RHIReadTexture2D(Cmd,G.Irradiance,0,Face,Pixels));
                for(uint32 Channel=0;Channel<3;++Channel)
                    EXPECT_NEAR(Half(Pixels,(8*16+8)*4+Channel),3.14159265f*float(2u<<Channel),0.025f);
                for(uint32 Mip=0;Mip<8;++Mip)
                {
                    EXPECT_TRUE(GDynamicRHI->RHIReadTexture2D(Cmd,G.Prefiltered,Mip,Face,Pixels));
                    for(uint32 Channel=0;Channel<3;++Channel)
                        EXPECT_NEAR(Half(Pixels,Channel),float(2u<<Channel),0.01f);
                }
            }
            Cmd.GetExecutor().SubmitEndFrame();
        });
        FlushRenderingCommands();
        Sky.SetColor("ToSun", glm::normalize(FVector3f(1, 2, 3)));
        Sky.SetRadianceColors({1, 4, 8}, {2, 1, 3}, {4, 2, 1}, {16, 8, 4});
        ASSERT_TRUE(WaitForSelectedSkyCapture());
        ReadFilterOutputs(true);
        Light->SetSource(ESkyLightSourceMode::SpecifiedCube, &SpecifiedCube);
        ASSERT_TRUE(WaitForSelectedSkyCapture());
        ReadFilterOutputs(false);
        Light->SetSource(ESkyLightSourceMode::CapturedSky, nullptr);
        Sky.SetRadianceColors({2,4,8},{2,4,8},{2,4,8},{0,0,0});
        ASSERT_TRUE(WaitForSelectedSkyCapture());
        // Retain old generations deliberately until allocation admission fails.
        // Failure must leave the last complete active set available, then recover
        // when the outstanding consumers release their references.
        std::vector<std::shared_ptr<const FSkyLightingGeneration>> Retained;
        bool Backpressured=false;
        for(int Attempt=0;Attempt<8 && !Backpressured;++Attempt)
        {
            const uint64 BeforeRecapture=PublishedRequest;
            EnqueueRenderCommand("RetainSkyConsumer",[&](FRHICommandListImmediate&) { Retained.push_back(Scene.SkyLighting->Published); });
            FlushRenderingCommands();
            Light->Recapture();
            std::this_thread::sleep_for(std::chrono::milliseconds(270));
            // Frame dispatch is asynchronous. Wait for this generation's
            // observable result before retaining the next distinct generation.
            for(int Poll=0;Poll<100 && PublishedRequest==BeforeRecapture && !Backpressured;++Poll)
            {
                Pump(false);
                Backpressured=Light->GetUpdateStatus()->State.load()==ESkyLightUpdateState::Backpressure;
                if(PublishedRequest==BeforeRecapture && !Backpressured)
                    std::this_thread::sleep_for(std::chrono::milliseconds(20));
            }
        }
        EXPECT_TRUE(Backpressured);
        EnqueueRenderCommand("CheckLastGoodSky",[&](FRHICommandListImmediate&) {
            EXPECT_EQ(Scene.SkyLighting->Published,Retained.back());
            Retained.clear();
        });
        FlushRenderingCommands();
        for(int i=0;i<100 && Light->GetUpdateStatus()->State.load()!=ESkyLightUpdateState::Ready;++i)
        { Pump(false); std::this_thread::sleep_for(std::chrono::milliseconds(20)); }
        EXPECT_EQ(Light->GetUpdateStatus()->State.load(),ESkyLightUpdateState::Ready);
        // Manual refresh is independent of the automatic policy. Continuous
        // animation must not cancel a generation already admitted to the GPU.
        Light->SetRefreshPolicy(false,0.25f);
        SetRHIGPUTimingSamplingEnabled(false);
        const uint64 StableRevision=Revision;
        Sky.SetColor("ToSun", {1,0,0});
        Pump(false);
        EXPECT_EQ(Revision,StableRevision);
        Light->Recapture();
        for(int i=0;i<100 && Revision==StableRevision;++i) { Pump(false); std::this_thread::sleep_for(std::chrono::milliseconds(20)); }
        EXPECT_GT(Revision,StableRevision);
        EXPECT_LT(Light->GetUpdateStatus()->UpdateMilliseconds.load(), 0.0);
        Pump(false);
        // Invalidate while the scene is inactive: old ownership must disappear
        // without waiting for another world tick or view submission.
        EXPECT_TRUE(Renderer.RequestResourceInvalidation(ERendererResourceInvalidationCause::Device).bSuccess);
        EnqueueRenderCommand("CheckSkyInvalidation",[&](FRHICommandListImmediate&) {
            EXPECT_FALSE(Scene.SkyLighting->Published);
            EXPECT_FALSE(Scene.SkyLighting->Job);
            EXPECT_FALSE(OtherScene.SkyLighting->Published);
        });
        FlushRenderingCommands();
        Ready=false;
        for(int i=0;i<150 && !Ready;++i) { Pump(false); std::this_thread::sleep_for(std::chrono::milliseconds(20)); }
        EXPECT_TRUE(Ready);
        // Rapid replacement cannot reuse a previous authority's generation.
        for(int i=0;i<12;++i)
        {
            Light->SetSource(ESkyLightSourceMode::SpecifiedCube,nullptr);
            Pump(false); EXPECT_FALSE(Ready);
            Light->SetSource(ESkyLightSourceMode::CapturedSky,nullptr);
            Pump(false);
        }
        Sky.Actor->SetActorHiddenInGame(true);
        EXPECT_TRUE(WaitForSelectedSkyCapture());
        Pump(true);
        EXPECT_EQ(Half(After,(64*128+64)*4), 0.f);
        Sky.Actor->SetActorHiddenInGame(false);
        auto* Dome = Sky.Actor->GetStaticMeshComponent();
        const auto Bounds = Dome->GetStaticMesh()->GetLOD0LocalBounds();
        ASSERT_TRUE(Bounds);
        // Only the projected mesh should cover the +Z face.
        Sky.Actor->SetActorLocation({0, 0, 4.0 * Bounds->GetExtent().z});
        ASSERT_TRUE(WaitForSelectedSkyCapture());
        Pump(true);
        EXPECT_NEAR(Half(After,(64*128+64)*4), 2.f, 0.01f);
        EXPECT_EQ(Half(After,0), 0.f);
        auto* Ordinary = NewObject<DMaterial>();
        FMaterialRootInputs Outputs;
        Outputs.Get(EMaterialProperty::MP_EmissiveColor).SetConstant({8.f, 2.f, 1.f});
        ASSERT_TRUE(Ordinary->SetMaterialExpressions({}, Outputs));
        ASSERT_TRUE(Ordinary->SetStaticProperties({.ShadingModel = EMaterialShadingModel::Unlit, .bTwoSided = true}));
        FAssetCompilingManager::Get().FinishCompilationForObject(*Ordinary);
        ASSERT_TRUE(Dome->SetMaterial(Ordinary));
        ASSERT_TRUE(WaitForSelectedSkyCapture());
        Pump(true);
        EXPECT_EQ(Half(After,(64*128+64)*4), 0.f);
        Light->SetEnabled(false);
        Pump(false);
        EXPECT_FALSE(Ready);
    }
    std::weak_ptr<const FSkyLightingGeneration> LastSceneLease;
    EnqueueRenderCommand("ObserveLastSkyLease", [&](FRHICommandListImmediate&) {
        LastSceneLease = OtherScene.SkyLighting->Job ? OtherScene.SkyLighting->Job->Output : OtherScene.SkyLighting->Published;
    });
    FlushRenderingCommands();
    EXPECT_FALSE(LastSceneLease.expired());
    // Detach the second world directly after admitting a manual refresh.
    OtherLight->Recapture(); Pump(false);
    EXPECT_TRUE(OtherWorld->SetRootLevel(nullptr)); OtherWorld->SetRenderScene(nullptr);
    OtherWorld->CleanupWorld(); RemoveFromRoot(OtherWorld); MarkObjectHierarchyAsGarbage(OtherWorld);
    FSceneInterfaceTestAccess::ReleaseScene(OtherSceneOwner);
    EXPECT_TRUE(World->SetRootLevel(nullptr));
    World->SetRenderScene(nullptr);
    World->CleanupWorld();
    RemoveFromRoot(World);
    MarkObjectHierarchyAsGarbage(World);
    CollectGarbage(Durin::EObjectFlags::Standalone);
    FSceneInterfaceTestAccess::ReleaseScene(SceneOwner);
    for (int Poll=0; Poll<150 && !LastSceneLease.expired(); ++Poll)
    {
        EnqueueRenderCommand("RetireWithoutScenes", [&](FRHICommandListImmediate& Cmd) {
            ++GRenderFrameCounterRenderThread;
            Cmd.GetExecutor().SubmitBeginFrame();
            Renderer.BeginFrame_RenderThread(Cmd);
            Cmd.GetExecutor().SubmitEndFrame();
        });
        FlushRenderingCommands();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    EXPECT_TRUE(LastSceneLease.expired());
    FlushRenderingCommands();
}
