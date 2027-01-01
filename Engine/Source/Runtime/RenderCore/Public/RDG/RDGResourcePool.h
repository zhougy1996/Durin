#pragma once

#include "CoreMinimal.h"

#include "RenderCoreAPI.h"
#include "RDG/RDGResourceAllocator.h"

namespace Durin
{
	class RENDERCORE_API FRDGResourcePool final : public FRDGResourceAllocator
	{
	public:
		FRDGResourcePool();
		~FRDGResourcePool();
		auto SupportsAsyncCompute() const -> bool override { return true; }

		auto GetObservedRetainedBytes_RenderThread(uint32 ObservationTag) const -> uint64;
		auto Release_RenderThread() -> void;

	private:
		auto Reserve(std::span<const FRDGAllocationRequest> Requests, FRDGPlacementWriter& Writer)
			-> std::unique_ptr<FRDGReservation> override;
		struct FSchedule;
		auto BorrowStorage(const FRDGAllocationRequest& Request, FRDGBacking& Backing,
			bool bAliasable, FSchedule& Schedule) -> bool;
		struct FState;
		std::unique_ptr<FState> State;
	};
} // namespace Durin
