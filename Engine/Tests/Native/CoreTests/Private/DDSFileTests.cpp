#include "Image/DDSFile.h"
#include "Serialization/BinaryEncoding.h"

#include <gtest/gtest.h>

namespace Durin::Image
{
	namespace
	{
		void Put(FByteBuffer& Bytes, size_t Offset, uint32 Value)
		{
			std::ranges::copy(EncodeBinaryInteger(Value), Bytes.begin() + Offset);
		}

		auto Header(uint32 Width, uint32 Height, uint32 DXGI = 0) -> FByteBuffer
		{
			FByteBuffer Bytes(DXGI ? 148 : 128);
			std::memcpy(Bytes.data(), "DDS ", 4);
			Put(Bytes, 4, 124);
			Put(Bytes, 8, 0x1007);
			Put(Bytes, 12, Height);
			Put(Bytes, 16, Width);
			Put(Bytes, 76, 32);
			Put(Bytes, 80, 4);
			Put(Bytes, 108, 0x1000);
			if (DXGI)
			{
				std::memcpy(Bytes.data() + 84, "DX10", 4);
				Put(Bytes, 128, DXGI);
				Put(Bytes, 132, 3);
				Put(Bytes, 140, 1);
			}
			else std::memcpy(Bytes.data() + 84, "DXT1", 4);
			return Bytes;
		}

		void RejectHeader(const FByteBuffer& Bytes, EImageError Code = EImageError::InvalidImage)
		{
			const auto Info = FDDSFile::Inspect(Bytes);
			ASSERT_FALSE(Info);
			EXPECT_EQ(Info.error().Code, Code) << Info.error().Message;
			EXPECT_FALSE(Info.error().Message.empty());
		}
	}

	TEST(FDDSFileTests, SourceBudgetBoundariesDoNotAllocatePayloads)
	{
		constexpr uint64 Limit = 512ull << 20;
		for (uint32 Height : {8191u, 8192u, 8193u})
		{
			const auto Info = FDDSFile::Inspect(Header(16384, Height, 28));
			ASSERT_TRUE(Info);
			EXPECT_EQ(Info->FileBytes <= Limit, Height < 8192);
			const auto Layout = GetTightImageLayout({1, 4}, Info->Extent, 0);
			EXPECT_EQ(Layout.EndOffset <= Limit, Height <= 8192);
			EXPECT_EQ(Layout.EndOffset + 148, Info->FileBytes);
		}
	}

	TEST(DDSFileTests, LegacyFourCCAndExactPayload)
	{
		struct FCase { const char* Tag; EDDSFormat Format; uint32 Size; };
		const FCase Cases[] = {
			{"DXT1", EDDSFormat::BC1, 32}, {"DXT3", EDDSFormat::BC2, 64}, {"DXT5", EDDSFormat::BC3, 64},
			{"ATI1", EDDSFormat::BC4, 32}, {"BC4U", EDDSFormat::BC4, 32}, {"BC4S", EDDSFormat::BC4Signed, 32},
			{"ATI2", EDDSFormat::BC5, 64}, {"BC5U", EDDSFormat::BC5, 64}, {"BC5S", EDDSFormat::BC5Signed, 64}
		};
		for (auto [Tag, Format, Size] : Cases)
		{
			SCOPED_TRACE(Tag);
			auto Bytes = Header(7, 5);
			std::memcpy(Bytes.data() + 84, Tag, 4);
			Put(Bytes, 8, 0x81007);
			Put(Bytes, 20, Size);
			auto Info = FDDSFile::Inspect(Bytes);
			ASSERT_TRUE(Info);
			EXPECT_EQ(Info->Format, Format);
			EXPECT_EQ(Info->Gamma, EImageGammaSpace::Unknown);
			EXPECT_EQ(Info->FileBytes, 128 + Size);
			Bytes.resize(128 + Size);
			ASSERT_TRUE(FDDSFile::Open(FSharedByteBuffer::Copy(Bytes)));
			Bytes.pop_back();
			EXPECT_FALSE(FDDSFile::Open(FSharedByteBuffer::Copy(Bytes)));
			Bytes.resize(129 + Size);
			EXPECT_FALSE(FDDSFile::Open(FSharedByteBuffer::Copy(Bytes)));
		}
	}

