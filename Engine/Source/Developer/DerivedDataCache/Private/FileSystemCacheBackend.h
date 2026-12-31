#pragma once

#include "CoreMinimal.h"

#include "DerivedDataCache/DerivedDataCacheTypes.h"
#include "Misc/FilePath.h"
#include "Serialization/SharedByteBuffer.h"

namespace Durin::DerivedData
{
	namespace Private { class FCacheStorageLease; }

	// Zero represents an unspecified namespace and is rejected by storage.
	enum class ECacheStorageNamespace : uint8 { Records = 1, Values };
	struct FCacheStorageGetRequest
	{
		FCacheKey Key;
		uint64 MaximumValueBytes = 0;
		ECacheStorageNamespace Namespace{};
	};

	using FCacheStorageGetResult =
		std::expected<std::optional<FSharedByteBuffer>, FCacheError>;

	struct FCacheStoragePutRequest
	{
		FCacheKey Key;
		FByteView Value;
		ECacheStorageNamespace Namespace{};
	};

	using FCacheStoragePutResult = std::expected<void, FCacheError>;

	// A record operation uses one root for all manifest and content accesses.
	class FFileSystemCacheBackend
	{
	public:
		DERIVEDDATACACHE_API static auto Open() -> std::expected<FFileSystemCacheBackend, FCacheError>;
		auto Exists(const FCacheKey& Key, ECacheStorageNamespace Namespace) const -> std::expected<bool, FCacheError>;
		auto DiscardCorruptBlob(const FCacheKey& Key) const -> void;
		DERIVEDDATACACHE_API auto Get(const FCacheStorageGetRequest& Request) const -> FCacheStorageGetResult;
		DERIVEDDATACACHE_API auto Put(const FCacheStoragePutRequest& Request) const -> FCacheStoragePutResult;

	private:
		explicit FFileSystemCacheBackend(std::shared_ptr<const Private::FCacheStorageLease> InLease) : Lease(std::move(InLease)) {}
		std::shared_ptr<const Private::FCacheStorageLease> Lease;
		auto FindEntry(const FCacheKey& Key, ECacheStorageNamespace Namespace) const
			-> std::expected<std::optional<FFilePath>, FCacheError>;
		auto GetBucketDirectory(const FCacheBucket& Bucket, ECacheStorageNamespace Namespace) const -> FFilePath;
		auto GetEntryPath(const FCacheKey& Key, ECacheStorageNamespace Namespace) const
			-> std::expected<FFilePath, FCacheError>;
	};
}
