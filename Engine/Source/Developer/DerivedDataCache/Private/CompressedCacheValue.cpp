#include "CompressedCacheValue.h"
#include "Serialization/BinaryFormat.h"
#include "Serialization/MemoryArchive.h"
#include <zstd.h>
#include <zstd_errors.h>

namespace Durin::DerivedData
{
	namespace
	{
		constexpr uint32 BlobMagic = 0x56424444; // DDBV
		auto TooLarge() { return std::unexpected(FCacheError{ECacheError::ValueTooLarge, "Value exceeds cache size limit."}); }
		auto Corrupt() { return std::unexpected(FCacheError{ECacheError::Corrupt, "Cache value blob is malformed or has invalid content."}); }
	}

	auto FCompressedCacheValue::Compress(const FValue& Value) -> std::expected<FCompressedCacheValue, FCacheError>
	try
	{
		if (!Value.HasData() || Value.GetRawHash().IsZero())
			return std::unexpected(FCacheError{ECacheError::InvalidRequest, "Compression requires resident value data."});
		const uint64 RawSize = Value.GetRawSize();
		FByteBuffer Compressed;
		FByteView Payload = Value.GetData().GetBytes();
		bool UseCompression = false;
		if (RawSize >= 256)
		{
			Compressed.resize(RawSize);
			const auto Size = ZSTD_compress(Compressed.data(), Compressed.size(), Payload.data(), Payload.size(), 3);
			if (!ZSTD_isError(Size) && Size < RawSize)
			{ Compressed.resize(Size); Payload = Compressed; UseCompression = true; }
			else if (ZSTD_isError(Size) && ZSTD_getErrorCode(Size) != ZSTD_error_dstSize_tooSmall)
				return std::unexpected(FCacheError{ECacheError::StorageFailure, "Zstd value compression failed."});
		}
		if (!UseCompression) FByteBuffer{}.swap(Compressed);
		FByteBuffer WStorage;
		FMemoryWriter W(WStorage); W.Reserve(Payload.size() + EnvelopeBytes);
		WriteBinaryHeader(W, {BlobMagic, 1, uint32(UseCompression)});
		W.WriteHash128(Value.GetRawHash()); W.WriteInteger<uint64>(RawSize); W.WriteInteger<uint64>(Payload.size()); W.WriteBytes(Payload);
		W.WriteHash128(FXxHash128::HashBuffer(WStorage));
		if (W.IsError()) return TooLarge();
		FCompressedCacheValue Result; Result.Encoded = FSharedByteBuffer::Take(std::move(WStorage));
		Result.RawHash = Value.GetRawHash(); Result.RawSize = RawSize; Result.Compressed = UseCompression; return Result;
	}
	catch (const std::bad_alloc&) { return std::unexpected(FCacheError{ECacheError::StorageFailure, "Value compression allocation failed."}); }

	auto FCompressedCacheValue::Load(FSharedByteBuffer Bytes, uint64 MaximumRawBytes) -> std::expected<FCompressedCacheValue, FCacheError>
	{
		if (Bytes.GetSize() < EnvelopeBytes) return Corrupt();
		const uint64 BodySize = Bytes.GetSize() - 16;
		FMemoryReader Trailer(Bytes.MakeView(BodySize, 16).GetBytes()); FXxHash128 Hash;
		if (!Trailer.ReadHash128(Hash) || Hash != FXxHash128::HashBuffer(Bytes.MakeView(0, BodySize).GetBytes())) return Corrupt();
		FMemoryReader R(Bytes.MakeView(0, BodySize).GetBytes()); FBinaryFormatHeader Header;
		uint32 Format = 0; if (!ReadLittleEndianAt(Bytes.GetBytes(), 8, Format) || Format > 1) return Corrupt();
		FCompressedCacheValue Result; uint64 PayloadSize = 0; FByteView Payload;
		if (!ReadAndValidateBinaryHeader(R, BlobMagic, 1, Format, &Header) || !R.ReadHash128(Result.RawHash)
			|| Result.RawHash.IsZero() || !R.ReadInteger<uint64>(Result.RawSize) || !R.ReadInteger<uint64>(PayloadSize)) return Corrupt();
		if (Result.RawSize > MaximumRawBytes || Result.RawSize > FByteBuffer{}.max_size()) return TooLarge();
		if (!R.ReadRegion(PayloadSize, Payload, Result.RawSize) || !R.IsAtEnd()) return Corrupt();
		if (Format == 0 && PayloadSize != Result.RawSize) return Corrupt();
		if (Format == 1 && (ZSTD_getFrameContentSize(Payload.data(), Payload.size()) != Result.RawSize
			|| ZSTD_findFrameCompressedSize(Payload.data(), Payload.size()) != Payload.size())) return Corrupt();
		Result.Compressed = Format == 1; Result.Encoded = std::move(Bytes); return Result;
	}

	auto FCompressedCacheValue::Decompress() const -> std::expected<FValue, FCacheError>
	try
	{
		if (Encoded.IsEmpty()) return Corrupt();
		FSharedByteBuffer Raw;
		if (!Compressed) Raw = Encoded.MakeView(48, RawSize);
		else
		{
			FByteBuffer Bytes(RawSize); const auto Frame = Encoded.MakeView(48, Encoded.GetSize() - EnvelopeBytes);
			if (ZSTD_decompress(Bytes.data(), Bytes.size(), Frame.data(), Frame.size()) != RawSize) return Corrupt();
			Raw = FSharedByteBuffer::Take(std::move(Bytes));
		}
		FValue Value(std::move(Raw)); if (Value.GetRawHash() != RawHash) return Corrupt(); return Value;
	}
	catch (const std::bad_alloc&) { return std::unexpected(FCacheError{ECacheError::StorageFailure, "Value decompression allocation failed."}); }
}
