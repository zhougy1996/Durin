#include "Materials/MaterialExpressionTextureCoordinates.h"
#include "Materials/MaterialExpressionVector.h"
#include "QualificationViewPreparation.h"
#include "DObject/Package.h"
#include "AssetRegistry/Scan.h"
#include "Misc/MountPaths.h"
#include "AssetForge/Builtins/PBRMaterialParameters.h"
#include "Materials/StandardMaterialFunctionTestFixture.h"
#include "CoreGlobals.h"
#include "Components/SkyLightComponent.h"
#include "SkyMeshTestSupport.h"
#include "Actors/SkyLightActor.h"
#include "Engine/World.h"
#include "Engine/Level.h"
#include "Rendering/SkyLightSceneProxy.h"
#include "VulkanEngineTestSupport.h"
#include "DynamicRHI.h"
#include "Asset/AssetCompilingManager.h"
#include "EngineTestSupport.h"
#include "LightSceneTestSupport.h"
#include "LightSceneTestSupport.h"
#include "Rendering/StaticMeshSceneProxy.h"
#include "Rendering/InstancedStaticMeshSceneProxy.h"
#include "GBufferContract.h"
#include "HAL/PlatformLTS.h"
#include "Materials/Material.h"
#include "Materials/MaterialInstance.h"
#include "Hash/XxHash.h"
#include "Materials/MaterialRenderProxy.h"
#include "Materials/MaterialShaderMap.h"
#include "Math/Operations.h"
#include "Modules/ModuleManager.h"
#include "Modules/ModuleTestSupport.h"
#include "NativeTestSupport.h"
#include "RHICommandList.h"
#include "RDG/RDG.h"
#include "RDG/RDGParameterStruct.h"
#include "RendererModule.h"
#include "Resources/RendererResourceCoordinator.h"
#include "Renderers/ContactShadowRenderer.h"
#include "Renderers/DeferredDirectionalLightingRenderer.h"
#include "Renderers/DirectionalShadowView.h"
#include "Renderers/SceneRendererProfiling.h"
#include "Renderers/SceneRenderPlan.h"
#include "Renderers/GBufferRenderer.h"
#include "Renderers/SceneVisibility.h"
#include "RenderingThread.h"
#include "SceneTestAccess.h"
#include "SceneInfo.h"
#include "Scene.h"
#include "GPUScene.h"
#include "MeshReadbackTestSupport.h"
#include "Rendering/SplineMeshSceneProxy.h"
#include "SceneView.h"
#include "StaticMesh/StaticMeshResources.h"
#include "GeometryDepthCaptureTestSupport.h"
#include "Renderers/DirectionalShadowRenderer.h"
#include "ShaderBuild/ShaderPaths.h"
#include "Misc/FileHelper.h"

#include <gtest/gtest.h>

#include <complex>
#include <iomanip>

namespace Durin::Tests
{
	DURIN_IMPLEMENT_GLOBAL_SHADER(FDepthCaptureVertexShader);
	DURIN_IMPLEMENT_GLOBAL_SHADER(FDepthCaptureFragmentShader);
	DURIN_IMPLEMENT_GLOBAL_SHADER(FShadowCaptureFragmentShader);
}

namespace
{
	constexpr uint32 CaptureWidth = 257;
	constexpr uint32 CaptureHeight = 257;

	class FDirectionalShadowAssetCompilingEnvironment final
		: public testing::Environment
	{
	public:
		auto SetUp() -> void override
		{
			Durin::GGameThreadId = Durin::FPlatformLTS::GetCurrentThreadId();
			Durin::GIsGameThreadIdInitialized = true;
			const auto Root = Durin::Testing::CreateTestFixtureDirectory("ShadowDepthQualification");
			std::filesystem::create_directories(Root / "Source");
			const auto Source = Durin::Tests::DepthCaptureSource;
			ASSERT_TRUE(Durin::FFileHelper::SaveArrayToFile(std::span(
				reinterpret_cast<const std::byte*>(Source.data()), Source.size()), Root / "Source/Depth.slang"));
			Durin::FShaderPaths::RegisterMountPoint("/GeometryQualification/",
				(Root / "Source").generic_string(), (Root / "Cache").generic_string());
			InitializeDObjectSystem();
			ASSERT_TRUE(Durin::FMountPaths::InitDefaultMountPoints());
			ASSERT_TRUE(Durin::RefreshAssetRegistry());
			Durin::InitializeAssetCompilingManager();
			Durin::FModuleManager::Get().LoadModuleChecked("ShaderBuild");
			ASSERT_TRUE(Durin::Tests::PrepareGeometryDepthCaptureShadersSync());
		}

		auto TearDown() -> void override
		{
			Durin::Tests::GeometryDepthCaptureOutputs = {};
			Durin::ShutdownAssetCompilingManager();
			Durin::FModuleManager::Get().ShutdownModule("ShaderBuild");
		}
	};

	[[maybe_unused]] testing::Environment*
		GDirectionalShadowAssetCompilingEnvironment =
			testing::AddGlobalTestEnvironment(
				new FDirectionalShadowAssetCompilingEnvironment);

	constexpr auto ByteValue(std::byte Value) -> uint8
	{
		return std::to_integer<uint8>(Value);
	}

	struct FTimingSummary
	{
		uint64 MedianNanoseconds = 0;
		uint64 P95Nanoseconds = 0;
	};

	auto SummarizeTimings(std::vector<uint64> Samples)
		-> FTimingSummary
	{
		if (Samples.empty()) return {};
		std::ranges::sort(Samples);
		return {
			.MedianNanoseconds = Samples[Samples.size() / 2u],
			.P95Nanoseconds = Samples[std::min(
				Samples.size() - 1u,
				static_cast<size_t>(std::ceil(
					static_cast<double>(Samples.size()) * 0.95)) - 1u)]};
	}


	template<typename TCapture>
	void CaptureReadyShadowFrame(Durin::FRendererModule& Renderer, TCapture Capture, std::optional<uint64> FrameNumber = {})
	{
		using namespace Durin;
		const auto Preparation = FRenderResourcePreparation::Create();
		ERenderViewResult Result = ERenderViewResult::RendererResourcesPending;
		const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
		do
		{
			FAssetCompilingManager::Get().ProcessAsyncTasks();
			EnqueueRenderCommand("ShadowBaselineCapture", [&](FRHICommandListImmediate& Commands) {
				if (FrameNumber) GRenderFrameCounterRenderThread = *FrameNumber;
				else ++GRenderFrameCounterRenderThread;
				Commands.GetExecutor().SubmitBeginFrame();
				Renderer.BeginFrame_RenderThread(Commands);
				Capture(Commands, [&](const FSceneViewFamily& Family, FRHITexture* Target) {
					const auto& GPUScene = *static_cast<FScene*>(Family.Scene)->GPUScene;
					const auto Before = GPUScene.GetStatistics();
					const auto State = Renderer.PrepareViewFamilyResources(Commands, Family, Target, Preparation).State;
					const auto After = GPUScene.GetStatistics();
					EXPECT_EQ(After.UploadBytes, Before.UploadBytes);
					EXPECT_EQ(After.InstanceIdUploadBytes, Before.InstanceIdUploadBytes);
					EXPECT_EQ(After.InstanceIdBufferReuses, Before.InstanceIdBufferReuses);
					if (State == ERenderResourcePreparationState::Ready)
						Result = Renderer.RenderViewFamily_RenderThread(Commands, Family, Target).Result;
					else
						Result = State == ERenderResourcePreparationState::Pending
							? ERenderViewResult::RendererResourcesPending : ERenderViewResult::RendererResourcesUnavailable;
					return Result == ERenderViewResult::Success;
				});
				Commands.GetExecutor().SubmitEndFrame();
			});
			FlushRenderingCommands();
			if (Result != ERenderViewResult::RendererResourcesPending) break;
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		} while (std::chrono::steady_clock::now() < Deadline);
		EXPECT_EQ(Result, ERenderViewResult::Success);
	}

	struct FCaptureStatistics
	{
		std::string Name;
		std::string Hash;
		size_t DarkPixels = 0;
		size_t MidPixels = 0;
		size_t BrightPixels = 0;
		std::array<uint8, 4> Minimum{255, 255, 255, 255};
		std::array<uint8, 4> Maximum{0, 0, 0, 0};
		std::array<double, 4> Mean{};
		Durin::FViewRenderTelemetry Telemetry;
	};

	struct FPrimitivePlacement
	{
		Durin::FVector3 Translation{0.0};
		Durin::FVector3 Scale{1.0};
		double RotationYDegrees = 0.0;
		double RotationZDegrees = 0.0;
		bool bMasked = false;
		bool bSingleSidedBox = false;
	};

	struct FFixture
	{
		std::string Name;
		std::vector<FPrimitivePlacement> Primitives;
		Durin::FVector3 LightDirection{0.35, 0.2, -1.0};
		double CameraTranslationX = 0.0;
		bool bCastShadows = true;
		Durin::EDirectionalShadowDiagnosticMode DiagnosticMode =
			Durin::EDirectionalShadowDiagnosticMode::Lit;
		Durin::ERenderMode RenderMode = Durin::ERenderMode::Lit;
		Durin::EDirectionalShadowFilterQuality FilterQuality =
			Durin::EDirectionalShadowFilterQuality::Low;
		Durin::EDirectionalShadowCandidate Candidate =
			Durin::EDirectionalShadowCandidate::SingleMap;
		bool bPerspective = false;
		const char* RecordingPolicy = "auto";
		uint32 ShadowResolution = Durin::FSceneViewDirectionalShadowSettings::DefaultResolution;
		double ShadowDistance = Durin::FSceneViewDirectionalShadowSettings::DefaultMaxDistance;
		bool bCullCamera = false;
		bool bEnableFXAA = true;
		bool bFailLastCascade = false;
	};

	// Workers receive the policy selected before dispatch, never the environment.
	struct FScopedShadowRecordingPolicy
	{
		std::string Previous;
		explicit FScopedShadowRecordingPolicy(const char* Value)
		{
			if (const char* Existing = std::getenv("DURIN_SHADOW_RECORDING")) Previous = Existing;
			Set(Value);
		}
		~FScopedShadowRecordingPolicy() { Set(Previous.c_str()); }
		static auto Set(const char* Value) -> void
		{
#if defined(_WIN32)
			_putenv_s("DURIN_SHADOW_RECORDING", Value);
#else
			if (*Value) setenv("DURIN_SHADOW_RECORDING", Value, 1);
			else unsetenv("DURIN_SHADOW_RECORDING");
#endif
		}
	};

	Durin::FViewRenderTelemetry GLastTelemetry;
	uint32 GExpectedShadowResolution = Durin::FSceneViewDirectionalShadowSettings::DefaultResolution;
	std::array<Durin::FByteBuffer, Durin::DirectionalShadowCascadeCount>* GDepthLayerCapture = nullptr;
	Durin::FRDGCapture GLastSceneRenderGraphCapture;
	bool GReceivedSceneRenderGraphCapture = false;
	Durin::FByteBuffer* GHDRSceneColorPixels = nullptr;
	Durin::FByteBuffer* GHDRPostProcessInputPixels = nullptr;
	Durin::FByteBuffer* GGBufferDepthPixels = nullptr;
	Durin::FByteBuffer* GGBufferMaterialPixels = nullptr;
	Durin::FByteBuffer* GGBufferNormalsPixels = nullptr;
	Durin::FByteBuffer* GGBufferSurfacePixels = nullptr;
	Durin::FByteBuffer* GGBufferEmissivePixels = nullptr;
	Durin::FByteBuffer* GDeferredDirectionalPixels = nullptr;

	auto CaptureTelemetry(const Durin::FViewRenderTelemetry& Telemetry) -> void
	{
		GLastTelemetry = Telemetry;
	}

	auto CheckCascadeClearIsolation(Durin::FRHICommandListImmediate& Commands) -> void
	{
		using namespace Durin;
		const auto Depth = GDynamicRHI->RHICreateTexture(Commands, FRHITextureCreateDesc::Create2DArray("CascadeClearProbe")
			.SetExtent(8, 8).SetArraySize(3).SetFormat(EPixelFormat::D32)
			.SetFlags(ETextureCreateFlags::DepthStencilTargetable | ETextureCreateFlags::ShaderResource));
		ASSERT_TRUE(Depth);
		FRDGBuilder Graph;
		const auto Array = Graph.RegisterExternalTexture(Depth, "CascadeClearProbe", ERHIAccess::Discard, ERHIAccess::GraphicsShaderRead);
		constexpr std::array Values{0.25f, 0.5f, 0.75f};
		// Clear the middle slice last so either over-wide clear destroys a sentinel.
		for (uint32 Layer : {0u, 2u, 1u})
		{
			auto Targets = Graph.AllocParameters<FRenderTargetBindingSlots>();
			Targets->DepthStencil = {Array, {ERHITextureAspect::Depth, 0, 1, Layer, 1}, ERHIRenderTargetLoadAction::Clear};
			FRDGRasterPassOptions Options;
			Options.DepthStencilClearValue = FClearValueBinding(Values[Layer], 0u);
			Graph.AddRasterPass(std::format("ClearCascade{}", Layer), Targets, [](FRHICommandListImmediate&) {}, Options);
		}
		Graph.Execute(Commands);
		for (uint32 Layer = 0; Layer < Values.size(); ++Layer)
		{
			FByteBuffer Pixels;
			Tests::ReadGeometryTexture(Commands, Depth, Pixels, true, Layer);
			ASSERT_EQ(Pixels.size(), 8u * 8u * sizeof(float));
			for (size_t Offset = 0; Offset < Pixels.size(); Offset += sizeof(float))
			{
				float Actual;
				std::memcpy(&Actual, Pixels.data() + Offset, sizeof(Actual));
				ASSERT_EQ(Actual, Values[Layer]) << "slice=" << Layer << " byte=" << Offset;
			}
		}
	}

	auto CaptureSceneRenderGraph(const Durin::FRDGCapture& Capture) -> void
	{
		GLastSceneRenderGraphCapture = Capture;
		GReceivedSceneRenderGraphCapture = true;
	}

	auto CaptureHDRSceneColor(
		Durin::FRHICommandListImmediate& CommandList,
		Durin::FRHITexture* SceneColor,
		Durin::FRHITexture* PostProcessInput
	) -> void
	{
		auto Capture = [&CommandList](
						   const char* Name,
						   Durin::FRHITexture* Source,
						   Durin::FByteBuffer* Pixels
					   ) {
			if (Pixels == nullptr) return;
			const auto Desc = Durin::FRHITextureCreateDesc::Create2D(
								  Name,
								  Source->GetSizeX(),
								  Source->GetSizeY(),
								  Source->GetFormat()
			)
								  .SetFlags(Durin::ETextureCreateFlags::DestinationCopy | Durin::ETextureCreateFlags::CPUReadback | Durin::ETextureCreateFlags::ShaderResource);
			Durin::FTextureRHIRef Readback =
				Durin::GDynamicRHI->RHICreateTexture(CommandList, Desc);
			ASSERT_NE(Readback, nullptr);
			const Durin::FRHITextureSubresourceRange WholeColor{
				Durin::ERHITextureAspect::Color, 0, 1, 0, 1
			};
			CommandList.TransitionTextures(std::array{
				Durin::FRHITextureTransition{Source, WholeColor, Durin::ERHIAccess::GraphicsShaderRead, Durin::ERHIAccess::TransferRead},
				Durin::FRHITextureTransition{Readback, WholeColor, Durin::ERHIAccess::Discard, Durin::ERHIAccess::TransferWrite}
			});
			CommandList.CopyTexture(Source, Readback, std::array{Durin::FRHITextureCopyRegion{.Extent = {Source->GetSizeX(), Source->GetSizeY(), 1}}});
			CommandList.TransitionTextures(std::array{
				Durin::FRHITextureTransition{Source, WholeColor, Durin::ERHIAccess::TransferRead, Durin::ERHIAccess::GraphicsShaderRead},
				Durin::FRHITextureTransition{Readback, WholeColor, Durin::ERHIAccess::TransferWrite, Durin::ERHIAccess::GraphicsShaderRead}
			});
			EXPECT_TRUE(Durin::GDynamicRHI->RHIReadTexture2D(
				CommandList, Readback, 0, 0, *Pixels
			));
		};
		Capture("HDRSceneColorReadback", SceneColor, GHDRSceneColorPixels);
		Capture("HDRPostProcessInputReadback", PostProcessInput, GHDRPostProcessInputPixels);
	}

	auto CaptureGBuffer(
		Durin::FRHICommandListImmediate& CommandList,
		Durin::FRHITexture* Material,
		Durin::FRHITexture* Normals,
		Durin::FRHITexture* Surface,
		Durin::FRHITexture* Emissive,
		Durin::FRHITexture* Depth
	) -> void
	{
		auto Capture = [&CommandList](
						   const char* Name,
						   Durin::FRHITexture* Source,
						   Durin::FByteBuffer* Pixels,
						   Durin::ERHITextureAspect Aspect =
							   Durin::ERHITextureAspect::Color
					   ) {
			if (Pixels == nullptr) return;
			const auto Desc = Durin::FRHITextureCreateDesc::Create2D(
								  Name, Source->GetSizeX(), Source->GetSizeY(), Source->GetFormat()
			)
								  .SetFlags(Durin::ETextureCreateFlags::DestinationCopy | Durin::ETextureCreateFlags::CPUReadback | Durin::ETextureCreateFlags::ShaderResource);
			Durin::FTextureRHIRef Readback =
				Durin::GDynamicRHI->RHICreateTexture(CommandList, Desc);
			ASSERT_NE(Readback, nullptr);
			const Durin::FRHITextureSubresourceRange Whole{
				Aspect, 0, 1, 0, 1
			};
			CommandList.TransitionTextures(std::array{
				Durin::FRHITextureTransition{Source, Whole, Durin::ERHIAccess::GraphicsShaderRead, Durin::ERHIAccess::TransferRead},
				Durin::FRHITextureTransition{Readback, Whole, Durin::ERHIAccess::Discard, Durin::ERHIAccess::TransferWrite}
			});
			CommandList.CopyTexture(Source, Readback, std::array{Durin::FRHITextureCopyRegion{.SourceAspect = Aspect, .DestinationAspect = Aspect, .Extent = {Source->GetSizeX(), Source->GetSizeY(), 1}}});
			CommandList.TransitionTextures(std::array{
				Durin::FRHITextureTransition{Readback, Whole, Durin::ERHIAccess::TransferWrite, Durin::ERHIAccess::GraphicsShaderRead},
				Durin::FRHITextureTransition{Source, Whole, Durin::ERHIAccess::TransferRead, Durin::ERHIAccess::GraphicsShaderRead}
			});
			ASSERT_TRUE(Durin::GDynamicRHI->RHIReadTexture2D(
				CommandList, Readback, 0, 0, *Pixels
			));
		};
		if (GGBufferDepthPixels) Durin::Tests::ReadGeometryTexture(CommandList, Depth, *GGBufferDepthPixels, true);
		Capture("GBufferMaterialReadback", Material, GGBufferMaterialPixels);
		Capture("GBufferNormalsReadback", Normals, GGBufferNormalsPixels);
		Capture("GBufferSurfaceReadback", Surface, GGBufferSurfacePixels);
		Capture("GBufferEmissiveReadback", Emissive, GGBufferEmissivePixels);
	}

	auto CaptureDeferredDirectional(
		Durin::FRHICommandListImmediate& CommandList,
		Durin::FRHITexture* DeferredColor
	) -> void
	{
		if (GDeferredDirectionalPixels == nullptr) return;
		const auto Desc = Durin::FRHITextureCreateDesc::Create2D(
							  "DeferredDirectionalReadback",
							  DeferredColor->GetSizeX(), DeferredColor->GetSizeY(),
							  DeferredColor->GetFormat()
		)
							  .SetFlags(Durin::ETextureCreateFlags::DestinationCopy | Durin::ETextureCreateFlags::CPUReadback | Durin::ETextureCreateFlags::ShaderResource);
		Durin::FTextureRHIRef Readback =
			Durin::GDynamicRHI->RHICreateTexture(CommandList, Desc);
		ASSERT_NE(Readback, nullptr);
		const Durin::FRHITextureSubresourceRange Whole{
			Durin::ERHITextureAspect::Color, 0, 1, 0, 1
		};
		CommandList.TransitionTextures(std::array{
			Durin::FRHITextureTransition{DeferredColor, Whole, Durin::ERHIAccess::GraphicsShaderRead, Durin::ERHIAccess::TransferRead},
			Durin::FRHITextureTransition{Readback, Whole, Durin::ERHIAccess::Discard, Durin::ERHIAccess::TransferWrite}
		});
		CommandList.CopyTexture(DeferredColor, Readback, std::array{Durin::FRHITextureCopyRegion{.Extent = {DeferredColor->GetSizeX(), DeferredColor->GetSizeY(), 1}}});
		CommandList.TransitionTextures(std::array{
			Durin::FRHITextureTransition{Readback, Whole, Durin::ERHIAccess::TransferWrite, Durin::ERHIAccess::GraphicsShaderRead},
			Durin::FRHITextureTransition{DeferredColor, Whole, Durin::ERHIAccess::TransferRead, Durin::ERHIAccess::GraphicsShaderRead}
		});
		ASSERT_TRUE(Durin::GDynamicRHI->RHIReadTexture2D(
			CommandList, Readback, 0, 0, *GDeferredDirectionalPixels
		));
	}

	auto MakeQuadRenderData() -> std::unique_ptr<Durin::FStaticMeshRenderData>
	{
		auto Data = std::make_unique<Durin::FStaticMeshRenderData>();
		Data->MaterialSlots = {{"Surface", 0}};
		auto& LOD = Data->LODResources.emplace_back();
		const std::vector<Durin::FVector3f> Positions{
			{-1.0f, -1.0f, 0.0f},
			{1.0f, -1.0f, 0.0f},
			{1.0f, 1.0f, 0.0f},
			{-1.0f, 1.0f, 0.0f}
		};
		LOD.VertexBuffers.PositionVertexBuffer.Init(Positions);
		LOD.VertexBuffers.StaticMeshVertexBuffer.TangentsVertexBuffer.Init(
			std::vector<Durin::FVector3f>(4, {0.0f, 0.0f, 1.0f}),
			std::vector<Durin::FVector4f>(4, {1.0f, 0.0f, 0.0f, 1.0f})
		);
		std::array<std::vector<Durin::FVector2f>, Durin::MaxStaticMeshUVChannels>
			UVs;
		UVs[0] = {{0.0f, 0.0f}, {1.0f, 0.0f}, {1.0f, 1.0f}, {0.0f, 1.0f}};
		LOD.VertexBuffers.StaticMeshVertexBuffer.TexCoordVertexBuffer.Init(
			std::move(UVs), 4, 1
		);
		LOD.VertexBuffers.ColorVertexBuffer.Init(
			std::vector<Durin::FVector4f>(4, Durin::FVector4f(1.0f)), 4
		);
		LOD.IndexBuffer.Init({0, 1, 2, 0, 2, 3});
		LOD.Sections.push_back({.Name = "Surface", .FirstIndex = 0, .IndexCount = 6, .MinVertexIndex = 0, .MaxVertexIndex = 3, .MaterialSlotIndex = 0, .LocalBounds = Durin::FBox({-1.0, -1.0, 0.0}, {1.0, 1.0, 0.0})});
		LOD.LocalBounds = LOD.Sections[0].LocalBounds;
		LOD.NumTexCoords = 1;
		LOD.bHasColorVertexData = true;
		Data->LODVertexFactories.resize(1);
		Data->RecalculateBounds();
		return Data;
	}

	std::vector<Durin::FGPUTimingQueryRHIRef>* GPreparationTimingQueries = nullptr;
	auto CapturePreparationTiming(const Durin::FGPUTimingQueryRHIRef& Query) -> void
	{
		if (GPreparationTimingQueries) GPreparationTimingQueries->push_back(Query);
	}

	auto MakeBoxRenderData() -> std::unique_ptr<Durin::FStaticMeshRenderData>
	{
		auto Data = MakeQuadRenderData();
		auto& LOD = Data->LODResources[0];
		LOD.VertexBuffers.PositionVertexBuffer.Init({
			{-1,-1,-1}, {1,-1,-1}, {1,1,-1}, {-1,1,-1},
			{-1,-1,1}, {1,-1,1}, {1,1,1}, {-1,1,1}});
		LOD.VertexBuffers.StaticMeshVertexBuffer.TangentsVertexBuffer.Init(
			std::vector<Durin::FVector3f>(8, {0,0,1}), std::vector<Durin::FVector4f>(8, {1,0,0,1}));
		std::array<std::vector<Durin::FVector2f>, Durin::MaxStaticMeshUVChannels> UVs;
		UVs[0].resize(8);
		LOD.VertexBuffers.StaticMeshVertexBuffer.TexCoordVertexBuffer.Init(std::move(UVs), 8, 1);
		LOD.VertexBuffers.ColorVertexBuffer.Init(std::vector<Durin::FVector4f>(8, Durin::FVector4f(1)), 8);
		LOD.IndexBuffer.Init({0,2,1,0,3,2,4,5,6,4,6,7,0,1,5,0,5,4,3,7,6,3,6,2,0,4,7,0,7,3,1,2,6,1,6,5});
		LOD.Sections[0].IndexCount = 36;
		LOD.Sections[0].MaxVertexIndex = 7;
		LOD.LocalBounds = Durin::FBox({-1,-1,-1},{1,1,1});
		LOD.Sections[0].LocalBounds = LOD.LocalBounds;
		Data->RecalculateBounds();
		return Data;
	}

	auto MakeMaterial(Durin::EMaterialBlendMode BlendMode, const Durin::FVector3& BaseColor, Durin::EMaterialShadingModel ShadingModel = Durin::EMaterialShadingModel::DefaultLit, const Durin::FVector3& Emissive = Durin::FVector3(0.0), float Opacity = 1.0f, bool bTwoSided = true)
		-> Durin::FMaterialRenderProxyRef
	{
		static uint64 MaterialIndex = 0;
		++MaterialIndex;
		static Durin::FObjectKey RootHandle;
		auto* Root = Durin::Cast<Durin::DMaterial>(Durin::ResolveObjectKey(RootHandle));
		if (!Durin::IsValid(Root))
		{
			Root = Durin::NewObject<Durin::DMaterial>();
			if (!Root || !Durin::Testing::SetStandardMaterialExpressionsForTest(*Root))
			{
				ADD_FAILURE() << "Failed to create the shared variant graph.";
				return {};
			}
			RootHandle = Durin::FObjectKey(Root);
		}
		auto* Material = Durin::NewObject<Durin::DMaterialInstanceConstant>(Durin::GetTransientPackage(), std::format("DirectionalShadowMaterial{}", MaterialIndex));
		Durin::FMaterialPropertyOverrides Overrides;
		Overrides.bOverrideBlendMode = true;
		Overrides.bOverrideShadingModel = true;
		Overrides.bOverrideTwoSided = true;
		Overrides.bOverrideOpacityMaskThreshold = true;
		Overrides.Values.BlendMode = BlendMode;
		Overrides.Values.ShadingModel = ShadingModel;
		Overrides.Values.bTwoSided = bTwoSided;
		Overrides.Values.OpacityMaskThreshold = 0.4f;
		EXPECT_TRUE(Material->SetParentAndPropertyOverrides(Root, Overrides));
		// Recreate the old Unlit color explicitly; the new execution root is EmissiveColor.
		const auto AuthoredEmissive = ShadingModel == Durin::EMaterialShadingModel::Unlit
			? Durin::FVector3(std::clamp(BaseColor.x, 0.0, 1.0), std::clamp(BaseColor.y, 0.0, 1.0), std::clamp(BaseColor.z, 0.0, 1.0)) + Emissive
			: Emissive;
		EXPECT_TRUE(Material->SetVectorParameterValue(
			Durin::AssetForge::Builtins::MaterialParameters::EmissiveName(), AuthoredEmissive));
		EXPECT_TRUE(Material->SetVectorParameterValue(
			Durin::AssetForge::Builtins::MaterialParameters::BaseColorName(), BaseColor));
		if (BlendMode == Durin::EMaterialBlendMode::Translucent)
			EXPECT_TRUE(Material->SetScalarParameterValue(
				Durin::AssetForge::Builtins::MaterialParameters::OpacityName(), Opacity));
		if (BlendMode == Durin::EMaterialBlendMode::Masked)
			EXPECT_TRUE(Material->SetScalarParameterValue(
				Durin::AssetForge::Builtins::MaterialParameters::OpacityMaskName(), 1.0f));
		if (Material->GetMaterialCompileStatus().State
			== Durin::EMaterialCompileState::NeverRequested)
			EXPECT_TRUE(Durin::RequestMaterialRecompile(*Material));
		Durin::DObject* Object = Material;
		Durin::FAssetCompilingManager::Get().FinishCompilationForObjects(
			std::span<Durin::DObject* const>(&Object, 1));
		if (!Material->GetMaterialCompileStatus().IsCurrent()
			|| !Material->GetGameThreadShaderMap())
		{
			ADD_FAILURE() << "Directional-shadow test material compilation failed.";
			return {};
		}
		return Material->GetRenderProxy();
	}

	auto MakeTransform(const FPrimitivePlacement& Placement) -> Durin::FMatrix
	{
		Durin::FMatrix Transform = Durin::Math::TranslationMatrix(Placement.Translation);
		if (Placement.RotationYDegrees != 0.0)
		{
			Transform = Durin::Math::RotateDegrees(
				Transform, Placement.RotationYDegrees, Durin::FVectorConstants::Right);
		}
		if (Placement.RotationZDegrees != 0.0)
		{
			Transform = Durin::Math::RotateDegrees(
				Transform, Placement.RotationZDegrees, Durin::FVectorConstants::Up);
		}
		return Durin::Math::Scale(Transform, Placement.Scale);
	}

