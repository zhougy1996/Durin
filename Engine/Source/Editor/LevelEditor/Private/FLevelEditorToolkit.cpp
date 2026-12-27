#include "Framework/WorkspaceDialogForm.h"
#include "Widgets/MControls.h"
#include "KeepSimulationChanges.h"
#include "FLevelEditorToolkit.h"
#include "Workspace/LevelEditorCommands.h"

#include "DObject/Package.h"
#include "Editor/EditorEngine.h"
#include "Notifications/Notification.h"
#include "Transactions/Transaction.h"
#include "Subsystems/AssetEditorSubsystem.h"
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
#include "Panels/MonaDetails.h"
#include "Widgets/EditorRenameDialog.h"
#include "Widgets/MTreeView.h"
#include "Panels/MonaWorldOutliner.h"
#include "Rendering/MonaReview.h"
#include "PropertyEditor/RetainedPropertyLayout.h"
#include "Panels/SceneViewportPanel.h"
#include "Client/SceneViewport.h"
#include "Panels/RenderingDiagnosticsPanel.h"

namespace Durin::LevelEditor
{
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
		ChoiceDialog.reset();
		if (MonaOutliner) MonaOutliner->Close();
		MonaOutliner.reset();
		if (MonaDetails) MonaDetails->Close();
		MonaDetails.reset();
		ViewportSettingsPage = {};
		if (auto* Editor = EditorOwner.Get(); Editor && MapChangedHandle.IsValid())
		{
			CancelLevelOpen();
			OnAssetPackagesChanged().Remove(PackageChangedHandle);
			Editor->GetTransactor()->OnTransactionStateChanged().Remove(TransactionChangedHandle);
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
		RenderingDiagnosticsPanel.reset();
		SceneViewportPanel.reset();
		Commands.reset();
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
		PruneAndSaveWorkspaceSettings();
		CreatePanels();
		AssetMoveCoordinator = std::make_unique<FEditorAssetMoveCoordinator>(*Context, WorkspaceSettings, *SceneViewportPanel);
		BindMapEvents();
		Context->SynchronizeActiveWorld();
		SceneViewportPanel->GetEditModeManager().Synchronize(*this);
		ViewportSettingsPage = FEditorSettingsPageRegistration({
			.Id = "editor.viewport.host." + std::to_string(FObjectKeyHash{}(FObjectKey(EditorOwner.Get()))), .Label = "Viewport and Controls",
			.Keywords = "camera movement speed occlusion culling grid statistics snap translation rotation scale gizmo",
			.Description = "Saved in the Level workspace.",
			.Describe = [this](ISettingsForm& Form) { DescribeViewportPreferences(Form); },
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
		SceneViewportPanel = std::make_unique<FSceneViewportPanel>(*this, *Context, Commands, [this] { return RequestDeactivate(); });
		WorkspaceSettings.ApplyTo(*SceneViewportPanel);
		RenderingDiagnosticsPanel = std::make_unique<FRenderingDiagnosticsPanel>(*SceneViewportPanel);
		SceneViewportPanel->SetOpenRenderingDiagnostics([this] {
			if (OpenPanel) OpenPanel(DiagnosticsPanel);
		});
	}

	auto FLevelEditorToolkit::BindMapEvents() -> void
	{
		if (auto* Editor = EditorOwner.Get())
		{
			MapChangedHandle = Editor->MapChanged.AddLambda([this](DWorld*, EMapChangeType Type) { HandleMapChanged(Type); });
			// Dirty is a bit, so another edit after Discard needs its own observation.
			PackageChangedHandle = OnAssetPackagesChanged().AddLambda([this](const FPackagePath* Path) {
				if (!Path || !PendingLevelRequest || !PendingLevelRequest->MapChangeId) return;
				auto Changed = [Path](const DPackage* Package) {
					return Package && Package->IsDirty() && Package->GetPackagePathIdentity() == *Path;
				};
				const auto* Current = GetCurrentLevelAsset();
				if ((Current && Changed(Current->GetPackage())) || std::ranges::any_of(PendingLevelRequest->OtherDirtyMaps,
					[&](const auto& Entry) { return Changed(Entry.Get()); }))
					PendingLevelRequest->bEditedWhileLoading = true;
			});
			TransactionChangedHandle = Editor->GetTransactor()->OnTransactionStateChanged().AddLambda(
				[this](const auto&, ETransactionStateEventType State) {
					if (PendingLevelRequest && PendingLevelRequest->MapChangeId && !GetCurrentLevelAsset()
						&& (State == ETransactionStateEventType::PostTransactionFinalized || State == ETransactionStateEventType::UndoRedoFinalized))
						PendingLevelRequest->bEditedWhileLoading = true;
				});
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
		NotifyEditingObjectsChanged();
	}

	auto FLevelEditorToolkit::ReleaseLevelView() -> void
	{
		WorkspaceSettings.CaptureViewportState(*Context, *SceneViewportPanel);
		WorkspaceSettings.Save(SceneViewportPanel.get());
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



	auto FLevelEditorToolkit::GetToolkitId() const -> const FAssetEditorToolkitId&
	{
		return Workspace::Type;
	}

	auto FLevelEditorToolkit::PostInitAssetEditor() -> void
	{
		Commands->WorkspaceCommands = GetHistoryCommands().Actions;
		const auto Map = [this](const char* Id, const char* Label, FMonaUIAction Action) {
			const auto Handle = Commands->Bindings.RegisterCommand("LevelEditor", Id, {}, Label);
			GetHistoryCommands().Actions->MapAction(Handle, std::move(Action));
		};
		Map("OpenProject", "Open Project...", {[this] { OpenProjectBrowser(); },
			[this] { return OpenProjectBrowser && !Context->EditorHost->IsPlaying(); }});
		Map("SaveLevelAs", "Save Level As...", {[this] { RequestSaveAs(); },
			[this] { return CanEditCurrentLevel() && !HasPendingOperation(); }});
		Map("CloseLevel", "Close Level", {[this] { RequestCloseLevel(); },
			[this] { return !HasPendingOperation() && CanEditCurrentLevel(); }});
		auto CanChoose = [this] { return CanEditCurrentLevel() && !HasPendingOperation() && !Context->EditorHost->IsPlaying(); };
		Map("EnableWorldPartition", "Enable World Partition", {[this] {
			if (!EnableWorldPartition()) SetError("Could not enable World Partition on the root map.");
		}, [this, CanChoose] {
			auto* World = GetCurrentLevelAsset();
			return CanChoose() && World && !World->GetWorldPartition();
		}});
		Map("EditMode", "Viewport Editing Mode...", {[this] { ShowChoices(EChoice::EditMode); }, CanChoose});
		Map("EditLevel", "Edit Level...", {[this] { ShowChoices(EChoice::Level); }, [this, CanChoose] {
			const auto* World = Context->EditorHost->GetEditorWorld();
			return CanChoose() && World && !World->GetStreamingLevels().empty();
		}});
		Map("RootGameMode", "Root Map Game Mode...", {[this] { ShowChoices(EChoice::GameMode); },
			[this, CanChoose] { return CanChoose() && GetCurrentLevelAsset(); }});
		auto& Play = SceneViewportPanel->GetPlayCommands();
		auto Playing = [this] { return Context->EditorHost->IsPlaying(); };
		auto Stopped = [Playing] { return !Playing(); };
		Map("StartAtCamera", "Start at Editor Camera", {[&Play] {
			auto& Start = Play.GetOptions().StartLocation;
			Start = Start == EPlayStartLocation::EditorCamera ? EPlayStartLocation::LevelStart : EPlayStartLocation::EditorCamera;
		}, Stopped, false, [&Play] { return Play.GetOptions().StartLocation == EPlayStartLocation::EditorCamera; }});
		Map("PlayDetached", "Play in New Window", {[&Play] {
			auto& Target = Play.GetOptions().Destination;
			Target = Target == EPlayDestination::NewWindow ? EPlayDestination::EmbeddedViewport : EPlayDestination::NewWindow;
		}, Stopped, false, [&Play] { return Play.GetOptions().Destination == EPlayDestination::NewWindow; }});
		Map("SimulatePhysics", "Simulate Physics", {[&Play, Playing] {
			if (Playing()) Play.SetRuntimePhysicsEnabled(!Play.IsRuntimePhysicsEnabled());
			else Play.GetOptions().bSimulatePhysics = !Play.GetOptions().bSimulatePhysics;
		}, {}, false, [&Play, Playing] { return Playing() ? Play.IsRuntimePhysicsEnabled() : Play.GetOptions().bSimulatePhysics; }});
		Map("ApplySelected", "Apply Selected Runtime Changes", {[this] { ApplyPlayChanges(true); },
			[this, Playing] { return Playing() && !Context->GetSelectedActors().empty(); }});
		Map("ApplyAll", "Apply All Runtime Changes", {[this] { ApplyPlayChanges(false); }, Playing});
		Play.Bind(GetHistoryCommands().Actions, [this] {
			const auto* Gizmo = SceneViewportPanel->GetTransformGizmo();
			return !Gizmo || !Gizmo->IsDragging();
		});
		ActivateCurrentLevel();
	}

	auto FLevelEditorToolkit::FocusEditorView() -> void
	{
		if (SceneViewportPanel) SceneViewportPanel->Focus();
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
		return !MonaDetails || MonaDetails->Settle(false);
	}

	auto FLevelEditorToolkit::OnRequestClose(EAssetEditorCloseReason) -> bool
	{
		if (!PrepareForExit()) return false;
		bViewportPreparedForClose = PrepareLevelViewForClose();
		return bViewportPreparedForClose;
	}

	auto FLevelEditorToolkit::PrepareForExit() -> bool
	{
		return RequestDeactivate() && !HasPendingOperation();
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
		// Dock layout belongs to the MainFrame workspace shell.
	}

	auto FLevelEditorToolkit::OnCanSaveAsset(const DObject& Object) const -> bool
	{
		return !HasPendingOperation() && GetCurrentLevelAsset() == &Object && CanEditCurrentLevel();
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
		if (!World || HasPendingOperation() || !CanEditCurrentLevel() || EditorOwner.Get()->IsPlaying()) return false;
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
		if (!World || HasPendingOperation() || !CanEditCurrentLevel() || EditorOwner.Get()->IsPlaying()) return false;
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

	auto FLevelEditorToolkit::ApplyPlayChanges(bool SelectedOnly) -> void
	{
		auto* Editor = EditorOwner.Get();
		if (!Editor || !Editor->GetCapabilities().bRunTools || !Editor->IsPlaying()) return;
		std::vector<AActor*> Actors;
		if (SelectedOnly)
			for (const auto& Actor : Context->GetSelectedActors()) if (Actor) Actors.push_back(Actor.Get());
		const auto Result = KeepSimulationChanges(*Editor,
			SelectedOnly ? EKeepSimulationScope::SelectedActors : EKeepSimulationScope::AllActors, Actors);
		if (!Result) SetError(Result.error());
	}

	auto FLevelEditorToolkit::ShowChoices(EChoice Choice) -> void
	{
		if (!RequestDeactivate() || HasPendingOperation()) return;
		auto* World = Context->EditorHost->GetEditorWorld();
		if (!World) return;
		ChoiceDialog = std::make_shared<FWorkspaceDialog>();
		switch (Choice)
		{
		case EChoice::Level: ChoiceDialog->Title = "Edit Level"; break;
		case EChoice::GameMode: ChoiceDialog->Title = "Root Map Game Mode"; break;
		case EChoice::EditMode: ChoiceDialog->Title = "Viewport Editing Mode"; break;
		}
		auto Form = MWorkspaceDialogForm::Create(ChoiceDialog, 480.f, 320.f);
		auto Scroll = std::make_shared<MScrollBox>();
		auto Rows = std::make_shared<MVerticalBox>();
		auto Add = [&](std::string Label, bool Current, std::function<void()> Select) {
			auto Row = MButton::Create(std::move(Label), [this, Weak = weak_from_this(), Dialog = std::weak_ptr(ChoiceDialog),
				Target = TWeakObjectPtr<DWorld>(World), Select = std::move(Select)] {
				auto Owner = Weak.lock();
				if (!Owner || !ChoiceDialog || ChoiceDialog->bCancelled || Dialog.lock() != ChoiceDialog) return;
				ChoiceDialog.reset();
				if (Target.Get() && Target.Get() == Context->EditorHost->GetEditorWorld()
					&& CanEditCurrentLevel() && !HasPendingOperation()) Select();
			});
			if (Current) Row->SetStyleRole(&FMonaStyles::Primary);
			Rows->AddChild(Row, {}, {.Padding = {0, 0, 0, 4}});
		};
		if (Choice == EChoice::EditMode)
		{
			const auto Active = SceneViewportPanel->GetEditModeManager().GetActiveModeId();
			for (const auto* Mode : GetAssetEditorSubsystem()->GetAvailableModes(*this))
			{
				const auto& Info = Mode->GetModeInfo();
				Add(Info.DisplayName, Active == Info.Id, [this, Id = Info.Id] {
					if (!ActivateViewportEditMode(Id)) SetError("The editing mode is no longer available.");
				});
			}
		}
		else if (Choice == EChoice::GameMode)
		{
			auto Mode = [&](std::string Label, DClass* Class, bool Current) {
				Add(std::move(Label), Current, [this, Class] {
					if (!SetRootGameMode(Class)) SetError("Could not change the root map's Game Mode.");
				});
			};
			bool Found = World->DefaultGameMode.IsNone();
			Mode("Inherit Project Default", nullptr, Found);
			for (auto* Class : GetDerivedClasses(AGameMode::StaticClass(), true))
			{
				if (!CanConstructObjectOfClass(Class, AGameMode::StaticClass())) continue;
				const auto Name = Class->GetQualifiedName();
				Found |= Name == World->DefaultGameMode;
				Mode(Name.ToString(), Class, Name == World->DefaultGameMode);
			}
			if (!Found) Rows->AddChild(std::make_shared<MLabel>("Unavailable: " + World->DefaultGameMode.ToString()));
		}
		else
		{
			auto Level = [&](std::string Label, DLevelStreaming* Entry, bool Current) {
				Add(std::move(Label), Current, [this, Target = TWeakObjectPtr<DLevelStreaming>(Entry), Persistent = !Entry] {
					if (!Persistent && !Target.Get()) return;
					std::string Error;
					if (Context->EditorHost->MakeLevelCurrent(Target.Get(), Error)) ActivateCurrentLevel();
					else SetError(std::move(Error));
				});
			};
			Level("Persistent Level", nullptr, World->GetCurrentLevel() == World->GetPersistentLevel());
			for (const auto& Entry : World->GetStreamingLevels())
				if (Entry && !Cast<DWorldPartitionCell>(Entry.Get()))
					Level(std::format("{} ({})", Entry->GetName(), Entry->GetWorldAsset().ToSoftObjectPath().ToString()),
						Entry.Get(), Entry->GetLoadedLevel() == World->GetCurrentLevel());
		}
		Scroll->AddChild(Rows);
		Form->AddChild(Scroll, FMonaBoxSize::Fill(), {.Padding = {12, 0, 12, 8}});
		ChoiceDialog->InitialFocus = MButton::Create("Cancel", [Weak = std::weak_ptr(ChoiceDialog)] {
			if (auto Dialog = Weak.lock()) Dialog->bCancelled = true;
		});
		Form->AddChild(ChoiceDialog->InitialFocus, {}, {.Padding = {12, 0, 12, 8}, .Horizontal = EMonaAlign::End});
	}

	auto FLevelEditorToolkit::EnsureOutliner() -> FMonaWorldOutliner&
	{
		if (!MonaOutliner)
			MonaOutliner = std::make_shared<FMonaWorldOutliner>(*Context, [this] { return RequestDeactivate(); }, Commands);
		return *MonaOutliner;
	}

	auto FLevelEditorToolkit::EnsureDetails() -> FMonaDetails&
	{
		if (!MonaDetails)
		{
			MonaDetails = std::make_shared<FMonaDetails>(*this, *Context, PropertyEditor::BuildVisibleDetailRows,
				[] { return true; },
				GetHistoryCommands(), PropertyEditor::FReferenceActions{
					.SelectedAssets = ContentBrowserCallbacks.GetSelectedAssets,
					.RevealAsset = ContentBrowserCallbacks.RevealAsset,
					.FocusActor = [this](AActor* Actor) { SceneViewportPanel->FocusActor(Actor); } }, Commands);
			const float Share = WorkspaceSettings.IsDetailsPaneAutoSized() ? 0 : WorkspaceSettings.GetDetailsPaneRatio();
			MonaDetails->SetComponentLayout(Share, [this](float Value) {
				WorkspaceSettings.SetDetailsPaneAutoSized(Value == 0);
				if (Value > 0) WorkspaceSettings.SetDetailsPaneRatio(Value);
				if (!WorkspaceSettings.Save(SceneViewportPanel.get()))
					ReportEditError("Could not save the component tree layout.");
			});
		}
		return *MonaDetails;
	}

	auto FLevelEditorToolkit::PanelContent(const Dock::FKey& Key) -> std::shared_ptr<MWidget>
	{
		if (bReleased || !Context || Key.Scope != Workspace::RootKey || !Key.Instance.empty()) return {};
		if (Key.Panel == "Viewport") return SceneViewportPanel->Content();
		if (Key.Panel == DiagnosticsPanel) return RenderingDiagnosticsPanel->Content();
		if (Key.Panel == "Outliner") return EnsureOutliner().Content();
		if (Key.Panel == "Details" && Context->EditorHost)
			if (auto* History = Context->EditorHost->GetTransactor()) return EnsureDetails().Content(*History);
		return {};
	}

	auto FLevelEditorToolkit::FocusPanel(std::string_view Panel) -> void
	{
		if (Panel == "Viewport") SceneViewportPanel->Focus();
		if (Panel == "Outliner" && MonaOutliner)
			if (auto Tree = MonaOutliner->GetTree()) Tree->RequestFocus();
		if (Panel == "Details" && MonaDetails) MonaDetails->Focus();
	}

	auto FLevelEditorToolkit::HasPendingOperation() const -> bool
	{
		return ChoiceDialog || PendingLevelRequest || (Context && Context->RenameDialog);
	}

	auto FLevelEditorToolkit::GetDialog() const -> std::shared_ptr<FWorkspaceDialog>
	{
		if (ChoiceDialog) return ChoiceDialog;
		if (PendingLevelRequest) return PendingLevelRequest->Dialog;
		return Context ? Context->RenameDialog : nullptr;
	}

	auto FLevelEditorToolkit::UpdatePanels() -> void
	{
		if (bReleased || !Context) return;
		if (ChoiceDialog && ChoiceDialog->bCancelled) ChoiceDialog.reset();
		if (PendingLevelRequest)
		{
			Context->RenameDialog.reset();
			UpdateSaveDialog();
		}
		else if (Commands) FEditorRenameDialog::Update(*Context, *Commands);
		if (bReleased || !Context) return;
		if (!OpenPanel && !MonaDetails && !MonaOutliner) return;
		const double Start = Mona::Review::Now();
		Context->SynchronizeActiveWorld();
		if (OpenPanel)
		{
			const auto* Editor = Context->EditorHost;
			const bool Playing = Editor && Editor->IsPlaying() && !Editor->IsPlayingInNewWindow();
			if (std::exchange(bEmbeddedPlay, Playing) != Playing) OpenPanel("Viewport");
			SceneViewportPanel->Refresh(*Context);
			RenderingDiagnosticsPanel->Refresh();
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
		if (auto* Editor = EditorOwner.Get())
			Editor->GetNotificationManager().Post({.Type = ENotificationType::Error, .Message = EditorError});
	}

} // namespace Durin::LevelEditor
