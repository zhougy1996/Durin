#pragma once

#include "Threading/Private/TaskRefCount.h"
#include "Templates/RefCounting.h"
#include "Threading/QueuedWorkPriority.h"

namespace Durin::Private
{
	// Internal execution ownership shared by scheduler tasks and callback adapters.
	// Links and membership are protected by the owning pool's mutex.
	struct FQueuedWorkNode : FTaskRefCount
	{
		using FTaskRefCount::FTaskRefCount;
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
	};
}
