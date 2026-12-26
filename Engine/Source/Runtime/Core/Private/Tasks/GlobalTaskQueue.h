#pragma once

#include "Tasks/Private/LowLevelTask.h"

namespace Durin::LowLevelTasks
{
	// Unbounded segmented MPMC FIFO. Producers and consumers reserve slots with
	// fetch-add. A consumer can overtake an unpublished reservation, in which
	// case its producer retries at a new slot. Only segment retirement and
	// thread registration need the hazard registry lock.
	class FGlobalTaskQueue
	{
		static constexpr size_t Capacity = 1024;
		static constexpr uintptr_t Taken = 1;
		struct FSegment
		{
			alignas(64) std::atomic<size_t> Write{};
			alignas(64) std::atomic<size_t> Read{};
			std::array<std::atomic<uintptr_t>, Capacity> Slots{};
			std::atomic<FSegment*> Next{};
		};

		struct FHazardSlot;
		struct FRegistry
		{
			std::mutex Mutex;
			std::vector<FHazardSlot*> Slots;
		};
		static auto Registry() -> const std::shared_ptr<FRegistry>&
		{
			static const auto Instance = std::make_shared<FRegistry>();
			return Instance;
		}
		struct FHazardSlot
		{
			// File workers can release their TLS slots after static destruction has begun.
			const std::shared_ptr<FRegistry> Owner = Registry();

			FHazardSlot()
			{
				auto& R = *Owner;
				std::lock_guard Lock(R.Mutex);
				R.Slots.push_back(this);
			}
			~FHazardSlot()
			{
				auto& R = *Owner;
				std::lock_guard Lock(R.Mutex);
				std::erase(R.Slots, this);
			}
			std::atomic<FSegment*> Pointer{};
		};
		struct FGuard
		{
			FHazardSlot& Slot;
			~FGuard() { Slot.Pointer.store(nullptr); }

			auto Protect(const std::atomic<FSegment*>& Cursor) -> FSegment*
			{
				FSegment* Segment;
				do
				{
					Segment = Cursor.load();
					Slot.Pointer.store(Segment);
				} while (Segment != Cursor.load());
				return Segment;
			}
		};
		static auto ThreadSlot() -> FHazardSlot&
		{
			thread_local FHazardSlot Slot;
			return Slot;
		}

	public:
		FGlobalTaskQueue() : Head(new FSegment), Tail(Head.load()) {}
		~FGlobalTaskQueue()
		{
			// Scheduler has joined all producers and consumers.
			for (auto* Segment = Head.load(); Segment;)
			{
				auto* Next = Segment->Next.load();
				delete Segment;
				Segment = Next;
			}
			for (auto* Segment : Retired) delete Segment;
		}

		auto Push(FTask* Task) -> void
		{
			FGuard Guard{ThreadSlot()};
			for (;;)
			{
				auto* Segment = Guard.Protect(Tail);
				const auto Index = Segment->Write.fetch_add(1);
				if (Index < Capacity)
				{
					uintptr_t Empty = 0;
					if (Segment->Slots[Index].compare_exchange_strong(Empty, reinterpret_cast<uintptr_t>(Task))) return;
					continue;
				}
				auto* Next = Segment->Next.load();
				if (!Next)
				{
					auto New = std::make_unique<FSegment>();
					New->Slots[0].store(reinterpret_cast<uintptr_t>(Task), std::memory_order_relaxed);
					New->Write.store(1, std::memory_order_relaxed);
					if (Segment->Next.compare_exchange_strong(Next, New.get()))
					{
						auto* Published = New.release();
						Tail.compare_exchange_strong(Segment, Published);
						return;
					}
				}
				Tail.compare_exchange_strong(Segment, Next);
			}
		}

		auto Pop() -> FTask*
		{
			FGuard Guard{ThreadSlot()};
			for (;;)
			{
				auto* Segment = Guard.Protect(Head);
				if (Segment->Read.load() >= Segment->Write.load() && !Segment->Next.load()) return nullptr;
				const auto Index = Segment->Read.fetch_add(1);
				if (Index < Capacity)
				{
					const auto Item = Segment->Slots[Index].exchange(Taken);
					if (Item > Taken) return reinterpret_cast<FTask*>(Item);
					continue;
				}
				auto* Next = Segment->Next.load();
				if (!Next) return nullptr;
				// Both cursors must leave the old segment before reclamation.
				auto* ExpectedTail = Segment;
				Tail.compare_exchange_strong(ExpectedTail, Next);
				if (Head.compare_exchange_strong(Segment, Next))
				{
					Guard.Slot.Pointer.store(nullptr);
					Retire(Segment, *Guard.Slot.Owner);
				}
			}
		}

	private:
		auto Retire(FSegment* Segment, FRegistry& R) -> void
		{
			std::lock_guard Lock(R.Mutex);
			Retired.push_back(Segment);
			std::erase_if(Retired, [&](FSegment* Old) {
				for (auto* Slot : R.Slots)
					if (Slot->Pointer.load() == Old) return false;
				delete Old;
				return true;
			});
		}

		alignas(64) std::atomic<FSegment*> Head, Tail;
		std::vector<FSegment*> Retired;
	};
}
