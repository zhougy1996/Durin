#pragma once

#include "CoreMinimal.h"
#include "Shader/MaterialShaderIdentity.h"
#include "DObject/ObjectKey.h"
#include "Widgets/MControls.h"

namespace Durin
{
	enum class EMaterialResourceState : uint8;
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
	class MMaterialStatistics final : public MVerticalBox
	{
	public:
		static auto Create(std::weak_ptr<FAssetEditorToolkit> Owner) -> std::shared_ptr<MMaterialStatistics>;
		auto Observe(DMaterialInterface* Material, float DeltaSeconds) -> void;

	private:
		auto Describe(const DMaterialInterface& Material) -> std::string;
		std::shared_ptr<MWrappedLabel> Summary;
		FObjectKey Target;
		EMaterialResourceState State{};
		float UntilSample = 0;
		FMaterialShaderMapId Displayed;
		bool bMeasure = false;
		std::string Measurement;
	};
	auto OpenReferencedMaterialAsset(FAssetEditorToolkit& Toolkit, std::string_view Path, std::string_view ClassName) -> bool;
	auto NavigateToFunctionNode(FAssetEditorToolkit& From, std::string_view Resource, const FGuid& NodeId) -> bool;
}
