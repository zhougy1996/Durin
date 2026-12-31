#include "CacheDispatchPrivate.h"
#include "DerivedDataRequestOwner.h"
#include "Threading/ThreadEvent.h"
#include "CacheDiagnosticsPrivate.h"
#include "DerivedDataCache/DerivedDataCache.h"
#include "Logging/LogMacros.h"

namespace Durin::DerivedData::Private
{
	struct FCacheOperation final : IRequest
	{
		IRequestOwner& Owner;
		TMoveOnlyFunction<void()> Body;
		std::atomic<bool> Claimed = false;
		std::atomic<std::shared_ptr<ICacheScheduledWork>> Scheduled;
		FThreadEvent Done;

		FCacheOperation(IRequestOwner& InOwner, TMoveOnlyFunction<void()> InBody)
			: Owner(InOwner), Body(std::move(InBody)) {}

		auto Run() -> void
		{
			if (Claimed.exchange(true)) return;
			Owner.End(this, [&] {
				auto Execute = std::move(Body);
				Execute();
			});
			Done.Trigger();
		}
		auto Cancel() -> void override { Wait(); }
		auto Wait() -> void override
		{
			if (auto Work = Scheduled.load()) Work->TryExecute();
			else Run(); // Inline scheduler or a wait racing queue publication.
			Done.Wait();
		}
		auto SetPriority(ERequestPriority Priority) -> void override
		{
			if (auto Work = Scheduled.load()) Work->SetPriority(Priority);
		}
	};

	static auto LogCacheRequestError(std::string_view Operation, const FCacheKey& Key, std::string_view Name,
		std::string_view Diagnostic) noexcept -> void
	try
	{
		DURIN_WARN("[DerivedData] Cache {} [{}/{}] '{}': {}",
			Operation, Key.GetBucket().ToString(), Key.ToString(), Name, Diagnostic);
	}
	catch (...) {} // Logging must not interrupt owner completion.

	static auto Execute(ICacheBackend& Backend, IRequestOwner& Owner, const FCacheGetRequest& Request) -> FCacheGetResponse
	{
		FCacheQueryStats Stats;
		auto Result = Backend.Get({.Key = Request.Key,
			.Policy = Request.Policy, .ShouldCancel = [&Owner] { return Owner.IsCanceled(); }, .Stats = &Stats});
		if (Owner.IsCanceled() || (!Result && Result.error().Code == ECacheError::Canceled))
			return Request.MakeResponse(EStatus::Canceled);
		if (!Result) LogCacheRequestError("read", Request.Key, Request.Name, Result.error().Diagnostic);
		if (!Result || !*Result) return Request.MakeResponse(EStatus::Error);
		return {.Name = Request.Name, .Record = std::move(**Result), .UserData = Request.UserData, .Status = EStatus::Ok};
	}

	static auto Execute(ICacheBackend& Backend, IRequestOwner& Owner, const FCachePutRequest& Request) -> FCachePutResponse
	{
		auto Result = Backend.Put({.Record = Request.Record,
			.ShouldCancel = [&Owner] { return Owner.IsCanceled(); }, .Policy = Request.Policy});
		if (Owner.IsCanceled() || (!Result && Result.error().Code == ECacheError::Canceled))
			return Request.MakeResponse(EStatus::Canceled);
		if (!Result)
		{
			LogCacheRequestError("write", Request.Record.GetKey(), Request.Name, Result.error().Diagnostic);
			return Request.MakeResponse(EStatus::Error);
		}
		return {.Name = Request.Name, .Record = std::move(*Result), .UserData = Request.UserData, .Status = EStatus::Ok};
	}

	static auto GetRequestKey(const FCacheGetRequest& Request) -> FCacheKey { return Request.Key; }
	static auto GetRequestKey(const FCachePutRequest& Request) -> FCacheKey { return Request.Record.GetKey(); }

	template<typename RequestType>
	static auto ExecuteItem(ICacheBackend& Backend, IRequestOwner& Owner, const RequestType& Request, uint64 QueueNanoseconds)
	{
		if (Owner.IsCanceled()) return Request.MakeResponse(EStatus::Canceled);
		ObserveCache(GetRequestKey(Request), ECacheObservation::AsyncStart, QueueNanoseconds);
		try { return Execute(Backend, Owner, Request); }
		catch (...)
		{
			if (Owner.IsCanceled()) return Request.MakeResponse(EStatus::Canceled);
			LogCacheRequestError("dispatch", GetRequestKey(Request), Request.Name, "Asynchronous cache backend threw.");
			return Request.MakeResponse(EStatus::Error);
		}
	}

	static auto Dispatch(const TRefCountPtr<FCacheOperation>& Op, ICacheScheduler& Scheduler) -> void
	{
		auto& Owner = Op->Owner;
		Owner.Begin(Op.GetReference());
		if (Owner.IsCanceled()) return Op->Run();
		try
		{
			const auto Priority = Owner.GetPriority();
			auto Work = Scheduler.Schedule(Priority, [Op] { Op->Run(); });
			if (!Work) return;
			Op->Scheduled.store(Work);
			const auto Current = Owner.GetPriority();
			if (Current != Priority) Work->SetPriority(Current);
		}
		catch (...) { Op->Run(); }
	}
	class FCache final : public ICache
	{
	public:
		FCache(std::shared_ptr<ICacheBackend> InBackend, std::shared_ptr<ICacheScheduler> InScheduler)
			: Backend(std::move(InBackend)), Scheduler(std::move(InScheduler))
		{
			if (!Backend) Backend = std::shared_ptr<ICacheBackend>(&GetCacheBackend(), [](ICacheBackend*) {});
			require(Scheduler);
		}
		auto Get(std::span<const FCacheGetRequest> Requests, IRequestOwner& Owner, FOnCacheGetComplete&& Completion) -> void override;
		auto Put(std::span<const FCachePutRequest> Requests, IRequestOwner& Owner, FOnCachePutComplete&& Completion) -> void override;
		auto GetChunks(std::span<const FCacheGetChunkRequest> Requests, IRequestOwner& Owner,
			FOnCacheGetChunkComplete&& Completion) -> void override;
	private:
		std::shared_ptr<ICacheBackend> Backend;
		std::shared_ptr<ICacheScheduler> Scheduler;

