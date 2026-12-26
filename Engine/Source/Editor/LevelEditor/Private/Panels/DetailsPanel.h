#pragma once

#include "CoreMinimal.h"
#include "DObject/AssetPath.h"

#include "DObject/ObjectPtr.h"
#include "PropertyEditor/DetailPanel.h"
#include "Panels/DetailsComponentTree.h"
#include "Panels/LevelEditorPanel.h"

namespace Durin
{
	class AActor;
	class DActorComponent;
	class DSceneComponent;
	class DObject;
	class FProperty;
}

namespace Durin::LevelEditor
{
	class ILevelEditor;
	class FLevelEditorWorkspaceSettings;

	struct FDetailsAssetActions
	{
		std::function<bool(const FTopLevelAssetPath&, std::string&)> RevealAsset;
		std::function<bool(const FPackagePath&, std::string&)> OpenAsset;
	};

	// Draws reflected and customized properties for the current editor selection.
	class FDetailsPanel final : public ILevelEditorPanel
	{
	public:
		FDetailsPanel(ILevelEditor& InEditor, FLevelEditorWorkspaceSettings& InWorkspaceSettings, FDetailsAssetActions InAssetActions,
			std::function<bool()> InPrepareDelete);
		~FDetailsPanel() override;
		auto GetWindowName() const -> const char* override { return "Details"; }
		auto Draw(FLevelEditorContext&) -> void override;
		auto RequestDeactivate() -> bool;

	private:
		auto DrawReflectedProperties(DObject* Object, bool bReadOnly) -> void;
		auto MakePropertyViewContext(bool bReadOnly) const -> FPropertyViewContext;

		std::array<char, 128> PropertySearchText{};
		TObjectPtr<AActor> PropertyActor;
		ILevelEditor& Editor;
		FLevelEditorWorkspaceSettings& WorkspaceSettings;
		FDetailsAssetActions AssetActions;
		std::unique_ptr<IDetailsView> DetailsView = CreateDetailView();
		FDetailsComponentTree ComponentTree;
		float ComponentPaneRatio;
		bool bShowPartitionBudget = false;
	};
} // namespace Durin::LevelEditor
