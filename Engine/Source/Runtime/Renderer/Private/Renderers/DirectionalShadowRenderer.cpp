#include "Renderers/DirectionalShadowRenderer.h"
#include "Renderers/RenderStageTimings.h"

#include "RenderPipelineCreation.h"
#include "RenderResourceCreation.h"
#include "Renderers/DirectionalShadowView.h"
#include "Renderers/SceneRenderPlan.h"
#include "Renderers/RendererResourceDiagnostics.h"
#include "Renderers/StaticMeshRenderer.h"
#include "Resources/RendererResourceCoordinator.h"

#include "RHI.h"
#include "RHICommandList.h"
#include "RenderingThread.h"
#include "SceneInfo.h"

namespace Durin
{
	namespace
	{
		std::atomic<FShadowDepthTimingQuerySink> GShadowDepthTimingQuerySink = nullptr;
		std::atomic<FShadowDepthCaptureSink> GShadowDepthCaptureSink = nullptr;
	}

	struct FDirectionalShadowRenderer::FState
	{
		struct FResources
		{
			FTextureRHIRef Target;
			FTextureViewRHIRef SampledView;
			std::shared_ptr<FRHITextureViewCache> Views = std::make_shared<FRHITextureViewCache>();
			FSamplerRHIRef Sampler;
		};

		TRenderResourceCreationSlot<FResources> Resources{
			ERenderResourceGenerationDependency::Device
				| ERenderResourceGenerationDependency::Manual};
		uint32 Resolution = 0;
	};

	auto SetShadowDepthTimingQuerySink(FShadowDepthTimingQuerySink Sink) -> void
	{
		GShadowDepthTimingQuerySink.store(Sink, std::memory_order_release);
	}

	auto SetShadowDepthCaptureSink(FShadowDepthCaptureSink Sink) -> void
	{
		GShadowDepthCaptureSink.store(Sink, std::memory_order_release);
	}

	auto GetShadowDepthTimingQuerySink() -> FShadowDepthTimingQuerySink
	{
		return GShadowDepthTimingQuerySink.load(std::memory_order_acquire);
	}

	FDirectionalShadowRenderer::FDirectionalShadowRenderer(
		FRendererResourceCoordinator& InCoordinator)
		: Coordinator(InCoordinator), State(std::make_unique<FState>())
	{
	}

	FDirectionalShadowRenderer::~FDirectionalShadowRenderer() = default;

