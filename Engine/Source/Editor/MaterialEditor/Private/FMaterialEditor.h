#pragma once

#include "CoreMinimal.h"
#include "MaterialEditorUI.h"
#include "Widgets/MControls.h"
#include "Delegates/Delegate.h"

#include "Toolkits/MonaAssetEditorToolkit.h"
#include "Toolkits/AssetEditorSession.h"
#include "MaterialEditorAPI.h"
#include "DObject/ObjectPtr.h"
#include "Settings/EditorSettings.h"

namespace Durin
{
	struct FMaterialProgramDiagnostic;
	class DMaterialInterface;
	class DMaterial;
	class DMaterialInstance;
	class DMaterialFunction;
	struct FTransactionContext;
}

namespace Durin::MaterialEditor
{
	class FMaterialPreview;
	class FMaterialParameterPreview;
	class FMaterialGraphCanvas;
	struct FMaterialGraphCommands;
	class FMaterialEditorProfileSettings;
	class FMaterialEditingSession;
	struct FMaterialFunctionEditingSession;

	inline const FAssetEditorToolkitId MaterialFunctionWorkspaceType("MaterialFunctionEditor");

	class FMaterialEditor final : public FMonaAssetEditorToolkit
	{
	public:
		MATERIALEDITOR_API auto RequestReload() -> void;
		auto GetLastOperationError() const -> std::string override { return ErrorMessage; }
		auto GetLayoutVersion() const -> uint32 override;
		auto OnResourceIdRemapped(std::string_view Source, std::string_view Destination) -> void override;
		FMaterialEditor();
		explicit FMaterialEditor(std::in_place_type_t<FMaterialFunctionEditingSession>);

		MATERIALEDITOR_API ~FMaterialEditor() override;
		MATERIALEDITOR_API auto GetToolkitId() const -> const FAssetEditorToolkitId& override;
		MATERIALEDITOR_API auto OnOpenAsset(DObject& Object) -> bool override;
		MATERIALEDITOR_API auto OnActivateAsset(DObject& Object) -> void override;
		MATERIALEDITOR_API auto RequestDeactivate() -> bool override;
		MATERIALEDITOR_API auto OnCloseAsset(DObject& Object) -> void override;
		MATERIALEDITOR_API auto OnSaveAsset(DObject& Object) -> bool override;
		MATERIALEDITOR_API auto OnDiscardAsset(DObject& Object) -> bool override;
		auto GetSessionAsset() const -> std::optional<DObject*> override;
		auto CreateReloadParticipant() -> std::shared_ptr<IObjectReplacementParticipant> override;
		MATERIALEDITOR_API auto OnIsAssetDirty(const DObject& Object) const -> bool override;
		auto OnRequestCloseAsset(DObject& Asset) -> bool override;
		auto NeedsCloseConfirmation(const DObject& Asset) const -> bool override;
		auto ApplyBeforeClose(DObject& Asset) -> bool override;
		auto PrepareToDiscardDraft(DObject& Asset) -> bool override;
		auto GetClosePrimaryAction() const -> EAssetEditorCloseResponse override { return EAssetEditorCloseResponse::Apply; }
		MATERIALEDITOR_API auto OnCanSaveAsset(const DObject& Object) const -> bool override;
		MATERIALEDITOR_API auto OnCanUndo() const -> bool override;
		MATERIALEDITOR_API auto OnCanRedo() const -> bool override;
		MATERIALEDITOR_API auto GetUndoDescription() const -> std::string override;
		MATERIALEDITOR_API auto GetRedoDescription() const -> std::string override;
		MATERIALEDITOR_API auto OnUndo() -> bool override;
		MATERIALEDITOR_API auto OnRedo() -> bool override;
		auto OnClose() -> void override;
		MATERIALEDITOR_API auto NavigateToNode(const FGuid& NodeId) -> bool;
	protected:
		auto PostInitAssetEditor() -> void override;

	private:
		auto ResetSession(DObject& Source) -> bool;
		auto ResetEditingSession(DMaterial& Source) -> bool;
		auto ReleaseActiveSession() -> void;
		auto GetActiveMaterial() const -> DMaterialInterface*;
		auto HasUnappliedChanges() const -> bool;
		auto ApplyWorkingCopy() -> bool;
		auto DescribePreferences(ISettingsForm& Form) -> void;
		auto GetPreferencesPageId() const -> std::string;
		auto SetAutoCompile(bool bEnabled) -> void;
		auto ResetPreferences() -> bool;
		auto EndCanvasInteraction() -> bool;
		auto SetError(std::string Message) -> void override;
		auto CreatePanels() -> FAssetEditorPanels override;
		auto Tick(float DeltaSeconds) -> void override;
		auto OnAssetReloaded(DObject& Asset) -> void override;
		auto SuspendPreview() -> void;
		std::shared_ptr<MSizeBox> PreviewSlot;
		std::shared_ptr<FMaterialParameterPreview> ParameterPreview;
		std::shared_ptr<MSizeBox> InspectorSlot;
		std::shared_ptr<MLabel> Status;
		std::weak_ptr<FMaterialPreview> MountedPreview;
		std::shared_ptr<MSizeBox> GraphSlot;
		std::shared_ptr<FMaterialGraphCommands> GraphCommands;
		std::shared_ptr<class MMaterialGraph> GraphWidget;
		std::weak_ptr<FMaterialGraphCanvas> MountedCanvas;
		std::shared_ptr<MMaterialStatistics> Statistics;
		std::shared_ptr<MWrappedLabel> Diagnostics;
		std::shared_ptr<MSizeBox> DiagnosticLinks;
		std::vector<FMaterialProgramDiagnostic> ShownDiagnostics;
		uint64 ShownRevision = 0;
		std::optional<FGuid> ShownNode;
		FGuid ShownOutput;
		std::array<bool, 2> InspectorVisibility{};
		auto AttachGraph(const std::shared_ptr<FMaterialGraphCanvas>& Canvas) -> void;
		auto BuildInspector(const std::shared_ptr<FMaterialGraphCanvas>& Canvas) -> void;
		auto GetOrCreateCanvas()
			-> FMaterialGraphCanvas&;
		auto CaptureCanvasViewport() -> void;

		auto ResetFunctionSession(DMaterialFunction& Source) -> bool;
		auto RegisterUndo() -> void;
		auto UnregisterUndo() -> void;
		auto HandleTransaction(const FTransactionContext& Context) -> void;
		using FMaterialSessionPtr = std::shared_ptr<FMaterialEditingSession>;
		using FFunctionSessionPtr = std::shared_ptr<FMaterialFunctionEditingSession>;
		// The factory fixes the alternative. A null pointer means there is no open draft.
		std::variant<FMaterialSessionPtr, FFunctionSessionPtr> ActiveSession;
		auto IsFunctionEditor() const -> bool { return std::holds_alternative<FFunctionSessionPtr>(ActiveSession); }
		auto GetMaterialSession() const -> const FMaterialSessionPtr& { return std::get<FMaterialSessionPtr>(ActiveSession); }
		auto GetFunctionSession() const -> const FFunctionSessionPtr& { return std::get<FFunctionSessionPtr>(ActiveSession); }
		auto GetWorkingObject() const -> DObject*;
		FDelegateHandle UndoHandle;
		FDelegateHandle RedoHandle;

		FAssetEditorSession EditorSession;
		std::unique_ptr<FMaterialEditorProfileSettings> ProfileSettings;
		FEditorSettingsPageRegistration SettingsPage;
		std::string ErrorMessage;
		bool bExecutingApply = false;
	};
}
