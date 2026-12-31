#pragma once

#include "CoreMinimal.h"

#include "HAL/Platform.h"

namespace Durin::ContentBrowser::Private
{
	inline constexpr uint64 MaximumSourceImageBytes = 32ull * 1024ull * 1024ull;

	// Carries decoded RGBA thumbnail pixels and their dimensions.
	struct FDecodedSourceImageThumbnail
	{
		FByteBuffer Pixels;
		uint32 Width = 0;
		uint32 Height = 0;
	};

	auto IsSupportedSourceImageExtension(std::string_view Extension) -> bool;
	auto DecodeSourceImageThumbnail(FByteView Encoded, uint32 MaximumDimension)
		-> std::expected<FDecodedSourceImageThumbnail, std::string>;
} // namespace Durin::ContentBrowser::Private
