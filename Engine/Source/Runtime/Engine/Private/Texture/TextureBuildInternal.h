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
	auto GetTexture2DBuildInputSize(const FTextureSource& Source) -> uint64;

	auto ToTextureSourceFormat(EVolumeTextureFormat Format) -> ETextureSourceFormat;

	struct FPreparedTextureCubeBuild
	{
		FTextureCubeCanonicalBuildInput CanonicalInput;
		FTextureSource Source;
		uint64 BuilderVersion;
	};
	auto PrepareTextureCubeBuild(const FTextureCubeBuildRequest& Request)
		-> std::expected<FPreparedTextureCubeBuild, FTextureBuildError>;
	// Internal worker seam: the platform-cache coordinator owns reporting.
	auto BuildTextureCubeWithDiagnostic(const FTextureCubeBuildRequest& Request)
		-> std::expected<FTextureCubeBuildValue, FTextureBuildError>;

	ENGINE_API auto BuildTextureCubeSource(const FTextureSource& Source, bool bSRGB,
		uint32 FaceDimension, float Exposure, ECookTargetPlatform Platform, ECookTargetProfile Profile, bool bPersist,
		const FPreparedTextureCubeBuild* Prepared = nullptr, DerivedData::FRequestOwner* RequestOwner = nullptr)
		-> std::expected<std::unique_ptr<FTextureCubePlatformData>, FTextureBuildError>;

	inline auto ReportBuildFailure(const FTextureBuildError& Error) -> FTextureBuildOperationError
	{
		if (Error.Code == ETextureBuildFailure::Canceled) return {ETextureBuildOperationFailure::Canceled, {}};
		DURIN_ERROR_CATEGORY("Texture", "Texture build failed (stage {}, code {}): {}",
			static_cast<int>(Error.Stage), static_cast<int>(Error.Code), Error.Diagnostic);
		if (Error.Code == ETextureBuildFailure::InvalidInput)
			return {ETextureBuildOperationFailure::InvalidInput, Error.Diagnostic};
		return {};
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
	auto BuildTextureCubeSourceAsync(const FTextureSource& Source, bool bSRGB,
		uint32 FaceDimension, float Exposure, DerivedData::IRequestOwner& Owner,
		FTextureBuildCompletion::FCallback Completion,
		const FPreparedTextureCubeBuild* Prepared = nullptr) -> void;
#endif
}
#endif