	TEST(DDSFileTests, NvttNormalXYUsesStandardBC5Storage)
	{
		auto Bytes = Header(1, 1);
		Put(Bytes, 80, 0x80000004);
		std::memcpy(Bytes.data() + 84, "ATI2A2XY", 8);
		auto Info = FDDSFile::Inspect(Bytes);
		ASSERT_TRUE(Info);
		EXPECT_EQ(Info->Format, EDDSFormat::BC5);
		EXPECT_EQ(Info->FileBytes, 128 + 16);
		std::memcpy(Bytes.data() + 88, "A2YX", 4);
		EXPECT_FALSE(FDDSFile::Inspect(Bytes));
	}

	TEST(DDSFileTests, TypedStorageAndTransfer)
	{
		struct FCase { uint32 Code; EDDSFormat Format; uint32 Size; bool SRGB = false; };
		const FCase Cases[] = {
			{10, EDDSFormat::RGBA16F, 8}, {28, EDDSFormat::RGBA8, 4}, {29, EDDSFormat::RGBA8, 4, true},
			{49, EDDSFormat::RG8, 2}, {56, EDDSFormat::R16, 2}, {61, EDDSFormat::R8, 1},
			{71, EDDSFormat::BC1, 8}, {72, EDDSFormat::BC1, 8, true},
			{74, EDDSFormat::BC2, 16}, {75, EDDSFormat::BC2, 16, true},
			{77, EDDSFormat::BC3, 16}, {78, EDDSFormat::BC3, 16, true},
			{80, EDDSFormat::BC4, 8}, {81, EDDSFormat::BC4Signed, 8},
			{83, EDDSFormat::BC5, 16}, {84, EDDSFormat::BC5Signed, 16},
			{87, EDDSFormat::BGRA8, 4}, {88, EDDSFormat::BGRX8, 4},
			{91, EDDSFormat::BGRA8, 4, true}, {93, EDDSFormat::BGRX8, 4, true},
			{95, EDDSFormat::BC6H, 16}, {96, EDDSFormat::BC6HSigned, 16},
			{98, EDDSFormat::BC7, 16}, {99, EDDSFormat::BC7, 16, true}
		};
		for (auto [Code, Format, Size, SRGB] : Cases)
		{
			SCOPED_TRACE(Code);
			auto Bytes = Header(1, 1, Code);
			Put(Bytes, 144, 3);
			Bytes.resize(148 + Size);
			auto File = FDDSFile::Open(FSharedByteBuffer::Take(std::move(Bytes)));
			ASSERT_TRUE(File);
			EXPECT_EQ(File->GetInfo().Format, Format);
			EXPECT_EQ(File->GetInfo().Gamma, SRGB ? EImageGammaSpace::SRGB : EImageGammaSpace::Linear);
			EXPECT_EQ(File->GetInfo().Alpha, EDDSAlpha::Opaque);
			EXPECT_EQ(File->GetRow(0, 0, 0, 0, 0).size(), Size);
		}
	}