	auto FDirectionalShadowRenderer::PrepareResources_RenderThread(FRHICommandListImmediate& CommandList, FScene* Scene,
		FStaticMeshRenderer& StaticMeshes, const FPreparedDirectionalShadow& Shadow,
		FResolvedDirectionalShadow& ResolvedShadow, FViewRenderTelemetry& Telemetry,
		FStaticMeshSectionResourceContext& ResourceContext, bool bPrepareOnly) -> bool
	{
		check(IsInRenderingThread());
		check(!CommandList.IsInsideRenderPass());
		RendererPrivate::FRenderStageTimings Timings(false, "DirectionalShadow",
			GRenderFrameCounterRenderThread <= 5 ? 0.0 : 20.0);
		Timings.Next("TargetResources");
		const auto PreparationStart = std::chrono::steady_clock::now();
		struct FPreparationTimingScope
		{
			std::chrono::steady_clock::time_point Start;
			uint64& Nanoseconds;
			~FPreparationTimingScope()
			{
				Nanoseconds = static_cast<uint64>(std::chrono::duration_cast<
					std::chrono::nanoseconds>(
						std::chrono::steady_clock::now() - Start).count());
			}
		} PreparationTimingScope{
			PreparationStart, Telemetry.DirectionalShadow.ShadowResourcePreparationNanoseconds};
		using FResult = TRenderResourceCreateResult<FState::FResources>;
		ResolvedShadow.bEnabled = false;
		if (!Shadow.View.bEnabled) return true;
		const uint32 Resolution = Shadow.View.Resolution;
		if (State->Resolution != Resolution)
		{
			State->Resources.Reset();
			State->Resolution = Resolution;
		}
		FState::FResources* Resources = State->Resources.Resolve(
			Coordinator.GetGeneration_RenderThread(),
			[&CommandList, Resolution]() -> FResult {
				FState::FResources Candidate;
				FRHITextureCreateDesc Desc = FRHITextureCreateDesc::Create2DArray(
					"DirectionalShadowDepthArray")
					.SetExtent(Resolution, Resolution)
					.SetArraySize(DirectionalShadowCascadeCount)
					.SetFormat(EPixelFormat::D32)
					.SetFlags(ETextureCreateFlags::DepthStencilTargetable
						| ETextureCreateFlags::ShaderResource)
					.SetClearValue(FClearValueBinding(1.0f, 0u));
				Candidate.Target = GDynamicRHI != nullptr
					? GDynamicRHI->RHICreateTexture(CommandList, Desc) : nullptr;
				bool bDepthViewsReady = false;
				if (Candidate.Target != nullptr)
				{
					Candidate.SampledView = Candidate.Views->GetOrCreate(
						Candidate.Target,
						MakeDefaultTextureViewDesc(
							*Candidate.Target, ERHITextureViewUsage::Sampled));
					bDepthViewsReady = true;
					for (uint32 Layer = 0; Layer < DirectionalShadowCascadeCount; ++Layer)
					{
						FRHITextureViewDesc Attachment = MakeDefaultTextureViewDesc(
							*Candidate.Target,
							ERHITextureViewUsage::DepthStencilAttachment);
						Attachment.Range.FirstArrayLayer = Layer;
						if (!Candidate.Views->GetOrCreate(Candidate.Target, Attachment))
						{
							bDepthViewsReady = false;
							break;
						}
					}
				}
				Candidate.Sampler = RHICreateSampler(
					MakeDirectionalShadowSamplerDesc());

				if (!bDepthViewsReady || !Candidate.SampledView || !Candidate.Sampler)
					return FResult::Failure(MakeRendererResourceCreateError(
						ERenderResourceCreateErrorCategory::RHIResource, "DirectionalShadow", "Cascade depth array",
						ERenderResourceCreateErrorReason::Unspecified,
						ERenderResourceGenerationDependency::Device | ERenderResourceGenerationDependency::Manual));

				const std::array InitialTransition{FRHITextureTransition::Whole(
					Candidate.Target, ERHIAccess::Discard,
					ERHIAccess::GraphicsShaderRead)};
				CommandList.TransitionTextures(InitialTransition);
				return FResult::Success(std::move(Candidate));
			}, ReportRendererResourceCreateDiagnostic);
		++Telemetry.DirectionalShadow.ShadowResourceAttempts;
		if (Resources == nullptr)
		{
			++Telemetry.DirectionalShadow.ShadowResourceFailures;
			return false;
		}
		++Telemetry.DirectionalShadow.ShadowResourceSuccesses;
		Telemetry.DirectionalShadow.ShadowTargetLogicalBytes =
			static_cast<uint64>(Resolution) * Resolution * sizeof(float) * DirectionalShadowCascadeCount;
		Telemetry.DirectionalShadow.ShadowTargetBackendBytes = static_cast<size_t>(
			Resources->Target->GetBackendAllocationBytes());

		bool bCanRender = true;
		bool bComplete = true;
		for (uint32 Cascade = 0; Cascade < Shadow.View.CascadeCount; ++Cascade)
		{
			const auto& PreparedMeshes = Shadow.StaticMeshes[Cascade];
			auto& ResolvedMeshes = ResolvedShadow.StaticMeshes[Cascade];
			Timings.Next("CascadeGeometry");
			const auto Geometry = StaticMeshes.PrepareShadowResources_RenderThread(CommandList, PreparedMeshes, ResolvedMeshes, &ResourceContext);
			bComplete &= !PreparedMeshes.HasResourceFailure() && bool(Geometry);
			if (PreparedMeshes.bPreparationFailed) bCanRender = false;
			if (!bCanRender) continue;

			Timings.Next("CascadeCommands");
			const auto& CasterView = Shadow.View.Cascades[Cascade].CasterView;
			const auto Result = bPrepareOnly
				? StaticMeshes.CheckDrawCommands_RenderThread(CommandList, Scene, CasterView, PreparedMeshes, ResolvedMeshes)
				: StaticMeshes.BindDrawCommands_RenderThread(CommandList, Scene, CasterView, PreparedMeshes, ResolvedMeshes,
					FStaticMeshRenderer::EGPUSceneBindingSource::RenderGraph);
			bComplete &= Result.IsComplete();
			bCanRender = Result.Uniforms != FStaticMeshRenderer::EUniformPreparation::Failed;
		}
		if (!bCanRender) ++Telemetry.DirectionalShadow.ShadowPreparationFailures;
		ResolvedShadow.bEnabled = bCanRender;
		return bComplete;
	}

