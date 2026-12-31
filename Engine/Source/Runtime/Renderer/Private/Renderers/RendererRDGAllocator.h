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
		VolumetricCloudShadowFragment,
		VolumetricCloudShadowCompute,
		VolumetricCloudFragment,
		VolumetricCloudCompute,
		VolumetricCloudComposite,
		Count,
	};

	class RENDERER_API FRendererRDGAllocator final : public FRDGResourceAllocator
	{
	public:
		FRendererRDGAllocator();
		~FRendererRDGAllocator();
		auto SupportsAsyncCompute() const -> bool override { return true; }

		auto GetObservedRetainedBytes_RenderThread(
			ERDGAllocationObservation Observation) const -> uint64;
		auto Release_RenderThread() -> void;
		auto AllocateResources(std::span<FRDGAllocation> Allocations) -> std::unique_ptr<FRDGAllocationScope> override;

	private:
		auto BorrowStorage(FRDGAllocation& Allocation, bool bAliasable, const FRDGAllocationScope& Scope) -> bool;
		struct FState;
		std::unique_ptr<FState> State;
	};
} // namespace Durin