	TEST(DDSFileTests, LegacyMasksAndPaddedChain)
	{
		struct FCase { uint32 Flags, Bits, R, G, B, A; EDDSFormat Format; };
		const FCase Cases[] = {
			{0x41, 32, 255, 0xff00, 0xff0000, 0xff000000, EDDSFormat::RGBA8},
			{0x41, 32, 0xff0000, 0xff00, 255, 0xff000000, EDDSFormat::BGRA8},
			{0x40, 32, 0xff0000, 0xff00, 255, 0, EDDSFormat::BGRX8},
			{0x20000, 16, 65535, 0, 0, 0, EDDSFormat::R16},
			{0x20000, 8, 255, 0, 0, 0, EDDSFormat::R8}
		};
		for (auto [Flags, Bits, R, G, B, A, Format] : Cases)
		{
			auto Bytes = Header(3, 2);
			size_t Offset = 80;
			for (uint32 Value : {Flags, 0u, Bits, R, G, B, A})
			{
				Put(Bytes, Offset, Value);
				Offset += 4;
			}
			auto Info = FDDSFile::Inspect(Bytes);
			ASSERT_TRUE(Info);
			EXPECT_EQ(Info->Format, Format);
			Put(Bytes, 96, R);
			RejectHeader(Bytes);
			if (Bits != 8) continue;
			Put(Bytes, 96, 0);
			Put(Bytes, 8, 0x2100f);
			Put(Bytes, 20, 4);
			Put(Bytes, 28, 2);
			Put(Bytes, 108, 0x401008);
			Bytes.resize(140);
			Bytes[132] = std::byte{23};
			Bytes[136] = std::byte{42};
			FSharedByteBuffer Row;
			{
				auto File = FDDSFile::Open(FSharedByteBuffer::Copy(Bytes));
				ASSERT_TRUE(File);
				Row = File->GetRow(0, 0, 0, 0, 1);
				const auto Decoded = File->Decode();
				ASSERT_TRUE(Decoded);
				ASSERT_EQ(Decoded->Mips.size(), 2u);
				EXPECT_EQ(Decoded->Mips[0].GetPixels().size(), 6u);
				EXPECT_EQ(Decoded->Mips[0].GetPixels()[3], std::byte{23});
				EXPECT_EQ(Decoded->Mips[1].GetPixels()[0], std::byte{42});
				auto Tail = File->GetRow(0, 0, 1, 0, 0);
				ASSERT_EQ(Tail.size(), 1u);
				EXPECT_EQ(Tail[0], std::byte{42});
			}
			ASSERT_EQ(Row.size(), 3u);
			EXPECT_EQ(Row[0], std::byte{23});
			Put(Bytes, 20, 2);
			RejectHeader(Bytes);
		}
	}

	TEST(DDSFileTests, OneDimensionalArrayAndLegacyCube)
	{
		auto Bytes = Header(5, 1, 61);
		Put(Bytes, 132, 2);
		Put(Bytes, 140, 2);
		Put(Bytes, 144, 1);
		Bytes.resize(158);
		auto Array = FDDSFile::Open(FSharedByteBuffer::Copy(Bytes));
		ASSERT_TRUE(Array);
		EXPECT_EQ(Array->GetInfo().Dimension, EDDSDimension::Texture1D);
		EXPECT_EQ(Array->GetInfo().Alpha, EDDSAlpha::Straight);
		auto Layer = Array->GetMip(1, 0, 0);
		ASSERT_TRUE(Layer);
		EXPECT_EQ(Layer->FileOffset, 153u);

		Bytes = Header(4, 4);
		Put(Bytes, 108, 0x1008);
		Put(Bytes, 112, 0xfe00);
		Bytes.resize(128 + 6 * 8);
		auto Cube = FDDSFile::Open(FSharedByteBuffer::Copy(Bytes));
		ASSERT_TRUE(Cube);
		EXPECT_EQ(Cube->GetInfo().FaceCount(), 6u);
		Put(Bytes, 112, 0x7e00);
		RejectHeader(Bytes);
	}

