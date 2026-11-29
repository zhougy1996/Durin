#pragma once

#include "Threading/Private/QueuedWorkNode.h"

namespace Durin
{
	class FTaskWaitSignal;
}

namespace Durin::Private
{
	// One queue per render-thread lifetime. Main commands only share its wake signal.
	class CORE_API FRenderThreadLocalQueue
	{
	public:
		~FRenderThreadLocalQueue();
		static auto CloseAdmissionAndDrain() -> void;
		static auto Open() -> std::shared_ptr<FRenderThreadLocalQueue>;
		auto AttachToCurrentThread() -> void;
		auto DetachFromCurrentThread() -> void;
		auto ProcessOne(const FQueuedWorkNode* Target = nullptr) -> bool;
		auto PrepareWait() const -> uint64;
		auto Wait(uint64 Observed) const -> void;
		auto Notify() const -> void;
		auto Enqueue(const std::shared_ptr<FQueuedWorkNode>& Task) -> void;
		// Install a local waiter or restore the previous one on the owning thread.
		auto ExchangeWaiter(FTaskWaitSignal* Next) -> FTaskWaitSignal*;

	private:
		FRenderThreadLocalQueue();
		struct FWaitState;
		const std::unique_ptr<FWaitState> WaitState;
		std::mutex Mutex;
		std::deque<std::shared_ptr<FQueuedWorkNode>> Tasks;
	};
}
