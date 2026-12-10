#pragma once

#include "CoreMinimal.h"
#include "Delegates/Delegate.h"

#include "Asset/MutationExtensions.h"
#include "Toolkits/AssetEditorToolkit.h"
#include "Toolkits/AssetEditorSession.h"
#include "MaterialEditorAPI.h"
#include "DObject/ObjectPtr.h"
#include "PropertyEditor/PropertyView.h"
#include "Widgets/MaterialFunctionCallPicker.h"
#include "Settings/EditorSettings.h"

namespace Durin
{
	class DMaterialInterface;
	class DMaterial;
	class DMaterialInstance;
	class DMaterialFunction;
	struct FTransactionContext;
}

namespace Durin::MaterialEditor
{
	class FMaterialPreview;
	class FMaterialGraphCanvas;
	class FMaterialEditorProfileSettings;
	class FMaterialEditingSession;
	struct FMaterialFunctionEditingSession;

	inline const FAssetEditorToolkitId MaterialFunctionWorkspaceType("MaterialFunctionEditor");

	class FMaterialEditor final : public FBaseAssetToolkit
	{
	public:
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
		MATERIALEDITOR_API auto OnPackageReloaded(DPackage* Previous, DPackage* Replacement) -> void override;
		auto GetOwnedEditingObjects() const -> std::optional<std::vector<DObject*>> override;
		auto CreateReloadParticipant() -> std::shared_ptr<IObjectReplacementParticipant> override;
		MATERIALEDITOR_API auto OnIsAssetDirty(const DObject& Object) const -> bool override;
		auto OnRequestCloseAsset(DObject& Asset) -> bool override;
		auto NeedsCloseConfirmation(const DObject& Asset) const -> bool override;
		auto ApplyBeforeClose(DObject& Asset) -> bool override;
		auto PrepareToDiscardDraft(DObject& Asset) -> bool override;
		auto GetClosePrimaryAction() const -> EAssetEditorCloseResponse override { return EAssetEditorCloseResponse::Apply; }
		auto DrawClosePrompt(const FAssetEditorClosePrompt& Prompt) -> std::optional<EAssetEditorCloseResponse> override;
		MATERIALEDITOR_API auto OnCanSaveAsset(const DObject& Object) const -> bool override;
		MATERIALEDITOR_API auto OnCanUndo() const -> bool override;
		MATERIALEDITOR_API auto OnCanRedo() const -> bool override;
		MATERIALEDITOR_API auto GetUndoDescription() const -> std::string override;
		MATERIALEDITOR_API auto GetRedoDescription() const -> std::string override;
		MATERIALEDITOR_API auto OnUndo() -> bool override;
		MATERIALEDITOR_API auto OnRedo() -> bool override;
		MATERIALEDITOR_API auto OnDrawToolkit(bool bActive) -> bool override;
		MATERIALEDITOR_API auto ResetLayout() -> void override;
		auto OnClose() -> void override;
		MATERIALEDITOR_API auto NavigateToNode(const FGuid& NodeId) -> bool;
	protected:
		auto PostInitAssetEditor() -> void override;

	private:
		friend struct FMaterialEditorTestAccess;
		friend struct FMaterialEditingSessionTestAccess;
		friend struct FMaterialGraphCanvasTestAccess;
		friend struct FMaterialFunctionEditorTestAccess;

		auto ResetSession(DObject& Source) -> bool;
		auto ResetEditingSession(DMaterial& Source) -> bool;
		auto ReleaseActiveSession() -> void;
		auto GetActiveMaterial() const -> DMaterialInterface*;
		auto HasUnappliedChanges() const -> bool;
		auto ApplyWorkingCopy() -> bool;
		auto DrawMaterialView(std::string_view Resource, DMaterialInterface* Material) -> void;
		auto DrawToolbar(DMaterialInterface* Material) -> void;
		auto DrawDraftActions() -> void;
		auto DrawPreferences(std::string& OutError) -> void;
		auto GetPreferencesPageId() const -> std::string;
		auto SetAutoCompile(bool bEnabled) -> void;
		auto ResetPreferences() -> bool;
		auto DrawDockLayout(std::string_view Resource, DMaterialInterface* Material) -> void;
		auto DrawPreviewPanel(DMaterialInterface* Material, float Height) -> void;
		auto DrawGraphPanel(std::string_view Resource, float Height) -> void;
		auto DrawDetailsPanel(std::string_view Resource, DMaterialInterface* Material) -> void;
		auto DrawParametersPanel(std::string_view Resource, DMaterialInterface* Material) -> void;
		auto DrawSelectedFunction(const FMaterialGraphCanvas& Canvas, DMaterial& Base) -> void;
		auto FinishActivePropertyEdit(bool bCancel) -> bool;
		auto MakePropertyViewContext() -> FPropertyViewContext;
		auto SetError(std::string Message) -> void;
		auto GetOrCreateCanvas()
			-> FMaterialGraphCanvas&;
		auto CancelCanvasInteraction() -> bool;
		auto CaptureCanvasViewport() -> void;

		auto ResetFunctionSession(DMaterialFunction& Source) -> bool;
		auto RegisterUndo() -> void;
		auto UnregisterUndo() -> void;
		auto HandleTransaction(const FTransactionContext& Context) -> void;
		auto CancelFunctionInteractions() -> bool;
		auto ResetFunctionLayout() -> void;
		auto DrawFunction(bool bActive) -> bool;
		auto DrawMaterialFunctionView(std::string_view Resource, FMaterialFunctionEditingSession& Session) -> void;
		auto DrawFunctionCallDetails(FMaterialFunctionEditingSession& Session) -> void;
		auto DrawInputs(FMaterialFunctionEditingSession& Session) -> void;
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
		std::array<char, 128> ParameterSearchText{};
		std::string ErrorMessage;
		FPropertyView PropertyView;
		bool bExecutingApply = false;
		bool bPendingLayoutReset = false;
	};
}
