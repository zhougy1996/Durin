#pragma once

#include "RenderGraphAssertionTestSupport.h"

#include "CoreMinimal.h"
#include "DObject/Package.h"
#include "Materials/MaterialExpression.h"
#include "Materials/MaterialExpressionIO.h"
#include "Materials/MaterialExpressionConstant.h"
#include "Threading/TaskRuntime.h"

#include <gtest/gtest.h>

#include "Application/GenericApplication.h"
#include "ApplicationCoreGlobals.h"
#include "Asset/AssetCompilingManager.h"
#include "Actors/VolumetricCloudActor.h"
#include "Actors/DirectionalLightActor.h"
#include "Components/DirectionalLightComponent.h"
#include "Components/VolumetricCloudComponent.h"
#include "CoreGlobals.h"
#include "DObject/ObjectLifecycle.h"
#include "DynamicRHI.h"
#include "Engine/Engine.h"
#include "Engine/Level.h"
#include "Engine/World.h"
#include "EngineTestSupport.h"
#include "LightSceneTestSupport.h"
#include "HAL/PlatformLTS.h"
#include "Modules/ModuleManager.h"
#include "Modules/ModuleTestSupport.h"
#include "Materials/Material.h"
#include "Materials/MaterialProgramCompiler.h"
#include "Math/Operations.h"
#include "NativeTestSupport.h"
#include "GBufferReadbackTestSupport.h"
#include "PreDisplayReadbackTestSupport.h"
#include "QualificationViewPreparation.h"
#include "RDG/RDGParameterStruct.h"
#include "RHI.h"
#include "RHICommandList.h"
#include "RendererModule.h"
#include "RenderingThread.h"
#include "Rendering/StaticMeshSceneProxy.h"
#include "Rendering/InstancedStaticMeshSceneProxy.h"
#include "StaticMesh/StaticMeshResources.h"
#include "Renderers/SceneRenderPlan.h"
#include "Renderers/SceneRendererProfiling.h"
#include "Renderers/ViewRenderTelemetry.h"
#include "Renderers/RendererRDGAllocator.h"
#include "Resources/RendererResourceCoordinator.h"
#include "SceneViewProjection.h"
#include "Shader/IShaderBuildModule.h"
#include "Shader/ShaderCompilingManager.h"
#include "Shader/Shader.h"
#include "SceneTestAccess.h"
#include "Texture/VolumeTexture.h"
#include "Window/GenericWindow.h"
#include "Window/GenericWindowDefinition.h"

namespace Durin
{
	namespace
	{
		class FSceneCloudTestEngine final : public DEngine
		{
		public:
			FSceneCloudTestEngine()
				: DEngine(FObjectInitializer::Get())
			{
			}
			auto InstallScene(FScenePtr Scene) -> FScene*
			{
				MainScene = std::move(Scene);
				return static_cast<FScene*>(MainScene.get());
			}
			auto ResetScene() -> void { FSceneInterfaceTestAccess::ReleaseScene(MainScene); }
		};

		FViewRenderTelemetry GSceneCloudTelemetry;
		// Read after the offscreen submission and its synchronous readback have retired.
		std::array<FGPUTimingQueryRHIRef, 2> GLocalLightTimingQueries;
		uint64 GLocalLightFrameNanoseconds = 0;
		uint32 GSceneCloudTelemetryPublications = 0;
		std::filesystem::path GSceneCloudEvidenceRoot;

		auto CaptureSceneCloudTelemetry(const FViewRenderTelemetry& Telemetry) -> void
		{
			GSceneCloudTelemetry = Telemetry;
			++GSceneCloudTelemetryPublications;
		}


		FShaderRHIRef GCullingDepthShader;
		FComputePipelineStateRHIRef GCullingDepthPipeline;
        std::array<FShaderResourceBinding, 2> GCullingDepthBindings;
		BEGIN_RDG_PARAMETERS(FCloudHistoryObservationParameters)
		END_RDG_PARAMETERS();
		DEFINE_RDG_PARAMETERS(FCloudHistoryObservationParameters)

		BEGIN_RDG_PARAMETERS(FCullingDepthReadParameters)
			RDG_PARAMETER_FIELD(Depth, (TRDGTextureAccess<ERHIAccess::ComputeShaderRead>), MakeRDGTextureAccessMetadata)
		END_RDG_PARAMETERS();
		DEFINE_RDG_PARAMETERS(FCullingDepthReadParameters)
		auto CaptureCullingDepth(FRHICommandListImmediate& Commands, FRHITexture* Source, std::shared_ptr<FRHITextureReadback>& Readback) -> void
		{
			auto Copy = GDynamicRHI->RHICreateTexture(Commands,
				FRHITextureCreateDesc::Create2D("CullingDepth", Source->GetSizeX(), Source->GetSizeY(), EPixelFormat::RGBA8_UNORM)
				.SetFlags(ETextureCreateFlags::DestinationCopy | ETextureCreateFlags::CPUReadback));
			ASSERT_NE(Copy, nullptr);
			const FRHITextureSubresourceRange ColorRange{ERHITextureAspect::Color, 0, 1, 0, 1};
			Commands.TransitionTextures(std::array{FRHITextureTransition{Copy, ColorRange, ERHIAccess::Discard, ERHIAccess::TransferWrite}});
			const uint32 Bytes = Source->GetSizeX() * Source->GetSizeY() * sizeof(uint32);
			auto Buffer = GDynamicRHI->RHICreateBuffer(Commands, FRHIBufferCreateDesc::Create("CullingDepthBits", Bytes,
				sizeof(uint32), EBufferUsageFlags::StructuredBuffer | EBufferUsageFlags::UnorderedAccess | EBufferUsageFlags::SourceCopy));
			ASSERT_NE(Buffer, nullptr);
			Commands.TransitionBuffers(std::array{FRHIBufferTransition{Buffer, 0, Bytes, ERHIAccess::None, ERHIAccess::ComputeShaderReadWrite}});
			auto BufferView = GDynamicRHI->RHICreateBufferView(Buffer, {.Offset = 0, .Size = Bytes, .Type = ERHIBufferViewType::StructuredStorage});
			ASSERT_NE(BufferView, nullptr);
			Commands.SwitchPipeline(ERHIPipeline::Compute);
			Commands.SetComputePipelineState(*GCullingDepthPipeline);
			const std::array Parameters{FRHIShaderParameterResource{.Resource = Source, .SetIndex = GCullingDepthBindings[0].SetIndex, .BindingIndex = GCullingDepthBindings[0].BindingIndex, .Type = ERHIBindingType::Texture},
				FRHIShaderParameterResource{.Resource = BufferView.GetReference(), .SetIndex = GCullingDepthBindings[1].SetIndex, .BindingIndex = GCullingDepthBindings[1].BindingIndex, .Type = ERHIBindingType::StorageBuffer}};
			Commands.SetShaderParameters(GCullingDepthShader, Parameters);
			Commands.Dispatch((Source->GetSizeX() + 7) / 8, (Source->GetSizeY() + 7) / 8, 1);
			Commands.SwitchPipeline(ERHIPipeline::Graphics);
			Commands.TransitionBuffers(std::array{FRHIBufferTransition{Buffer, 0, Bytes, ERHIAccess::ComputeShaderReadWrite,
				ERHIAccess::TransferRead}});
			Commands.CopyBufferToTexture(Buffer, Copy, std::array{FRHIBufferTextureCopyRegion{
				.TextureExtent = {Source->GetSizeX(), Source->GetSizeY(), 1}}});
			Readback = Commands.EnqueueTextureReadback(Copy);
		}

		auto AddCullingReadbackPasses(FRDGBuilder& Graph, const FGBufferGraphOutput& Output,
			std::array<std::shared_ptr<FRHITextureReadback>, 5>& Readbacks) -> void
		{
			AddEnqueueCopyPass(Graph, RDG_EVENT_NAME("Test.ReadCullingAttachments"), Tests::GetGBufferReadbackSources(Output),
				[&Readbacks](FRHICommandListImmediate& Commands, const auto& Sources) {
					for (size_t I = 0; I < Sources.size(); ++I)
					{
						const auto [Source, Range] = Sources[I];
						auto Copy = GDynamicRHI->RHICreateTexture(Commands,
							FRHITextureCreateDesc::Create2D("CullingAttachment", Source->GetSizeX(), Source->GetSizeY(), Source->GetFormat())
							.SetFlags(ETextureCreateFlags::DestinationCopy | ETextureCreateFlags::CPUReadback));
						ASSERT_NE(Copy, nullptr);
						Commands.TransitionTextures(std::array{FRHITextureTransition{Copy, Range, ERHIAccess::Discard, ERHIAccess::TransferWrite}});
						Commands.CopyTexture(Source, Copy, std::array{FRHITextureCopyRegion{
							.SourceAspect = Range.Aspects, .DestinationAspect = Range.Aspects,
							.Extent = {Source->GetSizeX(), Source->GetSizeY(), 1}}});
						Readbacks[I] = Commands.EnqueueTextureReadback(Copy);
					}
				});
			auto Parameters = Graph.AllocParameters<FCullingDepthReadParameters>();
			Parameters->Depth = {Output.Depth, {ERHITextureAspect::Depth, 0, 1, 0, 1}};
			const auto Pass = Graph.AddPass(RDG_EVENT_NAME("Test.ReadCullingDepth"), ERDGPassType::Compute, Parameters,
				[&Readbacks](FRHICommandListImmediate& Commands, const FCullingDepthReadParameters& Reads) {
					CaptureCullingDepth(Commands, Reads.Depth.Texture->GetRHI(), Readbacks.back());
				});
			Graph.MarkPassRoot(Pass, "Culling depth readback");
		}

		auto BuildViewMatrix(const FVector3& Location, const FVector3& Forward)
			-> FMatrix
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

		auto MakeSceneCloudView(uint32 Width, uint32 Height) -> FSceneViewInitOptions
		{
			FSceneViewInitOptions View;
			View.ViewLocation = {0.0, 0.0, 2500.0};
			const FVector3 Forward =
				Math::Normalize(FVector3(1.0, 0.0, 0.1));
			View.ViewMatrix = BuildViewMatrix(View.ViewLocation, Forward);
			EXPECT_TRUE(SceneViewProjection::BuildPerspectiveProjection(
				60.0, static_cast<double>(Width) / Height, 0.1, 500000.0,
				ESceneDepthConvention::ReversedZ, View.ProjectionMatrix
			));
			View.UnconstrainedViewRect.Width = Width;
			View.UnconstrainedViewRect.Height = Height;
			View.DepthConvention = ESceneDepthConvention::ReversedZ;
			View.ClearColor = {0.05f, 0.08f, 0.12f, 1.0f};
			return View;
		}

		auto MakeVolumeAsset(std::string_view Name, uint8 Density)
			-> DVolumeTexture*
		{
			auto* Texture = NewObject<DVolumeTexture>(Durin::GetTransientPackage(), Name);
			FVolumeTextureSourceData Source{
				.Width = 1, .Height = 1, .Depth = 1, .Format = EVolumeTextureFormat::R8_UNORM
			};
			const std::array Voxels{static_cast<std::byte>(Density)};
			EXPECT_TRUE(Source.SetVoxelBytes(Voxels));
			auto Platform = std::make_unique<FVolumeTexturePlatformData>();
			Platform->PixelFormat = EPixelFormat::R8_UNORM;
			Platform->Mips.push_back({.Voxels = FSharedByteBuffer::Take(FByteBuffer{static_cast<std::byte>(Density)}),
				.Width = 1, .Height = 1, .Depth = 1, .RowPitch = 1, .DepthPitch = 1});
			auto PreparedTextureSource = Durin::PrepareVolumeTextureSource(Source);
			EXPECT_TRUE(PreparedTextureSource);
			if (!PreparedTextureSource) return nullptr;
			Texture->SetSource(std::move(*PreparedTextureSource));
			Texture->SetBuildSettings({});
			Texture->SetPlatformData(std::move(Platform));
			Texture->UpdateResource();
			return Texture;
		}

	} // namespace

