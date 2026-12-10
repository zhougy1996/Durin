#pragma once
#include "CoreMinimal.h"
#include "CacheBackend.h"
#include "BuildSchedulerPrivate.h"

namespace Durin::DerivedData::Private
{
	auto StartCacheIOPool() -> void;
	auto ShutdownCacheIOPool() -> void;

	// Concrete cache composition. Request consumers depend only on ICache.
	DERIVEDDATACACHE_API auto CreateCacheForBackend(std::shared_ptr<ICacheBackend> Backend = {},
		FCacheDispatchLimits Limits = {}, FCacheResourceLimits ResourceLimits = {}) -> std::shared_ptr<ICache>;

	DERIVEDDATACACHE_API auto CreateCacheWithScheduler(std::shared_ptr<ICacheBackend> Backend,
		std::shared_ptr<IWorkScheduler> Scheduler, FCacheDispatchLimits Limits = {},
		FCacheResourceLimits ResourceLimits = {}) -> std::shared_ptr<ICache>;
}
