#pragma once

#include "CoreMinimal.h"

#include "RendererAPI.h"
#include "RDG/RDGResourceAllocator.h"

namespace Durin
{
	class FRendererResourceCoordinator;

	// Attributes retained RDG bytes without participating in allocation identity.
	enum class ERDGAllocationObservation : uint8
	{
		Scene,
		GBuffer,
		GroundTruthAmbientOcclusion,
		ContactFragment,
		ContactCompute,
		VolumetricCloudShadowFragment,
		VolumetricCloudShadowCompute,
		DeferredDirectional,
		GBufferDebug,
		VolumetricCloudFragment,
		VolumetricCloudCompute,
		VolumetricCloudComposite,
		GPUCullingCandidates,
		GPUCullingVisible,
		GPUCullingArguments,
		Count,
	};

	class RENDERER_API FRendererRDGAllocator final : public FRDGResourceAllocator
	{
	public:
		explicit FRendererRDGAllocator(
			FRendererResourceCoordinator& InCoordinator);
		~FRendererRDGAllocator();
		auto SupportsAsyncCompute() const -> bool override { return true; }

		auto GetObservedRetainedBytes_RenderThread(
			ERDGAllocationObservation Observation) const -> uint64;
		auto Release_RenderThread() -> void;
		auto Acquire(const FRDGAllocationRequest& Request, const FRDGResourceBacking* AliasSource,
			std::shared_ptr<const FRDGAllocationRetirement> Retirement, FRDGResourceBacking& Backing, FRDGAllocationStatistics& Statistics) -> void override;
		auto Release(const FRDGAllocationRequest& Request, const FRDGResourceBacking& Backing) -> void override;


	private:
		struct FState;
		FRendererResourceCoordinator& Coordinator;
		std::unique_ptr<FState> State;
	};
} // namespace Durin
