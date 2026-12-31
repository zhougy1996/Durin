#pragma once
#include "CoreMinimal.h"
#include "DerivedDataCacheRecord.h"
#include "Serialization/CompactBinary.h"
namespace Durin::DerivedData::Private
{
	// Wire identity/versioning belongs to the local storage implementation.
	struct FCacheBlobIdentity
	{
		static constexpr uint32 Version = 2;
		static constexpr std::string_view Algorithm = "xxh3-128";
		static constexpr std::string_view Namespace = "values/v2";
		FXxHash128 Hash;
		auto operator==(const FCacheBlobIdentity&) const -> bool = default;
	};
	inline auto BlobIdentity(const FValue& Value) -> FCacheBlobIdentity { return {Value.GetRawHash()}; }
	inline auto GetBlobKey(const FValue& Value) -> FCacheKey
	{
		return FCacheKey::FromHash(FCacheBucket::FromString("Content"), Value.GetRawHash());
	}
	// Independent limits for a manifest allocation and the distinct blobs inflated by a query.
	inline constexpr uint64 MaximumReadBytes = 2ull * 1024 * 1024 * 1024;
	inline constexpr std::string_view CacheRecordNamespace = "records/v6";
	DERIVEDDATACACHE_API auto EncodeCacheManifest(const FCacheRecord& Record) -> std::expected<FSharedByteBuffer, FCacheError>;
	DERIVEDDATACACHE_API auto DecodeCacheManifest(const FCacheKey& Key, FSharedByteBuffer Bytes) -> std::expected<FCacheRecord, FCacheError>;
} // namespace Durin::DerivedData::Private
