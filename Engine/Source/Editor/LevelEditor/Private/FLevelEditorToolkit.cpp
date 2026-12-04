#include "Asset/RegistryOperations.h"
#include "Misc/UnifiedError.h"
#include "Asset/LoadErrors.h"
#include "ThirdParty/ImGui/imgui_internal.h"
#include "FLevelEditorToolkit.h"
#include "KeepSimulationChanges.h"
#include "LevelEditorSubsystem.h"

#include "Asset/Asset.h"
#include "Asset/AssetPicker.h"
#include "Editor/EditorEngine.h"
#include "Notifications/Notification.h"
#include "Transactions/Transaction.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "Framework/TabLayout.h"
#include "Settings/LevelEditorWorkspaceSettings.h"
#include "Assets/EditorAssetMoveCoordinator.h"
#include "Engine/Engine.h"
#include "Engine/Actor.h"
#include "Engine/Level.h"
#include "Engine/World.h"
#include "Lifecycle/ActiveLevelState.h"
#include "Toolkits/AssetEditorSession.h"
#include "Workspace/LevelEditorContext.h"
#include "Workspace/LevelEditorWorkspace.h"
#include "Workspace/LevelEditorPresentationPolicy.h"
#include "Project/Project.h"
#include "Math/Operations.h"
#include "MonaImGui.h"
#include "Widgets/MonaImGuiWidgets.h"
#include "Icons/FontAwesomeIcons.h"
#include "Panels/DetailsPanel.h"
#include "Panels/LevelEditorPanel.h"
#include "Panels/SceneViewportPanel.h"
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
		FBaseAssetToolkit::OnClose();
		ViewportSettingsPage = {};
		ProjectSettingsPage = {};
		if (auto* Editor = EditorOwner.Get(); Editor && MapChangedHandle.IsValid())
		{
			Editor->OnPrepareMapTeardown.Unbind();
			Editor->MapChanged.Remove(MapChangedHandle);
		}
		if (Context && SceneViewportPanel && ActiveLevelState)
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
		if (Context) Context->Viewport = nullptr;
		Panels.clear();
		SceneViewportPanel = nullptr; RenderingDiagnosticsPanel = nullptr; DetailsPanel = nullptr;
		ActiveLevelPackage.Reset();
		ActiveLevelState.reset();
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
		PruneAndSaveWorkspaceSettings();
		CreatePanels();
		AssetMoveCoordinator = std::make_unique<FEditorAssetMoveCoordinator>(*Context, WorkspaceSettings, *SceneViewportPanel);
		BindMapEvents();
		CreateImportDialogs();
		ActiveLevelState->SynchronizeActiveWorld();
		SceneViewportPanel->GetEditModeManager().Synchronize(*this);
		ViewportSettingsPage = FEditorSettingsPageRegistration({
			.Id = "editor.viewport.host." + std::to_string(FObjectKeyHash{}(FObjectKey(EditorOwner.Get()))), .Label = "Viewport and Controls",
			.Keywords = "camera movement speed occlusion culling grid statistics snap translation rotation scale gizmo",
			.Description = "Level viewport navigation, rendering, overlays and transform snapping. Changes take effect immediately and are saved to the workspace.",
			.Draw = [this](std::string& Error) { DrawViewportPreferences(Error); },
			.Reset = [this] { return ResetViewportPreferences(); },
		});
		ProjectSettingsPage = FEditorSettingsPageRegistration({
			.Id = "project.general.host." + std::to_string(FObjectKeyHash{}(FObjectKey(EditorOwner.Get()))), .Label = "General and Startup",
			.Keywords = "project name file default level startup",
			.Description = "Settings shared by the current project. Apply saves the default startup level.",
			.bProject = true,
			.Draw = [this](std::string& Error) { DrawProjectSettings(Error); },
			.OnOpen = [this] { (void)LoadProjectSettings(); PendingStartupLevel = StartupLevel; },
		});
	}

	auto FLevelEditorToolkit::InitializeContext() -> void
	{
		Context = std::make_unique<FLevelEditorContext>();
		Context->EditorHost = EditorOwner.Get();
		Context->ReportError = [this](std::string Message) { SetError(std::move(Message)); };
		ActiveLevelState = std::make_unique<FActiveLevelState>(*Context);
	}

	auto FLevelEditorToolkit::PruneAndSaveWorkspaceSettings() -> void
	{
		WorkspaceSettings.PruneInvalidViewportStates();
		WorkspaceSettings.Save(nullptr);
	}

	auto FLevelEditorToolkit::CreatePanels() -> void
	{
		FViewportPlayControls PlayControls;
		PlayControls.StartPlay = [this](EPlayStartLocation Start, EPlayDestination Destination) { StartPlay(Start, Destination); };
		PlayControls.ApplyPlayChanges = [this](bool bSelectedOnly) { ApplyPlayChanges(bSelectedOnly); };
		auto SceneViewport = std::make_unique<FSceneViewportPanel>(*this, *Context->EditorHost, std::move(PlayControls));
		SceneViewportPanel = SceneViewport.get();
		Context->Viewport = &SceneViewportPanel->GetViewportActions();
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
		Panels.emplace_back(std::make_unique<FWorldOutlinerPanel>(*Context, [this](std::string_view NewName) {
			return RenameCurrentLevel(NewName);
		}));
		FDetailsAssetActions AssetActions;
		AssetActions.RevealAsset = [this](const FPackagePath& Path, std::string& Error) {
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
		auto Details = std::make_unique<FDetailsPanel>(*this, WorkspaceSettings, std::move(AssetActions));
		DetailsPanel = Details.get();
		Panels.emplace_back(std::move(Details));
	}

	auto FLevelEditorToolkit::BindMapEvents() -> void
	{
		if (auto* Editor = EditorOwner.Get())
		{
			MapChangedHandle = Editor->MapChanged.AddLambda([this](DWorld*, EMapChangeType Type) { HandleMapChanged(Type); });
			Editor->OnPrepareMapTeardown.BindLambda([this](std::string& Error) {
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
		ActiveLevelState->Synchronize(World);
		WorkspaceSettings.RestoreViewportState(Level, *SceneViewportPanel);
		ActiveLevelPackage = Package;
		SceneViewportPanel->RequestInitialPresentation();
		NotifyEditingObjectsChanged();
	}

	auto FLevelEditorToolkit::ReleaseLevelView() -> void
	{
		WorkspaceSettings.CaptureViewportState(*Context, *SceneViewportPanel);
		WorkspaceSettings.Save(SceneViewportPanel);
		ActiveLevelState->Synchronize(nullptr);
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

	auto FLevelEditorToolkit::RequestContentBrowserImport(
		std::string_view Directory,
		EImportDialogType Type) -> void
	{
		switch (Type)
		{
		case EImportDialogType::Scene:
			if (SceneImportDialog) SceneImportDialog->Open(Directory);
			break;
		}
	}

	auto FLevelEditorToolkit::DrawContentBrowserImport(
		EImportDialogType Type, bool bAllowAssetMutation) -> void
	{
		switch (Type)
		{
		case EImportDialogType::Scene:
			if (SceneImportDialog)
				SceneImportDialog->Draw(bAllowAssetMutation);
			break;
		}
	}

	auto FLevelEditorToolkit::LoadProjectSettings() -> bool
	{
		StartupLevel.Reset();
		const FProjectInfo* Project = GetCurrentProject();
		if (!Project) return false;
		FSoftObjectPath Path;
		std::string Error;
		if (!EditorStartup::ResolveStartupLevel(*Project, Path, Error))
		{
			SetError(std::move(Error));
			return false;
		}
		if (Path.IsValid()) StartupLevel = std::move(Path);
		return true;
	}

	auto FLevelEditorToolkit::SaveProjectSettings() -> bool
	{
		const FProjectInfo* Project = GetCurrentProject();
		if (!Project)
		{
			SetError("No project is open.");
			return false;
		}
		std::string Error;
		if (!EditorStartup::SaveStartupLevel(*Project, PendingStartupLevel.ToSoftObjectPath(), Error))
		{
			SetError(std::move(Error));
			return false;
		}
		StartupLevel = PendingStartupLevel;
		return true;
	}

	auto FLevelEditorToolkit::GetToolkitId() const -> const FAssetEditorToolkitId&
	{
		return Workspace::Type;
	}

	auto FLevelEditorToolkit::PostInitAssetEditor() -> void
	{
		FBaseAssetToolkit::PostInitAssetEditor();
		ActivateCurrentLevel();
	}

	auto FLevelEditorToolkit::FocusEditorView() -> void
	{
		RootWindow.RequestFocus();
	}

	auto FLevelEditorToolkit::ActivateViewportEditMode(std::string_view Id) -> bool
	{
		return SceneViewportPanel && SceneViewportPanel->GetViewportActions().ActivateEditMode(Id);
	}

	void FLevelEditorToolkit::EndModeTransform(const DEdMode& Mode, bool bDeactivating)
	{
		if (SceneViewportPanel) SceneViewportPanel->GetViewportActions().EndModeTransform(Mode, bDeactivating);
	}

	auto FLevelEditorToolkit::CancelViewportTransform() -> bool
	{
		return !SceneViewportPanel || SceneViewportPanel->GetViewportActions().CancelTransform();
	}

	auto FLevelEditorToolkit::RequestDeactivate() -> bool
	{
		return !Context || !DetailsPanel || DetailsPanel->RequestDeactivate();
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
		if (!IsCurrentLevelDirty()) return {};
		const auto* Asset = GetCurrentLevelAsset();
		return {{GetEditorDisplayName(), Asset ? Asset->GetObjectPath() : std::string{}}};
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
		if (!Context) return false;
		DrawLevelDialogs();
		if (!IsEditorOpen() || !Context) return false;
		bWasActive = bActive;
		const ImGuiID DockSpaceId = TabLayout::MakeDockSpaceId(Workspace::Type, Workspace::LayoutVersion);
		const bool bLevelDirty = IsCurrentLevelDirty();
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
			if (RootWindowState.bCloseRequested)
				RequestCloseWindow(EAssetEditorCloseReason::AssetEditorHostClosed);
			return RootWindowState.bActivated;
		}

		const bool bPlaying = Context->EditorHost && Context->EditorHost->IsPlaying();
		ActiveLevelState->SynchronizeActiveWorld();
		const ImGuiIO& IO = ImGui::GetIO();
		if (bActive || RootWindowState.bFocused)
		{
			if (!IO.WantTextInput && ImGui::IsKeyPressed(ImGuiKey_F5, false) && Context->EditorHost && Context->EditorHost->GetCapabilities().bRunTools)
			{
				if (Context->EditorHost->IsPlaying()) Context->EditorHost->StopPlaySession();
				else
				{
					StartPlay(EPlayStartLocation::LevelStart, IO.KeyCtrl ? EPlayDestination::NewWindow : EPlayDestination::EmbeddedViewport);
				}
			}
			if (!IO.WantTextInput && ImGui::IsKeyPressed(ImGuiKey_F6, false) && Context->EditorHost && Context->EditorHost->IsPlaying()) Context->EditorHost->SetPlaySessionPaused(!Context->EditorHost->IsPlaySessionPaused());
			if (!IO.WantTextInput && ImGui::IsKeyPressed(ImGuiKey_F7, false) && Context->EditorHost) Context->EditorHost->StepPlaySession();
		}
		if (Context->EditorHost && bPlaying != Context->EditorHost->IsPlaying())
		{
			ActiveLevelState->SynchronizeActiveWorld();
		}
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
			if (!Panel->IsOpen())
			{
				Panel->TickWhenHidden();
				continue;
			}
			Panel->Draw(*Context);
		}
		if (SceneViewportPanel) SceneViewportPanel->FinalizeViewportFrame(*Context);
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
		return CanUndo() && Context->EditorHost->GetTransactor()->Undo();
	}

	auto FLevelEditorToolkit::OnRedo() -> bool
	{
		return CanRedo() && Context->EditorHost->GetTransactor()->Redo();
	}

	auto FLevelEditorToolkit::DrawFileMenu() -> void
	{
		const bool bPlaying = Context->EditorHost && Context->EditorHost->IsPlaying();
		if (bPlaying) ImGui::BeginDisabled();
		if (ImGui::MenuItem("Open Project...") && OpenProjectBrowser)
			OpenProjectBrowser();
		if (ImGui::MenuItem("Save Level As...", nullptr, false, CanEditCurrentLevel() && !PendingLevelRequest))
			RequestSaveAs();
		if (ImGui::MenuItem("Close Level", nullptr, false, GetEditorLevel() != nullptr))
			RequestCloseLevel();
		if (bPlaying) ImGui::EndDisabled();
	}

	auto FLevelEditorToolkit::DrawEditMenu() -> void
	{
		const bool bPlaying = Context->EditorHost && Context->EditorHost->IsPlaying();
		if (bPlaying) ImGui::BeginDisabled();
		if (ImGui::MenuItem("Project Settings..."))
		{
			PendingStartupLevel = StartupLevel;
			FEditorSettingsRegistry::Get().RequestOpen("project.general.host." + std::to_string(FObjectKeyHash{}(FObjectKey(EditorOwner.Get()))));
		}
		if (bPlaying) ImGui::EndDisabled();
	}

	auto FLevelEditorToolkit::DrawWindowMenu() -> void
	{
		if (ImGui::BeginMenu("Panels###Durin.LevelEditor.Windows"))
		{
			for (const std::unique_ptr<ILevelEditorPanel>& Panel : Panels)
			{
				bool bPanelOpen = Panel->IsOpen();
				if (ImGui::MenuItem(Panel->GetWindowName(), nullptr, &bPanelOpen))
				{
					if (!bPanelOpen && Panel.get() == DetailsPanel && !RequestDeactivate())
						continue;
					Panel->SetOpen(bPanelOpen);
				}
			}
			ImGui::EndMenu();
		}
	}

	auto FLevelEditorToolkit::DrawProjectSettings(std::string& OutError) -> void
	{
		const bool bPlaying = Context->EditorHost && Context->EditorHost->IsPlaying();
		if (bPlaying) ImGui::TextDisabled("Stop Play before changing project settings.");
		ImGui::BeginDisabled(bPlaying);
		const FProjectInfo* Project = GetCurrentProject();
		ImGui::Text("Configure the current project and editor defaults.");
		ImGui::Spacing();
		ImGui::SeparatorText("Project");
		if (Project)
		{
			if (ImGui::BeginTable("ProjectInfo", 2, ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_NoSavedSettings))
			{
				ImGui::TableSetupColumn("Label", ImGuiTableColumnFlags_WidthFixed, MonaImGui::ScaleUI(110.0f));
				ImGui::TableNextRow();
				ImGui::TableSetColumnIndex(0);
				ImGui::TextDisabled("Name");
				ImGui::TableSetColumnIndex(1);
				ImGui::TextWrapped("%s", Project->Name.c_str());
				ImGui::TableNextRow();
				ImGui::TableSetColumnIndex(0);
				ImGui::TextDisabled("Project file");
				ImGui::TableSetColumnIndex(1);
				ImGui::TextWrapped("%s", Project->ProjectFile.c_str());
				ImGui::EndTable();
			}
			ImGui::Spacing();
			ImGui::SeparatorText("Editor");
			ImGui::AlignTextToFramePadding();
			ImGui::TextDisabled("Editor startup map");
			ImGui::SameLine(MonaImGui::ScaleUI(130.0f));
			ImGui::SetNextItemWidth(-1.0f);
			static std::array<char, 128> LevelSearchText{};
			const FAssetPickerResult PickerResult = AssetPicker::Draw({
				.ComboId = "##StartupLevel",
				.SearchId = "##StartupLevelSearch",
				.SearchHint = "Search levels...",
				.RequiredClass = DWorld::StaticClass(),
				.ClassPolicy = EAssetClassPolicy::Exact,
				.AssignmentMode = EAssetAssignmentMode::AssetPath,
				.CurrentSelectionPath =
					PendingStartupLevel.ToSoftObjectPath().ToString(),
				.SearchText = LevelSearchText,
				.bAllowNone = true,
				.NoneLabel = "None",
				.AssignPathSelection = [this](
					std::string_view SelectionPath, std::string& OutError) {
					if (SelectionPath.empty())
					{
						PendingStartupLevel.Reset();
						return true;
					}
					FTopLevelAssetPath AssetPath;
					if (const auto PathValidation = FTopLevelAssetPath::TryCreateWithDiagnostic(
							SelectionPath, AssetPath); !PathValidation)
					{
						OutError = ToString(PathValidation.error());
						return false;
					}
					FSoftObjectPath LevelPath;
					const auto Resolution =
						ResolveLevelPackage(
							AssetPath.GetPackagePath(), LevelPath);
					if (!Resolution)
					{
						OutError = Resolution.error().ToString();
						return false;
					}
					if (LevelPath.GetAssetPath() != AssetPath)
					{
						OutError = "Select the top-level World asset for this map package.";
						return false;
					}
					PendingStartupLevel = std::move(LevelPath);
					return true;
				},
				.PathPrefixFilter = Project->MountRoot,
			});
			if (!PickerResult.Error.empty()) OutError = PickerResult.Error;
		}
		else
		{
			ImGui::TextDisabled("No project is currently open.");
		}
		ImGui::Separator();
		const float ButtonWidth = MonaImGui::ScaleUI(86.0f);
		const float ButtonGap = ImGui::GetStyle().ItemSpacing.x;
		ImGui::SetCursorPosX(ImGui::GetWindowContentRegionMax().x - ButtonWidth * 2.0f - ButtonGap);
		if (ImGui::Button("Revert", ImVec2(ButtonWidth, 0.0f))) { PendingStartupLevel = StartupLevel; OutError.clear(); }
		ImGui::SameLine();
		const bool bCanApply = Project && PendingStartupLevel != StartupLevel;
		if (!bCanApply) ImGui::BeginDisabled();
		if (ImGui::Button("Apply", ImVec2(ButtonWidth, 0.0f)))
		{
			if (!SaveProjectSettings()) OutError = EditorError;
			else OutError.clear();
		}
		if (!bCanApply) ImGui::EndDisabled();
		ImGui::EndDisabled();
	}

	auto FLevelEditorToolkit::SetError(std::string Message) -> void
	{
		EditorError = std::move(Message);
		DURIN_ERROR("Level editor: {}", EditorError);
	}

	auto FLevelEditorToolkit::StartPlay(EPlayStartLocation StartLocation, EPlayDestination Destination) -> void
	{
		if (!Context || !Context->EditorHost || !Context->GetLevel() || !Context->EditorHost->GetCapabilities().bEditWorld) return;
		if (!RequestDeactivate()) return;
		if (SceneViewportPanel) SceneViewportPanel->SetPreferredPlayMode(StartLocation, Destination);
		FPlayRequest Request;
		Request.SourceLevel = Context->GetLevel();
		Request.StartLocation = StartLocation;
		Request.Destination = Destination;
		Request.bSimulatePhysics = SceneViewportPanel->ShouldSimulatePhysics();
		if (StartLocation == EPlayStartLocation::EditorCamera && SceneViewportPanel)
		{
			FLevelViewportCameraState CameraState;
			if (!SceneViewportPanel->CaptureCameraState(Context->GetLevel(), CameraState))
			{
				SetError("The editor camera is unavailable.");
				return;
			}
			Request.CameraLocation = CameraState.Location;
			const FReal Pitch = Math::DegreesToRadians(CameraState.Pitch);
			const FReal Yaw = Math::DegreesToRadians(CameraState.Yaw);
			const FVector3 Forward(std::cos(Pitch) * std::cos(Yaw), std::cos(Pitch) * std::sin(Yaw), std::sin(Pitch));
			Request.CameraTarget = Request.CameraLocation + Forward;
		}
		std::string Error;
		if (!Context->EditorHost->StartPlaySession(Request, &Error)) SetError(std::move(Error));
	}

	auto FLevelEditorToolkit::ApplyPlayChanges(bool bSelectedOnly) -> void
	{
		if (!Context || !Context->EditorHost) return;
		std::vector<AActor*> Actors;
		if (bSelectedOnly)
		{
			for (const auto& Actor : Context->GetSelectedActors()) if (Actor) Actors.push_back(Actor.Get());
			if (Actors.empty()) return;
		}
		const auto Result = KeepSimulationChanges(*Context->EditorHost,
			bSelectedOnly ? EKeepSimulationScope::SelectedActors : EKeepSimulationScope::AllActors, Actors);
		if (!Result) SetError(Result.error());
		else DURIN_INFO("Applied runtime changes from {} actor(s) to the editor level.", *Result);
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
			MainDockId, ImGuiDir_Right, 0.24f, nullptr, &MainDockId);
		const ImGuiID WorldOutlinerDockId = ImGui::DockBuilderSplitNode(
			DetailsDockId, ImGuiDir_Up, 0.35f, nullptr, &DetailsDockId);

		const std::string WorldOutlinerName = TabLayout::MakePanelWindowName("World Outliner", Workspace::Type, "WorldOutliner");
		const std::string DetailsName = TabLayout::MakePanelWindowName("Details", Workspace::Type, "Details");
		const std::string SceneViewportName = TabLayout::MakePanelWindowName("Scene Viewport", Workspace::Type, "SceneViewport");
		ImGui::DockBuilderDockWindow(WorldOutlinerName.c_str(), WorldOutlinerDockId);
		ImGui::DockBuilderDockWindow(DetailsName.c_str(), DetailsDockId);
		ImGui::DockBuilderDockWindow(SceneViewportName.c_str(), MainDockId);
		ImGui::DockBuilderFinish(DockSpaceId);
	}
} // namespace Durin::LevelEditor
