#include "Materials/ObjectCacheContext.h"
#include "Materials/MaterialExpressionFunctionCall.h"
#include "Materials/MaterialExpressionIO.h"
#include "Materials/MaterialExpressionParameter.h"
#include "Misc/UnifiedError.h"
#include "ThirdParty/ImGui/imgui_internal.h"
#include "FMaterialEditor.h"
#include "MaterialEditorUI.h"
#include "DObject/ObjectGraphReplacement.h"
#include "Widgets/MaterialDetailsStyle.h"
#include "Widgets/MaterialParameterPanelModel.h"
#include "Widgets/MaterialPreview.h"
#include "Widgets/MaterialEditingSession.h"
#include "MaterialFunctionEditingSession.h"
#include "Graph/MaterialGraphCanvas.h"
#include "Graph/MaterialEditingOperations.h"
#include "DObject/ObjectLifecycle.h"
#include "Settings/MaterialEditorProfileSettings.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "Editor/EditorEngine.h"
#include "Transactions/Transactor.h"
#include "Toolkits/AssetEditor.h"
#include "PackageTools.h"
#include "Framework/ContentConfirmation.h"

#include "Asset/Mutation.h"
#include "Asset/Asset.h"
#include "DObject/Package.h"
#include "DObject/Class.h"
#include "DObject/DurinPropertyTypes.h"
#include "Asset/AssetPicker.h"
#include "Framework/TabLayout.h"
#include "Workspace/MaterialEditorWorkspace.h"
#include "Materials/Material.h"
#include "Materials/MaterialFunction.h"
#include "Materials/MaterialInstance.h"
#include "Math/Color.h"
#include "Templates/GuardValue.h"
#include "MonaImGui.h"
#include "Widgets/MonaImGuiPropertyTable.h"
#include "Widgets/MonaImGuiWidgets.h"
#include "Texture/Texture2D.h"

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
	auto FMaterialEditor::GetOwnedEditingObjects() const -> std::optional<std::vector<DObject*>>
	{
		auto* Source = std::visit([](const auto& Draft) -> DObject* {
			return Draft ? Draft->GetSource() : nullptr;
		}, ActiveSession);
		return IsValid(Source) ? std::vector<DObject*>{Source} : std::vector<DObject*>{};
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
		CaptureCanvasViewport();
		UnregisterUndo();
		SettingsPage = {};
		RequestDeactivate();
		ProfileSettings->Save();
		ReleaseActiveSession();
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
		return FinishPendingEdits(PropertyEditor::EEditEndReason::Cancel);
	}

	auto FMaterialEditor::OnCloseAsset(DObject&) -> void
	{
		CaptureCanvasViewport();
		ReleaseActiveSession();
		ProfileSettings->Save();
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

	auto FMaterialEditor::OnPackageReloaded(DPackage*, DPackage* Replacement) -> void
	{
		const TStrongObjectPtr<DObject> Source(GetActiveAsset());
		if (!Source || Source->GetPackage() != Replacement) return;
		if (ResetSession(*Source) && GetActiveAsset() == Source.Get()) OnActivateAsset(*Source);
	}

	auto FMaterialEditor::OnRequestCloseAsset(DObject& Asset) -> bool
	{
		return !bExecutingApply && FBaseAssetToolkit::OnRequestCloseAsset(Asset);
	}

	auto FMaterialEditor::NeedsCloseConfirmation(const DObject&) const -> bool
	{
		return !IsReadOnly() && HasUnappliedChanges();
	}

	auto FMaterialEditor::ApplyBeforeClose(DObject& Asset) -> bool
	{
		return GetActiveAsset() == &Asset && ApplyWorkingCopy();
	}

	auto FMaterialEditor::PrepareToDiscardDraft(DObject& Asset) -> bool
	{
		if (GetActiveAsset() != &Asset) return false;
		if (bExecutingApply)
		{
			SetError("Material publication is in progress.");
			return false;
		}
		if (RequestDeactivate()) return true;
		SetError("Finish the active edit before closing the editor.");
		return false;
	}

	auto FMaterialEditor::OnIsAssetDirty(const DObject& Object) const -> bool
	{
		return HasUnappliedChanges() || EditorSession.IsDirty(&Object);
	}

	auto FMaterialEditor::OnCanSaveAsset(const DObject& Object) const -> bool
	{
		return EditorSession.CanSave(&Object);
	}

	auto FMaterialEditor::OnDrawToolkit(bool bActive) -> bool
	{
		if (IsFunctionEditor()) return DrawFunction(bActive);
		if (!bActive) RequestDeactivate();
		const auto Session = GetMaterialSession();
		if (Session && !IsValid(Session->GetSource()))
		{
			CloseWindow(EAssetEditorCloseReason::AssetUnloadingOrInvalid);
			return false;
		}
		if (!IsEditorOpen() || !Session || Session != GetMaterialSession() || !GetActiveMaterial()) return false;
		return DrawAssetTabs(Workspace::RootKey,
			[&](DObject& Source) {
				if (Session == GetMaterialSession()) DrawMaterialView(Source.GetObjectPath(), Session->GetWorkingMaterial());
			},
			[&](DObject&, bool bVisible) {
				if (bVisible) return;
				RequestDeactivate();
				if (Session->Preview) Session->Preview->SetVisible(false);
				const auto DockType = Workspace::MakeDockType(GetPresentationRootKey(Workspace::EditorViewLayoutSlot));
				if (ImGui::DockBuilderGetNode(TabLayout::MakeDockSpaceId(DockType, Workspace::LayoutVersion)))
					TabLayout::SubmitDockSpace(DockType, Workspace::LayoutVersion,
						{0.0f, 0.0f}, ImGuiDockNodeFlags_KeepAliveOnly);
			});
	}

	auto FMaterialEditor::ResetLayout() -> void
	{
		if (IsFunctionEditor()) { ResetFunctionLayout(); return; }
		ProfileSettings->bPreviewVisible = true;
		ProfileSettings->bDetailsVisible = true;
		ProfileSettings->bParametersVisible = true;
		ProfileSettings->bDiagnosticsVisible = false;
		bPendingLayoutReset = true;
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
		const bool bReady = FinishPendingEdits(PropertyEditor::EEditEndReason::Commit);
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

	auto FMaterialEditor::DrawMaterialView(std::string_view Resource, DMaterialInterface* Material) -> void
	{
		const auto Session = GetMaterialSession();
		DrawToolbar(Material);
		if (!IsEditorOpen() || GetMaterialSession() != Session) return;
		ImGui::Spacing();

		DrawDockLayout(Resource, Material);
		if (!IsEditorOpen() || GetMaterialSession() != Session) return;
		PropertyView.EndInteractionFrame(MakePropertyViewContext());
		if (Session && Session->Canvas && GetMaterialSession() == Session) Session->Canvas->EndEditFrame();

		MonaImGui::ErrorDialog("Material Editor Error", ErrorMessage);
	}

	auto FMaterialEditor::DrawToolbar(DMaterialInterface* Material) -> void
	{
		if (ImGui::Button("Save")) SaveCurrent();
		if (!IsEditorOpen()) return;
		ImGui::SameLine();
		if (Material)
		{
			if (auto* Base = Cast<DMaterial>(Material))
			{
				const auto Session = GetMaterialSession();
				if (Session)
				{
					ImGui::BeginDisabled(!Session->HasUnappliedChanges());
					const bool bApply = ImGui::Button("Apply");
					ImGui::EndDisabled();
					if (ImGui::IsItemHovered()) ImGui::SetTooltip("Wait for the draft to compile if needed, then apply it to the source material and scene.");
					if (bApply)
					{
						ApplyWorkingCopy();
						if (!IsEditorOpen() || GetMaterialSession() != Session) return;
					}
					ImGui::SameLine();
				}
				if (ImGui::Button("Compile") && FinishPendingEdits(PropertyEditor::EEditEndReason::Commit)) Base->CompileEdits();
			}
			const FMaterialResourceStatus& Status = Material->GetMaterialResourceStatus();
			const bool bPending = Status.State == EMaterialResourceState::Preparing || Material->HasScheduledEdits();
			if (bPending)
			{
				ImGui::SameLine();
				if (ImGui::Button("Cancel Compile"))
				{
					FObjectCacheContext Context;
					for (auto* Owner : Context.GetMaterialsAffectedByMaterial(Material))
						if (IsValid(Owner))
							Owner->CancelEditCompilation();
				}
			}
			if (Status.State == EMaterialResourceState::Preparing)
			{
				ImGui::SameLine();
				ImGui::TextDisabled("Compiling material...");
			}
			const auto* Source = GetMaterialSession() ? GetMaterialSession()->GetSource() : nullptr;
			if (Source && Source != Material && Source->GetMaterialResourceStatus().State == EMaterialResourceState::Preparing)
			{
				ImGui::SameLine();
				ImGui::TextDisabled("Compiling scene material...");
			}
		}
		ImGui::SameLine();
		if (ImGui::Button("Window")) ImGui::OpenPopup("MaterialWindows");
		if (ImGui::BeginPopup("MaterialWindows"))
		{
			ImGui::MenuItem("Preview", nullptr, &ProfileSettings->bPreviewVisible);
			ImGui::MenuItem("Details", nullptr, &ProfileSettings->bDetailsVisible);
			ImGui::MenuItem("Parameters", nullptr, &ProfileSettings->bParametersVisible);
			ImGui::MenuItem("Diagnostics", nullptr, &ProfileSettings->bDiagnosticsVisible);
			ImGui::Separator();
			if (ImGui::MenuItem("Reset Layout")) ResetLayout();
			ImGui::Separator();
			if (ImGui::MenuItem("Material Editor Preferences..."))
				FEditorSettingsRegistry::Get().RequestOpen(GetPreferencesPageId());
			ImGui::EndPopup();
		}
		DrawDraftActions();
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

	auto FMaterialEditor::DrawDraftActions() -> void
	{
		auto* Source = GetActiveAsset();
		if (!Source || IsReadOnly()) return;
		const bool bHasDraft = HasUnappliedChanges();
		ImGui::BeginDisabled(!bHasDraft);
		const bool bDiscard = ImGui::Button("Discard Draft");
		ImGui::EndDisabled();
		if (bDiscard)
		{
			DiscardAsset(*Source);
			return;
		}

		auto* Package = Source->GetPackage();
		ImGui::SameLine();
		ImGui::BeginDisabled(bHasDraft || !Package || Package->IsNewlyCreated());
		const bool bReload = ImGui::Button("Reload from Disk");
		if (bHasDraft && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
			ImGui::SetTooltip("Apply or discard the draft before reloading.");
		ImGui::EndDisabled();
		if (bReload)
		{
			RequestReload();
			return;
		}

		if (bHasDraft)
		{
			ImGui::SameLine();
			ImGui::TextDisabled("Draft needs Apply");
		}
		if (EditorSession.IsDirty(Source))
		{
			ImGui::SameLine();
			ImGui::TextDisabled("Source package needs Save");
		}
	}

	auto FMaterialEditor::DrawDockLayout(
		std::string_view Resource, DMaterialInterface* Material) -> void
	{
		const auto Session = GetMaterialSession();
		const auto IsCurrent = [&] { return IsEditorOpen() && GetMaterialSession() == Session; };
		const auto DockType = Workspace::MakeDockType(GetPresentationRootKey(Workspace::EditorViewLayoutSlot));
		static constexpr std::string_view PanelIds[]{"Graph", "Preview", "Details", "Parameters", "Diagnostics"};
		RestoreDockLayout(Workspace::EditorViewLayoutSlot, DockType, Workspace::LayoutVersion, PanelIds);
		const ImGuiID DockSpaceId = TabLayout::MakeDockSpaceId(DockType, Workspace::LayoutVersion);
		const ImVec2 Size = ImGui::GetContentRegionAvail();
		if (Size.x <= 0.0f || Size.y <= 0.0f) return;
		const bool bReset = std::exchange(bPendingLayoutReset, false);
		if (!ImGui::DockBuilderGetNode(DockSpaceId) || bReset)
			Workspace::BuildDefaultLayout(DockType, Size);
		TabLayout::SubmitDockSpace(DockType, Workspace::LayoutVersion, Size);

		const auto BeginPanel = [&](const char* Label, const char* Key, bool* Open = nullptr) {
			return TabLayout::BeginDockablePanel(
				DockType, Label, Key, Open, ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings);
		};
		if (BeginPanel("Material Graph", "Graph")) DrawGraphPanel(Resource, 0.0f);
		ImGui::End();
		if (!IsCurrent()) return;
		if (ProfileSettings->bPreviewVisible)
		{
			const bool bPreviewShown = BeginPanel("Preview", "Preview", &ProfileSettings->bPreviewVisible);
			if (bPreviewShown) DrawPreviewPanel(Material, 0.0f);
			else if (const auto Preview = Session->Preview)
				Preview->SetVisible(false);
			ImGui::End();
		}
		else if (const auto Preview = Session->Preview)
			Preview->SetVisible(false);
		if (!IsCurrent()) return;
		if (ProfileSettings->bDetailsVisible)
		{
			if (BeginPanel("Details", "Details", &ProfileSettings->bDetailsVisible))
				DrawDetailsPanel(Resource, Material);
			ImGui::End();
		}
		if (!IsCurrent()) return;
		if (ProfileSettings->bParametersVisible)
		{
			if (BeginPanel("Parameters", "Parameters", &ProfileSettings->bParametersVisible))
				DrawParametersPanel(Resource, Material);
			ImGui::End();
		}
		if (!IsCurrent()) return;
		if (ProfileSettings->bDiagnosticsVisible)
		{
			if (BeginPanel("Diagnostics", "Diagnostics", &ProfileSettings->bDiagnosticsVisible))
				DrawMaterialCompileStatus(Material, Session->GetSource(),
					[this](const auto& Diagnostic) { NavigateToFunctionNode(*this, Diagnostic.FunctionAssetPath, Diagnostic.NodeId); },
					[&](const auto& Diagnostic) {
						if (!IsCurrent()) return;
						GetOrCreateCanvas().SelectAndFrameDiagnostic(Diagnostic);
						const auto GraphName = TabLayout::MakePanelWindowName("Material Graph", DockType, "Graph");
						ImGui::SetWindowFocus(GraphName.c_str());
					});
			ImGui::End();
		}
		if (IsCurrent()) SaveDockLayout(Workspace::EditorViewLayoutSlot, DockType, Workspace::LayoutVersion, PanelIds);
	}

	auto FMaterialEditor::DrawPreviewPanel(DMaterialInterface* Material, float Height) -> void
	{
		auto& Preview = GetMaterialSession()->Preview;
		if (Preview == nullptr) Preview = std::make_shared<FMaterialPreview>(GetWindowId());
		// A close callback may release the toolkit's preview while this draw unwinds.
		const auto DrawingPreview = Preview;
		const auto* Canvas = GetMaterialSession()->Canvas.get();
		if (Canvas && Canvas->IsMaterialRootSelected())
			DrawingPreview->DrawRootInputs(Material, Height, Canvas->GetRootInputDraft());
		else
			DrawingPreview->Draw(Material, Height);
	}

	auto FMaterialEditor::DrawGraphPanel(std::string_view Resource, float Height) -> void
	{
		if (!EditorSession.GetEditor())
		{
			ImGui::TextDisabled("Material graph transactions are unavailable.");
			return;
		}
		FMaterialGraphCanvas& Canvas = GetOrCreateCanvas();
		Canvas.Draw(*EditorSession.GetEditor()->GetTransactor(), Height);
		const auto [Zoom, Pan] = Canvas.GetViewport();
		ProfileSettings->SetViewport(Resource, {.Zoom = Zoom, .Pan = Pan});
	}

	auto FMaterialEditor::DrawSelectedFunction(const FMaterialGraphCanvas& Canvas, DMaterial& Base) -> void
	{
		if (!Canvas.HasSelection()) return;
		for (const auto& Expression : Base.GetExpressionCollection().Expressions)
			if (const auto* Call = Cast<DMaterialExpressionFunctionCall>(Expression.Get());
				Call && Canvas.IsNodeSelected(Call->Id) && Call->Function.IsValid())
			{
				ImGui::PushID(Call->Id.ToString().c_str());
				if (ImGui::Button("Open Function")) OpenReferencedMaterialAsset(*this, Call->Function->GetObjectPath(),
					Call->Function->GetClass()->GetQualifiedName().ToString());
				ImGui::PopID();
			}
	}

	auto FMaterialEditor::DrawParametersPanel(
		std::string_view Resource, DMaterialInterface* Material) -> void
	{
		auto* Base = Cast<DMaterial>(Material);
		if (!Base || !EditorSession.GetEditor() || !EditorSession.GetEditor()->GetTransactor()) return;
		auto& Search = ParameterSearchText;
		ImGui::SetNextItemWidth(-1);
		ImGui::InputTextWithHint("##ParameterSearch", "Search parameters...", Search.data(), Search.size());
		const ImGuiTextFilter Filter(Search.data());
		// Include disconnected owners; the instance model intentionally filters by reachability.
		std::vector<FMaterialParameterPanelEntry> Entries;
		for (const auto& Definition : Base->GetParameterDefinitions())
		{
			const auto Searchable = std::format("{} {} {}", Definition.Name,
				Definition.DisplayName, Definition.GroupName);
			if (Filter.PassFilter(Searchable.c_str())) Entries.push_back({.Definition = Definition});
		}
		std::ranges::sort(Entries, [](const auto& A, const auto& B) {
			if (A.Definition->SortOrder != B.Definition->SortOrder)
				return A.Definition->SortOrder < B.Definition->SortOrder;
			return A.Definition->Name.ToString() < B.Definition->Name.ToString();
		});
		if (Entries.empty())
		{
			ImGui::TextDisabled(Base->GetParameterDefinitions().empty()
				? "Add parameter nodes in the graph to get started." : "No matching parameters.");
			return;
		}
		FMaterialParameterGroup Root;
		for (size_t Index = 0; Index < Entries.size(); ++Index)
			AddParameterToGroupTree(Root, Entries[Index], Index);
		auto& Canvas = GetOrCreateCanvas();
		bool bSubmitted = false;
		const auto Submit = [&](const FMaterialGraphCommandResult& Result) {
			bSubmitted = true;
			if (!Result) SetError(FormatMaterialGraphCommandResult(Result));
		};
		const auto DrawEntry = [&](FMaterialParameterDefinition Parameter) {
			std::vector<FGuid> NodeIds;
			for (const auto& Expression : Base->GetExpressionCollection().Expressions)
				if (const auto* Owner = Cast<DMaterialExpressionParameter>(Expression.Get());
					Owner && Owner->Metadata.Id == Parameter.Id) NodeIds.push_back(Owner->Id);
			if (NodeIds.empty()) return;
			ImGui::PushID(Parameter.Id.ToString().c_str());
			const bool bSelected = std::ranges::any_of(NodeIds,
				[&](const FGuid& Id) { return Canvas.IsNodeSelected(Id); });
			const auto Flags = ImGuiTreeNodeFlags_SpanAvailWidth | ImGuiTreeNodeFlags_OpenOnArrow
				| (bSelected ? ImGuiTreeNodeFlags_Selected : ImGuiTreeNodeFlags_None);
			const bool bOpen = ImGui::TreeNodeEx("Parameter", Flags, "%s", Parameter.Name.ToString().c_str());
			if (ImGui::IsItemClicked() && !ImGui::IsItemToggledOpen())
				Canvas.SelectAndFrame(NodeIds.front());
			if (bOpen)
			{
				const auto Commit = [&]() {
					const auto& Expressions = Base->GetExpressionCollection().Expressions;
					const auto It = std::ranges::find(Expressions, NodeIds.front(), [](const auto& E) { return E->Id; });
					if (It == Expressions.end()) return;
					if (const auto* Expression = Cast<DMaterialExpressionParameter>(It->Get()))
						Submit(Canvas.ReplaceParameterDefinition(*Expression, Parameter));
				};
				if (MonaImGui::PropertyEdit::BeginTable("ParameterMetadata", DetailsStyle::MakeTableConfig()))
				{
					using EField = FMaterialGraphCanvas::EParameterTextField;
					Canvas.DrawParameterText("Name", EField::Name, Parameter.Id, Parameter.Name.ToString());
					if (ImGui::IsItemHovered()) ImGui::SetTooltip("Rename all references while preserving material instance overrides.");
					Canvas.DrawParameterText("Display name", EField::DisplayName, Parameter.Id, Parameter.DisplayName);
					Canvas.DrawParameterText("Group", EField::Group, Parameter.Id, Parameter.GroupName.ToString());
					int SortOrder = Parameter.SortOrder;
					if (!bSubmitted && DetailsStyle::EditRow("Order", [&] {
						return ImGui::InputInt("##Value", &SortOrder, 0, 0) && DetailsStyle::NumericInputFinished();
					}))
					{
						Parameter.SortOrder = SortOrder;
						Commit();
					}
					constexpr std::array Presentations{"Default", "Drag", "Integer", "Color", "Asset picker"};
					const auto PresentationIndex = static_cast<size_t>(Parameter.Presentation);
					MonaImGui::PropertyEdit::BeginRow("Presentation");
					if (!bSubmitted && ImGui::BeginCombo("##Presentation", PresentationIndex < Presentations.size()
						? Presentations[PresentationIndex] : "Unknown"))
					{
						for (size_t Index = 0; Index < Presentations.size(); ++Index)
						{
							auto Option = Parameter;
							Option.Presentation = static_cast<EMaterialParameterPresentation>(Index);
							if (FMaterialParameterPanelModel::SelectControl(Option) == EMaterialParameterControlKind::Unsupported) continue;
							if (ImGui::Selectable(Presentations[Index], Index == PresentationIndex))
							{
								Parameter.Presentation = Option.Presentation;
								Commit();
								break;
							}
						}
						ImGui::EndCombo();
					}
					MonaImGui::PropertyEdit::EndRow();
					if (!bSubmitted && Parameter.Type == EMaterialParameterType::Scalar)
					{
						if (DetailsStyle::EditRow("Range hint", [&] { return ImGui::Checkbox("##Value", &Parameter.bHasRange); })) Commit();
						if (!bSubmitted && Parameter.bHasRange)
						{
							float Range[]{Parameter.MinimumValue, Parameter.MaximumValue};
							if (DetailsStyle::EditRow("Min / Max", [&] {
								return ImGui::InputFloat2("##Value", Range, "%.4g") && DetailsStyle::NumericInputFinished();
							}))
							{
								Parameter.MinimumValue = Range[0]; Parameter.MaximumValue = Range[1]; Commit();
							}
						}
					}
					if (!bSubmitted) Canvas.DrawParameterValue(Parameter);
					MonaImGui::PropertyEdit::EndTable();
				}
				if (NodeIds.size() > 1)
				{
					ImGui::TextDisabled("Used by %zu nodes", NodeIds.size());
					for (size_t Index = 0; Index < NodeIds.size(); ++Index)
						if (ImGui::SmallButton(std::format("Locate node {}", Index + 1).c_str())) Canvas.SelectAndFrame(NodeIds[Index]);
				}
				ImGui::TreePop();
			}
			ImGui::PopID();
		};
		const auto DrawGroup = [&](const auto& Self, const FMaterialParameterGroup& Group) -> void {
			for (const auto& Child : Group.Children)
			{
				if (bSubmitted) break;
				if (ImGui::TreeNodeEx(Child.Path.c_str(), ImGuiTreeNodeFlags_DefaultOpen, "%s", Child.Label.c_str()))
				{
					Self(Self, Child);
					ImGui::TreePop();
				}
			}
			for (const size_t Index : Group.EntryIndices)
			{
				if (bSubmitted) break;
				DrawEntry(*Entries[Index].Definition);
			}
		};
		DrawGroup(DrawGroup, Root);
	}

	auto FMaterialEditor::DrawDetailsPanel(
		std::string_view Resource, DMaterialInterface* Material) -> void
	{
		auto* BaseMaterial = Cast<DMaterial>(Material);
		if (!BaseMaterial) return;
		auto& Canvas = GetOrCreateCanvas();
		const bool bShowMaterialDetails = !Canvas.HasSelection() || Canvas.IsMaterialRootSelected();
		if (bShowMaterialDetails)
		{
			ImGui::PushTextWrapPos(0.0f);
			MonaImGui::TextName(Material->GetFName());
			ImGui::PopTextWrapPos();
			if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", Resource.data());
			ImGui::TextDisabled("%s", BaseMaterial->GetDomain() == EMaterialDomain::PostProcess ? "PostProcess Material" : "Surface Material");
			ImGui::Spacing();
		}
		if (bShowMaterialDetails
			&& MonaImGui::PropertyEdit::BeginTable("SurfaceProperties", DetailsStyle::MakeTableConfig()))
		{
			ImGui::BeginDisabled(!BaseMaterial->CanEditMaterialAttributesMode());
			bool bAttributes = BaseMaterial->UsesMaterialAttributes();
			if (DetailsStyle::EditRow("Use material attributes", [&] { return ImGui::Checkbox("##Value", &bAttributes); }))
			{
				const auto Result = MaterialEditing::SetUseMaterialAttributes(*BaseMaterial, bAttributes);
				if (!Result) SetError(FormatMaterialGraphCommandResult(Result));
			}
			if (ImGui::IsItemHovered()) ImGui::SetTooltip("Switch output inputs. Both modes retain their connections. Only the selected mode is used.");
			ImGui::EndDisabled();
			FMaterialConfiguration Configuration{BaseMaterial->GetDomain(), BaseMaterial->GetStaticProperties()};
			int Domain = static_cast<int>(Configuration.Domain);
			bool bChanged = DetailsStyle::EditRow("Domain", [&] { return ImGui::Combo("##Value", &Domain, "Surface\0PostProcess\0"); });
			Configuration.Domain = static_cast<EMaterialDomain>(Domain);
			if (bChanged && Configuration.Domain == EMaterialDomain::PostProcess)
			{
				Configuration.Properties.ShadingModel = EMaterialShadingModel::Unlit;
				Configuration.Properties.BlendMode = EMaterialBlendMode::Opaque;
				Configuration.Properties.DepthWritePolicy = EMaterialDepthWritePolicy::Disabled;
			}
			auto& Properties = Configuration.Properties;
			if (Configuration.Domain == EMaterialDomain::PostProcess)
			{
				using L = EBlendableLocation;
				constexpr std::array Locations{L::BL_SceneColorBeforeBloom, L::BL_ReplacingTonemapper, L::BL_SceneColorAfterTonemapping};
				const auto It = std::ranges::find(Locations, Properties.BlendableLocation);
				int Index = It == Locations.end() ? -1 : int(It - Locations.begin());
				bChanged |= DetailsStyle::EditRow("Blendable Location", [&] {
					if (!ImGui::Combo("##Value", &Index, "Before Bloom\0Replacing Tonemapper\0After Tonemapping\0")) return false;
					Properties.BlendableLocation = Locations[Index];
					return true;
				});
				if (Index < 0) ImGui::TextDisabled("Unsupported location. Select an available pass to preview.");
				bChanged |= DetailsStyle::EditRow("Blendable Priority", [&] {
					return ImGui::InputInt("##Value", &Properties.BlendablePriority);
				});
				bChanged |= DetailsStyle::EditRow("Is Blendable", [&] {
					return ImGui::Checkbox("##Value", &Properties.bIsBlendable);
				});
				bChanged |= DetailsStyle::EditRow("Output Alpha", [&] {
					return ImGui::Checkbox("##Value", &Properties.bBlendableOutputAlpha);
				});
				Properties.bIsSky = false;
			}
			else
			{
				int Shading = static_cast<int>(Properties.ShadingModel);
				int Blend = static_cast<int>(Properties.BlendMode);
				int Depth = static_cast<int>(Properties.DepthWritePolicy);
				bChanged |= DetailsStyle::EditRow("Shading", [&] { return ImGui::Combo("##Value", &Shading, "DefaultLit\0Unlit\0ClearCoat\0Single Layer Water\0"); });
				bChanged |= DetailsStyle::EditRow("Blend", [&] { return ImGui::Combo("##Value", &Blend, "Opaque\0Masked\0Translucent\0"); });
				Properties.ShadingModel = static_cast<EMaterialShadingModel>(Shading);
				Properties.BlendMode = static_cast<EMaterialBlendMode>(Blend);
				if (Properties.ShadingModel == EMaterialShadingModel::SingleLayerWater)
				{
					int Refraction = static_cast<int>(Properties.RefractionMethod);
					bChanged |= DetailsStyle::EditRow("Refraction", [&] {
						return ImGui::Combo("##Value", &Refraction, "None\0Index of Refraction\0Index of Refraction from F0\0Pixel Normal Offset\0");
					});
					Properties.RefractionMethod = static_cast<EMaterialRefractionMethod>(Refraction);
					if (Properties.RefractionMethod != EMaterialRefractionMethod::None)
						bChanged |= DetailsStyle::EditRow("Refraction depth bias (m)", [&] {
							return ImGui::InputFloat("##Value", &Properties.RefractionDepthBias, 0, 0, "%.3f", ImGuiInputTextFlags_EnterReturnsTrue);
						});
				}
				if (Properties.BlendMode == EMaterialBlendMode::Masked)
				{
					float Threshold = Properties.OpacityMaskThreshold;
					if (DetailsStyle::EditRow("Mask cutoff", [&] {
						return ImGui::InputFloat("##Value", &Threshold, 0, 0, "%.3f") && DetailsStyle::NumericInputFinished();
					}))
					{
						Properties.OpacityMaskThreshold = Threshold;
						bChanged = true;
					}
				}
				if (Configuration.Domain == EMaterialDomain::Surface && Properties.ShadingModel == EMaterialShadingModel::Unlit && Properties.BlendMode == EMaterialBlendMode::Opaque)
					bChanged |= DetailsStyle::EditRow("Is Sky", [&] { return ImGui::Checkbox("##Value", &Properties.bIsSky); });
				else
					Properties.bIsSky = false;
				bChanged |= DetailsStyle::EditRow("Two sided", [&] { return ImGui::Checkbox("##Value", &Properties.bTwoSided); });
				bChanged |= DetailsStyle::EditRow("Depth write", [&] { return ImGui::Combo("##Value", &Depth, "Automatic\0Enabled\0Disabled\0"); });
				Properties.DepthWritePolicy = static_cast<EMaterialDepthWritePolicy>(Depth);
			}
			MonaImGui::PropertyEdit::EndTable();
			if (bChanged)
			{
				const auto Result = MaterialEditing::SetConfiguration(*BaseMaterial, Configuration);
				if (!Result) SetError(FormatMaterialGraphCommandResult(Result));
			}
		}
		if (EditorSession.GetEditor() && EditorSession.GetEditor()->GetTransactor())
		{
			DrawSelectedFunction(Canvas, *BaseMaterial);
			if (GetActiveMaterial() == Material && IsEditorOpen())
				Canvas.DrawSelectionDetails();
		}
	}

	auto FMaterialEditor::FinishPendingEdits(PropertyEditor::EEditEndReason Reason) -> bool
	{
		const auto FinishCanvas = [Reason](FMaterialGraphCanvas& Canvas) {
			return Reason == PropertyEditor::EEditEndReason::Commit ? Canvas.CommitPendingEdits() : Canvas.CancelPendingEdits();
		};
		if (IsFunctionEditor())
		{
			const auto Session = GetFunctionSession();
			return !Session || (!Session->IsPublishing() && FinishCanvas(*Session->Canvas));
		}
		const auto Session = GetMaterialSession();
		const FPropertyViewContext Context = MakePropertyViewContext();
		if (!PropertyView.FinishActiveEdit(&Context, Reason) || Session != GetMaterialSession()) return false;
		return !Session || !Session->Canvas || FinishCanvas(*Session->Canvas);
	}

	auto FMaterialEditor::MakePropertyViewContext() -> FPropertyViewContext
	{
		return {
			.ReportError = [this](std::string Error) { SetError(std::move(Error)); },
		};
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
					.OpenFunction = [this](std::string_view Path) { OpenReferencedMaterialAsset(*this, Path, DMaterialFunction::StaticClass()->GetQualifiedName().ToString()); },
					.RootInputCommitted = [Session = std::weak_ptr(Draft)](uint64 PreviousRevision) {
						if (const auto PreviewSession = Session.lock(); PreviewSession && PreviewSession->Preview)
							PreviewSession->Preview->OnRootInputCommitted(PreviousRevision, PreviewSession->GetWorkingMaterial()->GetMaterialContentRevision());
					}});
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
		FBaseAssetToolkit::PostInitAssetEditor();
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
	auto FMaterialEditor::OnClose() -> void
	{
		RequestDeactivate();
		UnregisterUndo();
		SettingsPage = {};
		CaptureCanvasViewport();
		ProfileSettings->Save();
		ReleaseActiveSession();
		FBaseAssetToolkit::OnClose();
	}
	auto FMaterialEditor::GetPreferencesPageId() const -> std::string
	{
		const auto* Owner = GetOwningAssetEditor();
		return Owner ? "editor.material." + FXxHash128::HashBuffer(GetPresentationRootKey("MaterialEditor")).ToString() : "editor.material";
	}

}
