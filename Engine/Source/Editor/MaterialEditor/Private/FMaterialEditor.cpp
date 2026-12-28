#include "FMaterialEditor.h"
#include "Framework/EditorDecision.h"
#include "Materials/ObjectCacheContext.h"
#include "DObject/StrongObjectPtr.h"
#include "Graph/MMaterialGraph.h"
#include "Graph/MaterialGraphEditorCommands.h"
#include "Editor/EditorHistoryCommands.h"
#include "Widgets/MaterialControls.h"
#include "Widgets/MSplitter.h"
#include "MaterialEditorUI.h"
#include "DObject/ObjectGraphReplacement.h"
#include "Widgets/MaterialPreview.h"
#include "Widgets/MaterialParameterPreview.h"
#include "Widgets/MaterialEditingSession.h"
#include "MaterialFunctionEditingSession.h"
#include "Graph/MaterialGraphCanvas.h"
#include "DObject/ObjectLifecycle.h"
#include "Settings/MaterialEditorProfileSettings.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "Editor/EditorEngine.h"
#include "Toolkits/AssetEditor.h"
#include "PackageTools.h"
#include "Framework/ContentConfirmation.h"

#include "Asset/Mutation.h"
#include "Asset/Asset.h"
#include "DObject/Package.h"
#include "DObject/Class.h"
#include "Workspace/MaterialEditorWorkspace.h"
#include "Materials/Material.h"
#include "Materials/MaterialFunction.h"
#include "Templates/GuardValue.h"

namespace Durin::MaterialEditor
{
	template<class Session, class Asset>
	class FMaterialEditorReloadParticipant final : public IObjectReplacementParticipant
	{
		using FSourceRevision = decltype(Session::ReadSourceRevision(std::declval<Asset&>()));

		std::shared_ptr<FMaterialEditor> Owner;
		const std::shared_ptr<Session>& ActiveSession;
		std::shared_ptr<Session> PreparedSession;
		FObjectKey Previous;
		TStrongObjectPtr<Asset> Replacement;
		uint64 DraftRevision = 0;
		FSourceRevision ReplacementRevision{};
		bool bCommitted = false;
	public:
		FMaterialEditorReloadParticipant(std::shared_ptr<FMaterialEditor> InOwner, const std::shared_ptr<Session>& InActiveSession)
			: Owner(std::move(InOwner)), ActiveSession(InActiveSession) {}

		auto Prepare(const FObjectReplacementMap& Map) -> std::expected<void, FObjectReplacementError> override
		{
			Abort();
			bCommitted = false;
			const auto Draft = ActiveSession;
			const auto* Entry = Map.Find(Draft ? Draft->GetSource() : nullptr);
			if (!Entry) return {};
			if (!Owner->RequestDeactivate() || !Owner->IsEditorOpen()
				|| Draft != ActiveSession || Draft->GetSource() != Entry->Previous)
				return std::unexpected(FObjectReplacementError{.Code = EObjectReplacementError::Busy});
			const auto Revision = Draft->GetReloadableDraftRevision();
			if (!Revision) return std::unexpected(FObjectReplacementError{.Code = EObjectReplacementError::Busy});
			auto* NewSource = Cast<Asset>(Entry->Replacement);
			if (!NewSource) return std::unexpected(FObjectReplacementError{.Code = EObjectReplacementError::UnmappedReference});
			PreparedSession = Draft;
			Previous = FObjectKey(Entry->Previous);
			Replacement.Reset(NewSource);
			DraftRevision = *Revision;
			ReplacementRevision = Session::ReadSourceRevision(*Replacement);
			return {};
		}
		auto Validate() const -> bool override
		{
			return Owner->IsEditorOpen()
				&& (!PreparedSession || (Replacement && ActiveSession == PreparedSession
					&& FObjectKey(PreparedSession->GetSource()) == Previous
					&& PreparedSession->GetReloadableDraftRevision() == DraftRevision
					&& Session::ReadSourceRevision(*Replacement) == ReplacementRevision));
		}
		auto CoversNativeReferences(const DObject&) const -> bool override { return false; }
		auto GetStrongReferenceCount(const DObject& Object) const -> uint32 override
		{ return PreparedSession && FObjectKey(&Object) == Previous ? 1 : 0; }
		auto Commit() noexcept -> void override
		{
			if (PreparedSession) PreparedSession->ReplaceReloadedSource(std::move(Replacement), ReplacementRevision);
			bCommitted = true;
		}
		auto Abort() noexcept -> void override
		{
			PreparedSession.reset();
			Replacement.Reset();
			Previous = {};
		}
		auto CanRetire() const -> bool override { return bCommitted; }
	};
	auto FMaterialEditor::GetSessionAsset() const -> std::optional<DObject*>
	{
		auto* Source = std::visit([](const auto& Draft) -> DObject* {
			return Draft ? Draft->GetSource() : nullptr;
		}, ActiveSession);
		return IsValid(Source) ? Source : nullptr;
	}

