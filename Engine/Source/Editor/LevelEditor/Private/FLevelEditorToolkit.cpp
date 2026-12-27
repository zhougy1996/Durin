#include "Asset/RegistryOperations.h"
#include "Misc/UnifiedError.h"
#include "Asset/LoadErrors.h"
#include "ThirdParty/ImGui/imgui_internal.h"
#include "FLevelEditorToolkit.h"
#include "Workspace/LevelEditorCommands.h"

#include "DObject/Package.h"
#include "Editor/EditorEngine.h"
#include "Notifications/Notification.h"
#include "Transactions/Transaction.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "Framework/TabLayout.h"
#include "Settings/LevelEditorWorkspaceSettings.h"
#include "Assets/EditorAssetMoveCoordinator.h"
#include "Engine/Engine.h"
#include "Engine/Actor.h"
#include "Actors/GameMode.h"
#include "DObject/Class.h"
#include "DObject/DObjectGlobals.h"
#include "Transactions/Transactor.h"
#include "Engine/Level.h"
#include "Engine/World.h"
#include "Toolkits/AssetEditorSession.h"
#include "Workspace/LevelEditorContext.h"
#include "Workspace/LevelEditorWorkspace.h"
#include "Workspace/LevelDockProfile.h"
#include "Workspace/LevelEditorPresentationPolicy.h"
#include "Project/Project.h"
#include "MonaImGui.h"
#include "MonaImGuiCommands.h"
#include "Widgets/MonaImGuiWidgets.h"
#include "Icons/FontAwesomeIcons.h"
#include "Panels/DetailsPanel.h"
#include "Panels/MonaDetails.h"
#include "Widgets/MTreeView.h"
#include "Panels/MonaWorldOutliner.h"
#include "Rendering/MonaReview.h"
#include "PropertyEditor/RetainedPropertyLayout.h"
#include "Panels/LevelEditorPanel.h"
#include "Panels/SceneViewportPanel.h"
#include "Client/SceneViewport.h"
#include "Panels/RenderingDiagnosticsPanel.h"
#include "Panels/WorldOutlinerPanel.h"
#include "Profiling/Profiling.h"
#include "Assets/SceneImportDialog.h"

namespace Durin::LevelEditor
{
	namespace
	{
		template<typename TDialog>
		auto MakeImportDialog(const FImportDialogCallbacks& Callbacks)
			-> std::unique_ptr<TDialog>
		{
			return std::make_unique<TDialog>(Callbacks);
		}
	} // namespace

	FLevelEditorToolkit::FLevelEditorToolkit(std::shared_ptr<FLevelEditorWorkspaceSettings> InWorkspaceSettings,
		FContentBrowserCallbacks InContentBrowserCallbacks,
		std::function<void()> InOpenProjectBrowser, DEditorEngine& EditorHost)
		: EditorOwner(&EditorHost)
		, WorkspaceSettingsOwner(std::move(InWorkspaceSettings))
		, WorkspaceSettings(*WorkspaceSettingsOwner)
		, ContentBrowserCallbacks(std::move(InContentBrowserCallbacks))
		, OpenProjectBrowser(std::move(InOpenProjectBrowser))
	{
	}

	FLevelEditorToolkit::~FLevelEditorToolkit() { OnClose(); }

	auto FLevelEditorToolkit::OnClose() -> void
	{
		if (bReleased) return;
		bReleased = true;
		OpenPanel = {};
		if (MonaOutliner) MonaOutliner->Close();
		MonaOutliner.reset();
		if (MonaDetails) MonaDetails->Close();
		MonaDetails.reset();
		FBaseAssetToolkit::OnClose();
		ViewportSettingsPage = {};
		if (auto* Editor = EditorOwner.Get(); Editor && MapChangedHandle.IsValid())
		{
			Editor->OnPrepareMapTeardown.Unbind();
			Editor->MapChanged.Remove(MapChangedHandle);
		}
		if (Context && SceneViewportPanel)
		{
			if (!bViewportPreparedForClose) // Forced host teardown bypasses OnRequestClose.
			{
				RequestDeactivate();
				bViewportPreparedForClose = PrepareLevelViewForClose();
			}
			if (bViewportPreparedForClose) ReleaseLevelView();
		}
		PendingLevelRequest.reset();
		AssetMoveCoordinator.reset();
		SceneImportDialog.reset();
		Panels.clear();
		Commands.reset();
		SceneViewportPanel = nullptr; RenderingDiagnosticsPanel = nullptr; DetailsPanel = nullptr;
		ActiveLevelPackage.Reset();
		Context.reset();
		ContentBrowserCallbacks = {};
		OpenProjectBrowser = {};
	}

	auto FLevelEditorToolkit::GetSelectionSet() const -> const FLevelEditorSelectionSet*
	{
		return Context ? &Context->GetSelectionSet() : nullptr;
	}