	TEST(DDSFileTests, CubeArrayAndVolumeIndexInFileOrder)
	{
		auto Bytes = Header(2, 2, 61);
		Put(Bytes, 8, 0x21007);
		Put(Bytes, 28, 2);
		Put(Bytes, 108, 0x401008);
		Put(Bytes, 136, 4);
		Put(Bytes, 140, 2);
		Bytes.resize(148 + 12 * 5);
		for (uint32 I = 0; I < 12; ++I) Bytes[148 + I * 5] = std::byte(I);
		Bytes.back() = std::byte{99};
		auto Cube = FDDSFile::Open(FSharedByteBuffer::Copy(Bytes));
		ASSERT_TRUE(Cube);
		auto Limited = Cube->Decode({.MaximumDecodedBytes = 59});
		ASSERT_FALSE(Limited);
		EXPECT_EQ(Limited.error().Code, EImageError::ByteLimit);
		auto Decoded = Cube->Decode({.MaximumDecodedBytes = 60});
		ASSERT_TRUE(Decoded);
		ASSERT_EQ(Decoded->Mips.size(), 2u);
		EXPECT_EQ(Decoded->Mips[0].GetInfo().SliceCount, 12u);
		EXPECT_TRUE(Decoded->Mips[0].GetBuffer().SharesStorageWith(Decoded->Mips[1].GetBuffer()));
		EXPECT_EQ(Decoded->Mips[0].GetPixels().size(), 48u);
		EXPECT_EQ(Decoded->Mips[1].GetPixels().size(), 12u);
		for (uint32 I = 0; I < 12; ++I) EXPECT_EQ(Decoded->Mips[0].GetPixels()[I * 4], std::byte(I));
		EXPECT_EQ(Decoded->Mips[1].GetPixels().back(), std::byte{99});
		EXPECT_EQ(Cube->GetInfo().Dimension, EDDSDimension::Cube);
		auto Last = Cube->GetRow(1, 5, 1, 0, 0);
		ASSERT_EQ(Last.size(), 1u);
		EXPECT_EQ(Last[0], std::byte{99});
		for (uint32 Index = 0; Index < 12; ++Index)
		{
			auto Mip = Cube->GetMip(Index / 6, Index % 6, 1);
			ASSERT_TRUE(Mip);
			EXPECT_EQ(Mip->FileOffset, 152 + Index * 5);
		}
		EXPECT_FALSE(Cube->GetMip(2, 0, 0));
		EXPECT_FALSE(Cube->GetMip(0, 6, 0));
		EXPECT_FALSE(Cube->GetMip(0, 0, 2));
		Put(Bytes, 136, 0);
		Put(Bytes, 140, 1);
		Put(Bytes, 132, 4);
		Put(Bytes, 8, 0x821007);
		Put(Bytes, 112, 0x200000);
		Put(Bytes, 24, 3);
		Bytes.resize(148 + 13);
		Bytes[158] = std::byte{77};
		auto Volume = FDDSFile::Open(FSharedByteBuffer::Copy(Bytes));
		ASSERT_TRUE(Volume);
		auto DecodedVolume = Volume->Decode();
		ASSERT_TRUE(DecodedVolume);
		EXPECT_EQ(DecodedVolume->Mips[0].GetInfo().Depth, 3u);
		EXPECT_EQ(DecodedVolume->Mips[0].GetPixels()[10], std::byte{77});
		EXPECT_EQ(DecodedVolume->Mips[1].GetInfo().Depth, 1u);
		const auto Row = Volume->GetRow(0, 0, 0, 2, 1);
		ASSERT_EQ(Row.size(), 2u);
		EXPECT_EQ(Row[0], std::byte{77});
		auto Tail = Volume->GetMip(0, 0, 1);
		ASSERT_TRUE(Tail);
		EXPECT_EQ(Tail->FileOffset, 160u);
		EXPECT_TRUE(Volume->GetRow(0, 0, 0, 3, 0).IsEmpty());
		EXPECT_TRUE(Volume->GetRow(0, 0, 1, 1, 0).IsEmpty());
		EXPECT_TRUE(Volume->GetRow(0, 0, 1, 0, 1).IsEmpty());
		Put(Bytes, 140, 2);
		RejectHeader(Bytes);
	}

