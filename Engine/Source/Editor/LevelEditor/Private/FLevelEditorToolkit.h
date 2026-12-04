#pragma once

#include "CoreMinimal.h"
#include "AssetDefinition/AssetOpenTypes.h"
#include "Delegates/Delegate.h"
#include "DObject/ObjectKey.h"
#include "DObject/WeakObjectPtr.h"
#include "Engine/HostStartup.h"

#include "LevelEditorAPI.h"
#include "ILevelEditor.h"
#include "LevelEditorContentBrowserCallbacks.h"
#include "DObject/SoftObjectPtr.h"
#include "Toolkits/AssetEditorToolkit.h"
#include "Framework/TabManager.h"
#include "Lifecycle/UnsavedLevelDialogPresenter.h"
#include "Settings/EditorSettings.h"

namespace Durin
{
	class DLevel;
	class DPackage;
	class DWorld;
	class FPackagePath;
	class FLevelEditorModule;
	enum class EMapChangeType : uint8;
}

namespace Durin
{
	enum class EPlayStartLocation : uint8;
	enum class EPlayDestination : uint8;

}

namespace Durin::LevelEditor
{
	class ILevelEditorPanel;
	class FActiveLevelState;
	class FLevelEditorWorkspaceSettings;
	class FEditorAssetMoveCoordinator;
	class FSceneViewportPanel;
	class FRenderingDiagnosticsPanel;
	class FSceneImportDialog;
	class FDetailsPanel;
	struct FLevelEditorContext;

	// Hosts the active level, panels, play controls, and project settings.
	class FLevelEditorToolkit final : public FBaseAssetToolkit, public ILevelEditor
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
		auto RequestOpenLevel(const FSoftObjectPath& Path) -> EAssetCommandResult;
		// Reports whether the decision advanced, cancelled, or successfully completed the request.
		LEVELEDITOR_API auto ResolveUnsavedLevel(EUnsavedLevelDialogDecision Decision) -> bool;
		LEVELEDITOR_API auto RequestCloseLevel() -> bool;
		LEVELEDITOR_API auto SaveLevelAs(const FPackagePath& Path) -> bool;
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
		LEVELEDITOR_API auto DrawFileMenu() -> void override;
		LEVELEDITOR_API auto DrawEditMenu() -> void override;
		LEVELEDITOR_API auto DrawWindowMenu() -> void override;
		LEVELEDITOR_API auto OnDrawToolkit(bool bActive) -> bool override;
		LEVELEDITOR_API auto ResetLayout() -> void override;

	protected:
		auto FocusEditorView() -> void override;
		auto PostInitAssetEditor() -> void override;

	private:
		friend class ::Durin::FLevelEditorModule;

		enum class ELevelOperation { OpenLevel, CloseLevel, OpenProject, SaveAs };
		enum class ELevelRequestPhase { ConfirmUnsaved, EnterSavePath };
		struct FPendingLevelRequest
		{
			ELevelOperation Operation;
			FObjectKey SourceLevel;
			std::string TargetPath;
			std::vector<TWeakObjectPtr<DPackage>> OtherDirtyMaps;
			ELevelRequestPhase Phase = ELevelRequestPhase::ConfirmUnsaved;
			bool bOpenDialog = true;
			std::string Message;
			std::string Error;
			std::array<char, 512> SaveAsPath{};
		};

		auto InitializeContext() -> void;
		auto PruneAndSaveWorkspaceSettings() -> void;
		auto CreatePanels() -> void;
		auto BindMapEvents() -> void;
		auto HandleMapChanged(EMapChangeType Type) -> void;
		auto ActivateCurrentLevel() -> void;
		auto PrepareLevelViewForClose() -> bool;
		auto ReleaseLevelView() -> void;
		auto CreateImportDialogs() -> void;
		auto RequestContentBrowserImport(
			std::string_view Directory, EImportDialogType Type) -> void;
		auto DrawContentBrowserImport(
			EImportDialogType Type, bool bAllowAssetMutation) -> void;
		auto DrawProjectSettings(std::string& OutError) -> void;
		auto DrawViewportPreferences(std::string& OutError) -> void;
		auto ResetViewportPreferences() -> bool;
		auto LoadProjectSettings() -> bool;
		auto SaveProjectSettings() -> bool;
		auto RequestOpenProject(std::string ProjectFile) -> void;
		auto GetEditorLevel() const -> DLevel*;
		auto GetCurrentLevelAsset() const -> DWorld*;
		auto IsCurrentLevelDirty() const -> bool;
		auto CanEditCurrentLevel() const -> bool;
		auto SaveCurrentLevel() -> bool;
		auto SaveCurrentLevelAs(const FPackagePath& Path, std::string* OutError = nullptr) -> bool;
		auto CloseCurrentLevel() -> bool;
		auto RequestSaveAs() -> void;
		auto DrawLevelDialogs() -> void;
		auto IsAwaiting(ELevelRequestPhase Phase) const -> bool;
		auto BeginTransition(ELevelOperation Operation, std::string Path = {}) -> bool;
		auto CancelStaleRequest() -> void;
		auto CompletePendingTransition() -> bool;
		auto SetError(std::string Message) -> void;
		auto StartPlay(EPlayStartLocation StartLocation, EPlayDestination Destination) -> void;
		auto ApplyPlayChanges(bool bSelectedOnly) -> void;
		auto BuildDefaultLayout(uint32 DockSpaceId, float DockSpaceWidth, float DockSpaceHeight) -> void;

		TWeakObjectPtr<DEditorEngine> EditorOwner;
		std::unique_ptr<FLevelEditorContext> Context;
		std::unique_ptr<FActiveLevelState> ActiveLevelState;
		FDelegateHandle MapChangedHandle;
		TWeakObjectPtr<DPackage> ActiveLevelPackage;
		// Module-owned services outlive this registered workspace.
		std::shared_ptr<FLevelEditorWorkspaceSettings> WorkspaceSettingsOwner;
		FLevelEditorWorkspaceSettings& WorkspaceSettings;
		FContentBrowserCallbacks ContentBrowserCallbacks;
		std::function<void()> OpenProjectBrowser;
		std::optional<FPendingLevelRequest> PendingLevelRequest;
		FUnsavedLevelDialogPresenter UnsavedLevelDialog;
		std::unique_ptr<FEditorAssetMoveCoordinator> AssetMoveCoordinator;
		std::unique_ptr<FSceneImportDialog> SceneImportDialog;
		std::vector<std::unique_ptr<ILevelEditorPanel>> Panels;
		// Panel pointers are non-owning aliases into the Panels collection.
		FSceneViewportPanel* SceneViewportPanel = nullptr;
		FRenderingDiagnosticsPanel* RenderingDiagnosticsPanel = nullptr;
		FDetailsPanel* DetailsPanel = nullptr;
		FEditorTabWindow RootWindow;
		bool bResetLayoutRequested = false;
		bool bWasActive = false;
		FEditorSettingsPageRegistration ViewportSettingsPage;
		FEditorSettingsPageRegistration ProjectSettingsPage;
		TSoftObjectPtr<DWorld> StartupLevel;
		TSoftObjectPtr<DWorld> PendingStartupLevel;
		std::string EditorError;
		bool bViewportPreparedForClose = false;
		bool bReleased = false;
	};
} // namespace Durin::LevelEditor
