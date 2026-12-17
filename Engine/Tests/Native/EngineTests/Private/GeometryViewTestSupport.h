#pragma once

#include "CoreMinimal.h"
#include "MeshShaderEnvironment.h"
#include "GeometryDepthCaptureTestSupport.h"
#include "Misc/FileHelper.h"
#include "NativeTestSupport.h"
#include "ShaderBuild/ShaderPaths.h"
#include "PreDisplayReadbackTestSupport.h"
#include "Modules/ModuleTestSupport.h"
#include "RenderPipelineCreation.h"
#include "RenderResourceCreation.h"
#include "RendererModule.h"
#include "Renderers/InstanceCulling.h"
#include "Renderers/ViewRenderTelemetry.h"
#include "RenderingThread.h"
#include "RHIGlobals.h"
#include "SceneView.h"
#include "StaticMesh/StaticMeshResources.h"
#include "../../SceneViewWarmup.h"

namespace Durin::Tests
{
	class FGeometryDepthEnvironment : public FMeshShaderEnvironment
	{
	public:
		auto SetUp() -> void override
		{
			const auto Root = Testing::CreateTestFixtureDirectory("GeometryQualification");
			std::filesystem::create_directories(Root / "Source");
			ASSERT_TRUE(FFileHelper::SaveArrayToFile(
				std::as_bytes(std::span(DepthCaptureSource)), Root / "Source/Depth.slang"));
			FShaderPaths::RegisterMountPoint("/GeometryQualification/",
				(Root / "Source").generic_string(), (Root / "Cache").generic_string());
			FMeshShaderEnvironment::SetUp();
			ASSERT_TRUE(PrepareGeometryDepthCaptureShadersSync());
		}

		auto TearDown() -> void override
		{
			GeometryDepthCaptureOutput = {};
			FMeshShaderEnvironment::TearDown();
		}
	};
}

namespace
{
	// Every preparation pump owns a complete frame, including early Pending exits.
	class FGeometryQualificationFrame final
	{
	public:
		explicit FGeometryQualificationFrame(Durin::FRHICommandListImmediate& InCommands) : Commands(InCommands)
		{
			++Durin::GRenderFrameCounterRenderThread;
			Commands.GetExecutor().SubmitBeginFrame();
		}
		~FGeometryQualificationFrame()
		{
			Durin::SetViewRenderTelemetrySink(nullptr);
			Commands.GetExecutor().SubmitEndFrame();
		}
	private:
		Durin::FRHICommandListImmediate& Commands;
	};

	auto WaitForRenderCommand(Durin::ERenderCommandFenceMode Mode) -> void
	{
		Durin::FRenderCommandFence Fence;
		Fence.BeginFence(Mode);
		Fence.Wait();
	}

	auto PollGeometryTimings() -> void
	{
		using namespace Durin;
		// Vulkan resolves timestamp queries when it collects completed submissions.
		EnqueueRenderCommand("PollGeometryTimings", [](FRHICommandListImmediate&) {
			GDynamicRHI->RHICollectCompletedResources();
		});
		WaitForRenderCommand(ERenderCommandFenceMode::RenderThread);
	}

	auto ReadVisibilityCounts(const Durin::FInstanceCullingCapture& Capture)
		-> std::optional<Durin::FGPUCullingVisibilityCounts>
	{
		using namespace Durin;
		if (!Capture.PollVisibility) return {};
		FGPUCullingVisibilityCounts Counts;
		auto State = Capture.PollVisibility(Counts);
		for (uint32 Poll = 0; State == ERHIGPUReadbackState::Pending && Poll < 128; ++Poll)
		{
			EnqueueRenderCommand("PollGeometryVisibility", [](FRHICommandListImmediate& Commands) {
				Commands.PollReadbacks();
			});
			WaitForRenderCommand(ERenderCommandFenceMode::RHIThread);
			State = Capture.PollVisibility(Counts);
		}
		EXPECT_EQ(State, ERHIGPUReadbackState::Ready);
		if (State == ERHIGPUReadbackState::Ready) return Counts;
		return {};
	}

	class FGeometryRendererCleanup final
	{
	public:
		explicit FGeometryRendererCleanup(Durin::FModuleTestHarness& InLifecycle) : Lifecycle(InLifecycle) {}
		~FGeometryRendererCleanup()
		{
			Durin::FlushRenderingCommands();
			Lifecycle.Shutdown();
			Durin::FlushRenderingCommands();
			Durin::ShutdownRenderingThread();
			Durin::RHIExit();
		}
	private:
		Durin::FModuleTestHarness& Lifecycle;
	};

	auto MakeGeometryTestView(const Durin::FSceneViewInitOptions& Options) -> Durin::FSceneView
	{
		Durin::FSceneView View(Options);
		View.SetViewRectangle(Options.UnconstrainedViewRect);
		return View;
	}

	auto CaptureFirstShadowCascade(Durin::Tests::FPassCapture& Reads, Durin::FByteBuffer& Pixels) -> void
	{
		Reads.TextureCaptures.push_back({"Scene.DirectionalShadow", 0, true,
			[&Pixels](Durin::FRDGBuilder& Graph, const Durin::FRDGTextureParameter& Depth, uint32) {
				ASSERT_EQ(Depth.Range.FirstArrayLayer, 0u);
				ASSERT_EQ(Depth.Range.NumArrayLayers, 1u);
				Durin::Tests::AddDepthReadbackPass(Graph, Depth.Texture, Pixels);
			}});
	}