	auto FLevelEditorToolkit::GetMutableSelectionSet() -> FLevelEditorSelectionSet*
	{
		return Context ? &Context->GetMutableSelectionSet() : nullptr;
	}

	auto FLevelEditorToolkit::GetElementSelection() const -> const FComponentElementSelection*
	{
		return Context ? &Context->ElementSelection : nullptr;
	}

	auto FLevelEditorToolkit::GetMutableElementSelection() -> FComponentElementSelection*
	{
		return Context ? &Context->ElementSelection : nullptr;
	}

	auto FLevelEditorToolkit::GetLevel() const -> DLevel*
	{
		return Context ? Context->GetLevel() : nullptr;
	}

	auto FLevelEditorToolkit::IsReadOnly() const -> bool
	{
		return !Context || Context->IsReadOnly();
	}

	auto FLevelEditorToolkit::GetAssetEditorSubsystem() const -> DAssetEditorSubsystem*
	{
		return Context && Context->EditorHost ? Context->EditorHost->GetEditorSubsystem<DAssetEditorSubsystem>() : nullptr;
	}

	auto FLevelEditorToolkit::GetActorEditor() const -> DEditorActorSubsystem*
	{
		return Context ? Context->GetActorEditor() : nullptr;
	}

	auto FLevelEditorToolkit::Construct() -> void
	{
		InitializeContext();
#if defined(_WIN32)
		if (const auto* Value = std::getenv("DURIN_MONA_OUTLINER")) bOpenMonaOutliner = std::string_view(Value) == "1";
#endif
		PruneAndSaveWorkspaceSettings();
		CreatePanels();
		AssetMoveCoordinator = std::make_unique<FEditorAssetMoveCoordinator>(*Context, WorkspaceSettings, *SceneViewportPanel);
		BindMapEvents();
		CreateImportDialogs();
		Context->SynchronizeActiveWorld();
		SceneViewportPanel->GetEditModeManager().Synchronize(*this);
		ViewportSettingsPage = FEditorSettingsPageRegistration({
			.Id = "editor.viewport.host." + std::to_string(FObjectKeyHash{}(FObjectKey(EditorOwner.Get()))), .Label = "Viewport and Controls",
			.Keywords = "camera movement speed occlusion culling grid statistics snap translation rotation scale gizmo",
			.Description = "Level viewport navigation, rendering, overlays and transform snapping. Changes take effect immediately and are saved to the workspace.",
			.Draw = [this](std::string& Error) { DrawViewportPreferences(Error); },
			.Reset = [this] { return ResetViewportPreferences(); },
		});
	}

	auto FLevelEditorToolkit::InitializeContext() -> void
	{
		Context = std::make_unique<FLevelEditorContext>();
		Context->EditorHost = EditorOwner.Get();
		Context->ReportError = [this](std::string Message) { SetError(std::move(Message)); };
	}

	auto FLevelEditorToolkit::PruneAndSaveWorkspaceSettings() -> void
	{
		WorkspaceSettings.PruneInvalidViewportStates();
		WorkspaceSettings.Save(nullptr);
	}

	auto FLevelEditorToolkit::CreatePanels() -> void
	{
		auto FocusActor = [this](const AActor* Actor) { SceneViewportPanel->FocusActor(Actor); };
		Commands = std::make_shared<FLevelEditorCommands>(*Context, FocusActor, [this] { return RequestDeactivate(); },
			[this](std::string_view NewName) { return RenameCurrentLevel(NewName); });
		auto SceneViewport = std::make_unique<FSceneViewportPanel>(*this, *Context, Commands, [this] { return RequestDeactivate(); });
		SceneViewportPanel = SceneViewport.get();
		WorkspaceSettings.ApplyTo(*SceneViewportPanel);
		Panels.emplace_back(std::move(SceneViewport));
		auto RenderingDiagnostics =
			std::make_unique<FRenderingDiagnosticsPanel>(*SceneViewportPanel);
		RenderingDiagnosticsPanel = RenderingDiagnostics.get();
		SceneViewportPanel->SetOpenRenderingDiagnostics([this] {
			if (RenderingDiagnosticsPanel)
				RenderingDiagnosticsPanel->SetOpen(true);
		});
		Panels.emplace_back(std::move(RenderingDiagnostics));
		Panels.emplace_back(std::make_unique<FWorldOutlinerPanel>(*Context, Commands, std::move(FocusActor)));
		FDetailsAssetActions AssetActions;
		AssetActions.RevealAsset = [this](const FTopLevelAssetPath& Path, std::string& Error) {
			if (ContentBrowserCallbacks.RevealAsset
				&& ContentBrowserCallbacks.RevealAsset(Path.ToString()))
				return true;
			Error = "The asset could not be revealed in the Content Browser.";
			return false;
		};
		AssetActions.OpenAsset = [this](const FPackagePath& Path, std::string& Error) {
			const FPackagePathResolveResult Resolution =
				ResolvePackagePathForOperation(Path);
			if (auto* Editors = GetAssetEditorSubsystem(); Editors && Resolution && Resolution.FinalPackageData
				&& Resolution.FinalPackageData->TopLevelAssets.size() == 1)
			{
				const auto& Asset = Resolution.FinalPackageData->TopLevelAssets.front();
				if (Editors->OpenAssets({.AssetEditors = Editors, .Assets = {{FSoftObjectPath(Asset.AssetPath), Asset.AssetClassName}}})) return true;
			}
			Error = "The loaded asset could not be opened.";
			return false;
		};
		auto Details = std::make_unique<FDetailsPanel>(*this, WorkspaceSettings, std::move(AssetActions),
			[this] { return RequestDeactivate(); });
		DetailsPanel = Details.get();
		Panels.emplace_back(std::move(Details));
	}

