#include "Image/DDSFile.h"
#include "ImageHalf.h"

#define BCDECDEF static inline
#define BCDEC_BC4BC5_PRECISE
#define BCDEC_IMPLEMENTATION
#include <bcdec.h>

// Keep the MIT notice in distributed Core binaries even with dead code elimination.
extern "C" DLLEXPORT const char DurinBcdecNotice[] = R"(bcdec 0.985 - MIT License
Copyright (c) 2022 Sergii Kudlai

Permission is hereby granted, free of charge, to any person obtaining a copy of
this software and associated documentation files (the "Software"), to deal in
the Software without restriction, including without limitation the rights to
use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies
of the Software, and to permit persons to whom the Software is furnished to do
so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
)";

namespace Durin::Image
{
	namespace
	{
		static_assert(char(-1) < 0, "bcdec reads signed BC4 and BC5 endpoints through plain char");
		static_assert(std::endian::native == std::endian::little);

		struct FBlockPixels
		{
			alignas(16) std::byte Bytes[16 * 8];
		};

		// bcdec byte formats take byte strides, while float and half strides count elements.
		auto DecodeBlock(EDDSFormat Format, FByteView Block, FBlockPixels& Output) -> bool
		{
			auto* Dest = Output.Bytes;
			const auto* Data = Block.data();
			const uint8 Prefix = std::to_integer<uint8>(Block.front());
			switch (Format)
			{
			case EDDSFormat::BC1: bcdec_bc1(Data, Dest, 16); break;
			case EDDSFormat::BC2: bcdec_bc2(Data, Dest, 16); break;
			case EDDSFormat::BC3: bcdec_bc3(Data, Dest, 16); break;
			case EDDSFormat::BC4: bcdec_bc4(Data, Dest, 4, 0); break;
			case EDDSFormat::BC5: bcdec_bc5(Data, Dest, 8, 0); break;
			case EDDSFormat::BC4Signed:
			case EDDSFormat::BC5Signed:
			{
				float Values[32];
				const bool Pair = Format == EDDSFormat::BC5Signed;
				if (Pair) bcdec_bc5_float(Data, Values, 8, 1);
				else bcdec_bc4_float(Data, Values, 4, 1);
				for (uint32 I = 0; I < 16; ++I)
				{
					const uint16 Pixel[] = {FloatToHalf(Values[Pair ? I * 2 : I]),
						Pair ? FloatToHalf(Values[I * 2 + 1]) : uint16(0), 0, 0x3c00};
					std::memcpy(Dest + I * (Pair ? 8 : 2), Pixel, Pair ? 8 : 2);
				}
				break;
			}
			case EDDSFormat::BC6H:
			case EDDSFormat::BC6HSigned:
			{
				// Reserved five-bit modes 19, 23, 27 and 31 otherwise silently decode to black.
				if ((Prefix & 0x13) == 0x13) return false;
				uint16 RGB[48];
				bcdec_bc6h_half(Data, RGB, 12, Format == EDDSFormat::BC6HSigned);
				for (uint32 I = 0; I < 16; ++I)
				{
					const uint16 Pixel[] = {RGB[I * 3], RGB[I * 3 + 1], RGB[I * 3 + 2], 0x3c00};
					std::memcpy(Dest + I * 8, Pixel, 8);
				}
				break;
			}
			case EDDSFormat::BC7:
				if (!Prefix) return false;
				bcdec_bc7(Data, Dest, 16);
				break;
			default: return false;
			}
			return true;
		}

		auto DecodeRawRow(EDDSFormat Format, FByteView Row, std::byte* Dest) -> void
		{
			if (Format != EDDSFormat::BGRA8 && Format != EDDSFormat::BGRX8)
			{
				std::memcpy(Dest, Row.data(), Row.size());
				return;
			}
			for (size_t I = 0; I < Row.size(); I += 4)
			{
				Dest[I] = Row[I + 2];
				Dest[I + 1] = Row[I + 1];
				Dest[I + 2] = Row[I];
				Dest[I + 3] = Format == EDDSFormat::BGRX8 ? std::byte{255} : Row[I + 3];
			}
		}

		// Inspect only visible pixels. Padding texels of a partial BC block have no alpha semantics.
		auto CheckPixels(const FDDSInfo& Info, FByteView Pixels, bool& Transparent) -> bool
		{
			if (Info.DecodedFormat == ERawImageFormat::RGBA8)
			{
				for (size_t I = 3; I < Pixels.size(); I += 4)
					Transparent |= Pixels[I] != std::byte{255};
			}
			else if (Info.Format == EDDSFormat::RGBA16F || Info.Format == EDDSFormat::R16F)
			{
				for (size_t I = 0; I < Pixels.size(); I += sizeof(uint16))
				{
					uint16 Value;
					std::memcpy(&Value, Pixels.data() + I, sizeof(Value));
					if ((Value & 0x7c00) == 0x7c00) return false;
					if (Info.Format == EDDSFormat::RGBA16F && I % 8 == 6) Transparent |= Value != 0x3c00;
				}
			}
			return !Transparent || Info.Alpha != EDDSAlpha::Opaque;
		}