	auto FDirectionalShadowRenderer::Complete_RenderThread(FRHICommandListImmediate& Commands,
		FRHITexture* Target, std::span<const FStaticMeshRenderObservations> Counts,
		FResolvedDirectionalShadow& ResolvedShadow, FViewRenderTelemetry& Telemetry) -> void
	{
		check(IsInRenderingThread());
		for (uint32 CascadeIndex = 0; CascadeIndex < Counts.size(); ++CascadeIndex)
		{
			Telemetry.DirectionalShadow.ShadowWorkerRecordingChunks += Counts[CascadeIndex].bRecordedOnWorker;
			auto& Observations = ResolvedShadow.StaticMeshes[CascadeIndex].Observations;
			Observations.AttemptedDraws += Counts[CascadeIndex].AttemptedDraws;
			Observations.SuccessfulDraws += Counts[CascadeIndex].SuccessfulDraws;
			Observations.RejectedDraws += Counts[CascadeIndex].RejectedDraws;
			Telemetry.DirectionalShadow.ShadowNativeDrawSubmissions += Counts[CascadeIndex].NativeDrawSubmissions;
			Telemetry.DirectionalShadow.ShadowPrimitiveUniformUploads += Observations.PrimitiveUniformUploads;
			Telemetry.DirectionalShadow.ShadowPrimitiveUniformReuses += Observations.PrimitiveUniformReuses;
			Telemetry.DirectionalShadow.ShadowPersistentCommandHits += Observations.PersistentCommandHits;
			Telemetry.DirectionalShadow.ShadowPersistentCommandMisses += Observations.PersistentCommandMisses;
			auto& CascadeTelemetry = Telemetry.DirectionalShadow.ShadowCascades[CascadeIndex];
			CascadeTelemetry.AttemptedDraws =
				ResolvedShadow.StaticMeshes[CascadeIndex].Observations.AttemptedDraws;
			CascadeTelemetry.SuccessfulDraws =
				ResolvedShadow.StaticMeshes[CascadeIndex].Observations.SuccessfulDraws;
			CascadeTelemetry.RejectedDraws =
				CascadeTelemetry.AttemptedDraws
					- CascadeTelemetry.SuccessfulDraws;
			Telemetry.DirectionalShadow.ShadowAttemptedDraws += CascadeTelemetry.AttemptedDraws;
			Telemetry.DirectionalShadow.ShadowSuccessfulDraws += CascadeTelemetry.SuccessfulDraws;
		}
		if (const auto Capture = GShadowDepthCaptureSink.load(std::memory_order_acquire))
			Capture(Commands, Target, static_cast<uint32>(Counts.size()));
		Telemetry.DirectionalShadow.ShadowRejectedDraws =
			Telemetry.DirectionalShadow.ShadowAttemptedDraws
				- Telemetry.DirectionalShadow.ShadowSuccessfulDraws;
	}

	auto FDirectionalShadowRenderer::GetViewCache_RenderThread() const -> std::shared_ptr<FRHITextureViewCache>
	{
		const auto* Resources = State->Resources.GetPayload();
		return Resources ? Resources->Views : nullptr;
	}

	auto FDirectionalShadowRenderer::GetTexture_RenderThread() const
		-> FRHITexture*
	{
		const FState::FResources* Resources = State->Resources.GetPayload();
		return Resources != nullptr ? Resources->Target.GetReference() : nullptr;
	}

	auto FDirectionalShadowRenderer::GetSampledView_RenderThread() const
		-> FRHITextureView*
	{
		const FState::FResources* Resources = State->Resources.GetPayload();
		return Resources != nullptr ? Resources->SampledView.GetReference() : nullptr;
	}

	auto FDirectionalShadowRenderer::GetSampler_RenderThread() const
		-> FRHISampler*
	{
		const FState::FResources* Resources = State->Resources.GetPayload();
		return Resources != nullptr ? Resources->Sampler.GetReference() : nullptr;
	}

	auto FDirectionalShadowRenderer::ReleaseResources_RenderThread() -> void
	{
		State->Resources.Reset();
	}
}
