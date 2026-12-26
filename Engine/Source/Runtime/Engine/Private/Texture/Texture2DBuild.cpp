#include "Misc/Build.h"
#if DURIN_WITH_EDITOR
#include "DerivedDataRequestOwner.h"
#endif
#if DURIN_WITH_EDITORONLY_DATA
#include "Texture/Texture2DBuild.h"
#include "Texture/ITextureCompressorModule.h"

#include "Texture/TextureDerivedData.h"
#include "TextureDerivedDataBuild.h"
#include "TextureDerivedDataKey.h"
#include "TextureBuildInternal.h"
#include "Texture2DSourceFormats.h"

namespace Durin
{
	auto FormatTexture2DBuildError(const FTexture2DBuildError& Error) -> std::string
	{
		if (!Error.Description.empty()) return Error.Description;
		if (Error.InputCause) return FormatTexture2DInputError(*Error.InputCause);
		switch (Error.Code)
		{
		case ETexture2DBuildError::InvalidInput: return "Texture build input is invalid.";
		case ETexture2DBuildError::MissingSourceIdentity: return "Texture2D source identity is missing.";
		case ETexture2DBuildError::AuthoredBuildUnavailable: return "Texture2D authored build orchestration is unavailable outside editor builds.";
		case ETexture2DBuildError::InvalidBuilderVersion: return "The Texture2D builder version is invalid.";
		case ETexture2DBuildError::Cancelled: return "Texture2D build was cancelled.";
		case ETexture2DBuildError::InvalidBuilderProduct: return "Texture2D builder returned invalid platform data.";
		case ETexture2DBuildError::ModuleUnavailable: return "The TextureCompressor module is unavailable.";
		}
		return {};
	}

	auto FormatTexture2DInputError(const FTexture2DInputError& Error) -> std::string
	{
		if (Error.Code == ETexture2DInputError::UnsupportedFormat) return "Unsupported Texture2D source format.";
		if (Error.Code == ETexture2DInputError::IncompatibleUsage)
		{
			if (Error.Settings.Usage == ETextureUsage::Color)
				return "Texture2D Color requires RGBA8 or linear RGBA16_FLOAT.";
			return "Texture2D Normal requires RGBA8 or linear RG8_UNORM.";
		}
		if (Error.Code == ETexture2DInputError::GammaMismatch) return "Texture2D source and build transfer settings are incompatible.";
		if (Error.Code == ETexture2DInputError::EmptyMips) return "Texture2D source mip chain is empty.";
		if (Error.Code >= ETexture2DInputError::InvalidUsage) return "Texture2D build settings are invalid.";
		return "Texture2D source mip chain is invalid.";
	}

	auto ValidateTexture2DSourceMips(std::span<const Image::FImage> Mips) -> std::expected<void, FTexture2DInputError>
	{
		if (Mips.empty()) return std::unexpected(FTexture2DInputError{.Code = ETexture2DInputError::EmptyMips});
		const auto& Base = Mips.front().GetInfo();
		uint64 Bytes = 0;
		for (size_t Index = 0; Index < Mips.size(); ++Index)
		{
			const auto& Info = Mips[Index].GetInfo();
			Bytes += Mips[Index].GetPixels().size();
			std::optional<ETexture2DInputError> Code;
			if (!Mips[Index].IsValid()) Code = ETexture2DInputError::InvalidImage;
			else if (Info.Format != Base.Format || !std::ranges::contains(TexturePrivate::Texture2DSourceFormats,
				Info.Format, &TexturePrivate::FTexture2DSourceFormat::Raw)) Code = ETexture2DInputError::UnsupportedFormat;
			else if (Info.Depth != 1 || Info.SliceCount != 1) Code = ETexture2DInputError::UnsupportedShape;
			else if (Base.Width > MaximumTexture2DDimension || Base.Height > MaximumTexture2DDimension) Code = ETexture2DInputError::ExcessiveResolution;
			else if (Info.Width != std::max(1u, Base.Width >> std::min<size_t>(Index, 31))
				|| Info.Height != std::max(1u, Base.Height >> std::min<size_t>(Index, 31))) Code = ETexture2DInputError::InvalidMipDimensions;
			else if (Info.GammaSpace != Base.GammaSpace) Code = ETexture2DInputError::GammaMismatch;
			else if (Bytes > MaximumTextureSourceBytes) Code = ETexture2DInputError::SourceBudgetExceeded;
			else if (Index > 0 && Mips[Index - 1].GetInfo().Width == 1
				&& Mips[Index - 1].GetInfo().Height == 1) Code = ETexture2DInputError::MipAfterTerminal;
			if (Code)
				return std::unexpected(FTexture2DInputError{.Code = *Code, .Index = Index, .Bytes = Bytes, .Actual = Info, .Base = Base});
		}
		return {};
	}

