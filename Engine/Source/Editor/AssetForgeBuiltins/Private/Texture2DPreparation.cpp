#include "AssetForge/Builtins/Texture2DImport.h"

#include "Texture2DPreparation.h"
#include "TextureDDSImport.h"
#include "EncodedSourceSnapshot.h"
#include "Image/ImageDecoder.h"
#include "Logging/LogMacros.h"
#include "Misc/StringHelper.h"
#include "Texture/TextureDerivedData.h"

namespace Durin::AssetForge::Builtins
{
	static auto SupportedExtension(std::string_view Extension) -> bool
	{
		return Extension.starts_with('.') && std::ranges::contains(Texture2DFileFormats, Extension.substr(1));
	}

	auto IsTexture2DSourceExtension(std::string_view Extension) -> bool
	{
		return SupportedExtension(StringUtils::FoldAscii(Extension));
	}

	auto TranslateTexture2DSource(FByteView EncodedBytes) -> FTexture2DTranslationResult
	{
		FTextureSource SourceData;
		auto Decoded = Image::DecodeTextureSourceFromMemory(EncodedBytes,
			{.MaximumDecodedPixels = uint64(MaximumTexture2DDimension) * MaximumTexture2DDimension});
		if (!Decoded) return std::unexpected(Image::ToString(Decoded.error()));
		auto DecodedImage = std::move(*Decoded);
		if (DecodedImage.Width > MaximumTexture2DDimension || DecodedImage.Height > MaximumTexture2DDimension)
			return std::unexpected(std::format("Texture dimensions {}x{} exceed the {} pixel limit.",
				DecodedImage.Width, DecodedImage.Height, MaximumTexture2DDimension));
		auto Image = Image::FImage::TryCreate({.Width = DecodedImage.Width,
			.Height = DecodedImage.Height, .Format = DecodedImage.Format}, std::move(DecodedImage.Pixels));
		if (!Image) return std::unexpected(std::string("Decoded texture source data is invalid."));
		if (SourceData.Init2D(Image->GetView(), DecodedImage.SourceChannelCount,
			DecodedImage.bHasTransparency ? 1 : 0)) return SourceData;
		return std::unexpected(std::string("Decoded texture source data is invalid."));
	}

	auto FPreparedTexture2DImport::InferUsage() const -> ETextureUsage
	{
		const auto Format = Source.GetFormat();
		if (Format != ETextureSourceFormat::RGBA8 && IsDDSFile(Filename))
			return Format == ETextureSourceFormat::RGBA16_FLOAT && Source.GetSourceChannelCount() >= 3
				? ETextureUsage::Color : ETextureUsage::DataMask;

		const auto Stem = StringUtils::FoldAscii(std::filesystem::path(Filename).stem().generic_string());
		const size_t Separator = Stem.find_last_of("_- .");
		const std::string_view Token = std::string_view(Stem).substr(
			Separator == std::string::npos ? 0 : Separator + 1);
		if (Token == "normal" || Token == "normalgl" || Token == "normaldx" || Token == "n")
			return ETextureUsage::Normal;
		if (Token == "roughness" || Token == "metallic" || Token == "metalness"
			|| Token == "ao" || Token == "occlusion" || Token == "height"
			|| Token == "displacement" || Token == "mask" || Token == "opacity"
			|| Token == "orm" || Token == "rma" || Token == "mra")
			return ETextureUsage::DataMask;
		if (Token != "color" && Token != "albedo" && Token != "basecolor"
			&& Token != "diffuse" && Token != "emissive"
			&& Source.GetSourceChannelCount() >= 3 && Format == ETextureSourceFormat::RGBA8)
		{
			// Inspect encoded RGB, without gamma conversion or another source read.
			// Tangent-space normals should be varied, nearly unit length, centered
			// in X/Y and predominantly face +Z. Flat colors remain ambiguous.
			const auto Mips = Source.GetMipData();
			const auto Image = Mips.GetMipImage(0, 0, 0);
			if (!Image.IsValid()) return ETextureUsage::Color;
			const auto Pixels = Image.GetPixels();
			const size_t Count = Pixels.size() / 4;
			if (Count < 16) return ETextureUsage::Color;
			const size_t Samples = std::min<size_t>(Count, 4096);
			size_t NormalSamples = 0;
			double SumX = 0, SumY = 0, SumZ = 0, SumXY2 = 0;
			for (size_t Sample = 0; Sample < Samples; ++Sample)
			{
				const size_t Offset = (Sample * Count / Samples) * 4;
				const double X = std::to_integer<uint8>(Pixels[Offset]) / 127.5 - 1.0;
				const double Y = std::to_integer<uint8>(Pixels[Offset + 1]) / 127.5 - 1.0;
				const double Z = std::to_integer<uint8>(Pixels[Offset + 2]) / 127.5 - 1.0;
				const double Length2 = X * X + Y * Y + Z * Z;
				if (Z > 0.2 && Length2 > 0.88 && Length2 < 1.12) ++NormalSamples;
				SumX += X; SumY += Y; SumZ += Z; SumXY2 += X * X + Y * Y;
			}
			const double MeanX = SumX / Samples, MeanY = SumY / Samples;
			const double Variance = SumXY2 / Samples - MeanX * MeanX - MeanY * MeanY;
			if (NormalSamples * 100 >= Samples * 95 && SumZ / Samples > 0.5
				&& MeanX > -0.12 && MeanX < 0.12 && MeanY > -0.12 && MeanY < 0.12
				&& Variance > 0.002)
				return ETextureUsage::Normal;
		}
		return ETextureUsage::Color;
	}

