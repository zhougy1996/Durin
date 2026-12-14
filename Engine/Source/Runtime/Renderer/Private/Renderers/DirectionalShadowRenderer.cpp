#include "Renderers/DirectionalShadowRenderer.h"
#include "RHITransition.h"
#include "Renderers/ViewRenderTelemetry.h"
#include "Renderers/RenderStageTimings.h"

#include "RenderPipelineCreation.h"
#include "RenderResourceCreation.h"
#include "Renderers/DirectionalShadowView.h"
#include "Renderers/SceneRenderPlan.h"
#include "Renderers/ViewInfo.h"
#include "Renderers/RendererResourceDiagnostics.h"
#include "Renderers/StaticMeshRenderer.h"
#include "Resources/RendererResourceCoordinator.h"

#include "RHI.h"
#include "RHICommandList.h"
#include "RenderingThread.h"
#include "SceneInfo.h"

namespace Durin
{
	struct FDirectionalShadowRenderer::FSlot
	{
		size_t LightIndex;
		uint32 Resolution;
		uint32 Layers;
		TRenderResourceCreationSlot<FDirectionalShadowTarget> Resources{
			ERenderResourceGenerationDependency::Device | ERenderResourceGenerationDependency::Manual};

		bool Matches(size_t Index, const FPreparedDirectionalShadowView& View) const
		{
			return LightIndex == Index && Resolution == View.Resolution && Layers == View.CascadeCount;
		}
	};

	FDirectionalShadowRenderer::FDirectionalShadowRenderer(
		FRendererResourceCoordinator& InCoordinator)
		: Coordinator(InCoordinator)
	{
	}

	FDirectionalShadowRenderer::~FDirectionalShadowRenderer() = default;

	auto FDirectionalShadowRenderer::Trim_RenderThread(std::span<const FViewInfo> Views) -> void
	{
		check(IsInRenderingThread());
		std::erase_if(Slots, [&](const FSlot& Slot) {
			return std::ranges::none_of(Views, [&](const FViewInfo& View) {
				const auto& Plan = View.Logical.PreparedView;
				return Plan && Slot.LightIndex < Plan->DirectionalShadows.size()
					&& Slot.Matches(Slot.LightIndex, Plan->DirectionalShadows[Slot.LightIndex].View);
			});
		});
	}

	auto FDirectionalShadowRenderer::PrepareResources_RenderThread(FRHICommandListImmediate& CommandList, FScene* Scene,
		FStaticMeshRenderer& StaticMeshes, size_t LightIndex, const FPreparedDirectionalShadow& Shadow,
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
				Nanoseconds += static_cast<uint64>(std::chrono::duration_cast<
					std::chrono::nanoseconds>(
						std::chrono::steady_clock::now() - Start).count());
			}
		} PreparationTimingScope{
			PreparationStart, Telemetry.DirectionalShadow.ShadowResourcePreparationNanoseconds};
		using FResult = TRenderResourceCreateResult<FDirectionalShadowTarget>;
		ResolvedShadow.Target = {};
		if (!Shadow.View.bEnabled) return true;
		const uint32 Resolution = Shadow.View.Resolution;
		const uint32 Layers = Shadow.View.CascadeCount;
		const auto It = std::ranges::find_if(Slots, [&](const FSlot& Slot) { return Slot.Matches(LightIndex, Shadow.View); });
		auto& Slot = It == Slots.end() ? Slots.emplace_back(FSlot{LightIndex, Resolution, Layers}) : *It;
		const auto* Resources = Slot.Resources.Resolve(
			Coordinator.GetGeneration_RenderThread(),
			[&CommandList, Resolution, Layers]() -> FResult {
				FDirectionalShadowTarget Candidate;
				Candidate.Views = std::make_shared<FRHITextureViewCache>();
				FRHITextureCreateDesc Desc = FRHITextureCreateDesc::Create2DArray(
					"DirectionalShadowDepthArray")
					.SetExtent(Resolution, Resolution)
					.SetArraySize(Layers)
					.SetFormat(EPixelFormat::D32)
					.SetFlags(ETextureCreateFlags::DepthStencilTargetable
						| ETextureCreateFlags::ShaderResource)
					.SetClearValue(FClearValueBinding(1.0f, 0u));
				const auto Failure = [] {
					return FResult::Failure(MakeRendererResourceCreateError(
						ERenderResourceCreateErrorCategory::RHIResource, "DirectionalShadow", "Cascade depth array",
						ERenderResourceCreateErrorReason::Unspecified,
						ERenderResourceGenerationDependency::Device | ERenderResourceGenerationDependency::Manual));
				};
				Candidate.Depth = GDynamicRHI->RHICreateTexture(CommandList, Desc);
				if (!Candidate.Depth) return Failure();
				// Metal can reject a sampled view even when the texture was created.
				const auto Sampled = MakeDefaultTextureViewDesc(*Candidate.Depth, ERHITextureViewUsage::Sampled);
				if (!Candidate.Views->GetOrCreate(Candidate.Depth, Sampled)) return Failure();

				auto Attachment = MakeDefaultTextureViewDesc(*Candidate.Depth, ERHITextureViewUsage::DepthStencilAttachment);
				for (uint32 Layer = 0; Layer < Layers; ++Layer)
				{
					Attachment.Range.FirstArrayLayer = Layer;
					if (!Candidate.Views->GetOrCreate(Candidate.Depth, Attachment)) return Failure();
				}
				Candidate.Sampler = RHICreateSampler(MakeDirectionalShadowSamplerDesc());
				if (!Candidate.Sampler) return Failure();
				const std::array InitialTransition{FRHITextureTransition::Whole(
					Candidate.Depth, ERHIAccess::Discard,
					ERHIAccess::GraphicsShaderRead)};
				CommandList.TransitionTextures(InitialTransition);
				return FResult::Success(std::move(Candidate));
			}, ReportRendererResourceCreateDiagnostic);
		if (!Resources) return false;
		Telemetry.DirectionalShadow.ShadowTargetLogicalBytes +=
			static_cast<uint64>(Resolution) * Resolution * sizeof(float) * Layers;
		Telemetry.DirectionalShadow.ShadowTargetBackendBytes += static_cast<size_t>(
			Resources->Depth->GetBackendAllocationBytes());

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
		if (bCanRender) ResolvedShadow.Target = *Resources;
		return bComplete;
	}

	auto FDirectionalShadowRenderer::ReleaseResources_RenderThread() -> void
	{
		Slots.clear();
	}
}
