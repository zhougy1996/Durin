#include "Serialization/BinaryFormat.h"

namespace Durin
{
	auto WriteBinaryHeader(FMemoryWriter& Writer, const FBinaryFormatHeader& Header) -> void
	{
		std::array<std::byte, 16> Bytes;
		size_t Offset = 0;
		for (uint32 Field : {Header.Magic, Header.SchemaVersion, Header.FormatVersion, Header.Marker})
		{
			std::ranges::copy(EncodeBinaryInteger(Field), Bytes.begin() + Offset);
			Offset += sizeof(Field);
		}
		Writer.WriteBytes(Bytes);
	}

	auto ReadAndValidateBinaryHeader(FMemoryReader& Reader, uint32 ExpectedMagic, uint32 ExpectedSchemaVersion,
		uint32 ExpectedFormatVersion, FBinaryFormatHeader* OutHeader) -> bool
	{
		FBinaryFormatHeader Header;
		if (!Reader.ReadInteger(Header.Magic) || !Reader.ReadInteger(Header.SchemaVersion)
			|| !Reader.ReadInteger(Header.FormatVersion) || !Reader.ReadInteger(Header.Marker)) return false;
		if (OutHeader) *OutHeader = Header;
		return Header.Magic == ExpectedMagic && Header.SchemaVersion == ExpectedSchemaVersion
			&& Header.FormatVersion == ExpectedFormatVersion && Header.Marker == BinaryFormatMarker;
	}
} // namespace Durin