	auto FMaterialEditor::CreateReloadParticipant() -> std::shared_ptr<IObjectReplacementParticipant>
	{
		const auto Owner = std::dynamic_pointer_cast<FMaterialEditor>(weak_from_this().lock());
		if (!Owner) return nullptr;
		if (IsFunctionEditor())
			return std::make_shared<FMaterialEditorReloadParticipant<FMaterialFunctionEditingSession, DMaterialFunction>>(Owner, GetFunctionSession());
		return std::make_shared<FMaterialEditorReloadParticipant<FMaterialEditingSession, DMaterial>>(Owner, GetMaterialSession());
	}

	FMaterialEditor::FMaterialEditor()
		: ProfileSettings(std::make_unique<FMaterialEditorProfileSettings>())
	{
	}

	FMaterialEditor::FMaterialEditor(std::in_place_type_t<FMaterialFunctionEditingSession>)
		: ActiveSession(std::in_place_type<FFunctionSessionPtr>)
		, ProfileSettings(std::make_unique<FMaterialEditorProfileSettings>("MaterialFunctionPreferences.yaml"))
	{
	}

	FMaterialEditor::~FMaterialEditor()
	{
		if (!IsClosed()) ReleaseEditorSession();
	}

	auto FMaterialEditor::GetToolkitId() const -> const FAssetEditorToolkitId&
	{
		return IsFunctionEditor() ? MaterialFunctionWorkspaceType : Workspace::Type;
	}

	auto FMaterialEditor::OnOpenAsset(DObject& Object) -> bool
	{
		const bool bHasDraft = std::visit([](const auto& Draft) { return Draft != nullptr; }, ActiveSession);
		return !bHasDraft && ResetSession(Object);
	}

	auto FMaterialEditor::ResetSession(DObject& Object) -> bool
	{
		if (IsFunctionEditor())
		{
			auto* Function = Cast<DMaterialFunction>(&Object);
			return Function && ResetFunctionSession(*Function);
		}
		auto* Material = Cast<DMaterial>(&Object);
		return Material && ResetEditingSession(*Material);
	}

	auto FMaterialEditor::OnActivateAsset(DObject&) -> void
	{
		EditorSession.Activate(GetWorkingObject());
	}

	auto FMaterialEditor::GetWorkingObject() const -> DObject*
	{
		if (!IsFunctionEditor()) return GetActiveMaterial();
		const auto& Draft = GetFunctionSession();
		return Draft ? Draft->Function() : nullptr;
	}

	auto FMaterialEditor::RequestDeactivate() -> bool
	{
		return !bExecutingApply && EndCanvasInteraction();
	}

	auto FMaterialEditor::OnSaveAsset(DObject& Object) -> bool
	{
		const TStrongObjectPtr<DObject> Source(&Object);
		if (GetActiveAsset() != Source.Get() || !ApplyWorkingCopy()
			|| GetActiveAsset() != Source.Get()) return false;
		return EditorSession.Save(Source.Get(), {}, [this](std::string Message) { SetError(std::move(Message)); });
	}

	auto FMaterialEditor::OnDiscardAsset(DObject& Object) -> bool
	{
		if (bExecutingApply || GetActiveAsset() != &Object || !ResetSession(Object)) return false;
		OnActivateAsset(Object);
		return true;
	}

	auto FMaterialEditor::OnAssetReloaded(DObject& Asset) -> void
	{
		if (&Asset == GetActiveAsset()) ResetSession(Asset);
	}