	auto CalculateStatistics(std::string Name, const Durin::FByteBuffer& Pixels, const Durin::FViewRenderTelemetry& Telemetry) -> FCaptureStatistics
	{
		FCaptureStatistics Result;
		Result.Name = std::move(Name);
		Result.Hash = Durin::FXxHash128::HashBuffer(Pixels).ToString();
		Result.Telemetry = Telemetry;
		for (size_t Offset = 0; Offset + 3 < Pixels.size(); Offset += 4)
		{
			const unsigned Luminance =
				(static_cast<unsigned>(ByteValue(Pixels[Offset])) * 54u
				 + static_cast<unsigned>(ByteValue(Pixels[Offset + 1])) * 183u
				 + static_cast<unsigned>(ByteValue(Pixels[Offset + 2])) * 19u)
				/ 256u;
			Result.DarkPixels += Luminance < 48u ? 1u : 0u;
			Result.MidPixels += Luminance >= 48u && Luminance < 160u ? 1u : 0u;
			Result.BrightPixels += Luminance >= 160u ? 1u : 0u;
			for (size_t Channel = 0; Channel < 4; ++Channel)
			{
				const uint8 Value = ByteValue(Pixels[Offset + Channel]);
				Result.Minimum[Channel] = std::min(
					Result.Minimum[Channel], Value
				);
				Result.Maximum[Channel] = std::max(
					Result.Maximum[Channel], Value
				);
				Result.Mean[Channel] += Value;
			}
		}
		const double PixelCount = static_cast<double>(Pixels.size() / 4u);
		for (double& Value : Result.Mean)
			Value /= PixelCount;
		return Result;
	}

	auto CountChangedPixels(const Durin::FByteBuffer& First, const Durin::FByteBuffer& Second, uint8 ChannelTolerance)
		-> size_t
	{
		if (First.size() != Second.size()) return SIZE_MAX;
		size_t Changed = 0;
		for (size_t Offset = 0; Offset + 3 < First.size(); Offset += 4)
		{
			bool bChanged = false;
			for (size_t Channel = 0; Channel < 3; ++Channel)
			{
				const int Difference = static_cast<int>(ByteValue(First[Offset + Channel]))
									   - static_cast<int>(ByteValue(Second[Offset + Channel]));
				bChanged |= std::abs(Difference) > ChannelTolerance;
			}
			Changed += bChanged ? 1u : 0u;
		}
		return Changed;
	}

	auto LuminanceAt(const Durin::FByteBuffer& Pixels, uint32 X, uint32 Y) -> int
	{
		const size_t Offset = (static_cast<size_t>(Y) * CaptureWidth + X) * 4u;
		return static_cast<int>((static_cast<unsigned>(ByteValue(Pixels[Offset])) * 54u + static_cast<unsigned>(ByteValue(Pixels[Offset + 1])) * 183u + static_cast<unsigned>(ByteValue(Pixels[Offset + 2])) * 19u) / 256u);
	}

	auto MaximumTransitionWidth(
		const Durin::FByteBuffer& Pixels
	) -> size_t
	{
		size_t Maximum = 0;
		auto MeasureLine = [&](bool bVertical, uint32 Fixed) {
			size_t Run = 0;
			for (uint32 Variable = 0; Variable < CaptureWidth; ++Variable)
			{
				const uint32 X = bVertical ? Fixed : Variable;
				const uint32 Y = bVertical ? Variable : Fixed;
				const int Luminance = LuminanceAt(Pixels, X, Y);
				Run = Luminance >= 48 && Luminance < 160 ? Run + 1u : 0u;
				Maximum = std::max(Maximum, Run);
			}
		};
		for (uint32 Line = 0; Line < CaptureWidth; ++Line)
		{
			MeasureLine(false, Line);
			MeasureLine(true, Line);
		}
		return Maximum;
	}

	auto ShadowDifferenceAt(
		const Durin::FByteBuffer& Enabled,
		const Durin::FByteBuffer& Disabled,
		uint32 X,
		uint32 Y
	) -> int
	{
		const int Reference = LuminanceAt(Disabled, X, Y);
		return Reference >= 160 ? std::max(Reference - LuminanceAt(Enabled, X, Y), 0) : 0;
	}

	auto TransformRadix2(std::complex<double>* Values, size_t Count) -> void
	{
		for (size_t Index = 1, Reversed = 0; Index < Count; ++Index)
		{
			size_t Bit = Count >> 1u;
			for (; (Reversed & Bit) != 0; Bit >>= 1u)
				Reversed ^= Bit;
			Reversed ^= Bit;
			if (Index < Reversed) std::swap(Values[Index], Values[Reversed]);
		}
		for (size_t Length = 2; Length <= Count; Length <<= 1u)
		{
			const double Angle = -2.0 * 3.14159265358979323846
								 / static_cast<double>(Length);
			const std::complex<double> Root(std::cos(Angle), std::sin(Angle));
			for (size_t Start = 0; Start < Count; Start += Length)
			{
				std::complex<double> Weight(1.0, 0.0);
				for (size_t Offset = 0; Offset < Length / 2u; ++Offset)
				{
					const std::complex<double> Even = Values[Start + Offset];
					const std::complex<double> Odd =
						Values[Start + Offset + Length / 2u] * Weight;
					Values[Start + Offset] = Even + Odd;
					Values[Start + Offset + Length / 2u] = Even - Odd;
					Weight *= Root;
				}
			}
		}
	}

	auto CalculateShadowOnlyHighFrequencyFraction(
		const Durin::FByteBuffer& Enabled,
		const Durin::FByteBuffer& Disabled
	) -> double
	{
		constexpr size_t TransformSize = 256;
		constexpr size_t RoiMinimum = 32;
		constexpr size_t RoiMaximum = 225;
		constexpr size_t RoiSize = RoiMaximum - RoiMinimum;
		std::vector<std::complex<double>> Values(
			TransformSize * TransformSize
		);
		double Mean = 0.0;
		for (size_t Y = RoiMinimum; Y < RoiMaximum; ++Y)
			for (size_t X = RoiMinimum; X < RoiMaximum; ++X)
				Mean += ShadowDifferenceAt(Enabled, Disabled, static_cast<uint32>(X), static_cast<uint32>(Y));
		Mean /= static_cast<double>(RoiSize * RoiSize);
		for (size_t Y = 0; Y < RoiSize; ++Y)
			for (size_t X = 0; X < RoiSize; ++X)
				Values[Y * TransformSize + X] =
					static_cast<double>(ShadowDifferenceAt(Enabled, Disabled, static_cast<uint32>(X + RoiMinimum), static_cast<uint32>(Y + RoiMinimum))) - Mean;
		for (size_t Y = 0; Y < TransformSize; ++Y)
			TransformRadix2(Values.data() + Y * TransformSize, TransformSize);
		std::array<std::complex<double>, TransformSize> Column;
		for (size_t X = 0; X < TransformSize; ++X)
		{
			for (size_t Y = 0; Y < TransformSize; ++Y)
				Column[Y] = Values[Y * TransformSize + X];
			TransformRadix2(Column.data(), TransformSize);
			for (size_t Y = 0; Y < TransformSize; ++Y)
				Values[Y * TransformSize + X] = Column[Y];
		}
		double TotalEnergy = 0.0;
		double HighFrequencyEnergy = 0.0;
		for (size_t Y = 0; Y < TransformSize; ++Y)
			for (size_t X = 0; X < TransformSize; ++X)
			{
				const double FrequencyX = static_cast<double>(
					X <= TransformSize / 2u ? X : TransformSize - X
				);
				const double FrequencyY = static_cast<double>(
					Y <= TransformSize / 2u ? Y : TransformSize - Y
				);
				const double Energy = std::norm(Values[Y * TransformSize + X]);
				TotalEnergy += Energy;
				if (std::sqrt(FrequencyX * FrequencyX + FrequencyY * FrequencyY)
						/ static_cast<double>(TransformSize)
					> 0.30)
					HighFrequencyEnergy += Energy;
			}
		return TotalEnergy > 0.0 ? HighFrequencyEnergy / TotalEnergy : 0.0;
	}

	auto WritePpm(const std::filesystem::path& Path, const Durin::FByteBuffer& Pixels) -> void
	{
		std::ofstream Stream(Path, std::ios::binary);
		ASSERT_TRUE(Stream.is_open()) << Path.string();
		Stream << "P6\n"
			   << CaptureWidth << ' ' << CaptureHeight << "\n255\n";
		for (size_t Offset = 0; Offset + 3 < Pixels.size(); Offset += 4)
		{
			Stream.write(reinterpret_cast<const char*>(Pixels.data() + Offset), 3);
		}
		ASSERT_TRUE(Stream.good()) << Path.string();
	}

	auto WriteMetrics(const std::filesystem::path& Path, const std::vector<FCaptureStatistics>& Statistics, const std::array<size_t, 3>& MotionChangedPixels, const std::array<size_t, 2>& Q1EntryMotionChangedPixels, const std::array<double, 3>& ShadowOnlyHighFrequencyFraction, const std::array<size_t, 2>& MediumMotion, const std::array<size_t, 2>& HighMotion) -> void
	{
		std::ofstream Stream(Path);
		ASSERT_TRUE(Stream.is_open()) << Path.string();
		Stream << "{\n  \"schema\": 1,\n  \"captures\": [\n";
		for (size_t Index = 0; Index < Statistics.size(); ++Index)
		{
			const FCaptureStatistics& Value = Statistics[Index];
			Stream << "    {\"name\": \"" << Value.Name << "\", \"xxh128\": \""
				   << Value.Hash << "\", \"dark\": " << Value.DarkPixels
				   << ", \"mid\": " << Value.MidPixels << ", \"bright\": "
				   << Value.BrightPixels << ", \"mean\": [" << std::fixed
				   << std::setprecision(3) << Value.Mean[0] << ", " << Value.Mean[1]
				   << ", " << Value.Mean[2] << ", " << Value.Mean[3]
				   << "], \"shadow\": {\"selectedLights\": "
				   << Value.Telemetry.DirectionalShadow.ShadowSelectedLights << ", \"validViews\": "
				   << Value.Telemetry.DirectionalShadow.ShadowValidReceiverViews << ", \"draws\": "
				   << Value.Telemetry.DirectionalShadow.ShadowSuccessfulDraws << "}}"
				   << (Index + 1 == Statistics.size() ? "\n" : ",\n");
		}
		Stream << "  ],\n  \"motionChangedPixelsAtTolerance2\": ["
			   << MotionChangedPixels[0] << ", " << MotionChangedPixels[1] << ", "
			   << MotionChangedPixels[2] << "],\n"
			   << "  \"q1EntryMotionChangedPixelsAtTolerance2\": ["
			   << Q1EntryMotionChangedPixels[0] << ", "
			   << Q1EntryMotionChangedPixels[1] << "],\n"
			   << "  \"shadowOnlyHighFrequencyFraction\": ["
			   << std::setprecision(9) << ShadowOnlyHighFrequencyFraction[0] << ", "
			   << ShadowOnlyHighFrequencyFraction[1] << ", "
			   << ShadowOnlyHighFrequencyFraction[2] << "],\n"
			   << "  \"mediumMotionChangedPixelsAtTolerance2\": ["
			   << MediumMotion[0] << ", " << MediumMotion[1] << "],\n"
			   << "  \"highMotionChangedPixelsAtTolerance2\": ["
			   << HighMotion[0] << ", " << HighMotion[1] << "]\n}\n";
		ASSERT_TRUE(Stream.good()) << Path.string();
	}
} // namespace

