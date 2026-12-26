#pragma once

#include "CoreMinimal.h"
#include "Serialization/BinaryEncoding.h"

namespace Durin::Testing
{
	inline auto MakeTextureDDS(uint32 DXGI, uint32 Width, uint32 Height,
		uint32 Mips, FByteView Payload, uint32 ArrayCount = 1, uint32 Depth = 0, bool Cube = false) -> FByteBuffer
	{
		FByteBuffer Header(148);
		auto Put = [&](uint32 Offset, uint32 Word) {
			std::ranges::copy(EncodeBinaryInteger(Word), Header.begin() + Offset);
		};
		std::memcpy(Header.data(), "DDS ", 4);
		Put(4, 124);
		Put(8, (Mips > 1 ? 0x21007 : 0x1007) | (Depth ? 0x800000 : 0));
		Put(24, Depth);
		Put(12, Height);
		Put(16, Width);
		Put(28, Mips);
		Put(76, 32);
		Put(80, 4);
		std::memcpy(Header.data() + 84, "DX10", 4);
		Put(108, Mips > 1 ? 0x401008 : (Cube || Depth ? 0x1008 : 0x1000));
		Put(112, Cube ? 0xfe00 : Depth ? 0x200000 : 0);
		Put(128, DXGI);
		Put(132, Depth ? 4 : 3);
		Put(136, Cube ? 4 : 0);
		Put(140, ArrayCount);
		Header.insert(Header.end(), Payload.begin(), Payload.end());
		return Header;
	}

	inline auto WriteTextureDDS(const std::filesystem::path& Path, uint32 DXGI, uint32 Width, uint32 Height,
		uint32 Mips, FByteView Payload, uint32 ArrayCount = 1, uint32 Depth = 0, bool Cube = false) -> bool
	{
		const auto Header = MakeTextureDDS(DXGI, Width, Height, Mips, Payload, ArrayCount, Depth, Cube);
		std::ofstream File(Path, std::ios::binary | std::ios::trunc);
		File.write(reinterpret_cast<const char*>(Header.data()), Header.size());
		return File.good();
	}
}
