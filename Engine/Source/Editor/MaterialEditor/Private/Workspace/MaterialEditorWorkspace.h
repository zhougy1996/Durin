#pragma once

#include "CoreMinimal.h"

#include "Toolkits/AssetEditorTypes.h"

namespace Durin::MaterialEditor::Workspace
{
	inline const FAssetEditorToolkitId Type("MaterialEditor");
	inline constexpr std::string_view RootKey = "MaterialEditor";
	inline constexpr uint32 LayoutVersion = 4;
	inline constexpr uint32 FunctionLayoutVersion = 5;
}
