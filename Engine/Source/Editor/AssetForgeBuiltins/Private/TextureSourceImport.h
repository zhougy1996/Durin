#pragma once

#include "CoreMinimal.h"
#include "Asset/AssetImportData.h"
#include "EncodedSourceSnapshot.h"
#include "DObject/DObjectGlobals.h"
#include "Texture/TextureBuildOperation.h"

namespace Durin::AssetForge::Builtins
{
	auto TexturePackageFilename(const DPackage& Package) -> std::expected<std::string, std::string>;
	auto CaptureTextureSource(std::string_view PackageFilename, std::string_view Filename,
		std::string_view Role, uint64 Limit, FAssetImportDataState& Import,
		std::optional<ESourceHintBase> HintBase = {})
		-> std::expected<FEncodedSourceSnapshot, std::string>;

	template<class ImportData = DAssetImportData>
	auto CommitTextureImport(auto& Texture, const auto& Request, auto Import) -> std::expected<void, std::string>
	{
		auto* Data = dynamic_cast<ImportData*>(Texture.GetAssetImportData());
		if (!Data) Data = NewObject<ImportData>(&Texture, "AssetImportData");
		if (!Data) return std::unexpected("Could not allocate texture import metadata.");
		// MarkPackageDirty broadcasts immediately. Observers need the matching source record.
		auto Built = Texture.CachePlatformData(Request, {.bMarkPackageDirty = false});
		if (!Built) return std::unexpected(FormatTextureBuildOperationError(Built.error()));
		Data->SetState(std::move(Import));
		Texture.SetAssetImportData(*Data);
		Texture.MarkPackageDirty();
		return {};
	}
}