	auto FLevelEditorToolkit::BindMapEvents() -> void
	{
		if (auto* Editor = EditorOwner.Get())
		{
			MapChangedHandle = Editor->MapChanged.AddLambda([this](DWorld*, EMapChangeType Type) { HandleMapChanged(Type); });
			Editor->OnPrepareMapTeardown.BindLambda([this](std::string& Error) {
				if (MonaDetails && !MonaDetails->Settle(false))
				{
					Error = "Unable to finish the Mona Details edit.";
					return false;
				}
				return SceneViewportPanel->PrepareForLevelChange(Error);
			});
		}
	}

	auto FLevelEditorToolkit::HandleMapChanged(EMapChangeType Type) -> void
	{
		if (Type == EMapChangeType::TearDownWorld) ReleaseLevelView();
		else ActivateCurrentLevel();
	}

	auto FLevelEditorToolkit::ActivateCurrentLevel() -> void
	{
		auto* Editor = EditorOwner.Get();
		auto* World = Editor ? Editor->GetEditorWorld() : nullptr;
		auto* Level = World ? World->GetCurrentLevel() : nullptr;
		auto* Package = Level ? Level->GetPackage() : nullptr;
		if (Package && ActiveLevelPackage.Get() != Package) FAssetEditorSession::Activate(Package);
		Context->SynchronizeWorld(World);
		WorkspaceSettings.RestoreViewportState(Level, *SceneViewportPanel);
		ActiveLevelPackage = Package;
		SceneViewportPanel->RequestInitialPresentation();
		NotifyEditingObjectsChanged();
	}

	auto FLevelEditorToolkit::ReleaseLevelView() -> void
	{
		WorkspaceSettings.CaptureViewportState(*Context, *SceneViewportPanel);
		WorkspaceSettings.Save(SceneViewportPanel);
		Context->SynchronizeWorld(nullptr);
		SceneViewportPanel->RestoreCameraState(nullptr, nullptr);
	}

	auto FLevelEditorToolkit::PrepareLevelViewForClose() -> bool
	{
		std::string Error;
		if (!SceneViewportPanel || SceneViewportPanel->PrepareForLevelChange(Error)) return true;
		SetError(std::move(Error));
		return false;
	}

	auto FLevelEditorToolkit::CreateImportDialogs() -> void
	{
		const FImportDialogCallbacks ImportCallbacks{
			.ClearError = [this] { EditorError.clear(); },
			.ReportError =
				[this](std::string Message) { SetError(std::move(Message)); },
			.AssetCreated = [this](std::string AssetPath) {
				if (ContentBrowserCallbacks.RevealAsset)
					ContentBrowserCallbacks.RevealAsset(AssetPath);
			},
			.ImportedDirectory = [this](std::string DirectoryPath) {
				if (ContentBrowserCallbacks.RevealDirectory)
					ContentBrowserCallbacks.RevealDirectory(DirectoryPath);
			},
		};
		SceneImportDialog =
			MakeImportDialog<FSceneImportDialog>(ImportCallbacks);
	}

	auto FLevelEditorToolkit::RequestSceneImport(std::string_view Directory) -> void
	{
		if (SceneImportDialog) SceneImportDialog->Open(Directory);
	}

	auto FLevelEditorToolkit::DrawSceneImport(bool bAllowAssetMutation) -> void
	{
		if (SceneImportDialog) SceneImportDialog->Draw(*Context, bAllowAssetMutation);
	}

	auto FLevelEditorToolkit::GetToolkitId() const -> const FAssetEditorToolkitId&
	{
		return Workspace::Type;
	}

