#pragma once

#include "CoreMinimal.h"

#define ZSTD_STATIC_LINKING_ONLY
#include <zstd.h>

namespace Durin::SourceBulkCompression
{
	inline auto Encode(FByteView Bytes) -> FByteBuffer
	{
		FByteBuffer Result(ZSTD_compressBound(Bytes.size()));
		const size_t Size = ZSTD_compress(Result.data(), Result.size(), Bytes.data(), Bytes.size(), 3);
		if (ZSTD_isError(Size)) return {};
		Result.resize(Size);
		return Result;
	}

	inline auto Decode(FByteView Bytes, uint64 DecodedSize, uint64 Limit, FByteBuffer& OutBytes) -> bool
	{
		if (DecodedSize == 0 || DecodedSize > Limit) return false;
		ZSTD_frameHeader Header{};
		if (ZSTD_getFrameHeader(&Header, Bytes.data(), Bytes.size()) != 0
			|| Header.frameType != ZSTD_frame || Header.dictID != 0
			|| Header.frameContentSize != DecodedSize
			|| Header.windowSize > Limit) return false;
		const size_t FrameSize = ZSTD_findFrameCompressedSize(Bytes.data(), Bytes.size());
		if (ZSTD_isError(FrameSize) || FrameSize != Bytes.size()) return false;
		std::unique_ptr<ZSTD_DCtx, decltype(&ZSTD_freeDCtx)> Context(
			ZSTD_createDCtx(), &ZSTD_freeDCtx);
		if (!Context || ZSTD_isError(ZSTD_DCtx_setParameter(
			Context.get(), ZSTD_d_windowLogMax, static_cast<int>(std::bit_width(Limit - 1))))) return false;
		FByteBuffer Result(static_cast<size_t>(DecodedSize));
		const size_t Size = ZSTD_decompressDCtx(Context.get(), Result.data(),
			Result.size(), Bytes.data(), Bytes.size());
		if (ZSTD_isError(Size) || Size != DecodedSize) return false;
		OutBytes = std::move(Result);
		return true;
	}
}
