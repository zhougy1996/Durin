#pragma once

#include "CoreMinimal.h"

#include "RendererAPI.h"
#include "RDG/RDGResourceAllocator.h"

namespace Durin
{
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
		FRendererRDGAllocator();
		~FRendererRDGAllocator();
		auto SupportsAsyncCompute() const -> bool override { return true; }

		auto PrefersOrderedPoolReuse(std::span<const FRDGAllocationRequest* const> Chain) const -> bool override;
		auto GetObservedRetainedBytes_RenderThread(
			ERDGAllocationObservation Observation) const -> uint64;
		auto Release_RenderThread() -> void;
		auto Acquire(const FRDGAllocationRequest& Request, const FRDGResourceBacking* AliasSource,
			std::shared_ptr<const FRDGAllocationRetirement> Retirement, FRDGResourceBacking& Backing, FRDGAllocationStatistics& Statistics) -> void override;
		auto Release(const FRDGAllocationRequest& Request, const FRDGResourceBacking& Backing) -> void override;


	private:
		struct FState;
		std::unique_ptr<FState> State;
	};
} // namespace Durin