	struct FGeometryViewCapture
	{
		Durin::FSceneViewRenderOptions Options{};
		uint64* WarmupNanoseconds = nullptr;
		uint64* RecordingNanoseconds = nullptr;
		Durin::FSceneViewStatistics* Statistics = nullptr;
		const Durin::Tests::FPassCapture* Readbacks = nullptr;
		Durin::FInstanceCullingCapture* CullingCapture = nullptr;
		Durin::FRDGCapture* OutGraph = nullptr;
		// Stateless pixel checks can observe the first ready draw. Timed and history-sensitive views warm up separately.
		bool bCaptureFirstReadyFrame = false;
	};

	struct FReleaseMesh
	{
		Durin::FStaticMeshRenderData& Data;
		~FReleaseMesh()
		{
			Durin::EnqueueRenderCommand("ReleasePreparedStaticMeshResources", [this](Durin::FRHICommandListImmediate&) { Data.ReleaseResources(); });
			Durin::FlushRenderingCommands();
		}
	};

	auto RenderPreparedGeometryView(Durin::FRendererModule& Renderer, Durin::FSceneInterface& Scene,
		const Durin::FSceneViewInitOptions& View, const Durin::FRHITextureCreateDesc& TargetDesc,
		const std::function<void()>& BeforeDraw = {},
		const std::function<void(Durin::FRHICommandListImmediate&, Durin::FRHITexture*)>& AfterDraw = {},
		const FGeometryViewCapture& Capture = {}) -> Durin::ERenderViewResult
	{
		using namespace Durin;
		if (Capture.WarmupNanoseconds) *Capture.WarmupNanoseconds = 0;
		if (Capture.RecordingNanoseconds) *Capture.RecordingNanoseconds = 0;
		FTextureRHIRef PendingTarget;
		auto Result = ERenderViewResult::RendererResourcesPending;
		const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
		do
		{
			EnqueueRenderCommand("CapturePreparedStaticMeshView", [&](FRHICommandListImmediate& Commands) {
				auto Target = std::move(PendingTarget);
				FGeometryQualificationFrame Frame(Commands);
				if (!Target) Target = GDynamicRHI->RHICreateTexture(Commands, TargetDesc);
				if (!Target) { Result = ERenderViewResult::RendererResourcesUnavailable; return; }
				FSceneViewFamily Family(&Scene, View, Capture.Options);
				Family.StatisticsScope = Capture.Statistics ? EViewStatisticsScope::PrimaryView : EViewStatisticsScope::None;
				FRenderResourceAttemptState Preparation;
				std::optional<FRenderPipelinePreparationScope> Resources;
				if (Capture.bCaptureFirstReadyFrame)
				{
					ASSERT_FALSE(View.ViewState.IsValid());
					Resources.emplace(Preparation, FRenderResourceGeneration{});
				}
				else
				{
					const auto Start = std::chrono::steady_clock::now();
					const auto State = Durin::Tests::WarmupView(Renderer, Commands, Family, Target);
					if (Capture.WarmupNanoseconds) *Capture.WarmupNanoseconds += static_cast<uint64>(
						std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - Start).count());
					if (State == ERenderViewResult::RendererResourcesPending)
					{
						PendingTarget = std::move(Target);
						return;
					}
					if (State != ERenderViewResult::Success)
					{ Result = ERenderViewResult::RendererResourcesUnavailable; return; }
				}
				if (BeforeDraw) BeforeDraw();
				if (Capture.Readbacks) Capture.Readbacks->AttachTo(Family);
				if (testing::Test::HasFatalFailure())
				{ Result = ERenderViewResult::RendererResourcesUnavailable; return; }
				Family.bCaptureGraph = Capture.CullingCapture || Capture.OutGraph;
				const auto RecordingStart = std::chrono::steady_clock::now();
				const auto Outcome = Renderer.RenderViewFamily_RenderThread(Commands, Family, Target);
				Result = Outcome.Result;
				if (Resources && Resources->HasPending() && Result != ERenderViewResult::InvalidOutput)
				{
					Result = ERenderViewResult::RendererResourcesPending;
					PendingTarget = std::move(Target);
					return;
				}
				if (Capture.OutGraph && Result == ERenderViewResult::Success)
				{
					ASSERT_TRUE(Outcome.GraphCapture);
					*Capture.OutGraph = *Outcome.GraphCapture;
				}
				if (Capture.CullingCapture) *Capture.CullingCapture = Outcome.InstanceCulling;
				if (Capture.Statistics && Result == ERenderViewResult::Success)
				{
					ASSERT_EQ(Outcome.PerViewStatistics.size(), 1u);
					*Capture.Statistics = Outcome.PerViewStatistics.front();
				}
				if (Capture.RecordingNanoseconds) *Capture.RecordingNanoseconds += static_cast<uint64>(std::chrono::duration_cast<std::chrono::nanoseconds>(
					std::chrono::steady_clock::now() - RecordingStart).count());
				if (Result == ERenderViewResult::Success && AfterDraw) AfterDraw(Commands, Target);
			});
			FlushRenderingCommands();
			if (Result != ERenderViewResult::RendererResourcesPending || testing::Test::HasFatalFailure()) break;
			// Only the host yields between frames; the render thread never joins Shader work.
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		} while (std::chrono::steady_clock::now() < Deadline);
		if (Result == ERenderViewResult::RendererResourcesPending)
		{
			EnqueueRenderCommand("CancelPreparedStaticMeshView", [&](FRHICommandListImmediate&) {
				PendingTarget = {};
			});
			FlushRenderingCommands();
		}
		return Result;
	}
}
