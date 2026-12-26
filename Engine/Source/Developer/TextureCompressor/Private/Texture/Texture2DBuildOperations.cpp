#include "Texture/Texture2DBuildOperations.h"

#include "Texture/TextureHalf.h"
#include "Texture/TextureBuildTarget.h"
#include "Texture/TextureMipBuilder.h"

namespace Durin
{
	namespace
	{
		using Image::ERawImageFormat;

		auto BuildLinearMips(const FTexture2DBuildInput& Request, EPixelFormat Format)
			-> std::expected<FTexturePlatformData, std::string>
		{
			const auto& Base = Request.SourceMips.front().GetInfo();
			FTexturePlatformData Product;
			Product.PixelFormat = Format;
			const bool Half = Base.Format == ERawImageFormat::R16F || Base.Format == ERawImageFormat::RGBA16F;
			const uint32 Channels = Image::GetRawImageFormatInfo(Base.Format).ChannelCount;
			const uint32 Step = Half || Base.Format == ERawImageFormat::G16 ? 2 : 1;
			for (const auto& Image : Request.SourceMips)
			{
				const auto& Info = Image.GetInfo();
				const auto Layout = GetPixelFormatLayout(Product.PixelFormat, Info.Width, Info.Height);
				if (Image.GetPixels().size() != Layout.DataSize)
					return std::unexpected("Linear texture output layout does not match the source.");
				if (Half)
				{
					const auto Pixels = Image.GetPixels();
					for (size_t Offset = 0; Offset < Pixels.size(); Offset += 2)
					{
						uint16 Bits;
						std::memcpy(&Bits, Pixels.data() + Offset, 2);
						if ((Bits & 0x7c00u) == 0x7c00u)
							return std::unexpected("Non-finite Texture2D channel.");
					}
				}
				Product.Mips.push_back({Image.GetView().GetBuffer(), Info.Width, Info.Height, uint32(Layout.RowPitch)});
			}
			while (Request.SourceMips.size() == 1 && (Product.Mips.back().Width > 1 || Product.Mips.back().Height > 1))
			{
				const auto& Prev = Product.Mips.back();
				const auto Source = Prev.Pixels.GetBytes();
				const uint32 W = std::max(1u, Prev.Width / 2), H = std::max(1u, Prev.Height / 2);
				const auto Layout = GetPixelFormatLayout(Product.PixelFormat, W, H);
				FByteBuffer Bytes(Layout.DataSize);
				// Partition odd extents without losing the last row or column.
				for (uint32 Y = 0; Y < H; ++Y)
					for (uint32 X = 0; X < W; ++X)
						for (uint32 C = 0; C < Channels; ++C)
						{
							double Sum = 0;
							uint32 Count = 0;
							for (uint32 SY = Y * Prev.Height / H; SY < (Y + 1) * Prev.Height / H; ++SY)
								for (uint32 SX = X * Prev.Width / W; SX < (X + 1) * Prev.Width / W; ++SX)
								{
									const auto* Pixel = Source.data() + SY * Prev.RowPitch + (SX * Channels + C) * Step;
									uint16 Bits = 0;
									std::memcpy(&Bits, Pixel, Step);
									Sum += Half ? TextureCompressorPrivate::HalfToFloat(Bits) : float(Bits);
									++Count;
								}
							const uint16 Value = Half ? TextureCompressorPrivate::FloatToHalf(float(Sum / Count))
								: static_cast<uint16>(Sum / Count + 0.5);
							std::memcpy(Bytes.data() + Y * Layout.RowPitch + (X * Channels + C) * Step, &Value, Step);
						}
				Product.Mips.push_back({FSharedByteBuffer::Take(std::move(Bytes)), W, H, uint32(Layout.RowPitch)});
			}
			const auto Limit = Request.Settings.MaxResolution;
			while (Limit && Product.Mips.size() > 1 && std::max(Product.Mips.front().Width, Product.Mips.front().Height) > Limit)
				Product.Mips.erase(Product.Mips.begin());
			if (!Product.IsValid())
				return std::unexpected("Invalid linear Texture2D output.");
			return Product;
		}

		auto ExpandNormalXY(const Image::FImage& Mip) -> std::expected<Image::FImage, std::string>
		{
			auto Info = Mip.GetInfo();
			Info.Format = ERawImageFormat::RGBA8;
			const auto XY = Mip.GetPixels();
			FByteBuffer Pixels(XY.size() * 2);
			for (size_t I = 0; I < XY.size(); I += 2)
			{
				const double X = std::to_integer<uint8>(XY[I]) / 127.5 - 1.0;
				const double Y = std::to_integer<uint8>(XY[I + 1]) / 127.5 - 1.0;
				const double Z = std::sqrt(std::max(0.0, 1.0 - X * X - Y * Y));
				Pixels[2 * I] = XY[I];
				Pixels[2 * I + 1] = XY[I + 1];
				Pixels[2 * I + 2] = static_cast<std::byte>(128.0 + Z * 127.5);
				Pixels[2 * I + 3] = std::byte{255};
			}
			auto Result = Image::FImage::TryCreate(Info, std::move(Pixels));
			if (!Result) return std::unexpected(Result.error().ToString());
			return std::move(*Result);
		}
	}

	auto BuildTexture2D(const FTexture2DBuildInput& Request) -> std::expected<FTexturePlatformData, std::string>
	{
		auto Fail = [](std::string_view Reason) -> std::expected<FTexturePlatformData, std::string>
		{
			return std::unexpected(std::string(Reason));
		};
		if (const auto Validation = ValidateTexture2DBuildSettings(Request.Settings); !Validation)
			return Fail(FormatTexture2DInputError(Validation.error()));
		if (!TextureCompressorPrivate::IsSupportedBuildTarget(Request.TargetPlatform, Request.TargetProfile))
			return Fail("Texture2D build target is unsupported.");

		if (const auto Validation = ValidateTexture2DSourceMips(Request.SourceMips); !Validation)
			return Fail(FormatTexture2DInputError(Validation.error()));
		auto Mips = Request.SourceMips;
		const auto& Base = Mips.front().GetInfo();
		auto Settings = Request.Settings;
		Settings.bSRGB = ResolveTexture2DSRGB(Settings);
		const bool Transparent = Base.Format == ERawImageFormat::RGBA8 && TextureMipBuilder::AnalyzeTransparency(Mips);
		const auto Format = TextureMipBuilder::SelectPixelFormat(Request.TargetPlatform, Settings.Usage, *Settings.bSRGB,
			Transparent, Base.Format);
		if (Format == EPixelFormat::Unknown)
			return Fail(std::format("Target {}/{} does not support Texture2D format {} for usage {}.",
				int(Request.TargetPlatform), int(Request.TargetProfile), int(Base.Format), int(Settings.Usage)));
		std::vector<Image::FImage> Normals;
		if (Base.Format != ERawImageFormat::RGBA8)
		{
			if (Base.GammaSpace != Image::EImageGammaSpace::Linear)
				return Fail("Typed Texture2D sources require linear sampling.");
			if (Settings.Usage != ETextureUsage::Normal) return BuildLinearMips(Request, Format);
			for (const auto& Mip : Mips)
			{
				auto Expanded = ExpandNormalXY(Mip);
				if (!Expanded) return Fail(Expanded.error());
				Normals.push_back(std::move(*Expanded));
			}
			Mips = Normals;
		}
		auto Built = TextureMipBuilder::BuildTextureMips({.SourceMips = Mips, .Settings = Settings, .PixelFormat = Format});
		if (!Built) return Fail(Built.error());
		return std::move(Built->PlatformData);
	}
}
