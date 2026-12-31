#pragma once

#include "CoreMinimal.h"

#include "DerivedDataCache/DerivedDataCache.h"

namespace Durin::DerivedData
{
	struct FCacheQueryStats
	{
		uint64 ReadBytes = 0;
		uint64 DecodedBytes = 0;
		uint64 DurationNanoseconds = 0;
		// Distinct blobs read by this record query.
		uint32 ValuesRead = 0;
	};
	struct FCacheGetBackendRequest
	{
		FCacheKey Key;
		FCacheRecordPolicy Policy;
		std::function<bool()> ShouldCancel;
		// Borrowed for this synchronous call; records actual completed I/O and codec work.
		FCacheQueryStats* Stats = nullptr;
	};

	using FCacheGetResult = std::expected<std::optional<FCacheRecord>, FCacheError>;

	struct FCacheStoreStats
	{
		uint64 ReadBytes = 0, WrittenBytes = 0, CompressedBytes = 0;
		uint32 BlobsReused = 0, BlobsCompressed = 0, BlobsWritten = 0;
	};

	struct FCachePutBackendRequest
	{
		FCacheRecord Record;
		std::function<bool()> ShouldCancel;
		// Borrowed only by synchronous Put; async dispatch does not retain this pointer.
		FCacheStoreStats* Stats = nullptr;
		ECachePolicy Policy = ECachePolicy::Default;
	};

	using FCachePutResult = std::expected<FCacheRecord, FCacheError>;

	class ICacheBackend
	{
	public:
		virtual ~ICacheBackend() = default;
		virtual auto Get(const FCacheGetBackendRequest& Request) const -> FCacheGetResult = 0;
		virtual auto Put(const FCachePutBackendRequest& Request) const -> FCachePutResult = 0;
	};

	// Returns the process-owned structured record cache. Serialization,
	// compression, validation, and physical storage remain behind this boundary.
	DERIVEDDATACACHE_API auto GetCacheBackend() -> ICacheBackend&;
} // namespace Durin::DerivedData
