#pragma once

#include "CoreMinimal.h"
#include "Shader/MaterialShaderIdentity.h"

namespace Durin
{
	class ISettingsForm;
	class DMaterial;
	class DMaterialInterface;
	class FAssetEditorToolkit;
	struct FMaterialProgramDiagnostic;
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
	auto ResetMaterialEditorPreferences(FMaterialEditorProfileSettings& Settings) -> bool;
	class FMaterialStatisticsView
	{
	public:
		auto RequestSourceSize() -> void { bMeasure = true; }
		auto Describe(const DMaterialInterface& Material) -> std::string;

	private:
		FMaterialShaderMapId Displayed;
		bool bMeasure = false;
		std::string Measurement;
	};
	auto OpenReferencedMaterialAsset(FAssetEditorToolkit& Toolkit, std::string_view Path, std::string_view ClassName) -> bool;
	auto NavigateToFunctionNode(FAssetEditorToolkit& From, std::string_view Resource, const FGuid& NodeId) -> bool;
}
