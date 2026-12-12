#pragma once

#include "CoreMinimal.h"
#include "Math/Vector.h"
#include "RendererAPI.h"
#include "Renderers/RendererProfilingSamples.h"
#include "RHIResources.h"
#include "Renderers/SceneTextures.h"
#include "RDG/RDGParameters.h"

namespace Durin
{
	class FRendererRDGAllocator;
	class FFullscreenGeometryResources;
	class FRHICommandListImmediate;
	struct FPreparedContactShadow;
	struct FGBufferGraphOutput;
	struct FPreparedDirectionalShadow;
	struct FResolvedSceneResources;
	struct FSceneRenderTelemetry;
	struct FSceneView;

	namespace ContactShadow
	{
		// Identifies the complete contact-visibility producer selected for one view.
		enum class ERoute : uint8
		{
			FactorOne,
			Compute,
			Fragment
		};

		// Records the bounded decision reason without exposing backend identity.
		enum class ERouteReason : uint8
		{
			DisabledOrUnneeded,
			InvalidInputs,
			InvalidExtent,
			Compute,
			ComputePayloadUnavailable,
			ComputeTargetUnavailable,
			ComputeExtentUnsupported,
			FragmentUnavailable,
			Count
		};
		using FTimingQuerySink = void (*)(
			const FGPUTimingQueryRHIRef& Query, ERoute Route);
		extern RENDERER_API TRendererSampleChannel<FTimingQuerySink> TimingSamples;

		// Carries only backend-neutral facts consumed by the pure route decision.
		struct FRouteInputs
		{
			bool bRequested = false;
			bool bInputsValid = false;
			bool bComputePayloadReady = false;
			bool bComputeTargetReady = false;
			bool bFragmentReady = false;
			uint32 Width = 0;
			uint32 Height = 0;
			uint32 MaxGroupCountX = 0;
			uint32 MaxGroupCountY = 0;
		};

		// Publishes one route and its diagnostic reason atomically.
		struct FRouteDecision
		{
			ERoute Route = ERoute::FactorOne;
			ERouteReason Reason = ERouteReason::DisabledOrUnneeded;
		};

		inline constexpr uint32 ThreadGroupSize = 8;
		inline constexpr auto CalculateTargetBytes(uint32 Width, uint32 Height)
			-> uint64 { return static_cast<uint64>(Width) * Height; }
		inline constexpr auto CalculateGroupCount(uint32 Extent) -> uint32
		{
			return Extent == 0 ? 0 : (Extent + ThreadGroupSize - 1) / ThreadGroupSize;
		}
		RENDERER_API auto SelectRoute(const FRouteInputs& Inputs) -> FRouteDecision;
	} // namespace ContactShadow

	struct FContactShadowRequest final
	{
		FVector3 LightDirection{0.0};
	};

	RENDERER_API auto AnalyzeContactShadowRequest(const FSceneView& View, const FPreparedDirectionalShadow* Shadow,
		bool bProductionDeferred) -> std::optional<FContactShadowRequest>;
	auto PrepareContactShadow_RenderThread(FRHICommandListImmediate& Commands, FFullscreenGeometryResources& FullscreenGeometry,
		const FSceneView& View, FSceneTextureExtent Extent, const std::optional<FContactShadowRequest>& Request)
		-> std::shared_ptr<const FPreparedContactShadow>;

	struct FContactShadowGraphOutput final
	{
		// Sample only for a GBuffer with rendered geometry. Otherwise lighting uses white.
		FRDGTextureRef Visibility = nullptr;
	};

	struct FContactShadowFeatureInputs final
	{
		const FSceneView& View;
		const FPreparedDirectionalShadow* Shadow;
		FResolvedSceneResources& Resolved;
		FSceneRenderTelemetry& Telemetry;
		FRendererRDGAllocator& Allocator;
		FFullscreenGeometryResources& FullscreenGeometry;
		const FGBufferGraphOutput& GBuffer;
		FSceneTextureExtent Extent;
	};

	inline constexpr std::string_view ContactShadowVisibilityPassName = "Scene.ContactShadowVisibility";
	RENDERER_API auto GetContactShadowRDGParametersMetadata(ContactShadow::ERoute Route)
		-> const FRDGParametersMetadata*;
	auto AddContactShadowVisibilityPasses(FRDGBuilder& Graph, FRHICommandListImmediate& Commands,
		const FContactShadowFeatureInputs& Inputs)
		-> FContactShadowGraphOutput;
} // namespace Durin
