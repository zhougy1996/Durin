#pragma once

#include "CoreMinimal.h"
#include "Asset/CookedAsset.h"
#include "Texture/Texture2DData.h"
#include "EngineAPI.h"
#include "Misc/Build.h"
#if DURIN_WITH_EDITORONLY_DATA
#include "Texture/Texture2DBuild.h"
#include "TextureBuildOutcome.h"
#include "Texture2DBuildDiagnostics.h"
#include "Texture/TextureCubeBuild.h"
#include "Texture/VolumeTextureData.h"
#include "Texture/ITextureCompressorModule.h"
#if DURIN_WITH_EDITOR
#include "DerivedDataRequestOwner.h"
#endif

namespace Durin::DerivedData { class FRequestOwner; }

namespace Durin::TexturePrivate
{
	auto ValidateTexture2DRecipe(const FTextureSource& Source, const FTexture2DBuildSettings& Settings)
		-> std::expected<void, FTexture2DInputError>;

	auto GetTexture2DBuildInputSize(const FTextureSource& Source) -> uint64;

	inline auto HasCanonicalLevels(const FTextureSource& Source) -> bool
	{
		if (Source.GetBlocks().size() != 1 || Source.GetLayers().size() != 1) return false;
		const auto Levels = Source.GetLayers().front().NumMips;
		return Levels == 1 || Levels == std::bit_width(std::max({Source.GetWidth(), Source.GetHeight(), Source.GetDepth()}));
	}

	auto ToTextureSourceFormat(EVolumeTextureFormat Format) -> ETextureSourceFormat;

	struct FCubeBuildSource
	{
		const FTextureSource& Source;
		bool bSRGB;
		uint32 FaceDimension;
		float Exposure;
		ETextureCubeOutput Output;
		uint64 BuilderVersion = 0;
	};

	ENGINE_API auto BuildTextureCubeSource(const FCubeBuildSource& Input, ECookTargetPlatform Platform,
		ECookTargetProfile Profile, bool bPersist = true, DerivedData::FRequestOwner* RequestOwner = nullptr)
		-> std::expected<std::unique_ptr<FTextureCubePlatformData>, FTextureBuildError>;

	inline auto ReportBuildFailure(const FTextureBuildError& Error) -> FTextureBuildOperationError
	{
		if (Error.Code == ETextureBuildFailure::Canceled) return {ETextureBuildOperationFailure::Canceled, {}};
		DURIN_ERROR_CATEGORY("Texture", "Texture build failed (stage {}, code {}): {}",
			static_cast<int>(Error.Stage), static_cast<int>(Error.Code), Error.Diagnostic);
		if (Error.Code == ETextureBuildFailure::InvalidInput)
			return {ETextureBuildOperationFailure::InvalidInput, Error.Diagnostic};
		return {ETextureBuildOperationFailure::Failed, Error.Diagnostic};
	}

#if DURIN_WITH_EDITOR
	inline auto BuilderError(const ITextureCompressorModule* Module, ETextureBuildKind Kind) -> FTextureBuildError
	{
		if (!Module) return {ETextureBuildFailure::Unavailable, ETextureBuildStage::Module,
			"The TextureCompressor module is unavailable."};
		return {ETextureBuildFailure::InvalidBuilderOutput, ETextureBuildStage::Module,
			Kind == ETextureBuildKind::TextureCube ? "The TextureCube builder version is invalid."
				: "The VolumeTexture builder version is invalid."};
	}

	// Owner outlives dispatch and callback retirement. Each request completes once.
	auto BuildTexture2DAsync(FTexture2DBuildRequest Request, DerivedData::IRequestOwner& Owner,
		FTextureBuildCompletion::FCallback Completion) -> void;
	auto BuildTextureCubeSourceAsync(const FCubeBuildSource& Input, DerivedData::IRequestOwner& Owner,
		FTextureBuildCompletion::FCallback Completion) -> void;
#endif
}
#endif