	auto FMaterialEditor::OnRequestClose(EAssetEditorCloseReason Reason) -> bool
	{
		if (!FAssetEditorToolkit::OnRequestClose(Reason)) return false;
		if (Reason == EAssetEditorCloseReason::EditorExit || IsReadOnly() || !HasUnappliedChanges()) return true;
		const auto* Asset = GetActiveAsset();
		if (!Asset) return false;

		const auto Session = ActiveSession;
		const auto Choice = ShowEditorDecision("Close Material Editor",
			std::format("Apply draft changes to \"{}\" before closing?", Asset->GetObjectPath()),
			"Apply and Close", "Discard Draft");
		if (!IsEditorOpen() || ActiveSession != Session || GetActiveAsset() != Asset || bExecutingApply) return false;
		// OnClose releases the draft only after the close has been accepted.
		return Choice == EEditorDecision::Secondary
			|| (Choice == EEditorDecision::Primary && ApplyWorkingCopy() && !HasUnappliedChanges());
	}

	auto FMaterialEditor::OnIsAssetDirty(const DObject& Object) const -> bool
	{
		return HasUnappliedChanges() || EditorSession.IsDirty(&Object);
	}

	auto FMaterialEditor::OnCanSaveAsset(const DObject& Object) const -> bool
	{
		return EditorSession.CanSave(&Object);
	}

	auto FMaterialEditor::ResetEditingSession(DMaterial& Source) -> bool
	{
		const auto Previous = GetMaterialSession();
		if (!RequestDeactivate() || Previous != GetMaterialSession() || IsClosed()) return false;
		CaptureCanvasViewport();
		auto Session = std::make_shared<FMaterialEditingSession>();
		std::string Error;
		if (!Session->Initialize(Source, ProfileSettings->bAutoCompile
			? EMaterialEditCompileMode::Automatic : EMaterialEditCompileMode::Manual, Error))
		{
			SetError(std::move(Error));
			return false;
		}
		if (Previous != GetMaterialSession() || IsClosed()) return false;
		ReleaseActiveSession();
		if (IsClosed() || GetMaterialSession()) return false;
		std::get<FMaterialSessionPtr>(ActiveSession) = std::move(Session);
		if (Previous && Previous->Canvas && Previous->GetSource() == &Source)
			GetOrCreateCanvas().RestoreSelectionFrom(*Previous->Canvas);
		return true;
	}

	auto FMaterialEditor::ReleaseActiveSession() -> void
	{
		// A retained workspace can outlive the shared thumbnail pool during shutdown.
		if (GraphWidget) GraphWidget->ReleasePreviews();
		ParameterPreview.reset();
		if (IsFunctionEditor())
		{
			if (auto Draft = std::exchange(std::get<FFunctionSessionPtr>(ActiveSession), {}))
				Draft->Preview.Retire();
		}
		else if (auto Draft = std::exchange(std::get<FMaterialSessionPtr>(ActiveSession), {}); Draft && Draft->Preview)
			Draft->Preview->SetVisible(false);
	}

	auto FMaterialEditor::GetActiveMaterial() const -> DMaterialInterface*
	{
		const auto& Draft = GetMaterialSession();
		return Draft ? Draft->GetWorkingMaterial() : nullptr;
	}

	auto FMaterialEditor::HasUnappliedChanges() const -> bool
	{
		return std::visit([](const auto& Draft) { return Draft && Draft->HasUnappliedChanges(); }, ActiveSession);
	}

	auto FMaterialEditor::ApplyWorkingCopy() -> bool
	{
		if (!IsEditorOpen() || IsReadOnly() || bExecutingApply) return false;
		const auto Session = ActiveSession;
		const FObjectKey Source(GetActiveAsset());
		const auto IsCurrent = [&] {
			return IsEditorOpen() && ActiveSession == Session && FObjectKey(GetActiveAsset()) == Source;
		};
		if (!GetActiveAsset() || !GetWorkingObject()) return false;
		const TGuardValue Applying(bExecutingApply, true);
		const bool bReady = EndCanvasInteraction();
		if (!IsCurrent()) return false;
		if (!bReady)
		{
			SetError("Finish the active edit before applying the working copy.");
			return false;
		}
		std::string Error;
		const bool bSucceeded = IsFunctionEditor()
			? GetFunctionSession()->Publish(Error) : GetMaterialSession()->FinishAndApply(Error);
		if (!IsCurrent()) return false;
		if (!bSucceeded)
		{
			SetError(Error.empty() ? "The working copy could not be applied." : std::move(Error));
			return false;
		}
		ErrorMessage.clear();
		return true;
	}