	auto FPreparedTexture2DImport::ResolveSettings(FTexture2DImportSettings Selected) const -> FTexture2DBuildSettings
	{
		if (Source.GetGammaSpace() == ETextureSourceGammaSpace::Unknown) return Selected;
		const bool Effective = Selected.Usage == ETextureUsage::Color && Source.GetFormat() == ETextureSourceFormat::RGBA8
			&& Selected.bSRGB.value_or(Source.GetGammaSpace() == ETextureSourceGammaSpace::SRGB);
		if (Effective != (Source.GetGammaSpace() == ETextureSourceGammaSpace::SRGB)
			|| (Selected.bSRGB && *Selected.bSRGB != Effective))
			DURIN_WARN("Texture transfer hint overridden by Texture2D settings (sRGB = {}).", Effective);
		Selected.bSRGB = Effective;
		return Selected;
	}

	auto PrepareTexture2DSource(const FEncodedSourceSnapshot& Snapshot, bool DDS,
		bool PreserveBlocks) -> FTexture2DPreparationResult
	{
		auto Source = DDS ? FTextureSource::FromDDS2D(FSharedByteBuffer::Share(Snapshot.Bytes), PreserveBlocks)
			: TranslateTexture2DSource(Snapshot.GetBytes());
		if (!Source) return std::unexpected(std::move(Source.error()));

		return FPreparedTexture2DImport{.Filename = Snapshot.Filename, .Source = std::move(*Source),
			.ContentHash = Snapshot.ContentHash, .ByteCount = Snapshot.FileSize};
	}

	auto MakeTexture2DImportState(const FPreparedTexture2DImport& Input, FSourceHint Hint) -> FAssetImportDataState
	{
		FAssetImportDataState State;
		State.SourceData.Sources.push_back({
			.Role = "source", .DisplayLabel = std::filesystem::path(Input.Filename).filename().generic_string(),
			.Hint = std::move(Hint.Hint), .HintBase = Hint.Base,
			.ContentHashLow = Input.ContentHash.HashLow, .ContentHashHigh = Input.ContentHash.HashHigh,
			.ByteCount = Input.ByteCount});
		return State;
	}

	auto PrepareTexture2DImport(std::string_view Filename, bool PreserveBlocks) -> FTexture2DPreparationResult
	{
		std::error_code Error;
		const auto Input = std::filesystem::absolute(Filename, Error).lexically_normal();
		if (Error) return std::unexpected(Error.message());
		const auto Extension = StringUtils::FoldAscii(Input.extension().generic_string());
		if (!SupportedExtension(Extension)) return std::unexpected("Unsupported texture source format.");
		const bool DDS = Extension == ".dds";
		const auto Snapshot = CaptureEncodedSource(Input.generic_string(), Input,
			DDS ? MaximumTextureSourceBytes : 64ull * 1'024ull * 1'024ull);
		if (!Snapshot) return std::unexpected(FormatEncodedSourceError(Snapshot.error()));
		return PrepareTexture2DSource(*Snapshot, DDS, PreserveBlocks);
	}
}