	auto FLevelEditorToolkit::PostInitAssetEditor() -> void
	{
		FBaseAssetToolkit::PostInitAssetEditor();
		Commands->WorkspaceCommands = GetHistoryCommands().Actions;
		const auto Map = [this](const char* Id, const char* Label, FMonaUIAction Action) {
			const auto Handle = Commands->Bindings.RegisterCommand("LevelEditor", Id, {}, Label);
			GetHistoryCommands().Actions->MapAction(Handle, std::move(Action));
		};
		Map("ShowViewport", "Scene Viewport", {[this] {
			if (OpenPanel) return OpenPanel("Viewport");
			SceneViewportPanel->SetOpen(true);
			FocusEditorView();
		}});
		Map("OpenProject", "Open Project...", {[this] { OpenProjectBrowser(); },
			[this] { return OpenProjectBrowser && !Context->EditorHost->IsPlaying(); }});
		Map("SaveLevelAs", "Save Level As...", {[this] { RequestSaveAs(); },
			[this] { return CanEditCurrentLevel() && !PendingLevelRequest; }});
		Map("CloseLevel", "Close Level", {[this] { RequestCloseLevel(); },
			[this] { return !Context->EditorHost->IsPlaying() && GetEditorLevel(); }});
		Map("EnableWorldPartition", "Enable World Partition", {[this] {
			if (!EnableWorldPartition()) SetError("Could not enable World Partition on the root map.");
		}, [this] {
			auto* World = GetCurrentLevelAsset();
			return World && !World->GetWorldPartition() && CanEditCurrentLevel() && !PendingLevelRequest;
		}});
#if defined(_WIN32)
		Map("MonaOutliner", "Mona World Outliner", {[this] { OpenMonaOutliner(); }});
		Map("MonaDetails", "Mona Details", {[this] { OpenMonaDetails(); }});
#endif
		SceneViewportPanel->GetPlayCommands().Bind(GetHistoryCommands().Actions, [this] {
			const auto* Gizmo = SceneViewportPanel->GetTransformGizmo();
			return !Gizmo || !Gizmo->IsDragging();
		});
		ActivateCurrentLevel();
	}

	auto FLevelEditorToolkit::FocusEditorView() -> void
	{
		RootWindow.RequestFocus();
	}

	auto FLevelEditorToolkit::ActivateViewportEditMode(std::string_view Id) -> bool
	{
		return SceneViewportPanel && SceneViewportPanel->ActivateEditMode(Id);
	}

	void FLevelEditorToolkit::EndModeTransform(const DEdMode& Mode, bool bDeactivating)
	{
		if (SceneViewportPanel) SceneViewportPanel->EndModeTransform(Mode, bDeactivating);
	}

	auto FLevelEditorToolkit::CancelViewportTransform() -> bool
	{
		return !SceneViewportPanel || SceneViewportPanel->CancelTransform();
	}

	auto FLevelEditorToolkit::RequestDeactivate() -> bool
	{
		return (!MonaDetails || MonaDetails->Settle(false))
			&& (!Context || !DetailsPanel || DetailsPanel->RequestDeactivate());
	}

	auto FLevelEditorToolkit::OnRequestClose(EAssetEditorCloseReason) -> bool
	{
		if (!PrepareForExit()) return false;
		bViewportPreparedForClose = PrepareLevelViewForClose();
		return bViewportPreparedForClose;
	}

	auto FLevelEditorToolkit::PrepareForExit() -> bool
	{
		return RequestDeactivate() && !PendingLevelRequest;
	}

	auto FLevelEditorToolkit::SaveForExit() -> bool
	{
		return PrepareForExit() && (GetUnsavedChanges().empty() || SaveCurrent());
	}

	auto FLevelEditorToolkit::GetEditorDisplayName() const -> std::string
	{
		if (!GetEditorLevel()) return "Level Editor";
		const auto* World = GetCurrentLevelAsset();
		return World ? World->GetName() : "Untitled";
	}

	auto FLevelEditorToolkit::GetOwnedEditingObjects() const -> std::optional<std::vector<DObject*>>
	{
		auto* World = GetCurrentLevelAsset();
		return World ? std::vector<DObject*>{World} : std::vector<DObject*>{};
	}

	auto FLevelEditorToolkit::GetUnsavedChanges() const -> std::vector<FAssetEditorUnsavedChange>
	{
		std::vector<FAssetEditorUnsavedChange> Changes;
		if (IsCurrentLevelDirty())
		{
			const auto* Asset = GetCurrentLevelAsset();
			Changes.push_back({GetEditorDisplayName(), Asset ? Asset->GetObjectPath() : std::string{}});
		}
		if (EditorOwner.IsValid())
			for (const auto& Child : EditorOwner.Get()->GetEditedSublevelPackages(true))
				Changes.push_back({Child.Get()->GetName(), Child.Get()->GetPackagePath()});
		return Changes;
	}

	auto FLevelEditorToolkit::RenameCurrentLevel(std::string_view NewName) -> std::string
	{
		EditorError.clear();
		if (!AssetMoveCoordinator || !CanEditCurrentLevel())
			return "Renaming the level requires an idle editor with no unfinished edit or recovery.";
		auto* World = GetCurrentLevelAsset();
		if (!World) return "Transient levels cannot be renamed as assets.";

		std::string Diagnostic;
		if (!AssetMoveCoordinator->RenameLevel(*World, NewName, Diagnostic))
			return Diagnostic.empty() ? "Failed to rename level." : std::move(Diagnostic);
		if (!Diagnostic.empty()) SetError(std::move(Diagnostic));
		return {};
	}