	auto FMaterialEditor::OnCanUndo() const -> bool
	{
		return EditorSession.CanUndo();
	}

	auto FMaterialEditor::OnCanRedo() const -> bool
	{
		return EditorSession.CanRedo();
	}

	auto FMaterialEditor::GetUndoDescription() const -> std::string
	{
		return EditorSession.GetUndoDescription();
	}

	auto FMaterialEditor::GetRedoDescription() const -> std::string
	{
		return EditorSession.GetRedoDescription();
	}

	auto FMaterialEditor::OnUndo() -> bool
	{
		if (bExecutingApply) return false;
		if (IsFunctionEditor() && !RequestDeactivate()) return false;
		return EditorSession.Undo();
	}

	auto FMaterialEditor::OnRedo() -> bool
	{
		if (bExecutingApply) return false;
		if (IsFunctionEditor() && !RequestDeactivate()) return false;
		return EditorSession.Redo();
	}

	auto FMaterialEditor::RequestReload() -> void
	{
		auto* Source = GetActiveAsset();
		auto* Package = Source ? Source->GetPackage() : nullptr;
		if (!Package || Package->IsNewlyCreated() || IsReadOnly() || HasUnappliedChanges()) return;
		if (Package->IsDirty())
		{
			const auto Asset = FObjectKey(Source);
			const auto Key = FObjectKey(Package);
			const auto Path = Package->GetPackagePathIdentity();
			const bool Accepted = std::visit([&](auto Session) {
				if (!Session || Session->GetSource() != Source) return false;
				const auto Draft = Session->GetReloadableDraftRevision();
				if (!Draft) return false;
				const auto Revision = Session->ReadSourceRevision(*Session->GetSource());
				if (!FContentConfirmation::Confirm(FContentConfirmation::EAction::Reload, {Package->GetPackagePath()})) return false;

				auto* Current = Session->GetSource();
				if (!IsEditorOpen() || IsReadOnly() || ActiveSession != decltype(ActiveSession)(Session)
					|| !Current || Current != GetActiveAsset() || FObjectKey(Current) != Asset
					|| Current->GetPackage() != Package || FObjectKey(Package) != Key || Package->GetPackagePathIdentity() != Path
					|| Session->ReadSourceRevision(*Current) != Revision || Session->GetReloadableDraftRevision() != Draft)
				{
					SetError("Reload cancelled because the editing session changed.");
					return false;
				}
				return true;
			}, ActiveSession);
			if (!Accepted) return;
		}

		std::string Error;
		if (DPackageTools::ReloadPackages(std::array{Package}, Error, EReloadPackagesInteractionMode::AssumePositive))
			ErrorMessage.clear();
		else if (!Error.empty()) SetError(std::move(Error));
	}

	auto FMaterialEditor::EndCanvasInteraction() -> bool
	{
		if (IsFunctionEditor() && GetFunctionSession() && GetFunctionSession()->IsPublishing()) return false;
		if (auto Canvas = MountedCanvas.lock()) Canvas->ResetInteraction();
		if (ParameterPreview) ParameterPreview->Clear();
		return true;
	}

	auto FMaterialEditor::SetError(std::string Message) -> void
	{
		ErrorMessage = std::move(Message);
		DURIN_ERROR("Material editor: {}", ErrorMessage);
	}

	auto FMaterialEditor::GetOrCreateCanvas() -> FMaterialGraphCanvas&
	{
		const auto Draft = GetMaterialSession();
		auto& Canvas = Draft->Canvas;
		if (!Canvas)
		{
			Canvas = std::make_unique<FMaterialGraphCanvas>(*Draft->Graph,
				FMaterialGraphEditorServices{
					.ReportError = [this](std::string Message) { SetError(std::move(Message)); },
					.OpenFunction = [this](std::string_view Path) { OpenReferencedMaterialAsset(*this, Path, DMaterialFunction::StaticClass()->GetQualifiedName().ToString()); }});
			if (const auto* State = ProfileSettings->FindViewport(Draft->GetSource()->GetObjectPath()))
				Canvas->SetViewport(State->Zoom, State->Pan);
		}
		return *Canvas;
	}

