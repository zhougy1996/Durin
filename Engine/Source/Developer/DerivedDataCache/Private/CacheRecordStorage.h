#pragma once
#include "CoreMinimal.h"
#include "DerivedDataCacheRecord.h"
#include "Serialization/CompactBinary.h"
namespace Durin::DerivedData::Private
{
	// Wire identity/versioning belongs to the local storage implementation.
	struct FCacheBlobIdentity
	{
		static constexpr uint32 Version = 1;
		static constexpr std::string_view Algorithm = "xxh3-128";
		static constexpr std::string_view Namespace = "values/v1";
		FXxHash128 Hash;
		auto operator==(const FCacheBlobIdentity&) const -> bool = default;
	};
	inline auto BlobIdentity(const FValue& Value) -> FCacheBlobIdentity { return {Value.GetRawHash()}; }
	inline constexpr std::string_view CacheRecordNamespace = "records/v5";
	// 8 MiB compact binary body plus the header and checksum.
	inline constexpr uint64 MaximumManifestFileBytes = 8ull * 1024 * 1024 + 32;
	inline constexpr FCbLimits ManifestReadLimits{.MaximumDepth = 40, .MaximumFields = 700000};
	DERIVEDDATACACHE_API auto EncodeCacheManifest(const FCacheRecord& Record) -> std::expected<FSharedByteBuffer, FCacheError>;
	DERIVEDDATACACHE_API auto DecodeCacheManifest(const FCacheKey& Key, FSharedByteBuffer Bytes) -> std::expected<FCacheRecord, FCacheError>;
} // namespace Durin::DerivedData::Private
