#include "NativeDerivedDataCacheEnvironment.h"
#include "NativeTestEnvironments.h"
#include "NativeRenderingEnvironment.h"
#include "RHIGlobals.h"
#include "Shader/GlobalShader.h"
#include "Shader/GlobalShaderCompilation.h"
#include "RHITransition.h"
#include "Tasks/TaskScheduler.h"
#include <gtest/gtest.h>


#include "ApplicationCoreGlobals.h"
#include "CoreGlobals.h"
#include "DynamicRHI.h"
#include "HAL/PlatformLTS.h"
#include "Modules/ModuleManager.h"
#include "Misc/Paths.h"
#include "Misc/RuntimePaths.h"
#include "NativeTestSupport.h"
#include "PipelineStateCache.h"
#include "PSOPrecache.h"
#include "RHI.h"
#include "RHICommandList.h"
#include "RenderingThread.h"
#include "Renderers/SceneViewTemporalContext.h"
#include "Renderers/SceneViewState.h"
#include "VolumetricCloudTestInputs.h"
#include "Renderers/VolumetricCloudRenderer.h"
#include "Renderers/VolumetricCloudShadowRenderer.h"
#include "Resources/FullscreenGeometryResources.h"
#include "Resources/RenderTargetLayouts.h"
#include "SceneView.h"
#include "ViewRenderStatistics.h"
#include "SceneViewProjection.h"
#include <vulkan/vulkan.hpp>
#include "VulkanRHIPrivate.h"

namespace Durin::Testing
{
	static TTestEnvironments<FDerivedDataCacheEnvironment> Environments;
}

namespace Durin
{
	namespace
	{

		auto BuildViewMatrix(
			const FVector3& Location,
			const FVector3& Forward
		) -> FMatrix
		{
			const FVector3 Right = Math::Normalize(
				Math::Cross(FVectorConstants::Up, Forward)
			);
			const FVector3 Up = Math::Normalize(Math::Cross(Forward, Right));
			FMatrix View(1.0);
			View[0][0] = Forward.x;
			View[1][0] = Forward.y;
			View[2][0] = Forward.z;
			View[3][0] = -Math::Dot(Forward, Location);
			View[0][1] = Right.x;
			View[1][1] = Right.y;
			View[2][1] = Right.z;
			View[3][1] = -Math::Dot(Right, Location);
			View[0][2] = Up.x;
			View[1][2] = Up.y;
			View[2][2] = Up.z;
			View[3][2] = -Math::Dot(Up, Location);
			return View;
		}

		auto DecodeHalf(const std::byte* Bytes) -> float
		{
			const uint16 Bits = std::to_integer<uint16>(Bytes[0])
								| (std::to_integer<uint16>(Bytes[1]) << 8u);
			const uint32 Sign = static_cast<uint32>(Bits & 0x8000u) << 16u;
			const uint32 Exponent = (Bits >> 10u) & 0x1fu;
			uint32 Mantissa = Bits & 0x03ffu;
			uint32 FloatBits = 0;
			if (Exponent == 0)
			{
				if (Mantissa == 0)
				{
					FloatBits = Sign;
				}
				else
				{
					int Shift = 0;
					while ((Mantissa & 0x0400u) == 0)
					{
						Mantissa <<= 1u;
						++Shift;
					}
					Mantissa &= 0x03ffu;
					FloatBits = Sign
								| (static_cast<uint32>(113 - Shift) << 23u)
								| (Mantissa << 13u);
				}
			}
			else if (Exponent == 31)
			{
				FloatBits = Sign | 0x7f800000u | (Mantissa << 13u);
			}
			else
			{
				FloatBits = Sign | ((Exponent + 112u) << 23u)
							| (Mantissa << 13u);
			}
			return std::bit_cast<float>(FloatBits);
		}
	} // namespace