	auto FLevelEditorToolkit::ResetLayout() -> void
	{
		bResetLayoutRequested = true;
		for (const std::unique_ptr<ILevelEditorPanel>& Panel : Panels)
		{
			const ELevelEditorPanelRole Role = Panel.get() == RenderingDiagnosticsPanel
					? ELevelEditorPanelRole::Optional
					: ELevelEditorPanelRole::Persistent;
			const bool bDefaultOpen = IsLevelEditorPanelOpenByDefault(Role);
			Panel->SetOpen(bDefaultOpen);
		}
	}

	auto FLevelEditorToolkit::OnDrawToolkit(bool bActive) -> bool
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("LevelEditor.DrawToolkit");
		if (!IsEditorOpen() || !Context) return false;
		const ImGuiID DockSpaceId = TabLayout::MakeDockSpaceId(Workspace::Type, Workspace::LayoutVersion);
		const bool bLevelDirty = !GetUnsavedChanges().empty();
		const FEditorTabWindowState RootWindowState = RootWindow.Begin({
			.DisplayName = GetEditorDisplayName(),
			.RootKey = Workspace::RootKey,
			.bDirty = bLevelDirty,
			.bZeroPadding = true,
			.OpenLocation = GetOpenLocation(),
			.InternalDockSpace = FToolkitInternalDockSpace{
				.ToolkitId = Workspace::Type,
				.LayoutVersion = Workspace::LayoutVersion,
			},
		});
		if (!RootWindowState.bVisible)
		{
			RootWindow.End();
			DrawSaveDialogs();
			if (!IsEditorOpen() || !Context) return false;
			if (RootWindowState.bCloseRequested)
				RequestCloseWindow(EAssetEditorCloseReason::AssetEditorHostClosed);
			return RootWindowState.bActivated;
		}

