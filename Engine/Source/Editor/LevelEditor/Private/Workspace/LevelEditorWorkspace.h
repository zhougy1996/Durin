#pragma once

#include "CoreMinimal.h"

#include "Toolkits/AssetEditorTypes.h"
#include "Workspace/LevelDockProfile.h"

namespace Durin::LevelEditor::Workspace
{
	inline const FAssetEditorToolkitId Type{LevelRootKey};
	inline constexpr const char* RootKey = LevelRootKey;
}
