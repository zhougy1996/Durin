#pragma once

#include "CoreMinimal.h"

#include "LevelEditorAPI.h"
#include "DObject/AssetPath.h"

namespace Durin::LevelEditor
{
	// Allows Level-owned workflows to reveal import results through a host-owned browser.
	struct FContentBrowserCallbacks
	{
		std::function<bool(std::string_view)> RevealAsset;
		std::function<bool(std::string_view)> RevealDirectory;
		std::function<std::vector<FTopLevelAssetPath>()> GetSelectedAssets;
	};
} // namespace Durin::LevelEditor