	TEST(DDSDecodeTests, CanonicalBlocksMatchIndependentGoldenTexels)
	{
		// Uniform endpoint vectors from Tests/Data/AssetImport/DDS/golden.py, little endian.
		auto Check = [](uint32 Code, std::initializer_list<uint8> Prefix, ERawImageFormat Format,
			std::initializer_list<uint8> Texel)
		{
			SCOPED_TRACE(Code);
			auto Bytes = Header(4, 4, Code);
			for (uint8 Byte : Prefix) Bytes.push_back(std::byte(Byte));
			Bytes.resize(148 + (Code == 71 || Code == 80 || Code == 81 ? 8 : 16));
			auto File = FDDSFile::Open(FSharedByteBuffer::Take(std::move(Bytes)));
			ASSERT_TRUE(File);
			auto Decoded = File->Decode();
			ASSERT_TRUE(Decoded) << Decoded.error().Message;
			ASSERT_EQ(Decoded->Mips.size(), 1u);
			const auto& Image = Decoded->Mips.front();
			EXPECT_EQ(Image.GetInfo().Format, Format);
			ASSERT_EQ(Image.GetPixels().size(), 16 * Texel.size());
			for (size_t I = 0; I < Image.GetPixels().size(); ++I)
				EXPECT_EQ(Image.GetPixels()[I], std::byte(Texel.begin()[I % Texel.size()])) << I;
		};
		using enum ERawImageFormat;
		Check(71, {0, 248}, RGBA8, {255, 0, 0, 255});
		Check(71, {0, 0, 255, 255, 255, 255, 255, 255}, RGBA8, {0, 0, 0, 0});
		Check(74, {170, 170, 170, 170, 170, 170, 170, 170, 0, 248}, RGBA8, {255, 0, 0, 170});
		Check(77, {85, 0, 0, 0, 0, 0, 0, 0, 0, 248}, RGBA8, {255, 0, 0, 85});
		Check(80, {136}, G8, {136});
		Check(81, {128}, R16F, {0, 188});
		Check(83, {128, 0, 0, 0, 0, 0, 0, 0, 127}, RG8, {128, 127});
		Check(84, {128, 0, 0, 0, 0, 0, 0, 0, 127}, RGBA16F, {0, 188, 0, 60, 0, 0, 0, 60});
		Check(95, {0xe3, 0x7f, 0, 1}, RGBA16F, {255, 123, 15, 62, 0, 0, 0, 60});
		Check(96, {3, 192, 255, 0, 6}, RGBA16F, {255, 251, 255, 123, 31, 190, 0, 60});
		for (uint32 Mode = 0; Mode < 8; ++Mode)
			Check(98, {uint8(1u << Mode)}, RGBA8, {0, 0, 0, uint8(Mode < 4 ? 255 : 0)});
		Check(98, {192, 63, 0, 0, 0, 1, 126, 128}, RGBA8, {255, 1, 65, 127});
	}

	TEST(DDSDecodeTests, CropsAsymmetricBlocksBeforeCheckingAlpha)
	{
		auto Bytes = Header(7, 5, 72);
		Put(Bytes, 144, 3);
		Bytes.resize(148 + 32);
		// Four distinct BC1 solid endpoints. Bottom-right indices outside 3x1 are transparent.
		Put(Bytes, 148, 0xf800);
		Put(Bytes, 156, 0x07e0);
		Put(Bytes, 164, 0x001f);
		Put(Bytes, 172, 0xffff0000);
		Put(Bytes, 176, 0xffffffc0);
		auto File = FDDSFile::Open(FSharedByteBuffer::Copy(Bytes));
		ASSERT_TRUE(File);
		auto Result = File->Decode();
		ASSERT_TRUE(Result);
		EXPECT_FALSE(Result->bHasTransparency);
		const auto& Image = Result->Mips.front();
		EXPECT_EQ(Image.GetInfo().GammaSpace, EImageGammaSpace::SRGB);
		ASSERT_EQ(Image.GetPixels().size(), 140u);
		for (uint32 Y = 0; Y < 5; ++Y)
			for (uint32 X = 0; X < 7; ++X)
			{
				const auto Pixel = Image.GetPixels().subspan((Y * 7 + X) * 4, 4);
				for (uint32 C = 0; C < 3; ++C)
					EXPECT_EQ(Pixel[C], std::byte(C == (Y / 4) * 2 + X / 4 ? 255 : 0));
				EXPECT_EQ(Pixel[3], std::byte{255});
			}
		Put(Bytes, 176, 0xfffffff0);
		File = FDDSFile::Open(FSharedByteBuffer::Copy(Bytes));
		ASSERT_TRUE(File);
		EXPECT_FALSE(File->Decode());
		Put(Bytes, 144, 0);
		File = FDDSFile::Open(FSharedByteBuffer::Copy(Bytes));
		ASSERT_TRUE(File);
		Result = File->Decode();
		ASSERT_TRUE(Result);
		EXPECT_TRUE(Result->bHasTransparency);
	}

