#pragma once

#include "CoreMinimal.h"
#include "AssetDefinition/AssetOpenTypes.h"
#include "Delegates/Delegate.h"
#include "DObject/ObjectKey.h"
#include "DObject/WeakObjectPtr.h"
#include "Engine/HostStartup.h"

#include "LevelEditorAPI.h"
#include "Notifications/Notification.h"
#include "ILevelEditor.h"
#include "LevelEditorContentBrowserCallbacks.h"
#include "Toolkits/AssetEditorToolkit.h"
#include "Framework/RetainedWorkspace.h"
#include "Lifecycle/LevelSaveDialogs.h"
#include "Settings/EditorSettings.h"

namespace Durin
{
	class DEditorEngine;
	class DLevel;
	class DPackage;
	class DWorld;
	class FPackagePath;
	class FLevelEditorModule;
	enum class EMapChangeType : uint8;
}

namespace Durin::LevelEditor
{
	struct FLevelEditorCommands;
	class FLevelEditorWorkspaceSettings;
	class FEditorAssetMoveCoordinator;
	class FSceneViewportPanel;
	class FRenderingDiagnosticsPanel;
	class FMonaDetails;
	class FMonaWorldOutliner;
	struct FLevelEditorContext;

	// Hosts the active level, panels, play controls, and project settings.
	class FLevelEditorToolkit final : public FAssetEditorToolkit, public ILevelEditor, public IRetainedWorkspace
	{
	public:
		FLevelEditorToolkit(std::shared_ptr<FLevelEditorWorkspaceSettings> InWorkspaceSettings,
			FContentBrowserCallbacks InContentBrowserCallbacks,
			std::function<void()> InOpenProjectBrowser, DEditorEngine& EditorHost);
		LEVELEDITOR_API auto OnClose() -> void override;
		LEVELEDITOR_API ~FLevelEditorToolkit() override;
		auto GetSelectionSet() const -> const FLevelEditorSelectionSet* override;
		auto GetMutableSelectionSet() -> FLevelEditorSelectionSet* override;
		auto GetElementSelection() const -> const FComponentElementSelection* override;
		auto GetMutableElementSelection() -> FComponentElementSelection* override;
		auto GetLevel() const -> DLevel* override;
		auto IsReadOnly() const -> bool override;
		auto GetAssetEditorSubsystem() const -> DAssetEditorSubsystem* override;
		auto GetActorEditor() const -> DEditorActorSubsystem* override;
		auto ActivateViewportEditMode(std::string_view Id) -> bool override;
		void EndModeTransform(const DEdMode& Mode, bool bDeactivating) override;
		auto CancelViewportTransform() -> bool override;
		auto ReportEditError(std::string Message) -> void override { SetError(std::move(Message)); }
		LEVELEDITOR_API auto Construct() -> void;
		LEVELEDITOR_API auto GetToolkitId() const -> const FAssetEditorToolkitId& override;
		LEVELEDITOR_API auto GetEditorDisplayName() const -> std::string override;
		auto GetLastOperationError() const -> std::string override { return EditorError; }
		auto GetOwnedEditingObjects() const -> std::optional<std::vector<DObject*>> override;
		LEVELEDITOR_API auto RequestDeactivate() -> bool override;
		auto OnRequestClose(EAssetEditorCloseReason Reason) -> bool override;
		auto PrepareForExit() -> bool override;
		auto SaveForExit() -> bool override;
		auto GetUnsavedChanges() const -> std::vector<FAssetEditorUnsavedChange> override;
		// Handled means the workspace owns the request and reports any execution failure.
		LEVELEDITOR_API auto CancelLevelOpen() -> bool;
		LEVELEDITOR_API auto RequestOpenLevel(const FSoftObjectPath& Path) -> EAssetCommandResult;
		LEVELEDITOR_API auto RequestCloseLevel() -> EAssetCommandResult;
		LEVELEDITOR_API auto SetRootGameMode(DClass* GameMode) -> bool;
		LEVELEDITOR_API auto EnableWorldPartition() -> bool;
		LEVELEDITOR_API auto RequestSaveAs() -> EAssetCommandResult;
		// Reports whether the decision advanced, cancelled, or successfully completed the request.
		LEVELEDITOR_API auto ResolveUnsavedLevel(EUnsavedLevelDialogDecision Decision) -> bool;
		// Submits the destination for a request that is waiting for a save path.
		LEVELEDITOR_API auto SubmitSavePath(const FPackagePath& Path) -> bool;
		// Returns the rename dialog's error text, or an empty string on success.
		LEVELEDITOR_API auto RenameCurrentLevel(std::string_view NewName) -> std::string;
		LEVELEDITOR_API auto OnCanSaveAsset(const DObject& Object) const -> bool override;
		LEVELEDITOR_API auto OnSaveAsset(DObject& Object) -> bool override;
		LEVELEDITOR_API auto OnCanUndo() const -> bool override;
		LEVELEDITOR_API auto OnCanRedo() const -> bool override;
		LEVELEDITOR_API auto GetUndoDescription() const -> std::string override;
		LEVELEDITOR_API auto GetRedoDescription() const -> std::string override;
		LEVELEDITOR_API auto OnUndo() -> bool override;
		LEVELEDITOR_API auto OnRedo() -> bool override;
		LEVELEDITOR_API auto ResetLayout() -> void override;

