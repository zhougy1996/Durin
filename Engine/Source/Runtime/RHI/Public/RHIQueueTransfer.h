#pragma once

#include "CoreMinimal.h"
#include "RHICompletion.h"
#include "RHITransition.h"

namespace Durin
{
	class FRHITransition;
	struct FRHIQueueTransferDesc
	{
		FRHIQueueId Source;
		FRHIQueueId Destination;
		std::vector<FRHITransitionInfo> Buffers;
		std::vector<FRHITransitionInfo> Textures;
	};

	// Backend-owned, single-use release/acquire pair. Shared command ownership is
	// independent of CPU replay completion and native queue completion tickets.
	class FRHIQueueTransfer
	{
	public:
		RHI_API virtual ~FRHIQueueTransfer();
		auto GetSourceQueue() const -> FRHIQueueId { return Source; }
		auto GetDestinationQueue() const -> FRHIQueueId { return Destination; }
	protected:
		FRHIQueueTransfer(FRHIQueueId InSource, FRHIQueueId InDestination,
			std::shared_ptr<FRHITransition> InTransition = {})
			: Source(InSource), Destination(InDestination), Transition(std::move(InTransition)) {}
	private:
		friend class FRHICommandListBase;
		friend class IRHICommandContext;
		size_t DirectOpen = 0;
		const FRHIQueueId Source, Destination;
		const std::shared_ptr<FRHITransition> Transition;
	};
}
