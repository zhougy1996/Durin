#pragma once

#include "Logging/Logger.h"

namespace Durin::Private
{
	// One consumer drains each session before the owner can reopen it.
	class FLogDispatchQueue
	{
	public:
		struct FDrops
		{
			uint64 Sequence;
			std::array<uint64, 4> Counts{};
		};
		enum class EStop { Timeout, Closed };
		using FItem = std::variant<FLogRecord, FDrops, std::promise<void>, EStop>;

		// Publication runs in admission order under Mutex. Only an atomic store belongs here.
		explicit FLogDispatchQueue(void (*InPublishAccepted)(uint64)) : PublishAccepted(InPublishAccepted) {}

		auto Open(uint32 InCapacity, std::optional<FLogRecord> Warning = {}) -> void
		{
			std::scoped_lock Lock(Mutex);
			Capacity = std::max(1u, InCapacity);
			++Session;
			Accepted = 0;
			Running = true;
			if (Warning) Push(std::move(*Warning));
		}

		// A rejected record remains intact for the caller's fallback sink.
		auto Submit(FLogRecord&& Record) -> bool
		{
			std::unique_lock Lock(Mutex, std::defer_lock);
			if (Record.Level != ELogLevel::Fatal) Lock.lock();
			else if (!Lock.try_lock()) return false;
			if (!Running) return false;
			if (QueuedRecords >= Capacity)
			{
				if (Record.Level == ELogLevel::Fatal) return false;
				const auto ProducerSession = Session;
				const auto Ready = [&] { return !Running || Session != ProducerSession || QueuedRecords < Capacity; };
				if (Record.Level == ELogLevel::Error) Space.wait(Lock, Ready);
				else if (Record.Level <= ELogLevel::Debug || !Space.wait_for(Lock, std::chrono::milliseconds(5), Ready))
				{
					CountDrop(Record.Level);
					return true;
				}
				if (!Running || Session != ProducerSession) return false;
			}
			Push(std::move(Record));
			return true;
		}

		// A marker seals the current drop summary and fixes the prefix under the admission lock.
		auto RequestFlush() -> std::future<void>
		{
			std::promise<void> Marker;
			auto Done = Marker.get_future();
			std::scoped_lock Lock(Mutex);
			if (!Running) return {};
			Pending.emplace_back(std::move(Marker));
			Work.notify_one();
			return Done;
		}

		auto TakeUntil(std::chrono::steady_clock::time_point Deadline) -> FItem
		{
			std::unique_lock Lock(Mutex);
			if (!Work.wait_until(Lock, Deadline, [&] { return !Pending.empty() || !Running; })) return EStop::Timeout;
			if (Pending.empty()) return EStop::Closed;
			auto Item = std::move(Pending.front());
			Pending.pop_front();
			if (std::holds_alternative<FLogRecord>(Item))
			{
				--QueuedRecords;
				Space.notify_one();
			}
			return Item;
		}

		auto Close() -> void
		{
			std::scoped_lock Lock(Mutex);
			Running = false;
			Work.notify_one();
			Space.notify_all();
		}

	private:
		// Adjacent drops share a sequence. A record or flush marker ends the burst.
		auto CountDrop(ELogLevel Level) -> void
		{
			if (!std::holds_alternative<FDrops>(Pending.back()))
			{
				Pending.emplace_back(FDrops{Accepted + 1});
				PublishAccepted(++Accepted);
			}
			++std::get<FDrops>(Pending.back()).Counts[static_cast<size_t>(Level)];
		}

		auto Push(FLogRecord&& Record) -> void
		{
			Record.Sequence = Accepted + 1;
			Pending.emplace_back(std::move(Record));
			++QueuedRecords;
			PublishAccepted(++Accepted);
			Work.notify_one();
		}

		void (*PublishAccepted)(uint64);
		std::mutex Mutex;
		std::condition_variable Work, Space;
		std::deque<FItem> Pending;
		uint64 Accepted = 0;
		uint64 Session = 0;
		uint32 QueuedRecords = 0;
		uint32 Capacity = 0;
		bool Running = false;
	};
}