	TEST(FVolumetricCloudVulkanTests, ProductionPassesRenderCloudsAndReloadShaders)
	{
		ASSERT_EQ(GDynamicRHI, nullptr);
		// ShaderBuild freezes its mounts on startup. Give this test process its own engine shader tree.
		const auto Engine = Testing::GetTestWorkDirectory() / "Engine";
		const auto Source = Engine / "Shaders" / "Slang";
		std::filesystem::create_directories(Source);
		std::filesystem::copy(std::filesystem::path(FPaths::EngineDir()) / "Shaders" / "Slang", Source,
			std::filesystem::copy_options::recursive | std::filesystem::copy_options::overwrite_existing);
		FRuntimePathContext Paths;
		Paths.Bindings = {{"Engine", Engine.generic_string() + "/"},
			{"EngineContent", FPaths::EngineContentDir()}, {"ThirdParty", FPaths::EngineThirdPartyRuntimeBinariesDir()}};
		ASSERT_TRUE(PublishRuntimePathContext(std::move(Paths)));
		FModuleManager::Get().LoadModule("RenderCore");
		struct FShaderExit
		{
			~FShaderExit() { FModuleManager::Get().UnloadModule("ShaderBuild", true); }
		} ShaderExit;
		Durin::Testing::FScopedRenderingEnvironment Rendering;
		FModuleManager::Get().LoadModuleChecked("Engine");
		FModuleManager::Get().LoadModuleChecked("ShaderBuild");
		CompileGlobalShaderMap();

		FFullscreenGeometryResources FullscreenGeometry;
		FVolumetricCloudRenderer Clouds(FullscreenGeometry);
		FVolumetricCloudShadowRenderer CloudShadows(FullscreenGeometry);
		bool Prepared = false;
		const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
		do
		{
			EnqueueRenderCommand("PrepareCloudRoutes", [&](FRHICommandListImmediate& Cmd) {
				++GRenderFrameCounterRenderThread;
				Cmd.GetExecutor().SubmitBeginFrame();
				FSceneView View;
				View.ViewRect.Width=64; View.ViewRect.Height=32;
				FVolumetricCloudRenderer::FRenderInput Input;
				Input.bRequested=true; Input.View=&View; Input.Width=64; Input.Height=32;
				Input.QualityTier=FVolumetricCloudRenderer::EQualityTier::Reference;
				FVolumetricCloudShadowRenderer::FRenderInput Shadow;
				Shadow.bRequested = true;
				Shadow.View = &View;
				Shadow.Width = Shadow.Height = FVolumetricCloudShadowRenderer::MapResolution;
				Prepared = Clouds.PrepareRoute_RenderThread(Cmd, Input, true, false).Route == FVolumetricCloudRenderer::ERoute::Fragment;
				Prepared &= Clouds.PrepareRoute_RenderThread(Cmd, Input, true, true).Route == FVolumetricCloudRenderer::ERoute::Compute;
				Prepared &= CloudShadows.PrepareRoute_RenderThread(Cmd, Shadow, true, false).Route == FVolumetricCloudShadowRenderer::ERoute::Fragment;
				Prepared &= CloudShadows.PrepareRoute_RenderThread(Cmd, Shadow, true, true).Route == FVolumetricCloudShadowRenderer::ERoute::Compute;
				Prepared &= Clouds.EnsureCompositeResources_RenderThread(Cmd);
				Cmd.GetExecutor().SubmitEndFrame();
			});
			FlushRenderingCommands();
			if (!Prepared) std::this_thread::sleep_for(std::chrono::milliseconds(1));
		} while (!Prepared && std::chrono::steady_clock::now() < Deadline);
		EXPECT_TRUE(Prepared) << "The host must prepare asynchronous shader and pipeline resources before route validation.";
		EnqueueRenderCommand("CheckCloudPasses", [&](FRHICommandListImmediate& CommandList) {
			auto CheckPixels = [&] {
				auto MakeVolume = [&CommandList](const char* Name, uint8 Value) {
					constexpr uint32 Size = 4;
					std::array<uint8, Size * Size * Size> Bytes{};
					Bytes.fill(Value);
					FTextureRHIRef Texture = GDynamicRHI->RHICreateTexture(
						CommandList,
						FRHITextureCreateDesc::Create3D(Name)
							.SetExtent(Size, Size)
							.SetDepth(Size)
							.SetFormat(EPixelFormat::R8_UNORM)
							.SetFlags(ETextureCreateFlags::ShaderResource)
					);
					if (Texture)
					{
						CommandList.UpdateTexture3D(Texture, 0,
							FUpdateTextureRegion3D(
								0, 0, 0, 0, 0, 0, Size, Size, Size
							),
							Size, Size * Size, std::as_bytes(std::span{Bytes})
						);
						CommandList.Transition({Texture, {Durin::ERHITextureAspect::Color, 0, 1, 0, 1},
							Durin::ERHIAccess::TransferWrite, Durin::ERHIAccess::GraphicsShaderRead});
					}
					return Texture;
				};
				FTextureRHIRef Base = MakeVolume("CloudRouteBase", 255);
				FTextureRHIRef Detail = MakeVolume("CloudRouteDetail", 0);
				FTextureRHIRef Depth = GDynamicRHI->RHICreateTexture(
					CommandList,
					FRHITextureCreateDesc::Create2D(
						"CloudRouteDepth", 64, 32, EPixelFormat::D32
					)
						.SetFlags(ETextureCreateFlags::DepthStencilTargetable | ETextureCreateFlags::ShaderResource)
				);
				FSamplerRHIRef Sampler = RHICreateSampler(
					FRHISamplerDesc::LinearRepeat()
				);
				ASSERT_TRUE(Base && Detail && Depth && Sampler);
				FRHIRenderPassInfo DepthPass{};
				DepthPass.RenderTargetLayout =
					RenderTargetLayouts::MakeDirectionalShadowDepth();
				DepthPass.DepthStencilRenderTarget = Depth;
				DepthPass.DepthStencilClearValue = FClearValueBinding(0.0f, 0u);
				CommandList.Transition({DepthPass.DepthStencilRenderTarget,
					Durin::ERHIAccess::Discard, Durin::ERHIAccess::DepthStencilReadWrite});
				CommandList.BeginRenderPass(
					DepthPass, "VolumetricCloudDepthClear"
				);
				CommandList.EndRenderPass();
				CommandList.Transition({DepthPass.DepthStencilRenderTarget,
					Durin::ERHIAccess::DepthStencilReadWrite, Durin::ERHIAccess::GraphicsShaderRead});

				FSceneView View;
				View.ViewLocation = {0.0, 0.0, 1000.0};
				ASSERT_TRUE(SceneViewProjection::BuildPerspectiveProjection(60.0, 1.0, 0.1, 500000.0, View.ProjectionMatrix));
				View.ViewRect.X = 7;
				View.ViewRect.Y = 5;
				View.ViewRect.Width = 40;
				View.ViewRect.Height = 20;
				FTextureRHIRef Weather = GDynamicRHI->RHICreateTexture(
					CommandList, FRHITextureCreateDesc::Create2D(
									 "CloudWeather", 1, 1, EPixelFormat::R8_UNORM
								 )
									 .SetFlags(ETextureCreateFlags::ShaderResource)
				);
				ASSERT_TRUE(Weather);
				const uint8 White = 255;
				CommandList.UpdateTexture2D(Weather, 0, 0,
					FUpdateTextureRegion2D(0, 0, 0, 0, 1, 1), 1,
					std::as_bytes(std::span{&White, 1}));
				CommandList.Transition({Weather, {Durin::ERHITextureAspect::Color, 0, 1, 0, 1},
					Durin::ERHIAccess::TransferWrite, Durin::ERHIAccess::GraphicsShaderRead});
				Tests::FCloudTestInputs Data(Base, Detail, Weather, Sampler);
				constexpr uint32 MapSize = FVolumetricCloudShadowRenderer::MapResolution;
				using EShadowRoute = FVolumetricCloudShadowRenderer::ERoute;
				auto TraceShadow = [&](const FSceneView& ShadowView, bool Compute, FVector3f Direction) {
					FRDGBuilder Graph;
					FCloudPasses Passes;
					Data.Cloud.Shadow = CloudShadows.PrepareRoute_RenderThread(CommandList,
						{.bRequested = true, .Parameters = Data.Cloud.Parameters, .View = &ShadowView,
						 .Width = MapSize, .Height = MapSize}, true, Compute);
					EXPECT_EQ(Data.Cloud.Shadow->Route, Compute ? EShadowRoute::Compute : EShadowRoute::Fragment);
					const auto Shadow = AddVolumetricCloudShadowPasses(Graph, CommandList, {ShadowView, Data.Cloud,
						Direction, CloudShadows, Passes, Data.Cloud.ImportDensity(Graph)});
					FTextureRHIRef Visibility;
					if (Shadow.Visibility)
						Graph.QueueTextureExtraction(Shadow.Visibility, &Visibility, ERHIAccess::GraphicsShaderRead);
					Graph.Execute(CommandList, &Data.Allocator);
					Passes.Finish(Graph, Data.Allocator, nullptr);
					return Visibility;
				};
				const auto Light = Data.Cloud.Parameters.LightDirection;
				auto FragmentShadow = TraceShadow(View, false, Light);
				auto ComputeShadow = TraceShadow(View, true, Light);
				ASSERT_TRUE(FragmentShadow && ComputeShadow);
				FByteBuffer FragmentShadowPixels, ComputeShadowPixels;
				ASSERT_TRUE(GDynamicRHI->RHIReadTexture2D(CommandList, FragmentShadow, 0, 0, FragmentShadowPixels));
				ASSERT_TRUE(GDynamicRHI->RHIReadTexture2D(CommandList, ComputeShadow, 0, 0, ComputeShadowPixels));
				ASSERT_EQ(FragmentShadowPixels.size(), size_t(MapSize) * MapSize * 8u);
				ASSERT_EQ(ComputeShadowPixels.size(), FragmentShadowPixels.size());
				bool bShadowParity = true;
				bool bHasOcclusion = false;
				for (size_t Offset = 0; bShadowParity && Offset < ComputeShadowPixels.size(); Offset += 8)
				{
					for (size_t Channel = 0; Channel < 3; ++Channel)
					{
						const float A = DecodeHalf(FragmentShadowPixels.data() + Offset + 2 * Channel);
						const float B = DecodeHalf(ComputeShadowPixels.data() + Offset + 2 * Channel);
						bShadowParity &= std::abs(A - B) <= std::max(1.0f, std::abs(A)) / 512.0f;
					}
					bHasOcclusion |= DecodeHalf(ComputeShadowPixels.data() + Offset + 4) > 0.0f;
				}
				EXPECT_TRUE(bShadowParity);
				EXPECT_TRUE(bHasOcclusion);
				// Light-space generation is independent of the camera projection and viewport.
				auto SingularView = View;
				SingularView.ProjectionMatrix = FMatrix(0.0);
				SingularView.ViewRect = {};
				for (const bool UseCompute : {false, true})
				{
					const auto Independent = TraceShadow(SingularView, UseCompute, Light);
					Durin::FByteBuffer Pixels;
					EXPECT_TRUE(Independent && GDynamicRHI->RHIReadTexture2D(CommandList, Independent, 0, 0, Pixels));
					EXPECT_EQ(Pixels, UseCompute ? ComputeShadowPixels : FragmentShadowPixels);
				}
				EXPECT_FALSE(TraceShadow(View, true, FVector3f(0.0f)));
				FTextureRHIRef SceneColor = GDynamicRHI->RHICreateTexture(
					CommandList,
					FRHITextureCreateDesc::Create2D(
						"CloudCompositeScene", 64, 32, EPixelFormat::RGBA16_FLOAT
					)
						.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource)
				);
				ASSERT_TRUE(SceneColor);
				FRHIRenderPassInfo SceneClear{};
				SceneClear.RenderTargetLayout =
					RenderTargetLayouts::MakeScreenPassOutput(SceneColor->GetFormat());
				SceneClear.ColorRenderTargets[0] = SceneColor;
				SceneClear.ColorClearValues[0] =
					FClearValueBinding(0.25f, 0.5f, 0.75f, 1.0f);
				CommandList.Transition({SceneClear.ColorRenderTargets[0],
					Durin::ERHIAccess::Discard, Durin::ERHIAccess::ColorAttachmentReadWrite});
				CommandList.BeginRenderPass(
					SceneClear, "VolumetricCloudCompositeSceneClear"
				);
				CommandList.EndRenderPass();
				CommandList.Transition({SceneClear.ColorRenderTargets[0],
					Durin::ERHIAccess::ColorAttachmentReadWrite, Durin::ERHIAccess::GraphicsShaderRead});
				FTextureRHIRef Compute, Composite;
				FByteBuffer ComputePixels, CompositePixels;
				// Exercise the real shader below, inside and above the layer, including a ray pointing away.
				struct FCamera { double Height; double Slope; bool Hits; };
				constexpr FCamera Cameras[] = {{1000, 0.15, true}, {2500, 0, true},
					{4500, -0.5, true}, {4500, 0.5, false}, {1000, 0.5, true}};
				View.Settings.VolumetricCloud.Quality = EVolumetricCloudQuality::Reference;
				for (const auto& Camera : Cameras)
				{
					View.ViewLocation.z = Camera.Height;
					View.ViewMatrix = BuildViewMatrix(View.ViewLocation, Math::Normalize(FVector3(1.0, 0.0, Camera.Slope)));
					View.ViewProjectionMatrix = View.ProjectionMatrix * View.ViewMatrix;
					FSceneViewTemporalContext Temporal{};
					FRDGBuilder Graph;
					FCloudPasses Passes;
					Data.Cloud.PrepareRoutes(CommandList, View, Clouds, CloudShadows, {64, 32}, false, true);
					const FSceneColorGraphOutput Scene{.Color = {.Texture = Data.Import(Graph, SceneColor, "Color")},
						.Depth = Data.Import(Graph, Depth, "Depth")};
					const FVolumetricCloudPassInputs Inputs{View, CommandList, &Data.Cloud, Clouds,
						Passes, Temporal, nullptr, Data.Cloud.ImportDensity(Graph), Scene, nullptr, {64, 32}};
					const auto Spatial = Clouds.AddSpatialPass(Graph, Inputs);
					ASSERT_TRUE(Spatial);
					const auto Output = Clouds.AddCompositePass(Graph, Inputs, {Spatial});
					Composite = nullptr;
					Compute = nullptr;
					Graph.QueueTextureExtraction(Spatial, &Compute, ERHIAccess::GraphicsShaderRead);
					Graph.QueueTextureExtraction(Output.Color.Texture, &Composite, ERHIAccess::GraphicsShaderRead);
					Graph.Execute(CommandList, &Data.Allocator);
					Passes.Finish(Graph, Data.Allocator, nullptr);
					ASSERT_TRUE(Compute && Composite);
					ASSERT_TRUE(GDynamicRHI->RHIReadTexture2D(CommandList, Compute, 0, 0, ComputePixels));
					ASSERT_EQ(ComputePixels.size(), 64u * 32u * 8u);
					const float Transmission = DecodeHalf(ComputePixels.data() + (15u * 64u + 27u) * 8u + 6u);
					EXPECT_EQ(Transmission < 0.99f, Camera.Hits) << "Camera height " << Camera.Height;
				}
				ASSERT_TRUE(GDynamicRHI->RHIReadTexture2D(CommandList, Composite, 0, 0, CompositePixels));
				ASSERT_EQ(CompositePixels.size(), ComputePixels.size());
				const size_t Center = (15u * 64u + 32u) * 8u;
				for (size_t Channel = 0; Channel < 3; ++Channel)
				{
					const float Scene = std::array{0.25f, 0.5f, 0.75f}[Channel];
					const float Expected = DecodeHalf(ComputePixels.data() + Center + Channel * 2u)
						+ DecodeHalf(ComputePixels.data() + Center + 6u) * Scene;
					EXPECT_NEAR(DecodeHalf(CompositePixels.data() + Center + Channel * 2u), Expected, 2.0f / 1024.0f);
					EXPECT_NEAR(DecodeHalf(CompositePixels.data() + Channel * 2u), Scene, 1.0f / 1024.0f);
				}

				FVolumetricCloudViewHistory History;
				const FSceneViewTemporalMetadata Camera{View.ProjectionMatrix, View.ViewProjectionMatrix, View.ViewRect, 64, 32};
				for (uint32 Frame = 0; Frame < 5; ++Frame)
				{
					SCOPED_TRACE(Frame);
					const bool SpatialOnly = Frame >= 3;
					const bool Culled = Frame == 3;
					View.Settings.VolumetricCloud.Quality = SpatialOnly ? EVolumetricCloudQuality::Reference : EVolumetricCloudQuality::High;
					auto Temporal = History.Begin(Camera, Frame, Frame == 2);
					FRDGBuilder Graph;
					FCloudPasses Passes;
					Data.Cloud.PrepareRoutes(CommandList, View, Clouds, CloudShadows, {64, 32}, false, Frame % 2 == 0);
					const FSceneColorGraphOutput Scene{.Color = {.Texture = Data.Import(Graph, SceneColor, "Color")},
						.Depth = Data.Import(Graph, Depth, "Depth")};
					const FVolumetricCloudPassInputs Inputs{View, CommandList, &Data.Cloud, Clouds,
						Passes, Temporal, &History, Data.Cloud.ImportDensity(Graph), Scene, nullptr, {64, 32}};
					const auto Spatial = Clouds.AddSpatialPass(Graph, Inputs);
					ASSERT_TRUE(Spatial);
					const auto Result = Clouds.AddTemporalPass(Graph, Inputs, Spatial);
					EXPECT_EQ(Result.Status, Frame == 1 ? ECloudHistoryStatus::Accepted : ECloudHistoryStatus::Rejected);
					FTextureRHIRef Retained;
					if (SpatialOnly && !Culled) Graph.QueueTextureExtraction(Result.Cloud, &Retained, ERHIAccess::GraphicsShaderRead);
					const auto Sequence = History.GetSuccessfulSequence();
					EXPECT_FALSE(Passes.Statistics.bHistoryAvailable);
					Graph.Execute(CommandList, &Data.Allocator);
					Passes.Finish(Graph, Data.Allocator, &History);
					EXPECT_EQ(History.GetSuccessfulSequence(), Sequence + !Culled);
					EXPECT_EQ(Passes.Statistics.bHistoryAvailable, !Culled);
					EXPECT_EQ(Passes.Statistics.bHistoryAccepted, Frame == 1);
					if (Culled) History.Abort();
					EXPECT_EQ(bool(History.CommittedTexture), Frame != 4);
				}
				History.Reset();

				auto ReadComposite = [&](const FSceneView& TestView, FRHITexture* Cloud, FRHITexture* SceneDepth, FByteBuffer& Pixels) {
					FRDGBuilder Graph;
					FCloudPasses Passes;
					FSceneViewTemporalContext Temporal{};
					Data.Cloud.Spatial = FPreparedCloudSpatial{.bCompositeReady = true};
					const FSceneColorGraphOutput Scene{.Color = {.Texture = Data.Import(Graph, SceneColor, "Color")},
						.Depth = Data.Import(Graph, SceneDepth, "Depth")};
					const auto Output = Clouds.AddCompositePass(Graph, {TestView, CommandList, &Data.Cloud,
						Clouds, Passes, Temporal, nullptr, {}, Scene,
						Data.Import(Graph, ComputeShadow, "Shadow"), {64, 32}}, {Data.Import(Graph, Cloud, "Cloud")});
					FTextureRHIRef Composite;
					Graph.QueueTextureExtraction(Output.Color.Texture, &Composite, ERHIAccess::GraphicsShaderRead);
					Graph.Execute(CommandList, &Data.Allocator);
					Passes.Finish(Graph, Data.Allocator, nullptr);
					return Composite && GDynamicRHI->RHIReadTexture2D(CommandList, Composite, 0, 0, Pixels)
						&& Pixels.size() == ComputePixels.size();
				};
				for (auto Mode : {EVolumetricCloudDebugMode::Radiance, EVolumetricCloudDebugMode::Transmittance,
					EVolumetricCloudDebugMode::ShadowVisibility})
				{
					View.Settings.VolumetricCloud.DebugMode = Mode;
					FByteBuffer Pixels;
					ASSERT_TRUE(ReadComposite(View, Compute, Depth, Pixels));
					const uint32 X = static_cast<uint32>((32.5f - View.ViewRect.X) * MapSize / View.ViewRect.Width);
					const uint32 Y = static_cast<uint32>((15.5f - View.ViewRect.Y) * MapSize / View.ViewRect.Height);
					const float Expected = Mode == EVolumetricCloudDebugMode::ShadowVisibility
						? std::exp(-DecodeHalf(ComputeShadowPixels.data() + (Y * MapSize + X) * 8u + 4u))
						: DecodeHalf(ComputePixels.data() + Center + (Mode == EVolumetricCloudDebugMode::Radiance ? 0u : 6u));
					EXPECT_NEAR(DecodeHalf(Pixels.data() + Center), Expected, 2.0f / 1024.0f);
				}
				View.Settings.VolumetricCloud.DebugMode = EVolumetricCloudDebugMode::Lit;

				std::vector<uint16> EdgeCloud(32u * 16u * 4u, 0u);
				for (uint32 Y = 0; Y < 16; ++Y)
					for (uint32 X = 0; X < 32; ++X)
					{
						const size_t Pixel = (static_cast<size_t>(Y) * 32 + X) * 4;
						if (X < 16)
							EdgeCloud[Pixel] = 0x3c00u;
						else
							EdgeCloud[Pixel + 3] = 0x3c00u;
					}
				std::vector<float> EdgeDepth(64u * 32u, 0.2f);
				for (uint32 Y = 0; Y < 32; ++Y)
					for (uint32 X = 32; X < 64; ++X)
						EdgeDepth[static_cast<size_t>(Y) * 64 + X] = 0.8f;
				FTextureRHIRef EdgeCloudTexture = GDynamicRHI->RHICreateTexture(
					CommandList, FRHITextureCreateDesc::Create2D(
									 "CloudBilateralEdge", 32, 16, EPixelFormat::RGBA16_FLOAT
								 )
									 .SetFlags(ETextureCreateFlags::ShaderResource)
				);
				FTextureRHIRef EdgeDepthTexture = GDynamicRHI->RHICreateTexture(
					CommandList, FRHITextureCreateDesc::Create2D(
									 "CloudBilateralDepthEdge", 64, 32, EPixelFormat::R32_FLOAT
								 )
									 .SetFlags(ETextureCreateFlags::ShaderResource)
				);
				ASSERT_TRUE(EdgeCloudTexture && EdgeDepthTexture);
				{
					CommandList.UpdateTexture2D(EdgeCloudTexture, 0, 0,
						FUpdateTextureRegion2D(0, 0, 0, 0, 32, 16), 32u * 8u,
						std::as_bytes(std::span{EdgeCloud}));
					CommandList.Transition({EdgeCloudTexture, {Durin::ERHITextureAspect::Color, 0, 1, 0, 1},
						Durin::ERHIAccess::TransferWrite, Durin::ERHIAccess::GraphicsShaderRead});
					CommandList.UpdateTexture2D(EdgeDepthTexture, 0, 0,
						FUpdateTextureRegion2D(0, 0, 0, 0, 64, 32), 64u * 4u,
						std::as_bytes(std::span{EdgeDepth}));
					CommandList.Transition({EdgeDepthTexture, {Durin::ERHITextureAspect::Color, 0, 1, 0, 1},
						Durin::ERHIAccess::TransferWrite, Durin::ERHIAccess::GraphicsShaderRead});
					FSceneView EdgeView = View;
					EdgeView.ViewRect.X = 0;
					EdgeView.ViewRect.Y = 0;
					EdgeView.ViewRect.Width = 64;
					EdgeView.ViewRect.Height = 32;
					FByteBuffer EdgePixels;
					ASSERT_TRUE(ReadComposite(EdgeView, EdgeCloudTexture, EdgeDepthTexture, EdgePixels));
					const size_t Left = (15u * 64u + 31u) * 8u;
					const size_t Right = (15u * 64u + 32u) * 8u;
					EXPECT_GE(DecodeHalf(EdgePixels.data() + Left), 0.99f);
					EXPECT_NEAR(DecodeHalf(EdgePixels.data() + Right), 0.25f, 2.0f / 1024.0f);
				}
			};
			CommandList.GetExecutor().SubmitBeginFrame();
			CheckPixels();
			CommandList.GetExecutor().SubmitEndFrame();
			Clouds.ReleaseResources_RenderThread();
			CloudShadows.ReleaseResources_RenderThread();
			FullscreenGeometry.ReleaseResources_RenderThread();
		});
		FlushRenderingCommands();