	inline auto QualifySceneRenderRoutes(bool bPresentation, bool bGPUCullingQualification = false, bool bAliasingQualification = false,
		std::function<void(bool)> ObservePreparedDraw = {}) -> void
	{
		class FTestApplication final : public FGenericApplication
		{
		public:
			explicit FTestApplication(std::shared_ptr<FGenericWindow> InWindow)
				: Window(std::move(InWindow))
			{
			}

			auto FindWindowByNativeWindowHandle(void* NativeWindowHandle)
				-> std::shared_ptr<FGenericWindow> override
			{
				return Window != nullptr
							   && Window->GetOSNativeWindowHandle() == NativeWindowHandle ?
						   Window :
						   nullptr;
			}

			std::shared_ptr<FGenericWindow> Window;
		};

		if (!GIsGameThreadIdInitialized)
		{
			GGameThreadId = FPlatformLTS::GetCurrentThreadId();
			GIsGameThreadIdInitialized = true;
		}
		InitializeDObjectSystem();
		std::shared_ptr<FGenericWindow> Window;
		if (bPresentation)
		{
			InitializeApplicationCore();
			Window = MakePlatformWindow();
			auto Definition = std::make_shared<FGenericWindowDefinition>();
			Definition->XDesiredPositionOnScreen = 0.0f;
			Definition->YDesiredPositionOnScreen = 0.0f;
			Definition->WidthDesiredOnScreen = 96.0f;
			Definition->HeightDesiredOnScreen = 64.0f;
			Definition->Title = "Volumetric cloud scene qualification";
			Window->Initialize(Definition);
			ASSERT_NE(Window->GetOSNativeWindowHandle(), nullptr);
			GApp = std::make_shared<FTestApplication>(Window);
		}

		ASSERT_EQ(GDynamicRHI, nullptr);
		FModuleManager::Get().LoadModule("RenderCore");
		ASSERT_TRUE(InitializeGameThreadTaskExecutor());
		RHIInit(bPresentation ? FRHIInitializationContext::Presentation({
			.PlatformTarget = Window->GetPresentationTarget()}) : FRHIInitializationContext::Headless());
		ASSERT_NE(GDynamicRHI, nullptr);
		InitRenderingThread();
		FRendererModule Renderer;
		FModuleTestHarness RendererLifecycle("VolumetricCloudSceneVulkan");
		RendererLifecycle.Start(Renderer);
		FSceneCloudTestEngine Engine;
		FScene* Scene = Engine.InstallScene(Renderer.CreateScene());
		GEngine = &Engine;
		auto* World = NewObject<DWorld>(&Engine, "VolumetricCloudSceneWorld");
		EXPECT_NO_THROW(World->InitializeSubsystems());
		ASSERT_TRUE(World->SetRootLevel(
			NewObject<DLevel>(World, "VolumetricCloudSceneLevel")
		));
		Engine.SetWorld(World);
		auto* Sun = World->SpawnActor<ADirectionalLightActor>("SceneSun");
		ASSERT_NE(Sun, nullptr);
		auto* Actor = World->SpawnActor<AVolumetricCloudActor>("SceneCloud");
		DVolumetricCloudComponent* Component =
			Actor->GetVolumetricCloudComponent();
		DVolumeTexture* BaseAsset = MakeVolumeAsset("SceneCloudBase", 220);
		DVolumeTexture* DetailAsset = MakeVolumeAsset("SceneCloudDetail", 0);
		Component->SetBaseDensityTexture(BaseAsset);
		Component->SetDetailDensityTexture(DetailAsset);
		Component->RegisterComponent();
		FlushRenderingCommands();
		ASSERT_NE(BaseAsset->GetTextureReferenceRHI(), nullptr);
		ASSERT_NE(DetailAsset->GetTextureReferenceRHI(), nullptr);

		std::vector<FRDGCapture> GraphCaptures;
		GSceneCloudTelemetryPublications = 0;
		const char* Mode = std::getenv("DURIN_RHI_EXECUTION");
		const char* Backend = std::getenv("DURIN_RHI_BACKEND");
		GSceneCloudEvidenceRoot = Testing::CreateTestFixtureDirectory(
			std::string("SceneRenderRoutes-") + (Backend ? Backend : "default") + "-" + (Mode ? Mode : "default"));
		FRendererQualificationPolicy ExtraPolicy;
		FSceneViewRenderOptions ExtraOptions;
		bool bContactShadows = false;
		bool bObserveTelemetry = true;
		bool bOverrideDuringRecording = false;
		bool bEditorAssistance = false;
		bool bDisableFrustumCulling = false;
		FVector3 WorldShift{};
		uint32 OffscreenOrdinal = 0;
		FSceneViewStateId HistoryId;
		decltype(FSceneViewInitOptions::PostRenderBasePass) PostRenderBasePass;
		decltype(FSceneViewInitOptions::PreDisplay) PreDisplay;
		auto RenderSubmission = [&GraphCaptures, &Renderer, Scene, &PostRenderBasePass, &PreDisplay, &ExtraPolicy, &ExtraOptions, &bContactShadows, &OffscreenOrdinal, &bDisableFrustumCulling, &WorldShift, &bObserveTelemetry, &bOverrideDuringRecording, &bEditorAssistance, &HistoryId, ObservePreparedDraw](
								   FSceneViewStatistics* OutStatistics, bool bCaptureGraph, FInstanceCullingCapture* OutCulling, bool bForceFragment, bool bAmbientOcclusion = true,
			EGroundTruthAmbientOcclusionQuality AOQuality = EGroundTruthAmbientOcclusionQuality::HalfResolution,
			ERenderMode RenderMode = ERenderMode::Lit,
			ESceneRasterFailure Failure = ESceneRasterFailure::None,
			uint32 Width = 96, uint32 Height = 64, ERasterMode RasterMode = ERasterMode::Solid,
			FRenderResourcePreparation Preparation = FRenderResourcePreparation::Create()
							   ) {
			const bool bDetailed = bObserveTelemetry && !OutStatistics;
			if (bDetailed) SetViewRenderTelemetrySink(CaptureSceneCloudTelemetry);
			const uint32 PublicationsBefore = GSceneCloudTelemetryPublications;
			auto Pixels = std::make_shared<Durin::FByteBuffer>();
			auto Result = std::make_shared<ERenderViewResult>(
				ERenderViewResult::RendererResourcesUnavailable
			);
			const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
			do
			{
			EnqueueRenderCommand("SceneCloudRender",
				[&GraphCaptures, OutStatistics, bCaptureGraph, OutCulling, &Renderer, Scene, Pixels, Result, bForceFragment, bAmbientOcclusion, AOQuality, RenderMode, RasterMode,
					Failure, Width, Height, Policy = ExtraPolicy, Options = ExtraOptions, PostRenderBasePass, PreDisplay, bContactShadows, bDisableFrustumCulling, WorldShift, HistoryId, bEditorAssistance, bOverrideDuringRecording, ObservePreparedDraw, Preparation](
					FRHICommandListImmediate& CommandList
				) {
					FTextureRHIRef Output = GDynamicRHI->RHICreateTexture(
						CommandList, FRHITextureCreateDesc::Create2D(
										 "SceneCloudOffscreen", Width, Height,
										 EPixelFormat::SRGBA8_UNORM
									 )
										 .SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource | ETextureCreateFlags::CPUReadback)
					);
					if (!Output) return;
					CommandList.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
					++GRenderFrameCounterRenderThread;
					CommandList.GetExecutor().SubmitBeginFrame();
					FSceneViewInitOptions View = MakeSceneCloudView(Width, Height);
					View.PostRenderBasePass = PostRenderBasePass;
					View.PreDisplay = PreDisplay;
					View.ViewState = HistoryId;
					if (bEditorAssistance) View.OverlayPrimitives.push_back({EViewOverlayShape::Arrow});
					View.ViewLocation += WorldShift;
					View.ViewMatrix = BuildViewMatrix(View.ViewLocation, Math::Normalize(FVector3{1, 0, 0.1}));
					if (bDisableFrustumCulling) View.Settings.Mode.VisibilityMode = EViewVisibilityMode::FrustumCullingDisabled;
					View.Settings.Mode.RenderMode = RenderMode;
					View.Settings.Mode.RasterMode = RasterMode;
					View.Settings.AmbientOcclusion.bEnabled = bAmbientOcclusion;
					View.Settings.AmbientOcclusion.Quality = AOQuality;
					View.Settings.DirectionalShadow.bEnableContactShadows = bContactShadows;
					auto SelectedPolicy = Policy;
					SelectedPolicy.bForceFragmentVolumetricCloud = bForceFragment;
					SelectedPolicy.RasterFailure = Failure;
					FScopedRendererQualificationPolicy Qualification(SelectedPolicy);
					const bool bDeliberatelyPending = Policy.PendingFeature != EScenePreparationPending::None || Policy.PendingPrimitive.has_value() || (Policy.PendingShadowPrimitive.has_value() && RenderMode == ERenderMode::Lit);
					const bool Prepare = Failure == ESceneRasterFailure::None || Failure == ESceneRasterFailure::GBuffer;
					Renderer.BeginFrame_RenderThread(CommandList);
					if (Prepare)
					{
						const auto DrawsBefore = CommandList.GetNumRecordedDrawCommands();
						auto* StateBefore = HistoryId.IsValid() ? FSceneInterfaceTestAccess::FindViewState_RenderThread(*Scene, HistoryId) : nullptr;
						EXPECT_EQ(StateBefore != nullptr, HistoryId.IsValid());
						const auto SequenceBefore = StateBefore ? StateBefore->GetVolumetricCloudHistory().GetSuccessfulSequence() : 0;
						Renderer.PrepareViewFamilyResources(CommandList, Durin::FSceneViewFamily(Scene, View, Options), Output, Preparation);
						EXPECT_EQ(CommandList.GetNumRecordedDrawCommands(), DrawsBefore);
						if (StateBefore)
						{
							const auto& History = StateBefore->GetVolumetricCloudHistory();
							EXPECT_FALSE(History.IsSubmissionActive());
							EXPECT_EQ(History.GetSuccessfulSequence(), SequenceBefore);
						}
						const auto State = Preparation.GetProgress().State;
						if (bDeliberatelyPending) EXPECT_EQ(State, ERenderResourcePreparationState::Pending);
						if (State != ERenderResourcePreparationState::Ready && !bDeliberatelyPending)
						{
							*Result = State == ERenderResourcePreparationState::Pending ? ERenderViewResult::RendererResourcesPending
								: ERenderViewResult::RendererResourcesUnavailable;
							CommandList.GetExecutor().SubmitEndFrame();
							return;
						}
						if (!bDeliberatelyPending && ObservePreparedDraw) ObservePreparedDraw(true);
					}
					std::optional<FScopedRendererQualificationPolicy> RecordingOverride;
					if (bOverrideDuringRecording)
					{
						View.PreDisplay = [&RecordingOverride, PreDisplay](FRDGBuilder& Graph, const FPreDisplayInputs& Inputs) {
							auto Policy = GetRendererQualificationPolicy();
							EXPECT_EQ(Policy.GPUCullingFailure, EGPUCullingFailure::None);
							Policy.GPUCullingFailure = EGPUCullingFailure::CommandAdmission;
							RecordingOverride.emplace(Policy);
							return PreDisplay ? PreDisplay(Graph, Inputs) : FRDGPassHandle{};
						};
					}
					std::chrono::steady_clock::time_point FrameStart;
					if (Policy.bMeasureLocalLights)
					{
						GLocalLightTimingQueries = {};
						CommandList.BlockUntilGPUIdle();
						FrameStart = std::chrono::steady_clock::now();
					}
					FSceneViewFamily Family(Scene, View, Options);
					Family.bCaptureGraph = bCaptureGraph || OutCulling;
					if (OutStatistics) Family.StatisticsScope = EViewStatisticsScope::PrimaryView;
					const auto Outcome = Renderer.RenderViewFamily_RenderThread(CommandList, Family, Output);
					*Result = Outcome.Result;
					if (OutStatistics && Outcome.Result == ERenderViewResult::Success)
					{
						ASSERT_EQ(Outcome.PerViewStatistics.size(), 1u);
						*OutStatistics = Outcome.PerViewStatistics.front();
					}
					if (OutCulling) *OutCulling = Outcome.InstanceCulling;
					if (bCaptureGraph)
					{
						ASSERT_TRUE(Outcome.GraphCapture);
						GraphCaptures.push_back(*Outcome.GraphCapture);
					}
					if (bOverrideDuringRecording)
					{
						EXPECT_TRUE(RecordingOverride.has_value());
						EXPECT_EQ(GetRendererQualificationPolicy().GPUCullingFailure, EGPUCullingFailure::CommandAdmission);
						RecordingOverride.reset();
					}
					if (Prepare && !bDeliberatelyPending && ObservePreparedDraw) ObservePreparedDraw(false);
					CommandList.GetExecutor().SubmitEndFrame();
					CommandList.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
					if (Policy.bMeasureLocalLights)
					{
						CommandList.BlockUntilGPUIdle();
						GLocalLightFrameNanoseconds = std::chrono::duration_cast<std::chrono::nanoseconds>(
							std::chrono::steady_clock::now() - FrameStart).count();
					}
					if (*Result == ERenderViewResult::Success)
					{
						GDynamicRHI->RHIReadTexture2D(CommandList, Output, 0, 0, *Pixels);
						CommandList.PollTextureReadbacks();
						CommandList.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
					}
				}
			);
			FlushRenderingCommands();
				if (*Result != ERenderViewResult::RendererResourcesPending) break;
				std::this_thread::sleep_for(std::chrono::milliseconds(1));
			} while (std::chrono::steady_clock::now() < Deadline);
			if (bDetailed) SetViewRenderTelemetrySink(nullptr);
			const auto Expected = ExtraPolicy.bFailLocalLightAllocation ? ERenderViewResult::RendererResourcesUnavailable : Failure == ESceneRasterFailure::HybridBootstrap || Failure == ESceneRasterFailure::Forward ? ERenderViewResult::RequiredEnvironmentUnavailable : Failure != ESceneRasterFailure::None ? ERenderViewResult::RendererResourcesUnavailable :
																																																						  ERenderViewResult::Success;
			EXPECT_EQ(*Result, Expected);
			++OffscreenOrdinal;
			std::cout << "RDG_SCENE_CASE index=" << OffscreenOrdinal
				<< ",mode=" << static_cast<uint32>(RenderMode) << ",ao=" << bAmbientOcclusion
				<< ",ao_quality=" << static_cast<uint32>(AOQuality) << ",fragment=" << bForceFragment
				<< ",diagnostic_gbuffer=" << ExtraPolicy.bEnableGBuffer
				<< ",gbuffer_debug=" << static_cast<uint32>(ExtraOptions.GBufferDebugMode)
				<< ",isolated_deferred=" << ExtraPolicy.bEnableDeferredDirectional
				<< ",contact=" << bContactShadows << ",failure=" << static_cast<uint32>(Failure)
				<< ",width=" << Width << ",height=" << Height << ",bytes=" << Pixels->size() << '\n';
			if (Expected == ERenderViewResult::Success)
			{
				EXPECT_EQ(GSceneCloudTelemetryPublications, PublicationsBefore + (bDetailed ? 1 : 0));
				EXPECT_EQ(Pixels->size(), static_cast<size_t>(Width) * Height * 4);
				if (ExtraPolicy.bMeasureLocalLights) return Pixels;
				std::ofstream Output(GSceneCloudEvidenceRoot /
					("pixels-" + std::to_string(OffscreenOrdinal) + ".rgba"), std::ios::binary);
				Output.write(reinterpret_cast<const char*>(Pixels->data()), Pixels->size());
				EXPECT_TRUE(Output.good());
			}
			else
			{
				EXPECT_TRUE(Pixels->empty());
				EXPECT_EQ(GSceneCloudTelemetryPublications, PublicationsBefore);
			}
			return Pixels;
		};
		const auto RenderFrame = std::bind_front(RenderSubmission, nullptr);
		const auto RenderOffscreen = std::bind_front(RenderFrame, false, nullptr);
		const auto CaptureOffscreen = std::bind_front(RenderFrame, true, nullptr);

		Component->SetEnabled(false);
		FSceneViewStatistics ViewStatistics;
		const auto CaptureStatistics = std::bind_front(RenderSubmission, &ViewStatistics, true, nullptr);
		const auto Disabled = CaptureStatistics(false);
		EXPECT_EQ(ViewStatistics.VolumetricCloud.Route, EVolumetricCloudExecutionRoute::None);
		Component->SetEnabled(true);
		Component->SetBaseDensityTexture(nullptr);
		const auto InvalidRequiredInput = CaptureStatistics(false);
		EXPECT_EQ(ViewStatistics.VolumetricCloud.Route, EVolumetricCloudExecutionRoute::None);
		EXPECT_FALSE(ViewStatistics.VolumetricCloud.bEnabled);
		EXPECT_EQ(*InvalidRequiredInput, *Disabled);
		Component->SetBaseDensityTexture(BaseAsset);
		const auto Compute = CaptureOffscreen(false);
		Tests::ExpectPassRoute(GraphCaptures.back(), "Scene.VolumetricCloudSpatial", ERDGPassType::Compute);
		EXPECT_EQ(GSceneCloudTelemetry.VolumetricCloud.VolumetricCloudDispatches, 1u);
		EXPECT_EQ(GSceneCloudTelemetry.VolumetricCloud.VolumetricCloudCompositeDraws, 1u);
		Tests::ExpectPassRoute(GraphCaptures.back(), "Scene.VolumetricCloudShadow", ERDGPassType::Compute);
		EXPECT_EQ(GSceneCloudTelemetry.VolumetricCloud.VolumetricCloudShadowDispatches, 1u);
		EXPECT_GT(GSceneCloudTelemetry.VolumetricCloud.VolumetricCloudShadowSamples, 0u);
		// Missing optional weather still imports the normalized white fallback.
		ASSERT_EQ(Component->GetWeatherTexture(), nullptr);
		const auto Weather = std::ranges::find_if(GraphCaptures.back().Resources,
			[](const auto& Resource) { return Resource.Name == "Scene.VolumetricCloud.Weather"; });
		ASSERT_NE(Weather, GraphCaptures.back().Resources.end());
		EXPECT_TRUE(Weather->bExternal);
		const auto Fragment = CaptureOffscreen(true);
		Tests::ExpectPassRoute(GraphCaptures.back(), "Scene.VolumetricCloudSpatial", ERDGPassType::Graphics);
		EXPECT_EQ(GSceneCloudTelemetry.VolumetricCloud.VolumetricCloudDraws, 1u);
		EXPECT_EQ(GSceneCloudTelemetry.VolumetricCloud.VolumetricCloudCompositeDraws, 1u);
		Tests::ExpectPassRoute(GraphCaptures.back(), "Scene.VolumetricCloudShadow", ERDGPassType::Graphics);
		EXPECT_EQ(GSceneCloudTelemetry.VolumetricCloud.VolumetricCloudShadowDraws, 1u);
		ASSERT_EQ(Compute->size(), Fragment->size());
		ASSERT_EQ(Disabled->size(), Compute->size());
		bool bDiffersFromDisabled = false;
		for (size_t Index = 0; Index < Compute->size(); ++Index)
		{
			EXPECT_LE(std::abs(static_cast<int>((*Compute)[Index]) - static_cast<int>((*Fragment)[Index])), 1) << Index;
			bDiffersFromDisabled |= (*Compute)[Index] != (*Disabled)[Index];
		}
		EXPECT_TRUE(bDiffersFromDisabled);

