#pragma once

#include "CoreMinimal.h"

#include "AssetForgeBuiltinsAPI.h"
#include "AssetForge/Builtins/TextureCubeImport.h"
#include "Import/EditorReimportHandler.h"
#include "Factories/Factory.h"

#include "TextureCubeFactory.gen.h"

namespace Durin::AssetForge::Builtins
{
	DCLASS()
	class DTextureCubeFactory final : public DFactory, public FReimportHandler
	{
		GENERATED_BODY()

	public:
		auto ConfigurePanorama(
			const FTextureCubePanoramaImportSettings& InSettings = {}) -> void
		{
			SourceLayout = ETextureCubeSourceLayout::EquirectangularPanorama;
			PanoramaSettings = InSettings;
		}
		auto ConfigureFaces(
			const std::array<std::string, TextureCubeFaceCount>& InFaceFiles,
			const FTextureCubeImportSettings& InSettings = {}) -> void
		{
			SourceLayout = ETextureCubeSourceLayout::SixFaces;
			FaceFiles = InFaceFiles;
			FaceSettings = InSettings;
		}

		auto ConfigureDDS(std::optional<bool> SRGB = {}) -> void
		{
			SourceLayout = ETextureCubeSourceLayout::SixFaces;
			DDSOverride = SRGB;
		}

		auto GetSourceLayout() const -> ETextureCubeSourceLayout
		{
			return SourceLayout;
		}

		ASSETFORGEBUILTINS_API auto ConfigureImportTask(const DAssetImportTask& Task,
			const DObject* Existing, FFeedbackContext* Warn, std::function<void()>& Restore) -> bool override;

		ASSETFORGEBUILTINS_API auto FactoryCreateFile(
			DClass* InClass,
			DObject* InParent,
			FName InName,
			EObjectFlags Flags,
			std::string_view Filename,
			std::string_view Parms,
			FFeedbackContext* Warn, bool& bOutOperationCanceled) -> DObject* override;
		ASSETFORGEBUILTINS_API auto QueryReimportActions(std::string_view AssetClassName) const
			-> FReimportActions override;
		ASSETFORGEBUILTINS_API auto GetSourceFileDialogs(const DObject& Object) const
			-> std::vector<FReimportSourceFileDialog> override;
		ASSETFORGEBUILTINS_API auto GetReimportCapabilities(
			const DObject& Object) const -> FReimportCapabilities override;
		ASSETFORGEBUILTINS_API auto Reimport(
			DObject& Object, FReimportCompletion Completion) const -> void override;
		ASSETFORGEBUILTINS_API auto ReimportFromFiles(
			DObject& Object, std::span<const std::string> Filenames,
			FReimportCompletion Completion) const -> void override;

	private:
		auto MatchesSourceHeader(std::string_view Extension, FByteView Header) const -> std::expected<bool, std::string> override;
		ASSETFORGEBUILTINS_API explicit DTextureCubeFactory(
			const FObjectInitializer& ObjectInitializer);

		ETextureCubeSourceLayout SourceLayout =
			ETextureCubeSourceLayout::EquirectangularPanorama;
		std::array<std::string, TextureCubeFaceCount> FaceFiles;
		std::optional<bool> DDSOverride;
		FTextureCubeImportSettings FaceSettings;
		FTextureCubePanoramaImportSettings PanoramaSettings;
	};
}
