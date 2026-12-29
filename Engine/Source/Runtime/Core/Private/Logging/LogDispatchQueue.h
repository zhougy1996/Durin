#pragma once

#include "Logging/Logger.h"

namespace Durin::Private
{
	// One consumer drains each session before the owner can reopen it.
	class FLogDispatchQueue
	{
	public:
		enum class EStop { Timeout, Closed };
		using FItem = std::variant<FLogRecord, EStop>;

		// Publication runs in admission order under Mutex. Only an atomic store belongs here.
		explicit FLogDispatchQueue(void (*InPublishAccepted)(uint64)) : PublishAccepted(InPublishAccepted) {}

		auto Open(uint32 InCapacity, std::optional<FLogRecord> Warning = {}) -> void
		{
			std::scoped_lock Lock(Mutex);
			Capacity = std::max(1u, InCapacity);
			Accepted = 0;
			Running = true;
			if (Warning) Push(std::move(*Warning));
		}

		// False requests fallback with the original record. Low-severity drops are handled here.
		auto Submit(FLogRecord&& Record) -> bool
		{
			std::unique_lock Lock(Mutex, std::defer_lock);
			if (Record.Level == ELogLevel::Fatal)
			{
				if (!Lock.try_lock()) return false;
			}
			else Lock.lock();
			if (!Running) return false;
			if (Pending.size() >= Capacity)
			{
				if (Record.Level >= ELogLevel::Error) return false;
				++Dropped;
				return true;
			}
			Push(std::move(Record));
			return true;
		}

		auto TakeDroppedCount() -> uint64
		{
			std::scoped_lock Lock(Mutex);
			return std::exchange(Dropped, 0);
		}

		auto TakeUntil(std::chrono::steady_clock::time_point Deadline) -> FItem
		{
			std::unique_lock Lock(Mutex);
			if (!Work.wait_until(Lock, Deadline, [&] { return !Pending.empty() || !Running; })) return EStop::Timeout;
			if (Pending.empty()) return EStop::Closed;
			auto Item = std::move(Pending.front());
			Pending.pop_front();
			return Item;
		}

		auto Close() -> void
		{
			std::scoped_lock Lock(Mutex);
			Running = false;
			Work.notify_one();
		}

	private:
		auto Push(FLogRecord&& Record) -> void
		{
			Record.Sequence = Accepted + 1;
			Pending.emplace_back(std::move(Record));
			PublishAccepted(++Accepted);
			Work.notify_one();
		}

		void (*PublishAccepted)(uint64);
		std::mutex Mutex;
		std::condition_variable Work;
		std::deque<FLogRecord> Pending;
		uint64 Accepted = 0;
		uint64 Dropped = 0;
		uint32 Capacity = 0;
		bool Running = false;
	};
}
