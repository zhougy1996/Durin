#pragma once

#include "Templates/RefCounting.h"
#include "Threading/Mutex.h"
#include "Containers/InlineAllocator.h"

namespace Durin::Private
{
	template<typename NodeType>
	class TTaskPrerequisites
	{
	public:
		using FEntries = TInlineArray<TRefCountPtr<NodeType>, 1>;

		class FWriteBatch
		{
		public:
			explicit FWriteBatch(TTaskPrerequisites& List) : List(List), Guard(List.Mutex, std::defer_lock) {}
			auto Push(TRefCountPtr<NodeType> Task) -> void
			{
				if (!Guard.owns_lock()) Guard.lock();
				List.Entries.Push(std::move(Task));
			}
		private:
			TTaskPrerequisites& List;
			std::unique_lock<FMutex> Guard;
		};

		auto Push(TRefCountPtr<NodeType> Task) -> void
		{
			FWriteBatch(*this).Push(std::move(Task));
		}

		template<typename Predicate>
		auto PopAllIf(Predicate CanTake) -> FEntries
		{
			std::lock_guard Lock(Mutex);
			if (!CanTake()) return {};
			return std::move(Entries);
		}
		auto PopAll() -> FEntries
		{ return PopAllIf([] { return true; }); }
	private:
		FMutex Mutex;
		FEntries Entries;
	};
}
