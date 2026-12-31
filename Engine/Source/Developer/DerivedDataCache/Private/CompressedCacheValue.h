#pragma once

#include "CoreMinimal.h"
#include "DerivedDataValue.h"

namespace Durin::DerivedData
{
	// Immutable, self-validating blob. Codec versions do not participate in action identity.
	class FCompressedCacheValue
	{
	public:
		static constexpr uint64 EnvelopeBytes = 64;
		DERIVEDDATACACHE_API static auto Compress(const FValue& Value) -> std::expected<FCompressedCacheValue, FCacheError>;
		DERIVEDDATACACHE_API static auto Load(FSharedByteBuffer Bytes, uint64 MaximumRawBytes) -> std::expected<FCompressedCacheValue, FCacheError>;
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
