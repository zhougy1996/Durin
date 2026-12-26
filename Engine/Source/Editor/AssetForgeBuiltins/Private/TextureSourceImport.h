#pragma once

#include "CoreMinimal.h"
#include "Asset/AssetImportData.h"
#include "EncodedSourceSnapshot.h"
#include "Texture/TextureCubeBuild.h"

namespace Durin::AssetForge::Builtins
{
	auto TexturePackageFilename(const DPackage& Package) -> std::expected<std::string, std::string>;
	auto CaptureTextureSource(std::string_view PackageFilename, std::string_view Filename,
		std::string_view Role, uint64 Limit, FAssetImportDataState& Import)
		-> std::expected<FEncodedSourceSnapshot, std::string>;
	auto CommitCubeImport(DTextureCube& Texture, const FTextureCubeBuildRequest& Request,
		FAssetImportDataState Import) -> std::expected<void, std::string>;
}