	TEST(DDSDecodeTests, NormalizesRawRowsAndRejectsNonFiniteHalf)
	{
		auto Check = [](uint32 Code, std::initializer_list<uint8> Input, std::initializer_list<uint8> Output)
		{
			auto Bytes = Header(1, 1, Code);
			for (uint8 Byte : Input) Bytes.push_back(std::byte(Byte));
			auto File = FDDSFile::Open(FSharedByteBuffer::Take(std::move(Bytes)));
			ASSERT_TRUE(File);
			auto Result = File->Decode();
			ASSERT_TRUE(Result);
			auto Pixels = Result->Mips.front().GetPixels();
			ASSERT_EQ(Pixels.size(), Output.size());
			size_t I = 0;
			for (uint8 Byte : Output) EXPECT_EQ(Pixels[I++], std::byte(Byte));
		};
		Check(28, {1, 2, 3, 4}, {1, 2, 3, 4});
		Check(87, {1, 2, 3, 4}, {3, 2, 1, 4});
		Check(88, {1, 2, 3, 4}, {3, 2, 1, 255});
		Check(49, {128, 66}, {128, 66});
		Check(56, {52, 18}, {52, 18});
		Check(54, {0, 188}, {0, 188});
		Check(10, {0, 64, 0, 188, 0, 0, 0, 60}, {0, 64, 0, 188, 0, 0, 0, 60});
		for (uint32 Half : {0x7c00, 0xfc00, 0x7e01})
		{
			for (uint32 DXGI : {10u, 54u})
			{
				auto Bytes = Header(1, 1, DXGI);
				Bytes.resize(156);
				Put(Bytes, 148, Half);
				if (DXGI == 54) Bytes.resize(150);
				auto File = FDDSFile::Open(FSharedByteBuffer::Take(std::move(Bytes)));
				ASSERT_TRUE(File);
				EXPECT_FALSE(File->Decode());
			}
		}
	}

	TEST(DDSDecodeTests, AlphaGradientAndTransparentMipTail)
	{
		auto Bytes = Header(4, 4, 74);
		Bytes.resize(164);
		for (uint32 I = 0; I < 8; ++I) Bytes[148 + I] = std::byte(2 * I | ((2 * I + 1) << 4));
		auto File = FDDSFile::Open(FSharedByteBuffer::Take(std::move(Bytes)));
		ASSERT_TRUE(File);
		auto Result = File->Decode();
		ASSERT_TRUE(Result);
		for (uint32 I = 0; I < 16; ++I)
			EXPECT_EQ(Result->Mips.front().GetPixels()[I * 4 + 3], std::byte(I * 17));

		Bytes = Header(2, 1, 28);
		Put(Bytes, 8, 0x21007);
		Put(Bytes, 28, 2);
		Put(Bytes, 108, 0x401008);
		Bytes.resize(160, std::byte{255});
		Bytes.back() = std::byte{0};
		File = FDDSFile::Open(FSharedByteBuffer::Copy(Bytes));
		ASSERT_TRUE(File);
		Result = File->Decode();
		ASSERT_TRUE(Result);
		EXPECT_TRUE(Result->bHasTransparency);
		Put(Bytes, 144, 3);
		File = FDDSFile::Open(FSharedByteBuffer::Copy(Bytes));
		ASSERT_TRUE(File);
		EXPECT_FALSE(File->Decode());
	}

