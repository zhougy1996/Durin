#include "Shader/GlobalShader.h"
#include <gtest/gtest.h>

#include "VulkanEngineTestSupport.h"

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
#include "RenderPipelineCreation.h"
#include "RHI.h"
#include "RHICommandList.h"
#include "RenderingThread.h"
#include "Threading/TaskRuntime.h"
#include "Renderers/SceneViewState.h"
#include "RendererFeatureTargetTestFixture.h"
#include "Renderers/VolumetricCloudRenderer.h"
#include "Renderers/VolumetricCloudShadowRenderer.h"
#include "Resources/FullscreenGeometryResources.h"
#include "Resources/RendererResourceCoordinator.h"
#include "Resources/RenderTargetLayouts.h"
#include "SceneView.h"
#include "SceneViewProjection.h"
#include <vulkan/vulkan.hpp>
#include "VulkanRHIPrivate.h"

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

	TEST(FVolumetricCloudVulkanTests, RoutesRenderAndRecreatesTargetsThroughPublicRHI)
	{
		if (!GIsGameThreadIdInitialized)
		{
			GGameThreadId = FPlatformLTS::GetCurrentThreadId();
			GIsGameThreadIdInitialized = true;
		}
		const bool OwnScheduler = !IsTaskSchedulerRunning();
		if (OwnScheduler) ASSERT_TRUE(InitializeTaskScheduler(2));
		struct FStopScheduler { bool Owned; ~FStopScheduler() { if (Owned) ShutdownTaskScheduler(); } } Stop{OwnScheduler};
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
		RHIInit(Durin::Tests::GetVulkanEngineTestInitializationContext());
		ASSERT_NE(GDynamicRHI, nullptr);
		InitRenderingThread();
		FModuleManager::Get().LoadModuleChecked("Engine");
		FModuleManager::Get().LoadModuleChecked("ShaderBuild");
		CompileGlobalShaderMap();

		FRendererResourceCoordinator Coordinator;
		FFullscreenGeometryResources FullscreenGeometry;
		FVolumetricCloudRenderer Clouds(
			Coordinator, FullscreenGeometry);
		FVolumetricCloudShadowRenderer CloudShadows(FullscreenGeometry);
		EnqueueRenderCommand("BeginCloudPreparation", [&](FRHICommandListImmediate&) {
			Coordinator.Apply_RenderThread(ERendererResourceInvalidationCause::ManualRetry, {});
		});
		bool Prepared = false;
		const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
		do
		{
			EnqueueRenderCommand("PrepareCloudRoutes", [&](FRHICommandListImmediate& Cmd) {
				++GRenderFrameCounterRenderThread;
				GDynamicRHI->RHIBeginFrame_RenderThread(Cmd);
				FSceneView View;
				View.ViewRect.Width=64; View.ViewRect.Height=32;
				FVolumetricCloudRenderer::FRenderInput Input;
				Input.bRequested=true; Input.View=&View; Input.Width=64; Input.Height=32;
				Input.QualityTier=FVolumetricCloudRenderer::EQualityTier::Reference;
				FVolumetricCloudShadowRenderer::FRenderInput Shadow;
				Shadow.bRequested=true; Shadow.View=&View; Shadow.Width=64; Shadow.Height=32;
				Prepared = Clouds.PrepareRoute_RenderThread(Cmd, Input, true, false).Route == FVolumetricCloudRenderer::ERoute::Fragment;
				Prepared &= Clouds.PrepareRoute_RenderThread(Cmd, Input, true, true).Route == FVolumetricCloudRenderer::ERoute::Compute;
				Prepared &= CloudShadows.PrepareRoute_RenderThread(Cmd, Shadow, true, false).Route == FVolumetricCloudShadowRenderer::ERoute::Fragment;
				Prepared &= CloudShadows.PrepareRoute_RenderThread(Cmd, Shadow, true, true).Route == FVolumetricCloudShadowRenderer::ERoute::Compute;
				Prepared &= Clouds.EnsureTemporalResources_RenderThread(Cmd);
				Prepared &= Clouds.EnsureCompositeResources_RenderThread(Cmd);
				GDynamicRHI->RHIEndFrame_RenderThread(Cmd);
			});
			FlushRenderingCommands();
			if (!Prepared) std::this_thread::sleep_for(std::chrono::milliseconds(1));
		} while (!Prepared && std::chrono::steady_clock::now() < Deadline);
		EXPECT_TRUE(Prepared) << "The host must prepare asynchronous shader and pipeline resources before route validation.";
		auto Results = std::make_shared<std::array<bool, 39>>();
		EnqueueRenderCommand("VolumetricCloudTargetLifecycle",
			[&Coordinator, &Clouds, &CloudShadows,
				&FullscreenGeometry, Results](
				FRHICommandListImmediate& CommandList
			) {
				(*Results)[0] = Tests::FRendererFeatureTargetFixture::
					CreateCloudFragment(64, 32).has_value();
				auto FragmentTargets = Tests::FRendererFeatureTargetFixture::
					CreateCloudFragment(64, 32);
				(*Results)[1] = FragmentTargets && FragmentTargets->Cloud
								&& FragmentTargets->Cloud->GetFormat()
									   == EPixelFormat::RGBA16_FLOAT;
				auto ComputeTargets = Tests::FRendererFeatureTargetFixture::
					CreateCloudCompute(64, 32);
				(*Results)[2] = ComputeTargets && ComputeTargets->Cloud
								&& ComputeTargets->SampledView && ComputeTargets->StorageView;
				(*Results)[3] = FragmentTargets && ComputeTargets
					&& FVolumetricCloudRenderer::FSpatial::CalculateTargetBytes(64, 32)
						== 64ull * 32ull * 8ull;

				GDynamicRHI->RHIBeginFrame_RenderThread(CommandList);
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
						CommandList.TransitionTextures(std::array{Durin::FRHITextureTransition{
							Texture, {Durin::ERHITextureAspect::Color, 0, 1, 0, 1},
							Durin::ERHIAccess::TransferWrite, Durin::ERHIAccess::GraphicsShaderRead}});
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
				if (!Base || !Detail || !Depth || !Sampler)
				{
					GDynamicRHI->RHIEndFrame_RenderThread(CommandList);
					return;
				}
				FRHIRenderPassInfo DepthPass{};
				DepthPass.RenderTargetLayout =
					RenderTargetLayouts::MakeDirectionalShadowDepth();
				DepthPass.DepthStencilRenderTarget = Depth;
				DepthPass.DepthStencilClearValue = FClearValueBinding(0.5f, 0u);
				CommandList.BeginRenderPass(
					DepthPass, "VolumetricCloudDepthClear"
				);
				CommandList.EndRenderPass();

				FSceneView View;
				View.ViewLocation = {0.0, 0.0, 1000.0};
				const FVector3 Forward = Math::Normalize(FVector3(1.0, 0.0, 0.15));
				View.ViewMatrix = BuildViewMatrix(View.ViewLocation, Forward);
				if (!SceneViewProjection::BuildPerspectiveProjection(
						60.0, 1.0, 0.1, 500000.0,
						ESceneDepthConvention::ReversedZ,
						View.ProjectionMatrix
					))
				{
					GDynamicRHI->RHIEndFrame_RenderThread(CommandList);
					return;
				}
				View.ViewProjectionMatrix = View.ProjectionMatrix * View.ViewMatrix;
				View.ViewRect.X = 7;
				View.ViewRect.Y = 5;
				View.ViewRect.Width = 40;
				View.ViewRect.Height = 20;
				View.DepthConvention = ESceneDepthConvention::ReversedZ;
				FVolumetricCloudRenderer::FRenderInput Input{
					.bRequested = true,
					.Textures = {
						.BaseDensity = Base,
						.DetailDensity = Detail,
						.SceneDepth = Depth,
						.DensitySampler = Sampler
					},
					.View = &View,
					.QualityTier = FVolumetricCloudRenderer::EQualityTier::Reference,
					.Width = 64,
					.Height = 32
				};

				const auto Fragment = Clouds.Render_RenderThread(
					CommandList, &*FragmentTargets, nullptr, Input
				);
				(*Results)[4] = Fragment.Cloud == FragmentTargets->Cloud.GetReference();
				(*Results)[5] = Fragment.Counters.Route
								== FVolumetricCloudRenderer::ERoute::Fragment;
				(*Results)[6] = Fragment.Counters.Dispatches == 0
								&& Fragment.Counters.Draws == 1
								&& Fragment.Counters.Copies == 0;
				Durin::FByteBuffer FragmentPixels;
				GDynamicRHI->RHIEndFrame_RenderThread(CommandList);
				GDynamicRHI->RHIBeginFrame_RenderThread(CommandList);

				const auto Compute = Clouds.Render_RenderThread(
					CommandList, &*FragmentTargets, &*ComputeTargets, Input
				);
				(*Results)[8] = Compute.Cloud == ComputeTargets->Cloud.GetReference();
				(*Results)[9] = Compute.Counters.Route
								 == FVolumetricCloudRenderer::ERoute::Compute;
				(*Results)[10] = Compute.Counters.Dispatches == 1
								 && Compute.Counters.Draws == 0
								 && Compute.Counters.Copies == 0;
				FTextureRHIRef Weather = GDynamicRHI->RHICreateTexture(
					CommandList, FRHITextureCreateDesc::Create2D(
									 "CloudShadowWeather", 1, 1, EPixelFormat::R8_UNORM
								 )
									 .SetFlags(ETextureCreateFlags::ShaderResource)
				);
				const uint8 White = 255;
				if (Weather)
				{
					CommandList.UpdateTexture2D(Weather, 0, 0,
					FUpdateTextureRegion2D(0, 0, 0, 0, 1, 1), 1,
					std::as_bytes(std::span{&White, 1}));
					CommandList.TransitionTextures(std::array{Durin::FRHITextureTransition{
						Weather, {Durin::ERHITextureAspect::Color, 0, 1, 0, 1},
						Durin::ERHIAccess::TransferWrite, Durin::ERHIAccess::GraphicsShaderRead}});
				}
				auto ShadowFragmentTargets =
					Tests::FRendererFeatureTargetFixture::CreateCloudShadowFragment(64, 32);
				auto ShadowComputeTargets =
					Tests::FRendererFeatureTargetFixture::CreateCloudShadowCompute(64, 32);
				FVolumetricCloudShadowRenderer::FRenderInput ShadowInput{
					.bRequested = true, .BaseDensity = Base, .DetailDensity = Detail, .Weather = Weather, .SceneDepth = Depth, .DensitySampler = Sampler, .Parameters = Input.Parameters, .View = &View, .QualityTier = FVolumetricCloudRenderer::EQualityTier::High, .Width = 64, .Height = 32
				};
				const auto FragmentShadow = CloudShadows.Render_RenderThread(
					CommandList, &*ShadowFragmentTargets, nullptr, ShadowInput
				);
				(*Results)[28] = FragmentShadow.Visibility
									 == ShadowFragmentTargets->Visibility.GetReference()
								 && FragmentShadow.Route
										== FVolumetricCloudShadowRenderer::ERoute::Fragment;
				(*Results)[29] = FragmentShadow.SampleCount == 6
								 && FragmentShadow.TargetBytes == 64u * 32u;
				Durin::FByteBuffer FragmentShadowPixels;
				CommandList.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
				const bool bFragmentShadowRead = GDynamicRHI->RHIReadTexture2D(
					CommandList, FragmentShadow.Visibility, 0, 0, FragmentShadowPixels
				);
				const auto ComputeShadow = CloudShadows.Render_RenderThread(
					CommandList, &*ShadowFragmentTargets, &*ShadowComputeTargets,
					ShadowInput
				);
				(*Results)[30] = ComputeShadow.Visibility
									 == ShadowComputeTargets->Visibility.GetReference()
								 && ComputeShadow.Route
										== FVolumetricCloudShadowRenderer::ERoute::Compute;
				(*Results)[31] = ShadowFragmentTargets && ShadowComputeTargets
					&& FVolumetricCloudShadowRenderer::CalculateTargetBytes(64, 32)
						== 64u * 32u;
				Durin::FByteBuffer ComputeShadowPixels;
				CommandList.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
				const bool bComputeShadowRead = GDynamicRHI->RHIReadTexture2D(
					CommandList, ComputeShadow.Visibility, 0, 0, ComputeShadowPixels
				);
				bool bShadowParity = bFragmentShadowRead && bComputeShadowRead
					&& FragmentShadowPixels.size() == size_t(ShadowInput.Width) * ShadowInput.Height
					&& ComputeShadowPixels.size() == FragmentShadowPixels.size();
				bool bHasOcclusion = false;
				for (uint32 Y = 0; bShadowParity && Y < ShadowInput.Height; ++Y)
				{
					for (uint32 X = 0; bShadowParity && X < ShadowInput.Width; ++X)
					{
						const size_t Index = size_t(Y) * ShadowInput.Width + X;
						const auto& Rect = View.ViewRect;
						if (X < Rect.X || X >= Rect.X + Rect.Width || Y < Rect.Y || Y >= Rect.Y + Rect.Height)
						{
							bShadowParity = FragmentShadowPixels[Index] == std::byte{255};
							continue;
						}
						bShadowParity = std::abs(std::to_integer<int>(FragmentShadowPixels[Index])
							- std::to_integer<int>(ComputeShadowPixels[Index])) <= 1;
						bHasOcclusion |= ComputeShadowPixels[Index] < std::byte{255};
					}
				}
				(*Results)[34] = bShadowParity && bHasOcclusion;
				// Invalid uniform after route preparation must publish neither target.
				auto SingularView = View;
				SingularView.ProjectionMatrix = FMatrix(0.0);
				auto SingularInput = ShadowInput;
				SingularInput.View = &SingularView;
				for (const bool UseCompute : {false, true})
				{
					const auto Failed = CloudShadows.Render_RenderThread(CommandList, &*ShadowFragmentTargets,
						UseCompute ? &*ShadowComputeTargets : nullptr, SingularInput);
					EXPECT_EQ(Failed.Visibility, nullptr);
					EXPECT_EQ(Failed.Route, FVolumetricCloudShadowRenderer::ERoute::FactorOne);
					EXPECT_EQ(Failed.Reason, FVolumetricCloudShadowRenderer::ERouteReason::InvalidInputs);
				}
				ShadowInput.Parameters.LightDirection = FVector3f(0.0f);
				const auto InvalidShadow = CloudShadows.Render_RenderThread(
					CommandList, &*ShadowFragmentTargets, &*ShadowComputeTargets,
					ShadowInput
				);
				(*Results)[32] = !InvalidShadow.Visibility
								 && InvalidShadow.Reason
										== FVolumetricCloudShadowRenderer::ERouteReason::InvalidInputs;
				Durin::FByteBuffer ComputePixels;
				FTextureRHIRef SceneColor = GDynamicRHI->RHICreateTexture(
					CommandList,
					FRHITextureCreateDesc::Create2D(
						"CloudCompositeScene", 64, 32, EPixelFormat::RGBA16_FLOAT
					)
						.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource)
				);
				if (!SceneColor)
				{
					GDynamicRHI->RHIEndFrame_RenderThread(CommandList);
					return;
				}
				FRHIRenderPassInfo SceneClear{};
				SceneClear.RenderTargetLayout =
					RenderTargetLayouts::MakeVolumetricCloudOutput();
				SceneClear.ColorRenderTargets[0] = SceneColor;
				SceneClear.ColorClearValues[0] =
					FClearValueBinding(0.25f, 0.5f, 0.75f, 1.0f);
				CommandList.BeginRenderPass(
					SceneClear, "VolumetricCloudCompositeSceneClear"
				);
				CommandList.EndRenderPass();
				auto CompositeTargets =
					Tests::FRendererFeatureTargetFixture::CreateCloudComposite(64, 32);
				if (!CompositeTargets)
				{
					GDynamicRHI->RHIEndFrame_RenderThread(CommandList);
					return;
				}
				FRHITexture* Composite = Clouds.Composite_RenderThread(
					CommandList, *CompositeTargets, SceneColor, Compute.Cloud, Depth, View
				);
				(*Results)[14] = Composite != nullptr;
				(*Results)[18] = FragmentTargets && ComputeTargets && CompositeTargets;
				CommandList.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
				(*Results)[7] = GDynamicRHI->RHIReadTexture2D(
									CommandList, Fragment.Cloud, 0, 0, FragmentPixels
								)
								&& !FragmentPixels.empty();
				(*Results)[11] = GDynamicRHI->RHIReadTexture2D(
									 CommandList, Compute.Cloud, 0, 0, ComputePixels
								 )
								 && ComputePixels.size() == FragmentPixels.size();
				bool bParity = FragmentPixels.size() == ComputePixels.size();
				for (size_t Offset = 0;
					 bParity && Offset + 1 < ComputePixels.size(); Offset += 2)
				{
					bParity = std::abs(DecodeHalf(ComputePixels.data() + Offset) - DecodeHalf(FragmentPixels.data() + Offset))
							  <= 2.0f / 1024.0f;
				}
				(*Results)[13] = bParity;
				Durin::FByteBuffer CompositePixels;
				(*Results)[15] = GDynamicRHI->RHIReadTexture2D(
									 CommandList, Composite, 0, 0, CompositePixels
								 )
								 && CompositePixels.size() == ComputePixels.size();
				const size_t Center = (15u * 64u + 32u) * 8u;
				bool bCompositeAlgebra = CompositePixels.size() >= Center + 8u;
				for (size_t Channel = 0;
					 bCompositeAlgebra && Channel < 3; ++Channel)
				{
					const float Scene = std::array{0.25f, 0.5f, 0.75f}[Channel];
					const float Expected =
						DecodeHalf(ComputePixels.data() + Center + Channel * 2u)
						+ DecodeHalf(ComputePixels.data() + Center + 6u) * Scene;
					bCompositeAlgebra = std::abs(
											DecodeHalf(CompositePixels.data() + Center + Channel * 2u)
											- Expected
										)
										<= 2.0f / 1024.0f;
				}
				(*Results)[16] = bCompositeAlgebra;
				(*Results)[17] = CompositePixels.size() >= 8u
								 && std::abs(DecodeHalf(CompositePixels.data()) - 0.25f)
										<= 1.0f / 1024.0f
								 && std::abs(DecodeHalf(CompositePixels.data() + 2u) - 0.5f)
										<= 1.0f / 1024.0f
								 && std::abs(DecodeHalf(CompositePixels.data() + 4u) - 0.75f)
										<= 1.0f / 1024.0f;

				auto ReadDebug = [&](EVolumetricCloudDebugMode Mode,
					FRHITexture* ShadowVisibility, bool bHistoryAvailable,
					bool bHistoryAccepted, Durin::FByteBuffer& Pixels) {
					View.Settings.VolumetricCloud.DebugMode = Mode;
					FRHITexture* Output = Clouds.Composite_RenderThread(
						CommandList, *CompositeTargets, SceneColor, Compute.Cloud, Depth,
						ShadowVisibility, bHistoryAvailable, bHistoryAccepted, View);
					CommandList.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
					return Output && GDynamicRHI->RHIReadTexture2D(
						CommandList, Output, 0, 0, Pixels);
				};
				Durin::FByteBuffer DebugPixels;
				(*Results)[35] = ReadDebug(EVolumetricCloudDebugMode::Radiance,
					nullptr, false, false, DebugPixels)
					&& DebugPixels.size() >= Center + 8u
					&& std::abs(DecodeHalf(DebugPixels.data() + Center)
						- DecodeHalf(ComputePixels.data() + Center)) <= 2.0f / 1024.0f;
				DebugPixels.clear();
				(*Results)[36] = ReadDebug(EVolumetricCloudDebugMode::Transmittance,
					nullptr, false, false, DebugPixels)
					&& DebugPixels.size() >= Center + 8u
					&& std::abs(DecodeHalf(DebugPixels.data() + Center)
						- DecodeHalf(ComputePixels.data() + Center + 6u)) <= 2.0f / 1024.0f;
				DebugPixels.clear();
				(*Results)[37] = ReadDebug(EVolumetricCloudDebugMode::TemporalStatus,
					nullptr, true, true, DebugPixels)
					&& DebugPixels.size() >= Center + 8u
					&& DecodeHalf(DebugPixels.data() + Center + 2u) > 0.8f;
				DebugPixels.clear();
				const size_t ShadowCenter = 15u * 64u + 32u;
				(*Results)[38] = ReadDebug(EVolumetricCloudDebugMode::ShadowVisibility,
					ComputeShadow.Visibility, false, false, DebugPixels)
					&& DebugPixels.size() >= Center + 8u
					&& ComputeShadowPixels.size() > ShadowCenter
					&& std::abs(DecodeHalf(DebugPixels.data() + Center)
						- static_cast<float>(std::to_integer<uint8>(
							ComputeShadowPixels[ShadowCenter])) / 255.0f)
						<= 2.0f / 255.0f;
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
				if (EdgeCloudTexture && EdgeDepthTexture)
				{
					CommandList.UpdateTexture2D(EdgeCloudTexture, 0, 0,
						FUpdateTextureRegion2D(0, 0, 0, 0, 32, 16), 32u * 8u,
						std::as_bytes(std::span{EdgeCloud}));
					CommandList.TransitionTextures(std::array{Durin::FRHITextureTransition{
						EdgeCloudTexture, {Durin::ERHITextureAspect::Color, 0, 1, 0, 1},
						Durin::ERHIAccess::TransferWrite, Durin::ERHIAccess::GraphicsShaderRead}});
					CommandList.UpdateTexture2D(EdgeDepthTexture, 0, 0,
						FUpdateTextureRegion2D(0, 0, 0, 0, 64, 32), 64u * 4u,
						std::as_bytes(std::span{EdgeDepth}));
					CommandList.TransitionTextures(std::array{Durin::FRHITextureTransition{
						EdgeDepthTexture, {Durin::ERHITextureAspect::Color, 0, 1, 0, 1},
						Durin::ERHIAccess::TransferWrite, Durin::ERHIAccess::GraphicsShaderRead}});
					FSceneView EdgeView = View;
					EdgeView.ViewRect.X = 0;
					EdgeView.ViewRect.Y = 0;
					EdgeView.ViewRect.Width = 64;
					EdgeView.ViewRect.Height = 32;
					FRHITexture* EdgeComposite = Clouds.Composite_RenderThread(
						CommandList, *CompositeTargets, SceneColor, EdgeCloudTexture,
						EdgeDepthTexture, EdgeView
					);
					Durin::FByteBuffer EdgePixels;
					(*Results)[21] = EdgeComposite
									 && GDynamicRHI->RHIReadTexture2D(
										 CommandList, EdgeComposite, 0, 0, EdgePixels
									 );
					const size_t Left = (15u * 64u + 31u) * 8u;
					const size_t Right = (15u * 64u + 32u) * 8u;
					(*Results)[22] = EdgePixels.size() >= Right + 8u
									 && DecodeHalf(EdgePixels.data() + Left) >= 0.99f
									 && std::abs(DecodeHalf(EdgePixels.data() + Right) - 0.25f)
											<= 2.0f / 1024.0f;
				}

				FSceneViewState TemporalState;
				const auto Metadata = BuildSceneViewTemporalMetadata(
					View, nullptr, 64, 32
				);
				const auto FirstContext = TemporalState.GetVolumetricCloudHistory().Begin(Metadata, 1, false);
				const auto FirstTemporal = Clouds.ReconstructTemporal_RenderThread(
					CommandList,
					{.CurrentCloud = Compute.Cloud,
					 .View = &View,
					 .TemporalContext = &FirstContext,
					 .ViewState = &TemporalState,
					 .QualityTier = FVolumetricCloudRenderer::EQualityTier::High,
					 .CloudHistoryKey = 91}
				);
				(*Results)[23] = FirstTemporal.bCandidatePublished
								 && !FirstTemporal.bHistoryAccepted;
				(*Results)[24] = TemporalState.GetVolumetricCloudHistory()
									 .CanReproject(
										 FVolumetricCloudSpatialRenderer::CalculatePolicyKey(
											 FVolumetricCloudRenderer::EQualityTier::High
										 ),
										 91, 64, 32
									 );

				const auto RecoveredContext = TemporalState.GetVolumetricCloudHistory().Begin(Metadata, 3, false);
				const auto RecoveredTemporal = Clouds.ReconstructTemporal_RenderThread(
					CommandList,
					{.CurrentCloud = Compute.Cloud,
					 .View = &View,
					 .TemporalContext = &RecoveredContext,
					 .ViewState = &TemporalState,
					 .QualityTier = FVolumetricCloudRenderer::EQualityTier::High,
					 .CloudHistoryKey = 91}
				);
				(*Results)[25] = RecoveredTemporal.bCandidatePublished
								 && RecoveredTemporal.bHistoryAccepted;

				FSceneView PolicyView = View;
				PolicyView.ViewLocation += FVector3{10.0, 0.0, 0.0};
				PolicyView.ViewMatrix = BuildViewMatrix(PolicyView.ViewLocation,
					Math::Normalize(FVector3{1.0, 0.0, 0.1}));
				PolicyView.ViewProjectionMatrix = PolicyView.ProjectionMatrix * PolicyView.ViewMatrix;
				const auto PolicyMetadata = BuildSceneViewTemporalMetadata(PolicyView, nullptr, 64, 32);
				const auto PolicyContext = TemporalState.GetVolumetricCloudHistory().Begin(PolicyMetadata, 4, false);
				const auto PolicyTemporal = Clouds.ReconstructTemporal_RenderThread(
					CommandList,
					{.CurrentCloud = Compute.Cloud,
					 .View = &PolicyView,
					 .TemporalContext = &PolicyContext,
					 .ViewState = &TemporalState,
					 .QualityTier = FVolumetricCloudRenderer::EQualityTier::Epic,
					 .CloudHistoryKey = 91}
				);
				// Simulate outer cleanup after a later pass failure.
				TemporalState.GetVolumetricCloudHistory().Abort();
				const auto AfterFailure = TemporalState.GetVolumetricCloudHistory().Begin(Metadata, 5, false);
				(*Results)[26] = PolicyTemporal.bCandidatePublished
								 && !PolicyTemporal.bHistoryAccepted
								 && AfterFailure.PreviousRenderFrame == 4
								 && AfterFailure.PreviousViewProjectionMatrix == PolicyMetadata.ViewProjectionMatrix
								 && TemporalState.GetVolumetricCloudHistory().CanReproject(
									 FVolumetricCloudSpatialRenderer::CalculatePolicyKey(
										 FVolumetricCloudRenderer::EQualityTier::Epic
									 ),
									 91, 64, 32
								 );
				TemporalState.GetVolumetricCloudHistory().Abort();
				TemporalState.Invalidate(
					ESceneViewDiscontinuity::DeviceInvalidation
				);
				(*Results)[27] = TemporalState.GetVolumetricCloudHistory()
									 .GetRetainedBytes()
								 == 0;
				const auto Disabled = Clouds.Render_RenderThread(
					CommandList, &*FragmentTargets, &*ComputeTargets,
					FVolumetricCloudRenderer::FRenderInput{}
				);
				(*Results)[12] = Disabled.Cloud == nullptr
								 && Disabled.Counters.Route
										== FVolumetricCloudRenderer::ERoute::Disabled;
				GDynamicRHI->RHIEndFrame_RenderThread(CommandList);

				auto Fragment4K = Tests::FRendererFeatureTargetFixture::
					CreateCloudFragment(3'840, 2'160);
				auto Compute4K = Tests::FRendererFeatureTargetFixture::
					CreateCloudCompute(3'840, 2'160);
				(*Results)[19] = Fragment4K && Fragment4K->Cloud
								 && Fragment4K->Cloud->GetSizeX() == 3'840
								 && Fragment4K->Cloud->GetSizeY() == 2'160;
				(*Results)[20] = Compute4K && Compute4K->Cloud
								 && Compute4K->SampledView && Compute4K->StorageView
								 && Compute4K->Cloud->GetSizeX() == 3'840
								 && Compute4K->Cloud->GetSizeY() == 2'160;
				Clouds.ReleaseResources_RenderThread();
				CloudShadows.ReleaseResources_RenderThread();
				(*Results)[33] = !Tests::FRendererFeatureTargetFixture::
					CreateCloudShadowFragment(0, 0);
				FullscreenGeometry.ReleaseResources_RenderThread();
			}
		);
		FlushRenderingCommands();
		for (size_t Index = 0; Index < Results->size(); ++Index)
		{
			EXPECT_TRUE((*Results)[Index]) << Index;
		}

		// Retain live PSO handles so both routes can be compared across publications.
		auto CheckReload = [&] {
			auto PreparePipelines = [&] {
				std::vector<std::shared_ptr<FPipelineState>> Pipelines;
				EnqueueRenderCommand("PrepareCloudPSOs", [&](FRHICommandListImmediate& Commands) {
					++GRenderFrameCounterRenderThread;
					GDynamicRHI->RHIBeginFrame_RenderThread(Commands);
					FSceneView View;
					View.ViewRect.Width = 64;
					View.ViewRect.Height = 32;
					FVolumetricCloudRenderer::FRenderInput Input;
					Input.bRequested = true;
					Input.View = &View;
					Input.Width = 64;
					Input.Height = 32;
					Input.QualityTier = FVolumetricCloudRenderer::EQualityTier::Reference;
					FRenderPipelinePreparationBatch Batch;
					FPSOPrecacheDataArray Initializers;
					Clouds.PrepareRoute_RenderThread(Commands, Input, true, false, &Initializers);
					Clouds.PrepareRoute_RenderThread(Commands, Input, false, true, &Initializers);
					if (Clouds.EnsureCompositeResources_RenderThread(Commands))
						Clouds.CollectCompositePSOInitializers(Initializers);
					EXPECT_EQ(Initializers.size(), 3u);
					EXPECT_EQ(Batch.GetPipelineCount(), 0u);
					for (const auto& Initializer : Initializers)
					{
						std::shared_ptr<FPipelineState> Pipeline;
						if (Initializer.GetType() == FPSOPrecacheData::EType::Graphics)
							Pipeline = PipelineStateCache::PrecacheGraphicsPipelineState(Initializer.GetGraphicsInitializer());
						else
							Pipeline = PipelineStateCache::PrecacheComputePipelineState(Initializer.GetComputeInitializer());
						EXPECT_TRUE(Pipeline);
						if (Pipeline) Batch.Add(Pipeline);
					}
					Batch.CollectRequests(Pipelines);
					GDynamicRHI->RHIEndFrame_RenderThread(Commands);
				});
				FlushRenderingCommands();
				for (const auto& Pipeline : Pipelines) EXPECT_EQ(Pipeline->Wait(), ERHIPipelineState::Ready);
				return Pipelines;
			};
			const auto Original = PreparePipelines();
			ASSERT_EQ(Original.size(), 3u); // Spatial fragment, spatial compute, and composite.
			EXPECT_EQ(PreparePipelines(), Original);

			const auto ShaderPath = Source / "VolumetricCloud.slang";
			std::ifstream Input(ShaderPath, std::ios::binary);
			ASSERT_TRUE(Input);
			std::string Code{std::istreambuf_iterator<char>(Input), {}};
			Input.close();
			const std::string OriginalColor = "return float4(radiance, transmittance);";
			const auto Color = Code.find(OriginalColor);
			ASSERT_NE(Color, std::string::npos);
			Code.replace(Color, OriginalColor.size(), "return float4(0.5 * radiance, transmittance);");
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
			EXPECT_NE(Updated[0], Original[0]);
			EXPECT_NE(Updated[1], Original[1]);
			EXPECT_EQ(Updated[2], Original[2]);
			Reload(Code + "\n#error intentional cloud reload failure\n");
			EXPECT_EQ(PreparePipelines(), Updated);
		};
		CheckReload();
		EnqueueRenderCommand("ReleaseCloudPSOs", [&](FRHICommandListImmediate&) {
			Clouds.ReleaseResources_RenderThread();
			FullscreenGeometry.ReleaseResources_RenderThread();
			GetGlobalShaderMap().Shutdown_RenderThread();
		});
		FlushRenderingCommands();
		ShutdownRenderingThread();
		FRHICommandListImmediate::Get().SwitchPipeline(ERHIPipeline::None);
		RHIExit();
		FModuleManager::Get().ShutdownModule("ShaderBuild");
	}
} // namespace Durin
