#include "Texture/VolumeTextureMipGenerator.h"
#include "Image/ImageLayout.h"
#include "PixelFormat.h"
#include "Texture/TextureHalf.h"

namespace Durin::VolumeTextureMipGenerator
{
	namespace
	{
		struct FFormatLayout
		{
			EPixelFormat PixelFormat = EPixelFormat::Unknown;
			uint32 Channels = 0;
			uint32 BytesPerChannel = 0;
			bool bFloat = false;
		};

		auto GetLayout(EVolumeTextureFormat Format) -> FFormatLayout
		{
			switch (Format)
			{
			case EVolumeTextureFormat::R8_UNORM: return {EPixelFormat::R8_UNORM, 1, 1, false};
			case EVolumeTextureFormat::RG8_UNORM: return {EPixelFormat::RG8_UNORM, 2, 1, false};
			case EVolumeTextureFormat::RGBA8_UNORM: return {EPixelFormat::RGBA8_UNORM, 4, 1, false};
			case EVolumeTextureFormat::R16_FLOAT: return {EPixelFormat::R16_FLOAT, 1, 2, true};
			case EVolumeTextureFormat::RGBA16_FLOAT: return {EPixelFormat::RGBA16_FLOAT, 4, 2, true};
			default: return {};
			}
		}

		auto ReadChannel(const std::byte* Voxel, uint32 Channel,
			const FFormatLayout& Layout, float& OutValue) -> bool
		{
			if (!Layout.bFloat)
			{
				OutValue = static_cast<float>(std::to_integer<uint8>(Voxel[Channel])) / 255.0f;
				return true;
			}
			uint16 Half = 0;
			std::memcpy(&Half, Voxel + Channel * 2, sizeof(Half));
			OutValue = TextureCompressorPrivate::HalfToFloat(Half);
			return std::isfinite(OutValue);
		}

		auto WriteChannel(std::byte* Voxel, uint32 Channel,
			const FFormatLayout& Layout, float Value) -> void
		{
			if (!Layout.bFloat)
			{
				Voxel[Channel] = static_cast<std::byte>(std::floor(
					std::clamp(Value, 0.0f, 1.0f) * 255.0f + 0.5f));
				return;
			}
			const uint16 Half = TextureCompressorPrivate::FloatToHalf(Value);
			std::memcpy(Voxel + Channel * 2, &Half, sizeof(Half));
		}
	}