		TRefCountPtr<FRHIViewport> Viewport;
		if (bPresentation)
		{
			Viewport = GDynamicRHI->RHICreateViewport({.PresentationTarget = {.PlatformTarget = Window->GetPresentationTarget()}, .SizeX = 96, .SizeY = 64, .PreferredPixelFormat = EPixelFormat::SRGBA8_UNORM, .PresentationPolicy = EViewportPresentationPolicy::FramePaced});
			ASSERT_NE(Viewport, nullptr);
			auto RenderPresent = [&GraphCaptures, &Renderer, &Viewport, Scene](bool bForceFragment) {
				auto Result = std::make_shared<ERenderViewResult>(
					ERenderViewResult::RendererResourcesUnavailable
				);
				const auto Preparation = FRenderResourcePreparation::Create();
				const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
				do
				{
				EnqueueRenderCommand("SceneCloudRender",
					[&GraphCaptures, &Renderer, Scene, Viewport, Result, bForceFragment, Preparation](
						FRHICommandListImmediate& CommandList
					) {
						++GRenderFrameCounterRenderThread;
						CommandList.GetExecutor().SubmitBeginFrame();
						CommandList.BeginDrawingViewport(Viewport, nullptr);
						FTextureRHIRef BackBuffer =
							GDynamicRHI->RHIGetViewportBackBuffer(Viewport);
						if (BackBuffer)
						{
							FSceneViewInitOptions View = MakeSceneCloudView(BackBuffer->GetSizeX(), BackBuffer->GetSizeY());
							FScopedRendererQualificationPolicy Qualification({
								.bForceFragmentVolumetricCloud = bForceFragment});
							Renderer.BeginFrame_RenderThread(CommandList);
							FSceneViewFamily Family(Scene, View, {}, true);
							Renderer.PrepareViewFamilyResources(CommandList, Family, BackBuffer, Preparation);
							const auto State = Preparation.GetProgress().State;
							if (State == ERenderResourcePreparationState::Ready)
							{
								Family.bCaptureGraph = true;
								const auto Outcome = Renderer.RenderViewFamily_RenderThread(CommandList, Family, BackBuffer);
								*Result = Outcome.Result;
								ASSERT_TRUE(Outcome.GraphCapture);
								GraphCaptures.push_back(*Outcome.GraphCapture);
							}
							else
								*Result = State == ERenderResourcePreparationState::Pending ? ERenderViewResult::RendererResourcesPending
									: ERenderViewResult::RendererResourcesUnavailable;
						}
						if (*Result != ERenderViewResult::Success && BackBuffer)
							CommandList.TransitionTextures(std::array{FRHITextureTransition::Whole(
								BackBuffer, ERHIAccess::Discard, ERHIAccess::Present
							)});
						// Preparation can span frames. Present each acquired image even while
						// drawing is Pending, otherwise the test exhausts swapchain acquisition.
						CommandList.EndDrawingViewport(Viewport, true, false);
						CommandList.GetExecutor().SubmitEndFrame();
					}
				);
				FlushRenderingCommands();
					if (*Result != ERenderViewResult::RendererResourcesPending) break;
					std::this_thread::sleep_for(std::chrono::milliseconds(1));
				} while (std::chrono::steady_clock::now() < Deadline);
				return *Result;
			};

			EXPECT_EQ(RenderPresent(false), ERenderViewResult::Success);
			Tests::ExpectPassRoute(GraphCaptures.back(), "Scene.VolumetricCloudSpatial", ERDGPassType::Compute);
			Window->ReshapeWindow(0, 0, 128, 72);
			GDynamicRHI->RHIResizeViewport(Viewport, 128, 72, false);
			FlushRenderingCommands();
			EXPECT_EQ(RenderPresent(true), ERenderViewResult::Success);
			Tests::ExpectPassRoute(GraphCaptures.back(), "Scene.VolumetricCloudSpatial", ERDGPassType::Graphics);
		}
		else
		{
			CaptureOffscreen(false);
			CaptureOffscreen(true, true, EGroundTruthAmbientOcclusionQuality::HalfResolution,
				ERenderMode::Lit, ESceneRasterFailure::None, 128, 72);
		}
		ASSERT_EQ(GraphCaptures.size(), 6u);
		const auto CheckDeferredTextureSlot = [](const auto& Capture, std::string_view Binding, uint32 ResourceId,
			FRHITextureSubresourceRange Range = {ERHITextureAspect::Color, 0, 1, 0, 1}) {
			const auto Lighting = std::ranges::find(Capture.Passes, "Scene.ProductionDeferred", &FRDGPassCapture::Name);
			ASSERT_NE(Lighting, Capture.Passes.end());
			EXPECT_EQ(std::ranges::count_if(Capture.Parameters, [&](const auto& Parameter) {
				return Parameter.PassDeclarationIndex == Lighting->DeclarationIndex && Parameter.ShaderBindingName == Binding
					&& Parameter.Kind == ERDGParameterMemberKind::TextureSRV && Parameter.bPresent
					&& Parameter.ResourceId == ResourceId && Parameter.TextureRange == Range
					&& Parameter.Use == ERDGUse::Read && Parameter.Access == ERHIAccess::GraphicsShaderRead;
			}), 1) << Binding;
		};
		const auto CheckAORead = [](const auto& Capture, const char* TextureName, const char* WriterName) {
			const auto Texture = std::ranges::find(Capture.Resources, TextureName, &FRDGResourceCapture::Name);
			const auto Writer = std::ranges::find(Capture.Passes, WriterName, &FRDGPassCapture::Name);
			const auto Lighting = std::ranges::find(Capture.Passes, "Scene.ProductionDeferred", &FRDGPassCapture::Name);
			ASSERT_NE(Texture, Capture.Resources.end());
			ASSERT_NE(Writer, Capture.Passes.end());
			for (const auto& Pass : Capture.Passes)
				if (Pass.Name.starts_with("Scene.AmbientOcclusion."))
					EXPECT_EQ(Pass.bRaster, !Pass.Name.starts_with("Scene.AmbientOcclusion.Capture")) << Pass.Name;
			ASSERT_NE(Lighting, Capture.Passes.end());
			const auto Slot = std::ranges::find_if(Capture.Parameters, [&](const auto& Parameter) {
				return Parameter.PassDeclarationIndex == Lighting->DeclarationIndex
					&& Parameter.ShaderBindingName == "GroundTruthAmbientOcclusionResolved";
			});
			ASSERT_NE(Slot, Capture.Parameters.end());
			EXPECT_EQ(Slot->Kind, ERDGParameterMemberKind::TextureSRV);
			EXPECT_EQ(Slot->ResourceId, Texture->ResourceId);
			EXPECT_EQ(Slot->TextureRange, (FRHITextureSubresourceRange{ERHITextureAspect::Color, 0, 1, 0, 1}));
			const auto Write = std::ranges::find_if(Capture.Parameters, [&](const auto& Use) {
				return Use.ResourceId == Texture->ResourceId && Use.PassDeclarationIndex == Writer->DeclarationIndex
					&& Use.Use == ERDGUse::Write && Use.Access == ERHIAccess::ColorAttachmentReadWrite && Use.bStore;
			});
			ASSERT_NE(Write, Capture.Parameters.end());
			EXPECT_TRUE(std::ranges::any_of(Capture.Parameters, [&](const auto& Use) {
				return Use.ResourceId == Texture->ResourceId && Use.PassDeclarationIndex == Lighting->DeclarationIndex
					&& Use.Use == ERDGUse::Read && Use.Access == ERHIAccess::GraphicsShaderRead;
			}));
			EXPECT_FALSE(std::ranges::any_of(Capture.Resources, [](const auto& Resource) {
				return Resource.Name.starts_with("Scene.AmbientOcclusion") && Resource.Kind != ERDGResourceKind::Texture;
			}));
		};
		const auto CheckCloudRasterOutput = [](const auto& Capture, const char* PassName, const char* TargetName) {
			const auto Pass = std::ranges::find(Capture.Passes, PassName, &FRDGPassCapture::Name);
			const auto Target = std::ranges::find(Capture.Resources, TargetName, &FRDGResourceCapture::Name);
			ASSERT_NE(Pass, Capture.Passes.end());
			ASSERT_NE(Target, Capture.Resources.end());
			EXPECT_TRUE(Pass->bRaster);
			EXPECT_EQ(std::ranges::count_if(Capture.Parameters, [&](const auto& Parameter) {
				return Parameter.PassDeclarationIndex == Pass->DeclarationIndex && Parameter.bPresent
					&& Parameter.ResourceId == Target->ResourceId && Parameter.Kind == ERDGParameterMemberKind::ColorAttachmentBinding
					&& Parameter.LoadAction == ERHIRenderTargetLoadAction::Clear && Parameter.StoreAction == ERHIRenderTargetStoreAction::Store;
			}), 1) << TargetName;
			EXPECT_TRUE(std::ranges::any_of(Capture.Transitions, [&](const auto& Transition) {
				return Transition.ResourceId == Target->ResourceId
					&& Transition.Before == ERHIAccess::ColorAttachmentReadWrite && Transition.After == ERHIAccess::GraphicsShaderRead;
			})) << TargetName;
		};
		// Half-resolution GTAO schedules selector, raw, both filters and resolve.
		// Cloud-enabled captures add a submission batch for the cloud work.
		const std::array<uint32, 6> ExpectedPasses{14, 14, 17, 17, 17, 17};
		const std::array<uint32, 6> ExpectedDependencies{31, 31, 38, 38, 38, 38};
		const std::array<uint32, 6> ExpectedTextureTransitions{34, 34, 46, 40, 46, 40};
		const std::array<uint32, 6> MaximumBatches{4, 4, 5, 5, 5, 5};
		for (size_t Index = 0; Index < GraphCaptures.size(); ++Index)
		{
			const auto& Statistics = GraphCaptures[Index].Statistics;
			const auto& Capture = GraphCaptures[Index];
			const auto Display = std::ranges::find(Capture.Passes, "Scene.PostProcess", &FRDGPassCapture::Name);
			ASSERT_NE(Display, Capture.Passes.end());
			EXPECT_TRUE(Display->bRaster);
			CheckAORead(Capture, "Scene.AmbientOcclusion.Resolved", "Scene.AmbientOcclusion.Resolve");
			EXPECT_FALSE(std::ranges::any_of(Capture.Resources, [](const auto& Resource) {
				return Resource.Name == "Scene.ProductionDeferredParameters" || Resource.Name == "Scene.Base.BootstrapValue";
			}));
			EXPECT_FALSE(std::ranges::any_of(Capture.Passes, [](const auto& Pass) {
				return Pass.Name == "Scene.DeferredDirectionalLighting";
			}));
			EXPECT_EQ(std::ranges::find(Capture.Passes, "Scene.RetainedForward", &FRDGPassCapture::Name), Capture.Passes.end());
			for (const auto Name : {"Scene.HybridBootstrap", "Scene.ProductionDeferred", "Scene.Color"})
			{
				const auto Pass = std::ranges::find(Capture.Passes, Name, &FRDGPassCapture::Name);
				ASSERT_NE(Pass, Capture.Passes.end()) << Name;
				for (const auto& Parameter : Capture.Parameters)
					if (Parameter.PassDeclarationIndex == Pass->DeclarationIndex)
						EXPECT_FALSE(Parameter.bPassManagedTransition) << Name << ':' << Parameter.FieldPath;
			}
			EXPECT_EQ(std::ranges::find(Capture.Resources, "Scene.GBufferValue", &FRDGResourceCapture::Name), Capture.Resources.end());
			EXPECT_EQ(std::ranges::find(Capture.Resources,"Scene.GBuffer.Emissive",&FRDGResourceCapture::Name),Capture.Resources.end());
            const auto Lighting = std::ranges::find(Capture.Passes, "Scene.ProductionDeferred", &FRDGPassCapture::Name);
			const auto Bootstrap = std::ranges::find(Capture.Passes, "Scene.HybridBootstrap", &FRDGPassCapture::Name);
			EXPECT_TRUE(std::ranges::any_of(Capture.Dependencies, [&](const auto& Edge) {
				return Edge.BeforePass == Bootstrap->DeclarationIndex && Edge.AfterPass == Lighting->DeclarationIndex
					&& Edge.ResourceName.has_value();
			}));
            const auto Color = std::ranges::find(Capture.Resources,"Scene.Color",&FRDGResourceCapture::Name);
            ASSERT_NE(Color,Capture.Resources.end());
            EXPECT_FALSE(std::ranges::any_of(Capture.Parameters,[&](const auto& U) { return U.PassDeclarationIndex==Lighting->DeclarationIndex && U.ResourceId==Color->ResourceId && U.Access==ERHIAccess::GraphicsShaderRead; }));
			for (const auto Name : {"Scene.GBuffer.Material", "Scene.GBuffer.Normals", "Scene.GBuffer.Surface", "Scene.Depth"})
			{
				const auto Resource = std::ranges::find(Capture.Resources, Name, &FRDGResourceCapture::Name);
				ASSERT_NE(Resource, Capture.Resources.end());
				EXPECT_TRUE(std::ranges::any_of(Capture.Parameters, [&](const auto& Use) {
					return Use.PassDeclarationIndex == Lighting->DeclarationIndex && Use.ResourceId == Resource->ResourceId
						&& Use.Use == ERDGUse::Read && Use.Access == ERHIAccess::GraphicsShaderRead;
				})) << Name;
				const auto AttachmentAccess = Resource->Name == "Scene.Depth" ? ERHIAccess::DepthStencilReadWrite : ERHIAccess::ColorAttachmentReadWrite;
				EXPECT_TRUE(std::ranges::any_of(Capture.Transitions, [&](const auto& Transition) {
					return Transition.ResourceId == Resource->ResourceId
						&& Transition.Before == AttachmentAccess && EnumHasAllFlags(Transition.After, ERHIAccess::GraphicsShaderRead);
				})) << Name;
			}
			const auto Shadow = std::ranges::find(Capture.Resources, "Scene.DirectionalShadow", &FRDGResourceCapture::Name);
			ASSERT_NE(Shadow, Capture.Resources.end());
			for (uint16 Layer = 0; Layer < 3; ++Layer)
			{
				EXPECT_EQ(std::ranges::count_if(Capture.Transitions, [&](const auto& Transition) {
					return Transition.ResourceId == Shadow->ResourceId
						&& Transition.bDiscardContents && !Transition.bFinal
						&& Transition.TextureRange.FirstArrayLayer == Layer
						&& Transition.TextureRange.NumArrayLayers == 1;
				}), 1) << "shadow layer=" << Layer << " capture=" << Index;
				EXPECT_EQ(std::ranges::count_if(Capture.Transitions, [&](const auto& Transition) {
					return Transition.ResourceId == Shadow->ResourceId
						&& Transition.Before == ERHIAccess::DepthStencilReadWrite && Transition.After == ERHIAccess::GraphicsShaderRead
						&& Transition.TextureRange.FirstArrayLayer == Layer && Transition.TextureRange.NumArrayLayers == 1;
				}), 1) << "shadow read layer=" << Layer << " capture=" << Index;
			}
			// Frame-local backing has no external final-state consumer.
			for (const auto& Transition : Capture.Transitions)
				if (Transition.bFinal)
				{
					const auto Resource = std::ranges::find_if(Capture.Resources,
						[&](const auto& Item) { return Item.ResourceId == Transition.ResourceId; });
					ASSERT_NE(Resource, Capture.Resources.end());
					EXPECT_TRUE(Resource->bExternal) << Resource->Name;
				}

			// The feature boundary publishes complete GBuffer and half-resolution AO sets.
			for (const auto Name : {"Scene.GBuffer.Material", "Scene.GBuffer.Normals",
				"Scene.GBuffer.Surface", "Scene.AmbientOcclusion.Raw",
				"Scene.AmbientOcclusion.Scratch", "Scene.AmbientOcclusion.Selector",
				"Scene.AmbientOcclusion.Resolved"})
				EXPECT_EQ(std::ranges::count_if(Capture.Resources, [&](const auto& Resource) {
					return Resource.Name == Name && Resource.Preparation != "culled";
				}), 1) << Name << " capture=" << Index;
			EXPECT_FALSE(std::ranges::any_of(Capture.Passes, [](const auto& Pass) {
				return Pass.Name == "Scene.ContactShadowVisibility";
			}));
			EXPECT_EQ(std::ranges::any_of(Capture.Passes, [](const auto& Pass) {
				return Pass.Name == "Scene.VolumetricCloudShadow";
			}), Index >= 2);
			EXPECT_FALSE(std::ranges::any_of(Capture.Resources, [](const auto& Resource) {
				return Resource.Name == "Scene.ContactShadowVisibilityValue";
			}));
			EXPECT_FALSE(std::ranges::any_of(Capture.Resources, [](const auto& Resource) {
				return Resource.Name == "Scene.CloudShadowValue" || Resource.Name == "Scene.DirectionalShadowValue";
			}));
			const auto IsShadowVisibility = [](const auto& Resource) {
				return Resource.Name.starts_with("Scene.VolumetricCloudShadow.");
			};
			EXPECT_EQ(std::ranges::count_if(Capture.Resources, IsShadowVisibility), Index >= 2 ? 1 : 0);
			const auto Cube = std::ranges::find(Capture.Resources, "Scene.Environment.Irradiance", &FRDGResourceCapture::Name);
			const auto Lut = std::ranges::find(Capture.Resources, "Scene.Environment.BrdfLut", &FRDGResourceCapture::Name);
			ASSERT_NE(Cube, Capture.Resources.end());
			ASSERT_NE(Lut, Capture.Resources.end());
			for (const auto Binding : {"EnvironmentIrradiance", "EnvironmentPrefiltered"})
				CheckDeferredTextureSlot(Capture, Binding, Cube->ResourceId, {ERHITextureAspect::Color, 0, 1, 0, 6});
			CheckDeferredTextureSlot(Capture, "EnvironmentBrdfLut", Lut->ResourceId);
			// The default white can already be imported as the optional cloud weather texture.
			const auto White = std::ranges::find_if(Capture.Resources, [](const auto& Resource) {
				return Resource.Name == "Scene.Default.White" || Resource.Name == "Scene.VolumetricCloud.Weather";
			});
			ASSERT_NE(White, Capture.Resources.end());
			CheckDeferredTextureSlot(Capture, "ContactVisibility", White->ResourceId);
			if (Index < 2) CheckDeferredTextureSlot(Capture, "VolumetricCloudVisibility", White->ResourceId);
			if (Index >= 2)
			{
				const auto Visibility = std::ranges::find_if(Capture.Resources, IsShadowVisibility);
				ASSERT_NE(Visibility, Capture.Resources.end());
				CheckDeferredTextureSlot(Capture, "VolumetricCloudVisibility", Visibility->ResourceId);
				const auto ShadowPass = std::ranges::find(Capture.Passes, "Scene.VolumetricCloudShadow", &FRDGPassCapture::Name);
				ASSERT_NE(ShadowPass, Capture.Passes.end());
				const bool bCompute = Index % 2 == 0;
				if (!bCompute) CheckCloudRasterOutput(Capture, "Scene.VolumetricCloudSpatial", "Scene.VolumetricCloud.Fragment");
				const auto ReadAccess = bCompute ? ERHIAccess::ComputeShaderRead : ERHIAccess::GraphicsShaderRead;
				for (const auto Binding : {"BaseDensity", "DetailDensity", "WeatherTexture", "SceneDepth"})
				{
					EXPECT_EQ(std::ranges::count_if(Capture.Parameters, [&](const auto& Parameter) {
						return Parameter.PassDeclarationIndex == ShadowPass->DeclarationIndex
							&& Parameter.Kind == ERDGParameterMemberKind::TextureSRV
							&& Parameter.bPresent && Parameter.ShaderBindingName == Binding
							&& Parameter.ShaderBindingType == ERHIBindingType::Texture
							&& Parameter.Use == ERDGUse::Read && Parameter.Access == ReadAccess;
					}), 1) << Binding;
				}
				if (bCompute)
				{
					EXPECT_FALSE(ShadowPass->bRaster);
					EXPECT_EQ(std::ranges::count_if(Capture.Parameters, [&](const auto& Parameter) {
						return Parameter.PassDeclarationIndex == ShadowPass->DeclarationIndex
							&& Parameter.ResourceId == Visibility->ResourceId && Parameter.Kind == ERDGParameterMemberKind::TextureUAV
							&& Parameter.bDiscard && Parameter.bStore && Parameter.ShaderBindingName == "CloudVisibilityOutput"
							&& Parameter.ShaderBindingType == ERHIBindingType::StorageImage;
					}), 1);
				}
				else
					CheckCloudRasterOutput(Capture, "Scene.VolumetricCloudShadow", "Scene.VolumetricCloudShadow.Fragment");
				for (const auto Consumer : {"Scene.ProductionDeferred", "Scene.VolumetricCloud"})
				{
					const auto Pass = std::ranges::find(Capture.Passes, Consumer, &FRDGPassCapture::Name);
					ASSERT_NE(Pass, Capture.Passes.end());
					EXPECT_EQ(std::ranges::count_if(Capture.Parameters, [&](const auto& Use) {
						return Use.PassDeclarationIndex == Pass->DeclarationIndex && Use.ResourceId == Visibility->ResourceId
							&& Use.Access == ERHIAccess::GraphicsShaderRead && Use.Use == ERDGUse::Read;
					}), 1) << Consumer;
				}
			}
			for (const auto Name : {"Scene.VolumetricCloudSpatial", "Scene.VolumetricCloud"})
				EXPECT_EQ(std::ranges::any_of(Capture.Passes, [&](const auto& Pass) {
					return Pass.Name == Name;
				}), Index >= 2) << Name;
			EXPECT_EQ(std::ranges::count(Capture.Resources, "Scene.CloudTemporalResult", &FRDGResourceCapture::Name), 0);
			EXPECT_EQ(std::ranges::count(Capture.Resources, "Scene.VolumetricCloudSpatialValue", &FRDGResourceCapture::Name), 0);
			EXPECT_EQ(std::ranges::count(Capture.Resources, "Scene.VolumetricCloudValue", &FRDGResourceCapture::Name), 0);
			EXPECT_EQ(Statistics.DeclaredPasses, ExpectedPasses[Index]) << Index;
			EXPECT_EQ(Statistics.ScheduledPasses, ExpectedPasses[Index]) << Index;
			EXPECT_EQ(Statistics.Dependencies, ExpectedDependencies[Index]) << Index;
			EXPECT_EQ(Statistics.BufferTransitions, 0u) << Index;
			EXPECT_EQ(Statistics.TextureTransitionSubresources, ExpectedTextureTransitions[Index]) << Index;
			EXPECT_EQ(Statistics.TextureTransitions,
				ExpectedTextureTransitions[Index]) << Index;
			EXPECT_LE(Capture.ExecutionPlan.Batches.size(), MaximumBatches[Index]) << Index;
			// Wall-clock RDG timings vary with host contention and cold driver work.
			// Keep them diagnostic; performance gates belong in qualification tests.
			std::cout << "RDG_SCENE_TIMING capture=" << Index
				<< ",passes=" << Statistics.ScheduledPasses
				<< ",dependencies=" << Statistics.Dependencies
				<< ",texture_transitions=" << Statistics.TextureTransitions
				<< ",submission_batches=" << Capture.ExecutionPlan.Batches.size()
				<< ",record_us=" << Statistics.Phases.RecordingMicroseconds
				<< ",compile_us=" << Statistics.CompileMicroseconds
				<< ",execute_us=" << Statistics.ExecuteMicroseconds
				<< ",compile_budget_exceeded=" << Statistics.bCompileBudgetExceeded
				<< ",execute_budget_exceeded=" << Statistics.bExecuteBudgetExceeded
				<< '\n';
			const auto& Allocation =
				GraphCaptures[Index].AllocationStatistics;
			EXPECT_GT(Allocation.ActiveResources, 0u) << Index;
			EXPECT_GE(Allocation.RetainedResources,
				Allocation.ActiveResources) << Index;
			EXPECT_GE(Allocation.RetainedBytes, Allocation.ActiveBytes) << Index;
		}
		EXPECT_GT(GraphCaptures.back().AllocationStatistics.ReuseHits,
			0u);
		EXPECT_GT(GraphCaptures.back().AllocationStatistics.ReuseMisses,
			0u);
		const auto& FinalAllocation =
			GraphCaptures.back().AllocationStatistics;
		std::cout << "RDG_SCENE_ALLOCATION active_resources="
			<< FinalAllocation.ActiveResources << ",retained_resources="
			<< FinalAllocation.RetainedResources << ",active_bytes="
			<< FinalAllocation.ActiveBytes << ",retained_bytes="
			<< FinalAllocation.RetainedBytes << ",reuse_hits="
			<< FinalAllocation.ReuseHits << ",reuse_misses="
			<< FinalAllocation.ReuseMisses << ",evictions="
			<< FinalAllocation.Evictions << '\n';

		CaptureOffscreen(false, false);
		ASSERT_EQ(GraphCaptures.size(), 7u);
		const auto& WithoutAO = GraphCaptures.back();
		const auto WhiteAO = std::ranges::find_if(WithoutAO.Resources, [](const auto& Resource) {
			return Resource.Name == "Scene.Default.White" || Resource.Name == "Scene.VolumetricCloud.Weather";
		});
		ASSERT_NE(WhiteAO, WithoutAO.Resources.end());
		CheckDeferredTextureSlot(WithoutAO, "GroundTruthAmbientOcclusionResolved", WhiteAO->ResourceId);
		EXPECT_EQ(WithoutAO.Statistics.DeclaredPasses, 12u);
		EXPECT_FALSE(std::ranges::any_of(WithoutAO.Passes, [](const auto& Pass) {
			return Pass.Name.starts_with("Scene.AmbientOcclusion.");
		}));
		EXPECT_FALSE(std::ranges::any_of(WithoutAO.Resources, [](const auto& Resource) {
			return Resource.Name.starts_with("Scene.AmbientOcclusion");
		}));
		EXPECT_EQ(GSceneCloudTelemetry.AmbientOcclusion.GroundTruthAmbientOcclusionAttemptedViews, 0u);

