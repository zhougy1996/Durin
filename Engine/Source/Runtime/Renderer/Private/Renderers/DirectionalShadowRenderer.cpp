#include "Renderers/DirectionalShadowRenderer.h"
#include "DynamicRHI.h"
#include "Renderers/ShadowMapLayout.h"
#include "RHITransition.h"
#include "Renderers/ViewRenderTelemetry.h"
#include "Renderers/RenderStageTimings.h"

#include "PipelineStateCache.h"
#include "Renderers/DirectionalShadowView.h"
#include "Renderers/SceneRenderPlan.h"
#include "Renderers/DirectionalShadowResources.h"
#include "Renderers/ViewInfo.h"
#include "Renderers/StaticMeshRenderer.h"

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
		uint32 CascadeCount;
		std::optional<FDirectionalShadowTarget> Target;

		bool Matches(size_t Index, const FPreparedDirectionalShadowView& View) const
		{
			return LightIndex == Index && Resolution == View.Resolution && CascadeCount == View.CascadeCount;
		}
	};

	FDirectionalShadowRenderer::FDirectionalShadowRenderer() = default;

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

	static auto CreateShadowTarget(FRHICommandListImmediate& CommandList, const FPreparedDirectionalShadowView& View)
		-> std::optional<FDirectionalShadowTarget>
	{
		FDirectionalShadowTarget Candidate;
		const auto* Caps = GDynamicRHI->RHIGetCapabilities();
		Candidate.Layout = FDirectionalShadowMapLayout::MakeAtlas(View.Resolution, View.CascadeCount,
			Caps ? Caps->MaxTextureDimension2D : 0u);
		const auto& Layout = Candidate.Layout;
		if (!Layout.IsValidFor(View)) return {};
		FRHITextureCreateDesc Desc = FRHITextureCreateDesc::Create2D(
			"DirectionalShadowDepthAtlas", Layout.Width, Layout.Height, EPixelFormat::D32)
			.SetFlags(ETextureCreateFlags::DepthStencilTargetable
				| ETextureCreateFlags::ShaderResource)
			.SetClearValue(FClearValueBinding(1.0f, 0u));
		if (!GDynamicRHI->RHIIsTextureSupported(Desc)) return {};
		Candidate.Views = std::make_shared<FRHITextureViewCache>();
		Candidate.Depth = GDynamicRHI->RHICreateTexture(CommandList, Desc);
		if (!Candidate.Depth) return {};
		// Metal can reject a sampled view even when the texture was created.
		if (!Candidate.Views->GetOrCreateShaderView(CommandList, Candidate.Depth, FRHIViewDesc::CreateTextureSRV())) return {};

		const auto Attachment = MakeDefaultTextureViewDesc(*Candidate.Depth, ERHITextureViewUsage::DepthStencilAttachment);
		if (!IsTextureViewDescValid(Candidate.Depth, Attachment)) return {};
		Candidate.Sampler = RHICreateSampler(MakeDirectionalShadowSamplerDesc());
		if (!Candidate.Sampler) return {};
		CommandList.Transition({Candidate.Depth, ERHIAccess::Discard, ERHIAccess::GraphicsShaderRead});
		return Candidate;
	}

	auto FDirectionalShadowRenderer::PrepareResources_RenderThread(FRHICommandListImmediate& CommandList,
		size_t LightIndex, const FPreparedDirectionalShadow& Shadow, FResolvedDirectionalShadow& ResolvedShadow,
		FViewRenderTelemetry& Telemetry) -> void
	{
		check(IsInRenderingThread());
		check(!CommandList.IsInsideRenderPass());
		RendererPrivate::FRenderStageTimings Timings("DirectionalShadow",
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
		ResolvedShadow.Target = {};
		if (!Shadow.View.bEnabled) return;
		const uint32 Resolution = Shadow.View.Resolution;
		const uint32 CascadeCount = Shadow.View.CascadeCount;
		auto It = std::ranges::find_if(Slots, [&](const FSlot& Slot) { return Slot.Matches(LightIndex, Shadow.View); });
		if (It == Slots.end())
		{
			// Cache an unavailable atlas until manual retry or eviction.
			auto& Slot = Slots.emplace_back(FSlot{LightIndex, Resolution, CascadeCount});
			Slot.Target = CreateShadowTarget(CommandList, Shadow.View);
			if (!Slot.Target) DURIN_ERROR("Failed to create directional shadow atlas (resolution={}, cascades={}).", Resolution, CascadeCount);
			It = std::prev(Slots.end());
		}
		const auto& Resources = It->Target;
		if (!Resources) return;
		Telemetry.DirectionalShadow.ShadowTargetLogicalBytes +=
			static_cast<uint64>(Resources->Layout.Width) * Resources->Layout.Height * sizeof(float);
		Telemetry.DirectionalShadow.ShadowTargetBackendBytes += static_cast<size_t>(
			Resources->Depth->GetBackendAllocationBytes());

		ResolvedShadow.Target = *Resources;
	}

	auto FDirectionalShadowRenderer::ReleaseResources_RenderThread() -> void
	{
		Slots.clear();
	}
}