		// Retain live PSO handles so both routes can be compared across publications.
		auto PreparePipelines = [&] {
			std::vector<FPSOPrecacheRequestResult> Pipelines;
			EnqueueRenderCommand("PrepareCloudPSOs", [&](FRHICommandListImmediate& Commands) {
				++GRenderFrameCounterRenderThread;
				Commands.GetExecutor().SubmitBeginFrame();
				FSceneView View;
				View.ViewRect.Width = 64;
				View.ViewRect.Height = 32;
				FVolumetricCloudRenderer::FRenderInput Input;
				Input.bRequested = true;
				Input.View = &View;
				Input.Width = 64;
				Input.Height = 32;
				Input.QualityTier = FVolumetricCloudRenderer::EQualityTier::Reference;
				FPSOPrecacheDataArray Initializers;
				Clouds.PrepareRoute_RenderThread(Commands, Input, true, false, &Initializers);
				Clouds.PrepareRoute_RenderThread(Commands, Input, false, true, &Initializers);
				const FVolumetricCloudShadowRenderer::FRenderInput Shadow{
					.bRequested = true, .View = &View, .Width = FVolumetricCloudShadowRenderer::MapResolution,
					.Height = FVolumetricCloudShadowRenderer::MapResolution};
				CloudShadows.PrepareRoute_RenderThread(Commands, Shadow, true, false, &Initializers);
				CloudShadows.PrepareRoute_RenderThread(Commands, Shadow, false, true, &Initializers);
				if (Clouds.EnsureTemporalResources_RenderThread(Commands))
					Clouds.CollectTemporalPSOInitializers(Initializers);
				if (Clouds.EnsureCompositeResources_RenderThread(Commands))
					Clouds.CollectCompositePSOInitializers(Initializers);
				for (const auto& Data : Initializers)
				{
					auto Request = PrecachePSO(Data);
					EXPECT_TRUE(Request);
					Pipelines.push_back(std::move(Request));
				}
				Commands.GetExecutor().SubmitEndFrame();
			});
			FlushRenderingCommands();
			for (const auto& Pipeline : Pipelines) EXPECT_EQ(Pipeline.Wait(), ERHIPipelineState::Ready);
			return Pipelines;
		};