		CaptureOffscreen(false, true, EGroundTruthAmbientOcclusionQuality::FullResolution);
		ASSERT_EQ(GraphCaptures.size(), 8u);
		const auto& FullResolution = GraphCaptures.back();
		CheckAORead(FullResolution, "Scene.AmbientOcclusion.Raw", "Scene.AmbientOcclusion.FilterVertical");
		for (const auto Name : {"Scene.AmbientOcclusion.Raw", "Scene.AmbientOcclusion.Scratch"})
		{
			const auto Resource = std::ranges::find_if(FullResolution.Resources,
				[&](const auto& Candidate) { return Candidate.Name == Name; });
			ASSERT_NE(Resource, FullResolution.Resources.end()) << Name;
			EXPECT_EQ(Resource->TextureExtent.x, 96u);
			EXPECT_EQ(Resource->TextureExtent.y, 64u);
		}
		EXPECT_FALSE(std::ranges::any_of(FullResolution.Resources, [](const auto& Resource) {
			return Resource.Name == "Scene.AmbientOcclusion.Selector"
				|| Resource.Name == "Scene.AmbientOcclusion.Resolved";
		}));
		EXPECT_EQ(GSceneCloudTelemetry.AmbientOcclusion.GroundTruthAmbientOcclusionFullResolutionViews, 1u);

		// Forward-only output needs neither GBuffer nor cloud work.
		Component->SetEnabled(false);
		CaptureStatistics(false, false, EGroundTruthAmbientOcclusionQuality::FullResolution,
			ERenderMode::Unlit);
		ASSERT_EQ(GraphCaptures.size(), 9u);
		const auto& ForwardOnly = GraphCaptures.back();
		for (const auto Name : {"Scene.GBuffer", "Scene.VolumetricCloudSpatial", "Scene.VolumetricCloudTemporal", "Scene.VolumetricCloud"})
			EXPECT_FALSE(std::ranges::any_of(ForwardOnly.Passes, [&](const auto& Pass) {
				return Pass.Name == Name;
			})) << Name;
		EXPECT_FALSE(std::ranges::any_of(ForwardOnly.Resources, [](const auto& Resource) {
			return Resource.Name.starts_with("Scene.GBuffer")
				|| Resource.Name.starts_with("Scene.VolumetricCloud");
		}));
		EXPECT_EQ(ViewStatistics.VolumetricCloud.Route, EVolumetricCloudExecutionRoute::None);

		Component->SetEnabled(true);
		ExtraPolicy.PendingFeature = EScenePreparationPending::CloudComposite;
		EXPECT_EQ(*Disabled, *RenderOffscreen(false));
		EXPECT_EQ(GSceneCloudTelemetry.VolumetricCloud.VolumetricCloudCompositeDraws, 0u);
		ExtraPolicy.PendingFeature = EScenePreparationPending::None;
		Component->SetEnabled(false);

		// Give the extended routes real opaque and retained geometry, rather than
		// mistaking an empty-scene fallback for native shading coverage.
		if (!FAssetCompilingManager::Get().IsAcceptingRequests())
			InitializeAssetCompilingManager();
		auto MakeRouteMaterial = [](const char* Name, EMaterialShadingModel Shading,
			EMaterialBlendMode Blend = EMaterialBlendMode::Opaque) {
			auto* Material = NewObject<DMaterial>(Durin::GetTransientPackage(), Name);
			AddToRoot(Material);
			FMaterialStaticProperties Properties;
			Properties.ShadingModel = Shading;
			Properties.BlendMode = Blend;
			Properties.bTwoSided = true;
			EXPECT_TRUE(Material->SetStaticProperties(Properties));
			auto* Color = NewObject<DMaterialExpressionVector3Constant>(Material, "Color");
			Color->Id = {1, 2, 3, 4};
			Color->Value = Blend == EMaterialBlendMode::Translucent ? FVector3{0.1, 0.6, 0.9} : FVector3{0.7, 0.25, 0.1};
			std::vector<DMaterialExpression*> Expressions{Color};
			FMaterialRootInputs Outputs;
			// Retain the pre-migration Unlit image with an explicit emissive recipe.
			Outputs.Get(Shading == EMaterialShadingModel::Unlit ? EMaterialProperty::MP_EmissiveColor : EMaterialProperty::MP_BaseColor) = {Color};
			if (Blend != EMaterialBlendMode::Opaque)
			{
				auto* Opacity = NewObject<DMaterialExpressionScalarConstant>(Material, "Opacity");
				Opacity->Id = {1, 2, 3, 5};
				Opacity->Value = Blend == EMaterialBlendMode::Translucent ? 0.5f : 1.0f;
				Expressions.push_back(Opacity);
				if (Blend == EMaterialBlendMode::Translucent) Outputs.Get(EMaterialProperty::MP_Opacity) = {Opacity};
				else Outputs.Get(EMaterialProperty::MP_OpacityMask) = {Opacity};
			}
			EXPECT_TRUE(Material->SetMaterialExpressions(Expressions, Outputs));
			EXPECT_TRUE(Material->CompileEdits());
			DObject* Object = Material;
			FAssetCompilingManager::Get().FinishCompilationForObjects(std::span<DObject* const>(&Object, 1));
			EXPECT_TRUE(Material->GetMaterialCompileStatus().IsCurrent());
			return Material;
		};
		auto* LitMaterial = MakeRouteMaterial("SceneRouteLit", EMaterialShadingModel::DefaultLit);
		auto* UnlitMaterial = MakeRouteMaterial("SceneRouteUnlit", EMaterialShadingModel::Unlit);
		auto* MaskedMaterial = MakeRouteMaterial("SceneRouteMasked", EMaterialShadingModel::DefaultLit, EMaterialBlendMode::Masked);
		auto* TranslucentMaterial = MakeRouteMaterial("SceneRouteTranslucent", EMaterialShadingModel::DefaultLit, EMaterialBlendMode::Translucent);
		auto Geometry = std::make_unique<FStaticMeshRenderData>();
		Geometry->MaterialSlots = {{"Route", 0}};
		auto& LOD = Geometry->LODResources.emplace_back();
		LOD.VertexBuffers.PositionVertexBuffer.Init({{0, -40, -40}, {0, 40, -40}, {0, 40, 40}, {0, -40, 40}});
		LOD.VertexBuffers.StaticMeshVertexBuffer.TangentsVertexBuffer.Init(
			std::vector<FVector3f>(4, {-1, 0, 0}), std::vector<FVector4f>(4, {0, 1, 0, 1}));
		std::array<std::vector<FVector2f>, MaxStaticMeshUVChannels> UVs;
		UVs[0] = {{0, 0}, {1, 0}, {1, 1}, {0, 1}};
		LOD.VertexBuffers.StaticMeshVertexBuffer.TexCoordVertexBuffer.Init(std::move(UVs), 4, 1);
		LOD.VertexBuffers.ColorVertexBuffer.Init(std::vector<FVector4f>(4, FVector4f(1)), 4);
		LOD.IndexBuffer.Init(bGPUCullingQualification ? std::vector<uint32>{0, 0, 0, 0, 1, 2, 0, 2, 3} : std::vector<uint32>{0, 1, 2, 0, 2, 3});
		LOD.Sections.push_back({.Name = "Route", .FirstIndex = bGPUCullingQualification ? 3u : 0u, .IndexCount = 6,
			.MinVertexIndex = 0, .MaxVertexIndex = 3, .MaterialSlotIndex = 0,
			.LocalBounds = FBox({0, -40, -40}, {0, 40, 40})});
		LOD.LocalBounds = LOD.Sections[0].LocalBounds;
		Geometry->LODVertexFactories.resize(1);
		Geometry->RecalculateBounds();
		EnqueueRenderCommand("SceneCloudRender", [&](FRHICommandListImmediate& Commands) {
			ASSERT_TRUE(Geometry->InitResources(Commands));
		});
		FlushRenderingCommands();
		FSceneInterfaceTestAccess::ReplacePrimitiveProxy(*Scene, FPrimitiveComponentId(10001),
			std::make_unique<FStaticMeshSceneProxy>(Geometry.get(),
				std::vector<FMaterialRenderProxyRef>{LitMaterial->GetRenderProxy()}),
			Math::TranslationMatrix(FVector3{100, -35, 2510}));
		FlushRenderingCommands();

