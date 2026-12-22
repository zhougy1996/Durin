#pragma once

#include "Misc/CoreTypes.h"
#include "Containers/ContainersFwd.h"

#include "CoreAPI.h"
#include "HAL/Platform.h"
#include "Image/Image.h"

namespace Durin::Image
{
	// Encodes tightly packed, top-left-origin RGBA8 pixels as a compressed PNG.
	// Failure clears OutEncodedBytes.
	CORE_API auto EncodeRgba8Png(
		FByteView Pixels,
		uint32 Width,
		uint32 Height,
		FByteBuffer& OutEncodedBytes) -> bool;
	CORE_API auto EncodeRgba8Png(
		FImageView Image,
		FByteBuffer& OutEncodedBytes) -> bool;

	// Convert tightly packed top-down float RGBA to a bottom-up RGB Portable Float Map.
	CORE_API auto EncodeRgba32fPfm(FByteView Pixels, uint32 Width, uint32 Height, FByteBuffer& Encoded) -> bool;
} // namespace Durin::Image
