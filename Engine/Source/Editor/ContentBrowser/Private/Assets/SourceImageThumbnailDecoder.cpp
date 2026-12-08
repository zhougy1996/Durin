#include "Assets/SourceImageThumbnailDecoder.h"

#include "Image/ImageDecoder.h"
#include "Thumbnail/ThumbnailImage.h"

namespace Durin::ContentBrowser::Private
{
	namespace
	{
		// Thumbnail requests run concurrently, so bound the full-resolution intermediate rather than relying on the much larger import limit.
		constexpr Image::FImageDecodeLimits ThumbnailDecodeLimits{32ull * 1024ull * 1024ull, 16ull * 1024ull * 1024ull};

	} // namespace

	auto IsSupportedSourceImageExtension(std::string_view Extension) -> bool
	{
		return Image::IsSupportedImageExtension(Extension);
	}

	auto DecodeSourceImageThumbnail(std::string_view FilePath, uint32 MaximumDimension)
		-> std::expected<FDecodedSourceImageThumbnail, std::string>
	{
		FDecodedSourceImageThumbnail OutThumbnail;
		if (MaximumDimension == 0)
		{
			return std::unexpected("Thumbnail size must be greater than zero.");
		}

		auto DecodeResult = Image::DecodeImageFromFile(FilePath, ThumbnailDecodeLimits);
		if (!DecodeResult) return std::unexpected(Image::ToString(DecodeResult.error()));
		auto SourceImage = std::move(*DecodeResult);

		const uint32 SourceWidth = SourceImage.Width;
		const uint32 SourceHeight = SourceImage.Height;
		const uint32 LongestEdge = std::max(SourceWidth, SourceHeight);
		const float Scale = LongestEdge > MaximumDimension ? static_cast<float>(MaximumDimension) / static_cast<float>(LongestEdge) : 1.0f;
		OutThumbnail.Width = std::max(1u, static_cast<uint32>(std::lround(static_cast<float>(SourceWidth) * Scale)));
		OutThumbnail.Height = std::max(1u, static_cast<uint32>(std::lround(static_cast<float>(SourceHeight) * Scale)));
		if (OutThumbnail.Width == SourceWidth && OutThumbnail.Height == SourceHeight)
			OutThumbnail.Pixels = std::move(SourceImage.Pixels);
		else
			OutThumbnail.Pixels = ResizeThumbnailBilinear(SourceImage, OutThumbnail.Width, OutThumbnail.Height);

		for (size_t AlphaIndex = 3; AlphaIndex < OutThumbnail.Pixels.size(); AlphaIndex += 4)
		{
			if (OutThumbnail.Pixels[AlphaIndex] != std::byte{255})
			{
				OutThumbnail.bHasTransparency = true;
				break;
			}
		}
		return OutThumbnail;
	}
} // namespace Durin::ContentBrowser::Private