	auto FMaterialEditor::CaptureCanvasViewport() -> void
	{
		std::visit([this](const auto& Draft) {
			if (!Draft || !Draft->GetSource() || !Draft->Canvas) return;
			const auto [Zoom, Pan] = Draft->Canvas->GetViewport();
			ProfileSettings->SetViewport(Draft->GetSource()->GetObjectPath(), {.Zoom = Zoom, .Pan = Pan});
		}, ActiveSession);
	}
	auto FMaterialEditor::OnResourceIdRemapped(std::string_view Source, std::string_view Destination) -> void
	{
		if (IsFunctionEditor())
		{
			const auto& Draft = GetFunctionSession();
			if (Draft && Draft->GetSource() && Draft->GetSource()->GetObjectPath() == Destination) Draft->RefreshSourceRevision();
		}
		ProfileSettings->MoveViewport(Source, Destination);
		ProfileSettings->Save();
	}

	auto FMaterialEditor::GetLayoutVersion() const -> uint32
	{ return IsFunctionEditor() ? Workspace::FunctionLayoutVersion : Workspace::LayoutVersion; }
	auto FMaterialEditor::PostInitAssetEditor() -> void
	{
		EditorSession.BindEditor(GetAssetEditorSubsystem()->GetEditor());
		if (const auto* Owner = GetOwningAssetEditor())
			ProfileSettings->SelectStorage("MaterialEditor/Profiles/" + FXxHash128::HashBuffer(GetLayoutProfileKey()).ToString() + ".yaml");
		RegisterUndo();
		if (IsFunctionEditor()) return;
		SettingsPage = FEditorSettingsPageRegistration({
			.Id = GetPreferencesPageId(), .Label = "Material Editor" + (GetOwningAssetEditor()->GetInstanceKey().empty() ? std::string{} : " [" + std::string(GetOwningAssetEditor()->GetInstanceKey()) + "]"),
			.Keywords = "auto compile preview details parameters diagnostics panels",
			.Description = "Compilation and panel preferences for this editing session.",
			.Describe = [Weak = weak_from_this()](ISettingsForm& Form) {
				if (auto Toolkit = std::dynamic_pointer_cast<FMaterialEditor>(Weak.lock()); Toolkit && Toolkit->IsEditorOpen()) Toolkit->DescribePreferences(Form);
			},
			.Reset = [Weak = weak_from_this()] {
				const auto Toolkit = std::dynamic_pointer_cast<FMaterialEditor>(Weak.lock());
				return Toolkit && Toolkit->IsEditorOpen() && Toolkit->ResetPreferences();
			}});
	}
	auto FMaterialEditor::ReleaseEditorSession() -> void
	{
		RequestDeactivate();
		UnregisterUndo();
		SettingsPage = {};
		CaptureCanvasViewport();
		ProfileSettings->Save();
		ReleaseActiveSession();
	}

	auto FMaterialEditor::OnClose() -> void
	{
		ReleaseEditorSession();
		FMonaAssetEditorToolkit::OnClose();
	}
	auto FMaterialEditor::GetPreferencesPageId() const -> std::string
	{
		const auto* Owner = GetOwningAssetEditor();
		return Owner ? "editor.material." + FXxHash128::HashBuffer(GetPresentationRootKey("MaterialEditor")).ToString() : "editor.material";
	}