	auto GenerateMipChain(const FVolumeTextureSourceData& SourceData,
		const FVolumeTextureBuildSettings& Settings, std::span<const FSharedByteBuffer> LowerMips) -> std::expected<FVolumeTexturePlatformData, std::string>
	{
		if (!SourceData.IsValid() || SourceData.Format != Settings.OutputFormat
			|| Settings.MipFilter != EVolumeTextureMipFilter::Box)
		{
			return std::unexpected(std::string("Volume texture build requires valid source with matching output format and box filtering."));
		}
		const FFormatLayout Layout = GetLayout(Settings.OutputFormat);
		const uint32 BytesPerVoxel = Layout.Channels * Layout.BytesPerChannel;
		FVolumeTexturePlatformData Candidate;
		Candidate.PixelFormat = Layout.PixelFormat;
		auto SetLayout = [&](FVolumeTextureMipData& Mip, Image::FImageExtent Extent) -> uint64
		{
			const auto Storage = GetPixelFormatMipLayout(Layout.PixelFormat, Extent);
			if (!Storage.TotalBytes || Storage.SlicePitch > UINT32_MAX || Storage.TotalBytes > SIZE_MAX)
				return 0;
			Mip.Width = Extent.Width;
			Mip.Height = Extent.Height;
			Mip.Depth = Extent.Depth;
			Mip.RowPitch = static_cast<uint32>(Storage.RowPitch);
			Mip.DepthPitch = static_cast<uint32>(Storage.SlicePitch);
			return Storage.TotalBytes;
		};
		Image::FImageExtent Extent{SourceData.Width, SourceData.Height, SourceData.Depth};
		if (!LowerMips.empty() && LowerMips.size() + 1 != std::bit_width(std::max({Extent.Width, Extent.Height, Extent.Depth})))
			return std::unexpected("Volume texture requires one level or a complete supplied chain.");
		for (size_t Level = 0; Level <= LowerMips.size(); ++Level)
		{
			if (Level) Extent = Extent.NextMip();
			auto& Mip = Candidate.Mips.emplace_back();
			const uint64 Size = SetLayout(Mip, Extent);
			Mip.Voxels = Level ? LowerMips[Level - 1] : SourceData.GetVoxelBytes();
			if (!Size || Mip.Voxels.GetSize() != Size)
				return std::unexpected(std::format("Volume texture mip {} has an invalid voxel payload.", Level));
			if (Layout.BytesPerChannel == 1) continue;
			const auto Bytes = Mip.Voxels.GetBytes();
			for (size_t Offset = 0; Offset < Bytes.size(); Offset += BytesPerVoxel)
				for (uint32 Channel = 0; Channel < Layout.Channels; ++Channel)
				{
					float Value = 0.0f;
					if (!ReadChannel(Bytes.data() + Offset, Channel, Layout, Value))
						return std::unexpected("Volume texture float source contains a nonfinite channel.");
				}
		}

		while (Candidate.Mips.back().Width != 1
			|| Candidate.Mips.back().Height != 1
			|| Candidate.Mips.back().Depth != 1)
		{
			const FVolumeTextureMipData& Previous = Candidate.Mips.back();
			const auto PreviousBytes = Previous.Voxels.GetBytes();
			FVolumeTextureMipData Next;
			Extent = Extent.NextMip();
			const uint64 NextSize = SetLayout(Next, Extent);
			if (!NextSize) return std::unexpected("Invalid volume texture mip layout.");
			FByteBuffer NextBytes(static_cast<size_t>(NextSize));
			for (uint32 Z = 0; Z < Next.Depth; ++Z)
				for (uint32 Y = 0; Y < Next.Height; ++Y)
					for (uint32 X = 0; X < Next.Width; ++X)
					{
						const uint32 X0 = X * 2, Y0 = Y * 2, Z0 = Z * 2;
						const uint32 X1 = std::min(X0 + 2, Previous.Width);
						const uint32 Y1 = std::min(Y0 + 2, Previous.Height);
						const uint32 Z1 = std::min(Z0 + 2, Previous.Depth);
						const uint32 SampleCount = (X1 - X0) * (Y1 - Y0) * (Z1 - Z0);
						std::byte* Destination = NextBytes.data()
							+ static_cast<size_t>(Z) * Next.DepthPitch
							+ static_cast<size_t>(Y) * Next.RowPitch
							+ static_cast<size_t>(X) * BytesPerVoxel;
						for (uint32 Channel = 0; Channel < Layout.Channels; ++Channel)
						{
							double Sum = 0.0;
							for (uint32 SourceZ = Z0; SourceZ < Z1; ++SourceZ)
								for (uint32 SourceY = Y0; SourceY < Y1; ++SourceY)
									for (uint32 SourceX = X0; SourceX < X1; ++SourceX)
									{
										const std::byte* Source = PreviousBytes.data()
											+ static_cast<size_t>(SourceZ) * Previous.DepthPitch
											+ static_cast<size_t>(SourceY) * Previous.RowPitch
											+ static_cast<size_t>(SourceX) * BytesPerVoxel;
										float Value = 0.0f;
										ReadChannel(Source, Channel, Layout, Value);
										Sum += Value;
									}
							WriteChannel(Destination, Channel, Layout,
								static_cast<float>(Sum / SampleCount));
						}
					}
			Next.Voxels = FSharedByteBuffer::Take(std::move(NextBytes));
			Candidate.Mips.push_back(std::move(Next));
		}
		if (!Candidate.IsValid())
		{
			return std::unexpected(std::string("Volume texture builder produced invalid platform data."));
		}
		return Candidate;
	}
}