	auto TexturePrivate::GetTexture2DBuildInputSize(const FTextureSource& Source) -> uint64
	{
		const uint64 Size = Source.GetDecodedPayloadSize();
		if (GetInputFormat(Source) == Source.GetFormat()) return Size;
		switch (Source.GetFormat())
		{
		case ETextureSourceFormat::R8_UNORM: return Size * 4;
		case ETextureSourceFormat::G16_UNORM: return Size * 2;
		default: return Size;
		}
	}

	auto ValidateTexture2DBuildSource(const FTextureSource& Source)
		-> std::expected<void, FTexture2DInputError>
	{
		if (!Source.IsValid())
			return std::unexpected(FTexture2DInputError{.Code = ETexture2DInputError::EmptyMips});
		if (Source.GetKind() != ETextureSourceKind::Texture2D
			|| Source.GetBlocks().size() != 1 || Source.GetLayers().size() != 1)
			return std::unexpected(FTexture2DInputError{.Code = ETexture2DInputError::UnsupportedShape});
		if (!std::ranges::contains(TexturePrivate::Texture2DSourceFormats,
			Source.GetFormat(), &TexturePrivate::FTexture2DSourceFormat::Source))
			return std::unexpected(FTexture2DInputError{.Code = ETexture2DInputError::UnsupportedFormat});
		const auto Count = Source.GetLayers().front().NumMips;
		if (Count != 1 && Count != std::bit_width(std::max(Source.GetWidth(), Source.GetHeight())))
			return std::unexpected(FTexture2DInputError{.Code = ETexture2DInputError::InvalidMipDimensions});
		if (Source.GetWidth() > MaximumTexture2DDimension || Source.GetHeight() > MaximumTexture2DDimension)
			return std::unexpected(FTexture2DInputError{.Code = ETexture2DInputError::ExcessiveResolution});
		if (TexturePrivate::GetTexture2DBuildInputSize(Source) > MaximumTextureSourceBytes)
			return std::unexpected(FTexture2DInputError{.Code = ETexture2DInputError::SourceBudgetExceeded});
		return {};
	}

	auto MakeTexture2DBuildRequest(const FTextureSource& Source,
		const FTexture2DBuildSettings& Settings)
		-> std::expected<FTexture2DBuildRequest, FTexture2DInputError>
	{
		if (const auto Valid = ValidateTexture2DBuildSource(Source); !Valid)
			return std::unexpected(Valid.error());
		return FTexture2DBuildRequest{.Source = Source.CopyTornOff(), .Settings = Settings};
	}

	auto ValidateTexture2DBuildSettings(const FTexture2DBuildSettings& Settings) -> std::expected<void, FTexture2DInputError>
	{
		std::optional<ETexture2DInputError> Code;
		if (!IsValidTextureUsage(Settings.Usage)) Code = ETexture2DInputError::InvalidUsage;
		else if (!IsValidTextureCompressionQuality(Settings.CompressionQuality)) Code = ETexture2DInputError::InvalidCompressionQuality;
		else if (!IsValidTextureAlphaMipMode(Settings.AlphaMipMode)) Code = ETexture2DInputError::InvalidAlphaMipMode;
		else if (!IsValidTextureAlphaCoverageThreshold(Settings.AlphaCoverageThreshold)) Code = ETexture2DInputError::InvalidAlphaCoverageThreshold;
		if (Code)
			return std::unexpected(FTexture2DInputError{.Code = *Code, .Settings = Settings});
		return {};
	}

	auto ResolveTexture2DSRGB(const FTexture2DBuildSettings& Settings) -> bool
	{
		return Settings.bSRGB.value_or(GetDefaultTextureSRGB(Settings.Usage));
	}


	auto TexturePrivate::ValidateTexture2DRecipe(const FTextureSource& Source, const FTexture2DBuildSettings& Settings)
		-> std::expected<void, FTexture2DInputError>
	{
		if (const auto Valid = ValidateTexture2DBuildSettings(Settings); !Valid)
			return std::unexpected(Valid.error());
		const auto Format = TexturePrivate::GetInputFormat(Source);
		if (Format == ETextureSourceFormat::RGBA8) return {};
		if (Source.GetGammaSpace() != ETextureSourceGammaSpace::Linear || ResolveTexture2DSRGB(Settings))
			return std::unexpected(FTexture2DInputError{.Code = ETexture2DInputError::GammaMismatch});
		if (Settings.Usage == ETextureUsage::DataMask
			|| (Format == ETextureSourceFormat::RG8_UNORM && Settings.Usage == ETextureUsage::Normal)
			|| (Format == ETextureSourceFormat::RGBA16_FLOAT && Settings.Usage == ETextureUsage::Color))
			return {};
		return std::unexpected(FTexture2DInputError{.Code = ETexture2DInputError::IncompatibleUsage, .Settings = Settings});
	}