	auto FMaterialEditor::CreatePanels() -> FAssetEditorPanels
	{
		auto Weak = std::weak_ptr(std::static_pointer_cast<FMaterialEditor>(shared_from_this()));
		auto Bar = Controls::Toolbar(Weak);
		auto Button = [&](std::string Label, auto Action) {
			Bar->AddChild(MButton::Create(Label, [Weak, Action] {
				if (auto Self = Weak.lock(); Self && Self->IsActiveEditor() && Self->GetWorkingObject()) Action(*Self);
			}));
		};
		if (!IsReadOnly())
		{
			Button("Apply", [](auto& Editor) { Editor.ApplyWorkingCopy(); });
			Button("Discard draft", [](auto& Editor) {
				if (Editor.HasUnappliedChanges()) Editor.DiscardAsset(*Editor.GetActiveAsset());
			});
			Button("Reload", [](auto& Editor) { Editor.RequestReload(); });
		}
		Button("Compile", [](auto& Editor) {
			if (Editor.IsFunctionEditor()) Editor.GetFunctionSession()->Preview.RequestRefresh();
			else if (Editor.EndCanvasInteraction())
				Editor.GetMaterialSession()->GetWorkingMaterial()->CompileEdits();
		});
		if (!IsFunctionEditor())
		{
			Button("Cancel compile", [](auto& Editor) {
				FObjectCacheContext Context;
				for (auto* Owner : Context.GetMaterialsAffectedByMaterial(Editor.GetActiveMaterial()))
					if (IsValid(Owner)) Owner->CancelEditCompilation();
			});
			Button("Preferences", [](auto& Editor) { FEditorSettingsRegistry::Get().RequestOpen(Editor.GetPreferencesPageId()); });
		}
		GraphSlot = std::make_shared<MSizeBox>();
		PreviewSlot = std::make_shared<MSizeBox>();
		InspectorSlot = std::make_shared<MSizeBox>();
		Diagnostics = std::make_shared<MWrappedLabel>("");
		auto Scroll = std::make_shared<MScrollBox>();
		Scroll->AddChild(Diagnostics);
		Scroll->AddChild(DiagnosticLinks = std::make_shared<MSizeBox>());
		Scroll->AddChild(Statistics = MMaterialStatistics::Create(Weak));
		Scroll->AddChild(InspectorSlot);
		auto Side = MSplitter::Create(EMonaOrientation::Vertical, {{PreviewSlot, .44f, 120}, {Scroll, .56f, 100}});
		return {Bar, GraphSlot, Status = std::make_shared<MLabel>(""), Side};
	}

	auto FMaterialEditor::SuspendPreview() -> void
	{
		if (auto Visible = MountedPreview.lock()) Visible->SetVisible(false);
	}

