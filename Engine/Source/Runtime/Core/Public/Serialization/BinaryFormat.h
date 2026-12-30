#pragma once

#include "Misc/CoreStd.h"
#include "Misc/CoreTypes.h"
#include "Containers/ContainersFwd.h"

#include "CoreAPI.h"
#include "Serialization/MemoryArchive.h"

namespace Durin
{
	inline constexpr uint32 BinaryFormatMarker = 0x01020304;
	// Identifies a versioned binary family, schema, payload format, and byte order.
	struct FBinaryFormatHeader
	{
		uint32 Magic = 0;
		uint32 SchemaVersion = 0;
		uint32 FormatVersion = 0;
		uint32 Marker = BinaryFormatMarker;
	};

	CORE_API auto WriteBinaryHeader(FMemoryWriter& Writer, const FBinaryFormatHeader& Header) -> void;
	CORE_API auto ReadAndValidateBinaryHeader(FMemoryReader& Reader, uint32 ExpectedMagic, uint32 ExpectedSchemaVersion,
		uint32 ExpectedFormatVersion, FBinaryFormatHeader* OutHeader = nullptr) -> bool;
}
