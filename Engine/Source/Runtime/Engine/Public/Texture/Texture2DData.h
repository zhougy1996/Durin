#pragma once

#include "CoreMinimal.h"

#include "EngineAPI.h"
#include "PixelFormat.h"

namespace Durin
{
	class FArchive;

	// Retains immutable platform bytes; producers freeze owned writable storage
	// only after all compression/projection work has completed.
	struct FTexture2DMipData
	{
		FSharedByteBuffer Pixels;
		uint32 Width = 0;
		uint32 Height = 0;
		uint32 RowPitch = 0;

		ENGINE_API auto IsValid(EPixelFormat PixelFormat) const -> bool;
	};

	// Owns the pixel format and complete mip chain consumed by the render resource.
	struct FTexturePlatformData
	{
		std::vector<FTexture2DMipData> Mips;
		EPixelFormat PixelFormat = EPixelFormat::Unknown;

		ENGINE_API auto IsValid() const -> bool;
		// Loads canonical TXPL in place; discard failures and check the owning byte boundary.
		ENGINE_API auto Serialize(
			FArchive& Ar) -> void;
	};

}
