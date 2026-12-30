#pragma once

#include "CoreMinimal.h"

namespace Durin
{
	class ISettingsForm;
	class FAssetEditorToolkit;
}

namespace Durin::MaterialEditor
{
	class FMaterialEditorProfileSettings;
	struct FMaterialParameterPanelEntry;
	struct FMaterialParameterGroup
	{
		std::string Label;
		std::string Path;
		std::vector<size_t> EntryIndices;
		std::vector<FMaterialParameterGroup> Children;
	};

	auto AddParameterToGroupTree(FMaterialParameterGroup& Root, const FMaterialParameterPanelEntry& Entry,
		size_t EntryIndex) -> void;
	auto DescribeMaterialEditorPreferences(FMaterialEditorProfileSettings& Settings, ISettingsForm& Form,
		std::function<void(bool)> OnCompileChanged = {}) -> void;
	auto ResetMaterialEditorPreferences(FMaterialEditorProfileSettings& Settings, bool ResetCompilation) -> bool;
	auto OpenReferencedMaterialAsset(FAssetEditorToolkit& Toolkit, std::string_view Path, std::string_view ClassName) -> bool;
	auto NavigateToFunctionNode(FAssetEditorToolkit& From, std::string_view Resource, const FGuid& NodeId) -> bool;
}
