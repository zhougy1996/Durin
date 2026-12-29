#pragma once

#include "Diagnostics/ProcessCrashContext.h"
#include "HAL/PlatformLTS.h"
#include "Logging/Logger.h"

namespace Durin::Private
{
	// Producers share a bounded queue with one consumer. The owner serializes
	// Open and Close and joins the consumer before opening another session.
	class FLogDispatchQueue
	{
	public:
		enum class ERead { Record, Timeout, Closed };

		auto Open(uint32 InCapacity, std::optional<FLogRecord> Warning = {}) -> void
		{
			std::scoped_lock Lock(Mutex);
			Capacity = InCapacity;
			++Session;
			Accepted = Processed = 0;
			Dropped.fill(0);
			Running = true;
			if (Warning) Push(std::move(*Warning));
		}

		// Closed sessions leave the record intact for the caller's fallback sink.
		auto Submit(FLogRecord&& Record) -> bool
		{
			std::unique_lock Lock(Mutex);
			if (!Running) return false;
			const auto ProducerSession = Session;
			const auto Closed = [&] { return !Running || Session != ProducerSession; };
			const auto CanSubmit = [&] { return Closed() || Pending.size() < Capacity; };
			const bool Reliable = Record.Level >= ELogLevel::Error;
			if (Pending.size() >= Capacity)
			{
				if (Reliable) Space.wait(Lock, CanSubmit);
				else if (Record.Level <= ELogLevel::Debug || !Space.wait_for(Lock, std::chrono::milliseconds(5), CanSubmit))
				{
					++Dropped[static_cast<size_t>(Record.Level)];
					return true;
				}
				if (Closed()) return false;
			}
			Push(std::move(Record));
			const auto Sequence = Accepted;
			if (Reliable) Progress.wait(Lock, [&] { return Closed() || Processed >= Sequence; });
			return true;
		}

		auto TakeUntil(FLogRecord& Record, std::chrono::steady_clock::time_point Deadline) -> ERead
		{
			std::unique_lock Lock(Mutex);
			if (!Work.wait_until(Lock, Deadline, [&] { return !Pending.empty() || !Running; })) return ERead::Timeout;
			if (Pending.empty()) return ERead::Closed;
			Record = std::move(Pending.front());
			Pending.pop_front();
			Space.notify_all();
			return ERead::Record;
		}

		// The consumer finishes all sink attempts and any reliable flush before completion.
		auto Complete(const FLogRecord& Record) -> void
		{
			std::scoped_lock Lock(Mutex);
			if (Record.Level >= ELogLevel::Error) PublishProcessCrashLogDurable(Record.Sequence);
			Processed = Record.Sequence;
			PublishProcessCrashLogProcessed(Processed);
			PublishDrops();
			Progress.notify_all();
		}

		auto WaitUntilIdle() -> void
		{
			std::unique_lock Lock(Mutex);
			PublishDrops();
			Progress.wait(Lock, [&] { return !Running || Processed == Accepted; });
		}

		auto Close() -> void
		{
			std::scoped_lock Lock(Mutex);
			Running = false;
			PublishDrops();
			Work.notify_all();
			Space.notify_all();
			Progress.notify_all();
		}

	private:
		auto Push(FLogRecord&& Record) -> void
		{
			Record.Sequence = ++Accepted;
			PublishProcessCrashLogAccepted(Accepted);
			Pending.push_back(std::move(Record));
			Work.notify_one();
		}

		auto PublishDrops() -> void
		{
			const auto Total = Dropped[0] + Dropped[1] + Dropped[2] + Dropped[3];
			if (!Total || Pending.size() >= Capacity) return;
			FLogRecord Summary("Core", "Logging");
			Summary.Timestamp = std::chrono::system_clock::now();
			Summary.Level = ELogLevel::Warn;
			Summary.ThreadId = FPlatformLTS::GetCurrentThreadId();
			Summary.ThreadName = "LogDispatcher";
			Summary.Message = std::format("Dropped {} log records (trace {}, debug {}, info {}, warn {}) because the async queue was full.",
				Total, Dropped[0], Dropped[1], Dropped[2], Dropped[3]);
			Dropped.fill(0);
			Push(std::move(Summary));
		}

		std::mutex Mutex;
		std::condition_variable Work, Space, Progress;
		std::deque<FLogRecord> Pending;
		std::array<uint64, 4> Dropped{};
		uint64 Accepted = 0;
		uint64 Processed = 0;
		uint64 Session = 0;
		uint32 Capacity = 0;
		bool Running = false;
	};
}
