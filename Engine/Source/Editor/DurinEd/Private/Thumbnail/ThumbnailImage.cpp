#include "Thumbnail/ThumbnailImage.h"

namespace Durin
{
	auto ResizeThumbnailBilinear(const Image::FDecodedImage& Source, uint32 DestinationWidth, uint32 DestinationHeight) -> FByteBuffer
	{
		const uint32 SourceWidth = Source.Width, SourceHeight = Source.Height;
		const uint64 SourcePixels = uint64(SourceWidth) * SourceHeight;
		const uint64 DestinationPixels = uint64(DestinationWidth) * DestinationHeight;
		if (Source.Format != Image::ERawImageFormat::RGBA8 || !SourcePixels || !DestinationPixels ||
			SourcePixels > Image::MaximumRawImageBytes / 4 || DestinationPixels > Image::MaximumRawImageBytes / 4 ||
			Source.Pixels.size() != SourcePixels * 4) return {};
		FByteBuffer Result(static_cast<size_t>(DestinationWidth) * DestinationHeight * 4);
		for (uint32 Y = 0; Y < DestinationHeight; ++Y)
		{
			const float SourceY = (static_cast<float>(Y) + 0.5f) * static_cast<float>(SourceHeight) / static_cast<float>(DestinationHeight) - 0.5f;
			const int32 Y0 = std::clamp(static_cast<int32>(std::floor(SourceY)), 0, static_cast<int32>(SourceHeight) - 1);
			const int32 Y1 = std::min(Y0 + 1, static_cast<int32>(SourceHeight) - 1);
			const float YWeight = std::clamp(SourceY - static_cast<float>(Y0), 0.0f, 1.0f);
			for (uint32 X = 0; X < DestinationWidth; ++X)
			{
				const float SourceX = (static_cast<float>(X) + 0.5f) * static_cast<float>(SourceWidth) / static_cast<float>(DestinationWidth) - 0.5f;
				const int32 X0 = std::clamp(static_cast<int32>(std::floor(SourceX)), 0, static_cast<int32>(SourceWidth) - 1);
				const int32 X1 = std::min(X0 + 1, static_cast<int32>(SourceWidth) - 1);
				const float XWeight = std::clamp(SourceX - static_cast<float>(X0), 0.0f, 1.0f);
				for (uint32 Channel = 0; Channel < 4; ++Channel)
				{
					const float Top = std::lerp(
						static_cast<float>(std::to_integer<uint8>(Source.Pixels[(static_cast<size_t>(Y0) * SourceWidth + X0) * 4 + Channel])),
						static_cast<float>(std::to_integer<uint8>(Source.Pixels[(static_cast<size_t>(Y0) * SourceWidth + X1) * 4 + Channel])), XWeight);
					const float Bottom = std::lerp(
						static_cast<float>(std::to_integer<uint8>(Source.Pixels[(static_cast<size_t>(Y1) * SourceWidth + X0) * 4 + Channel])),
						static_cast<float>(std::to_integer<uint8>(Source.Pixels[(static_cast<size_t>(Y1) * SourceWidth + X1) * 4 + Channel])), XWeight);
					Result[(static_cast<size_t>(Y) * DestinationWidth + X) * 4 + Channel] = static_cast<std::byte>(std::clamp(std::lround(std::lerp(Top, Bottom, YWeight)), 0l, 255l));
				}
			}
		}
		return Result;
	}
}