	static auto ValidateTexture2DBuildRequest(const FTexture2DBuildRequest& Request) -> std::optional<FTexture2DBuildError>
	{
		if (const auto Validation = ValidateTexture2DBuildSource(Request.Source); !Validation)
			return FTexture2DBuildError{.Code = ETexture2DBuildError::InvalidInput, .InputCause = Validation.error()};
		if (const auto Validation = TexturePrivate::ValidateTexture2DRecipe(Request.Source, Request.Settings); !Validation)
			return FTexture2DBuildError{.Code = ETexture2DBuildError::InvalidInput, .InputCause = Validation.error()};
		if (Request.Source.GetOwner() || Request.Source.GetIdentity().IsZero())
			return FTexture2DBuildError{.Code = ETexture2DBuildError::MissingSourceIdentity};
		return {};
	}

#if DURIN_WITH_EDITOR
	auto TexturePrivate::PrepareTexture2DDefinition(const FTexture2DBuildRequest& Request)
		-> std::expected<DerivedData::FBuildDefinition, FTexture2DBuildError>
	{
		if (auto Error = ValidateTexture2DBuildRequest(Request)) return std::unexpected(std::move(*Error));
		auto* Module = ITextureCompressorModule::Get();
		if (!Module) return std::unexpected(FTexture2DBuildError{.Code = ETexture2DBuildError::ModuleUnavailable});
		const uint64 Version = Module->GetBuildVersion(ETextureBuildKind::Texture2D);
		if (!Version) return std::unexpected(FTexture2DBuildError{.Code = ETexture2DBuildError::InvalidBuilderVersion});

		const auto& S = Request.Settings;
		auto Definition = MakeTexture2DSessionDefinition({
			.Usage = S.Usage, .bSRGB = ResolveTexture2DSRGB(S),
			.CompressionQuality = S.CompressionQuality, .AlphaMipMode = S.AlphaMipMode,
			.MaximumResolution = S.MaxResolution, .AlphaCoverageThreshold = S.AlphaCoverageThreshold,
			.BuilderVersion = Version, .TargetPlatform = Request.TargetPlatform, .TargetProfile = Request.TargetProfile});
		if (!Definition) return std::unexpected(FTexture2DBuildError{.Code = ETexture2DBuildError::InvalidInput,
			.Description = "Texture build definition is invalid."});
		return std::move(*Definition);
	}

	auto TexturePrivate::BuildTexture2DAsync(FTexture2DBuildRequest Request, DerivedData::IRequestOwner& Owner,
		FTextureBuildCompletion::FCallback Completion) -> void
	{
		auto Definition = PrepareTexture2DDefinition(Request);
		if (!Definition) return Completion(FailedBuild(FormatTexture2DBuildError(Definition.error())));
		BuildAsync(std::move(*Definition), MakeTexture2DInputResolver(Request.Source), Owner,
			std::move(Completion), TexturePrivate::BuildPolicy(Request.bPersistDerivedData));
	}
#endif

	auto BuildTexture2DPlatformData(const FTexture2DBuildRequest& Request,
		DerivedData::FRequestOwner* RequestOwner) -> std::expected<FTexturePlatformData, FTexture2DBuildError>
	{
#if DURIN_WITH_EDITOR
		auto Definition = TexturePrivate::PrepareTexture2DDefinition(Request);
		if (!Definition) return std::unexpected(std::move(Definition.error()));
		if (RequestOwner && RequestOwner->IsCanceled())
			return std::unexpected(FTexture2DBuildError{.Code = ETexture2DBuildError::Cancelled});
		auto Built = TexturePrivate::Build(std::move(*Definition),
			TexturePrivate::MakeTexture2DInputResolver(Request.Source), TexturePrivate::BuildPolicy(Request.bPersistDerivedData),
			RequestOwner);
		if ((RequestOwner && RequestOwner->IsCanceled()) || Built.Ddc.Status == DerivedData::EStatus::Canceled)
			return std::unexpected(FTexture2DBuildError{.Code = ETexture2DBuildError::Cancelled});
		if (Built.Ddc.Status != DerivedData::EStatus::Ok)
			return std::unexpected(FTexture2DBuildError{.Code = ETexture2DBuildError::InvalidBuilderProduct,
				.Description = TexturePrivate::GetBuildDiagnostic(Built)});
		return Built.Layout->MakeFace(0);
#else
		if (auto Error = ValidateTexture2DBuildRequest(Request)) return std::unexpected(std::move(*Error));
		return std::unexpected(FTexture2DBuildError{.Code = ETexture2DBuildError::AuthoredBuildUnavailable});
#endif
	}
}

#endif
