#include "CacheDispatchPrivate.h"
#include "Threading/Private/QueuedWorkNode.h"
#include "Threading/QueuedThreadPool.h"

namespace Durin::DerivedData::Private
{
	namespace
	{
		auto ToQueuedWorkPriority(ERequestPriority Priority) -> EQueuedWorkPriority
		{
			switch (Priority)
			{
			case ERequestPriority::High: return EQueuedWorkPriority::High;
			case ERequestPriority::Low: return EQueuedWorkPriority::Low;
			default: return EQueuedWorkPriority::Normal;
			}
		}

		// A cache miss may synchronously resolve source data from the file I/O pool.
		auto GetCacheIOPool() -> FQueuedThreadPool&
		{
			static FQueuedThreadPool Pool;
			return Pool;
		}

		class FCacheWorkNode final : public Durin::Private::FQueuedWorkNode
		{
		public:
			explicit FCacheWorkNode(TMoveOnlyFunction<void()> InWork) : Work(std::move(InWork)) {}
			auto Execute() -> void override
			{
				auto Body = std::move(Work);
				Body();
			}
			auto Discard() -> void override { Execute(); }
			auto GetName() const -> const char* override { return "DerivedDataCacheIO"; }
		private:
			TMoveOnlyFunction<void()> Work;
		};

		class FCacheWork final : public ICacheScheduledWork
		{
		public:
			explicit FCacheWork(TRefCountPtr<FCacheWorkNode> InNode) : Node(std::move(InNode)) {}
			auto TryExecute() -> void override { GetCacheIOPool().TryExecuteNode(Node); }
			auto SetPriority(ERequestPriority Priority) -> void override
			{
				GetCacheIOPool().SetPriorityNode(Node, ToQueuedWorkPriority(Priority));
			}
		private:
			TRefCountPtr<FCacheWorkNode> Node;
		};

		class FCacheIOScheduler final : public ICacheScheduler
		{
		public:
			auto Schedule(ERequestPriority Priority, TMoveOnlyFunction<void()> Work)
				-> std::shared_ptr<ICacheScheduledWork> override
			{
				auto Node = MakeRefCount<FCacheWorkNode>(std::move(Work));
				auto Handle = std::make_shared<FCacheWork>(Node);
				if (!GetCacheIOPool().EnqueueNode(Node, ToQueuedWorkPriority(Priority)))
					Node->Discard();
				return Handle;
			}
		};
	}

	auto StartCacheIOPool() -> void
	{
		if (!GetCacheIOPool().Create(2, "DerivedDataCacheIO"))
			throw std::runtime_error("Cannot create derived data cache I/O workers.");
	}

	auto ShutdownCacheIOPool() -> void
	{
		auto& Pool = GetCacheIOPool();
		Pool.WaitForIdle();
		Pool.Destroy(true);
	}

	auto CreateCacheForBackend(std::shared_ptr<ICacheBackend> Backend) -> std::shared_ptr<ICache>
	{
		static const auto Scheduler = std::make_shared<FCacheIOScheduler>();
		return CreateCacheWithScheduler(std::move(Backend), Scheduler);
	}
}
