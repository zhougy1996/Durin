#pragma once

#include "CoreMinimal.h"

#include "RendererAPI.h"
#include "RHIResources.h"

namespace Durin
{
	class FRendererResourceCoordinator;
	class FRHICommandListImmediate;
	class FRHICommandList;
	struct FPreparedStaticMeshView;
	struct FInstanceCullingDrawParams;
	struct FResolvedStaticMeshView;
	struct FStaticMeshRenderObservations;
	class FStaticMeshRenderer;
	class FStaticMeshSectionResourceContext;
	class FScene;
	struct FPreparedDirectionalShadow;
	struct FResolvedDirectionalShadow;
	struct FViewRenderTelemetry;

	using FShadowDepthTimingQuerySink = void (*)(
		const FGPUTimingQueryRHIRef& Query);
	RENDERER_API auto SetShadowDepthTimingQuerySink(
		FShadowDepthTimingQuerySink Sink) -> void;

	using FShadowDepthCaptureSink = void (*)(FRHICommandListImmediate&, FRHITexture*, uint32);
	RENDERER_API auto SetShadowDepthCaptureSink(FShadowDepthCaptureSink Sink) -> void;
	auto GetShadowDepthTimingQuerySink() -> FShadowDepthTimingQuerySink;

	// Owns the fixed shadow target, exact views/sampler, failure slot, and pass.
	class FDirectionalShadowRenderer final
	{
	public:
		explicit FDirectionalShadowRenderer(
			FRendererResourceCoordinator& InCoordinator);
		~FDirectionalShadowRenderer();
		static auto Complete_RenderThread(FRHICommandListImmediate& Commands,
			FRHITexture* Target, std::span<const FStaticMeshRenderObservations> Counts,
			FResolvedDirectionalShadow& ResolvedShadow, FViewRenderTelemetry& Telemetry) -> void;

		// Returns whether all requested caster resources are complete. bEnabled permits drawing ready casters.
		auto PrepareResources_RenderThread(FRHICommandListImmediate& CommandList, FScene* Scene,
			FStaticMeshRenderer& StaticMeshes, const FPreparedDirectionalShadow& Shadow,
			FResolvedDirectionalShadow& ResolvedShadow, FViewRenderTelemetry& Telemetry,
			FStaticMeshSectionResourceContext& ResourceContext, bool bPrepareOnly) -> bool;
		auto GetViewCache_RenderThread() const -> std::shared_ptr<FRHITextureViewCache>;
		auto GetTexture_RenderThread() const -> FRHITexture*;
		auto GetSampledView_RenderThread() const -> FRHITextureView*;
		auto GetSampler_RenderThread() const -> FRHISampler*;
		auto ReleaseResources_RenderThread() -> void;

	private:
		struct FState;
		FRendererResourceCoordinator& Coordinator;
		std::unique_ptr<FState> State;
	};
}