	protected:
		auto FocusEditorView() -> void override;
		auto PostInitAssetEditor() -> void override;

	private:
		friend class ::Durin::FLevelEditorModule;

		enum class ELevelOperation { OpenLevel, CloseLevel, SaveAs };
		struct FPendingLevelRequest
		{
			ELevelOperation Operation;
			FObjectKey SourceLevel;
			std::string TargetPath;
			std::vector<TWeakObjectPtr<DPackage>> OtherDirtyMaps;
			std::shared_ptr<FLevelSaveDialog> Dialog;
			bool bCurrentDirty = false;
			uint64 MapChangeId = 0;
			FNotificationId Progress = 0;
			bool bEditedWhileLoading = false;
		};

		auto InitializeContext() -> void;
		auto PruneAndSaveWorkspaceSettings() -> void;
		auto CreatePanels() -> void;
		auto BindMapEvents() -> void;
		auto HandleMapChanged(EMapChangeType Type) -> void;
		auto ActivateCurrentLevel() -> void;
		auto PrepareLevelViewForClose() -> bool;
		auto ReleaseLevelView() -> void;
		auto DescribeViewportPreferences(ISettingsForm& Form) -> void;
		auto ResetViewportPreferences() -> bool;
		auto GetEditorLevel() const -> DLevel*;
		auto GetCurrentLevelAsset() const -> DWorld*;
		auto IsCurrentLevelDirty() const -> bool;
		auto CanEditCurrentLevel() const -> bool;
		auto SaveCurrentLevel() -> bool;
		auto CloseCurrentLevel() -> bool;
		auto UpdateSaveDialog() -> void;
		auto HasPendingOperation() const -> bool;
		auto GetDialog() const -> std::shared_ptr<FWorkspaceDialog> override;
		auto BeginTransition(ELevelOperation Operation, std::string Path = {}) -> void;
		auto EnterUnsavedConfirmation() -> void;
		auto EnterSaveAs() -> void;
		auto GetOtherDirtyMaps(ELevelOperation Operation) const -> std::vector<TWeakObjectPtr<DPackage>>;
		auto RefreshMapConfirmation() -> bool;
		auto CancelStaleRequest() -> void;
		auto BeginLevelOpen() -> bool;
		auto CanCommitLevelOpen(uint64 Id) -> bool;
		auto CompletePendingTransition() -> bool;
		enum class EChoice { Level, GameMode, EditMode };
		auto ShowChoices(EChoice Choice) -> void;
		auto ApplyPlayChanges(bool SelectedOnly) -> void;
		auto EnsureOutliner() -> FMonaWorldOutliner&;
		auto EnsureDetails() -> FMonaDetails&;
		auto SetPanelOpener(FOpenPanel Open) -> void override { OpenPanel = std::move(Open); }
		auto PanelContent(const Dock::FKey& Key) -> std::shared_ptr<MWidget> override;
		auto FocusPanel(std::string_view Panel) -> void override;
		auto UpdatePanels() -> void override;
		auto SetError(std::string Message) -> void;

		TWeakObjectPtr<DEditorEngine> EditorOwner;
		std::unique_ptr<FLevelEditorContext> Context;
		FDelegateHandle MapChangedHandle;
		FDelegateHandle PackageChangedHandle;
		FDelegateHandle TransactionChangedHandle;
		TWeakObjectPtr<DPackage> ActiveLevelPackage;
		// Module-owned services outlive this registered workspace.
		std::shared_ptr<FLevelEditorWorkspaceSettings> WorkspaceSettingsOwner;
		FLevelEditorWorkspaceSettings& WorkspaceSettings;
		FContentBrowserCallbacks ContentBrowserCallbacks;
		std::function<void()> OpenProjectBrowser;
		std::optional<FPendingLevelRequest> PendingLevelRequest;
		std::unique_ptr<FEditorAssetMoveCoordinator> AssetMoveCoordinator;
		std::shared_ptr<FLevelEditorCommands> Commands;
		std::unique_ptr<FSceneViewportPanel> SceneViewportPanel;
		std::unique_ptr<FRenderingDiagnosticsPanel> RenderingDiagnosticsPanel;
		std::shared_ptr<FWorkspaceDialog> ChoiceDialog;
		std::shared_ptr<FMonaDetails> MonaDetails;
		std::shared_ptr<FMonaWorldOutliner> MonaOutliner;
		bool bEmbeddedPlay = false;
		FOpenPanel OpenPanel;
		FEditorSettingsPageRegistration ViewportSettingsPage;
		std::string EditorError;
		bool bViewportPreparedForClose = false;
		bool bReleased = false;
	};
} // namespace Durin::LevelEditor
