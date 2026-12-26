#include "AssetForge/Builtins/Texture2DImport.h"

#include "Texture2DPreparation.h"
#include "EncodedSourceSnapshot.h"
#include "TextureDDSImport.h"
#include "Image/ImageDecoder.h"
#include "Logging/LogMacros.h"
#include "Misc/StringHelper.h"
#include "Texture/TextureDerivedData.h"

namespace Durin::AssetForge::Builtins
{
	namespace
	{
		auto ClassifySource(std::string_view Extension) -> std::optional<ETexture2DDecoder>
		{
			if (!Extension.starts_with('.')) return {};
			const auto Lower = StringUtils::FoldAscii(Extension.substr(1));
			for (const auto& Format : Texture2DFileFormats)
				if (Format.Extension == Lower) return Format.Decoder;
			return {};
		}

		auto ResolveTransfer(const FTextureSource& Source, const FTexture2DBuildSettings& Settings) -> bool
		{
			return Settings.Usage == ETextureUsage::Color && Source.GetFormat() == ETextureSourceFormat::RGBA8
				&& Settings.bSRGB.value_or(Source.GetGammaSpace() == ETextureSourceGammaSpace::SRGB);
		}

		auto TranslateDDS(const FEncodedSourceSnapshot& Snapshot) -> FTexture2DTranslationResult
		{
			auto Decoded = DecodeTextureDDS(Snapshot, Image::EDDSDimension::Texture2D);
			if (!Decoded) return std::unexpected(std::move(Decoded.error()));
			const auto& Info = Decoded->Source;
			if (Info.Gamma == Image::EImageGammaSpace::Unknown && Info.DecodedFormat == Image::ERawImageFormat::RGBA8)
			{
				// Only legacy DDS color defaults to sRGB. Retag views without converting texels.
				uint64 Offset = 0;
				for (auto& Mip : Decoded->Mips)
				{
					auto Descriptor = Mip.GetInfo();
					Descriptor.GammaSpace = Image::EImageGammaSpace::SRGB;
					Mip = Image::FImageView(Descriptor, Mip.GetBuffer(), Offset);
					Offset += Mip.GetPixels().size();
				}
			}
			uint8 Channels = Image::GetRawImageFormatInfo(Info.DecodedFormat).ChannelCount;
			if (Info.Format == Image::EDDSFormat::BC5Signed) Channels = 2;
			if (Info.Format == Image::EDDSFormat::BC6H || Info.Format == Image::EDDSFormat::BC6HSigned
				|| Info.Format == Image::EDDSFormat::BGRX8) Channels = 3;
			auto Source = PrepareTexture2DSourceMipChain(Decoded->Mips, Channels, Decoded->bHasTransparency ? 1 : 0);
			if (!Source) return std::unexpected("DDS mip chain cannot form a Texture2D source.");
			return std::move(*Source);
		}
	}

	auto IsTexture2DSourceExtension(std::string_view Extension) -> bool
	{
		return ClassifySource(Extension).has_value();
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

	auto InferTexture2DImportSettings(std::string_view Filename, const FTextureSource* Source)
		-> FTexture2DImportSettings
	{
		std::string Stem = std::filesystem::path(Filename).stem().generic_string();
		for (char& Character : Stem)
			if (Character >= 'A' && Character <= 'Z') Character += 'a' - 'A';
		const size_t Separator = Stem.find_last_of("_- .");
		const std::string_view Token = std::string_view(Stem).substr(
			Separator == std::string::npos ? 0 : Separator + 1);
		FTexture2DImportSettings Settings;
		if (Token == "normal" || Token == "normalgl" || Token == "normaldx" || Token == "n")
			Settings.Usage = ETextureUsage::Normal;
		else if (Token == "roughness" || Token == "metallic" || Token == "metalness"
			|| Token == "ao" || Token == "occlusion" || Token == "height"
			|| Token == "displacement" || Token == "mask" || Token == "opacity"
			|| Token == "orm" || Token == "rma" || Token == "mra")
			Settings.Usage = ETextureUsage::DataMask;
		else if (Token != "color" && Token != "albedo" && Token != "basecolor"
			&& Token != "diffuse" && Token != "emissive" && Source
			&& Source->GetSourceChannelCount() >= 3 && Source->GetFormat() == ETextureSourceFormat::RGBA8)
		{
			// Inspect encoded RGB, without gamma conversion or another source read.
			// Tangent-space normals should be varied, nearly unit length, centered
			// in X/Y and predominantly face +Z. Flat colors remain ambiguous.
			const auto Mips = Source->GetMipData();
			const auto Image = Mips.GetMipImage(0, 0, 0);
			if (!Image.IsValid()) return Settings;
			const auto Pixels = Image.GetPixels();
			const size_t Count = Pixels.size() / 4;
			if (Count < 16) return Settings;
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
				Settings.Usage = ETextureUsage::Normal;
		}
		return Settings;
	}

	auto FPreparedTexture2DImport::ResolveSettings(const FTexture2DImportSettings& Settings,
		std::optional<bool> AutoDetect) const -> FTexture2DBuildSettings
	{
		auto Resolved = AutoDetect.value_or(bUseSourceDefaults) ? InferredSettings : Settings;
		if (!bUseSourceDefaults) return Resolved;
		const bool Effective = ResolveTransfer(Source, Resolved);
		const bool FileSRGB = Source.GetGammaSpace() == ETextureSourceGammaSpace::SRGB;
		if (Effective != FileSRGB || (Resolved.bSRGB && *Resolved.bSRGB != Effective))
			DURIN_WARN("Texture transfer hint overridden by Texture2D settings (sRGB = {}).", Effective);
		Resolved.bSRGB = Effective;
		return Resolved;
	}

	auto PrepareTexture2DImport(std::string_view Filename) -> FTexture2DPreparationResult
	{
		std::error_code Error;
		const auto Input = std::filesystem::absolute(Filename, Error).lexically_normal();
		if (Error) return std::unexpected(Error.message());
		const auto Kind = ClassifySource(Input.extension().generic_string());
		if (!Kind) return std::unexpected("Unsupported texture source format.");
		const bool DDS = *Kind == ETexture2DDecoder::DDS;
		const auto Snapshot = CaptureEncodedSource(Input.generic_string(), Input,
			DDS ? MaximumTextureSourceBytes : 64ull * 1'024ull * 1'024ull);
		if (!Snapshot) return std::unexpected(FormatEncodedSourceError(Snapshot.error()));
		auto Source = DDS ? TranslateDDS(*Snapshot) : TranslateTexture2DSource(Snapshot->GetBytes());
		if (!Source) return std::unexpected(std::move(Source.error()));

		FPreparedTexture2DImport Prepared{.Filename = Snapshot->Filename, .Source = std::move(*Source),
			.ContentHash = Snapshot->ContentHash, .ByteCount = Snapshot->FileSize};
		auto& Defaults = Prepared.InferredSettings;
		const auto Format = Prepared.Source.GetFormat();
		if (DDS && Format != ETextureSourceFormat::RGBA8)
			Defaults.Usage = Format == ETextureSourceFormat::RGBA16_FLOAT && Prepared.Source.GetSourceChannelCount() >= 3
				? ETextureUsage::Color : ETextureUsage::DataMask;
		else
			Defaults = InferTexture2DImportSettings(Filename, &Prepared.Source);
		if (DDS)
		{
			Prepared.Replacement = ETexture2DReplacementPolicy::BuildBeforeCommit;
			Prepared.bUseSourceDefaults = true;
			Defaults.bSRGB = ResolveTransfer(Prepared.Source, Defaults);
		}
		return Prepared;
	}
}