		struct FOutputMip
		{
			FImageInfo Image;
			FTightImageLayout Layout;
			uint64 Offset;
		};

		auto DecodePlane(const FDDSFile& File, const FOutputMip& Output,
			uint32 Mip, uint32 Slice, uint32 Z, std::byte* Dest, bool& Transparent) -> std::expected<void, FImageError>
		{
			const auto& Info = File.GetInfo();
			const auto& Layout = Output.Layout;
			const uint32 Step = Info.Block.Size;
			const uint32 PixelBytes = GetRawImageFormatInfo(Info.DecodedFormat).BytesPerPixel;
			for (uint32 Y = 0; Y < Output.Image.Height; Y += Step)
			{
				const auto Source = File.GetRow(Slice / Info.FaceCount(), Slice % Info.FaceCount(), Mip, Z, Y / Step);
				const auto Row = Source.GetBytes();
				if (Row.empty()) return std::unexpected(FImageError{EImageError::InvalidImage, "Missing DDS row"});
				auto* Line = Dest + Y * Layout.RowPitch;
				const uint32 Rows = std::min(Step, Output.Image.Height - Y);
				if (Step == 1) DecodeRawRow(Info.Format, Row, Line);
				else
				{
					for (uint32 X = 0; X < Output.Image.Width; X += Step)
					{
						const auto Block = Row.subspan(size_t(X / Step) * Info.Block.Bytes, Info.Block.Bytes);
						FBlockPixels Pixels;
						if (!DecodeBlock(Info.Format, Block, Pixels))
							return std::unexpected(FImageError{EImageError::InvalidImage,
								std::format("Invalid DDS block at mip {}, slice {}, depth {}, x {}, y {}", Mip, Slice, Z, X, Y)});
						const size_t CopyBytes = std::min(Step, Output.Image.Width - X) * PixelBytes;
						for (uint32 I = 0; I < Rows; ++I)
							std::memcpy(Line + I * Layout.RowPitch + X * PixelBytes, Pixels.Bytes + I * Step * PixelBytes, CopyBytes);
					}
				}
				if (!CheckPixels(Info, {Line, size_t(Rows * Layout.RowPitch)}, Transparent))
					return std::unexpected(FImageError{EImageError::InvalidImage,
						std::format("Non-finite or inconsistent opaque DDS pixels at mip {}, slice {}, depth {}, row {}", Mip, Slice, Z, Y)});
			}
			return {};
		}
	}

	auto FDDSFile::Decode(const FDDSDecodeOptions& Options) const -> std::expected<FDecodedDDS, FImageError>
	{
		const uint64 Limit = std::min(MaximumRawImageBytes, Options.MaximumDecodedBytes);
		const uint32 Slices = Info.ArrayCount * Info.FaceCount();
		const uint32 PixelBytes = GetRawImageFormatInfo(Info.DecodedFormat).BytesPerPixel;
		std::array<FOutputMip, std::tuple_size_v<decltype(Mips)>> Outputs;
		uint64 Total = 0;
		for (uint32 Mip = 0; Mip < Info.MipCount; ++Mip)
		{
			auto Extent = Mips[Mip].Extent;
			Extent.SliceCount = Slices;
			const auto Layout = GetTightImageLayout({1, PixelBytes}, Extent, Total);
			if (!Layout.TotalBytes || Layout.EndOffset > Limit)
				return std::unexpected(FImageError{EImageError::ByteLimit,
					std::format("DDS decoded size exceeds {} bytes at mip {}", Limit, Mip)});
			Outputs[Mip] = {{Extent.Width, Extent.Height, Extent.Depth, Slices, Info.DecodedFormat, Info.Gamma}, Layout, Total};
			Total = Layout.EndOffset;
		}

		FByteBuffer Pixels(static_cast<size_t>(Total));
		FDecodedDDS Result{.Source = Info};
		for (uint32 Mip = 0; Mip < Info.MipCount; ++Mip)
		{
			const auto& Output = Outputs[Mip];
			auto* Dest = Pixels.data() + Output.Offset;
			for (uint32 Slice = 0; Slice < Slices; ++Slice)
				for (uint32 Z = 0; Z < Output.Image.Depth; ++Z)
				{
					if (auto Status = DecodePlane(*this, Output, Mip, Slice, Z, Dest, Result.bHasTransparency); !Status)
						return std::unexpected(Status.error());
					Dest += Output.Layout.SlicePitch;
				}
		}
		const auto Buffer = FSharedByteBuffer::Take(std::move(Pixels));
		Result.Mips.reserve(Info.MipCount);
		for (uint32 Mip = 0; Mip < Info.MipCount; ++Mip)
			Result.Mips.emplace_back(Outputs[Mip].Image, Buffer, Outputs[Mip].Offset);
		return Result;
	}
}
