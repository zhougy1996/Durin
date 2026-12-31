#pragma once

#include "CoreMinimal.h"
#include "DerivedDataValue.h"

namespace Durin::DerivedData
{
	// Load verifies the fixed header. Decompress verifies the raw content hash.
	class FCompressedCacheValue
	{
	public:
		static constexpr uint64 HeaderBytes = 64;
		DERIVEDDATACACHE_API static auto Compress(const FValue& Value) -> std::expected<FCompressedCacheValue, FCacheError>;
		DERIVEDDATACACHE_API static auto Load(FSharedByteBuffer Bytes) -> std::expected<FCompressedCacheValue, FCacheError>;
		// Check GetRawSize() against the query or verification budget before decompression.
		DERIVEDDATACACHE_API auto Decompress() const -> std::expected<FValue, FCacheError>;
		auto GetEncoded() const -> FSharedByteBuffer { return Encoded; }
		auto GetRawSize() const -> uint64 { return RawSize; }
		auto GetRawHash() const -> FXxHash128 { return RawHash; }
		auto IsCompressed() const -> bool { return Compressed; }
	private:
		FSharedByteBuffer Encoded;
		FXxHash128 RawHash;
		uint64 RawSize = 0;
		bool Compressed = false;
	};
}
