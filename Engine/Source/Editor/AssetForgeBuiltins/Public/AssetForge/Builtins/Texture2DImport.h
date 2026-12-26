#pragma once

#include "CoreMinimal.h"
#include "Texture/TextureDefines.h"

#include "AssetForgeBuiltinsAPI.h"
#include "Texture/Texture2D.h"
#include "Image/ImageDecoder.h"
#include "Asset/SourceHint.h"
#include "Misc/MountPaths.h"
#include "Texture/Texture2DCompilation.h"
#include "Import/EditorReimportHandler.h"
#include "Texture/TextureBuildOperation.h"

namespace Durin::AssetForge::Builtins
{

	enum class ETexture2DReplacementPolicy : uint8 { CommitSource, BuildBeforeCommit };

	// Detached source capture. Safe to prepare on a worker; no object or mount access.
	struct FPreparedTexture2DImport
	{
		std::string Filename;
		FTextureSource Source;
		FXxHash128 ContentHash{};
		uint64 ByteCount = 0;
		FTexture2DImportSettings InferredSettings;
		// Typed inputs default to inferred usage and derive transfer from source metadata.
		bool bUseSourceDefaults = false;
		ETexture2DReplacementPolicy Replacement = ETexture2DReplacementPolicy::CommitSource;

		ASSETFORGEBUILTINS_API auto ResolveSettings(const FTexture2DImportSettings& Settings,
			std::optional<bool> AutoDetect) const -> FTexture2DBuildSettings;
	};
	[[nodiscard]] ASSETFORGEBUILTINS_API auto PrepareTexture2DImport(std::string_view Filename)
		-> std::expected<FPreparedTexture2DImport, std::string>;

	// Conservative first-import defaults from the filename's final semantic token,
	// then optional decoded-source normal detection. Flat colors stay ambiguous.
	// Reimport uses the asset's settings instead of these defaults.
	ASSETFORGEBUILTINS_API auto InferTexture2DImportSettings(
		std::string_view Filename, const FTextureSource* Source = nullptr)
		-> FTexture2DImportSettings;

	ASSETFORGEBUILTINS_API auto IsTexture2DSourceExtension(
		std::string_view Extension) -> bool;
	using FTexture2DTranslationResult = std::expected<FTextureSource, std::string>;
	using FTexture2DPreparationResult = std::expected<FPreparedTexture2DImport, std::string>;

	// Decodes one ordinary raster image into detached authored source, retaining original channel metadata.
	[[nodiscard]] ASSETFORGEBUILTINS_API auto TranslateTexture2DSource(
		FByteView EncodedBytes) -> FTexture2DTranslationResult;

	// GameThread only. DDS replacements wait for successful compiler application.
	// Legacy images start independent compilation after commit. Neither path saves.
	[[nodiscard]] ASSETFORGEBUILTINS_API auto ReimportTexture2D(
		DTexture2D& Texture) -> FReimportResult;
	// Same commit contract, using a newly selected source file.
	[[nodiscard]] ASSETFORGEBUILTINS_API auto ReimportTexture2DFromFile(
		DTexture2D& Texture,
		std::string_view FilePath) -> FReimportResult;
	// Rebuilds one packaged texture from its resident canonical imported data.
	ASSETFORGEBUILTINS_API auto RebuildTexture2DFromSource(
		DTexture2D& Texture,
		const FTexture2DBuildSettings& Settings,
		ETexture2DCompilationPriority Priority =
			ETexture2DCompilationPriority::Interactive,
		FTextureCompilationCompletion Completion = {}) -> std::expected<void, FTextureBuildOperationError>;
	ASSETFORGEBUILTINS_API auto SetTexture2DUsage(
		DTexture2D& Texture, ETextureUsage Usage) -> std::expected<void, FTextureBuildOperationError>;
	ASSETFORGEBUILTINS_API auto SetTexture2DSRGB(
		DTexture2D& Texture, bool bSRGB) -> std::expected<void, FTextureBuildOperationError>;
	ASSETFORGEBUILTINS_API auto SetTexture2DMaxResolution(
		DTexture2D& Texture, uint32 MaxResolution) -> std::expected<void, FTextureBuildOperationError>;
	ASSETFORGEBUILTINS_API auto SetTexture2DCompressionQuality(
		DTexture2D& Texture,
		ETextureCompressionQuality Quality) -> std::expected<void, FTextureBuildOperationError>;
	ASSETFORGEBUILTINS_API auto SetTexture2DAlphaMipMode(
		DTexture2D& Texture, ETextureAlphaMipMode Mode) -> std::expected<void, FTextureBuildOperationError>;
	ASSETFORGEBUILTINS_API auto SetTexture2DAlphaCoverageThreshold(
		DTexture2D& Texture, float Threshold) -> std::expected<void, FTextureBuildOperationError>;
}
