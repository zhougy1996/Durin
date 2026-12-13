#pragma once

#include "Misc/CoreStd.h"
#include "Misc/CoreTypes.h"

namespace Durin::Private
{
	class FTaskRefCount
	{
	public:
		explicit FTaskRefCount(uint32 InitialRefs = 0) noexcept : RefCount(InitialRefs) {}

		auto AddRef() noexcept -> void { RefCount.fetch_add(1, std::memory_order_relaxed); }
		auto Release() noexcept -> void
		{
			if (RefCount.fetch_sub(1, std::memory_order_acq_rel) == 1) delete this;
		}
		virtual ~FTaskRefCount() = default;
	private:
		std::atomic<uint32> RefCount;
	};
}