		Context->SynchronizeActiveWorld();
		ImVec2 DockSpaceSize = ImGui::GetContentRegionAvail();
		const bool bNeedsDefaultLayout = ImGui::DockBuilderGetNode(DockSpaceId) == nullptr;
		const bool bCanBuildDefaultLayout = DockSpaceSize.x >= MonaImGui::ScaleUI(900.0f)
			&& DockSpaceSize.y >= MonaImGui::ScaleUI(500.0f);
		if ((bNeedsDefaultLayout || bResetLayoutRequested) && bCanBuildDefaultLayout)
		{
			// DockBuilder must finish before DockSpace submission so the new tree retains this frame's host window.
			BuildDefaultLayout(DockSpaceId, DockSpaceSize.x, DockSpaceSize.y);
			bResetLayoutRequested = false;
		}
		const ImVec2 ItemSpacing = ImGui::GetStyle().ItemSpacing;
		ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(ItemSpacing.x, 0.0f));
		TabLayout::SubmitDockSpace(Workspace::Type, Workspace::LayoutVersion, DockSpaceSize);
		ImGui::PopStyleVar();
		RootWindow.End();
		if (RootWindowState.bCloseRequested)
		{
			RequestCloseWindow(EAssetEditorCloseReason::AssetEditorHostClosed);
			if (!IsEditorOpen()) return false;
		}


		MonaImGui::ErrorDialog("Editor Error", EditorError);
		for (const std::unique_ptr<ILevelEditorPanel>& Panel : Panels)
		{
			if (bRetainedScene && Panel.get() == SceneViewportPanel) continue;
			if (!Panel->IsOpen())
			{
				Panel->TickWhenHidden();
				continue;
			}
			Panel->Draw(*Context);
		}
		if (!bRetainedScene && SceneViewportPanel) SceneViewportPanel->FinalizeViewportFrame(*Context);
		// Apply queued workspace and viewport focus before presenting a transition modal.
		DrawSaveDialogs();
		return RootWindowState.bFocused || RootWindowState.bActivated;
	}

	auto FLevelEditorToolkit::OnCanSaveAsset(const DObject& Object) const -> bool
	{
		return GetCurrentLevelAsset() == &Object && CanEditCurrentLevel();
	}

	auto FLevelEditorToolkit::OnSaveAsset(DObject& Object) -> bool
	{
		return OnCanSaveAsset(Object) && SaveCurrentLevel();
	}

	auto FLevelEditorToolkit::OnCanUndo() const -> bool
	{
		const bool bDragging = SceneViewportPanel && SceneViewportPanel->GetTransformGizmo() && SceneViewportPanel->GetTransformGizmo()->IsDragging();
		return Context->EditorHost && Context->EditorHost->GetCapabilities().bEditWorld && !bDragging && Context->EditorHost->GetTransactor()->CanUndo();
	}

	auto FLevelEditorToolkit::OnCanRedo() const -> bool
	{
		const bool bDragging = SceneViewportPanel && SceneViewportPanel->GetTransformGizmo() && SceneViewportPanel->GetTransformGizmo()->IsDragging();
		return Context->EditorHost && Context->EditorHost->GetCapabilities().bEditWorld && !bDragging && Context->EditorHost->GetTransactor()->CanRedo();
	}

	auto FLevelEditorToolkit::GetUndoDescription() const -> std::string
	{
		return CanUndo() ? Context->EditorHost->GetTransactor()->GetUndoContext().Description : std::string{};
	}

	auto FLevelEditorToolkit::GetRedoDescription() const -> std::string
	{
		return CanRedo() ? Context->EditorHost->GetTransactor()->GetRedoContext().Description : std::string{};
	}

	auto FLevelEditorToolkit::OnUndo() -> bool
	{
		return RequestDeactivate() && CanUndo() && Context->EditorHost->GetTransactor()->Undo();
	}

	auto FLevelEditorToolkit::OnRedo() -> bool
	{
		return RequestDeactivate() && CanRedo() && Context->EditorHost->GetTransactor()->Redo();
	}

	auto FLevelEditorToolkit::SetRootGameMode(DClass* GameMode) -> bool
	{
		auto* World = GetCurrentLevelAsset();
		if (!World || PendingLevelRequest || !CanEditCurrentLevel() || EditorOwner.Get()->IsPlaying()) return false;
		if (GameMode && !CanConstructObjectOfClass(GameMode, AGameMode::StaticClass())) return false;
		const FName Name = GameMode ? GameMode->GetQualifiedName() : FName{};
		if (World->DefaultGameMode == Name) return true;
		auto* History = EditorOwner.Get()->GetTransactor();
		if (!History) return false;
		FScopedTransaction Transaction(*History, "LevelEditor", "Set Root Map Game Mode");
		if (!Transaction.IsRecording()) return false;
		World->SetFlags(EObjectFlags::Transactional);
		if (!World->Modify(false)) return false;
		World->DefaultGameMode = Name;
		World->MarkPackageDirty();
		return true;
	}

	auto FLevelEditorToolkit::EnableWorldPartition() -> bool
	{
		auto* World = GetCurrentLevelAsset();
		if (!World || PendingLevelRequest || !CanEditCurrentLevel() || EditorOwner.Get()->IsPlaying()) return false;
		if (World->GetWorldPartition()) return true;
		auto* History = EditorOwner.Get()->GetTransactor();
		if (!History || !RequestDeactivate()) return false;
		FScopedTransaction Transaction(*History, "LevelEditor", "Enable World Partition");
		if (!Transaction.IsRecording()) return false;
		World->SetFlags(EObjectFlags::Transactional);
		if (!World->Modify(false)) return false;
		World->CreateWorldPartition();
		World->MarkPackageDirty();
		Context->GetMutableSelectionSet().ClearSelection();
		return true;
	}

	auto FLevelEditorToolkit::CommandItem(const char* Id) const -> void
	{
		auto& List = *GetHistoryCommands().Actions;
		if (const auto Command = List.FindCommand("LevelEditor", Id))
			MonaImGui::CommandMenuItem(Command->GetLabel().c_str(), List, Command);
	}

	auto FLevelEditorToolkit::DrawFileMenu() -> void
	{
		const bool bPlaying = Context->EditorHost && Context->EditorHost->IsPlaying();
		if (bPlaying) ImGui::BeginDisabled();
		CommandItem("OpenProject");
		auto* Editor = EditorOwner.Get();
		auto* World = Editor ? Editor->GetEditorWorld() : nullptr;
		if (World && !World->GetStreamingLevels().empty() && ImGui::BeginMenu("Edit Level", CanEditCurrentLevel() && !PendingLevelRequest))
		{
			auto Select = [&](DLevelStreaming* Placement) {
				std::string Error;
				if (!RequestDeactivate()) return;
				if (Editor->MakeLevelCurrent(Placement, Error)) ActivateCurrentLevel();
				else SetError(std::move(Error));
			};
			if (ImGui::MenuItem("Persistent Level", nullptr, World->GetCurrentLevel() == World->GetPersistentLevel())) Select(nullptr);
			for (const auto& Entry : World->GetStreamingLevels())
			{
				if (!Entry || Cast<DWorldPartitionCell>(Entry.Get())) continue;
				const auto Label = std::format("{} ({})", Entry->GetName(), Entry->GetWorldAsset().ToSoftObjectPath().ToString());
				if (ImGui::MenuItem(Label.c_str(), nullptr, Entry->GetLoadedLevel() == World->GetCurrentLevel())) Select(Entry.Get());
			}
			ImGui::EndMenu();
		}
		if (World && !World->GetWorldPartition()) CommandItem("EnableWorldPartition");
		if (GetCurrentLevelAsset() && ImGui::BeginMenu("Root Map Game Mode", CanEditCurrentLevel() && !PendingLevelRequest))
		{
			auto Select = [&](DClass* Mode) {
				if (!SetRootGameMode(Mode)) SetError("Could not change the root map's Game Mode.");
			};
			if (ImGui::MenuItem("Inherit Project Default", nullptr, World->DefaultGameMode.IsNone())) Select(nullptr);
			ImGui::Separator();
			bool bFound = World->DefaultGameMode.IsNone();
			for (DClass* Mode : GetDerivedClasses(AGameMode::StaticClass(), true))
			{
				if (!CanConstructObjectOfClass(Mode, AGameMode::StaticClass())) continue;
				const FName Name = Mode->GetQualifiedName();
				const bool bSelected = World->DefaultGameMode == Name;
				bFound |= bSelected;
				if (ImGui::MenuItem(Name.ToString().c_str(), nullptr, bSelected)) Select(Mode);
			}
			if (!bFound) ImGui::TextDisabled("Unavailable: %s", World->DefaultGameMode.ToString().c_str());
			ImGui::EndMenu();
		}
		CommandItem("SaveLevelAs");
		CommandItem("CloseLevel");
		if (bPlaying) ImGui::EndDisabled();
	}

	auto FLevelEditorToolkit::PanelActivation() -> std::function<bool()>
	{
		return [Weak = weak_from_this()] {
			auto Toolkit = Weak.lock();
			auto* Owner = Toolkit ? Toolkit->GetAssetEditorSubsystem() : nullptr;
			return Owner && Owner->ActivateAssetToolkit(*Toolkit);
		};
	}

	auto FLevelEditorToolkit::OpenMonaOutliner() -> void
	{
		if (OpenPanel) return OpenPanel("Outliner");
		if (!Context || !RequestDeactivate()) return;
		EnsureOutliner().Open(PanelActivation());
	}

	auto FLevelEditorToolkit::EnsureOutliner() -> FMonaWorldOutliner&
	{
		if (!MonaOutliner)
			MonaOutliner = std::make_shared<FMonaWorldOutliner>(*Context, [this] { return RequestDeactivate(); }, Commands);
		return *MonaOutliner;
	}

	auto FLevelEditorToolkit::DrawWindowMenu() -> void
	{
		if (ImGui::BeginMenu("Panels###Durin.LevelEditor.Windows"))
		{
			for (const std::unique_ptr<ILevelEditorPanel>& Panel : Panels)
			{
				if (OpenPanel && Panel.get() == SceneViewportPanel)
				{
					CommandItem("ShowViewport");
					continue;
				}
				bool bPanelOpen = Panel->IsOpen();
				if (ImGui::MenuItem(Panel->GetWindowName(), nullptr, &bPanelOpen))
				{
					if (!bPanelOpen && Panel.get() == DetailsPanel && !RequestDeactivate())
						continue;
					Panel->SetOpen(bPanelOpen);
				}
			}
#if defined(_WIN32)
			CommandItem("MonaOutliner");
			CommandItem("MonaDetails");
#endif
			ImGui::EndMenu();
		}
	}

	auto FLevelEditorToolkit::OpenMonaDetails() -> void
	{
		if (OpenPanel) return OpenPanel("Details");
		if (!Context || !Context->EditorHost || !RequestDeactivate()) return;
		if (auto* History = Context->EditorHost->GetTransactor()) EnsureDetails().Open(*History, PanelActivation());
	}

	auto FLevelEditorToolkit::EnsureDetails() -> FMonaDetails&
	{
		if (!MonaDetails)
		{
			MonaDetails = std::make_shared<FMonaDetails>(*this, PropertyEditor::BuildVisibleDetailRows,
				[this] { return !DetailsPanel || DetailsPanel->RequestDeactivate(); },
				GetHistoryCommands(), PropertyEditor::FReferenceActions{
					.SelectedAssets = ContentBrowserCallbacks.GetSelectedAssets,
					.RevealAsset = ContentBrowserCallbacks.RevealAsset,
					.FocusActor = [this](AActor* Actor) { SceneViewportPanel->FocusActor(Actor); } });
		}
		return *MonaDetails;
	}

	auto FLevelEditorToolkit::PanelContent(const Dock::FKey& Key) -> std::shared_ptr<MWidget>
	{
		if (bReleased || !Context || Key.Scope != Workspace::RootKey || !Key.Instance.empty()) return {};
		if (Key.Panel == "Viewport") return SceneViewportPanel->RetainedContent();
		if (Key.Panel == "Outliner") return EnsureOutliner().Content();
		if (Key.Panel == "Details" && Context->EditorHost)
			if (auto* History = Context->EditorHost->GetTransactor()) return EnsureDetails().Content(*History);
		return {};
	}

	auto FLevelEditorToolkit::FocusPanel(std::string_view Panel) -> void
	{
		if (Panel == "Viewport") SceneViewportPanel->FocusRetained();
		if (Panel == "Outliner" && MonaOutliner)
			if (auto Tree = MonaOutliner->GetTree()) Tree->RequestFocus();
		if (Panel == "Details" && MonaDetails) MonaDetails->Focus();
	}

	auto FLevelEditorToolkit::PrepareHostChange() -> bool
	{
		if (!Context || bReleased || PendingLevelRequest || !SceneViewportPanel) return false;
		const auto* Gizmo = SceneViewportPanel->GetTransformGizmo();
		if (Gizmo && Gizmo->IsDragging()) return false;
		return RequestDeactivate() && !PendingLevelRequest && !bReleased;
	}

	auto FLevelEditorToolkit::PresentRetained(bool Enabled) -> void
	{
		if (!SceneViewportPanel || bReleased || std::exchange(bRetainedScene, Enabled) == Enabled) return;
		SceneViewportPanel->ChangeHost(Enabled);
		if (!Enabled) FocusEditorView();
	}

	auto FLevelEditorToolkit::QueryHostPresentation() const -> EScenePresentationState
	{
		if (bReleased || !Context || !SceneViewportPanel) return EScenePresentationState::Failed;
		return SceneViewportPanel->QueryHostPresentation(Context->EditorHost->GetSceneGeneration());
	}

	auto FLevelEditorToolkit::UpdatePanels() -> void
	{
		if (bReleased || !Context) return;
		if (std::exchange(bOpenMonaOutliner, false)) OpenMonaOutliner();
		if (!OpenPanel && !MonaDetails && !MonaOutliner) return;
		const double Start = Mona::Review::Now();
		Context->SynchronizeActiveWorld();
		if (bRetainedScene)
		{
			const auto* Editor = Context->EditorHost;
			const bool Playing = Editor && Editor->IsPlaying() && !Editor->IsPlayingInNewWindow();
			if (std::exchange(bEmbeddedPlay, Playing) != Playing) OpenPanel("Viewport");
			SceneViewportPanel->UpdateRetained(*Context);
		}
		if (MonaOutliner) MonaOutliner->Refresh();
		const double DetailsStart = Mona::Review::Now();
		if (MonaDetails) MonaDetails->Refresh();
		if (Mona::Review::CaptureSurfaces)
		{
			const double End = Mona::Review::Now();
			Mona::Review::AddPanelTime(End - Start, MonaDetails ? End - DetailsStart : 0.);
		}
	}

	auto FLevelEditorToolkit::SetError(std::string Message) -> void
	{
		EditorError = std::move(Message);
		DURIN_ERROR("Level editor: {}", EditorError);
	}

	auto FLevelEditorToolkit::BuildDefaultLayout(uint32 DockSpaceId, float DockSpaceWidth, float DockSpaceHeight) -> void
	{
		ImGui::DockBuilderRemoveNode(DockSpaceId);
		ImGui::DockBuilderAddNode(DockSpaceId, ImGuiDockNodeFlags_DockSpace);
		ImGui::DockBuilderSetNodeSize(DockSpaceId, ImVec2(DockSpaceWidth, DockSpaceHeight));
		if (ImGuiDockNode* DockSpaceNode = ImGui::DockBuilderGetNode(DockSpaceId))
			DockSpaceNode->WindowClass = TabLayout::MakeWindowClass(Workspace::Type);

		ImGuiID MainDockId = DockSpaceId;
		ImGuiID DetailsDockId = ImGui::DockBuilderSplitNode(
			MainDockId, ImGuiDir_Right, static_cast<float>(LevelEditor::RightColumnShare), nullptr, &MainDockId);
		const ImGuiID WorldOutlinerDockId = ImGui::DockBuilderSplitNode(
			DetailsDockId, ImGuiDir_Up, static_cast<float>(LevelEditor::OutlinerShare), nullptr, &DetailsDockId);

		const std::string WorldOutlinerName = TabLayout::MakePanelWindowName("World Outliner", Workspace::Type, "WorldOutliner");
		const std::string DetailsName = TabLayout::MakePanelWindowName("Details", Workspace::Type, "Details");
		const std::string SceneViewportName = TabLayout::MakePanelWindowName("Scene Viewport", Workspace::Type, "SceneViewport");
		ImGui::DockBuilderDockWindow(WorldOutlinerName.c_str(), WorldOutlinerDockId);
		ImGui::DockBuilderDockWindow(DetailsName.c_str(), DetailsDockId);
		ImGui::DockBuilderDockWindow(SceneViewportName.c_str(), MainDockId);
		ImGui::DockBuilderFinish(DockSpaceId);
	}
} // namespace Durin::LevelEditor
