#pragma once

#include "CoreMinimal.h"

namespace Durin
{
	struct FObjectThumbnail
	{
		uint32 Width = 0;
		uint32 Height = 0;
		FByteBuffer CompressedImageData;

		auto operator==(const FObjectThumbnail&) const -> bool = default;
	};

	// Keys are package-relative export paths, e.g. "Asset" or "Asset/Component".
	using FThumbnailMap = std::map<std::string, FObjectThumbnail>;
}