TEST(FDirectionalShadowBaselineVulkanTests, ValidatesShadowBehaviorAndSubTexelMotion)
{
	if (!Durin::GIsGameThreadIdInitialized)
	{
		Durin::GGameThreadId = Durin::FPlatformLTS::GetCurrentThreadId();
		Durin::GIsGameThreadIdInitialized = true;
	}
	ASSERT_EQ(Durin::GDynamicRHI, nullptr);
	Durin::FModuleManager::Get().LoadModule("RenderCore");
	Durin::RHIInit(Durin::Tests::GetVulkanEngineTestInitializationContext());
	ASSERT_NE(Durin::GDynamicRHI, nullptr);
	Durin::InitRenderingThread();
	Durin::FRendererModule Renderer;
	Durin::FModuleTestHarness RendererLifecycle("DirectionalShadowRendererTest");
	RendererLifecycle.Start(Renderer);
	Durin::SetViewRenderTelemetrySink(CaptureTelemetry);
	GReceivedSceneRenderGraphCapture = false;
	Durin::SetSceneRenderGraphCaptureSink(CaptureSceneRenderGraph);

	auto Quad = MakeQuadRenderData();
	auto Box = MakeBoxRenderData();
	Durin::EnqueueRenderCommand("ShadowBaselineCapture",
		[&](Durin::FRHICommandListImmediate& CommandList) {
			++Durin::GRenderFrameCounterRenderThread;
			CommandList.GetExecutor().SubmitBeginFrame();
			CheckCascadeClearIsolation(CommandList);
			CommandList.GetExecutor().SubmitEndFrame();
			ASSERT_TRUE(Quad->InitResources(CommandList));
			ASSERT_TRUE(Box->InitResources(CommandList));
		}
	);
	Durin::FlushRenderingCommands();
	auto Opaque = MakeMaterial(
		Durin::EMaterialBlendMode::Opaque, {0.72, 0.72, 0.72}
	);
	auto SingleSided = MakeMaterial(Durin::EMaterialBlendMode::Opaque, {0.72, 0.72, 0.72},
		Durin::EMaterialShadingModel::DefaultLit, Durin::FVector3(0), 1.0f, false);
	auto Masked = MakeMaterial(
		Durin::EMaterialBlendMode::Masked, {0.72, 0.72, 0.72}
	);

	std::vector<FFixture> Fixtures{
		{"q0_planar_acne_valid",
		 {{.Translation = {0.0, 0.0, 0.4}, .Scale = {0.82, 0.82, 1.0}}}},
		{"q0_sloped_acne_valid",
		 {{.Translation = {0.0, 0.0, 0.4}, .Scale = {0.75, 0.75, 1.0}, .RotationYDegrees = 28.0}}},
		{"q0_contact_detachment_valid",
		 {{.Translation = {0.0, 0.0, 0.4}, .Scale = {0.82, 0.82, 1.0}},
		  {.Translation = {-0.18, 0.08, 0.52}, .Scale = {0.22, 0.18, 1.0}}}},
		{"q0_modular_seam_valid",
		 {{.Translation = {-0.4, 0.0, 0.4}, .Scale = {0.4, 0.8, 1.0}},
		  {.Translation = {0.4, 0.0, 0.4}, .Scale = {0.4, 0.8, 1.0}},
		  {.Translation = {0.0, 0.08, 0.65}, .Scale = {0.3, 0.18, 1.0}}}},
		{"q0_modular_gap_defective",
		 {{.Translation = {-0.42, 0.0, 0.4}, .Scale = {0.38, 0.8, 1.0}},
		  {.Translation = {0.42, 0.0, 0.4}, .Scale = {0.38, 0.8, 1.0}},
		  {.Translation = {0.0, 0.08, 0.65}, .Scale = {0.3, 0.18, 1.0}}}},
		{"q0_grazing_angle_valid",
		 {{.Translation = {0.0, 0.0, 0.4}, .Scale = {0.82, 0.82, 1.0}},
		  {.Translation = {-0.18, 0.08, 0.65}, .Scale = {0.22, 0.18, 1.0}}},
		 {0.995, 0.0, -0.1}},
		{"q0_masked_coverage_valid",
		 {{.Translation = {0.0, 0.0, 0.4}, .Scale = {0.82, 0.82, 1.0}},
		  {.Translation = {-0.18, 0.08, 0.65}, .Scale = {0.22, 0.18, 1.0}, .bMasked = true}}},
		{"q0_opaque_coverage_reference",
		 {{.Translation = {0.0, 0.0, 0.4}, .Scale = {0.82, 0.82, 1.0}},
		  {.Translation = {-0.18, 0.08, 0.65}, .Scale = {0.22, 0.18, 1.0}}}},
		{"q0_shadow_disabled_reference",
		 {{.Translation = {0.0, 0.0, 0.4}, .Scale = {0.82, 0.82, 1.0}},
		  {.Translation = {-0.18, 0.08, 0.52}, .Scale = {0.22, 0.18, 1.0}}},
		 {0.35, 0.2, -1.0},
		 0.0,
		 false},
		{"q0_motion_translate_00",
		 {{.Translation = {-0.4, 0.0, 0.4}, .Scale = {0.4, 0.8, 1.0}},
		  {.Translation = {0.4, 0.0, 0.4}, .Scale = {0.4, 0.8, 1.0}},
		  {.Translation = {0.0, 0.08, 0.65}, .Scale = {0.3, 0.18, 1.0}}}},
		{"q0_motion_translate_01",
		 {{.Translation = {-0.4, 0.0, 0.4}, .Scale = {0.4, 0.8, 1.0}},
		  {.Translation = {0.4, 0.0, 0.4}, .Scale = {0.4, 0.8, 1.0}},
		  {.Translation = {0.0, 0.08, 0.65}, .Scale = {0.3, 0.18, 1.0}}},
		 {0.35, 0.2, -1.0},
		 0.000244140625},
		{"q0_motion_translate_02",
		 {{.Translation = {-0.4, 0.0, 0.4}, .Scale = {0.4, 0.8, 1.0}},
		  {.Translation = {0.4, 0.0, 0.4}, .Scale = {0.4, 0.8, 1.0}},
		  {.Translation = {0.0, 0.08, 0.65}, .Scale = {0.3, 0.18, 1.0}}},
		 {0.35, 0.2, -1.0},
		 0.00048828125},
		{"q0_motion_light_01",
		 {{.Translation = {-0.4, 0.0, 0.4}, .Scale = {0.4, 0.8, 1.0}},
		  {.Translation = {0.4, 0.0, 0.4}, .Scale = {0.4, 0.8, 1.0}},
		  {.Translation = {0.0, 0.08, 0.65}, .Scale = {0.3, 0.18, 1.0}}},
		 {0.3505, 0.2, -1.0}},
		{.Name = "q0_diagnostic_depth_coverage",
		 .Primitives = {{{0.0, 0.0, 0.4}, {0.82, 0.82, 1.0}}, {{-0.18, 0.08, 0.52}, {0.22, 0.18, 1.0}}},
		 .DiagnosticMode = Durin::EDirectionalShadowDiagnosticMode::ShadowDepthCoverage},
		{.Name = "q0_diagnostic_receiver_unbiased",
		 .Primitives = {{{0.0, 0.0, 0.4}, {0.82, 0.82, 1.0}}, {{-0.18, 0.08, 0.52}, {0.22, 0.18, 1.0}}},
		 .DiagnosticMode = Durin::EDirectionalShadowDiagnosticMode::ReceiverUnbiased},
		{.Name = "q0_diagnostic_receiver_biased",
		 .Primitives = {{{0.0, 0.0, 0.4}, {0.82, 0.82, 1.0}}, {{-0.18, 0.08, 0.52}, {0.22, 0.18, 1.0}}},
		 .DiagnosticMode = Durin::EDirectionalShadowDiagnosticMode::ReceiverBiased},
		{.Name = "q0_diagnostic_normal_offset",
		 .Primitives = {{{0.0, 0.0, 0.4}, {0.82, 0.82, 1.0}}, {{-0.18, 0.08, 0.52}, {0.22, 0.18, 1.0}}},
		 .DiagnosticMode = Durin::EDirectionalShadowDiagnosticMode::ReceiverNormalOffset},
		{.Name = "q0_diagnostic_texel_grid",
		 .Primitives = {{{0.0, 0.0, 0.4}, {0.82, 0.82, 1.0}}, {{-0.18, 0.08, 0.52}, {0.22, 0.18, 1.0}}},
		 .DiagnosticMode = Durin::EDirectionalShadowDiagnosticMode::TexelGrid},
		{.Name = "q0_diagnostic_bias_contributions",
		 .Primitives = {{{0.0, 0.0, 0.4}, {0.82, 0.82, 1.0}}, {{-0.18, 0.08, 0.52}, {0.22, 0.18, 1.0}}},
		 .DiagnosticMode = Durin::EDirectionalShadowDiagnosticMode::BiasContributions},
		{.Name = "q0_diagnostic_classification",
		 .Primitives = {{{0.0, 0.0, 0.4}, {0.82, 0.82, 1.0}}, {{-0.18, 0.08, 0.52}, {0.22, 0.18, 1.0}}},
		 .DiagnosticMode = Durin::EDirectionalShadowDiagnosticMode::Classification},
		{.Name = "q0_diagnostic_disabled_reference",
		 .Primitives = {{{0.0, 0.0, 0.4}, {0.82, 0.82, 1.0}}, {{-0.18, 0.08, 0.52}, {0.22, 0.18, 1.0}}},
		 .bCastShadows = false,
		 .DiagnosticMode = Durin::EDirectionalShadowDiagnosticMode::Classification},
		{.Name = "q0_unlit_reference",
		 .Primitives = {{{0.0, 0.0, 0.4}, {0.82, 0.82, 1.0}}, {{-0.18, 0.08, 0.52}, {0.22, 0.18, 1.0}}},
		 .RenderMode = Durin::ERenderMode::Unlit},
		{.Name = "q0_diagnostic_unlit_reference",
		 .Primitives = {{{0.0, 0.0, 0.4}, {0.82, 0.82, 1.0}}, {{-0.18, 0.08, 0.52}, {0.22, 0.18, 1.0}}},
		 .DiagnosticMode = Durin::EDirectionalShadowDiagnosticMode::Classification,
		 .RenderMode = Durin::ERenderMode::Unlit},
		// Q1 entry captures stay after every Q0 index to preserve baseline identity.
		{.Name = "q1_edge_staircase_low",
		 .Primitives = {{{0.0, 0.0, 0.4}, {0.9, 0.9, 1.0}}, {{0.0, 0.0, 0.64}, {0.58, 0.18, 1.0}, 0.0, 17.0}}},
		{.Name = "q1_diagonal_silhouette_low",
		 .Primitives = {{{0.0, 0.0, 0.4}, {0.9, 0.9, 1.0}}, {{-0.08, 0.04, 0.64}, {0.46, 0.22, 1.0}, 0.0, 43.0}}},
		{.Name = "q1_thin_caster_low",
		 .Primitives = {{{0.0, 0.0, 0.4}, {0.9, 0.9, 1.0}}, {{-0.12, 0.02, 0.64}, {0.018, 0.62, 1.0}, 0.0, 11.0}}},
		{.Name = "q1_masked_cutout_low",
		 .Primitives = {{{0.0, 0.0, 0.4}, {0.9, 0.9, 1.0}}, {{-0.28, 0.0, 0.64}, {0.12, 0.55, 1.0}, 0.0, 0.0, true}, {{0.28, 0.0, 0.64}, {0.12, 0.55, 1.0}, 0.0, 0.0, true}, {{0.0, 0.36, 0.64}, {0.16, 0.10, 1.0}, 0.0, 0.0, true}, {{0.0, -0.36, 0.64}, {0.16, 0.10, 1.0}, 0.0, 0.0, true}}},
		{.Name = "q1_guard_boundary_low",
		 .Primitives = {{{0.0, 0.0, 0.4}, {0.98, 0.9, 1.0}}, {{0.91, 0.0, 0.64}, {0.055, 0.55, 1.0}, 0.0, 7.0}}},
		{.Name = "q1_motion_subpixel_00_low",
		 .Primitives = {{{0.0, 0.0, 0.4}, {0.9, 0.9, 1.0}}, {{0.0, 0.0, 0.64}, {0.58, 0.18, 1.0}, 0.0, 17.0}}},
		{.Name = "q1_motion_subpixel_01_low",
		 .Primitives = {{{0.0, 0.0, 0.4}, {0.9, 0.9, 1.0}}, {{0.0, 0.0, 0.64}, {0.58, 0.18, 1.0}, 0.0, 17.0}},
		 .CameraTranslationX = 0.0001220703125},
		{.Name = "q1_motion_light_01_low",
		 .Primitives = {{{0.0, 0.0, 0.4}, {0.9, 0.9, 1.0}}, {{0.0, 0.0, 0.64}, {0.58, 0.18, 1.0}, 0.0, 17.0}},
		 .LightDirection = {0.35025, 0.2, -1.0}},
		{.Name = "q1_edge_staircase_shadow_disabled",
		 .Primitives = {{{0.0, 0.0, 0.4}, {0.9, 0.9, 1.0}}, {{0.0, 0.0, 0.64}, {0.58, 0.18, 1.0}, 0.0, 17.0}},
		 .bCastShadows = false}
	};
	constexpr size_t LowFixtureCount = 31u;
	constexpr std::array<size_t, 21> ParityFixtureIndices{
		0u, 1u, 2u, 3u, 4u, 5u, 6u, 7u, 8u, 9u, 10u, 11u, 12u,
		23u, 24u, 25u, 26u, 27u, 28u, 29u, 30u
	};
	auto AppendTierParity = [&](Durin::EDirectionalShadowFilterQuality Quality,
								std::string_view Suffix) {
		for (const size_t SourceIndex : ParityFixtureIndices)
		{
			FFixture Copy = Fixtures[SourceIndex];
			if (Copy.Name.ends_with("_low"))
				Copy.Name.erase(Copy.Name.size() - 4u);
			Copy.Name += Suffix;
			Copy.FilterQuality = Quality;
			Fixtures.push_back(std::move(Copy));
		}
	};
	const size_t MediumParityStart = Fixtures.size();
	AppendTierParity(
		Durin::EDirectionalShadowFilterQuality::Medium, "_medium"
	);
	const size_t HighParityStart = Fixtures.size();
	AppendTierParity(
		Durin::EDirectionalShadowFilterQuality::High, "_high"
	);
	for (const auto [Quality, Suffix] : std::array{
			 std::pair{Durin::EDirectionalShadowFilterQuality::Medium, std::string_view{"medium"}},
			 std::pair{Durin::EDirectionalShadowFilterQuality::High, std::string_view{"high"}}
		 })
	{
		for (const auto [Mode, ModeName] : std::array{
				 std::pair{Durin::EDirectionalShadowDiagnosticMode::FilterFootprint, std::string_view{"footprint"}},
				 std::pair{Durin::EDirectionalShadowDiagnosticMode::FilterTapValidity, std::string_view{"tap_validity"}},
				 std::pair{Durin::EDirectionalShadowDiagnosticMode::FilterDifference, std::string_view{"difference"}}
			 })
		{
			FFixture Diagnostic = Fixtures[27u];
			Diagnostic.Name = std::format(
				"q1_diagnostic_{}_{}", ModeName, Suffix
			);
			Diagnostic.DiagnosticMode = Mode;
			Diagnostic.FilterQuality = Quality;
			Fixtures.push_back(std::move(Diagnostic));
		}
	}
	const size_t CascadeFixtureStart = Fixtures.size();
	Fixtures.push_back({.Name = "q2_cascades_index_perspective", .Primitives = {{{24.0, 0.0, 0.0}, {7.0, 7.0, 1.0}, 90.0}, {{22.0, 0.5, 0.0}, {2.0, 2.0, 1.0}, 90.0}}, .LightDirection = {-1.0, 0.2, -0.25}, .DiagnosticMode = Durin::EDirectionalShadowDiagnosticMode::CascadeIndex, .FilterQuality = Durin::EDirectionalShadowFilterQuality::Medium, .Candidate = Durin::EDirectionalShadowCandidate::ThreeCascades, .bPerspective = true});
	const std::filesystem::path OutputDirectory =
		Durin::Testing::CreateTestFixtureDirectory("DirectionalShadowQ0Baseline");
	const auto CascadeFixture = Fixtures.back();
	// A back-lit receiver has no directional BRDF contribution, but shadow
	// diagnostics must still show coverage rather than take the lighting shortcut.
	const size_t BacklitFixtureStart = Fixtures.size();
	for (const auto Quality : {Durin::EDirectionalShadowFilterQuality::Low,
		Durin::EDirectionalShadowFilterQuality::Medium,
		Durin::EDirectionalShadowFilterQuality::High})
	{
		for (uint32 Variant = 0; Variant < 3; ++Variant)
		{
			auto Fixture = Fixtures[2];
			Fixture.Name = std::format("pcf_backlit_{}_{}", static_cast<uint32>(Quality), Variant);
			Fixture.LightDirection = {0.35, 0.2, 1.0};
			Fixture.FilterQuality = Quality;
			Fixture.bCastShadows = Variant != 0;
			Fixture.DiagnosticMode = Variant == 2
				? Durin::EDirectionalShadowDiagnosticMode::ShadowDepthCoverage
				: Durin::EDirectionalShadowDiagnosticMode::Lit;
			Fixtures.push_back(std::move(Fixture));
		}
	}
	const size_t BacklitFixtureEnd = Fixtures.size();
	const size_t RecordingParityStart = Fixtures.size();
	for (const char* Policy : {"immediate", "serial", "parallel"})
	{
		auto Fixture = CascadeFixture;
		Fixture.Name = std::format("cascades_recording_{}", Policy);
		Fixture.DiagnosticMode = Durin::EDirectionalShadowDiagnosticMode::Lit;
		Fixture.RecordingPolicy = Policy;
		// Populate the far cascade as well as the near/middle layers. Include
		// reversed winding and masked fragments in the native depth comparison.
		Fixture.Primitives.push_back({.Translation = {160.0, 30.0, 0.0},
			.Scale = {-15.0, 15.0, 1.0}, .RotationYDegrees = 90.0});
		Fixture.Primitives.push_back({.Translation = {158.0, 35.0, 0.0},
			.Scale = {5.0, 5.0, 1.0}, .RotationYDegrees = 90.0, .bMasked = true});
		Fixtures.push_back(std::move(Fixture));
	}
	std::vector<Durin::FByteBuffer> Captures;
	// Reuse the same renderer while shrinking, changing only distance, and
	// restoring the target size to exercise runtime resource replacement.
	for (const auto [Resolution, Distance] : std::array{
		std::pair{1024u, 128.0}, std::pair{1024u, 64.0},
		std::pair{512u, 64.0}, std::pair{2048u, 256.0}})
	{
		auto Fixture = CascadeFixture;
		Fixture.Name = std::format("cascades_config_{}_{}", Resolution, Distance);
		Fixture.ShadowResolution = Resolution;
		Fixture.ShadowDistance = Distance;
		Fixtures.push_back(std::move(Fixture));
	}
	const size_t SlopedReference = Fixtures.size();
	auto SlopedFloor = Fixtures[1];
	SlopedFloor.Name += "_unshadowed";
	SlopedFloor.bCastShadows = false;
	Fixtures.push_back(SlopedFloor);
	const size_t WallFoot = Fixtures.size();
	// Top-down orthographic view. The vertical wall spans z=[0.3, 0.7]
	// and meets the floor just left of the center pixel. Its shadow falls to +X.
	FFixture WallFloor{.Name = "wall_floor_contact",
		.Primitives = {{{0.0, 0.0, 0.3}, {0.88, 0.88, 1.0}},
			{{-0.0055, 0.0, 0.5}, {0.2, 0.7, 1.0}, -90.0}},
		.LightDirection = {1.0, 0.0, -1.0},
		.FilterQuality = Durin::EDirectionalShadowFilterQuality::Medium,
		.bEnableFXAA = false};
	Fixtures.push_back(WallFloor);
	WallFloor.Name += "_unshadowed";
	WallFloor.bCastShadows = false;
	Fixtures.push_back(WallFloor);
	const size_t ClosedWallFoot = Fixtures.size();
	// The first floor pixel is just beyond the box's shadow-side face.
	// Only the light-facing face gives the receiver the full wall thickness.
	auto ClosedWall = Fixtures[WallFoot];
	ClosedWall.Name = "single_sided_closed_wall";
	ClosedWall.Primitives[1] = {.Translation = {-0.0508, 0.0, 0.5},
		.Scale = {0.05, 0.7, 0.2}, .bSingleSidedBox = true};
	Fixtures.push_back(ClosedWall);
	ClosedWall.Name += "_unshadowed";
	ClosedWall.bCastShadows = false;
	Fixtures.push_back(ClosedWall);
	const size_t OffCameraStart = Fixtures.size();
	for (auto Candidate : {Durin::EDirectionalShadowCandidate::SingleMap, Durin::EDirectionalShadowCandidate::ThreeCascades})
	{
		FFixture Receiver{.Name = std::format("off_camera_receiver_{}", static_cast<unsigned>(Candidate)),
			.Primitives = {{{24.0, 0.0, 0.0}, {8.0, 8.0, 1.0}, 90.0}},
			.LightDirection = {6.0, -14.0, 0.0}, .FilterQuality = Durin::EDirectionalShadowFilterQuality::Medium, .Candidate = Candidate, .bPerspective = true,
			.ShadowDistance = 60.0, .bCullCamera = true};
		Fixtures.push_back(Receiver);
		Receiver.Name += "_with_caster";
		Receiver.Primitives.push_back({{18.0, 14.0, 0.0}, {2.0, 2.0, 1.0}, 90.0});
		Fixtures.push_back(std::move(Receiver));
	}
	const size_t FailedCascade = Fixtures.size();
	auto Failed = Fixtures.back();
	Failed.Name = "cascades_missing_last_layer";
	Failed.bFailLastCascade = true;
	Fixtures.push_back(Failed);
	Failed.Name = "cascades_missing_last_layer_unshadowed_reference";
	Failed.bFailLastCascade = false;
	Failed.bCastShadows = false;
	Fixtures.push_back(Failed);
	std::vector<std::array<Durin::FByteBuffer, Durin::DirectionalShadowCascadeCount>> DepthCaptures;
	std::vector<FCaptureStatistics> Statistics;
	Captures.reserve(Fixtures.size());
	Statistics.reserve(Fixtures.size());

	for (const FFixture& Fixture : Fixtures)
	{
		SCOPED_TRACE(Fixture.Name);
		const FScopedShadowRecordingPolicy RecordingPolicy(Fixture.RecordingPolicy);
		Durin::FSceneTestOwner SceneOwner;
		Durin::FScene& Scene = *SceneOwner;
		for (size_t Index = 0; Index < Fixture.Primitives.size(); ++Index)
		{
			const FPrimitivePlacement& Placement = Fixture.Primitives[Index];
			auto Material = Placement.bMasked ? Masked : Opaque;
			if (Placement.bSingleSidedBox) Material = SingleSided;
			Durin::FSceneInterfaceTestAccess::ReplacePrimitiveProxy(Scene, Durin::FPrimitiveComponentId(Index + 1),
				std::make_unique<Durin::FStaticMeshSceneProxy>(Placement.bSingleSidedBox ? Box.get() : Quad.get(),
					std::vector<Durin::FMaterialRenderProxyRef>{Material}), MakeTransform(Placement));
		}
		Durin::FDirectionalLightSceneData Directional;
		Directional.Direction = Fixture.LightDirection;
		Directional.Color = {1.0f, 1.0f, 1.0f};
		Directional.Intensity = 3.0f;
		Directional.bCastShadows = Fixture.bCastShadows;
		PublishLightForTest<Durin::FDirectionalLightSceneProxy>(
			Scene, Durin::FLightComponentId(100), Directional);
		Durin::FlushRenderingCommands();

		auto Pixels = std::make_shared<Durin::FByteBuffer>();
		std::array<Durin::FByteBuffer, Durin::DirectionalShadowCascadeCount> DepthLayers;
		GDepthLayerCapture = std::string_view(Fixture.RecordingPolicy) == "auto" ? nullptr : &DepthLayers;
		GExpectedShadowResolution = Fixture.ShadowResolution;
		Durin::SetShadowDepthCaptureSink(+[](Durin::FRHICommandListImmediate& Commands, Durin::FRHITexture* Depth, uint32 Count) {
				ASSERT_EQ(Depth->GetSizeX(), GExpectedShadowResolution);
				ASSERT_EQ(Depth->GetSizeY(), GExpectedShadowResolution);
				ASSERT_EQ(Depth->GetArraySize(), Durin::DirectionalShadowCascadeCount);
				if (!GDepthLayerCapture) return;
				ASSERT_EQ(Count, Durin::DirectionalShadowCascadeCount);
				for (uint32 Layer = 0; Layer < Count; ++Layer)
					Durin::Tests::ReadGeometryTexture(Commands, Depth, (*GDepthLayerCapture)[Layer], true, Layer);
			});
		CaptureReadyShadowFrame(Renderer,
			[&Renderer, &Scene, &Fixture, Pixels](
				Durin::FRHICommandListImmediate& CommandList, const auto& RenderReadyView
			) {
				const auto Desc = Durin::FRHITextureCreateDesc::Create2D(
									  Fixture.Name.c_str(), CaptureWidth, CaptureHeight,
									  Durin::EPixelFormat::SRGBA8_UNORM
				)
									  .SetFlags(Durin::ETextureCreateFlags::RenderTargetable | Durin::ETextureCreateFlags::ShaderResource | Durin::ETextureCreateFlags::CPUReadback);
				Durin::FTextureRHIRef Target =
					Durin::GDynamicRHI->RHICreateTexture(CommandList, Desc);
				ASSERT_NE(Target, nullptr);
				Durin::FSceneViewInitOptions View;
				View.ViewLocation = {Fixture.CameraTranslationX, 0.0, 0.0};
				View.ViewMatrix = Durin::Math::TranslationMatrix(
					Durin::FVector3(-Fixture.CameraTranslationX, 0.0, 0.0));
				if (Fixture.bPerspective)
				{
					const double YScale = 1.0 / std::tan(Durin::Math::DegreesToRadians(60.0) * 0.5);
					constexpr double NearClip = 1.0;
					constexpr double FarClip = 300.0;
					View.ProjectionMatrix = Durin::FMatrix(0.0);
					View.ProjectionMatrix[1][0] = YScale;
					View.ProjectionMatrix[2][1] = -YScale;
					View.ProjectionMatrix[0][2] =
						FarClip / (FarClip - NearClip);
					View.ProjectionMatrix[3][2] =
						-NearClip * FarClip / (FarClip - NearClip);
					View.ProjectionMatrix[0][3] = 1.0;
				}
				else
				{
					View.ProjectionMatrix = Durin::FMatrix(1.0);
					View.ProjectionMatrix[2][2] = -1.0;
					View.ProjectionMatrix[3][2] = 1.0;
				}
				View.UnconstrainedViewRect.Width = CaptureWidth;
				View.UnconstrainedViewRect.Height = CaptureHeight;
				View.Settings.Mode.RenderMode = Fixture.RenderMode;
				View.Settings.PostProcess.bEnableFXAA = Fixture.bEnableFXAA;
				View.Settings.Mode.VisibilityMode = Fixture.bCullCamera
					? Durin::EViewVisibilityMode::Normal : Durin::EViewVisibilityMode::FrustumCullingDisabled;
				View.Settings.DirectionalShadow.DiagnosticMode =
					Fixture.DiagnosticMode;
				View.Settings.DirectionalShadow.FilterQuality =
					Fixture.FilterQuality;
				View.Settings.DirectionalShadow.Candidate = Fixture.Candidate;
				View.Settings.DirectionalShadow.Resolution = Fixture.ShadowResolution;
				View.Settings.DirectionalShadow.MaxDistance = Fixture.ShadowDistance;
				// Contact-shadow supplement stays off for the shadow-map-only baseline.
				View.Settings.DirectionalShadow.bEnableContactShadows = false;
				Durin::FRendererQualificationPolicy Policy;
				if (Fixture.bFailLastCascade) Policy.RasterFailure = Durin::ESceneRasterFailure::DirectionalShadow;
				if (Fixture.bCullCamera && Fixture.bCastShadows)
					Policy.ObserveAdmittedDraws = [&](const Durin::FSceneRenderPlan& Plan) {
						const auto& Camera = Plan.Receiver.StaticMeshes;
						ASSERT_EQ(Camera.GetNumSections(), 1u);
						EXPECT_EQ(Camera.GetPrimitive(Camera.GetDraw(0))->PrimitiveId.Value, 1u);
						ASSERT_TRUE(Plan.DirectionalShadow);
						bool FoundCaster = false;
						for (const auto& Cascade : Plan.DirectionalShadow->StaticMeshes)
							for (uint32 Index = 0; Index < Cascade.GetNumSections(); ++Index)
								FoundCaster |= Cascade.GetPrimitive(Cascade.GetDraw(Index))->PrimitiveId.Value == 2u;
						EXPECT_EQ(FoundCaster, Fixture.Primitives.size() == 2);
					};
				Durin::FScopedRendererQualificationPolicy Observe(Policy);
				if (!RenderReadyView(Durin::FSceneViewFamily(&Scene, View), Target)) return;
				ASSERT_TRUE(Durin::GDynamicRHI->RHIReadTexture2D(
					CommandList, Target, 0, 0, *Pixels
				));
			}
		);
		ASSERT_EQ(Pixels->size(), static_cast<size_t>(CaptureWidth) * CaptureHeight * 4u);
		Durin::SetShadowDepthCaptureSink(nullptr);
		GDepthLayerCapture = nullptr;
		if (std::string_view(Fixture.RecordingPolicy) != "auto") DepthCaptures.push_back(std::move(DepthLayers));
		const auto CheckDeferredShadowSlot = [&](std::string_view Name, uint32 Layers) {
			const auto& Capture = GLastSceneRenderGraphCapture;
			const auto Texture = std::ranges::find(Capture.Resources, Name, &Durin::FRDGResourceCapture::Name);
			const auto Lighting = std::ranges::find(Capture.Passes, "Scene.ProductionDeferred", &Durin::FRDGPassCapture::Name);
			ASSERT_NE(Texture, Capture.Resources.end()) << Name;
			ASSERT_NE(Lighting, Capture.Passes.end());
			const Durin::FRHITextureSubresourceRange Range{Durin::ERHITextureAspect::Depth, 0, 1, 0, Layers};
			EXPECT_EQ(std::ranges::count_if(Capture.Parameters, [&](const auto& Slot) {
				return Slot.PassDeclarationIndex == Lighting->DeclarationIndex && Slot.ResourceId == Texture->ResourceId
					&& Slot.ShaderBindingName == "DirectionalShadowTexture" && Slot.Kind == Durin::ERDGParameterMemberKind::TextureSRV
					&& Slot.TextureRange == Range && Slot.Access == Durin::ERHIAccess::GraphicsShaderRead;
			}), 1) << Name;
		};
		if (Fixture.RenderMode == Durin::ERenderMode::Unlit && Fixture.DiagnosticMode == Durin::EDirectionalShadowDiagnosticMode::Lit)
		{
			EXPECT_EQ(GLastTelemetry.DirectionalShadow.ShadowSelectedLights, 0u);
			EXPECT_EQ(GLastTelemetry.DirectionalShadow.ShadowSceneTraversals, 0u);
			EXPECT_EQ(GLastTelemetry.DirectionalShadow.ShadowCascadeCount, 0u);
			EXPECT_EQ(GLastTelemetry.DirectionalShadow.ShadowTargetLogicalBytes, 0u);
			EXPECT_EQ(GLastTelemetry.DirectionalShadow.ShadowSuccessfulDraws, 0u);
			EXPECT_GT(GLastTelemetry.StaticMesh.StaticMeshSuccessfulDraws, 0u);
		}
		else if (Fixture.bFailLastCascade)
		{
			EXPECT_EQ(GLastTelemetry.DirectionalShadow.ShadowSuccessfulDraws, 0u);
			EXPECT_EQ(std::ranges::find(GLastSceneRenderGraphCapture.Resources, "Scene.DirectionalShadow",
				&Durin::FRDGResourceCapture::Name), GLastSceneRenderGraphCapture.Resources.end());
			CheckDeferredShadowSlot("Scene.Default.ShadowArray", 3);
		}
		else if (Fixture.bCastShadows)
		{
			ASSERT_TRUE(GReceivedSceneRenderGraphCapture);
			if (Fixture.RenderMode == Durin::ERenderMode::Lit)
				CheckDeferredShadowSlot("Scene.DirectionalShadow", Durin::DirectionalShadowCascadeCount);
			uint32 CoveredLayers = 0;
			for (const auto& Parameter : GLastSceneRenderGraphCapture.Parameters)
			{
				if (!Parameter.FieldPath.ends_with(".RenderTargets.DepthStencil")) continue;
				const auto& Passes = GLastSceneRenderGraphCapture.Passes;
				const auto Raster = std::ranges::find(Passes, Parameter.PassDeclarationIndex, &Durin::FRDGPassCapture::DeclarationIndex);
				ASSERT_NE(Raster, Passes.end());
				if (!Raster->Name.starts_with("Scene.DirectionalShadow.Cascade")) continue;
				ASSERT_TRUE(Parameter.bPresent);
				EXPECT_EQ(Parameter.Access, Durin::ERHIAccess::DepthStencilReadWrite);
				EXPECT_EQ(Parameter.LoadAction, Durin::ERHIRenderTargetLoadAction::Clear);
				EXPECT_EQ(Parameter.StoreAction, Durin::ERHIRenderTargetStoreAction::Store);
				EXPECT_FALSE(Parameter.bPassManagedTransition);
				EXPECT_EQ(Parameter.TextureRange.NumArrayLayers, 1u);
				EXPECT_EQ(Parameter.TextureRange.FirstMip, 0u);
				EXPECT_EQ(Parameter.TextureRange.NumMips, 1u);
				EXPECT_EQ(Parameter.TextureRange.Aspects, Durin::ERHITextureAspect::Depth);
				EXPECT_TRUE(Raster->bRaster && Raster->bRasterBegin && Raster->bRasterEnd);
				for (uint32 Layer = Parameter.TextureRange.FirstArrayLayer;
					Layer < Parameter.TextureRange.FirstArrayLayer + Parameter.TextureRange.NumArrayLayers; ++Layer)
				{
					ASSERT_LT(Layer, Durin::DirectionalShadowCascadeCount);
					EXPECT_EQ(CoveredLayers & (1u << Layer), 0u);
					CoveredLayers |= 1u << Layer;
				}
			}
			EXPECT_EQ(CoveredLayers, (1u << GLastTelemetry.DirectionalShadow.ShadowCascadeCount) - 1u);
			const std::string_view Policy = Fixture.RecordingPolicy;
			if (Policy != "auto")
			{
				// Parallel recording may execute inline. Check the cascade passes
				// here and compare their depth layers and final color below.
				const auto CascadePasses = std::ranges::count_if(GLastSceneRenderGraphCapture.Passes,
					[](const auto& Pass) { return Pass.Name.starts_with("Scene.DirectionalShadow.Cascade"); });
				EXPECT_EQ(CascadePasses, GLastTelemetry.DirectionalShadow.ShadowCascadeCount);
				const auto& Capture = GLastSceneRenderGraphCapture;
				const auto Array = std::ranges::find(Capture.Resources, "Scene.DirectionalShadow", &Durin::FRDGResourceCapture::Name);
				ASSERT_NE(Array, Capture.Resources.end());
				const auto Receiver = std::ranges::find(Capture.Passes, "Scene.ProductionDeferred", &Durin::FRDGPassCapture::Name);
				ASSERT_NE(Receiver, Capture.Passes.end());
				for (uint32 Cascade = 0; Cascade < CascadePasses; ++Cascade)
				{
					const auto Producer = std::ranges::find(Capture.Passes,
						std::format("Scene.DirectionalShadow.Cascade{}", Cascade), &Durin::FRDGPassCapture::Name);
					ASSERT_NE(Producer, Capture.Passes.end());
					const auto Write = std::ranges::find_if(Capture.Uses, [&](const auto& Use) {
						return Use.ResourceId == Array->ResourceId && Use.PassDeclarationIndex == Producer->DeclarationIndex
							&& Use.TextureRange.FirstArrayLayer == Cascade && Use.Access == Durin::ERHIAccess::DepthStencilReadWrite;
					});
					ASSERT_NE(Write, Capture.Uses.end());
					EXPECT_TRUE(std::ranges::any_of(Capture.Uses, [&](const auto& Use) {
						return Use.ResourceId == Array->ResourceId && Use.PassDeclarationIndex == Receiver->DeclarationIndex
							&& Use.TextureRange.FirstArrayLayer == Cascade && Use.Version == Write->Version
							&& Use.Access == Durin::ERHIAccess::GraphicsShaderRead;
					})) << Cascade;
				}
			}
			EXPECT_EQ(GLastTelemetry.DirectionalShadow.ShadowSelectedLights, 1u);
			EXPECT_EQ(GLastTelemetry.DirectionalShadow.ShadowValidReceiverViews, 1u);
			EXPECT_GT(GLastTelemetry.DirectionalShadow.ShadowSuccessfulDraws, 0u);
			EXPECT_EQ(GLastTelemetry.DirectionalShadow.ShadowDiagnosticViews[static_cast<size_t>(Fixture.DiagnosticMode)], 1u);
			EXPECT_EQ(GLastTelemetry.DirectionalShadow.ShadowQualityViews[static_cast<size_t>(Fixture.FilterQuality)], 1u);
			const Durin::FDirectionalShadowFilter ExpectedFilter =
				Durin::PrepareDirectionalShadowFilter(Fixture.FilterQuality);
			EXPECT_EQ(GLastTelemetry.DirectionalShadow.ShadowComparisonOperations, ExpectedFilter.ComparisonOperations);
			EXPECT_EQ(GLastTelemetry.DirectionalShadow.ShadowGuardTexels, ExpectedFilter.GuardTexels);
			if (Fixture.Candidate
				== Durin::EDirectionalShadowCandidate::ThreeCascades)
			{
				EXPECT_EQ(GLastTelemetry.DirectionalShadow.ShadowCandidate, Fixture.Candidate);
				EXPECT_EQ(GLastTelemetry.DirectionalShadow.ShadowCascadeCount, Durin::DirectionalShadowCascadeCount);
				EXPECT_EQ(GLastTelemetry.DirectionalShadow.ShadowComparisonOperations, 9u);
				EXPECT_EQ(
					GLastTelemetry.DirectionalShadow.ShadowTransitionComparisonOperations, 18u
				);
				EXPECT_EQ(GLastTelemetry.DirectionalShadow.ShadowTargetLogicalBytes,
					static_cast<uint64>(Fixture.ShadowResolution) * Fixture.ShadowResolution
					* sizeof(float) * Durin::DirectionalShadowCascadeCount);
				EXPECT_GE(GLastTelemetry.DirectionalShadow.ShadowTargetBackendBytes, GLastTelemetry.DirectionalShadow.ShadowTargetLogicalBytes);
				EXPECT_LE(GLastTelemetry.DirectionalShadow.ShadowTargetBackendBytes, 64ull * 1024 * 1024);
				size_t CascadeAttempts = 0;
				for (uint32 Cascade = 0;
					 Cascade < Durin::DirectionalShadowCascadeCount; ++Cascade)
					CascadeAttempts +=
						GLastTelemetry.DirectionalShadow.ShadowCascades[Cascade].AttemptedDraws;
				EXPECT_EQ(CascadeAttempts, GLastTelemetry.DirectionalShadow.ShadowAttemptedDraws);
			}
		}
		else
		{
			if (Fixture.RenderMode == Durin::ERenderMode::Lit)
				CheckDeferredShadowSlot("Scene.Default.ShadowArray", 3);
			EXPECT_EQ(GLastTelemetry.DirectionalShadow.ShadowSelectedLights, 1u);
			EXPECT_EQ(GLastTelemetry.DirectionalShadow.ShadowValidReceiverViews, 0u);
			EXPECT_EQ(GLastTelemetry.DirectionalShadow.ShadowSceneTraversals, 0u);
			EXPECT_EQ(GLastTelemetry.DirectionalShadow.ShadowSuccessfulDraws, 0u);
			for (const size_t DiagnosticViews : GLastTelemetry.DirectionalShadow.ShadowDiagnosticViews)
				EXPECT_EQ(DiagnosticViews, 0u);
		}
		if (Fixture.bCullCamera)
		{
			EXPECT_EQ(GLastTelemetry.Visibility.VisiblePrimitives, 1u);
			EXPECT_EQ(GLastTelemetry.Visibility.FrustumCulledPrimitives, Fixture.Primitives.size() - 1);
		}
		WritePpm(OutputDirectory / (Fixture.Name + ".ppm"), *Pixels);
		Statistics.push_back(
			CalculateStatistics(Fixture.Name, *Pixels, GLastTelemetry)
		);
		Captures.push_back(std::move(*Pixels));
	}

	ASSERT_EQ(Captures.size(), Fixtures.size());
	EXPECT_EQ(Captures[FailedCascade], Captures[FailedCascade + 1]);
	EXPECT_GT(CountChangedPixels(Captures[FailedCascade - 1], Captures[FailedCascade], 2), 0u);
	for (const size_t SlopedIndex : {size_t{1}, MediumParityStart + 1, HighParityStart + 1})
		EXPECT_EQ(CountChangedPixels(Captures[SlopedIndex], Captures[SlopedReference], 2), 0u)
			<< Fixtures[SlopedIndex].Name;
	for (const size_t FixtureIndex : {WallFoot, ClosedWallFoot})
	{
		SCOPED_TRACE(Fixtures[FixtureIndex].Name);
		int MaxContactExcess = 0;
		int MaxLitLoss = 0;
		int MinShadowContrast = 255;
		for (uint32 Y = CaptureHeight / 4; Y < 3 * CaptureHeight / 4; ++Y)
		{
			const uint32 FootX = CaptureWidth / 2;
			const int Interior = LuminanceAt(Captures[FixtureIndex], FootX + 12, Y);
			MinShadowContrast = std::min(MinShadowContrast,
				LuminanceAt(Captures[FixtureIndex + 1], FootX + 12, Y) - Interior);
			for (uint32 X = FootX; X < FootX + 4; ++X)
				MaxContactExcess = std::max(MaxContactExcess,
					LuminanceAt(Captures[FixtureIndex], X, Y) - Interior);
			for (uint32 X = CaptureWidth / 4; X < FootX - 2; ++X)
				MaxLitLoss = std::max(MaxLitLoss, LuminanceAt(Captures[FixtureIndex + 1], X, Y)
					- LuminanceAt(Captures[FixtureIndex], X, Y));
		}
		EXPECT_GT(MinShadowContrast, 30) << "wall must cast a visible shadow";
		EXPECT_LE(MaxContactExcess, 2) << "bright seam along the wall foot";
		EXPECT_LE(MaxLitLoss, 2) << "self-shadowing on the exposed floor";
		std::cout << "Wall-floor max seam excess=" << MaxContactExcess
			<< ", max exposed-floor loss=" << MaxLitLoss
			<< ", min shadow contrast=" << MinShadowContrast << '\n';
	}
	for (size_t Index = OffCameraStart; Index < FailedCascade; Index += 2)
		EXPECT_GT(CountChangedPixels(Captures[Index], Captures[Index + 1], 2), 0u) << Fixtures[Index].Name;
	EXPECT_EQ(Captures[RecordingParityStart], Captures[RecordingParityStart + 1]);
	EXPECT_EQ(Captures[RecordingParityStart], Captures[RecordingParityStart + 2]);
	ASSERT_EQ(DepthCaptures.size(), 3u);
	for (uint32 Layer = 0; Layer < Durin::DirectionalShadowCascadeCount; ++Layer)
	{
		const auto& Immediate = Statistics[RecordingParityStart].Telemetry.DirectionalShadow.ShadowCascades[Layer];
		ASSERT_GT(Immediate.SuccessfulDraws, 0u) << Layer;
		for (const size_t Index : {RecordingParityStart + 1, RecordingParityStart + 2})
		{
			SCOPED_TRACE(Fixtures[Index].Name);
			const auto& Recorded = Statistics[Index].Telemetry.DirectionalShadow.ShadowCascades[Layer];
			EXPECT_EQ(Recorded.AttemptedDraws, Immediate.AttemptedDraws) << Layer;
			EXPECT_EQ(Recorded.SuccessfulDraws, Immediate.SuccessfulDraws) << Layer;
		}
		const auto& Reference = DepthCaptures[0][Layer];
		ASSERT_EQ(Reference.size(), static_cast<size_t>(Durin::DirectionalShadowResolution)
			* Durin::DirectionalShadowResolution * sizeof(float));
		EXPECT_EQ(Reference, DepthCaptures[1][Layer]) << "serial layer=" << Layer;
		EXPECT_EQ(Reference, DepthCaptures[2][Layer]) << "parallel layer=" << Layer;
		size_t Covered = 0;
		for (size_t Offset = 0; Offset < Reference.size(); Offset += sizeof(float))
		{
			float Depth;
			std::memcpy(&Depth, Reference.data() + Offset, sizeof(Depth));
			ASSERT_TRUE(std::isfinite(Depth));
			ASSERT_GE(Depth, 0.0f);
			ASSERT_LE(Depth, 1.0f);
			Covered += Depth < 1.0f;
		}
		EXPECT_GT(Covered, 0u) << "empty shadow layer=" << Layer;
		EXPECT_LT(Covered, Reference.size() / sizeof(float)) << "missing clear depth in layer=" << Layer;
	}
	ASSERT_EQ(Statistics.size(), Fixtures.size());
	for (size_t Index = BacklitFixtureStart; Index < BacklitFixtureEnd; Index += 3)
	{
		EXPECT_EQ(Captures[Index], Captures[Index + 1]) << Fixtures[Index].Name;
		EXPECT_NE(Captures[Index + 1], Captures[Index + 2]) << Fixtures[Index + 2].Name;
	}
	EXPECT_NE(Captures[CascadeFixtureStart], Captures[8]);
	const std::array<size_t, 3> MotionChangedPixels{
		CountChangedPixels(Captures[9], Captures[10], 2),
		CountChangedPixels(Captures[10], Captures[11], 2),
		CountChangedPixels(Captures[9], Captures[12], 2)
	};
	const std::array<size_t, 2> Q1EntryMotionChangedPixels{
		CountChangedPixels(Captures[28], Captures[29], 2),
		CountChangedPixels(Captures[28], Captures[30], 2)
	};
	EXPECT_LT(MotionChangedPixels[0], CaptureWidth * CaptureHeight / 8u);
	EXPECT_LT(MotionChangedPixels[1], CaptureWidth * CaptureHeight / 8u);
	EXPECT_LT(MotionChangedPixels[2], CaptureWidth * CaptureHeight / 4u);
	EXPECT_LE(Q1EntryMotionChangedPixels[0], 256u);
	EXPECT_LE(Q1EntryMotionChangedPixels[1], 256u);
	EXPECT_NE(Captures[3], Captures[4]);
	EXPECT_EQ(Captures[6], Captures[7]);
	EXPECT_NE(Captures[2], Captures[8]);
	EXPECT_NE(Captures[3], Captures[8]);
	for (size_t Index = 13; Index < LowFixtureCount; ++Index)
	{
		EXPECT_NE(Captures[Index], Captures[3]) << Fixtures[Index].Name;
	}
	EXPECT_NE(Captures[14], Captures[15]);
	EXPECT_NE(Captures[15], Captures[16]);
	EXPECT_EQ(Captures[8], Captures[20]);
	EXPECT_EQ(Captures[21], Captures[22]);
	const std::array<double, 3> ShadowOnlyHighFrequencyFraction{
		CalculateShadowOnlyHighFrequencyFraction(Captures[23], Captures[31]),
		CalculateShadowOnlyHighFrequencyFraction(Captures[MediumParityStart + 13u], Captures[31]),
		CalculateShadowOnlyHighFrequencyFraction(Captures[HighParityStart + 13u], Captures[31])
	};
	const std::array<size_t, 2> MediumMotion{
		CountChangedPixels(Captures[MediumParityStart + 18u], Captures[MediumParityStart + 19u], 2),
		CountChangedPixels(Captures[MediumParityStart + 18u], Captures[MediumParityStart + 20u], 2)
	};
	const std::array<size_t, 2> HighMotion{
		CountChangedPixels(Captures[HighParityStart + 18u], Captures[HighParityStart + 19u], 2),
		CountChangedPixels(Captures[HighParityStart + 18u], Captures[HighParityStart + 20u], 2)
	};
	const std::array<size_t, 3> MediumQ0Motion{
		CountChangedPixels(Captures[MediumParityStart + 9u], Captures[MediumParityStart + 10u], 2),
		CountChangedPixels(Captures[MediumParityStart + 10u], Captures[MediumParityStart + 11u], 2),
		CountChangedPixels(Captures[MediumParityStart + 9u], Captures[MediumParityStart + 12u], 2)
	};
	const std::array<size_t, 3> HighQ0Motion{
		CountChangedPixels(Captures[HighParityStart + 9u], Captures[HighParityStart + 10u], 2),
		CountChangedPixels(Captures[HighParityStart + 10u], Captures[HighParityStart + 11u], 2),
		CountChangedPixels(Captures[HighParityStart + 9u], Captures[HighParityStart + 12u], 2)
	};
	for (const size_t Changed : MediumMotion)
		EXPECT_LE(Changed, 224u);
	EXPECT_LT(MediumQ0Motion[0], CaptureWidth * CaptureHeight / 8u);
	EXPECT_LT(MediumQ0Motion[1], CaptureWidth * CaptureHeight / 8u);
	EXPECT_LT(MediumQ0Motion[2], CaptureWidth * CaptureHeight / 4u);
	for (const size_t Changed : HighMotion)
		EXPECT_LE(Changed, 224u);
	EXPECT_LE(ShadowOnlyHighFrequencyFraction[1], ShadowOnlyHighFrequencyFraction[0] * 0.95);
	EXPECT_LE(ShadowOnlyHighFrequencyFraction[2], ShadowOnlyHighFrequencyFraction[1] * 0.96);
	const size_t LowTransitionWidth = MaximumTransitionWidth(Captures[23]);
	const size_t MediumTransitionWidth =
		MaximumTransitionWidth(Captures[MediumParityStart + 13u]);
	const size_t HighTransitionWidth =
		MaximumTransitionWidth(Captures[HighParityStart + 13u]);
	EXPECT_LE(MediumTransitionWidth, LowTransitionWidth + 4u);
	EXPECT_LE(HighTransitionWidth, LowTransitionWidth + 8u);
	EXPECT_EQ(Captures[MediumParityStart], Captures[0]);
	EXPECT_EQ(Captures[MediumParityStart + 6u], Captures[MediumParityStart + 7u]);
	EXPECT_EQ(Captures[HighParityStart + 6u], Captures[HighParityStart + 7u]);
	EXPECT_EQ(Captures[MediumParityStart + 8u], Captures[8]);
	EXPECT_EQ(Captures[HighParityStart + 8u], Captures[8]);
	EXPECT_NE(Captures[MediumParityStart + 3u], Captures[MediumParityStart + 4u]);
	EXPECT_NE(Captures[HighParityStart + 3u], Captures[HighParityStart + 4u]);
	std::cout << std::fixed << std::setprecision(6)
			  << "Directional shadow-only high-frequency fraction Low/Medium/High: "
			  << ShadowOnlyHighFrequencyFraction[0] << ", "
			  << ShadowOnlyHighFrequencyFraction[1] << ", "
			  << ShadowOnlyHighFrequencyFraction[2] << '\n'
			  << "Directional shadow trial motion Medium: " << MediumMotion[0]
			  << ", " << MediumMotion[1] << "; High: " << HighMotion[0]
			  << ", " << HighMotion[1] << '\n'
			  << "Directional shadow Q0 motion Medium: " << MediumQ0Motion[0]
			  << ", " << MediumQ0Motion[1] << ", " << MediumQ0Motion[2]
			  << "; High: " << HighQ0Motion[0] << ", " << HighQ0Motion[1]
			  << ", " << HighQ0Motion[2] << '\n'
			  << "Directional shadow transition width Low/Medium/High: "
			  << LowTransitionWidth << ", " << MediumTransitionWidth << ", "
			  << HighTransitionWidth << '\n';
	WriteMetrics(OutputDirectory / "baseline-metrics.json", Statistics, MotionChangedPixels, Q1EntryMotionChangedPixels, ShadowOnlyHighFrequencyFraction, MediumMotion, HighMotion);
	std::cout << "Directional shadow Q0 baseline artifacts: "
			  << OutputDirectory.string() << '\n'
			  << "Directional shadow Q1 Low entry motion pixels: "
			  << Q1EntryMotionChangedPixels[0] << ", "
			  << Q1EntryMotionChangedPixels[1] << '\n';

	Durin::SetSceneRenderGraphCaptureSink(nullptr);
	Durin::SetViewRenderTelemetrySink(nullptr);
	RendererLifecycle.Shutdown();
	Durin::EnqueueRenderCommand("ShadowBaselineCapture",
		[&](Durin::FRHICommandListImmediate&) { Box->ReleaseResources(); Quad->ReleaseResources(); }
	);
	Durin::FlushRenderingCommands();
	Durin::ShutdownRenderingThread();
	Durin::RHIExit();
}

