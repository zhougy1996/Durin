#pragma once
#include "CoreMinimal.h"
#include "DerivedDataCacheRecord.h"
#include "DerivedDataCachePolicy.h"
#include "DerivedDataStatus.h"

namespace Durin::DerivedData
{
	class IRequestOwner;
	struct FCacheGetResponse;
	struct FCachePutResponse;
	struct FCacheGetChunkResponse;
	struct FCacheGetRequest
	{
		FCacheKey Key;
		FCacheRecordPolicy Policy;
		std::string Name;
		uint64 UserData = 0;
		DERIVEDDATACACHE_API auto MakeResponse(EStatus Status) const -> FCacheGetResponse;
	};
	struct FCachePutRequest
	{
		FCacheRecord Record;
		FCacheRecordPolicy Policy;
		std::string Name;
		uint64 UserData = 0;
		DERIVEDDATACACHE_API auto MakeResponse(EStatus Status) const -> FCachePutResponse;
	};
	struct FCacheGetResponse
	{
		std::string Name;
		FCacheRecord Record;
		uint64 UserData = 0;
		EStatus Status = EStatus::Error;
	};
	struct FCachePutResponse
	{
		std::string Name;
		FCacheRecord Record;
		FCacheKey Key;
		uint64 UserData = 0;
		EStatus Status = EStatus::Error;
	};
	struct FCacheGetChunkRequest
	{
		std::string Name;
		FCacheKey Key;
		// Durin chunks address a value in a record and require a non-null ID.
		FValueId Id;
		uint64 RawOffset = 0;
		uint64 RawSize = UINT64_MAX;
		// Optional expected hash of the entire value.
		FXxHash128 RawHash;
		ECachePolicy Policy = ECachePolicy::Default;
		uint64 UserData = 0;
		DERIVEDDATACACHE_API auto MakeResponse(EStatus Status) const -> FCacheGetChunkResponse;
	};
	struct FCacheGetChunkResponse
	{
		std::string Name;
		FCacheKey Key;
		FValueId Id;
		uint64 RawOffset = 0;
		uint64 RawSize = 0;
		FXxHash128 RawHash;
		FSharedByteBuffer RawData;
		uint64 UserData = 0;
		EStatus Status = EStatus::Error;
	};
	using FOnCacheGetComplete = TMoveOnlyFunction<void(FCacheGetResponse)>;
	using FOnCachePutComplete = TMoveOnlyFunction<void(FCachePutResponse)>;
	using FOnCacheGetChunkComplete = TMoveOnlyFunction<void(FCacheGetChunkResponse)>;
	// Service/backend resource ceilings, never a per-request cache policy.
	struct FCacheResourceLimits
	{
		FCacheRecordLimits Record;
		uint64 MaximumEncodedBytes = 2ull * 1024 * 1024 * 1024 + 2ull * 1024 * 1024;
		uint64 MaximumWorkingSetBytes = 4ull * 1024 * 1024 * 1024;
	};
	// Backend-neutral requests complete once per item, including rejection and cancellation.
	// Callbacks may run inline or on another thread. Owner tracks callback completion.
	class ICache
	{
	public:
		virtual ~ICache() = default;
		virtual auto Get(std::span<const FCacheGetRequest> Requests, IRequestOwner& Owner, FOnCacheGetComplete&& Completion) -> void = 0;
		virtual auto Put(std::span<const FCachePutRequest> Requests, IRequestOwner& Owner, FOnCachePutComplete&& Completion) -> void = 0;
		// Ranges clamp to the value size. SkipData checks presence and returns no payload.
		virtual auto GetChunks(std::span<const FCacheGetChunkRequest> Requests, IRequestOwner& Owner,
			FOnCacheGetChunkComplete&& Completion) -> void = 0;
	};
	DERIVEDDATACACHE_API auto GetCache() -> ICache&;
}
