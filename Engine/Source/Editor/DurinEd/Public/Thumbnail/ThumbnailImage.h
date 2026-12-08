#pragma once

#include "CoreMinimal.h"
#include "DurinEdAPI.h"
#include "Image/Image.h"

namespace Durin
{
	DURINED_API auto ResizeThumbnailBilinear(const Image::FDecodedImage& Source, uint32 DestinationWidth, uint32 DestinationHeight) -> FByteBuffer;
}