// Drive the real history ring with explicitly completed RHI requests, independent of GPU timing.
static void CheckDelayedOcclusionFeedback(Durin::FRHICommandListImmediate& Commands, const Durin::FScene& Scene, const Durin::FSceneView& View)
{
	using namespace Durin;
	Testing::FVisibilityReadbackContext Backend;
	FRHICommandListExecutor Executor(Backend);
	constexpr uint32 Bytes = 2 * sizeof(uint32);
	auto Buffer = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create("HeldOcclusionResults", Bytes, sizeof(uint32), EBufferUsageFlags::SourceCopy));
	auto Payload = [&] {
		const std::array<uint32, 2> Results{0, 1};
		const auto Raw = std::as_bytes(std::span(Results));
		return FByteBuffer(Raw.begin(), Raw.end());
	};
	std::array<std::shared_ptr<RHIPrivate::FReadbackState>, 3> Pending;
	std::weak_ptr<FOcclusionFeedback> LastSlot;
	{
		FHZBOcclusionTester History;
		auto Prepare = [&](uint64 Frame, size_t ExpectedCandidates) {
			const auto& Infos = Scene.GetPrimitiveSceneInfos();
			std::vector<const FPrimitiveSceneInfo*> Candidates(Infos.begin(), Infos.end());
			auto Slot = History.Prepare(Commands, View, Scene, {}, View.ViewRect.Width, View.ViewRect.Height, Frame, double(Frame), Candidates);
			EXPECT_EQ(Candidates.size(), ExpectedCandidates);
			if (ExpectedCandidates == 1 && Candidates.size() == 1) EXPECT_EQ(Candidates.front(), Infos.front());
			return Slot;
		};
		auto Hold = [&](const auto& Slot) {
			Slot->Readback.EnqueueCopy(Executor.GetImmediateCommandList(), Buffer, Bytes);
			Executor.Submit({}, ERHISubmitFlags::None);
			return Backend.Pending;
		};
		for (size_t Index = 0; Index < Pending.size(); ++Index)
		{
			auto Slot = Prepare(Index + 1, 2);
			ASSERT_TRUE(Slot);
			Pending[Index] = Hold(Slot);
			ASSERT_TRUE(Pending[Index]);
		}
		EXPECT_FALSE(Prepare(4, 2)); // Full ring still draws both primitives.
		Pending[2]->Complete(Payload());
		ASSERT_TRUE(Prepare(5, 2)); // Frame 4 produced no copy. Frame 3 cannot stand in for it.
		Pending[0]->Complete(Payload());
		Pending[1]->Fail();
		auto Slot = Prepare(6, 2); // The late and failed results cannot hide anything.
		ASSERT_TRUE(Slot);
		// Resolve a delayed result by component identity after reversing traversal order.
		auto PreviousOrder = Hold(Slot);
		PreviousOrder->Complete(Payload());
		const auto& Infos = Scene.GetPrimitiveSceneInfos();
		std::vector<const FPrimitiveSceneInfo*> Reordered(Infos.rbegin(), Infos.rend());
		ASSERT_TRUE(History.Prepare(Commands, View, Scene, {}, View.ViewRect.Width, View.ViewRect.Height, 7, 7.0, Reordered));
		ASSERT_EQ(Reordered.size(), 1u);
		EXPECT_EQ(Reordered.front(), Infos.front());
		Slot = Prepare(8, 2);
		ASSERT_TRUE(Slot);
		// Exercise translation and rotation independently of the frustum changing membership.
		auto CameraStep = [&](uint64 Frame, double Distance, double Angle, double Time, bool Reuse, bool bComplete = true) {
			auto PendingResult = Hold(Slot);
			if (bComplete) PendingResult->Complete(Payload());
			auto Camera = View;
			Camera.ViewLocation.x += Distance;
			Camera.ViewMatrix = MakeTransform({.RotationYDegrees = Angle}) * Math::TranslationMatrix(-Camera.ViewLocation);
			Camera.ViewProjectionMatrix = Camera.ProjectionMatrix * Camera.ViewMatrix;
			std::vector<const FPrimitiveSceneInfo*> Candidates(Infos.begin(), Infos.end());
			Slot = History.Prepare(Commands, Camera, Scene, {}, Camera.ViewRect.Width, Camera.ViewRect.Height, Frame, Time, Candidates);
			EXPECT_EQ(Candidates.size(), Reuse ? 1u : 2u);
			if (Reuse && Candidates.size() == 1) EXPECT_EQ(Candidates.front(), Infos.front());
			return PendingResult;
		};
		CameraStep(9, 10000, 0, 9.0, true);
		ASSERT_TRUE(Slot);
		CameraStep(10, 20001, 0, 10.0, false);
		ASSERT_TRUE(Slot);
		CameraStep(11, 20001, 45, 11.0, true);
		ASSERT_TRUE(Slot);
		CameraStep(12, 20001, -2, 12.0, false);
		ASSERT_TRUE(Slot);
		CameraStep(13, 20001, -2, 20.1, false); // Idle beyond eight real seconds.
		ASSERT_TRUE(Slot);
		CameraStep(14, 20001, -2, 12.0, false); // View time rewound.
		ASSERT_TRUE(Slot);
		CameraStep(15, 26001, -2, 13.0, true);
		ASSERT_TRUE(Slot);
		// Each step is within the limit. The only ready result is two steps away.
		auto Delayed = CameraStep(16, 32001, -2, 14.0, false, false);
		ASSERT_TRUE(Slot);
		Delayed->Complete(Payload());
		CameraStep(17, 33001, -2, 15.0, false, false); // A ready frame 15 cannot stand in for frame 16.
		ASSERT_TRUE(Slot);
		LastSlot = Slot;
		Pending[0] = Hold(Slot);
	}
	EXPECT_TRUE(LastSlot.expired());
	Pending[0]->Complete(Payload());
	EXPECT_EQ(Pending[0]->GetState(), ERHIGPUReadbackState::Canceled);
	{
		// Exercise the real Vulkan wait with a copy still recorded on the immediate list.
		const auto BytesToCopy = Payload();
		auto Desc = FRHIBufferCreateDesc::Create("WaitForOcclusionResults", Bytes, sizeof(uint32), EBufferUsageFlags::SourceCopy);
		Desc.InitialData = {BytesToCopy.data(), Desc.Size};
		const auto Source = GDynamicRHI->RHICreateBuffer(Commands, Desc);
		ASSERT_TRUE(Source);
		const auto& Infos = Scene.GetPrimitiveSceneInfos();
		std::vector<const FPrimitiveSceneInfo*> Candidates(Infos.begin(), Infos.end());
		FHZBOcclusionTester History;
		auto Feedback = History.Prepare(Commands, View, Scene, {}, View.ViewRect.Width, View.ViewRect.Height, 20, 20.0, Candidates);
		ASSERT_TRUE(Feedback);
		Feedback->Readback.EnqueueCopy(Commands, Source, Bytes);
		ASSERT_TRUE(Feedback->Readback.IsInFlight());
		EXPECT_FALSE(Feedback->Readback.IsReady());
		ASSERT_TRUE(History.Prepare(Commands, View, Scene, {}, View.ViewRect.Width, View.ViewRect.Height, 24, 20.1, Candidates));
		EXPECT_TRUE(Feedback->Readback.IsReady());
		ASSERT_EQ(Candidates.size(), 1u);
		EXPECT_EQ(Candidates.front(), Infos.front());
	}
	EXPECT_EQ(Backend.GPUIdleWaits, 0u);
}

static void CheckOcclusionHistoryBudget(Durin::FRHICommandListImmediate& Commands, const Durin::FScene& Scene,
	const Durin::FSceneView& View)
{
	using namespace Durin;
	FHZBOcclusionTester History;
	const auto& Infos = Scene.GetPrimitiveSceneInfos();
	ASSERT_FALSE(Infos.empty());
	std::vector<const FPrimitiveSceneInfo*> Candidates(Infos.begin(), Infos.end());
	auto Slot = History.Prepare(Commands, View, Scene, {}, 4096, 4096, 1, 1.0, Candidates);
	ASSERT_TRUE(Slot);
	EXPECT_EQ(Slot->Batch->Bounds.size(), Candidates.size());
	Candidates.resize(4097, Infos.front());
	EXPECT_FALSE(History.Prepare(Commands, View, Scene, {}, 4096, 4096, 2, 2.0, Candidates));
	EXPECT_EQ(Candidates.size(), 4097u);
	Candidates.resize(1);
	EXPECT_FALSE(History.Prepare(Commands, View, Scene, {}, 4097, 4096, 3, 3.0, Candidates));
}

TEST(FDirectionalShadowBaselineVulkanTests, ConsumesReadyMainViewOcclusionAndKeepsShadowCasters)
{
	using namespace Durin;
	if (!GIsGameThreadIdInitialized)
	{
		GGameThreadId = FPlatformLTS::GetCurrentThreadId();
		GIsGameThreadIdInitialized = true;
	}
	FModuleManager::Get().LoadModule("RenderCore");
	RHIInit(Tests::GetVulkanEngineTestInitializationContext());
	InitRenderingThread();
	FRendererModule Renderer;
	FModuleTestHarness Lifecycle("SceneOcclusion");
	Lifecycle.Start(Renderer);
	SetViewRenderTelemetrySink(CaptureTelemetry);
	auto Quad = MakeQuadRenderData();
	auto Wall = MakeQuadRenderData();
	Wall->MaterialSlots.resize(17);
	Wall->LODResources[0].Sections[0].MaterialSlotIndex = 16;
	Wall->LODResources[0].ScreenSize = 0.01f;
	auto NarrowWall = MakeQuadRenderData();
	auto& NarrowLOD = NarrowWall->LODResources.front();
	NarrowLOD.Sections[0].MaterialSlotIndex = 16;
	NarrowLOD.VertexBuffers.PositionVertexBuffer.Init(
		{{-1, -1, 0}, {-0.5f, -1, 0}, {-0.5f, 1, 0}, {-1, 1, 0}});
	Wall->LODResources.push_back(std::move(NarrowLOD));
	Wall->LODVertexFactories.resize(Wall->LODResources.size());
	EnqueueRenderCommand("ShadowBaselineCapture", [&](FRHICommandListImmediate& Commands) {
		ASSERT_TRUE(Quad->InitResources(Commands));
		ASSERT_TRUE(Wall->InitResources(Commands));
	});
	FlushRenderingCommands();
	{
		FSceneTestOwner Owner;
		FScene* Scene = Owner.Get();
		FSceneTestOwner OtherScene;
		auto State = Renderer.CreateViewState();
		auto OtherState = Renderer.CreateViewState();
		const auto Opaque = MakeMaterial(EMaterialBlendMode::Opaque, {0.7, 0.3, 0.1});
		const auto WallMaterial = MakeMaterial(EMaterialBlendMode::Opaque, {0.7, 0.3, 0.1});
		const auto Translucent = MakeMaterial(EMaterialBlendMode::Translucent, {0.7, 0.3, 0.1});
		const auto WallBindings = [&] {
			std::vector<FMaterialRenderProxyRef> Bindings(17);
			Bindings.back() = WallMaterial;
			return Bindings;
		};
		auto Place = [&](uint32 Id, FVector3 Translation, FVector3 Scale) {
			FSceneInterfaceTestAccess::ReplacePrimitiveProxy(*Scene, FPrimitiveComponentId(Id),
				std::make_unique<FStaticMeshSceneProxy>(Id == 1 ? Wall.get() : Quad.get(),
					Id == 1 ? WallBindings() : std::vector{Opaque}),
				MakeTransform({.Translation = Translation, .Scale = Scale}));
		};
		Place(1, {0, 0.45, 0.7}, {0.9, 0.40, 1});
		Place(2, {0, 0.45, 0.35}, {0.15, 0.07, 1});
		FDirectionalLightSceneData Light;
		Light.Direction = {0.35, 0.2, -1.0}; Light.Intensity = 3; Light.bCastShadows = true;
		PublishLightForTest<FDirectionalLightSceneProxy>(*Scene, FLightComponentId(100), Light);
		FlushRenderingCommands();
		FSceneViewInitOptions View;
		View.ViewState = State.GetId();
		View.ProjectionMatrix[2][2] = -1.0;
		View.ProjectionMatrix[3][2] = 1.0;
		View.UnconstrainedViewRect.Width = View.UnconstrainedViewRect.Height = 128;
		View.Settings.DirectionalShadow.Candidate = EDirectionalShadowCandidate::SingleMap;
		View.Settings.DirectionalShadow.Resolution = 256;
		bool ReceiverPresent = false, CasterPresent = false;
		std::vector<uint64> MainPrimitiveIds;
		FSceneViewRenderOptions Options;
		auto CullingFailure = EGPUCullingFailure::None;
		// Hold render-frame age fixed across resource preparation retries.
		uint64 FrameNumber = 0;
		EnqueueRenderCommand("ShadowBaselineCapture", [&](FRHICommandListImmediate&) { FrameNumber = GRenderFrameCounterRenderThread; });
		FlushRenderingCommands();
		auto Frame = [&](bool bWarmupWithoutHistory = false) {
			FByteBuffer Pixels;
			CaptureReadyShadowFrame(Renderer, [&](FRHICommandListImmediate& Commands, const auto& RenderReady) {
				const auto Target = GDynamicRHI->RHICreateTexture(Commands,
					FRHITextureCreateDesc::Create2D("SceneOcclusionTest", View.UnconstrainedViewRect.Width, View.UnconstrainedViewRect.Height, EPixelFormat::SRGBA8_UNORM)
						.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource | ETextureCreateFlags::CPUReadback));
				FRendererQualificationPolicy Policy;
				Policy.GPUCullingFailure = CullingFailure;
				Policy.ObserveAdmittedDraws = [&](const FSceneRenderPlan& Plan) {
					auto ContainsReceiver = [](const auto& Meshes) {
						for (uint32 Index = 0; Index < Meshes.GetNumSections(); ++Index)
							if (Meshes.GetPrimitive(Meshes.GetDraw(Index))->PrimitiveId.Value == 2u) return true;
						return false;
					};
					const auto& Meshes = Plan.Receiver.StaticMeshes;
					MainPrimitiveIds.clear();
					for (uint32 Index = 0; Index < Meshes.GetNumSections(); ++Index)
						MainPrimitiveIds.push_back(Meshes.GetPrimitive(Meshes.GetDraw(Index))->PrimitiveId.Value);
					ReceiverPresent = std::ranges::find(MainPrimitiveIds, 2u) != MainPrimitiveIds.end();
					CasterPresent = Plan.DirectionalShadow && std::ranges::any_of(Plan.DirectionalShadow->StaticMeshes, ContainsReceiver);
				};
				FScopedRendererQualificationPolicy Observe(Policy);
				if (bWarmupWithoutHistory)
				{
					auto WarmupOptions = Options;
					WarmupOptions.bEnableOcclusionHistory = false;
					Renderer.PrepareViewFamilyResources(Commands, FSceneViewFamily(Scene, View, WarmupOptions),
						Target, FRenderResourcePreparation::Create());
				}
				if (RenderReady(Durin::FSceneViewFamily(Scene, View, Options), Target))
					EXPECT_TRUE(GDynamicRHI->RHIReadTexture2D(Commands, Target, 0, 0, Pixels));
			}, ++FrameNumber);
			return Pixels;
		};
		Options.bEnableOcclusionHistory = false;
		const auto Reference = Frame();
		EXPECT_FALSE(Reference.empty());
		const auto ShadowDraws = GLastTelemetry.DirectionalShadow.ShadowSuccessfulDraws;
		EXPECT_GT(ShadowDraws, 0u);
		EXPECT_TRUE(ReceiverPresent);
		EXPECT_TRUE(CasterPresent);
		Options = FSceneViewRenderOptions{};
		EXPECT_TRUE(Options.bEnableOcclusionHistory);
		EXPECT_EQ(Frame(), Reference);
		EXPECT_EQ(GLastTelemetry.Visibility.OcclusionCulledPrimitives, 0u);
		auto RequireReadyHistory = [&] {
			const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
			while (std::chrono::steady_clock::now() < Deadline)
			{
				Frame();
				if (GLastTelemetry.Visibility.OcclusionCulledPrimitives == 1u && !ReceiverPresent) return true;
			}
			return false;
		};
		auto CheckFirstFrame = [&] {
			const auto Pixels = Frame();
			EXPECT_FALSE(Pixels.empty());
			EXPECT_TRUE(ReceiverPresent);
			EXPECT_EQ(GLastTelemetry.Visibility.OcclusionCulledPrimitives, 0u);
			const auto Admitted = MainPrimitiveIds;
			Options.bEnableOcclusionHistory = false;
			EXPECT_EQ(Frame(), Pixels);
			EXPECT_EQ(MainPrimitiveIds, Admitted);
			Options.bEnableOcclusionHistory = true;
		};
		ASSERT_TRUE(RequireReadyHistory());
		EXPECT_EQ(GLastTelemetry.DirectionalShadow.ShadowSuccessfulDraws, ShadowDraws);
		EXPECT_TRUE(CasterPresent);
		EXPECT_EQ(Frame(true), Reference);
		EXPECT_EQ(GLastTelemetry.Visibility.OcclusionCulledPrimitives, 1u);
		EXPECT_FALSE(ReceiverPresent);
		EXPECT_TRUE(CasterPresent);

		View.Settings.Mode.bEnableOcclusionCulling = false;
		EXPECT_EQ(Frame(), Reference);
		EXPECT_TRUE(ReceiverPresent);
		EXPECT_TRUE(CasterPresent);
		EXPECT_EQ(GLastTelemetry.Visibility.OcclusionCulledPrimitives, 0u);
		View.Settings.Mode.bEnableOcclusionCulling = true;
		EXPECT_EQ(Frame(), Reference);
		EXPECT_TRUE(ReceiverPresent);
		EXPECT_EQ(GLastTelemetry.Visibility.OcclusionCulledPrimitives, 0u);
		ASSERT_TRUE(RequireReadyHistory());

		const auto FindWallField = [&](FName Name) {
			uint32 Index = std::numeric_limits<uint32>::max();
			EnqueueRenderCommand("FindWallField", [&](FRHICommandListImmediate&) {
				const auto Program = WallMaterial->GetMaterialWithFallback().ShaderMap;
				if (Program) Index = Program->FindParameterField({.Name = Name}).value_or(Index);
			});
			FlushRenderingCommands();
			return Index;
		};
		const auto RoughnessParameter = FindWallField(AssetForge::Builtins::MaterialParameters::RoughnessName());
		ASSERT_NE(RoughnessParameter, std::numeric_limits<uint32>::max());
		{
			SCOPED_TRACE("opaque numeric uniform writes preserve ready history");
			ASSERT_TRUE(RequireReadyHistory());
			WallMaterial->UpdateParameter_GameThread(RoughnessParameter, FMaterialParameterValue::MakeScalar(0.31f));
			WallMaterial->UpdateParameter_GameThread(RoughnessParameter, FMaterialParameterValue::MakeScalar(0.73f));
			WallMaterial->InvalidateUniformExpressionCache_GameThread();
			FlushRenderingCommands();
			const auto Pixels = Frame();
			EXPECT_FALSE(Pixels.empty());
			EXPECT_EQ(GLastTelemetry.Visibility.OcclusionCulledPrimitives, 1u);
			EXPECT_FALSE(ReceiverPresent);
			Options.bEnableOcclusionHistory = false;
			EXPECT_EQ(Frame(), Pixels);
			EXPECT_TRUE(ReceiverPresent);
			Options.bEnableOcclusionHistory = true;
		}

		EnqueueRenderCommand("ShadowBaselineCapture", [&](FRHICommandListImmediate& Commands) {
			FSceneView InitializedView(View);
			InitializedView.SetViewRectangle(View.UnconstrainedViewRect);
			CheckDelayedOcclusionFeedback(Commands, *Scene, InitializedView);
			CheckOcclusionHistoryBudget(Commands, *Scene, InitializedView);
		});
		FlushRenderingCommands();

		auto CheckChange = [&](const char* Name, auto Change) {
			SCOPED_TRACE(Name);
			ASSERT_TRUE(RequireReadyHistory());
			Change();
			CheckFirstFrame();
		};
		CheckChange("unknown parameter publication invalidates ready history", [&] {
			WallMaterial->UpdateParameter_GameThread(std::numeric_limits<uint32>::max(), FMaterialParameterValue::MakeScalar(0.5f));
			FlushRenderingCommands();
		});
		CheckChange("out-of-range uniform publication invalidates ready history", [&] {
			const auto BaseColor = FindWallField(AssetForge::Builtins::MaterialParameters::BaseColorName());
			ASSERT_NE(BaseColor, std::numeric_limits<uint32>::max());
			EnqueueRenderCommand("ShadowBaselineCapture", [&, BaseColor](FRHICommandListImmediate&) {
				const uint64 Revision = Scene->GetOcclusionRevision_RenderThread();
				WallMaterial->UpdateParameter_RenderThread(BaseColor,
					FMaterialParameterValue::MakeVector4(FVector4(std::numeric_limits<double>::max())));
				EXPECT_NE(Scene->GetOcclusionRevision_RenderThread(), Revision);
				WallMaterial->UpdateParameter_RenderThread(BaseColor, FMaterialParameterValue::MakeVector4({0.7, 0.3, 0.1, 1}));
			});
			FlushRenderingCommands();
		});
		auto ReadWallPublication = [&] {
			std::pair<FGPUScenePrimitiveHandle, FBox> Result;
			EnqueueRenderCommand("ShadowBaselineCapture", [&](FRHICommandListImmediate&) {
				const auto& Infos = Scene->GetPrimitiveSceneInfos();
				const auto Found = std::ranges::find_if(Infos, [](const auto* Info) { return Info->GetId().Value == 1u; });
				ASSERT_NE(Found, Infos.end());
				Result = {(*Found)->GPUSceneHandle, (*Found)->GetOcclusionBounds()};
			});
			FlushRenderingCommands();
			return Result;
		};
		auto CheckInPlaceChange = [&](const char* Name, auto Change) {
			CheckChange(Name, [&] {
				const auto Before = ReadWallPublication();
				Change();
				const auto After = ReadWallPublication();
				EXPECT_EQ(After.first, Before.first);
				EXPECT_EQ(After.second.Min, Before.second.Min);
				EXPECT_EQ(After.second.Max, Before.second.Max);
			});
		};
		std::shared_ptr<const FMaterialShaderMap> WallProgram, TranslucentProgram;
		EnqueueRenderCommand("ShadowBaselineCapture", [&](FRHICommandListImmediate&) {
			WallProgram = WallMaterial->GetMaterialWithFallback().ShaderMap;
			TranslucentProgram = Translucent->GetMaterialWithFallback().ShaderMap;
		});
		FlushRenderingCommands();
		auto PublishWallMaterial = [&](EMaterialBlendMode BlendMode, const auto& Program) {
			FMaterialStaticProperties Properties;
			Properties.BlendMode = BlendMode;
			Properties.bTwoSided = true;
			WallMaterial->SetProperties_GameThread(Properties);
			WallMaterial->SetShaderMap_GameThread(Program);
			FlushRenderingCommands();
		};
		CheckInPlaceChange("in-place material publication removes depth coverage", [&] {
			PublishWallMaterial(EMaterialBlendMode::Translucent, TranslucentProgram);
		});
		PublishWallMaterial(EMaterialBlendMode::Opaque, WallProgram);

		auto SetWallLODReady = [&](bool bReady) {
			EnqueueRenderCommand("ShadowBaselineCapture", [&, bReady](FRHICommandListImmediate&) {
				Wall->SetLODReady_RenderThread(0, bReady);
			});
			FlushRenderingCommands();
		};
		CheckInPlaceChange("in-place geometry readiness removes depth coverage", [&] { SetWallLODReady(false); });
		SetWallLODReady(true);

		auto WallInstances = [](bool bCoverCenter) {
			auto Instances = std::make_shared<std::vector<FStaticMeshRenderInstance>>();
			Instances->push_back({1, MakeTransform({.Translation = {-1.0, 0, 0}, .Scale = {0.2, 1, 1}})});
			Instances->push_back({2, MakeTransform({.Translation = {1.0, 0, 0}, .Scale = {0.2, 1, 1}})});
			if (bCoverCenter) Instances->push_back({3, MakeTransform({.Scale = {0.4, 1, 1}})});
			return Instances;
		};
		FSceneInterfaceTestAccess::ReplacePrimitiveProxy(*Scene, FPrimitiveComponentId(1),
			std::make_unique<FInstancedStaticMeshSceneProxy>(Wall.get(), WallBindings(), WallInstances(true)),
			MakeTransform({.Translation = {0, 0.45, 0.7}, .Scale = {0.9, 0.40, 1}}));
		FlushRenderingCommands();
		CheckInPlaceChange("instance publication removes depth within the same bounds", [&] {
			Scene->UpdateInstancedStaticMeshInstances(FPrimitiveComponentId(1), WallInstances(false));
			FlushRenderingCommands();
		});
		Place(1, {0, 0.45, 0.7}, {0.9, 0.40, 1});
		FlushRenderingCommands();
		CheckChange("independent view", [&] { View.ViewState = OtherState.GetId(); });
		View.ViewState = State.GetId();
		CheckChange("camera cut", [&] { View.bDiscardHistory = true; });
		View.bDiscardHistory = false;
		CheckChange("cut on a rejected submission", [&] {
			auto Cut = View;
			Cut.bDiscardHistory = true;
			EnqueueRenderCommand("ShadowBaselineCapture", [&](FRHICommandListImmediate& Commands) {
				EXPECT_EQ(Renderer.RenderViewFamily_RenderThread(Commands, Durin::FSceneViewFamily(Scene, Cut, Options), nullptr).Result, ERenderViewResult::InvalidOutput);
			});
			FlushRenderingCommands();
		});
		ASSERT_TRUE(RequireReadyHistory());
		FrameNumber += 4;
		EXPECT_FALSE(Frame().empty());
		EXPECT_FALSE(ReceiverPresent);
		// This publication increments the HitProxy revision but leaves opaque depth unchanged.
		Scene->UpdatePrimitiveVisibility(FPrimitiveComponentId(1), true);
		FlushRenderingCommands();
		EXPECT_FALSE(Frame().empty());
		EXPECT_FALSE(ReceiverPresent);
		View.ViewLocation.x += 0.05;
		View.ViewMatrix = Math::TranslationMatrix(-View.ViewLocation);
		EXPECT_FALSE(Frame().empty());
		EXPECT_FALSE(ReceiverPresent);
		const auto BeforeMotion = View;
		CheckChange("translated-world origin with unchanged clip matrix", [&] { View.ViewLocation.x += 1024; });
		View = BeforeMotion;
		auto CheckVisiblePlateau = [&] {
			Options.bEnableOcclusionHistory = false;
			const auto Pixels = Frame();
			const auto Draws = MainPrimitiveIds;
			EXPECT_TRUE(ReceiverPresent);
			Options.bEnableOcclusionHistory = true;
			for (uint32 Index = 0; Index < 5; ++Index)
			{
				EXPECT_EQ(Frame(), Pixels);
				EXPECT_EQ(MainPrimitiveIds, Draws);
			}
			return Pixels;
		};
		CheckChange("fast camera turn disoccludes the receiver", [&] {
			View.ViewMatrix = MakeTransform({.RotationYDegrees = 75.0}) * BeforeMotion.ViewMatrix;
		});
		CheckVisiblePlateau();
		View = BeforeMotion;
		const FVector3 Rebase(1048576, -1048576, 0);
		CheckChange("rebase camera and both primitives", [&] {
			View.ViewLocation += Rebase;
			View.ViewMatrix = Math::TranslationMatrix(-View.ViewLocation);
			Place(1, Rebase + FVector3(0, 0.45, 0.7), {0.9, 0.4, 1});
			Place(2, Rebase + FVector3(0, 0.45, 0.35), {0.15, 0.07, 1});
			FlushRenderingCommands();
		});
		ASSERT_TRUE(RequireReadyHistory());
		View = BeforeMotion;
		Place(1, {0, 0.45, 0.7}, {0.9, 0.4, 1});
		Place(2, {0, 0.45, 0.35}, {0.15, 0.07, 1});
		FlushRenderingCommands();
		CheckChange("thin occluder exposes receiver", [&] {
			Place(1, {0, 0.45, 0.7}, {0.012, 0.4, 1});
			FlushRenderingCommands();
		});
		CheckVisiblePlateau();
		Place(1, {0, 0.45, 0.7}, {0.9, 0.40, 1});
		FlushRenderingCommands();
		CheckChange("receiver crosses near plane", [&] {
			Scene->UpdatePrimitiveTransform(FPrimitiveComponentId(2), MakeTransform({
				.Translation = {0, 0.45, 1.0}, .Scale = {0.15, 0.07, 1}, .RotationYDegrees = 30.0}));
			FlushRenderingCommands();
		});
		CheckVisiblePlateau();
		Place(2, {0, 0.45, 0.35}, {0.15, 0.07, 1});
		FlushRenderingCommands();
		FSplineMeshRenderDynamicData Spline;
		Spline.Params.StartPosition = {-1, 0, 0};
		Spline.Params.EndPosition = {1, 0, 0};
		Spline.Params.StartTangent = Spline.Params.EndTangent = {2, 0, 0};
		Spline.Params.SourceForwardMin = -1;
		Spline.Params.SourceForwardMax = 1;
		Spline.LocalBounds = Quad->LocalBounds;
		CheckChange("spline receiver", [&] {
			FSceneInterfaceTestAccess::ReplacePrimitiveProxy(*Scene, FPrimitiveComponentId(2),
				std::make_unique<FSplineMeshSceneProxy>(Quad.get(), std::vector{Opaque}, Spline),
				MakeTransform({.Translation = {0, 0.45, 0.35}, .Scale = {0.15, 0.07, 1}}));
			FlushRenderingCommands();
		});
		const auto StraightSpline = CheckVisiblePlateau();
		Spline.Params.EndPosition.y -= 12;
		Spline.LocalBounds.Min.y -= 12;
		Scene->UpdateSplineMeshDynamicData(FPrimitiveComponentId(2), Spline);
		FlushRenderingCommands();
		EXPECT_NE(CheckVisiblePlateau(), StraightSpline);
		Place(2, {0, 0.45, 0.35}, {0.15, 0.07, 1});
		FlushRenderingCommands();
		CheckChange("output resize", [&] { View.UnconstrainedViewRect.Width = 160; });
		CheckChange("fitted viewport", [&] { View.AspectRatioConstraint = 1.0f; });
		CheckChange("depth convention", [&] { View.DepthConvention = ESceneDepthConvention::ReversedZ; });
		View.DepthConvention = ESceneDepthConvention::ForwardZ;
		CheckChange("new primitive", [&] {
			Place(3, {-0.6, -0.5, 0.5}, {0.1, 0.1, 1});
			FlushRenderingCommands();
		});
		CheckChange("device generation", [&] {
			ASSERT_TRUE(Renderer.RequestResourceInvalidation(ERendererResourceInvalidationCause::Device).bSuccess);
			FlushRenderingCommands();
		});
		CheckChange("receiver moves into view", [&] {
			Scene->UpdatePrimitiveTransform(FPrimitiveComponentId(2), MakeTransform({.Translation = {0, -0.4, 0.35}, .Scale = {0.15, 0.07, 1}}));
			FlushRenderingCommands();
		});
		Place(2, {0, 0.45, 0.35}, {0.15, 0.07, 1});
		FlushRenderingCommands();
		CheckChange("occluder moves away", [&] {
			Scene->UpdatePrimitiveTransform(FPrimitiveComponentId(1), MakeTransform({.Translation = {1.4, 0, 0.7}, .Scale = {0.9, 0.4, 1}}));
			FlushRenderingCommands();
		});
		Place(1, {0, 0.45, 0.7}, {0.9, 0.4, 1});
		FlushRenderingCommands();
		// A hidden instance primitive and a visible group large enough for GPU compaction.
		auto PlaceInstances = [&](uint32 Id, uint32 Count, FVector3 Origin, double Spacing) {
			auto Instances = std::make_shared<std::vector<FStaticMeshRenderInstance>>();
			for (uint32 Index = 0; Index < Count; ++Index)
			{
				const FVector3 Offset(Spacing * (Index % 8), Spacing * (Index / 8), 0);
				Instances->push_back({Index + 1, MakeTransform({.Translation = Offset, .Scale = {0.02, 0.02, 1}})});
			}
			FSceneInterfaceTestAccess::ReplacePrimitiveProxy(*Scene, FPrimitiveComponentId(Id),
				std::make_unique<FInstancedStaticMeshSceneProxy>(Quad.get(), std::vector{Opaque}, Instances), Math::TranslationMatrix(Origin));
		};
		PlaceInstances(2, 2, {0, 0.45, 0.35}, 0.04);
		PlaceInstances(4, 64, {0, -0.65, 0.5}, 0.06);
		FlushRenderingCommands();
		for (const bool CPUInstancing : {false, true})
			for (const bool GPUCulling : {false, true})
				for (const bool ForceFallback : {false, true})
				{
					if (ForceFallback && !GPUCulling) continue;
					SCOPED_TRACE(::testing::Message() << "CPU=" << CPUInstancing << " GPU=" << GPUCulling << " fallback=" << ForceFallback);
					Options.bEnableDynamicInstancing = CPUInstancing;
					Options.bEnableGPUCulling = GPUCulling;
					CullingFailure = ForceFallback ? EGPUCullingFailure::CommandAdmission : EGPUCullingFailure::None;
					Options.bEnableOcclusionHistory = false;
					const auto All = Frame();
					auto ExpectedIds = MainPrimitiveIds;
					const bool bUsesInstanceRanges = CPUInstancing && GPUCulling;
					EXPECT_EQ(std::erase(ExpectedIds, 2u), bUsesInstanceRanges ? 1u : 2u);
					Options.bEnableOcclusionHistory = true;
					ASSERT_TRUE(RequireReadyHistory());
					EXPECT_EQ(Frame(), All);
					EXPECT_EQ(MainPrimitiveIds, ExpectedIds);
					EXPECT_TRUE(CasterPresent);
					const auto& Stats = GLastTelemetry.GBuffer;
					EXPECT_EQ(Stats.GPUCullingIndirectDraws > 0, GPUCulling && !ForceFallback);
					EXPECT_EQ(Stats.GPUCullingDispatchFailureViews > 0, ForceFallback);
					if (bUsesInstanceRanges && ForceFallback)
						EXPECT_EQ(GLastTelemetry.StaticMesh.NativeDrawSubmissions, ExpectedIds.size());
					else if (!GPUCulling || ForceFallback)
						EXPECT_EQ(GLastTelemetry.StaticMesh.NativeDrawSubmissions < ExpectedIds.size(), CPUInstancing);
				}
		Options.bEnableGPUCulling = false;
		CullingFailure = EGPUCullingFailure::None;
		CheckChange("one exposed instance keeps the primitive", [&] {
			auto Layout = std::make_shared<std::vector<FStaticMeshRenderInstance>>();
			for (double Y : {0.0, -0.9})
				Layout->push_back({uint32(Layout->size() + 1), MakeTransform({.Translation = {0, Y, 0}, .Scale = {0.02, 0.02, 1}})});
			Scene->UpdateInstancedStaticMeshInstances(FPrimitiveComponentId(2), Layout);
			FlushRenderingCommands();
		});
		CheckVisiblePlateau();
		EXPECT_EQ(std::ranges::count(MainPrimitiveIds, 2u), 2);
		PlaceInstances(2, 2, {0, 0.45, 0.35}, 0.04);
		FlushRenderingCommands();
		CheckChange("scene switch with reused component IDs", [&] {
			Scene = OtherScene.Get();
			Place(2, {0, 0.45, 0.35}, {0.15, 0.07, 1});
			FlushRenderingCommands();
		});
	}
	SetViewRenderTelemetrySink(nullptr);
	Lifecycle.Shutdown();
	EnqueueRenderCommand("ShadowBaselineCapture", [&](FRHICommandListImmediate&) {
		Wall->ReleaseResources();
		Quad->ReleaseResources();
	});
	FlushRenderingCommands();
	ShutdownRenderingThread();
	RHIExit();
}