	TEST(DDSDecodeTests, AllBC6ModesAcceptZeroEndpoints)
	{
		for (uint32 Code : {95, 96})
			for (uint32 Prefix : {0, 1, 2, 6, 10, 14, 18, 22, 26, 30, 3, 7, 11, 15})
			{
				auto Bytes = Header(1, 1, Code);
				Bytes.resize(164);
				Bytes[148] = std::byte(Prefix);
				auto File = FDDSFile::Open(FSharedByteBuffer::Take(std::move(Bytes)));
				ASSERT_TRUE(File);
				auto Result = File->Decode();
				ASSERT_TRUE(Result) << Prefix;
				const auto Pixel = Result->Mips.front().GetPixels();
				ASSERT_EQ(Pixel.size(), 8u);
				for (size_t I = 0; I < 7; ++I) EXPECT_EQ(Pixel[I], std::byte{0});
				EXPECT_EQ(Pixel[7], std::byte{60});
			}
	}

	TEST(DDSDecodeTests, RejectsReservedModesAndDiscardsPartialResults)
	{
		for (uint32 Prefix : {0, 19, 23, 27, 31})
		{
			auto Bytes = Header(5, 4, Prefix ? 95 : 98);
			Bytes.resize(180);
			Bytes[148] = std::byte{1};
			Bytes[164] = std::byte(Prefix);
			auto File = FDDSFile::Open(FSharedByteBuffer::Take(std::move(Bytes)));
			ASSERT_TRUE(File);
			auto Result = File->Decode();
			ASSERT_FALSE(Result);
			EXPECT_EQ(Result.error().Code, EImageError::InvalidImage);
		}
	}

	TEST(DDSFileTests, HeaderValidationRejectsContradictionsBeforePayloadChecks)
	{
		auto Bytes = Header(4, 4, 71);
		for (size_t Size = 0; Size < Bytes.size(); ++Size)
			EXPECT_FALSE(FDDSFile::Inspect(FByteView(Bytes).first(Size)));
		struct FChange { uint32 Offset, Value; EImageError Error = EImageError::InvalidImage; };
		const FChange Changes[] = {
			{0, 0}, {4, 123}, {8, 0}, {12, 0}, {16, 0}, {24, 2}, {28, 2}, {76, 24}, {80, 5},
			{108, 0}, {112, 0x600}, {112, 0x200000}, {132, 2}, {132, 4}, {132, 5}, {136, 4},
			{140, 0}, {144, 7}, {8, 0x81007}, {8, 0x100f}, {8, 0x8100f},
			{128, 70, EImageError::UnsupportedFormat}, {144, 2, EImageError::UnsupportedFormat},
			{144, 4, EImageError::UnsupportedFormat}, {140, UINT32_MAX, EImageError::ByteLimit}
		};
		for (auto [Offset, Value, Code] : Changes)
		{
			SCOPED_TRACE(Offset);
			auto Changed = Bytes;
			Put(Changed, Offset, Value);
			RejectHeader(Changed, Code);
		}
		Put(Bytes, 8, 0x21007);
		Put(Bytes, 108, 0x401008);
		Put(Bytes, 28, 2);
		RejectHeader(Bytes, EImageError::UnsupportedFormat);
		Put(Bytes, 28, 4);
		EXPECT_FALSE(FDDSFile::Inspect(Bytes));
		for (auto Tag : {"DXT2", "DXT4", "BC7L"})
		{
			auto Legacy = Header(4, 4);
			std::memcpy(Legacy.data() + 84, Tag, 4);
			RejectHeader(Legacy, EImageError::UnsupportedFormat);
		}
		EXPECT_FALSE(FDDSFile::Inspect(Header(UINT32_MAX, UINT32_MAX, 10)));
		auto Large = Header(UINT32_MAX, UINT32_MAX, 61);
		Put(Large, 140, 2);
		EXPECT_FALSE(FDDSFile::Inspect(Large));
	}
}
