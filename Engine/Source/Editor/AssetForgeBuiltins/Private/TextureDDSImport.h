#pragma once

#include "CoreMinimal.h"
#include "Asset/AssetImportData.h"
#include "Image/DDSFile.h"
#include "Import/EditorReimportHandler.h"
#include "Misc/FeedbackContext.h"
#include "Texture/Texture.h"

namespace Durin::AssetForge::Builtins
{
	auto MatchesDDSHeader(FByteView Header, Image::EDDSDimension Dimension) -> std::expected<bool, std::string>;
	auto IsDDSFile(std::string_view Filename) -> bool;

	auto ImportSlicedDDS(DClass* Class, DPackage& Package, FName Name, EObjectFlags Flags,
		std::string_view Filename, FFeedbackContext& Feedback, bool& Canceled,
		std::optional<bool> SRGBOverride = {}) -> std::expected<DObject*, std::string>;
	auto GetSlicedDDSSource(const DTexture& Texture) -> const FSourceFile*;
	auto ReimportSlicedDDS(DTexture& Texture, const FSourceFile& Source,
		std::optional<std::span<const std::string>> Files = {}) -> FReimportResult;
}