		template<typename RequestType, typename CallbackType>
		auto Submit(std::span<const RequestType> Requests, IRequestOwner& Owner, CallbackType&& Completion) -> void
		{
			if (Requests.empty()) return;
			require(static_cast<bool>(Completion));
			FRequestBarrier Submission(Owner, ERequestBarrierFlags::Priority);
			const auto Queue = Scheduler;
			auto Op = MakeRefCount<FCacheOperation>(Owner, [Backend = Backend, &Owner,
				Batch = std::vector<RequestType>(Requests.begin(), Requests.end()), Notify = std::move(Completion),
				QueuedAt = std::chrono::steady_clock::now()]() mutable {
				const auto Delay = std::chrono::duration_cast<std::chrono::nanoseconds>(
					std::chrono::steady_clock::now() - QueuedAt).count();
				for (const auto& Request : Batch)
				{
					auto Response = ExecuteItem(*Backend, Owner, Request, Delay);
					try { Notify(std::move(Response)); } catch (...) {} // Complete the rest of the batch.
				}
			});
			Dispatch(Op, *Queue);
		}
	};
}

namespace Durin::DerivedData::Private
{
	auto FCache::GetChunks(std::span<const FCacheGetChunkRequest> Requests, IRequestOwner& Owner,
		FOnCacheGetChunkComplete&& Completion) -> void
	{
		if (Requests.empty()) return;
		require(static_cast<bool>(Completion));
		std::vector<FCacheGetRequest> Reads;
		Reads.reserve(Requests.size());
		std::vector<FCacheGetChunkRequest> Chunks(Requests.begin(), Requests.end());
		for (const auto& Chunk : Chunks)
		{
			FCacheRecordPolicyBuilder Policy(ECachePolicy::None);
			if (!Chunk.Id.IsNull() && HasCachePolicy(Chunk.Policy, ECachePolicy::Query))
				Policy.AddValuePolicy(Chunk.Id, ECachePolicy::Query | (Chunk.Policy & ECachePolicy::SkipData));
			Reads.push_back({.Key = Chunk.Key, .Policy = Policy.Build(), .Name = Chunk.Name, .UserData = Reads.size()});
		}
		Get(Reads, Owner, [Chunks = std::move(Chunks), Notify = std::move(Completion)](FCacheGetResponse Read) mutable {
			const auto& Chunk = Chunks[Read.UserData];
			auto Response = Chunk.MakeResponse(Read.Status);
			if (Read.Status == EStatus::Ok)
			{
				const auto* Value = Read.Record.FindValue(Chunk.Id);
				const bool SkipData = HasCachePolicy(Chunk.Policy, ECachePolicy::SkipData);
				if (Value && (SkipData || Value->HasData()) && (Chunk.RawHash.IsZero() || Chunk.RawHash == Value->GetRawHash()))
				{
					const uint64 Offset = std::min(Chunk.RawOffset, Value->GetRawSize());
					Response.RawSize = std::min(Chunk.RawSize, Value->GetRawSize() - Offset);
					Response.RawHash = Value->GetRawHash();
					if (!SkipData) Response.RawData = Value->GetData().MakeView(Offset, Response.RawSize);
				}
				else Response.Status = EStatus::Error;
			}
			Notify(std::move(Response));
		});
	}

	auto FCache::Get(std::span<const FCacheGetRequest> Requests, IRequestOwner& Owner, FOnCacheGetComplete&& Completion) -> void
	{
		Submit(Requests, Owner, std::move(Completion));
	}
	auto FCache::Put(std::span<const FCachePutRequest> Requests, IRequestOwner& Owner, FOnCachePutComplete&& Completion) -> void
	{
		Submit(Requests, Owner, std::move(Completion));
	}
	auto CreateCacheWithScheduler(std::shared_ptr<ICacheBackend> Backend, std::shared_ptr<ICacheScheduler> Scheduler) -> std::shared_ptr<ICache>
	{
		return std::make_shared<FCache>(std::move(Backend), std::move(Scheduler));
	}
}
namespace Durin::DerivedData
{
	auto FCacheGetChunkRequest::MakeResponse(EStatus Status) const -> FCacheGetChunkResponse
	{
		return {.Name = Name, .Key = Key, .Id = Id, .RawOffset = RawOffset, .UserData = UserData, .Status = Status};
	}

	auto FCacheGetRequest::MakeResponse(EStatus Status) const -> FCacheGetResponse
	{
		FCacheGetResponse Response{.Name = Name, .UserData = UserData, .Status = Status};
		auto Record = FCacheRecordBuilder(Key).Build();
		if (Record) Response.Record = std::move(*Record);
		return Response;
	}
	auto FCachePutRequest::MakeResponse(EStatus Status) const -> FCachePutResponse
	{ return {.Name = Name, .Record = Record, .UserData = UserData, .Status = Status}; }
	auto Private::GetSharedCache() -> std::shared_ptr<ICache>
	{
		static const auto Cache = Private::CreateCacheForBackend();
		return Cache;
	}
	auto GetCache() -> ICache& { return *Private::GetSharedCache(); }
}