static void ProfileShadowPreparation(size_t PrimitiveCount, bool bBoxes)
{
	if (!Durin::GIsGameThreadIdInitialized)
	{
		Durin::GGameThreadId = Durin::FPlatformLTS::GetCurrentThreadId();
		Durin::GIsGameThreadIdInitialized = true;
	}
	ASSERT_EQ(Durin::GDynamicRHI, nullptr);
	Durin::FModuleManager::Get().LoadModule("RenderCore");
	Durin::RHIInit(Durin::Tests::GetVulkanEngineTestInitializationContext());
	ASSERT_NE(Durin::GDynamicRHI, nullptr);
	Durin::InitRenderingThread();
	Durin::FRendererModule Renderer;
	Durin::FModuleTestHarness RendererLifecycle(
		"DirectionalShadowPreparationQualification");
	RendererLifecycle.Start(Renderer);
	Durin::SetViewRenderTelemetrySink(CaptureTelemetry);

	auto Quad = bBoxes ? MakeBoxRenderData() : MakeQuadRenderData();
	Durin::EnqueueRenderCommand("ShadowBaselineCapture",
		[&](Durin::FRHICommandListImmediate& CommandList) {
			ASSERT_TRUE(Quad->InitResources(CommandList));
		});
	Durin::FlushRenderingCommands();
	auto Opaque = MakeMaterial(
		Durin::EMaterialBlendMode::Opaque, {0.72, 0.72, 0.72});

	constexpr size_t WarmupFrames = 30u;
	constexpr size_t MeasuredFrames = 120u;
	Durin::FSceneTestOwner SceneOwner;
	Durin::FScene& Scene = *SceneOwner;
	for (size_t Index = 0; Index < PrimitiveCount; ++Index)
	{
		const double Offset = static_cast<double>(Index % 8u) * 0.0001;
		Durin::FSceneInterfaceTestAccess::ReplacePrimitiveProxy(Scene,
			Durin::FPrimitiveComponentId(Index + 1u),
			std::make_unique<Durin::FStaticMeshSceneProxy>(
				Quad.get(),
				std::vector<Durin::FMaterialRenderProxyRef>{Opaque}),
			MakeTransform({.Translation = bBoxes ? Durin::FVector3{24.0 + Index * 3.0, -4.0 + Index * 2.0, 0.0} : Durin::FVector3{100.0, Offset, 0.0},
				.Scale = bBoxes ? Durin::FVector3{1.0} : Durin::FVector3{100.0, 100.0, 1.0}}));
	}
	Durin::FDirectionalLightSceneData Directional;
	Directional.Direction = {-1.0, 0.2, -0.25};
	Directional.Color = {1.0f, 1.0f, 1.0f};
	Directional.Intensity = 3.0f;
	Directional.bCastShadows = true;
	PublishLightForTest<Durin::FDirectionalLightSceneProxy>(
		Scene, Durin::FLightComponentId(100), Directional);
	Durin::FlushRenderingCommands();

	struct FProfile
	{
		std::vector<uint64> Logical;
		std::vector<uint64> Resources;
		std::vector<uint64> Submission;
		std::vector<uint64> GPU;
		std::vector<Durin::FGPUTimingQueryRHIRef> Queries;
		std::vector<uint64> Discovery;
		std::vector<uint64> StaticSpline;
		Durin::FViewRenderTelemetry LastTelemetry;
	};
	auto ProfileCandidate = [&](Durin::EDirectionalShadowCandidate Candidate) {
		auto Profile = std::make_shared<FProfile>();
		GPreparationTimingQueries = &Profile->Queries;
		Durin::SetShadowDepthTimingQuerySink(CapturePreparationTiming);
		Durin::EnqueueRenderCommand("ShadowBaselineCapture",
			[&Renderer, &Scene, Candidate, Profile](
				Durin::FRHICommandListImmediate& CommandList) {
				const auto Desc = Durin::FRHITextureCreateDesc::Create2D(
					"DirectionalShadowPreparationQualificationTarget",
					1920, 1080, Durin::EPixelFormat::SRGBA8_UNORM)
					.SetFlags(Durin::ETextureCreateFlags::RenderTargetable
						| Durin::ETextureCreateFlags::ShaderResource);
				Durin::FTextureRHIRef Target =
					Durin::GDynamicRHI->RHICreateTexture(CommandList, Desc);
				ASSERT_NE(Target, nullptr);
				for (size_t Frame = 0;
					 Frame < WarmupFrames + MeasuredFrames; ++Frame)
				{
					Durin::FSceneViewInitOptions View;
					constexpr double NearClip = 1.0;
					constexpr double FarClip = 300.0;
					const double YScale = 1.0 / std::tan(
						Durin::Math::DegreesToRadians(60.0) * 0.5);
					View.ProjectionMatrix = Durin::FMatrix(0.0);
					View.ProjectionMatrix[1][0] = YScale;
					View.ProjectionMatrix[2][1] = -YScale;
					View.ProjectionMatrix[0][2] =
						FarClip / (FarClip - NearClip);
					View.ProjectionMatrix[3][2] =
						-NearClip * FarClip / (FarClip - NearClip);
					View.ProjectionMatrix[0][3] = 1.0;
					View.UnconstrainedViewRect.Width = 1920;
					View.UnconstrainedViewRect.Height = 1080;
					View.Settings.Mode.VisibilityMode =
						Durin::EViewVisibilityMode::FrustumCullingDisabled;
					View.Settings.DirectionalShadow.Candidate = Candidate;
					View.Settings.DirectionalShadow.FilterQuality =
						Durin::EDirectionalShadowFilterQuality::Medium;
					View.Settings.DirectionalShadow.bEnableContactShadows = false;
					if (Frame == 0) ASSERT_TRUE(Durin::Tests::PrepareQualificationView(Renderer, CommandList, Durin::FSceneViewFamily(&Scene, View), Target));
					++Durin::GRenderFrameCounterRenderThread;
					CommandList.GetExecutor().SubmitBeginFrame();
					Renderer.BeginFrame_RenderThread(CommandList);
					const auto SubmissionStart = std::chrono::steady_clock::now();
					ASSERT_EQ(Renderer.RenderViewFamily_RenderThread(CommandList, Durin::FSceneViewFamily(&Scene, View), Target).Result,
						Durin::ERenderViewResult::Success);
					CommandList.GetExecutor().SubmitEndFrame();
					if (Frame >= WarmupFrames)
					{
						Profile->Submission.push_back(static_cast<uint64>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - SubmissionStart).count()));
						Profile->Resources.push_back(GLastTelemetry.DirectionalShadow.ShadowResourcePreparationNanoseconds);
						Profile->Logical.push_back(
							GLastTelemetry.DirectionalShadow.ShadowLogicalPreparationNanoseconds);
						Profile->Discovery.push_back(
							GLastTelemetry.DirectionalShadow.ShadowDiscoveryMembershipNanoseconds);
						Profile->StaticSpline.push_back(
							GLastTelemetry.DirectionalShadow.ShadowStaticSplinePreparationNanoseconds);
					}
				}
				Profile->LastTelemetry = GLastTelemetry;
			});
		Durin::FlushRenderingCommands();
		Durin::SetShadowDepthTimingQuerySink(nullptr);
		GPreparationTimingQueries = nullptr;
		for (uint32 Attempt = 0; Attempt < 100; ++Attempt)
		{
			if (std::ranges::all_of(Profile->Queries, [](const auto& Query) {
				return Query->GetResult().State == Durin::ERHIGPUTimingResultState::Ready;
			})) break;
			Durin::EnqueueRenderCommand("ShadowBaselineCapture", [](Durin::FRHICommandListImmediate& Commands) {
				++Durin::GRenderFrameCounterRenderThread;
				Commands.GetExecutor().SubmitBeginFrame();
				Commands.GetExecutor().SubmitEndFrame();
			});
			Durin::FlushRenderingCommands();
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		}
		EXPECT_EQ(Profile->Queries.size(), WarmupFrames + MeasuredFrames);
		for (size_t Index = WarmupFrames; Index < Profile->Queries.size(); ++Index)
		{
			const auto Result = Profile->Queries[Index]->GetResult();
			EXPECT_EQ(Result.State, Durin::ERHIGPUTimingResultState::Ready);
			if (Result.State == Durin::ERHIGPUTimingResultState::Ready) Profile->GPU.push_back(Result.DurationNanoseconds);
		}
		Profile->Queries.clear();
		return *Profile;
	};

	const FProfile SingleMap = ProfileCandidate(
		Durin::EDirectionalShadowCandidate::SingleMap);
	const FProfile ThreeCascades = ProfileCandidate(
		Durin::EDirectionalShadowCandidate::ThreeCascades);
	const FTimingSummary SingleLogical = SummarizeTimings(SingleMap.Logical);
	const FTimingSummary CascadeLogical = SummarizeTimings(ThreeCascades.Logical);
	const FTimingSummary CascadeDiscovery =
		SummarizeTimings(ThreeCascades.Discovery);
	const FTimingSummary CascadeStatic =
		SummarizeTimings(ThreeCascades.StaticSpline);

	ASSERT_EQ(SingleMap.Logical.size(), MeasuredFrames);
	ASSERT_EQ(ThreeCascades.Logical.size(), MeasuredFrames);
	EXPECT_EQ(ThreeCascades.LastTelemetry.DirectionalShadow.ShadowSceneTraversals, 1u);
	EXPECT_EQ(
		ThreeCascades.LastTelemetry.DirectionalShadow.ShadowUniqueSubmittedCasters,
		PrimitiveCount);
	const size_t UniqueEligible =
		ThreeCascades.LastTelemetry.DirectionalShadow.ShadowUniqueEligibleStaticMeshCasters
		+ ThreeCascades.LastTelemetry.DirectionalShadow.ShadowUniqueEligibleSplineMeshCasters;
	EXPECT_EQ(UniqueEligible, PrimitiveCount);
	EXPECT_EQ(
		ThreeCascades.LastTelemetry.DirectionalShadow.ShadowCascadeClassificationTests,
		UniqueEligible * Durin::DirectionalShadowCascadeCount);
	if (!bBoxes) EXPECT_GE(ThreeCascades.LastTelemetry.DirectionalShadow.ShadowMembershipPopcount * 2u, UniqueEligible * 3u);
	EXPECT_EQ(
		ThreeCascades.LastTelemetry.DirectionalShadow.ShadowStaticSplinePrimitiveFactBuilds,
		ThreeCascades.LastTelemetry.DirectionalShadow.ShadowMembershipPopcount);
	EXPECT_EQ(
		ThreeCascades.LastTelemetry.DirectionalShadow.ShadowSelectedLODFactBuilds,
		ThreeCascades.LastTelemetry.DirectionalShadow.ShadowMembershipPopcount);
	EXPECT_EQ(
		ThreeCascades.LastTelemetry.DirectionalShadow.ShadowStaticSplineSectionFactBuilds,
		ThreeCascades.LastTelemetry.DirectionalShadow.ShadowMembershipPopcount);
	EXPECT_GT(SingleLogical.MedianNanoseconds, 0u);
	EXPECT_GT(CascadeLogical.MedianNanoseconds, 0u);
	EXPECT_GT(CascadeDiscovery.MedianNanoseconds, 0u);
	EXPECT_GT(CascadeStatic.MedianNanoseconds, 0u);
	const char* CacheSetting = std::getenv("DURIN_MESH_DRAW_CACHE");
	if (bBoxes && (!CacheSetting || std::string_view(CacheSetting) != "off"))
	{
		EXPECT_EQ(ThreeCascades.LastTelemetry.DirectionalShadow.ShadowPrimitiveUniformUploads, 0u);
		// The local vertex factory reads GPUScene and skips fallback primitive uniforms.
		EXPECT_EQ(ThreeCascades.LastTelemetry.DirectionalShadow.ShadowPrimitiveUniformReuses, 0u);
		EXPECT_GT(ThreeCascades.LastTelemetry.DirectionalShadow.ShadowSuccessfulDraws, 0u);
		EXPECT_GT(ThreeCascades.LastTelemetry.DirectionalShadow.ShadowPersistentCommandHits, 0u);
		EXPECT_EQ(ThreeCascades.LastTelemetry.DirectionalShadow.ShadowPersistentCommandMisses, 0u);
	}
	std::cout
		<< "Directional shadow preparation qualification: primitives=" << PrimitiveCount << ",boxes=" << bBoxes << ",single_median_ns="
		<< SingleLogical.MedianNanoseconds
		<< ",single_p95_ns=" << SingleLogical.P95Nanoseconds
		<< ",cascade_median_ns=" << CascadeLogical.MedianNanoseconds
		<< ",cascade_p95_ns=" << CascadeLogical.P95Nanoseconds
		<< ",discovery_median_ns=" << CascadeDiscovery.MedianNanoseconds
		<< ",discovery_p95_ns=" << CascadeDiscovery.P95Nanoseconds
		<< ",static_median_ns=" << CascadeStatic.MedianNanoseconds
		<< ",static_p95_ns=" << CascadeStatic.P95Nanoseconds
		<< ",resource_median_ns=" << SummarizeTimings(ThreeCascades.Resources).MedianNanoseconds
		<< ",resource_p95_ns=" << SummarizeTimings(ThreeCascades.Resources).P95Nanoseconds
		<< ",submission_median_ns=" << SummarizeTimings(ThreeCascades.Submission).MedianNanoseconds
		<< ",shadow_gpu_median_ns=" << SummarizeTimings(ThreeCascades.GPU).MedianNanoseconds
		<< ",uploads=" << ThreeCascades.LastTelemetry.DirectionalShadow.ShadowPrimitiveUniformUploads
		<< ",reuses=" << ThreeCascades.LastTelemetry.DirectionalShadow.ShadowPrimitiveUniformReuses
		<< ",command_hits=" << ThreeCascades.LastTelemetry.DirectionalShadow.ShadowPersistentCommandHits
		<< ",command_misses=" << ThreeCascades.LastTelemetry.DirectionalShadow.ShadowPersistentCommandMisses
		<< ",unique=" << UniqueEligible
		<< ",membership="
		<< ThreeCascades.LastTelemetry.DirectionalShadow.ShadowMembershipPopcount << '\n';

	Durin::SetViewRenderTelemetrySink(nullptr);
	SceneOwner.Reset();
	RendererLifecycle.Shutdown();
	Durin::EnqueueRenderCommand("ShadowBaselineCapture",
		[&](Durin::FRHICommandListImmediate&) { Quad->ReleaseResources(); });
	Durin::FlushRenderingCommands();
	Durin::ShutdownRenderingThread();
	Durin::RHIExit();
}

TEST(FDirectionalShadowBaselineVulkanTests, ProfilesOccludedAndExposedMainViews)
{
	using namespace Durin;
	const char* Output = std::getenv("DURIN_OCCLUSION_CSV");
	if (!Output) GTEST_SKIP() << "Set DURIN_OCCLUSION_CSV in an exclusive timing lane.";
	std::ofstream Csv(Output);
	ASSERT_TRUE(Csv);
	Csv << "scene,block,enabled,frame,submitted,frustum_visible,culled,prepared,sections,prep_ns,gpu_ns,produced,ready_age_frames\n";
	const bool Reverse = std::getenv("DURIN_OCCLUSION_REVERSE") != nullptr;
	if (!GIsGameThreadIdInitialized)
	{
		GGameThreadId = FPlatformLTS::GetCurrentThreadId();
		GIsGameThreadIdInitialized = true;
	}
	FModuleManager::Get().LoadModule("RenderCore");
	RHIInit(Tests::GetVulkanEngineTestInitializationContext());
	InitRenderingThread();
	FRendererModule Renderer;
	FModuleTestHarness Lifecycle("SceneOcclusionTiming");
	Lifecycle.Start(Renderer);
	SetViewRenderTelemetrySink(CaptureTelemetry);
	auto Quad = MakeQuadRenderData();
	EnqueueRenderCommand("ShadowBaselineCapture", [&](FRHICommandListImmediate& Commands) { ASSERT_TRUE(Quad->InitResources(Commands)); });
	FlushRenderingCommands();
	{
		const auto Material = MakeMaterial(EMaterialBlendMode::Opaque, {0.72, 0.72, 0.72});
		for (const bool High : { !Reverse, Reverse })
		{
			FSceneTestOwner Owner;
			FScene& Scene = *Owner;
			auto Place = [&](uint32 Id, FVector3 Position, FVector3 Scale) {
				FSceneInterfaceTestAccess::AddPrimitiveProxy(Scene, FPrimitiveComponentId(Id),
					std::make_unique<FStaticMeshSceneProxy>(Quad.get(), std::vector{Material}),
					MakeTransform({.Translation = Position, .Scale = Scale}));
			};
			Place(1, {0, 0, High ? 0.7 : 0.1}, {0.94, 0.94, 1});
			for (uint32 Index = 0; Index < 511; ++Index)
				Place(Index + 2, {-0.83 + 0.055 * (Index % 31), -0.8 + 0.1 * (Index / 31), 0.35}, {0.018, 0.027, 1});
			FDirectionalLightSceneData Light;
			Light.Intensity = 3;
			Light.bCastShadows = false;
			PublishLightForTest<FDirectionalLightSceneProxy>(Scene, FLightComponentId(1), Light);
			auto State = Renderer.CreateViewState();
			FlushRenderingCommands();
			EnqueueRenderCommand("ShadowBaselineCapture", [&](FRHICommandListImmediate& Commands) {
				FSceneViewInitOptions View;
				View.ViewState = State.GetId();
				View.ProjectionMatrix[2][2] = -1;
				View.ProjectionMatrix[3][2] = 1;
				View.UnconstrainedViewRect.Width = 1920;
				View.UnconstrainedViewRect.Height = 1080;
				View.MaterialTimeSeconds = 0;
				const auto Target = GDynamicRHI->RHICreateTexture(Commands, FRHITextureCreateDesc::Create2D(
					"OcclusionTiming", 1920, 1080, EPixelFormat::SRGBA8_UNORM).SetFlags(
						ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource | ETextureCreateFlags::CPUReadback));
				ASSERT_TRUE(Target);
				FSceneViewRenderOptions Options;
				ASSERT_TRUE(Tests::PrepareQualificationView(Renderer, Commands, Durin::FSceneViewFamily(&Scene, View, Options), Target));
				auto BeginFrame = [&] {
					++GRenderFrameCounterRenderThread;
					Commands.GetExecutor().SubmitBeginFrame();
					Renderer.BeginFrame_RenderThread(Commands);
				};
				// Pixel readbacks are confined to a separate replay. They would serialize the timing lane.
				std::array<FByteBuffer, 8> Reference;
				for (const bool Enabled : {false, true})
				{
					Options.bEnableOcclusionHistory = Enabled;
					for (size_t Frame = 0; Frame < Reference.size(); ++Frame)
					{
						View.bDiscardHistory = Frame == 0 || Frame == 5;
						View.ViewMatrix = Frame == 5 || Frame == 6 ? MakeTransform({.RotationYDegrees = 65}) : FMatrix(1);
						BeginFrame();
						ASSERT_EQ(Renderer.RenderViewFamily_RenderThread(Commands, Durin::FSceneViewFamily(&Scene, View, Options), Target).Result, ERenderViewResult::Success);
						FByteBuffer Pixels;
						ASSERT_TRUE(GDynamicRHI->RHIReadTexture2D(Commands, Target, 0, 0, Pixels));
						if (Enabled) EXPECT_TRUE(Pixels == Reference[Frame]) << Frame;
						else Reference[Frame] = std::move(Pixels);
						Commands.GetExecutor().SubmitEndFrame();
					}
				}
				View.bDiscardHistory = false;
				constexpr int Warm = 30, Count = 120;
				struct FSample
				{
					FGPUTimingQueryRHIRef Query;
					std::shared_ptr<FOcclusionFeedback> Feedback;
					bool Produced = false;
					int Age = -1;
					uint64 Prepare = 0;
					FVisibilityRenderTelemetry Visibility;
					size_t Prepared = 0, Sections = 0;
				};
				for (int Block = 0; Block < 6; ++Block)
				{
					Options.bEnableOcclusionHistory = (Block == 1 || Block == 2 || Block == 5) != Reverse;
					std::array<FSample, Count> Rows;
					for (auto& Row : Rows) { Row.Query = GDynamicRHI->RHICreateGPUTimingQuery(); ASSERT_TRUE(Row.Query); }
					std::vector<int> Pending;
					auto Poll = [&](int Frame) {
						std::erase_if(Pending, [&](int Index) {
							auto& Row = Rows[Index];
							if (Row.Feedback->Readback.IsReady()) Row.Age = Frame - Index;
							else if (Row.Feedback->Readback.IsInFlight() || Frame - Index <= 2) return false;
							Row.Feedback.reset();
							return true;
						});
					};
					for (int Frame = -Warm; Frame < Count; ++Frame)
					{
						BeginFrame();
						Poll(Frame);
						FRendererQualificationPolicy Policy;
						std::chrono::steady_clock::time_point Start;
						if (Frame >= 0) Policy.ObserveAdmittedDraws = [&](const FSceneRenderPlan& Plan) {
							auto& Row = Rows[Frame];
							Row.Prepare = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - Start).count();
							Row.Feedback = Plan.OcclusionFeedback;
							Row.Produced = Row.Feedback != nullptr;
							if (Row.Feedback) Pending.push_back(Frame);
							Commands.BeginGPUTimingQuery(Row.Query);
						};
						FScopedRendererQualificationPolicy Observe(Policy);
						Start = std::chrono::steady_clock::now();
						ASSERT_EQ(Renderer.RenderViewFamily_RenderThread(Commands, Durin::FSceneViewFamily(&Scene, View, Options), Target).Result, ERenderViewResult::Success);
						if (Frame >= 0)
						{
							auto& Row = Rows[Frame];
							Commands.EndGPUTimingQuery(Row.Query);
							Row.Visibility = GLastTelemetry.Visibility;
							Row.Prepared = GLastTelemetry.StaticMesh.PreparedStaticMeshPrimitives;
							Row.Sections = GLastTelemetry.StaticMesh.PreparedStaticMeshSections;
						}
						Commands.GetExecutor().SubmitEndFrame();
					}
					for (int Frame = Count; Frame < Count + 120; ++Frame)
					{
						BeginFrame();
						Poll(Frame);
						Commands.GetExecutor().SubmitEndFrame();
						if (Pending.empty() && Rows.back().Query->GetResult().State == ERHIGPUTimingResultState::Ready) break;
					}
					for (int Frame = 0; Frame < Count; ++Frame)
					{
						auto& Row = Rows[Frame];
						const auto GPU = Row.Query->GetResult();
						ASSERT_EQ(GPU.State, ERHIGPUTimingResultState::Ready);
						Csv << (High ? "high" : "low") << ',' << Block << ',' << Options.bEnableOcclusionHistory << ',' << Frame
							<< ',' << Row.Visibility.SubmittedPrimitives << ',' << Row.Visibility.VisiblePrimitives << ',' << Row.Visibility.OcclusionCulledPrimitives
							<< ',' << Row.Prepared << ',' << Row.Sections << ',' << Row.Prepare << ',' << GPU.DurationNanoseconds
							<< ',' << Row.Produced << ',' << Row.Age << '\n';
					}
					Csv.flush();
				}
			});
			FlushRenderingCommands();
		}
	}
	SetViewRenderTelemetrySink(nullptr);
	Lifecycle.Shutdown();
	EnqueueRenderCommand("ShadowBaselineCapture", [&](FRHICommandListImmediate&) { Quad->ReleaseResources(); });
	FlushRenderingCommands();
	ShutdownRenderingThread();
	RHIExit();
}

