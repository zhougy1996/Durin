#pragma once

#include "CoreAPI.h"
#include "Templates/RefCounting.h"
#include "Templates/MoveOnlyFunction.h"

namespace Durin::Tasks { enum class ETaskThread : uint8; }

namespace Durin
{
	class FTaskBase;
	struct FGameThreadTaskQueueConfig;
	struct FGameThreadTaskQueueDiagnostics;
}

namespace Durin::Private
{
	class FEventCount;

	// One owner generation for a physical thread, its main/local task lanes and ordered commands.
	class CORE_API FNamedTaskThread
	{
	public:
		~FNamedTaskThread();
		auto CloseAdmission() -> void;
		auto Unpublish() -> void;
		auto Owns(Tasks::ETaskThread Target) const -> bool;
		auto GetMainThread() const -> Tasks::ETaskThread { return MainThread; }
		static auto Open(Tasks::ETaskThread Main, const FGameThreadTaskQueueConfig* Config = nullptr) -> std::shared_ptr<FNamedTaskThread>;
		auto AttachToCurrentThread() -> void;
		auto DetachFromCurrentThread() -> void;
		auto TryExecuteTask(FTaskBase& Task) -> bool;
		auto IsProcessing(Tasks::ETaskThread Queue) const -> bool;
		auto ProcessOne(Tasks::ETaskThread Queue) -> bool;
		auto ProcessThreadUntilIdle(Tasks::ETaskThread Queue) -> uint64;
		auto PumpGameQueuesForShutdown() -> bool;
		auto GetDiagnostics() const -> FGameThreadTaskQueueDiagnostics;
		auto MainWorkCount() -> size_t;
		auto ProcessMainLoopEntry() -> bool;
		auto PrepareWait() const -> uint64;
		auto Wait(uint64 Observed) const -> void;
		auto Notify() const -> void;
		auto Enqueue(const TRefCountPtr<FTaskBase>& Task) -> void;
		auto EnqueueCommand(TMoveOnlyFunction<void()>&& Command) -> void;
		auto IsAcceptingTasks() const -> bool { return bAcceptingTasks.load(std::memory_order_acquire); }
		// Install a local waiter or restore the previous one on the owning thread.
		auto ExchangeWaiter(Tasks::ETaskThread Queue, FEventCount* Next) -> FEventCount*;

	private:
		friend Durin::FTaskBase;
		// Hold the queue lock through task admission or completion publication.
		auto LockForAdmission(const FTaskBase& Task) -> std::unique_lock<std::mutex>;
		auto LockForCompletion() -> std::unique_lock<std::mutex>;
		struct FReturnTask;
		static auto WaitForTask(const std::shared_ptr<FNamedTaskThread>& Owner, FTaskBase& Task) -> void;
		auto ProcessThreadUntilRequestReturn(Tasks::ETaskThread Queue) -> void;
		auto RequestReturn(Tasks::ETaskThread Queue) -> void;
		explicit FNamedTaskThread(Tasks::ETaskThread Main);
		const Tasks::ETaskThread MainThread;
		auto ProcessEntry(Tasks::ETaskThread Queue, bool bServiceCommands, uint64* ExecutedCallbacks = nullptr) -> bool;
		struct FState;
		const std::unique_ptr<FState> State;
		std::atomic<bool> bAcceptingTasks{true};
	};
}
