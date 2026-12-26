#pragma once

#include "CoreMinimal.h"
#include "AssetForge/Builtins/Texture2DImport.h"
#include "Asset/AssetImportData.h"
#include "EncodedSourceSnapshot.h"

namespace Durin::AssetForge::Builtins
{
	inline constexpr std::string_view Texture2DFileFormats[] = {"png", "jpg", "jpeg", "bmp", "tga", "dds"};

	auto PrepareTexture2DSource(const FEncodedSourceSnapshot& Snapshot, bool DDS,
		bool PreserveBlocks = false) -> FTexture2DPreparationResult;
	auto MakeTexture2DImportState(const FPreparedTexture2DImport& Input, FSourceHint Hint) -> FAssetImportDataState;
}