TEST(FDirectionalShadowBaselineVulkanTests, ProfilesFrozenHighOverlapPreparationFixture)
{
	ProfileShadowPreparation(128u, false);
}

TEST(FDirectionalShadowBaselineVulkanTests, ProfilesFiveBoxesWithPersistentDrawCommands)
{
	ProfileShadowPreparation(5u, true);
}

TEST(FDirectionalShadowBaselineVulkanTests, ContactShadowRunsAndDarkensNearFieldBounded)
{
	if (!Durin::GIsGameThreadIdInitialized)
	{
		Durin::GGameThreadId = Durin::FPlatformLTS::GetCurrentThreadId();
		Durin::GIsGameThreadIdInitialized = true;
	}
	ASSERT_EQ(Durin::GDynamicRHI, nullptr);
	Durin::FModuleManager::Get().LoadModule("RenderCore");
	Durin::RHIInit(Durin::Tests::GetVulkanEngineTestInitializationContext());
	ASSERT_NE(Durin::GDynamicRHI, nullptr);
	Durin::InitRenderingThread();
	Durin::FRendererModule Renderer;
	Durin::FModuleTestHarness RendererLifecycle(
		"DirectionalContactShadowRendererTest"
	);
	RendererLifecycle.Start(Renderer);
	Durin::SetViewRenderTelemetrySink(CaptureTelemetry);

	auto Quad = MakeQuadRenderData();
	Durin::EnqueueRenderCommand("ShadowBaselineCapture",
		[&](Durin::FRHICommandListImmediate& CommandList) {
			ASSERT_TRUE(Quad->InitResources(CommandList));
		}
	);
	Durin::FlushRenderingCommands();
	auto Opaque = MakeMaterial(
		Durin::EMaterialBlendMode::Opaque,
		{0.72, 0.72, 0.72},
		Durin::EMaterialShadingModel::DefaultLit,
		{0.0, 0.0, 1.1}
	);

	// Ground quad plus a floating occluder: the exact contact-detachment
	// scenario where necessary bias leaves a detached shadow the screen-space
	// supplement should refill.
	Durin::FSceneTestOwner SceneOwner;
	Durin::FScene& Scene = *SceneOwner;
	// Runtime components also register in this scene and receive IDs starting at one.
	constexpr Durin::FPrimitiveComponentId GroundId{10001}, OccluderId{10002}, WallId{10003};
	Durin::FSceneInterfaceTestAccess::ReplacePrimitiveProxy(Scene, GroundId, std::make_unique<Durin::FStaticMeshSceneProxy>(Quad.get(), std::vector<Durin::FMaterialRenderProxyRef>{Opaque}), MakeTransform({.Translation = {0.0, 0.0, -0.5}, .Scale = {0.82, 0.82, 1.0}}));
	Durin::FSceneInterfaceTestAccess::ReplacePrimitiveProxy(Scene, OccluderId, std::make_unique<Durin::FStaticMeshSceneProxy>(Quad.get(), std::vector<Durin::FMaterialRenderProxyRef>{Opaque}), MakeTransform({.Translation = {-0.18, 0.08, -0.4}, .Scale = {0.22, 0.18, 1.0}}));
	// A vertical wall whose visible face is back-facing relative to the light:
	// the screen-space supplement must NOT self-occlude it. The camera looks
	// toward -z (projection maps smaller z to nearer), so the floor at negative
	// z presents its +z face, which faces the light.
	Durin::FSceneInterfaceTestAccess::ReplacePrimitiveProxy(Scene, WallId, std::make_unique<Durin::FStaticMeshSceneProxy>(Quad.get(), std::vector<Durin::FMaterialRenderProxyRef>{Opaque}), MakeTransform({.Translation = {-0.35, 0.0, -0.45}, .Scale = {0.25, 0.25, 1.0}, .RotationYDegrees = 90.0}));
	Durin::FDirectionalLightSceneData Directional;
	Directional.Direction = {0.35, 0.2, -1.0};
	Directional.Color = {1.0f, 1.0f, 1.0f};
	Directional.Intensity = 3.0f;
	Directional.bCastShadows = true;
	auto* DirectionalToken = PublishLightForTest<Durin::FDirectionalLightSceneProxy>(
		Scene, Durin::FLightComponentId(100), Directional);
	Durin::FlushRenderingCommands();

	auto RenderCapture = [&](bool bEnableContactShadows,
							 bool bShowContactShadowDebug,
							 Durin::FByteBuffer& OutPixels,
							 bool bPerspective = false,
							 Durin::FByteBuffer* HDRSceneColorPixels = nullptr,
							 Durin::FByteBuffer* HDRPostProcessInputPixels = nullptr,
							 bool bEnableGBufferQualification = false,
							 Durin::FByteBuffer* GBufferMaterialPixels = nullptr,
							 Durin::FByteBuffer* GBufferSurfacePixels = nullptr,
							 Durin::EGBufferDebugMode GBufferDebugMode =
								 Durin::EGBufferDebugMode::Disabled,
							 Durin::FByteBuffer* GBufferNormalsPixels = nullptr,
							 Durin::FByteBuffer* GBufferEmissivePixels = nullptr,
							 Durin::ERenderMode RenderMode = Durin::ERenderMode::Lit,
							 bool bEnableDeferredDirectional = false,
							 Durin::EDeferredDirectionalDebugMode DeferredDebugMode =
								 Durin::EDeferredDirectionalDebugMode::Disabled,
							 Durin::FByteBuffer* DeferredDirectionalPixels = nullptr,
							 Durin::EDirectionalShadowCandidate ShadowCandidate =
								 Durin::EDirectionalShadowCandidate::SingleMap,
							 Durin::EDirectionalShadowFilterQuality ShadowFilter =
							 Durin::EDirectionalShadowFilterQuality::Low,
							 Durin::EDirectionalShadowDiagnosticMode ShadowDiagnostic =
								 Durin::EDirectionalShadowDiagnosticMode::Lit,
								 float AspectRatioConstraint = 0.0f,
								 bool bForceFragmentContactVisibility = false,
							 float CameraTranslationX = 0.0f,
							 bool bReversedZ = false)
		-> Durin::FViewRenderTelemetry {
		auto Pixels = std::make_shared<Durin::FByteBuffer>();
		GHDRSceneColorPixels = HDRSceneColorPixels;
		GHDRPostProcessInputPixels = HDRPostProcessInputPixels;
		Durin::SetHDRSceneColorCaptureSink(CaptureHDRSceneColor);
		GGBufferMaterialPixels = GBufferMaterialPixels;
		GGBufferNormalsPixels = GBufferNormalsPixels;
		GGBufferSurfacePixels = GBufferSurfacePixels;
		GGBufferEmissivePixels = GBufferEmissivePixels;
		Durin::SetGBufferCaptureSink(CaptureGBuffer);
		GDeferredDirectionalPixels = DeferredDirectionalPixels;
		Durin::SetDeferredDirectionalCaptureSink(
			CaptureDeferredDirectional
		);
		CaptureReadyShadowFrame(Renderer,
			[&Renderer, &Scene, bEnableContactShadows,
			 bShowContactShadowDebug, bPerspective,
			 bEnableGBufferQualification, GBufferDebugMode, RenderMode,
			 bEnableDeferredDirectional, DeferredDebugMode, ShadowCandidate,
			 ShadowFilter, ShadowDiagnostic, AspectRatioConstraint,
			 bForceFragmentContactVisibility, CameraTranslationX, bReversedZ, Pixels](
				Durin::FRHICommandListImmediate& CommandList, const auto& RenderReadyView
			) {
				const auto Desc = Durin::FRHITextureCreateDesc::Create2D(
									  "ContactShadowCapture", CaptureWidth, CaptureHeight,
									  Durin::EPixelFormat::SRGBA8_UNORM
				)
									  .SetFlags(Durin::ETextureCreateFlags::RenderTargetable | Durin::ETextureCreateFlags::ShaderResource | Durin::ETextureCreateFlags::CPUReadback);
				Durin::FTextureRHIRef Target =
					Durin::GDynamicRHI->RHICreateTexture(CommandList, Desc);
				ASSERT_NE(Target, nullptr);
				Durin::FSceneViewInitOptions View;
				if (bPerspective)
				{
					// Look down world -Z while preserving world X/Y as screen X/Y.
					View.ViewLocation = {0.0, 0.0, 1.0};
					View.ViewMatrix = Durin::FMatrix(0.0);
					View.ViewMatrix[2][0] = -1.0;
					View.ViewMatrix[3][0] = 1.0;
					View.ViewMatrix[0][1] = 1.0;
					View.ViewMatrix[1][2] = -1.0;
					View.ViewMatrix[3][3] = 1.0;
					constexpr double NearClip = 0.1;
					constexpr double FarClip = 10.0;
					const double YScale = 1.0 / std::tan(Durin::Math::DegreesToRadians(60.0) * 0.5);
					View.ProjectionMatrix = Durin::FMatrix(0.0);
					View.ProjectionMatrix[1][0] = YScale;
					View.ProjectionMatrix[2][1] = -YScale;
					View.ProjectionMatrix[0][2] =
						FarClip / (FarClip - NearClip);
					View.ProjectionMatrix[3][2] =
						-NearClip * FarClip / (FarClip - NearClip);
					View.ProjectionMatrix[0][3] = 1.0;
				}
				else
				{
					View.ViewMatrix = Durin::FMatrix(1.0);
					View.ProjectionMatrix = Durin::FMatrix(1.0);
					View.ProjectionMatrix[2][2] = -1.0;
					View.ProjectionMatrix[3][2] = 0.0;
				}
				if (bReversedZ)
				{
					View.DepthConvention = Durin::ESceneDepthConvention::ReversedZ;
					for (uint32 Column = 0; Column < 4; ++Column)
						View.ProjectionMatrix[Column][2] =
							View.ProjectionMatrix[Column][3] - View.ProjectionMatrix[Column][2];
				}
				View.ViewLocation.x = CameraTranslationX;
				View.ViewMatrix[3][bPerspective ? 1 : 0] = -CameraTranslationX;
				View.UnconstrainedViewRect.Width = CaptureWidth;
				View.UnconstrainedViewRect.Height = CaptureHeight;
				View.AspectRatioConstraint = AspectRatioConstraint;
				View.Settings.Mode.VisibilityMode =
					Durin::EViewVisibilityMode::FrustumCullingDisabled;
				View.Settings.Mode.RenderMode = RenderMode;
				View.Settings.DirectionalShadow.Candidate = ShadowCandidate;
				View.Settings.DirectionalShadow.FilterQuality = ShadowFilter;
				View.Settings.DirectionalShadow.DiagnosticMode = ShadowDiagnostic;
				View.Settings.DirectionalShadow.bEnableContactShadows = bEnableContactShadows;
				View.Settings.DirectionalShadow.bShowContactDebug =
					bShowContactShadowDebug;
				View.Settings.DirectionalShadow.ContactRoutePreference =
					bForceFragmentContactVisibility
						? Durin::EContactShadowRoutePreference::Fragment
						: Durin::EContactShadowRoutePreference::Auto;
				Durin::FSceneViewRenderOptions RenderOptions;
				RenderOptions.GBufferDebugMode = GBufferDebugMode;
				RenderOptions.DeferredDirectionalDebugMode = DeferredDebugMode;
				Durin::FScopedRendererQualificationPolicy Qualification({
					.bEnableGBuffer = bEnableGBufferQualification,
					.bEnableDeferredDirectional = bEnableDeferredDirectional,
					.bForceFragmentContactVisibility =
						bForceFragmentContactVisibility});
				if (!RenderReadyView(Durin::FSceneViewFamily(&Scene, View, RenderOptions), Target)) return;
				ASSERT_TRUE(Durin::GDynamicRHI->RHIReadTexture2D(
					CommandList, Target, 0, 0, *Pixels
				));
			}
		);
		Durin::SetHDRSceneColorCaptureSink(nullptr);
		Durin::SetGBufferCaptureSink(nullptr);
		Durin::SetDeferredDirectionalCaptureSink(nullptr);
		GHDRSceneColorPixels = nullptr;
		GHDRPostProcessInputPixels = nullptr;
		GGBufferMaterialPixels = nullptr;
		GGBufferNormalsPixels = nullptr;
		GGBufferSurfacePixels = nullptr;
		GGBufferEmissivePixels = nullptr;
		GDeferredDirectionalPixels = nullptr;
		EXPECT_EQ(Pixels->size(), static_cast<size_t>(CaptureWidth) * CaptureHeight * 4u);
		OutPixels = std::move(*Pixels);
		return GLastTelemetry;
	};

	Durin::FByteBuffer PixelsOff;
	Durin::FByteBuffer HDRSceneOff;
	Durin::FByteBuffer HDRInputOff;
	const Durin::FViewRenderTelemetry TelemetryOff =
		RenderCapture(false, false, PixelsOff, false, &HDRSceneOff, &HDRInputOff);
	Durin::FByteBuffer PixelsOn;
	Durin::FByteBuffer HDRSceneOn;
	Durin::FByteBuffer HDRInputOn;
	const Durin::FViewRenderTelemetry TelemetryOn =
		RenderCapture(true, false, PixelsOn, false, &HDRSceneOn, &HDRInputOn);
	Durin::FByteBuffer GBufferPixels;
	Durin::FByteBuffer GBufferMaterialPixels;
	Durin::FByteBuffer GBufferNormalsPixels;
	Durin::FByteBuffer GBufferSurfacePixels;
	Durin::FByteBuffer GBufferEmissivePixels;
	const Durin::FViewRenderTelemetry GBufferTelemetry =
		RenderCapture(false, false, GBufferPixels, false, nullptr, nullptr, true, &GBufferMaterialPixels, &GBufferSurfacePixels, Durin::EGBufferDebugMode::Disabled, &GBufferNormalsPixels, &GBufferEmissivePixels);

	// Stage 2 keeps the deferred target isolated and explicitly unshadowed.
	// Disable the forward shadow for this A/B slice, then restore it before the
	// contact/shadow assertions below.
	Directional.bCastShadows = false;
	Durin::FSceneInterfaceTestAccess::TryRemoveLightProxy(Scene, DirectionalToken);
	DirectionalToken = PublishLightForTest<Durin::FDirectionalLightSceneProxy>(
		Scene, Durin::FLightComponentId(100), Directional);
	Durin::FlushRenderingCommands();
	Durin::FByteBuffer ForwardOnlyOutput;
	Durin::FByteBuffer ForwardOnlyHDR;
	RenderCapture(false, false, ForwardOnlyOutput, false, &ForwardOnlyHDR);
	Durin::FByteBuffer DeferredOutput;
	Durin::FByteBuffer DeferredForwardHDR;
	Durin::FByteBuffer DeferredHDR;
	const Durin::FViewRenderTelemetry DeferredTelemetry = RenderCapture(
		false, false, DeferredOutput, false, &DeferredForwardHDR,
		nullptr, false, nullptr, nullptr,
		Durin::EGBufferDebugMode::Disabled, nullptr, nullptr,
		Durin::ERenderMode::Lit, true,
		Durin::EDeferredDirectionalDebugMode::Final, &DeferredHDR
	);
	EXPECT_EQ(DeferredOutput, ForwardOnlyOutput);
	EXPECT_EQ(DeferredForwardHDR, ForwardOnlyHDR);
	EXPECT_EQ(DeferredTelemetry.Deferred.DeferredDirectionalEnabledViews, 1u);
	EXPECT_EQ(DeferredTelemetry.Deferred.DeferredDirectionalUnavailableViews, 0u);
	EXPECT_EQ(DeferredTelemetry.Deferred.DeferredDirectionalPassFailures, 0u);
	EXPECT_EQ(DeferredTelemetry.Deferred.DeferredDirectionalDebugViews, 1u);
	EXPECT_EQ(DeferredTelemetry.Deferred.DeferredDirectionalOutputBytes, Durin::FDeferredDirectionalLightingRenderer::CalculateTargetBytes(CaptureWidth, CaptureHeight));
	ASSERT_EQ(DeferredHDR.size(), ForwardOnlyHDR.size());
	ASSERT_EQ(DeferredHDR.size(), static_cast<size_t>(CaptureWidth) * CaptureHeight * 8u);

	auto DecodeHalf = [](const std::byte* Bytes) {
		const uint16 Bits = static_cast<uint16>(ByteValue(Bytes[0]))
								   | static_cast<uint16>(ByteValue(Bytes[1]) << 8);
		const bool bNegative = (Bits & 0x8000u) != 0;
		const uint32 Exponent = (Bits >> 10) & 0x1fu;
		const uint32 Mantissa = Bits & 0x3ffu;
		double Value = 0.0;
		if (Exponent == 0)
			Value = std::ldexp(static_cast<double>(Mantissa), -24);
		else if (Exponent == 31)
			Value = Mantissa == 0 ? std::numeric_limits<double>::infinity() : std::numeric_limits<double>::quiet_NaN();
		else
			Value = std::ldexp(
				static_cast<double>(1024u + Mantissa),
				static_cast<int>(Exponent) - 25
			);
		return bNegative ? -Value : Value;
	};
	auto ToDisplayByte = [](double SceneLinear) {
		const double X = std::max(SceneLinear, 0.0);
		const double Mapped = std::clamp(
			(X * (2.51 * X + 0.03))
				/ (X * (2.43 * X + 0.59) + 0.14),
			0.0, 1.0
		);
		const double Encoded = Mapped <= 0.0031308 ? 12.92 * Mapped : 1.055 * std::pow(Mapped, 1.0 / 2.4) - 0.055;
		return static_cast<int>(std::lround(
			std::clamp(Encoded, 0.0, 1.0) * 255.0
		));
	};
	auto ExpectDeferredParity = [&](const Durin::FByteBuffer& Forward,
									const Durin::FByteBuffer& Deferred,
									const Durin::FByteBuffer& Surface,
									std::string_view Label = {}, bool bCompareBackground = true) {
		SCOPED_TRACE(Label);
		ASSERT_EQ(Forward.size(), Deferred.size());
		ASSERT_EQ(Forward.size(), static_cast<size_t>(CaptureWidth) * CaptureHeight * 8u);
		std::vector<int> DisplayErrors;
		double DisplayErrorSum = 0.0;
		for (size_t Pixel = 0;
			 Pixel < Surface.size() / 4u; ++Pixel)
		{
			const bool bValid =
				Surface[Pixel * 4u + 3u] != std::byte{0};
			const size_t HDROffset = Pixel * 8u;
			if (!bValid)
			{
				if (bCompareBackground) EXPECT_EQ(std::memcmp(Deferred.data() + HDROffset, Forward.data() + HDROffset, 8), 0);
				continue;
			}
			for (size_t Channel = 0; Channel < 3; ++Channel)
			{
				const double ForwardValue = DecodeHalf(
					Forward.data() + HDROffset + Channel * 2u
				);
				const double DeferredValue = DecodeHalf(
					Deferred.data() + HDROffset + Channel * 2u
				);
				ASSERT_TRUE(std::isfinite(ForwardValue));
				ASSERT_TRUE(std::isfinite(DeferredValue));
				const int Error = std::abs(
					ToDisplayByte(ForwardValue) - ToDisplayByte(DeferredValue)
				);
				DisplayErrors.push_back(Error);
				DisplayErrorSum += Error;
			}
			EXPECT_LE(std::abs(DecodeHalf(Forward.data() + HDROffset + 6u) - DecodeHalf(Deferred.data() + HDROffset + 6u)), 1.0 / 510.0);
		}
		ASSERT_FALSE(DisplayErrors.empty());
		std::ranges::sort(DisplayErrors);
		EXPECT_LE(DisplayErrorSum / DisplayErrors.size(), 1.0);
		EXPECT_LE(DisplayErrors[static_cast<size_t>(0.99 * static_cast<double>(DisplayErrors.size() - 1u))], 3);
		EXPECT_LE(DisplayErrors.back(), 18);
	};
	ExpectDeferredParity(ForwardOnlyHDR, DeferredHDR, GBufferSurfacePixels);
	Durin::FByteBuffer HybridOutput;
	Durin::FByteBuffer HybridHDR;
	const Durin::FViewRenderTelemetry HybridTelemetry = RenderCapture(
		false, false, HybridOutput, false, &HybridHDR, nullptr,
		false, nullptr, nullptr, Durin::EGBufferDebugMode::Disabled,
		nullptr, nullptr, Durin::ERenderMode::Lit, false,
		Durin::EDeferredDirectionalDebugMode::Disabled, nullptr,
		Durin::EDirectionalShadowCandidate::SingleMap,
		Durin::EDirectionalShadowFilterQuality::Low,
		Durin::EDirectionalShadowDiagnosticMode::Lit, 0.0f
	);
	ExpectDeferredParity(ForwardOnlyHDR, HybridHDR, GBufferSurfacePixels);
	EXPECT_EQ(HybridTelemetry.Deferred.HybridDeferredEnabledViews, 1u);

	auto Translucent = MakeMaterial(Durin::EMaterialBlendMode::Translucent, {0.1, 0.8, 0.25}, Durin::EMaterialShadingModel::DefaultLit, Durin::FVector3(0.0), 0.45);
	auto MixedUnlit = MakeMaterial(Durin::EMaterialBlendMode::Opaque, {0.12, 0.18, 0.75}, Durin::EMaterialShadingModel::Unlit, {2.0, 0.25, 0.1});
	Durin::FSceneInterfaceTestAccess::ReplacePrimitiveProxy(Scene, OccluderId, std::make_unique<Durin::FStaticMeshSceneProxy>(Quad.get(), std::vector<Durin::FMaterialRenderProxyRef>{Translucent}), MakeTransform({.Translation = {-0.18, 0.08, -0.4}, .Scale = {0.22, 0.18, 1.0}}));
	Durin::FSceneInterfaceTestAccess::ReplacePrimitiveProxy(Scene, WallId, std::make_unique<Durin::FStaticMeshSceneProxy>(Quad.get(), std::vector<Durin::FMaterialRenderProxyRef>{MixedUnlit}), MakeTransform({.Translation = {-0.35, 0.0, -0.45}, .Scale = {0.25, 0.25, 1.0}, .RotationYDegrees = 90.0}));
	Durin::FlushRenderingCommands();
	Durin::FByteBuffer MixedForwardOutput;
	Durin::FByteBuffer MixedForwardHDR;
	RenderCapture(false, false, MixedForwardOutput, false, &MixedForwardHDR);
	Durin::FByteBuffer MixedHybridOutput;
	Durin::FByteBuffer MixedHybridHDR;
	Durin::FByteBuffer MixedSurface;
	const Durin::FViewRenderTelemetry MixedHybridTelemetry = RenderCapture(
		false, false, MixedHybridOutput, false, &MixedHybridHDR, nullptr,
		false, nullptr, &MixedSurface, Durin::EGBufferDebugMode::Disabled,
		nullptr, nullptr, Durin::ERenderMode::Lit, false,
		Durin::EDeferredDirectionalDebugMode::Disabled, nullptr,
		Durin::EDirectionalShadowCandidate::SingleMap,
		Durin::EDirectionalShadowFilterQuality::Low,
		Durin::EDirectionalShadowDiagnosticMode::Lit, 0.0f
	);
	ExpectDeferredParity(MixedForwardHDR, MixedHybridHDR, MixedSurface, "base-pass-unlit-translucent");
	EXPECT_EQ(MixedHybridTelemetry.GBuffer.GBufferAttemptedDraws, 2u);
	EXPECT_EQ(MixedHybridTelemetry.GBuffer.GBufferSkippedDraws, 1u);
	EXPECT_EQ(MixedHybridTelemetry.Deferred.HybridDeferredEnabledViews, 1u);
	{
		using namespace Durin;
		TStrongObjectPtr<DMaterial> Masked(NewObject<DMaterial>());
		FMaterialStaticProperties Properties;
		Properties.ShadingModel = EMaterialShadingModel::Unlit;
		Properties.BlendMode = EMaterialBlendMode::Masked;
		Properties.bTwoSided = true;
		Properties.OpacityMaskThreshold = 0.5f;
		Properties.DepthWritePolicy = EMaterialDepthWritePolicy::Disabled;
		ASSERT_TRUE(Masked->SetStaticProperties(Properties));
		TStrongObjectPtr<DMaterialExpressionTextureCoordinates> UV(NewObject<DMaterialExpressionTextureCoordinates>());
		TStrongObjectPtr<DMaterialExpressionComponentMask> U(NewObject<DMaterialExpressionComponentMask>());
		UV->Id = {1, 2, 3, 1};
		U->Id = {1, 2, 3, 2};
		U->Input = {UV.Get()};
		U->SetChannels({true, false, false, false});
		FMaterialRootInputs Outputs;
		Outputs.Get(EMaterialProperty::MP_EmissiveColor).SetConstant({4.f, 0.f, 0.f});
		Outputs.Get(EMaterialProperty::MP_OpacityMask) = {U.Get()};
		const std::array<DMaterialExpression*, 2> Expressions{UV.Get(), U.Get()};
		const auto Validation = Masked->SetMaterialExpressions(Expressions, Outputs);
		ASSERT_TRUE(Validation) << Validation.Diagnostics.front().Message;
		ASSERT_TRUE(Masked->CompileEdits());
		FAssetCompilingManager::Get().FinishCompilationForObject(*Masked);
		ASSERT_TRUE(Masked->GetGameThreadShaderMap());
		FSceneInterfaceTestAccess::RemovePrimitiveProxy(Scene, OccluderId);
		for (const bool bMasked : {false, true})
		for (const bool bInFront : {false, true})
		{
			SCOPED_TRACE(std::format("masked={} inFront={}", bMasked, bInFront));
			const auto Material = bMasked ? Masked->GetRenderProxy() : MixedUnlit;
			FSceneInterfaceTestAccess::ReplacePrimitiveProxy(Scene, WallId,
				std::make_unique<FStaticMeshSceneProxy>(Quad.get(), std::vector<FMaterialRenderProxyRef>{Material}),
				MakeTransform({.Translation = {0, 0, bInFront ? -0.25 : -0.75}, .Scale = {0.5, 0.5, 1}}));
			FlushRenderingCommands();
			FByteBuffer Color, HDR, Surface, Depth;
			GGBufferDepthPixels = &Depth;
			const auto Stats = RenderCapture(false, false, Color, false, &HDR, nullptr, true, nullptr, &Surface);
			GGBufferDepthPixels = nullptr;
			ASSERT_EQ(Stats.GBuffer.GBufferSuccessfulDraws, 2u);
			ASSERT_EQ(Depth.size(), CaptureWidth * CaptureHeight * sizeof(float));
			ASSERT_EQ(Surface.size(), CaptureWidth * CaptureHeight * 4u);
			ASSERT_EQ(HDR.size(), CaptureWidth * CaptureHeight * 8u);
			for (const bool bRight : {false, true})
			{
				const size_t Pixel = CaptureWidth * (CaptureHeight / 2) + CaptureWidth / 2 + (bRight ? 24 : -24);
				const bool bUnlit = bInFront && (!bMasked || bRight);
				float DeviceDepth;
				std::memcpy(&DeviceDepth, Depth.data() + Pixel * sizeof(float), sizeof(float));
				EXPECT_NEAR(DeviceDepth, bUnlit ? 0.25f : 0.5f, 1e-5f);
				EXPECT_EQ(std::to_integer<uint32>(Surface[Pixel * 4 + 3]) & 3u, bUnlit ? 0u : 1u);
				if (bUnlit) EXPECT_NEAR(DecodeHalf(HDR.data() + Pixel * 8), bMasked ? 4.0 : 2.12, 0.01);
				else EXPECT_GE(DecodeHalf(HDR.data() + Pixel * 8 + 4), 1.09);
			}
		}
	}
	Durin::FSceneInterfaceTestAccess::ReplacePrimitiveProxy(Scene, OccluderId, std::make_unique<Durin::FStaticMeshSceneProxy>(Quad.get(), std::vector<Durin::FMaterialRenderProxyRef>{Opaque}), MakeTransform({.Translation = {-0.18, 0.08, -0.4}, .Scale = {0.22, 0.18, 1.0}}));
	Durin::FSceneInterfaceTestAccess::ReplacePrimitiveProxy(Scene, WallId, std::make_unique<Durin::FStaticMeshSceneProxy>(Quad.get(), std::vector<Durin::FMaterialRenderProxyRef>{Opaque}), MakeTransform({.Translation = {-0.35, 0.0, -0.45}, .Scale = {0.25, 0.25, 1.0}, .RotationYDegrees = 90.0}));
	Durin::FlushRenderingCommands();

	const std::array DeferredDebugModes{
		Durin::EDeferredDirectionalDebugMode::DecodedMaterial,
		Durin::EDeferredDirectionalDebugMode::Directional,
		Durin::EDeferredDirectionalDebugMode::Local,
		Durin::EDeferredDirectionalDebugMode::Environment,
		Durin::EDeferredDirectionalDebugMode::Emissive,
		Durin::EDeferredDirectionalDebugMode::Alpha,
		Durin::EDeferredDirectionalDebugMode::Final
	};
	std::vector<Durin::FByteBuffer> DeferredDebugImages;
	for (const Durin::EDeferredDirectionalDebugMode Mode : DeferredDebugModes)
	{
		auto& Image = DeferredDebugImages.emplace_back();
		Durin::FByteBuffer IgnoredOutput;
		const Durin::FViewRenderTelemetry Telemetry = RenderCapture(
			false, false, IgnoredOutput, false, nullptr, nullptr,
			false, nullptr, nullptr, Durin::EGBufferDebugMode::Disabled,
			nullptr, nullptr, Durin::ERenderMode::Lit, true, Mode, &Image
		);
		EXPECT_EQ(Telemetry.Deferred.DeferredDirectionalEnabledViews, 1u);
		EXPECT_EQ(Telemetry.Deferred.DeferredDirectionalDebugViews, 1u);
		EXPECT_EQ(Telemetry.Deferred.DeferredDirectionalPassFailures, 0u);
		EXPECT_EQ(Image.size(), DeferredHDR.size());
		EXPECT_TRUE(std::ranges::any_of(Image, [](std::byte Value) { return Value != std::byte{0}; }));
	}
	EXPECT_NE(DeferredDebugImages.front(), DeferredDebugImages.back());
	Durin::FByteBuffer DeferredPerspectiveOutput;
	Durin::FByteBuffer DeferredPerspectiveForwardHDR;
	Durin::FByteBuffer DeferredPerspectiveHDR;
	Durin::FByteBuffer DeferredPerspectiveSurface;
	const Durin::FViewRenderTelemetry DeferredPerspectiveTelemetry =
		RenderCapture(false, false, DeferredPerspectiveOutput, true, &DeferredPerspectiveForwardHDR, nullptr, false, nullptr, &DeferredPerspectiveSurface, Durin::EGBufferDebugMode::Disabled, nullptr, nullptr, Durin::ERenderMode::Lit, true, Durin::EDeferredDirectionalDebugMode::Final, &DeferredPerspectiveHDR);
	EXPECT_EQ(DeferredPerspectiveTelemetry.Deferred.DeferredDirectionalEnabledViews, 1u);
	EXPECT_EQ(DeferredPerspectiveTelemetry.Deferred.DeferredDirectionalPassFailures, 0u);
	EXPECT_EQ(DeferredPerspectiveHDR.size(), DeferredHDR.size());
	ExpectDeferredParity(DeferredPerspectiveForwardHDR, DeferredPerspectiveHDR, DeferredPerspectiveSurface);

	Durin::FByteBuffer ConstrainedOutput;
	Durin::FByteBuffer ConstrainedForwardHDR;
	Durin::FByteBuffer ConstrainedDeferredHDR;
	Durin::FByteBuffer ConstrainedSurface;
	const Durin::FViewRenderTelemetry ConstrainedTelemetry = RenderCapture(
		false, false, ConstrainedOutput, false, &ConstrainedForwardHDR,
		nullptr, false, nullptr, &ConstrainedSurface,
		Durin::EGBufferDebugMode::Disabled, nullptr, nullptr,
		Durin::ERenderMode::Lit, true,
		Durin::EDeferredDirectionalDebugMode::Final,
		&ConstrainedDeferredHDR,
		Durin::EDirectionalShadowCandidate::SingleMap,
		Durin::EDirectionalShadowFilterQuality::Low,
		Durin::EDirectionalShadowDiagnosticMode::Lit, 16.0f / 9.0f
	);
	EXPECT_EQ(ConstrainedTelemetry.Deferred.DeferredDirectionalEnabledViews, 1u);
	EXPECT_EQ(ConstrainedTelemetry.Deferred.DeferredDirectionalPassFailures, 0u);
	ExpectDeferredParity(
		ConstrainedForwardHDR, ConstrainedDeferredHDR, ConstrainedSurface,
		"constrained-aspect"
	);

	Directional.bCastShadows = true;
	Durin::FSceneInterfaceTestAccess::TryRemoveLightProxy(Scene, DirectionalToken);
	DirectionalToken = PublishLightForTest<Durin::FDirectionalLightSceneProxy>(
		Scene, Durin::FLightComponentId(100), Directional);
	Durin::FlushRenderingCommands();

	// Stage 3 consumes the same selected shadow map, comparison sampler, and
	// prepared receiver uniform as forward. Exercise every filter tier against
	// the current GBuffer while keeping the isolated target non-authoritative.
	const std::array ShadowFilterTiers{
		Durin::EDirectionalShadowFilterQuality::Low,
		Durin::EDirectionalShadowFilterQuality::Medium,
		Durin::EDirectionalShadowFilterQuality::High
	};
	Durin::FByteBuffer LowShadowDeferredHDR;
	for (const Durin::EDirectionalShadowFilterQuality Quality :
		 ShadowFilterTiers)
	{
		Durin::FByteBuffer ShadowOutput;
		Durin::FByteBuffer ShadowForwardHDR;
		Durin::FByteBuffer ShadowDeferredHDR;
		const Durin::FViewRenderTelemetry ShadowDeferredTelemetry =
			RenderCapture(false, false, ShadowOutput, false, &ShadowForwardHDR, nullptr, false, nullptr, nullptr, Durin::EGBufferDebugMode::Disabled, nullptr, nullptr, Durin::ERenderMode::Lit, true, Durin::EDeferredDirectionalDebugMode::Final, &ShadowDeferredHDR, Durin::EDirectionalShadowCandidate::SingleMap, Quality);
		EXPECT_EQ(ShadowDeferredTelemetry.Deferred.DeferredDirectionalEnabledViews, 1u);
		EXPECT_EQ(ShadowDeferredTelemetry.Deferred.DeferredDirectionalPassFailures, 0u);
		ExpectDeferredParity(
			ShadowForwardHDR, ShadowDeferredHDR, GBufferSurfacePixels
		);
		if (Quality == Durin::EDirectionalShadowFilterQuality::Low)
		{
			EXPECT_EQ(ShadowOutput, PixelsOff);
			LowShadowDeferredHDR = ShadowDeferredHDR;
		}
	}
	EXPECT_NE(LowShadowDeferredHDR, DeferredHDR);

	Durin::FByteBuffer CascadeOutput;
	Durin::FByteBuffer CascadeForwardHDR;
	Durin::FByteBuffer CascadeDeferredHDR;
	Durin::FByteBuffer CascadeSurface;
	const Durin::FViewRenderTelemetry CascadeTelemetry = RenderCapture(
		false, false, CascadeOutput, true, &CascadeForwardHDR, nullptr,
		false, nullptr, &CascadeSurface, Durin::EGBufferDebugMode::Disabled,
		nullptr, nullptr, Durin::ERenderMode::Lit, true,
		Durin::EDeferredDirectionalDebugMode::Final, &CascadeDeferredHDR,
		Durin::EDirectionalShadowCandidate::ThreeCascades,
		Durin::EDirectionalShadowFilterQuality::Medium,
		Durin::EDirectionalShadowDiagnosticMode::CascadeIndex
	);
	EXPECT_EQ(CascadeTelemetry.Deferred.DeferredDirectionalEnabledViews, 1u);
	EXPECT_EQ(CascadeTelemetry.Deferred.DeferredDirectionalPassFailures, 0u);
	EXPECT_EQ(CascadeTelemetry.DirectionalShadow.ShadowCascadeCount,
		Durin::DirectionalShadowCascadeCount);
	ExpectDeferredParity(
		CascadeForwardHDR, CascadeDeferredHDR, CascadeSurface
	);

	auto SetFixtureMaterial = [&](const Durin::FMaterialRenderProxyRef& Material) {
		Durin::FSceneInterfaceTestAccess::ReplacePrimitiveProxy(Scene, GroundId, std::make_unique<Durin::FStaticMeshSceneProxy>(Quad.get(), std::vector<Durin::FMaterialRenderProxyRef>{Material}), MakeTransform({.Translation = {0.0, 0.0, -0.5}, .Scale = {0.82, 0.82, 1.0}}));
		Durin::FSceneInterfaceTestAccess::ReplacePrimitiveProxy(Scene, OccluderId, std::make_unique<Durin::FStaticMeshSceneProxy>(Quad.get(), std::vector<Durin::FMaterialRenderProxyRef>{Material}), MakeTransform({.Translation = {-0.18, 0.08, -0.4}, .Scale = {0.22, 0.18, 1.0}}));
		Durin::FSceneInterfaceTestAccess::ReplacePrimitiveProxy(Scene, WallId, std::make_unique<Durin::FStaticMeshSceneProxy>(Quad.get(), std::vector<Durin::FMaterialRenderProxyRef>{Material}), MakeTransform({.Translation = {-0.35, 0.0, -0.45}, .Scale = {0.25, 0.25, 1.0}, .RotationYDegrees = 90.0}));
		Durin::FlushRenderingCommands();
	};
	auto CaptureDeferredTerm = [&](Durin::FByteBuffer& Forward,
								   Durin::FByteBuffer& Deferred,
								   Durin::FByteBuffer& Surface) {
		Durin::FByteBuffer Output;
		const Durin::FViewRenderTelemetry Telemetry = RenderCapture(
			false, false, Output, false, &Forward, nullptr, false,
			nullptr, &Surface, Durin::EGBufferDebugMode::Disabled,
			nullptr, nullptr, Durin::ERenderMode::Lit, true,
			Durin::EDeferredDirectionalDebugMode::Final, &Deferred
		);
		EXPECT_EQ(Telemetry.Deferred.DeferredDirectionalEnabledViews, 1u);
		EXPECT_EQ(Telemetry.Deferred.DeferredDirectionalPassFailures, 0u);
		ExpectDeferredParity(Forward, Deferred, Surface);
	};

	Durin::FSceneInterfaceTestAccess::TryRemoveLightProxy(Scene, DirectionalToken);
	DirectionalToken = nullptr;
	Durin::FlushRenderingCommands();
	auto PureLit = MakeMaterial(Durin::EMaterialBlendMode::Opaque, {0.72, 0.72, 0.72}, Durin::EMaterialShadingModel::DefaultLit);
	SetFixtureMaterial(PureLit);
	Durin::FByteBuffer NoLightForward;
	Durin::FByteBuffer NoLightDeferred;
	Durin::FByteBuffer NoLightSurface;
	CaptureDeferredTerm(NoLightForward, NoLightDeferred, NoLightSurface);

	auto EmissiveOnly = MakeMaterial(Durin::EMaterialBlendMode::Opaque, {0.0, 0.0, 0.0}, Durin::EMaterialShadingModel::DefaultLit, {4.0, 2.0, 0.5});
	SetFixtureMaterial(EmissiveOnly);
	Durin::FByteBuffer EmissiveOnlyForward;
	Durin::FByteBuffer EmissiveOnlyDeferred;
	Durin::FByteBuffer EmissiveOnlySurface;
	CaptureDeferredTerm(
		EmissiveOnlyForward, EmissiveOnlyDeferred, EmissiveOnlySurface
	);
	bool bDeferredEmissiveAboveOne = false;
	for (size_t Offset = 0; Offset + 5 < EmissiveOnlyDeferred.size();
		 Offset += 8)
	{
		bDeferredEmissiveAboveOne = bDeferredEmissiveAboveOne
									|| DecodeHalf(EmissiveOnlyDeferred.data() + Offset) > 1.0
									|| DecodeHalf(EmissiveOnlyDeferred.data() + Offset + 2) > 1.0
									|| DecodeHalf(EmissiveOnlyDeferred.data() + Offset + 4) > 1.0;
	}
	EXPECT_TRUE(bDeferredEmissiveAboveOne);
	EXPECT_NE(EmissiveOnlyDeferred, NoLightDeferred);

	Directional.bCastShadows = false;
	DirectionalToken = PublishLightForTest<Durin::FDirectionalLightSceneProxy>(
		Scene, Durin::FLightComponentId(100), Directional);
	SetFixtureMaterial(PureLit);
	Durin::FByteBuffer DirectionalOnlyForward;
	Durin::FByteBuffer DirectionalOnlyDeferred;
	Durin::FByteBuffer DirectionalOnlySurface;
	CaptureDeferredTerm(DirectionalOnlyForward, DirectionalOnlyDeferred, DirectionalOnlySurface);
	EXPECT_NE(DirectionalOnlyDeferred, NoLightDeferred);

	Durin::FSceneInterfaceTestAccess::TryRemoveLightProxy(Scene, DirectionalToken);
	DirectionalToken = nullptr;
	Durin::FPointLightSceneData Point;
	Point.Position = {-0.35, 0.15, 1.0};
	Point.Color = {1.0f, 0.15f, 0.05f};
	Point.Intensity = 5.0f;
	Point.Range = 6.0f;
	auto* PointToken = PublishLightForTest<Durin::FPointLightSceneProxy>(
		Scene, Durin::FLightComponentId(200), Point);
	Durin::FlushRenderingCommands();
	Durin::FByteBuffer PointOnlyForward;
	Durin::FByteBuffer PointOnlyDeferred;
	Durin::FByteBuffer PointOnlySurface;
	CaptureDeferredTerm(PointOnlyForward, PointOnlyDeferred, PointOnlySurface);
	EXPECT_NE(PointOnlyDeferred, NoLightDeferred);

	Durin::FSceneInterfaceTestAccess::TryRemoveLightProxy(Scene, PointToken);
	PointToken = nullptr;
	Durin::FSpotLightSceneData Spot;
	Spot.Position = {0.35, 0.15, 1.0};
	Spot.Direction = {0.0, 0.0, -1.0};
	Spot.Color = {0.05f, 0.2f, 1.0f};
	Spot.Intensity = 8.0f;
	Spot.Range = 8.0f;
	Spot.InnerConeAngle = 25.0f;
	Spot.OuterConeAngle = 40.0f;
	auto* SpotToken = PublishLightForTest<Durin::FSpotLightSceneProxy>(
		Scene, Durin::FLightComponentId(201), Spot);
	Durin::FlushRenderingCommands();
	Durin::FByteBuffer SpotOnlyForward;
	Durin::FByteBuffer SpotOnlyDeferred;
	Durin::FByteBuffer SpotOnlySurface;
	CaptureDeferredTerm(SpotOnlyForward, SpotOnlyDeferred, SpotOnlySurface);
	EXPECT_NE(SpotOnlyDeferred, NoLightDeferred);
	EXPECT_NE(SpotOnlyDeferred, PointOnlyDeferred);

	PointToken = PublishLightForTest<Durin::FPointLightSceneProxy>(
		Scene, Durin::FLightComponentId(200), Point);
	auto PointTwo = Point;
	PointTwo.Position = {-0.1, -0.45, 0.8};
	PointTwo.Color = {0.1f, 1.0f, 0.2f};
	PointTwo.Intensity = 3.0f;
	PointTwo.Range = 4.0f;
	auto* PointTwoToken = PublishLightForTest<Durin::FPointLightSceneProxy>(
		Scene, Durin::FLightComponentId(202), PointTwo);
	auto SpotTwo = Spot;
	SpotTwo.Position = {0.45, -0.35, 1.1};
	SpotTwo.Direction = {0.1, 0.2, -1.0};
	SpotTwo.Color = {1.0f, 0.6f, 0.1f};
	SpotTwo.Intensity = 6.0f;
	SpotTwo.Range = 7.0f;
	SpotTwo.InnerConeAngle = 20.0f;
	SpotTwo.OuterConeAngle = 45.0f;
	auto* SpotTwoToken = PublishLightForTest<Durin::FSpotLightSceneProxy>(
		Scene, Durin::FLightComponentId(203), SpotTwo);
	auto OverflowPoint = Point;
	OverflowPoint.Color = {1.0f, 0.0f, 1.0f};
	auto* OverflowPointToken = PublishLightForTest<Durin::FPointLightSceneProxy>(
		Scene, Durin::FLightComponentId(204), OverflowPoint);
	Durin::FlushRenderingCommands();
	Durin::FByteBuffer FourLocalForward;
	Durin::FByteBuffer FourLocalDeferred;
	Durin::FByteBuffer FourLocalSurface;
	CaptureDeferredTerm(FourLocalForward, FourLocalDeferred, FourLocalSurface);
	EXPECT_NE(FourLocalDeferred, PointOnlyDeferred);
	EXPECT_EQ(GLastTelemetry.Lighting.SelectedPointLights, 2u);
	EXPECT_EQ(GLastTelemetry.Lighting.SelectedSpotLights, 2u);
	EXPECT_EQ(GLastTelemetry.Lighting.OverflowPointLights, 1u);
	EXPECT_EQ(GLastTelemetry.Lighting.OverflowSpotLights, 0u);

	auto InvalidPoint = Point;
	InvalidPoint.Range = 0.0f;
	auto* InvalidPointToken = PublishLightForTest<Durin::FPointLightSceneProxy>(
		Scene, Durin::FLightComponentId(199), InvalidPoint);
	Durin::FlushRenderingCommands();
	Durin::FByteBuffer InvalidLocalForward;
	Durin::FByteBuffer InvalidLocalDeferred;
	Durin::FByteBuffer InvalidLocalSurface;
	CaptureDeferredTerm(
		InvalidLocalForward, InvalidLocalDeferred, InvalidLocalSurface
	);
	EXPECT_EQ(InvalidLocalForward, FourLocalForward);
	EXPECT_EQ(InvalidLocalDeferred, FourLocalDeferred);
	EXPECT_EQ(GLastTelemetry.Lighting.RejectedPointLights, 1u);

	Durin::FByteBuffer LocalDiagnosticOutput;
	Durin::FByteBuffer LocalDiagnosticHDR;
	const Durin::FViewRenderTelemetry LocalDiagnosticTelemetry = RenderCapture(
		false, false, LocalDiagnosticOutput, false, nullptr, nullptr,
		false, nullptr, nullptr, Durin::EGBufferDebugMode::Disabled,
		nullptr, nullptr, Durin::ERenderMode::Lit, true,
		Durin::EDeferredDirectionalDebugMode::Local, &LocalDiagnosticHDR
	);
	EXPECT_EQ(LocalDiagnosticTelemetry.Deferred.DeferredDirectionalDebugViews, 1u);
	EXPECT_EQ(LocalDiagnosticTelemetry.Deferred.DeferredDirectionalPassFailures, 0u);
	EXPECT_TRUE(std::ranges::any_of(LocalDiagnosticHDR, [](std::byte Value) { return Value != std::byte{0}; }));
	// This fixture has no directional, environment, or emissive term, so the
	// isolated local component is exactly the final deferred result.
	EXPECT_EQ(LocalDiagnosticHDR, InvalidLocalDeferred);

	for (Durin::FLightSceneProxy* Token : std::array<Durin::FLightSceneProxy*, 6>{
		InvalidPointToken, PointToken, SpotToken, PointTwoToken,
		SpotTwoToken, OverflowPointToken})
		Durin::FSceneInterfaceTestAccess::TryRemoveLightProxy(Scene, Token);

	Directional.bCastShadows = true;
	DirectionalToken = PublishLightForTest<Durin::FDirectionalLightSceneProxy>(
		Scene, Durin::FLightComponentId(100), Directional);
	SetFixtureMaterial(Opaque);
	Durin::FlushRenderingCommands();
	Durin::FByteBuffer ContactForwardOutput;
	Durin::FByteBuffer ContactForwardHDR;
	RenderCapture(true, false, ContactForwardOutput, false, &ContactForwardHDR);
	auto CaptureContactRoute = [&](bool bForceFragment, Durin::FByteBuffer& Output,
		Durin::FByteBuffer& HDR, Durin::FByteBuffer* Surface = nullptr) {
		return RenderCapture(true, false, Output, false, &HDR, nullptr,
			false, nullptr, Surface, Durin::EGBufferDebugMode::Disabled,
			nullptr, nullptr, Durin::ERenderMode::Lit, false,
			Durin::EDeferredDirectionalDebugMode::Disabled, nullptr,
			Durin::EDirectionalShadowCandidate::SingleMap,
			Durin::EDirectionalShadowFilterQuality::Low,
			Durin::EDirectionalShadowDiagnosticMode::Lit, 0.0f, bForceFragment);
	};
	Durin::FByteBuffer ContactHybridOutput;
	Durin::FByteBuffer ContactHybridHDR;
	Durin::FByteBuffer ContactHybridSurface;
	const auto ContactHybridTelemetry = CaptureContactRoute(
		false, ContactHybridOutput, ContactHybridHDR, &ContactHybridSurface);
	Durin::FByteBuffer ContactFragmentOutput;
	Durin::FByteBuffer ContactFragmentHDR;
	const auto ContactFragmentTelemetry = CaptureContactRoute(true, ContactFragmentOutput, ContactFragmentHDR);
	EXPECT_EQ(ContactFragmentOutput, ContactHybridOutput);
	EXPECT_EQ(ContactFragmentHDR, ContactHybridHDR);
	ExpectDeferredParity(ContactForwardHDR, ContactHybridHDR, ContactHybridSurface, "production-contact-shadow");
	EXPECT_EQ(ContactHybridTelemetry.Deferred.HybridDeferredEnabledViews, 1u);
	EXPECT_EQ(ContactHybridTelemetry.ContactShadow.ContactShadowEnabledViews, 1u);
	EXPECT_EQ(ContactHybridTelemetry.ContactShadow.ContactShadowPassFailures, 0u);
	EXPECT_EQ(ContactHybridTelemetry.ContactShadow.ContactShadowComputeViews, 1u);
	EXPECT_EQ(ContactHybridTelemetry.ContactShadow.ContactShadowFragmentViews, 0u);
	EXPECT_EQ(ContactHybridTelemetry.ContactShadow.ContactShadowDispatches, 1u);
	EXPECT_EQ(ContactHybridTelemetry.ContactShadow.ContactShadowDraws, 0u);
	EXPECT_EQ(ContactHybridTelemetry.ContactShadow.ContactShadowActiveBytes,
		Durin::FContactShadowVisibilityRenderer::CalculateTargetBytes(
			CaptureWidth, CaptureHeight));
	EXPECT_EQ(ContactHybridTelemetry.ContactShadow.ContactShadowRetainedBytes,
		Durin::FContactShadowVisibilityRenderer::CalculateTargetBytes(
			CaptureWidth, CaptureHeight));
	EXPECT_EQ(ContactFragmentTelemetry.ContactShadow.ContactShadowComputeViews, 0u);
	EXPECT_EQ(ContactFragmentTelemetry.ContactShadow.ContactShadowFragmentViews, 1u);
	EXPECT_EQ(ContactFragmentTelemetry.ContactShadow.ContactShadowDispatches, 0u);
	EXPECT_EQ(ContactFragmentTelemetry.ContactShadow.ContactShadowDraws, 1u);

	// Exercise resource invalidation through the same graph used for normal rendering.
	auto ExpectContactRecovery = [&](bool bForceFragment) {
		Durin::FByteBuffer Output, HDR;
		const auto Telemetry = CaptureContactRoute(bForceFragment, Output, HDR);
		EXPECT_EQ(Telemetry.ContactShadow.ContactShadowEnabledViews, 1u);
		EXPECT_EQ(Telemetry.ContactShadow.ContactShadowDispatches, bForceFragment ? 0u : 1u);
		EXPECT_EQ(Telemetry.ContactShadow.ContactShadowDraws, bForceFragment ? 1u : 0u);
		EXPECT_EQ(Telemetry.ContactShadow.ContactShadowPassFailures, 0u);
		EXPECT_EQ(Output, ContactHybridOutput);
		EXPECT_EQ(HDR, ContactHybridHDR);
	};
	EXPECT_TRUE(Renderer.RequestResourceInvalidation(Durin::ERendererResourceInvalidationCause::ManualRetry).bSuccess);
	Durin::FlushRenderingCommands();
	ExpectContactRecovery(false);
	EXPECT_TRUE(Renderer.RequestResourceInvalidation(Durin::ERendererResourceInvalidationCause::Device).bSuccess);
	Durin::FlushRenderingCommands();
	ExpectContactRecovery(false);
	ExpectContactRecovery(true);

	// The pass must run exactly once when enabled, zero when disabled, and
	// never report a resource/input failure.
	EXPECT_EQ(TelemetryOff.ContactShadow.ContactShadowEnabledViews, 0u);
	EXPECT_EQ(TelemetryOff.ContactShadow.ContactShadowDispatches, 0u);
	EXPECT_EQ(TelemetryOff.ContactShadow.ContactShadowDraws, 0u);
	EXPECT_EQ(TelemetryOn.ContactShadow.ContactShadowEnabledViews, 1u);
	EXPECT_EQ(TelemetryOn.ContactShadow.ContactShadowPassFailures, 0u);
	EXPECT_EQ(TelemetryOn.ContactShadow.ContactShadowComputeViews, 1u);
	EXPECT_EQ(TelemetryOn.ContactShadow.ContactShadowDispatches, 1u);
	EXPECT_EQ(TelemetryOn.ContactShadow.ContactShadowDraws, 0u);
	EXPECT_EQ(GBufferTelemetry.GBuffer.GBufferEnabledViews, 1u);
	EXPECT_EQ(GBufferTelemetry.GBuffer.GBufferUnavailableViews, 0u);
	EXPECT_EQ(GBufferTelemetry.GBuffer.GBufferAttachmentBytes, Durin::FGBufferRenderer::CalculateTargetBytes(CaptureWidth, CaptureHeight));
	EXPECT_EQ(GBufferTelemetry.GBuffer.GBufferAttemptedDraws, 3u);
	EXPECT_EQ(GBufferTelemetry.GBuffer.GBufferSuccessfulDraws, 3u);
	EXPECT_EQ(GBufferTelemetry.GBuffer.GBufferRejectedDraws, 0u);
	EXPECT_EQ(GBufferTelemetry.GBuffer.GBufferSkippedDraws, 0u);
	EXPECT_EQ(GBufferTelemetry.GBuffer.GBufferStaticMeshAttemptedDraws, 3u);
	EXPECT_EQ(GBufferTelemetry.GBuffer.GBufferStaticMeshSuccessfulDraws, 3u);
	EXPECT_EQ(GBufferTelemetry.GBuffer.GBufferStaticMeshRejectedDraws, 0u);
	EXPECT_EQ(GBufferTelemetry.GBuffer.GBufferStaticMeshSkippedDraws, 0u);
	EXPECT_EQ(GBufferTelemetry.GBuffer.GBufferSplineMeshAttemptedDraws, 0u);
	EXPECT_EQ(GBufferPixels, PixelsOff);
	ASSERT_EQ(GBufferMaterialPixels.size(), static_cast<size_t>(CaptureWidth) * CaptureHeight * 4u);
	ASSERT_EQ(GBufferSurfacePixels.size(), GBufferMaterialPixels.size());
	ASSERT_EQ(GBufferNormalsPixels.size(), GBufferMaterialPixels.size());
	ASSERT_EQ(GBufferEmissivePixels.size(), GBufferMaterialPixels.size()*2);
	size_t ValidGBufferPixels = 0;
	size_t BackgroundGBufferPixels = 0;
	for (size_t Offset = 0; Offset < GBufferSurfacePixels.size(); Offset += 4)
	{
		const auto* Seed = GBufferEmissivePixels.data() + Offset*2;
		if (GBufferSurfacePixels[Offset + 3] == std::byte{0})
		{
			++BackgroundGBufferPixels;
			EXPECT_EQ(GBufferMaterialPixels[Offset], std::byte{0});
			EXPECT_EQ(GBufferMaterialPixels[Offset + 1], std::byte{0});
			EXPECT_EQ(GBufferMaterialPixels[Offset + 2], std::byte{0});
			EXPECT_EQ(GBufferMaterialPixels[Offset + 3], std::byte{0});
			EXPECT_EQ(GBufferNormalsPixels[Offset], std::byte{0});
			EXPECT_EQ(GBufferNormalsPixels[Offset + 1], std::byte{0});
			EXPECT_EQ(GBufferNormalsPixels[Offset + 2], std::byte{0});
			EXPECT_EQ(GBufferNormalsPixels[Offset + 3], std::byte{0});
			continue;
		}
		++ValidGBufferPixels;
		const auto ToUNorm = [](std::byte Value) {
			return static_cast<float>(ByteValue(Value)) / 255.0f;
		};
		const Durin::GBufferContract::FDecodedRecord Record =
			Durin::GBufferContract::DecodeRecord(
				{ToUNorm(GBufferMaterialPixels[Offset]),
				 ToUNorm(GBufferMaterialPixels[Offset + 1]),
				 ToUNorm(GBufferMaterialPixels[Offset + 2]),
				 ToUNorm(GBufferMaterialPixels[Offset + 3])},
				{ToUNorm(GBufferNormalsPixels[Offset]),
				 ToUNorm(GBufferNormalsPixels[Offset + 1]),
				 ToUNorm(GBufferNormalsPixels[Offset + 2]),
				 ToUNorm(GBufferNormalsPixels[Offset + 3])},
				{ToUNorm(GBufferSurfacePixels[Offset]),
				 ToUNorm(GBufferSurfacePixels[Offset + 1]),
				 ToUNorm(GBufferSurfacePixels[Offset + 2]),
				 ToUNorm(GBufferSurfacePixels[Offset + 3])}
			);
		EXPECT_EQ(Record.Flags, Durin::GBufferContract::StandardLitFlag);
		EXPECT_TRUE(Record.IsStandardLit());
		for (const float Channel : {Record.BaseColor.x, Record.BaseColor.y, Record.BaseColor.z})
		{
			EXPECT_NEAR(Channel, 0.72f, Durin::GBufferContract::MaximumUNorm8Error);
		}
		EXPECT_NEAR(Record.Metallic, 0.0f, Durin::GBufferContract::MaximumUNorm8Error);
		EXPECT_NEAR(Record.Roughness, 0.5f,
			Durin::GBufferContract::MaximumUNorm8Error + 1.0e-7f);
		EXPECT_NEAR(Record.AmbientOcclusion, 1.0f, Durin::GBufferContract::MaximumUNorm8Error);
		EXPECT_NEAR(Record.EffectiveOpacity, 1.0f, Durin::GBufferContract::MaximumUNorm8Error);
		EXPECT_NEAR(DecodeHalf(Seed), 0.0f, 0.00006104f);
		EXPECT_NEAR(DecodeHalf(Seed+2), 0.0f, 0.00006104f);
		EXPECT_NEAR(DecodeHalf(Seed+4), 1.1f, 0.011f);
		EXPECT_NEAR(Durin::Math::Length(Record.ShadingNormal), 1.0, 1.0e-5);
		EXPECT_NEAR(Durin::Math::Length(Record.GeometricNormal), 1.0, 1.0e-5);
	}
	EXPECT_GT(ValidGBufferPixels, 0u);
	EXPECT_GT(BackgroundGBufferPixels, 0u);
	const std::array GBufferDebugModes{
		Durin::EGBufferDebugMode::Material,
		Durin::EGBufferDebugMode::ShadingNormal,
		Durin::EGBufferDebugMode::GeometricNormal,
		Durin::EGBufferDebugMode::Surface,
		Durin::EGBufferDebugMode::Emissive,
		Durin::EGBufferDebugMode::Flags,
		Durin::EGBufferDebugMode::Depth,
		Durin::EGBufferDebugMode::ViewPosition,
		Durin::EGBufferDebugMode::ReconstructionError
	};
	const auto GBufferDirectory = Durin::Testing::CreateTestFixtureDirectory("MaterialGBufferParity");
	std::vector<Durin::FByteBuffer> GBufferDebugImages;
	for (const Durin::EGBufferDebugMode Mode : GBufferDebugModes)
	{
		auto& Image = GBufferDebugImages.emplace_back();
		const Durin::FViewRenderTelemetry DebugViewTelemetry = RenderCapture(
			false, false, Image, false, nullptr, nullptr, false,
			nullptr, nullptr, Mode
		);
		EXPECT_EQ(DebugViewTelemetry.GBuffer.GBufferEnabledViews, 1u);
		EXPECT_EQ(DebugViewTelemetry.GBuffer.GBufferDebugViews, 1u);
		EXPECT_EQ(DebugViewTelemetry.GBuffer.GBufferDebugFailures, 0u);
		WritePpm(GBufferDirectory / std::format("gbuffer-{}.ppm", static_cast<uint32>(Mode)), Image);
		EXPECT_NE(Image, PixelsOff);
		EXPECT_TRUE(std::ranges::any_of(Image, [](std::byte Value) {
			return Value != std::byte{0};
		}));
	}
	EXPECT_NE(GBufferDebugImages.front(), GBufferDebugImages.back());
	size_t SampledDepthPixels = 0;
	for (size_t Offset = 0; Offset < GBufferDebugImages[6].size(); Offset += 4)
	{
		if (ByteValue(GBufferDebugImages[6][Offset]) > 0u
			&& ByteValue(GBufferDebugImages[6][Offset]) < 255u)
		{
			++SampledDepthPixels;
			EXPECT_EQ(GBufferDebugImages[6][Offset], GBufferDebugImages[6][Offset + 1]);
			EXPECT_EQ(GBufferDebugImages[6][Offset + 1], GBufferDebugImages[6][Offset + 2]);
		}
	}
	EXPECT_GT(SampledDepthPixels, 0u);
	size_t WithinTolerancePixels = 0;
	for (size_t Offset = 0; Offset < GBufferDebugImages.back().size(); Offset += 4)
	{
		if (GBufferDebugImages.back()[Offset + 1]
			> GBufferDebugImages.back()[Offset])
			++WithinTolerancePixels;
	}
	EXPECT_GT(WithinTolerancePixels, 0u);
	Durin::FByteBuffer ForwardMaterialInputs;
	RenderCapture(false, false, ForwardMaterialInputs, false, nullptr, nullptr, false, nullptr, nullptr, Durin::EGBufferDebugMode::Disabled, nullptr, nullptr, Durin::ERenderMode::Unlit);
	Durin::FByteBuffer DecodedMaterialInputs;
	const Durin::FViewRenderTelemetry MaterialABTelemetry = RenderCapture(
		false, false, DecodedMaterialInputs, false,
		nullptr, nullptr, false, nullptr, nullptr,
		Durin::EGBufferDebugMode::MaterialInputs, nullptr, nullptr,
		Durin::ERenderMode::Lit
	);
	EXPECT_EQ(MaterialABTelemetry.GBuffer.GBufferDebugViews, 1u);
	ASSERT_EQ(DecodedMaterialInputs.size(), ForwardMaterialInputs.size());
	WritePpm(GBufferDirectory / "gbuffer-material-inputs.ppm", DecodedMaterialInputs);
	WritePpm(GBufferDirectory / "forward-material-inputs.ppm", ForwardMaterialInputs);
	for (size_t Offset = 0; Offset < DecodedMaterialInputs.size(); ++Offset)
	{
		EXPECT_LE(std::abs(static_cast<int>(DecodedMaterialInputs[Offset]) - static_cast<int>(ForwardMaterialInputs[Offset])), 2);
	}
	const size_t ExpectedHDRBytes =
		static_cast<size_t>(CaptureWidth) * CaptureHeight * 8u;
	EXPECT_EQ(HDRSceneOff.size(), ExpectedHDRBytes);
	EXPECT_EQ(HDRInputOff, HDRSceneOff);
	EXPECT_EQ(HDRSceneOn.size(), ExpectedHDRBytes);
	EXPECT_EQ(HDRInputOn.size(), ExpectedHDRBytes);
	EXPECT_NE(HDRSceneOn, HDRSceneOff);
	EXPECT_EQ(HDRInputOn, HDRSceneOn);
	auto ContainsHalfAboveOne = [](const Durin::FByteBuffer& Pixels) {
		for (size_t Offset = 0; Offset + 7 < Pixels.size(); Offset += 8)
		{
			for (size_t Channel = 0; Channel < 3; ++Channel)
			{
				const size_t ChannelOffset = Offset + Channel * 2;
				const uint16 Bits =
					static_cast<uint16>(ByteValue(Pixels[ChannelOffset]))
					| static_cast<uint16>(
						ByteValue(Pixels[ChannelOffset + 1]) << 8
					);
				if (Bits > 0x3c00u && Bits < 0x7c00u) return true;
			}
		}
		return false;
	};
	EXPECT_TRUE(ContainsHalfAboveOne(HDRSceneOff));

	// The enabled image must differ from the disabled one and the difference
	// must stay bounded (near-field contact, not a whole-frame darkening).
	EXPECT_NE(PixelsOn, PixelsOff);
	const size_t ChangedPixels = CountChangedPixels(PixelsOn, PixelsOff, 2);
	EXPECT_GT(ChangedPixels, 0u);
	EXPECT_LT(ChangedPixels, CaptureWidth * CaptureHeight / 2u);

	// The editor's contact-contribution diagnostic is a bounded red mask, not
	// another lighting mode. Keep it covered by the same near-field fixture.
	Durin::FByteBuffer DebugPixels;
	const Durin::FViewRenderTelemetry DebugTelemetry =
		RenderCapture(true, true, DebugPixels);
	Durin::FByteBuffer FragmentDebugPixels;
	RenderCapture(true, true, FragmentDebugPixels, false, nullptr, nullptr,
		false, nullptr, nullptr, Durin::EGBufferDebugMode::Disabled,
		nullptr, nullptr, Durin::ERenderMode::Lit, false,
		Durin::EDeferredDirectionalDebugMode::Disabled, nullptr,
		Durin::EDirectionalShadowCandidate::SingleMap,
		Durin::EDirectionalShadowFilterQuality::Low,
		Durin::EDirectionalShadowDiagnosticMode::Lit, 0.0f, true);
	EXPECT_EQ(FragmentDebugPixels, DebugPixels);
	EXPECT_EQ(DebugTelemetry.ContactShadow.ContactShadowEnabledViews, 1u);
	EXPECT_EQ(DebugTelemetry.ContactShadow.ContactShadowPassFailures, 0u);
	size_t DebugContributionPixels = 0;
	for (size_t Pixel = 0; Pixel + 3 < DebugPixels.size(); Pixel += 4)
	{
		if (ByteValue(DebugPixels[Pixel]) > 2)
		{
			++DebugContributionPixels;
			EXPECT_LE(ByteValue(DebugPixels[Pixel + 1]), 2u);
			EXPECT_LE(ByteValue(DebugPixels[Pixel + 2]), 2u);
		}
	}
	EXPECT_GT(DebugContributionPixels, 0u);
	EXPECT_LT(DebugContributionPixels, CaptureWidth * CaptureHeight / 2u);

	// One perspective view complements the orthographic fixture without a
	// costly camera sweep. It catches projection/reconstruction regressions but
	// does not claim view-independent coverage for this screen-space effect.
	Durin::FByteBuffer PerspectiveOff;
	Durin::FByteBuffer PerspectiveOn;
	RenderCapture(false, false, PerspectiveOff, true);
	const Durin::FViewRenderTelemetry PerspectiveTelemetry =
		RenderCapture(true, false, PerspectiveOn, true);
	EXPECT_EQ(PerspectiveTelemetry.ContactShadow.ContactShadowEnabledViews, 1u);
	EXPECT_EQ(PerspectiveTelemetry.ContactShadow.ContactShadowPassFailures, 0u);
	const size_t PerspectiveChangedPixels =
		CountChangedPixels(PerspectiveOn, PerspectiveOff, 2);
	EXPECT_GT(PerspectiveChangedPixels, 0u);
	EXPECT_LT(PerspectiveChangedPixels, CaptureWidth * CaptureHeight / 2u);

	// A parallel blocker only 0.015 world units above the receiver is distinct
	// geometry, not a coplanar self sample. Keep this near-contact range alive
	// while the following fixture rejects the receiver's own triangle planes.
	Durin::FSceneInterfaceTestAccess::ReplacePrimitiveProxy(Scene,
		OccluderId,
		std::make_unique<Durin::FStaticMeshSceneProxy>(
			Quad.get(), std::vector<Durin::FMaterialRenderProxyRef>{Opaque}),
		MakeTransform({.Translation = {-0.18, 0.08, -0.485},
			.Scale = {0.22, 0.18, 1.0}})
	);
	Durin::FlushRenderingCommands();
	// At a 0.015 separation the original near-normal light projects less than
	// one texel of shadow. Use a grazing light so valid near-contact coverage
	// is resolvable without dilating the blocker beyond its depth texel.
	Directional.Direction = {-0.9, 0.0, -0.3};
	Durin::FSceneInterfaceTestAccess::TryRemoveLightProxy(Scene, DirectionalToken);
	DirectionalToken = PublishLightForTest<Durin::FDirectionalLightSceneProxy>(
		Scene, Durin::FLightComponentId(100), Directional);
	Durin::FlushRenderingCommands();
	Durin::FByteBuffer CloseContactDebug;
	RenderCapture(true, true, CloseContactDebug);
	size_t CloseContactContributionPixels = 0;
	for (size_t Pixel = 0; Pixel + 3 < CloseContactDebug.size(); Pixel += 4)
		if (ByteValue(CloseContactDebug[Pixel]) > 2u)
			++CloseContactContributionPixels;
	EXPECT_GT(CloseContactContributionPixels, 0u);

	// A single tilted receiver is intentionally traced along a shallow outward
	// direction that also moves away from the camera. A point/thickness test
	// re-hits its own two triangles as large wedges; an oriented surface test
	// must leave the receiver completely visible without suppressing the real
	// floating-occluder coverage above.
	Durin::FSceneInterfaceTestAccess::RemovePrimitiveProxy(Scene, OccluderId);
	Durin::FSceneInterfaceTestAccess::RemovePrimitiveProxy(Scene, WallId);
	Durin::FSceneInterfaceTestAccess::ReplacePrimitiveProxy(Scene,
		GroundId,
		std::make_unique<Durin::FStaticMeshSceneProxy>(
			Quad.get(), std::vector<Durin::FMaterialRenderProxyRef>{Opaque}),
		MakeTransform({.Translation = {0.0, 0.0, -0.5},
			.Scale = {0.82, 0.82, 1.0}, .RotationYDegrees = 65.0})
	);
	Directional.Direction = {-0.55, 0.0, 0.835};
	Durin::FSceneInterfaceTestAccess::TryRemoveLightProxy(Scene, DirectionalToken);
	DirectionalToken = PublishLightForTest<Durin::FDirectionalLightSceneProxy>(
		Scene, Durin::FLightComponentId(100), Directional);
	Durin::FlushRenderingCommands();

	// The same shallow receiver must retain a visible contact contribution from
	// independently separated parallel geometry. Directional lighting already
	// carries N.L, so contact visibility must not fade that response a second
	// time merely because the light angle is shallow.
	Durin::FSceneInterfaceTestAccess::ReplacePrimitiveProxy(Scene,
		OccluderId,
		std::make_unique<Durin::FStaticMeshSceneProxy>(
			Quad.get(), std::vector<Durin::FMaterialRenderProxyRef>{Opaque}),
		MakeTransform({.Translation = {0.0136, 0.0, -0.4937},
			.Scale = {0.22, 0.18, 1.0}, .RotationYDegrees = 65.0})
	);
	Durin::FlushRenderingCommands();
	Durin::FByteBuffer ShallowContactDebug;
	RenderCapture(true, true, ShallowContactDebug);
	uint8 ShallowContactPeak = 0u;
	for (size_t Pixel = 0; Pixel + 3 < ShallowContactDebug.size(); Pixel += 4)
		ShallowContactPeak = std::max(
			ShallowContactPeak, ByteValue(ShallowContactDebug[Pixel]));
	EXPECT_GT(ShallowContactPeak, 96u);

	Durin::FSceneInterfaceTestAccess::RemovePrimitiveProxy(Scene, OccluderId);
	Durin::FlushRenderingCommands();
	Durin::FByteBuffer CoplanarOff;
	Durin::FByteBuffer CoplanarOn;
	RenderCapture(false, false, CoplanarOff);
	const Durin::FViewRenderTelemetry CoplanarTelemetry =
		RenderCapture(true, false, CoplanarOn);
	EXPECT_EQ(CoplanarTelemetry.ContactShadow.ContactShadowEnabledViews, 1u);
	EXPECT_EQ(CoplanarTelemetry.ContactShadow.ContactShadowPassFailures, 0u);
	EXPECT_EQ(CoplanarOn, CoplanarOff);

	const FCaptureStatistics StatsOff =
		CalculateStatistics("contact_off", PixelsOff, TelemetryOff);
	const FCaptureStatistics StatsOn =
		CalculateStatistics("contact_on", PixelsOn, TelemetryOn);
	const std::filesystem::path OutputDirectory =
		Durin::Testing::CreateTestFixtureDirectory(
			"DirectionalContactShadow"
		);
	WritePpm(OutputDirectory / "contact_shadow_off.ppm", PixelsOff);
	WritePpm(OutputDirectory / "contact_shadow_on.ppm", PixelsOn);
	std::cout << "Contact shadow changed pixels: " << ChangedPixels
			  << " (off dark/mid/bright " << StatsOff.DarkPixels << "/"
			  << StatsOff.MidPixels << "/" << StatsOff.BrightPixels
			  << ", on " << StatsOn.DarkPixels << "/" << StatsOn.MidPixels << "/"
			  << StatsOn.BrightPixels << ")\n";

	// A wall seen almost edge-on occupies about one depth column, but casts a
	// continuous near-field shadow across many receiver columns. Fixed world
	// steps skip it, and a constant-depth world disk rejects its foreshortened
	// footprint. Verify coverage while the camera moves within a texel.
	Durin::FSceneInterfaceTestAccess::ReplacePrimitiveProxy(Scene,
		GroundId,
		std::make_unique<Durin::FStaticMeshSceneProxy>(
			Quad.get(), std::vector<Durin::FMaterialRenderProxyRef>{Opaque}),
		MakeTransform({.Translation = {0.0, 0.0, -0.5},
			.Scale = {0.82, 0.82, 1.0}}));
	Durin::FSceneInterfaceTestAccess::ReplacePrimitiveProxy(Scene,
		OccluderId,
		std::make_unique<Durin::FStaticMeshSceneProxy>(
			Quad.get(), std::vector<Durin::FMaterialRenderProxyRef>{Opaque}),
		MakeTransform({.Translation = {0.0, 0.0, -0.4},
			.Scale = {0.30, 0.30, 1.0}, .RotationYDegrees = 89.0}));
	Directional.Direction = {-0.98, 0.0, -0.20};
	Durin::FSceneInterfaceTestAccess::TryRemoveLightProxy(Scene, DirectionalToken);
	DirectionalToken = PublishLightForTest<Durin::FDirectionalLightSceneProxy>(
		Scene, Durin::FLightComponentId(100), Directional);
	Durin::FlushRenderingCommands();
	auto CaptureThinWall = [&](bool bPerspective, bool bFragment, float CameraX,
		bool bReversedZ, Durin::FByteBuffer& Pixels) {
		return RenderCapture(true, true, Pixels, bPerspective,
			nullptr, nullptr, false, nullptr, nullptr,
			Durin::EGBufferDebugMode::Disabled, nullptr, nullptr,
			Durin::ERenderMode::Lit, false,
			Durin::EDeferredDirectionalDebugMode::Disabled, nullptr,
			Durin::EDirectionalShadowCandidate::SingleMap,
			Durin::EDirectionalShadowFilterQuality::Low,
			Durin::EDirectionalShadowDiagnosticMode::Lit, 0.0f,
			bFragment, CameraX, bReversedZ);
	};
	for (bool bPerspective : {false, true})
	{
		for (bool bReversedZ : {false, true})
		{
			Durin::FByteBuffer PreviousPixels;
			for (float CameraX : {-0.0015f, 0.0f, 0.0015f})
			{
				SCOPED_TRACE(std::format("thin-wall perspective={} reversedZ={} cameraX={}",
					bPerspective, bReversedZ, CameraX));
				Durin::FByteBuffer ComputePixels;
				Durin::FByteBuffer FragmentPixels;
				const auto ComputeTelemetry = CaptureThinWall(
					bPerspective, false, CameraX, bReversedZ, ComputePixels);
				const auto FragmentTelemetry = CaptureThinWall(
					bPerspective, true, CameraX, bReversedZ, FragmentPixels);
				EXPECT_EQ(ComputeTelemetry.ContactShadow.ContactShadowPassFailures, 0u);
				EXPECT_EQ(ComputeTelemetry.ContactShadow.ContactShadowComputeViews, 1u);
				EXPECT_EQ(FragmentTelemetry.ContactShadow.ContactShadowFragmentViews, 1u);
				EXPECT_EQ(ComputePixels, FragmentPixels);
				ASSERT_EQ(ComputePixels.size(), CaptureWidth * CaptureHeight * 4u);
				// These columns project well inside the analytic wall shadow for
				// both cameras. Any bright gap is a missing blocker, not its edge.
				for (uint32 X = 117; X <= 123; ++X)
				{
					const size_t Offset = ((CaptureHeight / 2) * CaptureWidth + X) * 4u;
					EXPECT_GT(ByteValue(ComputePixels[Offset]), 8u) << "column=" << X;
					if (!PreviousPixels.empty())
						EXPECT_LE(std::abs(static_cast<int>(ByteValue(ComputePixels[Offset]))
							- static_cast<int>(ByteValue(PreviousPixels[Offset]))), 4)
							<< "camera movement changed column=" << X;
				}
				WritePpm(OutputDirectory / std::format("thin-wall-{}-{}-{}.ppm",
					bPerspective ? "perspective" : "ortho",
					bReversedZ ? "reversed" : "forward", CameraX), ComputePixels);
				PreviousPixels = ComputePixels;
			}
		}
	}

	// A production Unlit material with authored emissive radiance above one
	// must remain unclipped in Scene Color before the display transform.
	auto Emissive = MakeMaterial(
		Durin::EMaterialBlendMode::Opaque,
		{0.0, 0.0, 0.0},
		Durin::EMaterialShadingModel::Unlit,
		{4.0, 2.0, 0.5}
	);
	Durin::FSceneInterfaceTestAccess::ReplacePrimitiveProxy(Scene, GroundId, std::make_unique<Durin::FStaticMeshSceneProxy>(Quad.get(), std::vector<Durin::FMaterialRenderProxyRef>{Emissive}), MakeTransform({.Translation = {0.0, 0.0, -0.5}, .Scale = {0.82, 0.82, 1.0}}));
	Durin::FlushRenderingCommands();
	Durin::FByteBuffer EmissiveOutput;
	Durin::FByteBuffer EmissiveHDRScene;
	Durin::FByteBuffer EmissiveHDRInput;
	RenderCapture(false, false, EmissiveOutput, false, &EmissiveHDRScene, &EmissiveHDRInput);
	EXPECT_TRUE(ContainsHalfAboveOne(EmissiveHDRScene));
	EXPECT_EQ(EmissiveHDRInput, EmissiveHDRScene);

	// Contact shadows may only attenuate the selected directional direct term.
	// Preserve the same depth and occluder configuration while rendering it
	// unlit: the contact pass must leave these pixels unattenuated.
	auto Unlit = MakeMaterial(
		Durin::EMaterialBlendMode::Opaque,
		{0.35, 0.22, 0.12},
		Durin::EMaterialShadingModel::Unlit
	);
	Durin::FSceneInterfaceTestAccess::ReplacePrimitiveProxy(Scene, GroundId, std::make_unique<Durin::FStaticMeshSceneProxy>(Quad.get(), std::vector<Durin::FMaterialRenderProxyRef>{Unlit}), MakeTransform({.Translation = {0.0, 0.0, -0.5}, .Scale = {0.82, 0.82, 1.0}}));
	Durin::FSceneInterfaceTestAccess::ReplacePrimitiveProxy(Scene, OccluderId, std::make_unique<Durin::FStaticMeshSceneProxy>(Quad.get(), std::vector<Durin::FMaterialRenderProxyRef>{Unlit}), MakeTransform({.Translation = {-0.18, 0.08, -0.4}, .Scale = {0.22, 0.18, 1.0}}));
	Durin::FSceneInterfaceTestAccess::ReplacePrimitiveProxy(Scene, WallId, std::make_unique<Durin::FStaticMeshSceneProxy>(Quad.get(), std::vector<Durin::FMaterialRenderProxyRef>{Unlit}), MakeTransform({.Translation = {-0.35, 0.0, -0.45}, .Scale = {0.25, 0.25, 1.0}, .RotationYDegrees = 90.0}));
	Durin::FlushRenderingCommands();
	Durin::FByteBuffer UnlitOff;
	Durin::FByteBuffer UnlitOn;
	Durin::FByteBuffer UnlitDeferredHDR;
	RenderCapture(false, false, UnlitOff);
	const Durin::FViewRenderTelemetry UnlitTelemetry =
		RenderCapture(true, false, UnlitOn, false, nullptr, nullptr, false, nullptr, nullptr, Durin::EGBufferDebugMode::Disabled, nullptr, nullptr, Durin::ERenderMode::Lit, true, Durin::EDeferredDirectionalDebugMode::Final, &UnlitDeferredHDR);
	EXPECT_EQ(UnlitTelemetry.ContactShadow.ContactShadowEnabledViews, 1u);
	EXPECT_EQ(UnlitTelemetry.ContactShadow.ContactShadowPassFailures, 0u);
	EXPECT_EQ(UnlitTelemetry.GBuffer.GBufferSuccessfulDraws, 3u);
	EXPECT_EQ(UnlitTelemetry.Deferred.DeferredDirectionalEnabledViews, 1u);
	EXPECT_EQ(UnlitTelemetry.Deferred.DeferredDirectionalPassFailures, 0u);
	EXPECT_EQ(UnlitOn, UnlitOff);
	ASSERT_EQ(UnlitDeferredHDR.size(), static_cast<size_t>(CaptureWidth) * CaptureHeight * 8u);
	for (size_t Offset = 8; Offset < UnlitDeferredHDR.size(); Offset += 8)
	{
		EXPECT_EQ(std::memcmp(UnlitDeferredHDR.data(), UnlitDeferredHDR.data() + Offset, 8), 0);
	}

	// Compare actual lit receiver pixels with the same dynamic IBL generation
	// bound to forward and deferred consumers, with no direct light contribution.
	Durin::FSceneInterfaceTestAccess::TryRemoveLightProxy(Scene, DirectionalToken);
	SetFixtureMaterial(Opaque);
	auto* SkyWorld = Durin::NewObject<Durin::DWorld>();
	Durin::AddToRoot(SkyWorld);
	ASSERT_NO_THROW(SkyWorld->InitializeSubsystems());
	SkyWorld->SetRenderScene(&Scene);
	ASSERT_TRUE(SkyWorld->SetRootLevel(Durin::NewObject<Durin::DLevel>(SkyWorld,"ParityLevel")));
	Durin::Testing::FSkyMeshFixture Sky;
	Durin::FModuleManager::Get().LoadModuleChecked("MeshBuilder");
	ASSERT_TRUE(Sky.Initialize(*SkyWorld));
	auto* SkyLight = SkyWorld->SpawnActor<Durin::ASkyLightActor>("ParitySkyLight")->GetSkyLightComponent();
	Sky.SetRadianceColors({2,4,8},{2,4,8},{2,4,8},{0,0,0});
	SkyLight->SetSource(Durin::ESkyLightSourceMode::CapturedSky,nullptr);
	Durin::FByteBuffer SkyOutput, SkyForward, SkyDeferred, SkySurface;
	const auto CaptureSkyParity = [&]() {
		RenderCapture(false,false,SkyOutput,false,&SkyForward,nullptr,false,nullptr,&SkySurface,
			Durin::EGBufferDebugMode::Disabled,nullptr,nullptr,Durin::ERenderMode::Lit,true,
			Durin::EDeferredDirectionalDebugMode::Final,&SkyDeferred);
	};
	for (int Attempt=0;Attempt<100 && SkyLight->GetUpdateStatus()->State.load()!=Durin::ESkyLightUpdateState::Ready;++Attempt)
	{
		CaptureSkyParity();
		std::this_thread::sleep_for(std::chrono::milliseconds(20));
	}
	EXPECT_EQ(SkyLight->GetUpdateStatus()->State.load(),Durin::ESkyLightUpdateState::Ready);
	CaptureSkyParity();
	ExpectDeferredParity(SkyForward,SkyDeferred,SkySurface,"Dynamic sky lit receivers",false);
	const auto LitSkyOutput=SkyOutput;
	SkyLight->SetEnabled(false);
	CaptureSkyParity();
	EXPECT_NE(SkyOutput,LitSkyOutput);
	auto* SkyMesh = Sky.Actor->GetStaticMeshComponent()->GetStaticMesh();
	EXPECT_TRUE(SkyWorld->SetRootLevel(nullptr));
	SkyMesh->ReleaseResources();
	SkyWorld->SetRenderScene(nullptr);
	SkyWorld->CleanupWorld(); Durin::RemoveFromRoot(SkyWorld);
	Durin::MarkObjectHierarchyAsGarbage(SkyWorld);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);

	Durin::SetViewRenderTelemetrySink(nullptr);
	SceneOwner.Reset();
	RendererLifecycle.Shutdown();
	Durin::EnqueueRenderCommand("ShadowBaselineCapture",
		[&](Durin::FRHICommandListImmediate&) { Quad->ReleaseResources(); }
	);
	Durin::FlushRenderingCommands();
	Durin::ShutdownRenderingThread();
	Durin::RHIExit();
}
