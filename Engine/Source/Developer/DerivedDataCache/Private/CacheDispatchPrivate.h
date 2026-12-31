#pragma once
#include "CoreMinimal.h"
#include "CacheBackend.h"
#include "DerivedDataRequest.h"

namespace Durin::DerivedData
{
	class ICacheScheduledWork
	{
	public:
		virtual ~ICacheScheduledWork() = default;
		virtual auto TryExecute() -> void = 0;
		virtual auto SetPriority(ERequestPriority Priority) -> void = 0;
	};

	class ICacheScheduler
	{
	public:
		virtual ~ICacheScheduler() = default;
		// Run inline or enqueue once. A queue handle lets the owner take pending work.
		virtual auto Schedule(ERequestPriority Priority, TMoveOnlyFunction<void()> Work)
			-> std::shared_ptr<ICacheScheduledWork> = 0;
	};
}

namespace Durin::DerivedData::Private
{
	auto StartCacheIOPool() -> void;
	auto ShutdownCacheIOPool() -> void;

	// Concrete cache composition. Request consumers depend only on ICache.
	auto GetSharedCache() -> std::shared_ptr<ICache>;
	DERIVEDDATACACHE_API auto CreateCacheForBackend(std::shared_ptr<ICacheBackend> Backend = {}) -> std::shared_ptr<ICache>;

	DERIVEDDATACACHE_API auto CreateCacheWithScheduler(std::shared_ptr<ICacheBackend> Backend,
		std::shared_ptr<ICacheScheduler> Scheduler) -> std::shared_ptr<ICache>;
}