		const auto HasUse = [&GraphCaptures](std::string_view PassName, std::string_view ResourceName, ERDGUse ExpectedUse) {
			const auto& Capture = GraphCaptures.back();
			const auto Pass = std::ranges::find(Capture.Passes, PassName, &FRDGPassCapture::Name);
			const auto Resource = std::ranges::find_if(Capture.Resources, [&](const auto& R) { return R.Name == ResourceName; });
			return Pass != Capture.Passes.end() && Resource != Capture.Resources.end() &&
				std::ranges::any_of(Capture.Parameters, [&](const auto& Use) {
					return Use.PassDeclarationIndex == Pass->DeclarationIndex && Use.ResourceId == Resource->ResourceId && Use.Use == ExpectedUse;
				});
		};
		const auto HasPass = [&GraphCaptures](const char* Name) {
			return std::ranges::any_of(GraphCaptures.back().Passes,
				[&](const auto& Pass) { return Pass.Name == Name; });
		};
		const auto RenderUnlit = [&] {
			return RenderOffscreen(false, false, EGroundTruthAmbientOcclusionQuality::HalfResolution, ERenderMode::Unlit);
		};
		FByteBuffer LocalPixels;
		auto CaptureLocalLighting = [&LocalPixels](auto& Graph, const auto& Inputs) {
			return Tests::AddPreDisplayReadbackPass(Graph, Inputs, nullptr, nullptr, &LocalPixels);
		};
		// Save the same view outputs on either side of a lighting ABI change.
		if (const auto* Directory = std::getenv("DURIN_LOCAL_LIGHT_CAPTURES"))
		{
			std::filesystem::create_directories(Directory);
			const auto Program = LitMaterial->GetGameThreadShaderMap();
			ASSERT_TRUE(Program);
			const auto& Source = Durin::GenerateMaterialProgramSlang(*Program).Source;
			if (!Source.empty())
			{
				std::ofstream Shader(std::filesystem::path(Directory) / "ForwardMaterial.slang");
				Shader << Source;
				ASSERT_TRUE(Shader.good());
			}
			std::vector<FLightSceneProxy*> Lights;
			for (uint32 Count : {0u, 1u, 4u})
			{
				while (Lights.size() < Count)
				{
					const auto Index = static_cast<uint32>(Lights.size());
					const FLightComponentId Id(23000 + Index);
					if (Index % 2)
						Lights.push_back(PublishLightForTest<FSpotLightSceneProxy>(*Scene, Id,
							FSpotLightSceneData{.Position = {135, -35.0 + Index, 2510}, .Direction = {-1, 0, 0}, .Intensity = 1800, .Range = 200}));
					else
						Lights.push_back(PublishLightForTest<FPointLightSceneProxy>(*Scene, Id,
							FPointLightSceneData{.Position = {135, -35.0 + Index, 2510}, .Intensity = 1100, .Range = 200}));
					ASSERT_TRUE(Lights.back());
				}
				const auto RenderStatistics = std::bind_front(RenderSubmission, &ViewStatistics, false, nullptr);
				auto Save = [&](const char* Route, const auto& Pixels) {
					ASSERT_EQ(Pixels->size(), 96u * 64u * (std::string_view(Route) == "local" ? 8u : 4u));
					EXPECT_EQ(ViewStatistics.Lights.Point + ViewStatistics.Lights.Spot, Count);
					std::ofstream File(std::filesystem::path(Directory) / (std::to_string(Count) + "-" + Route + ".rgba"), std::ios::binary);
					File.write(reinterpret_cast<const char*>(Pixels->data()), Pixels->size());
					ASSERT_TRUE(File.good());
				};
				Save("final", RenderStatistics(false, false));
				ExtraOptions.DeferredDirectionalDebugMode = EDeferredDirectionalDebugMode::Local;
				LocalPixels.clear();
				PreDisplay = CaptureLocalLighting;
				RenderStatistics(false, false, EGroundTruthAmbientOcclusionQuality::HalfResolution, ERenderMode::Unlit);
				PreDisplay = {};
				Save("local", &LocalPixels);
				ExtraOptions = {};
				Save("forward", RenderStatistics(false, false, EGroundTruthAmbientOcclusionQuality::HalfResolution,
					ERenderMode::Lit, ESceneRasterFailure::None, 96, 64, ERasterMode::Wireframe));
			}
			for (auto* Light : Lights) FSceneInterfaceTestAccess::TryRemoveLightProxy(*Scene, Light);
			FlushRenderingCommands();
		}
		// Compare the whole receiver against the same spot rendered alone. All filler
		// lights remain inside the view but their spheres miss the receiver.
		enum class ELightReceiver { DeferredLocal, ForwardWireframe, LitTranslucent };
		auto CaptureReceiver = [&](ELightReceiver Route) {
			if (Route == ELightReceiver::ForwardWireframe)
				return *RenderOffscreen(false, false, EGroundTruthAmbientOcclusionQuality::HalfResolution,
					ERenderMode::Lit, ESceneRasterFailure::None, 96, 64, ERasterMode::Wireframe);
			if (Route == ELightReceiver::LitTranslucent) return *RenderOffscreen(false, false);
			LocalPixels.clear();
			ExtraOptions.DeferredDirectionalDebugMode = EDeferredDirectionalDebugMode::Local;
			PreDisplay = CaptureLocalLighting;
			RenderUnlit();
			PreDisplay = {};
			ExtraOptions = {};
			return LocalPixels;
		};
		auto SetReceiver = [&](DMaterial* Material) {
			FSceneInterfaceTestAccess::ReplacePrimitiveProxy(*Scene, FPrimitiveComponentId(10001),
				std::make_unique<FStaticMeshSceneProxy>(Geometry.get(),
					std::vector<FMaterialRenderProxyRef>{Material->GetRenderProxy()}),
				Math::TranslationMatrix(FVector3{100, -35, 2510}));
			FlushRenderingCommands();
		};
		if (!bPresentation)
		{
			SetReceiver(LitMaterial);
			FByteBuffer HDR;
			PreDisplay = [&](FRDGBuilder& Graph, const FPreDisplayInputs& Inputs) {
				return Tests::AddPreDisplayReadbackPass(Graph, Inputs, &HDR);
			};
			const auto CaptureHDR = [&](bool Clustered) {
				ExtraPolicy.bForceClusteredLocalLights = Clustered;
				HDR.clear();
				CaptureOffscreen(false, false);
				return HDR;
			};
			const auto Dark = CaptureHDR(false);
			ASSERT_EQ(Dark.size(), 96u * 64u * 8u);
			const auto CompareHDR = [&](const char* Name, const FByteBuffer& Reference, const FByteBuffer& Volume, uint32 Tolerance) {
				SCOPED_TRACE(Name);
				ASSERT_EQ(Reference.size(), Dark.size());
				ASSERT_EQ(Volume.size(), Dark.size());
				uint32 LitPixels = 0, MaxRGBError = 0, AlphaMismatches = 0;
				for (size_t Pixel = 0; Pixel < Volume.size(); Pixel += 8)
				{
					std::array<uint16, 4> A, B;
					std::memcpy(A.data(), Reference.data() + Pixel, 8);
					std::memcpy(B.data(), Volume.data() + Pixel, 8);
					LitPixels += std::memcmp(Reference.data() + Pixel, Dark.data() + Pixel, 6) != 0;
					AlphaMismatches += A[3] != B[3];
					for (uint32 C = 0; C < 3; ++C)
						MaxRGBError = std::max(MaxRGBError, uint32(std::abs(int(A[C]) - int(B[C]))));
				}
				EXPECT_GT(LitPixels, 0u);
				EXPECT_EQ(AlphaMismatches, 0u);
				EXPECT_LE(MaxRGBError, Tolerance);
				std::cout << "Deferred local HDR " << Name << " lit_pixels=" << LitPixels
					<< " max_rgb_half_ulp=" << MaxRGBError << " alpha_mismatches=" << AlphaMismatches << '\n';
			};
			const FVector3 Center{135, 0, 2513.5};
			const auto Camera = MakeSceneCloudView(96, 64);
			const double CenterDepth = (Camera.ViewMatrix * FVector4(Center, 1)).x;
			const float CrossingRadius = float(CenterDepth - Camera.NearClipDistance * 0.5);
			const FVector3 ToCenter = Center - Camera.ViewLocation;
			ASSERT_LT(glm::length(ToCenter), 165.f);
			ASSERT_GT(glm::length(ToCenter), CrossingRadius);
			ASSERT_LT(glm::length(ToCenter - Camera.NearClipDistance * glm::normalize(ToCenter)), CrossingRadius);
			for (const auto& [Name, Radius] : std::array<std::pair<const char*, float>, 3>{{
				{"outside", 65.f}, {"inside", 165.f}, {"near-plane", CrossingRadius}}})
			{
				SCOPED_TRACE(Name);
				auto* Point = PublishLightForTest<FPointLightSceneProxy>(*Scene, FLightComponentId(25000),
					FPointLightSceneData{.Position = Center, .Intensity = 8000, .Range = Radius});
				ASSERT_TRUE(Point);
				const auto Reference = CaptureHDR(true);
				EXPECT_TRUE(HasPass("Scene.LightGridInjection"));
				const auto Volume = CaptureHDR(false);
				EXPECT_FALSE(HasPass("Scene.LightGridInjection"));
				CompareHDR(Name, Reference, Volume, 2);
				ExtraPolicy.bDisableLightVolumeDepthTest = true;
				const auto NoDepthTest = CaptureHDR(false);
				EXPECT_EQ(NoDepthTest, Volume);
				ExtraPolicy.bDisableLightVolumeDepthTest = false;
				FSceneInterfaceTestAccess::TryRemoveLightProxy(*Scene, Point);
				FlushRenderingCommands();
			}
			const auto Axis = -glm::normalize(ToCenter);
			struct FSpotCase { const char* Name; FVector3 Position, Direction; float Range, OuterAngle; };
			for (const auto& [Name, Position, Direction, Range, OuterAngle] : std::array<FSpotCase, 5>{{
				{"spot outside", Center, Axis, 65, 40}, {"spot inside", Center, Axis, 165, 40},
				{"spot near-plane", Center, Axis, CrossingRadius, 40},
				{"spot wide", Center, Axis, 65, 65},
				{"spot inside old sphere only", {135, 30, 2510}, glm::normalize(FVector3{-0.38, -0.924, 0}), 165, 20}}})
			{
				SCOPED_TRACE(Name);
				auto* Spot = PublishLightForTest<FSpotLightSceneProxy>(*Scene, FLightComponentId(25004),
					FSpotLightSceneData{.Position = Position, .Direction = Direction, .Intensity = 8000, .Range = Range,
						.InnerConeAngle = 15, .OuterConeAngle = OuterAngle});
				ASSERT_TRUE(Spot);
				const auto Clustered = CaptureHDR(true);
				EXPECT_TRUE(HasPass("Scene.LightGridInjection"));
				const auto Volume = CaptureHDR(false);
				EXPECT_FALSE(HasPass("Scene.LightGridInjection"));
				CompareHDR(Name, Clustered, Volume, 2);
				ExtraPolicy.bUseAttenuationSphereForSpotVolumes = true;
				EXPECT_EQ(CaptureHDR(false), Volume);
				ExtraPolicy.bUseAttenuationSphereForSpotVolumes = false;
				FSceneInterfaceTestAccess::TryRemoveLightProxy(*Scene, Spot);
				FlushRenderingCommands();
			}
			// The cone crosses the first eye's 64-pixel tile boundary and the second eye's frustum edge.
			using FEyeImages = std::array<FByteBuffer, 2>;
			const auto CaptureStereo = [&](bool Clustered, FEyeImages& Images) {
				EnqueueRenderCommand("StereoSpotEdge", [&](FRHICommandListImmediate& Commands) {
					auto Policy = ExtraPolicy;
					Policy.bForceClusteredLocalLights = Clustered;
					Policy.bUseAttenuationSphereForSpotVolumes = !Clustered;
					FScopedRendererQualificationPolicy Qualification(Policy);
					FSceneViewFamily Family;
					Family.Scene = Scene;
					Family.Options = ExtraOptions;
					for (uint32 Eye = 0; Eye < 2; ++Eye)
					{
						auto View = MakeSceneCloudView(128, 64);
						View.ViewFamily = &Family;
						View.UnconstrainedViewRect.X = Eye * 128;
						View.ViewLocation.y = Eye ? 90 : -25;
						View.ViewMatrix = BuildViewMatrix(View.ViewLocation, glm::normalize(FVector3{1, 0, 0.1}));
						if (!Clustered) View.Settings.Mode.VisibilityMode = EViewVisibilityMode::FrustumCullingDisabled;
						View.PreDisplay = [&, Eye](auto& Graph, const auto& Inputs) {
							return Tests::AddPreDisplayReadbackPass(Graph, Inputs, &Images[Eye]);
						};
						AddSceneView(std::move(View));
					}
					const auto Target = GDynamicRHI->RHICreateTexture(Commands, FRHITextureCreateDesc::Create2D(
						"StereoSpotEdge", 256, 64, EPixelFormat::SRGBA8_UNORM)
						.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource));
					ASSERT_TRUE(Target);
					ASSERT_TRUE(Tests::PrepareQualificationView(Renderer, Commands, Family, Target));
					++GRenderFrameCounterRenderThread;
					Commands.GetExecutor().SubmitBeginFrame();
					Renderer.BeginFrame_RenderThread(Commands);
					const auto Result = Renderer.RenderViewFamily_RenderThread(Commands, Family, Target);
					Commands.GetExecutor().SubmitEndFrame();
					Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
					EXPECT_EQ(Result.Result, ERenderViewResult::Success);
				});
				FlushRenderingCommands();
			};
			FEyeImages Unlit, Reference, Grid;
			CaptureStereo(false, Unlit);
			auto* EdgeSpot = PublishLightForTest<FSpotLightSceneProxy>(*Scene, FLightComponentId(25005),
				FSpotLightSceneData{.Position = {135, -25, 2510}, .Direction = {-1, 0, 0}, .Intensity = 8000,
					.Range = 70, .InnerConeAngle = 25, .OuterConeAngle = 25});
			ASSERT_TRUE(EdgeSpot);
			CaptureStereo(false, Reference);
			CaptureStereo(true, Grid);
			for (uint32 Eye = 0; Eye < 2; ++Eye)
			{
				const size_t Pitch = Reference[Eye].size() / (64 * 8);
				ASSERT_TRUE(Pitch == 128 || Pitch == 256) << Pitch;
				ASSERT_EQ(Reference[Eye].size(), Grid[Eye].size());
				ASSERT_EQ(Reference[Eye].size(), Unlit[Eye].size());
				uint32 BoundaryLit = 0, Missing = 0, MaxError = 0, AlphaErrors = 0;
				for (uint32 Y = 0; Y < 64; ++Y)
					for (uint32 X = 0; X < 128; ++X)
					{
						const size_t Offset = (Y * Pitch + (Pitch == 256 ? Eye * 128 : 0) + X) * 8;
						const auto* Ref = Reference[Eye].data() + Offset;
						const auto* Actual = Grid[Eye].data() + Offset;
						const auto* DarkPixel = Unlit[Eye].data() + Offset;
						const bool Lit = std::memcmp(Ref, DarkPixel, 6) != 0;
						if (Lit && (Eye ? X == 0 || X == 127 : X == 63 || X == 64)) ++BoundaryLit;
						Missing += Lit && std::memcmp(Actual, DarkPixel, 6) == 0;
						std::array<uint16, 4> A, B;
						std::memcpy(A.data(), Actual, 8);
						std::memcpy(B.data(), Ref, 8);
						AlphaErrors += A[3] != B[3];
						for (size_t C = 0; C < 3; ++C)
							MaxError = std::max(MaxError, uint32(std::abs(int(A[C]) - int(B[C]))));
					}
				EXPECT_GT(BoundaryLit, 0u);
				EXPECT_EQ(Missing, 0u);
				EXPECT_LE(MaxError, 2u);
				EXPECT_EQ(AlphaErrors, 0u);
				std::cout << "Stereo spot eye=" << Eye << " lit_boundary_pixels=" << BoundaryLit << " missing=" << Missing
					<< " max_rgb_half_ulp=" << MaxError << " alpha_mismatches=" << AlphaErrors << '\n';
			}
			FSceneInterfaceTestAccess::TryRemoveLightProxy(*Scene, EdgeSpot);
			FlushRenderingCommands();
			// All three local lights now accumulate directly into HDR.
			auto* Red = PublishLightForTest<FPointLightSceneProxy>(*Scene, FLightComponentId(25001),
				FPointLightSceneData{.Position = Center, .Color = {1, 0, 0}, .Intensity = 8000, .Range = 65});
			auto* Green = PublishLightForTest<FPointLightSceneProxy>(*Scene, FLightComponentId(25002),
				FPointLightSceneData{.Position = Center, .Color = {0, 1, 0}, .Intensity = 8000, .Range = 165});
			auto* Blue = PublishLightForTest<FSpotLightSceneProxy>(*Scene, FLightComponentId(25003),
				FSpotLightSceneData{.Position = Center, .Direction = {-1, 0, 0}, .Color = {0, 0, 1}, .Intensity = 8000, .Range = 165});
			ASSERT_TRUE(Red && Green && Blue);
			const auto MixedReference = CaptureHDR(true);
			const auto MixedVolume = CaptureHDR(false);
			EXPECT_FALSE(HasPass("Scene.LightGridInjection"));
			CompareHDR("two points and one spot", MixedReference, MixedVolume, 2);
			for (auto* Light : std::array<FLightSceneProxy*, 3>{Red, Green, Blue})
				FSceneInterfaceTestAccess::TryRemoveLightProxy(*Scene, Light);
			FlushRenderingCommands();
			PreDisplay = {};
		}
		for (bool Spots : {false, true})
		{
			const char* Path = std::getenv(Spots ? "DURIN_SPOT_BOUNDS_SAMPLES" : "DURIN_POINT_DEPTH_SAMPLES");
			if (!Path) continue;
			// A foreground opaque receiver at X=100 covers the projected spheres behind it.
			const auto Transform = Math::TranslationMatrix(FVector3{100, 0, 2510}) * Math::ScaleMatrix(FVector3{1, 3, 2});
			FSceneInterfaceTestAccess::ReplacePrimitiveProxy(*Scene, FPrimitiveComponentId(10001),
				std::make_unique<FStaticMeshSceneProxy>(Geometry.get(), std::vector{LitMaterial->GetRenderProxy()}), Transform);
			std::vector<FLightSceneProxy*> VolumeLights;
			for (uint32 I = 0; I < 64; ++I)
			{
				const bool Occluded = I < 56;
				const FVector3 Position{Occluded ? 210.0 : 132.0, (double(I % 8) - 3.5) * 9, 2520 + (double(I / 8) - 3.5) * 6};
				const FLightComponentId Id(26000 + I);
				FLightSceneProxy* Light;
				if (Spots)
				{
					// The eye lies inside every attenuation sphere. The 56 forward-facing cones
					// start behind the wall; the 8 oblique cones also illuminate its surface.
					const FVector3 Apex{Occluded ? 125.0 : 135.0, Occluded ? Position.y : 30.0, Position.z};
					const FVector3 Direction = Occluded ? FVector3{1, 0, 0} : FVector3{-0.38, -0.924, 0};
					Light = PublishLightForTest<FSpotLightSceneProxy>(*Scene, Id, FSpotLightSceneData{
						.Position = Apex, .Direction = Direction, .Intensity = 1000, .Range = 170, .InnerConeAngle = 15, .OuterConeAngle = 20});
				}
				else Light = PublishLightForTest<FPointLightSceneProxy>(*Scene, Id,
					FPointLightSceneData{.Position = Position, .Intensity = 1000, .Range = 56});
				ASSERT_TRUE(Light);
				VolumeLights.push_back(Light);
			}
			FlushRenderingCommands();
			std::ofstream Samples(Path);
			ASSERT_TRUE(Samples.good());
			Samples << (Spots ? "block,tight_bounds,gpu_ns\n" : "block,depth_test,gpu_ns\n");
			auto Timing = RendererSamples::DeferredDirectional.Observe(+[](const FGPUTimingQueryRHIRef& Q) { GLocalLightTimingQueries[0] = Q; });
			ExtraPolicy.bMeasureLocalLights = true;
			for (int Block = 0; Block < 108; ++Block)
				for (int Trial = 0; Trial < 2; ++Trial)
				{
					const bool Enabled = ((Block + Trial) % 2) != 0;
					ExtraPolicy.bDisableLightVolumeDepthTest = !Spots && !Enabled;
					ExtraPolicy.bUseAttenuationSphereForSpotVolumes = Spots && !Enabled;
					RenderOffscreen(false, false, EGroundTruthAmbientOcclusionQuality::HalfResolution,
						ERenderMode::Lit, ESceneRasterFailure::None, 960, 540);
					ASSERT_EQ(Spots ? GSceneCloudTelemetry.Lighting.SelectedSpotLights : GSceneCloudTelemetry.Lighting.SelectedPointLights, 64u);
					ASSERT_TRUE(GLocalLightTimingQueries[0]);
					const auto Result = GLocalLightTimingQueries[0]->GetResult();
					ASSERT_EQ(Result.State, ERHIGPUTimingResultState::Ready);
					if (Block >= 8) Samples << Block - 8 << ',' << Enabled << ',' << Result.DurationNanoseconds << '\n';
				}
			ExtraPolicy.bMeasureLocalLights = false;
			ExtraPolicy.bDisableLightVolumeDepthTest = false;
			GLocalLightTimingQueries = {};
			ExtraPolicy.bUseAttenuationSphereForSpotVolumes = false;
			for (auto* Light : VolumeLights) FSceneInterfaceTestAccess::TryRemoveLightProxy(*Scene, Light);
			FlushRenderingCommands();
		}
		for (auto Route : {ELightReceiver::DeferredLocal, ELightReceiver::ForwardWireframe, ELightReceiver::LitTranslucent})
		{
			SCOPED_TRACE(static_cast<int>(Route));
			SetReceiver(Route == ELightReceiver::LitTranslucent ? TranslucentMaterial : LitMaterial);
			auto Publish = [&](uint32 Index, bool Hits, float OuterCone = 40.f, double DirectionX = -1.0) -> FLightSceneProxy* {
				const FLightComponentId Id(24000 + Index);
				if (!Hits)
					return PublishLightForTest<FPointLightSceneProxy>(*Scene, Id,
						FPointLightSceneData{.Position = {300, 0, 2510}, .Intensity = 1500, .Range = 6});
				return PublishLightForTest<FSpotLightSceneProxy>(*Scene, Id,
					FSpotLightSceneData{.Position = Hits ? FVector3{135,-35,2510} : FVector3{300,0,2510},
						.Direction = {DirectionX,0,0}, .Intensity = 5000, .Range = Hits ? 100.f : 6.f,
						.InnerConeAngle = 15, .OuterConeAngle = OuterCone});
			};
			auto Remove = [&](FLightSceneProxy* Light) {
				FSceneInterfaceTestAccess::TryRemoveLightProxy(*Scene, Light);
				FlushRenderingCommands();
			};
			const auto Dark = CaptureReceiver(Route);
			auto* Fifth = Publish(4, true);
			const auto Reference = CaptureReceiver(Route);
			EXPECT_NE(Dark, Reference);
			Remove(Fifth);
			// A hard 15-degree edge cuts pixels from the soft 15-to-40 degree cone.
			Fifth = Publish(4, true, 15);
			const auto HardCone = CaptureReceiver(Route);
			EXPECT_NE(HardCone, Reference);
			EXPECT_NE(HardCone, Dark);
			Remove(Fifth);
			Fifth = Publish(4, true, 40, 1);
			EXPECT_EQ(CaptureReceiver(Route), Dark);
			Remove(Fifth);
			Fifth = Publish(4, true);
			std::vector<FLightSceneProxy*> Fillers;
			for (uint32 Count : {5u, 33u})
			{
				if (Count > 5 && Route != ELightReceiver::DeferredLocal) continue;
				for (uint32 Index = static_cast<uint32>(Fillers.size()); Fillers.size() < Count - 1; ++Index)
				{
					const uint32 Id = Index >= 4 ? Index + 1 : Index;
					Fillers.push_back(Publish(Id, false));
				}
				const auto Actual = CaptureReceiver(Route);
				EXPECT_EQ(Actual, Reference) << Count;
				const auto& L = GSceneCloudTelemetry.Lighting;
				EXPECT_EQ(L.VisiblePointLights + L.VisibleSpotLights, Count);
				EXPECT_EQ(L.SelectedPointLights + L.SelectedSpotLights, Count);
				EXPECT_EQ(L.LocalRecordUploadBytes, 64u * Count);
				EXPECT_EQ(L.SelectedPointLights, Count - 1);
				EXPECT_EQ(L.SelectedSpotLights, 1u);
			}
			Remove(Fifth);
			EXPECT_EQ(CaptureReceiver(Route), Dark);
			for (auto* Light : Fillers) Remove(Light);
		}
		SetReceiver(LitMaterial);
		if (!bPresentation)
		{
			auto* Primary = Sun->GetLightComponent();
			const auto PrimaryData = Primary->GetSceneData();
			FDirectionalLightSceneData RivalData = PrimaryData;
			RivalData.Direction = {-1, 0, 0};
			RivalData.Color = {3, 0.1f, 0.1f};
			RivalData.Intensity = 0.9f;
			const FLightComponentId RivalId(90001);
			auto* Rival = PublishLightForTest<FDirectionalLightSceneProxy>(*Scene, RivalId, RivalData);
			ASSERT_NE(Rival, nullptr);
			const auto CheckWinner = [&](FLightComponentId Id, const FDirectionalLightSceneData& Data) {
				bool bObserved = false;
				ExtraPolicy.ObserveAdmittedDraws = [&](const FSceneRenderPlan& Plan) {
					ASSERT_TRUE(Plan.DirectionalShadow);
					EXPECT_TRUE(Plan.DirectionalShadow->View.bEnabled);
					EXPECT_EQ(Plan.DirectionalShadow->View.LightId, Id);
					ASSERT_TRUE(Plan.VolumetricCloud);
					EXPECT_EQ(Plan.VolumetricCloud->Parameters.LightColor, Data.Color * Data.Intensity);
					EXPECT_EQ(Plan.VolumetricCloud->Parameters.LightDirection, -FVector3f(Data.Direction));
					bObserved = true;
				};
				Component->SetEnabled(true);
				RenderOffscreen(false, false);
				ExtraPolicy.ObserveAdmittedDraws = {};
				EXPECT_TRUE(bObserved);
				Component->SetEnabled(false);
				return RenderOffscreen(false, false);
			};
			const auto BrighterSurface = CheckWinner(RivalId, RivalData);
			Primary->SetForwardShadingPriority(1);
			const auto PrioritySurface = CheckWinner(Primary->GetLightComponentId(), PrimaryData);
			Primary->SetIntensity(0);
			EXPECT_EQ(*BrighterSurface, *RenderOffscreen(false, false));
			EXPECT_NE(*BrighterSurface, *PrioritySurface);
			ASSERT_TRUE(FSceneInterfaceTestAccess::TryRemoveLightProxy(*Scene, Rival));
			Primary->SetIntensity(PrimaryData.Intensity);
			Primary->SetForwardShadingPriority(0);
			EXPECT_EQ(*PrioritySurface, *RenderOffscreen(false, false));
		}

		// The lit and emissive quads overlap. Keep the emissive receiver in front
		// so the GBuffer at their seam is independent of material draw order.
		FSceneInterfaceTestAccess::ReplacePrimitiveProxy(*Scene, FPrimitiveComponentId(10002),
			std::make_unique<FStaticMeshSceneProxy>(Geometry.get(),
				std::vector<FMaterialRenderProxyRef>{UnlitMaterial->GetRenderProxy()}),
			Math::TranslationMatrix(FVector3{99.999, 35, 2510}));
		FSceneInterfaceTestAccess::ReplacePrimitiveProxy(*Scene, FPrimitiveComponentId(10003),
			std::make_unique<FStaticMeshSceneProxy>(Geometry.get(),
				std::vector<FMaterialRenderProxyRef>{MaskedMaterial->GetRenderProxy()}),
			Math::TranslationMatrix(FVector3{95, -35, 2520}));
		FSceneInterfaceTestAccess::ReplacePrimitiveProxy(*Scene, FPrimitiveComponentId(10004),
			std::make_unique<FStaticMeshSceneProxy>(Geometry.get(),
				std::vector<FMaterialRenderProxyRef>{TranslucentMaterial->GetRenderProxy()}),
			Math::TranslationMatrix(FVector3{90, 35, 2510}));
		FlushRenderingCommands();

		// Optional hardware characterization of sparse and dense tiled light lists.
		if (const char* Path = std::getenv("DURIN_LOCAL_LIGHT_SAMPLES"))
		{
			std::ofstream Samples(Path);
			ASSERT_TRUE(Samples.good());
			Samples << "layout,count,sample,gather_ns,pack_ns,upload_bytes,allocation_bytes,completed_frame_wall_ns,deferred_ns,forward_translucent_ns\n";
			auto DeferredDirectionalSampling = RendererSamples::DeferredDirectional.Observe(+[](const FGPUTimingQueryRHIRef& Q) { GLocalLightTimingQueries[0] = Q; });
			const auto CaptureForwardTime = +[](const FGPUTimingQueryRHIRef& Q) { GLocalLightTimingQueries[1] = Q; };
			ExtraPolicy.bMeasureLocalLights = true;
			for (bool Dense : {false, true})
			{
				std::vector<FLightSceneProxy*> Lights;
				for (uint32 Count : {0u, 4u, 8u, 32u})
				{
					while (Lights.size() < Count)
					{
						const uint32 I = static_cast<uint32>(Lights.size());
						const FVector3 Position{120, Dense ? -10.0 : -75.0 + (I % 8) * 20, Dense ? 2510.0 : 2480.0 + (I / 8) * 20};
						const float Range = Dense ? 200.f : 26.f;
						const FLightComponentId Id(25000 + I);
						if (I % 2)
							Lights.push_back(PublishLightForTest<FSpotLightSceneProxy>(*Scene, Id,
								FSpotLightSceneData{.Position = Position, .Direction = {-1,0,0}, .Intensity = 120, .Range = Range}));
						else
							Lights.push_back(PublishLightForTest<FPointLightSceneProxy>(*Scene, Id,
								FPointLightSceneData{.Position = Position, .Intensity = 120, .Range = Range}));
					}
					FlushRenderingCommands();
					ExtraPolicy.bMeasureLocalLights = false;
					const auto Untimed = RenderOffscreen(false, false, EGroundTruthAmbientOcclusionQuality::HalfResolution,
						ERenderMode::Lit, ESceneRasterFailure::None, 1920, 1080);
					auto SortedTranslucencySampling = RendererSamples::SortedTranslucency.Observe(CaptureForwardTime);
					ExtraPolicy.bMeasureLocalLights = true;
					for (int Sample = -4; Sample < 32; ++Sample)
					{
						const auto Image = RenderOffscreen(false, false, EGroundTruthAmbientOcclusionQuality::HalfResolution,
							ERenderMode::Lit, ESceneRasterFailure::None, 1920, 1080);
						const auto& L = GSceneCloudTelemetry.Lighting;
						EXPECT_EQ(L.VisiblePointLights + L.VisibleSpotLights, Count);
						EXPECT_EQ(L.LocalRecordUploadBytes, Count * 64u);
						if (Sample == -4) EXPECT_EQ(*Untimed, *Image);
						if (Sample < 0) continue;
						Samples << (Dense ? "dense" : "sparse") << ',' << Count << ',' << Sample
							<< ',' << L.GatherNanoseconds << ',' << L.PackNanoseconds << ',' << L.LocalRecordUploadBytes
							<< ',' << L.LocalDeviceAllocationBytes << ',' << GLocalLightFrameNanoseconds;
						for (const auto& Query : GLocalLightTimingQueries)
						{
							ASSERT_TRUE(Query);
							const auto Result = Query->GetResult();
							ASSERT_EQ(Result.State, ERHIGPUTimingResultState::Ready);
							Samples << ',' << Result.DurationNanoseconds;
						}
						Samples << '\n';
					}
				}
				for (auto* Light : Lights) FSceneInterfaceTestAccess::TryRemoveLightProxy(*Scene, Light);
				FlushRenderingCommands();
			}
			GLocalLightTimingQueries = {};
			ExtraPolicy = {};
			DeferredDirectionalSampling.Stop();
		}

		const auto UnlitWithoutLocal = RenderUnlit();
		const auto LitWithoutLocal = CaptureOffscreen(false, false);
		EXPECT_FALSE(HasPass("Scene.LightGridInjection"));
		EXPECT_EQ(GSceneCloudTelemetry.Lighting.LocalRecordUploadBytes, 0u);
		auto* Point = PublishLightForTest<FPointLightSceneProxy>(*Scene, FLightComponentId(22001),
			FPointLightSceneData{.Position = {60, -35, 2510}, .Intensity = 5000.0f, .Range = 200.0f});
		auto* Spot = PublishLightForTest<FSpotLightSceneProxy>(*Scene, FLightComponentId(22002),
			FSpotLightSceneData{.Position = {135, -35, 2510}, .Direction = {-1, 0, 0}, .Intensity = 5000.0f, .Range = 200.0f});
		ASSERT_TRUE(Point && Spot);
		EXPECT_EQ(*UnlitWithoutLocal, *RenderUnlit());
		EXPECT_EQ(GSceneCloudTelemetry.Lighting.LocalRecordUploadBytes, 0u);
		EXPECT_EQ(GSceneCloudTelemetry.Lighting.SubmittedPointLights, 0u);
		EXPECT_EQ(GSceneCloudTelemetry.Lighting.SubmittedSpotLights, 0u);
		ExtraPolicy.bFailLocalLightAllocation = true;
		RenderOffscreen(false, false);
		ExtraPolicy.bFailLocalLightAllocation = false;
		EXPECT_NE(*LitWithoutLocal, *CaptureOffscreen(false, false));
		EXPECT_EQ(GSceneCloudTelemetry.Lighting.LocalRecordUploadBytes, 128u);
		EXPECT_EQ(GSceneCloudTelemetry.Lighting.SelectedPointLights, 1u);
		EXPECT_EQ(GSceneCloudTelemetry.Lighting.SelectedSpotLights, 1u);
		EXPECT_EQ(std::ranges::count(GraphCaptures.back().Passes, "Scene.LightGridInjection", &FRDGPassCapture::Name), 1);
		ExtraOptions.DeferredDirectionalDebugMode = EDeferredDirectionalDebugMode::Local;
		CaptureOffscreen(false, false, EGroundTruthAmbientOcclusionQuality::HalfResolution, ERenderMode::Unlit);
		Tests::ExpectLivePass(GraphCaptures.back(), "Scene.LightGridInjection");
		EXPECT_TRUE(HasPass("Scene.DeferredDirectionalLighting"));
		EXPECT_EQ(GSceneCloudTelemetry.Lighting.LocalRecordUploadBytes, 128u);
		EXPECT_EQ(GSceneCloudTelemetry.Lighting.SelectedPointLights, 1u);
		EXPECT_EQ(GSceneCloudTelemetry.Lighting.SelectedSpotLights, 1u);
		ExtraOptions = {};
		FSceneInterfaceTestAccess::TryRemoveLightProxy(*Scene, Point);
		FSceneInterfaceTestAccess::TryRemoveLightProxy(*Scene, Spot);
		FlushRenderingCommands();

		ExtraPolicy.bEnableGBuffer = true;
		ExtraOptions.GBufferDebugMode = EGBufferDebugMode::Material;
		CaptureOffscreen(false, false, EGroundTruthAmbientOcclusionQuality::HalfResolution, ERenderMode::Unlit);
		EXPECT_TRUE(HasPass("Scene.Forward"));
		EXPECT_FALSE(HasPass("Scene.ProductionDeferred"));
		Tests::ExpectLivePass(GraphCaptures.back(), "Scene.GBuffer");
		EXPECT_GT(GSceneCloudTelemetry.GBuffer.GBufferStaticMeshSuccessfulDraws, 0u);
		ExtraOptions = {};
		ExtraPolicy.bEnableDeferredDirectional = true;
		CaptureOffscreen(false, false, EGroundTruthAmbientOcclusionQuality::HalfResolution, ERenderMode::Unlit);
		EXPECT_TRUE(HasPass("Scene.Forward"));
		EXPECT_TRUE(HasPass("Scene.DeferredDirectionalLighting"));
		EXPECT_FALSE(HasPass("Scene.ProductionDeferred"));
		CaptureOffscreen(false);
		EXPECT_TRUE(HasPass("Scene.DeferredDirectionalLighting"));
		EXPECT_TRUE(HasPass("Scene.ProductionDeferred"));
		{
			const auto& Capture = GraphCaptures.back();
			EXPECT_FALSE(HasPass("Scene.LightGridInjection"));
			const auto Color = std::ranges::find(Capture.Resources, "Scene.Color", &FRDGResourceCapture::Name);
			const auto Isolated = std::ranges::find(Capture.Passes, "Scene.DeferredDirectionalLighting", &FRDGPassCapture::Name);
			const auto Production = std::ranges::find(Capture.Passes, "Scene.ProductionDeferred", &FRDGPassCapture::Name);
			ASSERT_NE(Color, Capture.Resources.end());
			ASSERT_NE(Isolated, Capture.Passes.end());
			EXPECT_TRUE(Isolated->bRaster);
			ASSERT_NE(Production, Capture.Passes.end());
			EXPECT_TRUE(Production->bRaster);
			const auto Seed = std::ranges::find(Capture.Parameters, "BasePassColor", &FRDGParameterCapture::ShaderBindingName);
			ASSERT_NE(Seed, Capture.Parameters.end());
			EXPECT_EQ(Seed->PassDeclarationIndex, Isolated->DeclarationIndex);
			EXPECT_EQ(Seed->ResourceId, Color->ResourceId);
			EXPECT_EQ(Seed->Kind, ERDGParameterMemberKind::TextureSRV);
			EXPECT_EQ(Seed->Access, ERHIAccess::GraphicsShaderRead);
			EXPECT_EQ(Seed->TextureRange, (FRHITextureSubresourceRange{ERHITextureAspect::Color, 0, 1, 0, 1}));
			EXPECT_FALSE(std::ranges::any_of(Capture.Parameters, [&](const auto& Field) {
				return Field.PassDeclarationIndex == Production->DeclarationIndex && Field.ShaderBindingName == "BasePassColor";
			}));
			EXPECT_FALSE(std::ranges::any_of(Capture.Parameters, [&](const auto& Use) {
				return Use.PassDeclarationIndex == Production->DeclarationIndex && Use.ResourceId == Color->ResourceId
					&& Use.Access == ERHIAccess::GraphicsShaderRead;
			}));
		}
		EXPECT_FALSE(HasPass("Scene.RetainedForward"));
		Tests::ExpectLivePass(GraphCaptures.back(), "Scene.ProductionDeferred");
		EXPECT_GT(GSceneCloudTelemetry.GBuffer.GBufferStaticMeshSuccessfulDraws, 0u);
		EXPECT_GT(GSceneCloudTelemetry.StaticMesh.StaticMeshSuccessfulDraws, 0u);
		EXPECT_GE(GSceneCloudTelemetry.GBuffer.GBufferStaticMeshSuccessfulDraws, 2u);
		EXPECT_GT(GSceneCloudTelemetry.CombinedTranslucentGeometryDraws, 0u);
		ExtraPolicy = {};
		bContactShadows = true;
		const auto ExpectContactLightingRead = [&](std::string_view TextureName) {
			const auto& Capture = GraphCaptures.back();
			EXPECT_EQ(std::ranges::count_if(Capture.Resources, [](const auto& Resource) {
				return Resource.Name.starts_with("Scene.ContactShadowVisibility.");
			}), 1);
			const auto Texture = std::ranges::find(Capture.Resources, TextureName, &FRDGResourceCapture::Name);
			const auto Lighting = std::ranges::find(Capture.Passes, "Scene.ProductionDeferred", &FRDGPassCapture::Name);
			ASSERT_NE(Texture, Capture.Resources.end());
			CheckDeferredTextureSlot(Capture, "ContactVisibility", Texture->ResourceId);
			ASSERT_NE(Lighting, Capture.Passes.end());
			EXPECT_EQ(std::ranges::count_if(Capture.Parameters, [&](const auto& Use) {
				return Use.ResourceId == Texture->ResourceId && Use.PassDeclarationIndex == Lighting->DeclarationIndex
					&& Use.Access == ERHIAccess::GraphicsShaderRead && Use.Use == ERDGUse::Read;
			}), 1);
		};
		const auto ComputeContact = CaptureOffscreen(false);
		ExpectContactLightingRead("Scene.ContactShadowVisibility.Compute");
		Tests::ExpectPassRoute(GraphCaptures.back(), "Scene.ContactShadowVisibility", ERDGPassType::Compute);
		EXPECT_EQ(GSceneCloudTelemetry.ContactShadow.ContactShadowDispatches, 1u);
		ExtraPolicy.bForceFragmentContactVisibility = true;
		const auto FragmentContact = CaptureOffscreen(false);
		ExpectContactLightingRead("Scene.ContactShadowVisibility.Fragment");
		Tests::ExpectPassRoute(GraphCaptures.back(), "Scene.ContactShadowVisibility", ERDGPassType::Graphics);
		EXPECT_EQ(GSceneCloudTelemetry.ContactShadow.ContactShadowDraws, 1u);
		EXPECT_EQ(*ComputeContact, *FragmentContact);
		ExtraPolicy = {};
		bContactShadows = false;

		// The presentation smoke also runs on devices limited to direct submission.
		if (bGPUCullingQualification && (!bPresentation || GDynamicRHI->RHIGetCapabilities()->bSupportsIndirectDraw))
		{
			FShaderCompileOptions DepthOptions;
			DepthOptions.Target = std::string_view(Backend ? Backend : "") == "metal" ? MetalShaderTarget : VulkanShaderTarget;
			DepthOptions.EntryPoints = {"ComputeMain"};
			DepthOptions.Frequencies = {EShaderFrequency::Compute};
			const auto CullCode = FShaderCompilingManager::Get().CompileMountedSync("/Engine/InstanceCulling", [&] { auto C = DepthOptions; C.EntryPoints = {"CullMain"}; return C; }());
			ASSERT_TRUE(CullCode) << FormatShaderCompilerErrors(CullCode.Errors);
			{
				std::ofstream Output(GSceneCloudEvidenceRoot / "culling-native-code.bin", std::ios::binary);
				const auto Bytes = CullCode.CompiledShaders[0].Code.GetBytes();
				Output.write(reinterpret_cast<const char*>(Bytes.data()), Bytes.size());
			}
			{
				auto Options = DepthOptions; Options.EntryPoints = {"VertexMain"}; Options.Frequencies = {EShaderFrequency::Vertex};
				const auto Code = FShaderCompilingManager::Get().CompileMountedSync("/Engine/StaticMeshBasePass", Options);
				ASSERT_TRUE(Code) << FormatShaderCompilerErrors(Code.Errors);
				std::ofstream Output(GSceneCloudEvidenceRoot / "culling-vertex-native.bin", std::ios::binary);
				const auto Bytes = Code.CompiledShaders[0].Code.GetBytes();
				Output.write(reinterpret_cast<const char*>(Bytes.data()), Bytes.size());
			}
			const auto DepthCode = FShaderCompilingManager::Get().CompileMountedSync("/Engine/Qualification/DepthObservation", DepthOptions);
			ASSERT_TRUE(DepthCode) << FormatShaderCompilerErrors(DepthCode.Errors);
            for (size_t Index = 0; Index < 2; ++Index) {
                const auto& Bindings = DepthCode.CompiledShaders[0].Reflection.ResourceBindings;
                const auto Found = std::ranges::find(Bindings, Index == 0 ? "Depth" : "Output", &FShaderResourceBinding::Name);
                ASSERT_NE(Found, Bindings.end());
                GCullingDepthBindings[Index] = *Found;
            }
			EnqueueRenderCommand("SceneCloudRender", [&](FRHICommandListImmediate&) {
				GCullingDepthShader = GDynamicRHI->RHICreateShader(MakeShaderCreateDesc(DepthCode.CompiledShaders[0]));
				ASSERT_NE(GCullingDepthShader, nullptr);
				FComputePipelineStateInitializer Initializer;
				Initializer.ComputeShader = GCullingDepthShader;
				ASSERT_TRUE(BuildPipelineLayoutFromShaders(DepthCode.CompiledShaders, Initializer.PipelineLayout));
				GCullingDepthPipeline = GDynamicRHI->RHICreateComputePipelineState("CullingDepthObservation", Initializer);
				ASSERT_NE(GCullingDepthPipeline, nullptr);
			});
			FlushRenderingCommands();
			std::array<std::shared_ptr<FRHITextureReadback>, 5> Readbacks;
			const auto CaptureAttachments = [&Readbacks](auto& Graph, const auto& Output) {
				AddCullingReadbackPasses(Graph, Output, Readbacks);
			};
			PostRenderBasePass = CaptureAttachments;
			bool bBoundary = false;
			auto InstallGroups = [&](uint32 VisiblePerGroup, bool TwoGroups) {
				for (uint32 Group = 0; Group < (TwoGroups ? 2u : 1u); ++Group)
				{
					auto Instances = std::make_shared<std::vector<FStaticMeshRenderInstance>>();
					for (uint32 Index = 0; Index < 64; ++Index)
					{
						// Straddle the frustum even in the zero-visible layout so CPU
						// aggregate classification leaves the individual tests to compute.
						const double Y = Index < VisiblePerGroup
							? (bBoundary ? 100.0 : -35.0 + Group * 70 + (Index % 8) * 2)
							: (Index % 2 ? 1000000.0 : -1000000.0);
						const FVector3 Position{bBoundary ? 100.0 : 100.0 + Index * 3 + Group * 5,
							Y, bBoundary ? 2510.0 : 2510.0 + (Index / 8) * 2};
						Instances->push_back({.Id = Index + 1, .LocalToPrimitive = Math::TranslationMatrix(Position)});
					}
					EXPECT_TRUE(FSceneInterfaceTestAccess::ReplacePrimitiveProxy(*Scene, FPrimitiveComponentId(Group == 0 ? 10001 : 10003),
						std::make_unique<FInstancedStaticMeshSceneProxy>(Geometry.get(), std::vector<FMaterialRenderProxyRef>{
							(Group == 0 ? LitMaterial : MaskedMaterial)->GetRenderProxy()}, Instances), Math::TranslationMatrix(WorldShift)));
				}
				FlushRenderingCommands();
			};
			auto TakeAttachments = [&Readbacks] {
				std::array<FByteBuffer, 5> Result;
				for (size_t I = 0; I < Result.size(); ++I)
				{
					EXPECT_NE(Readbacks[I], nullptr);
					if (!Readbacks[I]) continue;
					EXPECT_EQ(Readbacks[I]->GetState(), ERHITextureReadbackState::Ready) << I;
					EXPECT_TRUE(Readbacks[I]->TakePixels(Result[I]));
					EXPECT_FALSE(Result[I].empty()) << I;
				}
				return Result;
			};
			auto CheckParity = [&](uint32 VisiblePerGroup, bool TwoGroups, bool Async, uint32 Width = 96) {
				SCOPED_TRACE(::testing::Message() << "boundary=" << bBoundary << " visible=" << VisiblePerGroup << " two=" << TwoGroups << " async=" << Async << " width=" << Width);
				InstallGroups(VisiblePerGroup, TwoGroups);
				ExtraOptions.bEnableGPUCulling = false;
				ExtraOptions.bEnableAsyncCompute = Async;
				const auto Direct = RenderOffscreen(false, false, EGroundTruthAmbientOcclusionQuality::HalfResolution,
					ERenderMode::Lit, ESceneRasterFailure::None, Width);
				const auto DirectAttachments = TakeAttachments();
				ExtraOptions.bEnableGPUCulling = true;
				FInstanceCullingCapture Capture;
				const auto Indirect = RenderFrame(false, &Capture, false, false, EGroundTruthAmbientOcclusionQuality::HalfResolution,
					ERenderMode::Lit, ESceneRasterFailure::None, Width);
				EXPECT_EQ(*Direct, *Indirect);
				const auto IndirectAttachments = TakeAttachments();
				for (size_t A = 0; A < DirectAttachments.size(); ++A)
				{
					const auto& D = DirectAttachments[A];
					const auto& G = IndirectAttachments[A];
					EXPECT_EQ(D.size(), G.size());
					size_t Differences = 0;
					for (size_t I = 0; I < std::min(D.size(), G.size()); ++I) Differences += D[I] != G[I];
					EXPECT_EQ(Differences, 0u) << "attachment=" << A;
					for (const auto& [Name, Bytes] : {std::pair{"direct", &D}, std::pair{"indirect", &G}})
					{
						std::ofstream Output(GSceneCloudEvidenceRoot / ("attachment-" + std::to_string(OffscreenOrdinal)
							+ "-" + std::to_string(A) + "-" + Name + ".bin"), std::ios::binary);
						Output.write(reinterpret_cast<const char*>(Bytes->data()), Bytes->size());
					}
				}
				const auto& T = GSceneCloudTelemetry.GBuffer;
				const uint32 Groups = TwoGroups ? 2 : 1;
				EXPECT_EQ(T.GPUCullingDispatchedViews, 1u);
				EXPECT_EQ(T.GPUCullingDispatchFailureViews, 0u);
				EXPECT_EQ(T.GPUCullingCandidates, Groups * 64);
				EXPECT_EQ(T.GPUCullingGroups, Groups);
				EXPECT_EQ(T.GPUCullingScheduledGraphicsQueueViews, Async ? 0u : 1u);
				EXPECT_EQ(T.GPUCullingPhysicalGraphicsQueueViews, 1u);
				EXPECT_EQ(T.GPUCullingPhysicalComputeQueueViews, 0u);
				EXPECT_EQ(T.GPUCullingScheduledAsyncQueueViews, Async ? 1u : 0u);
				EXPECT_EQ(T.GPUCullingIndirectDraws, Groups);
				ASSERT_TRUE(Capture.PollVisibility);
				FGPUCullingVisibilityCounts Counts;
				ASSERT_EQ(Capture.PollVisibility(Counts), ERHIGPUReadbackState::Ready);
				const uint32 ExpectedVisible = Groups * (bDisableFrustumCulling ? 64u : VisiblePerGroup);
				EXPECT_EQ(Counts.Visible, ExpectedVisible);
				EXPECT_EQ(Counts.Culled, Groups * 64u - ExpectedVisible);
				std::cout << "GPU_CULLING_PARITY candidates=" << Counts.Candidates << ",visible=" << Counts.Visible
					<< ",culled=" << Counts.Culled << ",groups=" << Groups << ",async_requested=" << Async << '\n';
			};
			bDisableFrustumCulling = true;
			CheckParity(32, false, false);
			bDisableFrustumCulling = false;
			CheckParity(0, false, false);
			CheckParity(32, false, false);
			CheckParity(64, false, true);
			bBoundary = true;
			CheckParity(64, false, true);
			bBoundary = false;
			CheckParity(32, true, true);
			CheckParity(64, true, false, 112);
			CheckParity(64, true, false, 96); // pool reuse after resize
			for (uint32 Repeat = 0; Repeat < 4; ++Repeat) CheckParity(Repeat % 2 ? 64 : 0, true, Repeat % 2 != 0);
			WorldShift = FVector3{1e12, -1e12, 1e12};
			CheckParity(32, true, true);
			WorldShift = {};
			InstallGroups(32, true);
			ExtraOptions.bEnableGPUCulling = false;
			const auto Reference = RenderOffscreen(false, false);
			ExtraOptions.bEnableGPUCulling = true;
			EXPECT_EQ(*Reference, *RenderOffscreen(false, false));
			EXPECT_EQ(GSceneCloudTelemetry.GBuffer.GPUCullingIndirectDraws, 2u);
			EXPECT_FALSE(GSceneCloudTelemetry.GBuffer.GPUCullingVisibility);
			bObserveTelemetry = false;
			PostRenderBasePass = {};
			FInstanceCullingCapture CapturedCulling;
			EXPECT_EQ(*Reference, *RenderFrame(true, &CapturedCulling, false, false));
			Tests::ExpectLivePass(GraphCaptures.back(), "MeshDrawCommandStats.Readback");
			ASSERT_TRUE(CapturedCulling.PollVisibility);
			FGPUCullingVisibilityCounts CapturedCounts;
			ASSERT_EQ(CapturedCulling.PollVisibility(CapturedCounts), ERHIGPUReadbackState::Ready);
			EXPECT_EQ(CapturedCounts.Visible, 64u);
			EXPECT_EQ(CapturedCounts.Culled, 64u);
			EXPECT_FALSE(std::ranges::any_of(GraphCaptures.back().Resources, [](const auto& Resource) {
				return Resource.Name == "Scene.GBuffer.GPUCulling.Counters";
			}));
			bObserveTelemetry = true;
			PostRenderBasePass = CaptureAttachments;
			for (const auto Failure : {EGPUCullingFailure::ShaderUnavailable, EGPUCullingFailure::PipelineUnavailable,
				EGPUCullingFailure::MetadataBudget, EGPUCullingFailure::CommandAdmission})
			{
				ExtraOptions.bEnableGPUCulling = true;
				ExtraPolicy.GPUCullingFailure = Failure;
				const bool ResourceFailure = Failure == EGPUCullingFailure::ShaderUnavailable || Failure == EGPUCullingFailure::PipelineUnavailable;
				FInstanceCullingCapture Culling;
				EXPECT_EQ(*Reference, *RenderFrame(ResourceFailure, &Culling, false, false));
				EXPECT_EQ(GSceneCloudTelemetry.GBuffer.GPUCullingDispatchedViews, 0u);
                const auto& T = GSceneCloudTelemetry.GBuffer;
                EXPECT_EQ(T.GPUCullingResourcesUnavailableViews, ResourceFailure ? 1u : 0u);
                EXPECT_EQ(T.GPUCullingNoEligibleGroupViews, Failure == EGPUCullingFailure::MetadataBudget ? 1u : 0u);
                EXPECT_EQ(T.GPUCullingDispatchFailureViews, Failure == EGPUCullingFailure::CommandAdmission ? 1u : 0u);
                if (ResourceFailure) {
                    EXPECT_EQ(T.GPUCullingCandidates, 0u); EXPECT_EQ(T.GPUCullingBufferBytes, 0u);
                    EXPECT_FALSE(T.GPUCullingVisibility);
                    ASSERT_FALSE(GraphCaptures.empty());
                    const auto& Capture = GraphCaptures.back();
                    EXPECT_FALSE(std::ranges::any_of(Capture.Passes, [](const auto& Pass) {
                        return Pass.Name == "Scene.GBuffer.GPUCulling" || Pass.Name == "MeshDrawCommandStats.Readback";
                    }));
                    EXPECT_FALSE(std::ranges::any_of(Capture.Resources, [](const auto& Resource) {
                        return Resource.Name.find("GPUCulling") != std::string::npos;
                    }));
                }
				if (Culling.PollVisibility)
				{
					FGPUCullingVisibilityCounts Counts;
					EXPECT_EQ(Culling.PollVisibility(Counts), ERHIGPUReadbackState::Canceled);
				}
			}
			ExtraPolicy = {};
			// PreDisplay runs after culling passes are declared. Keep the override active through execution.
			bOverrideDuringRecording = true;
			EXPECT_EQ(*Reference, *RenderOffscreen(false, false));
			EXPECT_EQ(GSceneCloudTelemetry.GBuffer.GPUCullingDispatchedViews, 1u);
			EXPECT_GT(GSceneCloudTelemetry.GBuffer.GPUCullingBufferBytes, 0u);
			bOverrideDuringRecording = false;

			for (const auto Cause : {ERendererResourceInvalidationCause::ShaderChanged,
				ERendererResourceInvalidationCause::Device, ERendererResourceInvalidationCause::ManualRetry})
			{
				Renderer.RequestResourceInvalidation(Cause);
				FlushRenderingCommands();
				EXPECT_EQ(*Reference, *RenderOffscreen(false, false));
				EXPECT_EQ(GSceneCloudTelemetry.GBuffer.GPUCullingDispatchedViews, 1u);
			}
			PostRenderBasePass = {};
			GCullingDepthShader = nullptr;
			GCullingDepthPipeline = nullptr;
			ExtraOptions = {};
			bDisableFrustumCulling = false;
		}

		if (bAliasingQualification)
		{
			bContactShadows = true;
			for (uint32 Repeat = 0; Repeat < 4; ++Repeat)
			{
				const uint32 Width = Repeat % 2 ? 112 : 96;
				ExtraOptions = {};
				const auto Direct = RenderOffscreen(false, true, EGroundTruthAmbientOcclusionQuality::HalfResolution,
					ERenderMode::Lit, ESceneRasterFailure::None, Width);
				ExtraOptions.bEnableTransientAliasing = true;
				ExtraOptions.bEnableAsyncCompute = Repeat % 2 != 0;
				const bool UnsupportedIndirect = !GDynamicRHI->RHIGetCapabilities()->bSupportsIndirectDraw;
				ExtraOptions.bEnableGPUCulling = UnsupportedIndirect;
				EXPECT_EQ(*Direct, *CaptureOffscreen(false, true, EGroundTruthAmbientOcclusionQuality::HalfResolution,
					ERenderMode::Lit, ESceneRasterFailure::None, Width));
				if (UnsupportedIndirect)
				{
					EXPECT_EQ(GSceneCloudTelemetry.GBuffer.GPUCullingUnsupportedViews, 1u);
					EXPECT_EQ(GSceneCloudTelemetry.GBuffer.GPUCullingDispatchedViews, 0u);
					EXPECT_GT(GSceneCloudTelemetry.GBuffer.GPUCullingDirectDraws, 0u);
				}
				const auto& Capture = GraphCaptures.back();
				std::cout << "SCENE_ALIASING mode=" << (std::getenv("DURIN_RHI_EXECUTION") ? std::getenv("DURIN_RHI_EXECUTION") : "default")
					<< ",native_supported=" << GDynamicRHI->RHISupportsTransientAliasing()
					<< ",handoffs=" << Capture.ExecutionPlan.AliasingHandoffs.size() << ",width=" << Width << '\n';
			}
			ExtraOptions = {};
			bContactShadows = false;
		}

		// Cloud history survives a real later-stage failure even when this
		// stream has no history left after an explicit reset.
		{
			Component->SetEnabled(true);
			auto HistoryOwner = Renderer.CreateViewState();
			HistoryId = HistoryOwner.GetId();
			ASSERT_TRUE(HistoryId.IsValid());
			RenderOffscreen(false);
			Renderer.InvalidateViewState(HistoryId);
			RenderOffscreen(false, true, EGroundTruthAmbientOcclusionQuality::HalfResolution,
				ERenderMode::Lit);
			CaptureStatistics(false);
			EXPECT_TRUE(ViewStatistics.VolumetricCloud.bHistoryAccepted);
			EXPECT_FALSE(HasUse("Scene.VolumetricCloudTemporal", "Scene.BaseValue", ERDGUse::Read));
			EXPECT_FALSE(HasUse("Scene.VolumetricCloud", "Scene.BaseValue", ERDGUse::Read));
			CheckCloudRasterOutput(GraphCaptures.back(), "Scene.VolumetricCloudTemporal", "Scene.CloudHistoryCandidate");
			EXPECT_TRUE(HasUse("Scene.VolumetricCloudTemporal", "Scene.CloudPreviousHistory", ERDGUse::Read));
			EXPECT_TRUE(HasUse("Scene.VolumetricCloudTemporal", "Scene.CloudHistoryCandidate", ERDGUse::Write));
			EXPECT_TRUE(HasUse("Scene.VolumetricCloud", "Scene.CloudHistoryCandidate", ERDGUse::Read));
			EXPECT_FALSE(HasUse("Scene.VolumetricCloud", "Scene.VolumetricCloud.Compute", ERDGUse::Read));
			EXPECT_FALSE(HasUse("Scene.VolumetricCloud", "Scene.VolumetricCloud.Fragment", ERDGUse::Read));
			Component->SetEnabled(false);
			HistoryId = {};
			HistoryOwner.Reset();
			FlushRenderingCommands();
		}

		// A single-view submission preserves its required scene resource error.
		for (const auto Failure : {ESceneRasterFailure::HybridBootstrap, ESceneRasterFailure::ProductionDeferred})
			RenderOffscreen(false, true, EGroundTruthAmbientOcclusionQuality::HalfResolution, ERenderMode::Lit, Failure);
		RenderOffscreen(false, false, EGroundTruthAmbientOcclusionQuality::HalfResolution, ERenderMode::Unlit, ESceneRasterFailure::Forward);

		// Editor assistance observes the same view-local eligibility as display.
		bEditorAssistance = true;
		CaptureOffscreen(false);
		EXPECT_TRUE(std::ranges::any_of(GraphCaptures.back().Passes,
			[](const auto& Pass) { return Pass.Name == "Scene.EditorAssistance"; }));
		RenderOffscreen(false, true, EGroundTruthAmbientOcclusionQuality::HalfResolution,
			ERenderMode::Lit, ESceneRasterFailure::ProductionDeferred);
		RenderOffscreen(false, false, EGroundTruthAmbientOcclusionQuality::HalfResolution,
			ERenderMode::Unlit, ESceneRasterFailure::Forward);

		// Loading/capture owners can keep waiting while the same interactive view
		// produces a complete frame from ready components and feature routes.
		bEditorAssistance = false;
		ExtraPolicy = {};
		const auto WithoutAOPixels = RenderOffscreen(false, false);
		ExtraPolicy.PendingFeature = EScenePreparationPending::AmbientOcclusion;
		EXPECT_EQ(*WithoutAOPixels, *CaptureOffscreen(false, true));
		EXPECT_FALSE(HasPass("Scene.AmbientOcclusion.Evaluate"));
		ExtraPolicy = {};
		CaptureOffscreen(false, true);
		EXPECT_TRUE(HasPass("Scene.AmbientOcclusion.Evaluate"));

		const auto WithoutCloud = RenderOffscreen(false, false);
		Component->SetEnabled(true);
		RenderOffscreen(false, false);
		ExtraPolicy.PendingFeature = EScenePreparationPending::CloudComposite;
		EXPECT_EQ(*WithoutCloud, *CaptureOffscreen(false, false));
		EXPECT_FALSE(HasPass("Scene.VolumetricCloud"));
		ExtraPolicy = {};
		auto LocalHistory = Renderer.CreateViewState();
		HistoryId = LocalHistory.GetId();
		RenderOffscreen(false, false);
		ExtraPolicy.PendingFeature = EScenePreparationPending::CloudTemporal;
		CaptureOffscreen(false, false);
		EXPECT_TRUE(HasPass("Scene.VolumetricCloud"));
		EXPECT_EQ(GSceneCloudTelemetry.VolumetricCloud.VolumetricCloudTemporalDraws, 0u);
		ExtraPolicy = {};
		RenderOffscreen(false, false);
		EXPECT_EQ(GSceneCloudTelemetry.VolumetricCloud.VolumetricCloudTemporalDraws, 1u);
		HistoryId = {};
		LocalHistory.Reset();
		Component->SetEnabled(false);

		// Extend this receiver along camera depth so that its bounds cross cascade splits.
		auto OverlapTransform = Math::TranslationMatrix(FVector3{65, -15, 2510});
		OverlapTransform[1][0] = 1.5;
		FSceneInterfaceTestAccess::ReplacePrimitiveProxy(*Scene, FPrimitiveComponentId(10001),
			std::make_unique<FStaticMeshSceneProxy>(Geometry.get(),
				std::vector<FMaterialRenderProxyRef>{LitMaterial->GetRenderProxy()}), OverlapTransform);
		FlushRenderingCommands();
		using FMembership = std::array<std::vector<uint64>, 1 + DirectionalShadowCascadeCount>;
		FMembership Admitted;
		ExtraPolicy.ObserveAdmittedDraws = [&](const FSceneRenderPlan& Plan) {
			auto Capture = [](const FPreparedStaticMeshView& View) {
				std::vector<uint64> Ids;
				for (uint32 Index = 0; Index < View.GetNumSections(); ++Index)
					Ids.push_back(View.GetPrimitive(View.GetDraw(Index))->PrimitiveId.Value);
				return Ids;
			};
			Admitted = {};
			Admitted[0] = Capture(Plan.Receiver.StaticMeshes);
			if (Plan.DirectionalShadow)
				for (uint32 Cascade = 0; Cascade < Plan.DirectionalShadow->View.CascadeCount; ++Cascade)
					Admitted[1 + Cascade] = Capture(Plan.DirectionalShadow->StaticMeshes[Cascade]);
		};
		RenderOffscreen(false, false);
		const FMembership Ready = Admitted;
		const auto ReadyDraws = GSceneCloudTelemetry.GBuffer.GBufferStaticMeshSuccessfulDraws;
		const auto ReadyShadowDraws = GSceneCloudTelemetry.DirectionalShadow.ShadowSuccessfulDraws;
		constexpr uint64 PendingId = 10001;
		auto Expected = Ready;
		ASSERT_GT(std::erase(Expected[0], PendingId), 0u);
		ExtraPolicy.PendingPrimitive = PendingId;
		RenderOffscreen(false, false);
		EXPECT_EQ(Admitted, Expected);
		EXPECT_GT(GSceneCloudTelemetry.GBuffer.GBufferStaticMeshSuccessfulDraws, 0u);
		EXPECT_LT(GSceneCloudTelemetry.GBuffer.GBufferStaticMeshSuccessfulDraws, ReadyDraws);
		EXPECT_EQ(GSceneCloudTelemetry.DirectionalShadow.ShadowSuccessfulDraws, ReadyShadowDraws);
		ExtraPolicy.PendingPrimitive.reset();
		Expected = Ready;
		uint32 ParticipatingCascades = 0;
		for (uint32 Cascade = 0; Cascade < DirectionalShadowCascadeCount; ++Cascade)
			if (std::ranges::find(Ready[1 + Cascade], PendingId) != Ready[1 + Cascade].end())
			{
				++ParticipatingCascades;
				ExtraPolicy.PendingShadowCascade = Cascade;
			}
		ASSERT_GE(ParticipatingCascades, 2u);
		const uint32 TargetCascade = *ExtraPolicy.PendingShadowCascade;
		const auto Missing = std::erase(Expected[1 + TargetCascade], PendingId);
		ExtraPolicy.PendingShadowPrimitive = PendingId;
		const auto ShadowPreparation = FRenderResourcePreparation::Create();
		auto RenderShadowRequest = [&] {
			RenderOffscreen(false, false, EGroundTruthAmbientOcclusionQuality::HalfResolution,
				ERenderMode::Lit, ESceneRasterFailure::None, 96, 64, ERasterMode::Solid, ShadowPreparation);
		};
		RenderShadowRequest();
		EXPECT_EQ(ShadowPreparation.GetProgress().State, ERenderResourcePreparationState::Pending);
		EXPECT_EQ(Admitted, Expected);
		EXPECT_EQ(GSceneCloudTelemetry.GBuffer.GBufferStaticMeshSuccessfulDraws, ReadyDraws);
		EXPECT_EQ(GSceneCloudTelemetry.DirectionalShadow.ShadowSuccessfulDraws + Missing, ReadyShadowDraws);
		EXPECT_EQ(GSceneCloudTelemetry.DirectionalShadow.ShadowCascades[TargetCascade].WithheldPrimitives, 1u);

		// The same pending shadow cannot delay capture for a view without shadow demand.
		RenderOffscreen(false, false, EGroundTruthAmbientOcclusionQuality::HalfResolution, ERenderMode::Unlit);
		EXPECT_EQ(GSceneCloudTelemetry.DirectionalShadow.ShadowSceneTraversals, 0u);
		ExtraPolicy.PendingShadowPrimitive.reset();
		RenderShadowRequest();
		EXPECT_EQ(ShadowPreparation.GetProgress().State, ERenderResourcePreparationState::Ready);
		EXPECT_EQ(Admitted, Ready);
		EXPECT_EQ(GSceneCloudTelemetry.DirectionalShadow.ShadowSuccessfulDraws, ReadyShadowDraws);
		ExtraPolicy = {};
		if (GDynamicRHI->RHIGetCapabilities()->bSupportsNonSolidFill)
		{
			CaptureOffscreen(false, false, EGroundTruthAmbientOcclusionQuality::HalfResolution,
				ERenderMode::Lit, ESceneRasterFailure::None, 96, 64, ERasterMode::Wireframe);
			EXPECT_TRUE(HasPass("Scene.Forward"));
			EXPECT_GT(GSceneCloudTelemetry.StaticMesh.StaticMeshSuccessfulDraws, 0u);
			EXPECT_EQ(GSceneCloudTelemetry.DirectionalShadow.ShadowSceneTraversals, 1u);
		}

		if (GDynamicRHI->RHIGetCapabilities()->bSupportsIndirectDraw)
		{
			// Leave a hole in the resolved array while a full 64-member group survives.
			constexpr uint64 GroupStart = 12000;
			for (uint64 Index = 0; Index < 65; ++Index)
				FSceneInterfaceTestAccess::ReplacePrimitiveProxy(*Scene, FPrimitiveComponentId(GroupStart + Index),
					std::make_unique<FStaticMeshSceneProxy>(Geometry.get(), std::vector{LitMaterial->GetRenderProxy()}),
					Math::TranslationMatrix(FVector3{120.0 + Index, double(Index % 8) * 2.0, 2510.0}));
			FlushRenderingCommands();
			ExtraOptions.bEnableGPUCulling = true;
			RenderOffscreen(false, false);
			ExtraPolicy.PendingPrimitive = GroupStart + 32;
			ExtraOptions.bEnableGPUCulling = false;
			const auto Direct = RenderOffscreen(false, false);
			ExtraOptions.bEnableGPUCulling = true;
			EXPECT_EQ(*Direct, *RenderOffscreen(false, false));
			EXPECT_EQ(GSceneCloudTelemetry.StaticMesh.WithheldPrimitives, 1u);
			EXPECT_GT(GSceneCloudTelemetry.GBuffer.GPUCullingIndirectDraws, 0u);
		}

		// A failed required GBuffer prevents lighting and final scene publication.
		ExtraPolicy = {};
		ExtraOptions = {};
		EXPECT_TRUE(RenderOffscreen(false, true, EGroundTruthAmbientOcclusionQuality::HalfResolution,
			ERenderMode::Lit, ESceneRasterFailure::GBuffer)->empty());

		// Withholding just the receiver leaves its shadow casters in place. Rejecting
		// the same receiver during recording must light the identical remaining geometry.
		// The emissive receiver has one draw, separate from the lit indirect batch.
		constexpr uint64 EmissiveReceiver = 10002;
		ExtraOptions.bEnableDynamicInstancing = false;
		ExtraOptions.bEnableGPUCulling = GDynamicRHI->RHIGetCapabilities()->bSupportsIndirectDraw;
		ExtraPolicy.PendingPrimitive = EmissiveReceiver;
		const auto RemainingGeometry = RenderOffscreen(false, false);
		ExtraPolicy.PendingPrimitive.reset();
		ExtraPolicy.RejectGBufferPrimitive = EmissiveReceiver;
		FInstanceCullingCapture RejectedCulling;
		EXPECT_EQ(*RemainingGeometry, *RenderFrame(false, &RejectedCulling, false, false));
		EXPECT_EQ(GSceneCloudTelemetry.GBuffer.GBufferRejectedDraws, 1u);
		EXPECT_GT(GSceneCloudTelemetry.GBuffer.GBufferSuccessfulDraws, 0u);
		EXPECT_EQ(GSceneCloudTelemetry.Deferred.HybridDeferredEnabledViews, 1u);
		if (ExtraOptions.bEnableGPUCulling)
		{
			ASSERT_TRUE(RejectedCulling.PollVisibility);
			FGPUCullingVisibilityCounts Counts;
			EXPECT_EQ(RejectedCulling.PollVisibility(Counts), ERHIGPUReadbackState::Canceled);
		}

		ExtraPolicy = {};
		ExtraOptions = {};
		const auto OrdinaryColor = RenderOffscreen(false, false);
		for (const auto Mode : {EGBufferDebugMode::Emissive, EGBufferDebugMode::Material, EGBufferDebugMode::ModelData})
		{
			ExtraOptions.GBufferDebugMode = Mode;
			const auto DebugColor = CaptureOffscreen(false, false);
			const auto* Name = Mode == EGBufferDebugMode::Emissive ? "Scene.BasePassDebug" : "Scene.GBuffer.Debug";
			const auto& Capture = GraphCaptures.back();
			const auto Resource = std::ranges::find(Capture.Resources, Name, &FRDGResourceCapture::Name);
			const auto Consumer = std::ranges::find(Capture.Passes, "Scene.PostProcess", &FRDGPassCapture::Name);
			ASSERT_NE(Resource, Capture.Resources.end());
			ASSERT_NE(Consumer, Capture.Passes.end());
			EXPECT_TRUE(std::ranges::any_of(Capture.Parameters, [&](const auto& Use) {
				return Use.ResourceId == Resource->ResourceId && Use.PassDeclarationIndex == Consumer->DeclarationIndex
					&& Use.Use == ERDGUse::Read && Use.Access == ERHIAccess::GraphicsShaderRead;
			}));
			EXPECT_EQ(std::ranges::find(Capture.Resources, std::string(Name) + ".Result", &FRDGResourceCapture::Name), Capture.Resources.end());
			EXPECT_NE(*DebugColor, *OrdinaryColor);
			Tests::ExpectLivePass(Capture, Name);
			EXPECT_EQ(GSceneCloudTelemetry.GBuffer.GBufferDebugFailures, 0u);
			if (Mode == EGBufferDebugMode::ModelData)
			{
				for (size_t Pixel = 0; Pixel < DebugColor->size(); Pixel += 4)
				{
					ASSERT_GT((*DebugColor)[Pixel], (*DebugColor)[Pixel + 1]);
					ASSERT_EQ((*DebugColor)[Pixel], (*DebugColor)[Pixel + 2]);
				}
			}
			else
			{
				ExtraPolicy.bFailGBufferDebugUniform = true;
				EXPECT_EQ(*CaptureOffscreen(false, false), *OrdinaryColor);
				EXPECT_FALSE(HasPass("Scene.BasePassDebug"));
				EXPECT_FALSE(HasPass("Scene.GBuffer.Debug"));
				EXPECT_EQ(GSceneCloudTelemetry.GBuffer.GBufferDebugFailures, 1u);
				EXPECT_EQ(GSceneCloudTelemetry.GBuffer.GBufferDebugViews, 0u);
				ExtraPolicy.bFailGBufferDebugUniform = false;
			}
		}

		// Isolated AO visualization still records when another diagnostic owns the displayed output.
		ExtraOptions = {};
		const auto CheckIsolatedDisplayRead = [&GraphCaptures](bool bExpected) {
			const auto& Graph = GraphCaptures.back();
			const auto Target = std::ranges::find(Graph.Resources, "Scene.DeferredDirectionalLighting.Isolated", &FRDGResourceCapture::Name);
			const auto Display = std::ranges::find(Graph.Passes, "Scene.PostProcess", &FRDGPassCapture::Name);
			ASSERT_NE(Target, Graph.Resources.end());
			ASSERT_NE(Display, Graph.Passes.end());
			EXPECT_EQ(std::ranges::any_of(Graph.Parameters, [&](const auto& Use) {
				return Use.PassDeclarationIndex == Display->DeclarationIndex && Use.ResourceId == Target->ResourceId
					&& Use.Access == ERHIAccess::GraphicsShaderRead;
			}), bExpected);
		};
		const auto WithAO = RenderOffscreen(false, true);
		ExtraOptions.GroundTruthAmbientOcclusionDebugMode = EGroundTruthAmbientOcclusionDebugMode::Raw;
		const auto Isolated = CaptureOffscreen(false, true);
		ASSERT_NE(*Isolated, *WithAO);
		CheckIsolatedDisplayRead(true);
		ExtraPolicy.bFailGBufferDebugUniform = true;
		ExtraOptions.GBufferDebugMode = EGBufferDebugMode::Emissive;
		EXPECT_EQ(*RenderOffscreen(false, true), *Isolated);
		ExtraOptions.GBufferDebugMode = EGBufferDebugMode::Material;
		EXPECT_EQ(*CaptureOffscreen(false, true), *WithAO);
		CheckIsolatedDisplayRead(false);
		Tests::ExpectLivePass(GraphCaptures.back(), "Scene.DeferredDirectionalLighting");

		// Keep these cases after the existing numbered pixel baselines.
		ExtraPolicy = {};
		ExtraOptions = {};
		auto CloudHistoryOwner = Renderer.CreateViewState();
		HistoryId = CloudHistoryOwner.GetId();
		// Observe the committed generation while post-processing is recording, before the view returns.
		FSceneViewState* ObservedCloudState = nullptr;
		uint64 SequenceAtDisplay = 0;
		EnqueueRenderCommand("ObserveCloudHistoryAtDisplay", [&](FRHICommandListImmediate&) {
			ObservedCloudState = FSceneInterfaceTestAccess::FindViewState_RenderThread(*Scene, HistoryId);
			ASSERT_TRUE(ObservedCloudState);
		});
		FlushRenderingCommands();
		PreDisplay = [ObservedCloudState, &SequenceAtDisplay](FRDGBuilder& Graph, const FPreDisplayInputs&) {
			return Graph.AddPass(RDG_EVENT_NAME("Test.ObserveCloudHistory"), ERDGPassType::Graphics,
				Graph.AllocParameters<FCloudHistoryObservationParameters>(), [ObservedCloudState, &SequenceAtDisplay](FRHICommandListImmediate& Commands) {
					ASSERT_FALSE(Commands.IsInsideRenderPass());
					SequenceAtDisplay = ObservedCloudState->GetVolumetricCloudHistory().GetSuccessfulSequence();
				});
		};
		const auto RenderCloudFrame = [&](uint64 Sequence, bool bForceFragment = false, bool bCaptureGraph = false, FSceneViewStatistics* OutStatistics = nullptr) {
			SequenceAtDisplay = std::numeric_limits<uint64>::max();
			auto Pixels = RenderSubmission(OutStatistics, bCaptureGraph, nullptr, bForceFragment, false);
			EXPECT_EQ(SequenceAtDisplay, Sequence);
			EnqueueRenderCommand("CheckCloudCompositeHistory", [Sequence, ObservedCloudState](FRHICommandListImmediate&) {
				const auto& History = ObservedCloudState->GetVolumetricCloudHistory();
				EXPECT_FALSE(History.IsSubmissionActive());
				EXPECT_EQ(History.GetSuccessfulSequence(), Sequence);
				EXPECT_EQ(bool(History.CommittedTexture), Sequence != 0);
			});
			FlushRenderingCommands();
			return Pixels;
		};
		Component->SetEnabled(false);
		RenderCloudFrame(0);
		Component->SetEnabled(true);
		RenderCloudFrame(1);
		EXPECT_EQ(GSceneCloudTelemetry.VolumetricCloud.VolumetricCloudCompositeDraws, 1u);

		ExtraPolicy.PendingFeature = EScenePreparationPending::CloudComposite;
		const auto BaseColor = RenderCloudFrame(2, false, true);
		EXPECT_TRUE(HasPass("Scene.VolumetricCloudTemporal"));
		EXPECT_FALSE(HasPass("Scene.VolumetricCloud"));
		EXPECT_EQ(std::ranges::count(GraphCaptures.back().Resources, "Scene.VolumetricCloud.Composite", &FRDGResourceCapture::Name), 0);
		ExtraPolicy = {};
		ExtraPolicy.bOmitCloudSpatialDensity = true;
		EXPECT_EQ(*RenderCloudFrame(2, false, true, &ViewStatistics), *BaseColor);
		EXPECT_EQ(ViewStatistics.VolumetricCloud.Route, EVolumetricCloudExecutionRoute::None);
		EXPECT_FALSE(HasPass("Scene.VolumetricCloudTemporal"));
		EXPECT_FALSE(HasPass("Scene.VolumetricCloud"));
		EXPECT_EQ(std::ranges::count(GraphCaptures.back().Resources, "Scene.VolumetricCloud.Composite", &FRDGResourceCapture::Name), 0);
		ExtraPolicy = {};
		ExtraPolicy.bOmitCloudCompositeUniform = true;
		EXPECT_EQ(*RenderCloudFrame(3, false, true), *BaseColor);
		EXPECT_FALSE(HasPass("Scene.VolumetricCloud"));
		EXPECT_TRUE(HasPass("Scene.VolumetricCloudTemporal"));
		EXPECT_EQ(GSceneCloudTelemetry.VolumetricCloud.VolumetricCloudTemporalDraws, 1u);
		EXPECT_EQ(GSceneCloudTelemetry.VolumetricCloud.VolumetricCloudCompositeDraws, 0u);
		EXPECT_EQ(std::ranges::count(GraphCaptures.back().Resources, "Scene.VolumetricCloud.Composite", &FRDGResourceCapture::Name), 0);
		HistoryId = {};
		ExtraPolicy = {};
		ExtraOptions = {};
		const auto OrdinaryDisplay = CaptureOffscreen(false);
		EXPECT_FALSE(HasPass("Scene.DeferredDirectionalLighting"));
		ExtraOptions.GroundTruthAmbientOcclusionDebugMode = EGroundTruthAmbientOcclusionDebugMode::Raw;
		EXPECT_NE(*CaptureOffscreen(false), *OrdinaryDisplay);
		Tests::ExpectLivePass(GraphCaptures.back(), "Scene.DeferredDirectionalLighting");
		ExtraPolicy.bOmitIsolatedLightingUniform = true;
		EXPECT_EQ(*CaptureOffscreen(false), *OrdinaryDisplay);
		EXPECT_FALSE(HasPass("Scene.DeferredDirectionalLighting"));
		EXPECT_EQ(std::ranges::count(GraphCaptures.back().Resources, "Scene.DeferredDirectionalLighting.Isolated", &FRDGResourceCapture::Name), 0);
		EXPECT_EQ(GSceneCloudTelemetry.Deferred.DeferredDirectionalPassFailures, 1u);
		// Append temporal failure evidence after the existing numbered outputs.
		HistoryId = CloudHistoryOwner.GetId();
		ExtraOptions = {};
		ExtraPolicy = {};
		FTextureRHIRef Committed;
		EnqueueRenderCommand("RememberCloudHistory", [&](FRHICommandListImmediate&) {
			Committed = ObservedCloudState->GetVolumetricCloudHistory().CommittedTexture;
		});
		FlushRenderingCommands();
		ExtraPolicy.PendingFeature = EScenePreparationPending::CloudTemporal;
		const auto SpatialOnly = RenderCloudFrame(3, false, true);
		Tests::ExpectPassRoute(GraphCaptures.back(), "Scene.VolumetricCloudSpatial", ERDGPassType::Compute);
		constexpr auto SpatialName = "Scene.VolumetricCloud.Compute";
		EXPECT_TRUE(HasUse("Scene.VolumetricCloud", SpatialName, ERDGUse::Read));
		EXPECT_FALSE(HasUse("Scene.VolumetricCloud", "Scene.CloudHistoryCandidate", ERDGUse::Read));
		EXPECT_EQ(GSceneCloudTelemetry.VolumetricCloud.VolumetricCloudTemporalDraws, 0u);
		ExtraPolicy = {};
		ExtraPolicy.bOmitCloudTemporalUniform = true;
		EXPECT_EQ(*RenderCloudFrame(3, false, true), *SpatialOnly);
		EXPECT_FALSE(HasPass("Scene.VolumetricCloudTemporal"));
		EXPECT_EQ(std::ranges::count(GraphCaptures.back().Resources, "Scene.CloudHistoryCandidate", &FRDGResourceCapture::Name), 0);
		EXPECT_EQ(GSceneCloudTelemetry.VolumetricCloud.VolumetricCloudCompositeDraws, 1u);
		EnqueueRenderCommand("CheckFailedCloudHistory", [&](FRHICommandListImmediate&) {
			EXPECT_EQ(ObservedCloudState->GetVolumetricCloudHistory().CommittedTexture, Committed);
			Committed = nullptr;
		});
		FlushRenderingCommands();
		ExtraPolicy = {};
		const auto Reconstructed = RenderCloudFrame(4);
		EXPECT_NE(*Reconstructed, *SpatialOnly);
		EXPECT_EQ(GSceneCloudTelemetry.VolumetricCloud.VolumetricCloudTemporalDraws, 1u);
		ExtraPolicy.bOmitCloudSpatialUniform = true;
		for (const bool bForceFragment : {false, true})
		{
			EXPECT_EQ(*RenderCloudFrame(4, bForceFragment, true), *BaseColor);
			for (const auto* Name : {"Scene.VolumetricCloudSpatial", "Scene.VolumetricCloudTemporal", "Scene.VolumetricCloud"})
				EXPECT_FALSE(HasPass(Name)) << Name;
			const auto& Cloud = GSceneCloudTelemetry.VolumetricCloud;
			EXPECT_EQ(Cloud.VolumetricCloudDisabledViews, 1u);
			EXPECT_EQ(Cloud.VolumetricCloudDispatches + Cloud.VolumetricCloudDraws, 0u);
		}
		ExtraPolicy = {};
		for (const auto Failure : {ESceneRasterFailure::ProductionDeferred, ESceneRasterFailure::HybridBootstrap})
		{
			SequenceAtDisplay = std::numeric_limits<uint64>::max();
			CaptureOffscreen(false, false, EGroundTruthAmbientOcclusionQuality::HalfResolution, ERenderMode::Lit,
				Failure);
			EXPECT_FALSE(HasPass("Scene.PostProcess"));
			EXPECT_FALSE(HasPass("Scene.VolumetricCloudTemporal"));
			EXPECT_FALSE(HasPass("Scene.VolumetricCloud"));
			EXPECT_EQ(std::ranges::count(GraphCaptures.back().Resources, "Scene.CloudHistoryCandidate", &FRDGResourceCapture::Name), 0);
			EXPECT_EQ(SequenceAtDisplay, std::numeric_limits<uint64>::max());
			EnqueueRenderCommand("CheckCloudHistoryAfterBaseFailure", [ObservedCloudState](FRHICommandListImmediate&) {
				const auto& History = ObservedCloudState->GetVolumetricCloudHistory();
				EXPECT_EQ(History.GetSuccessfulSequence(), 4u);
				EXPECT_FALSE(History.IsSubmissionActive());
			});
			FlushRenderingCommands();
		}
		PreDisplay = {};
		HistoryId = {};
		CloudHistoryOwner.Reset();
		Viewport = nullptr;
		Component->UnregisterComponent();
		Engine.SetWorld(nullptr);
		Engine.ResetScene();
		GEngine = nullptr;
		RemoveFromRoot(LitMaterial);
		RemoveFromRoot(UnlitMaterial);
		RemoveFromRoot(MaskedMaterial);
		RemoveFromRoot(TranslucentMaterial);
		MarkObjectHierarchyAsGarbage(LitMaterial);
		MarkObjectHierarchyAsGarbage(UnlitMaterial);
		MarkObjectHierarchyAsGarbage(MaskedMaterial);
		MarkObjectHierarchyAsGarbage(TranslucentMaterial);
		MarkObjectHierarchyAsGarbage(World);
		MarkAsGarbage(BaseAsset);
		MarkAsGarbage(DetailAsset);
		CollectGarbage(Durin::EObjectFlags::Standalone);
		FlushRenderingCommands();
		EnqueueRenderCommand("SceneCloudRender", [&](FRHICommandListImmediate&) { Geometry->ReleaseResources(); });
		FlushRenderingCommands();
		RendererLifecycle.Shutdown();
		FlushRenderingCommands();
		ShutdownRenderingThread();
		FRHICommandListImmediate::Get().SwitchPipeline(ERHIPipeline::None);
		RHIExit();
		if (bPresentation)
		{
			GApp = nullptr;
			Window.reset();
			ShutdownApplicationCore();
		}
	}
} // namespace Durin
