#pragma once

#include "CacheDispatchPrivate.h"

namespace Durin::DerivedData::TestSupport
{
	inline auto CreateInlineWorkScheduler() -> std::shared_ptr<ICacheScheduler>
	{
		class FInlineWorkScheduler final : public ICacheScheduler
		{
		public:
			auto Schedule(ERequestPriority, TMoveOnlyFunction<void()> Work) -> std::shared_ptr<ICacheScheduledWork> override
			{
				Work();
				return {};
			}
		};
		return std::make_shared<FInlineWorkScheduler>();
	}
}
