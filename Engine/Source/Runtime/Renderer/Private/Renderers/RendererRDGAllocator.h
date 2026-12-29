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
		auto Acquire(const FRDGAllocationRequest& Request,
			std::shared_ptr<const FRDGAllocationRetirement> Retirement, FRDGResourceBacking& Backing) -> void override;
		auto TryAcquireTransient(const FRDGAllocationRequest& Request, const FRDGResourceBacking* Source,
			std::shared_ptr<const FRDGAllocationRetirement> Retirement, FRDGResourceBacking& Backing) -> bool override;
		auto Release(const FRDGAllocationRequest& Request, const FRDGResourceBacking& Backing) -> void override;

	private:
		auto BorrowStorage(const FRDGAllocationRequest& Request, bool bAliasable,
			std::shared_ptr<const FRDGAllocationRetirement> Retirement, FRDGResourceBacking& Backing) -> bool;
		struct FState;
		std::unique_ptr<FState> State;
	};
} // namespace Durin