		auto CheckReload = [&] {
			const auto Original = PreparePipelines();
			ASSERT_EQ(Original.size(), 6u); // Spatial and shadow routes, temporal reconstruction and composite.
			EXPECT_EQ(PreparePipelines(), Original);

			const auto ShaderPath = Source / "VolumetricCloudDensity.inl";
			std::ifstream Input(ShaderPath, std::ios::binary);
			ASSERT_TRUE(Input);
			std::string Code{std::istreambuf_iterator<char>(Input), {}};
			Input.close();
			const auto Profile = Code.find("0.15");
			ASSERT_NE(Profile, std::string::npos);
			Code.replace(Profile, 4, "0.25");
			auto Reload = [&](const std::string& Text) {
				std::ofstream Output(ShaderPath, std::ios::binary | std::ios::trunc);
				Output << Text;
				Output.close();
				ASSERT_TRUE(Output);
				CompileGlobalShaderMap();
				FlushRenderingCommands();
			};
			Reload(Code);
			const auto Updated = PreparePipelines();
			ASSERT_EQ(Updated.size(), Original.size());
			for (size_t Index = 0; Index < 4; ++Index)
				EXPECT_NE(Updated[Index], Original[Index]) << Index;
			EXPECT_EQ(Updated[4], Original[4]);
			EXPECT_EQ(Updated[5], Original[5]);
			Reload(Code + "\n#error intentional cloud reload failure\n");
			EXPECT_EQ(PreparePipelines(), Updated);
		};
		CheckReload();

		// No published shaders: stale prepared draws must not be offered for warmup.
		EnqueueRenderCommand("UnpublishCloudShaders", [](FRHICommandListImmediate&) {
			GetGlobalShaderMap().Shutdown_RenderThread();
		});
		EXPECT_TRUE(PreparePipelines().empty());
		EnqueueRenderCommand("ReleaseCloudPSOs", [&](FRHICommandListImmediate&) {
			Clouds.ReleaseResources_RenderThread();
			CloudShadows.ReleaseResources_RenderThread();
			FullscreenGeometry.ReleaseResources_RenderThread();
		});
		FlushRenderingCommands();
	}
} // namespace Durin
