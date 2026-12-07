#pragma once

#include "Misc/CoreStd.h"
#include "Templates/RefCounting.h"
#include "Threading/QueuedWorkPriority.h"

namespace Durin::Private
{
	// Internal execution ownership shared by scheduler tasks and callback adapters.
	// Links and membership are protected by the owning pool's mutex.
	struct FQueuedWorkNode
	{
		explicit FQueuedWorkNode(uint32 InitialRefs = 0) noexcept : RefCount(InitialRefs) {}

		auto AddRef() noexcept -> void { RefCount.fetch_add(1, std::memory_order_relaxed); }
		auto Release() noexcept -> void
		{
			if (RefCount.fetch_sub(1, std::memory_order_acq_rel) == 1) delete this;
		}
		virtual ~FQueuedWorkNode() = default;
		virtual auto Execute() -> void = 0;
		virtual auto Discard() -> void = 0;
		virtual auto GetName() const -> const char* = 0;

		std::atomic<const void*> Pool = nullptr;
		FQueuedWorkNode* Previous = nullptr;
		TRefCountPtr<FQueuedWorkNode> Next;
		// Initialized before publication; pooled tasks change lanes under the pool mutex.
		std::atomic<EQueuedWorkPriority> QueuePriority = EQueuedWorkPriority::Normal;
		uint64 Sequence = 0;
		bool bQueued = false;
	private:
		std::atomic<uint32> RefCount;
	};
}
