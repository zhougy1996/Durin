#pragma once

#include "CoreMinimal.h"
#include "MaterialEditorUI.h"
#include "Widgets/MControls.h"
#include "DObject/StrongObjectPtr.h"
#include "Toolkits/AssetEditorSession.h"
#include "PropertyEditor/PropertyEditController.h"
#include "Settings/EditorSettings.h"
#include "Toolkits/MonaAssetEditorToolkit.h"

namespace Durin { class DMaterialInstance; class DMaterialInterface; }

namespace Durin::MaterialEditor
{
	class FMaterialEditorProfileSettings;
	class FMaterialParameterPanelModel;
	class FMaterialPreview;
	class FMaterialParameterPreview;
	struct FMaterialParameterPanelEntry;

	class FMaterialInstanceEditor final : public FMonaAssetEditorToolkit
	{
	public:
		explicit FMaterialInstanceEditor();
		~FMaterialInstanceEditor() override;
		auto GetToolkitId() const -> const FAssetEditorToolkitId& override;
		auto GetLayoutVersion() const -> uint32 override;
		auto GetLastOperationError() const -> std::string override { return ErrorMessage; }
		auto OnOpenAsset(DObject& Object) -> bool override;
		auto OnActivateAsset(DObject& Object) -> void override;
		auto RequestDeactivate() -> bool override;
		auto OnCloseAsset(DObject& Object) -> void override;
		auto GetOwnedEditingObjects() const -> std::optional<std::vector<DObject*>> override;
		auto CreateReloadParticipant() -> std::shared_ptr<IObjectReplacementParticipant> override;
		auto OnClose() -> void override;
		auto GetUndoDescription() const -> std::string override { return EditorSession.GetUndoDescription(); }
		auto GetRedoDescription() const -> std::string override { return EditorSession.GetRedoDescription(); }

	protected:
		auto PostInitAssetEditor() -> void override;
		auto OnSaveAsset(DObject& Object) -> bool override;
		auto OnDiscardAsset(DObject& Object) -> bool override;
		auto OnIsAssetDirty(const DObject& Object) const -> bool override;
		auto OnCanSaveAsset(const DObject& Object) const -> bool override;
		auto OnCanUndo() const -> bool override { return EditorSession.CanUndo(); }
		auto OnCanRedo() const -> bool override { return EditorSession.CanRedo(); }
		auto OnUndo() -> bool override { return RequestDeactivate() && EditorSession.Undo(); }
		auto OnRedo() -> bool override { return RequestDeactivate() && EditorSession.Redo(); }

	private:
		class FReloadParticipant;
		auto FinishParameterEdit(bool bCancel) -> bool;
		auto MakePropertyViewContext() -> FPropertyViewContext;
		auto SetError(std::string Message) -> void override;
		auto CreatePanels() -> FAssetEditorPanels override;
		auto UpdatePanels(DObject& Asset) -> void override;
		auto OnAssetReloaded(DObject& Asset) -> void override;
		auto SuspendPreview() -> void override;
		auto CustomizeDetails(IDetailLayoutBuilder&) -> void override {}
		std::shared_ptr<MSizeBox> PreviewSlot;
		std::shared_ptr<FMaterialParameterPreview> ParameterPreview;
		std::shared_ptr<MSizeBox> InspectorSlot;
		std::shared_ptr<MLabel> Status;
		auto ReleasePreview() -> void;
		auto GetPreferencesPageId() const -> std::string;

		FAssetEditorSession EditorSession;
		TStrongObjectPtr<DMaterialInstance> Source;
		FPropertyEditController PropertyView;
		std::shared_ptr<FMaterialParameterPanelModel> Parameters;
		uint64 RowRevision = 0;
		uint64 ContentRevision = 0;
		std::array<bool, 5> ShownPreferences{};
		FMaterialStatisticsView Statistics;
		std::shared_ptr<MButton> Measure;
		std::shared_ptr<MWrappedLabel> Diagnostics;
		std::shared_ptr<FMaterialPreview> Preview;
		std::unique_ptr<FMaterialEditorProfileSettings> ProfileSettings;
		FEditorSettingsPageRegistration SettingsPage;
		std::string ErrorMessage;
	};
}
