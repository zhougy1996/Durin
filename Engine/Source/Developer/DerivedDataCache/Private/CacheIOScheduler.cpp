#include "CacheDispatchPrivate.h"
#include "Templates/GuardValue.h"
#include "Threading/Private/QueuedWorkNode.h"
#include "Threading/QueuedThreadPool.h"
#include "Threading/ThreadEvent.h"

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
			FCacheWorkNode(std::string_view InName, std::function<void()> InWork)
				: Name(InName), Work(std::move(InWork)) {}

			auto Execute() -> void override
			{
				Parent = Current;
				TGuardValue Active(Current, this);
				struct FSignalOnExit
				{
					FThreadEvent& Event;
					~FSignalOnExit() { Event.Trigger(); }
				} Signal{Done};
				auto Body = std::move(Work);
				Body();
			}

			auto Discard() -> void override
			{
				Work = {};
				Done.Trigger();
			}

			auto GetName() const -> const char* override { return Name.c_str(); }

			auto Wait() -> ERequestWaitResult
			{
				for (auto* Frame = Current; Frame; Frame = Frame->Parent)
					if (Frame == this) return ERequestWaitResult::WouldBlock;
				auto& Pool = GetCacheIOPool();
				if (Pool.IsCurrentThread()) Pool.TryExecuteNode(this);
				Done.Wait();
				return ERequestWaitResult::Completed;
			}
		private:
			static inline thread_local FCacheWorkNode* Current = nullptr;
			FCacheWorkNode* Parent = nullptr;
			std::string Name;
			std::function<void()> Work;
			FThreadEvent Done;
		};

		class FCacheWork final : public IBuildScheduledWork
		{
		public:
			explicit FCacheWork(TRefCountPtr<FCacheWorkNode> InNode) : Node(std::move(InNode)) {}
			auto Wait() const -> ERequestWaitResult override { return Node->Wait(); }
			auto SetPriority(ERequestPriority Priority) -> void override
			{
				GetCacheIOPool().SetPriorityNode(Node, ToQueuedWorkPriority(Priority));
			}
		private:
			TRefCountPtr<FCacheWorkNode> Node;
		};

		class FCacheIOScheduler final : public IWorkScheduler
		{
		public:
			auto Schedule(const FBuildScheduleParams& Params, std::function<void()> Work)
				-> std::shared_ptr<IBuildScheduledWork> override
			{
				TRefCountPtr<FCacheWorkNode> Node = new FCacheWorkNode(
					Params.FunctionName.empty() ? "DerivedDataCacheIO" : Params.FunctionName, std::move(Work));
				auto Handle = std::make_shared<FCacheWork>(Node);
				if (!GetCacheIOPool().EnqueueNode(Node, ToQueuedWorkPriority(Params.Priority)))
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
		// Cache dispatch can promote pending requests as active work completes.
		Pool.WaitForIdle();
		Pool.Destroy(true);
	}

	auto CreateCacheForBackend(std::shared_ptr<ICacheBackend> Backend, FCacheDispatchLimits Limits,
		FCacheResourceLimits ResourceLimits) -> std::shared_ptr<ICache>
	{
		static const auto Scheduler = std::make_shared<FCacheIOScheduler>();
		return CreateCacheWithScheduler(std::move(Backend), Scheduler, Limits, ResourceLimits);
	}
}