	auto FMaterialEditor::Tick(float DeltaSeconds) -> void
	{
		FMonaAssetEditorToolkit::Tick(DeltaSeconds);
		auto* Asset = GetPresentedAsset();
		if (!Asset || !GetWorkingObject()) return SuspendPreview();
		std::shared_ptr<FMaterialPreview> Preview;
		DMaterial* Material = nullptr;
		std::string Message;
		if (IsFunctionEditor())
		{
			auto Draft = GetFunctionSession();
			Draft->Preview.Refresh();
			if (Draft != GetFunctionSession() || GetPresentedAsset() != Asset) return;
			Material = Draft->Preview.GetMaterial();
			Preview = Draft->Preview.GetViewport();
			if (auto* Result = Draft->Preview.GetConfiguration(); Result && !*Result)
				Message = FormatMaterialGraphCommandResult(*Result);
		}
		else
		{
			auto Draft = GetMaterialSession();
			GetOrCreateCanvas();
			Material = Draft->GetWorkingMaterial();
			if (ProfileSettings->bPreviewVisible && !Draft->Preview) Draft->Preview = std::make_shared<FMaterialPreview>(GetWindowId());
			Preview = Draft->Preview;
		}
		auto Canvas = std::visit([](const auto& Draft) { return std::shared_ptr<FMaterialGraphCanvas>(Draft, Draft->Canvas.get()); }, ActiveSession);
		const bool Changed = MountedCanvas.lock() != Canvas;
		if (Changed) AttachGraph(Canvas);
		GraphWidget->Refresh();
		if (!ProfileSettings->bPreviewVisible) Preview.reset();
		if (Changed || MountedPreview.lock() != Preview)
		{
			SuspendPreview();
			MountedPreview = Preview;
			if (Preview) PreviewSlot->SetContent(Preview->CreateWidget());
			else PreviewSlot->SetContent(std::make_shared<MLabel>(ProfileSettings->bPreviewVisible ? "No preview output" : "Preview hidden"));
		}
		if (Preview) Preview->SetMaterial(ParameterPreview ? ParameterPreview->Resolve(Material) : Material);
		Statistics->Observe(ProfileSettings->bDiagnosticsVisible ? Material : nullptr, DeltaSeconds);
		std::string State = HasUnappliedChanges() ? "Draft needs Apply" : (EditorSession.IsDirty(Asset) ? "Unsaved changes" : "Saved");
		std::span<const FMaterialProgramDiagnostic> Issues;
		if (Material)
		{
			if (Material->GetMaterialResourceStatus().State == EMaterialResourceState::Preparing || Material->HasScheduledEdits()) State += "   Compiling";
			Issues = Material->GetMaterialResourceDiagnostics();
			for (const auto& Diagnostic : Issues) Message += Diagnostic.Message + "\n";
			if (auto* Source = Cast<DMaterial>(Asset))
				for (const auto& Diagnostic : Source->GetMaterialResourceDiagnostics()) Message += "Scene: " + Diagnostic.Message + "\n";
		}
		if (Changed || !std::ranges::equal(ShownDiagnostics, Issues))
		{
			ShownDiagnostics.assign(Issues.begin(), Issues.end());
			auto Links = std::make_shared<MVerticalBox>();
			for (size_t I = 0; I < Issues.size(); ++I)
			{
				const auto& Issue = Issues[I];
				if (!Issue.NodeId.IsValid() && !Issue.AttributeID.IsValid() && Issue.FunctionAssetPath.empty()) continue;
				Links->AddChild(MButton::Create(std::format("Go to diagnostic {}", I + 1),
					[Weak = weak_from_this(), Target = std::weak_ptr(Canvas), Issue] {
						auto Editor = Weak.lock();
						auto C = Target.lock();
						if (!Editor || !Editor->IsActiveEditor() || !C) return;
						if (!Issue.FunctionAssetPath.empty()) NavigateToFunctionNode(*Editor, Issue.FunctionAssetPath, Issue.NodeId);
						else C->SelectAndFrameDiagnostic(Issue);
					}));
			}
			DiagnosticLinks->SetContent(Links);
		}
		Diagnostics->SetText(Message);
		Diagnostics->SetCollapsed(Message.empty());
		Status->SetText(ErrorMessage.empty() ? State : ErrorMessage);
		auto* Node = Canvas->ResolveSingleSelectedNode();
		auto Id = Node ? std::optional(Node->GetView().Node.Id) : std::nullopt;
		const auto Output = IsFunctionEditor() ? GetFunctionSession()->Preview.GetOutput() : FGuid{};
		const std::array Visibility{ProfileSettings->bDetailsVisible, ProfileSettings->bParametersVisible};
		if (Changed || ShownOutput != Output || ShownRevision != Canvas->Revision || ShownNode != Id || InspectorVisibility != Visibility)
		{
			ShownRevision = Canvas->Revision;
			ShownNode = Id;
			ShownOutput = Output;
			InspectorVisibility = Visibility;
			BuildInspector(Canvas);
		}
	}

	auto FMaterialEditor::AttachGraph(const std::shared_ptr<FMaterialGraphCanvas>& Canvas) -> void
	{
		MountedCanvas = Canvas;
		GraphWidget = std::make_shared<MMaterialGraph>(Canvas, IsReadOnly());
		GraphWidget->SetName("MaterialGraph");
		auto Column = std::make_shared<MVerticalBox>();
		auto Tools = std::make_shared<MHorizontalBox>();
		if (!GraphCommands) GraphCommands = std::make_shared<FMaterialGraphCommands>();
		auto Graph = GraphWidget->WithMenu(GraphCommands, GetHistoryCommands().Actions);
		auto AddTool = [&, Actions = GraphWidget->GetCommandList()](const FMonaUICommand& Command) {
			Tools->AddChild(MButton::Create(Command->GetLabel(), [Actions, Command] { Actions->TryExecuteAction(Command); }));
		};
		if (!IsReadOnly())
		{
			AddTool(GraphCommands->AddNode);
			AddTool(GraphCommands->Layout);
		}
		AddTool(GraphCommands->Frame);
		Column->AddChild(Tools);
		Column->AddChild(Graph, FMonaBoxSize::Fill());
		GraphSlot->SetContent(Column);
	}
}
