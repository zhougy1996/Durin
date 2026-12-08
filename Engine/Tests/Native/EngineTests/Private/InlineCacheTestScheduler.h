#pragma once

#include "BuildSchedulerPrivate.h"

namespace Durin::DerivedData::TestSupport
{
	inline auto CreateInlineWorkScheduler() -> std::shared_ptr<IWorkScheduler>
	{
		class FInlineWorkScheduler final : public IWorkScheduler
		{
		public:
			auto IsInline() const -> bool override { return true; }
			auto Schedule(const FBuildScheduleParams&, std::function<void()> Work) -> std::shared_ptr<IBuildScheduledWork> override
			{
				Work();
				return {};
			}
		};
		return std::make_shared<FInlineWorkScheduler>();
	}
}
