#include "FMaterialEditor.h"
#include "MaterialEditorUI.h"
#include "Materials/MaterialExpressionFunctionCall.h"
#include "Materials/MaterialExpressionFunctionIO.h"
#include "MaterialFunctionEditingSession.h"
#include "Widgets/MaterialEditingSession.h"
#include "MaterialGraph.h"
#include "Misc/UnifiedError.h"
#include "Materials/Material.h"
#include "ThirdParty/ImGui/imgui_internal.h"
#include "DObject/Class.h"
#include "DObject/Archive.h"
#include "Settings/MaterialEditorProfileSettings.h"
#include "Widgets/MaterialFunctionCallPicker.h"
#include "Graph/MaterialGraphCanvas.h"
#include "Graph/MaterialGraphValueTypes.h"
#include "Workspace/MaterialEditorWorkspace.h"
#include "Asset/Asset.h"
#include "DObject/Package.h"
#include "DObject/StrongObjectPtr.h"
#include "Asset/AssetPicker.h"
#include "Editor/EditorEngine.h"
#include "Transactions/Transaction.h"
#include "Transactions/Transactor.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "Toolkits/AssetEditor.h"

namespace Durin::MaterialEditor
{
	FMaterialFunctionEditingSession::FMaterialFunctionEditingSession() = default;

	FMaterialFunctionEditingSession::~FMaterialFunctionEditingSession() = default;


	auto FMaterialEditor::SaveFunctionViewport() -> void
	{
		if (const auto* Source = FunctionSession ? FunctionSession->GetSource() : nullptr)
		{
			const auto [Zoom, Pan] = FunctionSession->Canvas->GetViewport();
			ProfileSettings->SetViewport(Source->GetObjectPath(), {.Zoom = Zoom, .Pan = Pan});
		}
		ProfileSettings->Save();
	}

	auto FMaterialEditor::ReleaseFunctionSession() -> void
	{
		if (auto Session = std::exchange(FunctionSession, {})) Session->Preview.Retire();
	}

	auto FMaterialEditor::RegisterUndo() -> void
	{
		if (UndoHandle.IsValid() || !EditorSession.GetEditor()) return;
		auto* Transactions = EditorSession.GetEditor()->GetTransactor();
		const auto Listener = [Weak = weak_from_this()](const FTransactionContext& Context, bool bSucceeded) {
			if (auto Owner = std::dynamic_pointer_cast<FMaterialEditor>(Weak.lock()); bSucceeded && Owner && Owner->IsEditorOpen())
				Owner->HandleTransaction(Context);
		};
		UndoHandle = Transactions->OnUndo().AddLambda(Listener);
		RedoHandle = Transactions->OnRedo().AddLambda(Listener);
	}

	auto FMaterialEditor::UnregisterUndo() -> void
	{
		if (UndoHandle.IsValid() && EditorSession.GetEditor())
		{
			auto* Transactions = EditorSession.GetEditor()->GetTransactor();
			Transactions->OnUndo().Remove(UndoHandle);
			Transactions->OnRedo().Remove(RedoHandle);
		}
		UndoHandle.Reset();
		RedoHandle.Reset();
	}

	auto FMaterialEditor::HandleTransaction(const FTransactionContext& Context) -> void
	{
		auto* Transactions = EditorSession.GetEditor()->GetTransactor();
		const auto Index = Transactions->FindTransactionIndex(Context.TransactionId);
		if (Index == INDEX_NONE) return;
		const auto* Entry = Transactions->GetTransaction(Index);
		const auto Function = FunctionSession;
		const auto Material = EditingSession;
		auto* Working = Function ? static_cast<DObject*>(Function->Function())
			: Material ? Material->GetWorkingMaterial() : nullptr;
		if (!Working || !Entry || !std::ranges::contains(Entry->GetAffectedPackages(), Working->GetPackage())) return;

		const auto& Graph = Function ? Function->Graph : Material->Graph;
		if (Graph) Graph->LinkGraphNodesFromMaterial();
	}

	auto FMaterialEditor::ResetFunctionSession(DMaterialFunction& Source) -> bool
	{
		const auto Previous = FunctionSession;
		if (Previous && Previous->IsPublishing()) { SetError("Function publication is in progress."); return false; }
		if (!RequestDeactivate() || FunctionSession != Previous) return false;
		if (Previous)
		{
			const auto [Zoom, Pan] = Previous->Canvas->GetViewport();
			ProfileSettings->SetViewport(Source.GetObjectPath(), {.Zoom = Zoom, .Pan = Pan});
		}
		auto Session = std::make_shared<FMaterialFunctionEditingSession>();
		std::string Error;
		if (!Session->Initialize(Source, Error))
		{ SetError(std::move(Error)); return false; }
		auto* Function = Session->Function();
		Session->Canvas = std::make_unique<FMaterialGraphCanvas>(*Session->Graph,
			FMaterialGraphEditorServices{
				.ReportError = [this](std::string Message) { ErrorMessage = std::move(Message); },
				.OpenFunction = [this](std::string_view Path) { OpenReferencedMaterialAsset(*this, Path, DMaterialFunction::StaticClass()->GetQualifiedName().ToString()); }});
		if (const auto* State = ProfileSettings->FindViewport(Source.GetObjectPath()))
			Session->Canvas->SetViewport(State->Zoom, State->Pan);
		if (auto Initialized = Session->Preview.Initialize(*Function, GetWindowId()); !Initialized)
		{
			SetError(std::move(Initialized.error()));
			return false;
		}
		if (FunctionSession != Previous || IsClosed()) return false;
		ReleaseFunctionSession();
		FunctionSession = std::move(Session);
		return true;
	}

	auto FMaterialEditor::CancelFunctionInteractions() -> bool
	{
		const auto Session = FunctionSession;
		return !Session || (!Session->IsPublishing() && Session->Canvas->CancelInteraction());
	}

	auto FMaterialEditor::ResetFunctionLayout() -> void
	{
		ProfileSettings->bPreviewVisible = true;
		ProfileSettings->bDetailsVisible = true;
		ProfileSettings->bParametersVisible = true;
		bPendingLayoutReset = true;
	}

	auto FMaterialEditor::NavigateToNode(const FGuid& NodeId) -> bool
	{
		const auto Session = FunctionSession;
		if (!IsEditorOpen() || !Session || !Session->Function()) return false;
		const auto& Nodes = Session->Function()->GetExpressionCollection().Expressions;
		return std::ranges::any_of(Nodes, [&](const auto& Node) { return Node->Id == NodeId; })
			&& Session->Canvas->SelectAndFrame(NodeId);
	}

	auto FMaterialEditor::DrawFunction(bool bActive) -> bool
	{
		if (!bActive) RequestDeactivate();
		const auto Session = FunctionSession;
		if (!Session) return false;
		if (!IsValid(Session->GetSource()))
		{
			CloseWindow(EAssetEditorCloseReason::AssetUnloadingOrInvalid);
			return false;
		}
		return DrawAssetTabs("MaterialFunctionEditor",
			[&](DObject& Source) {
				if (FunctionSession == Session && Session->Function()) DrawMaterialFunctionView(Source.GetObjectPath(), *Session);
			},
			[&](DObject&, bool Visible) {
				if (!Visible)
				{
					Session->Preview.SetVisible(false);
					const auto DockType = Workspace::MakeDockType(GetPresentationRootKey(Workspace::EditorViewLayoutSlot));
					if (ImGui::DockBuilderGetNode(TabLayout::MakeDockSpaceId(DockType, Workspace::FunctionLayoutVersion)))
						TabLayout::SubmitDockSpace(DockType, Workspace::FunctionLayoutVersion,
							{0.0f, 0.0f}, ImGuiDockNodeFlags_KeepAliveOnly);
				}
			});
	}

	auto FMaterialEditor::DrawInputs(FMaterialFunctionEditingSession& Session) -> void
	{
		auto& Function = *Session.Function();
		auto Signature = Function.GetFunctionSignature();
		std::ranges::stable_sort(Signature.Inputs, {}, &FMaterialFunctionPort::DisplayOrder);
		if (ImGui::Button("New Input"))
		{
			FMaterialFunctionPort Port;
			Port.Name = "Input";
			for (uint32 Suffix = 1; std::ranges::any_of(Signature.Inputs,
				[&](const auto& Input) { return Input.Name == Port.Name; }); ++Suffix)
				Port.Name = std::format("Input{}", Suffix);
			Port.Default.Kind = EMaterialFunctionDefaultKind::Numeric;
			const auto Result = Session.Graph->AddPort(false, Port, {}, 0, static_cast<int32>(Signature.Inputs.size()) * 120);
			if (!Result) ErrorMessage = FormatMaterialGraphCommandResult(Result);
			else Session.Canvas->SelectAndFrame((*Result)->GetView().Node.Id);
		}
		if (Signature.Inputs.empty()) ImGui::TextDisabled("No function inputs.");
		for (const auto& Port : Signature.Inputs)
		{
			const auto Label = std::format("{} ({})##{}", Port.Name, GetProgramTypeName(Port.Type), Port.Id.ToString());
			for (const auto& Expression : Function.GetExpressionCollection().Expressions)
				if (const auto* Input = Cast<DMaterialExpressionFunctionInput>(Expression.Get()); Input && Input->Port.Id == Port.Id)
				{
					if (ImGui::Selectable(Label.c_str(), Session.Canvas->GetSelection().contains(Input->Id)))
						Session.Canvas->SelectAndFrame(Input->Id);
					if (ImGui::IsItemHovered())
						ImGui::SetTooltip("%s", Port.bRequired ? "Required input" : DescribeFunctionDefault(Port.Default).c_str());
					break;
				}
		}
	}

	auto FMaterialEditor::DrawFunctionCallDetails(FMaterialFunctionEditingSession& Session) -> void
	{
		if (Session.Canvas->GetSelection().size() != 1) return;
		const auto* Id = std::get_if<FGuid>(&*Session.Canvas->GetSelection().begin());
		if (!Id) return;
		const auto* Node = Session.Graph->FindNode(*Id);
		const auto* Call = Node ? Cast<DMaterialExpressionFunctionCall>(Node->GetMaterialExpression()) : nullptr;
		if (!Call || !Call->Function.IsValid()) return;
		if (ImGui::Button("Open Function")) OpenReferencedMaterialAsset(*this, Call->Function->GetObjectPath(),
			Call->Function->GetClass()->GetQualifiedName().ToString());
		DrawMaterialFunctionCallInputs(*Session.Graph, *Id, ErrorMessage);
	}

	auto FMaterialEditor::DrawMaterialFunctionView(std::string_view Resource, FMaterialFunctionEditingSession& Session) -> void
	{
		auto& Function = *Session.Function();
		auto& Preview = Session.Preview;
		const auto IsCurrent = [&] { return IsEditorOpen() && FunctionSession.get() == &Session; };
		if (!EditorSession.GetEditor()) { ImGui::TextDisabled("Editor transactions are unavailable."); return; }
		if (ImGui::Button("Apply")) ApplyWorkingCopy();
		if (!IsCurrent()) return;
		ImGui::SameLine();
		if (ImGui::Button("Save")) SaveCurrent();
		if (!IsCurrent()) return;
		ImGui::SameLine();
		if (ImGui::Button("Compile Preview") && Session.Canvas->FinishDetailsEdit(false))
			Preview.RequestRefresh();
		ImGui::SameLine();
		const auto& Outputs = Function.GetFunctionSignature().Outputs;
		const auto Selected = std::ranges::find(Outputs, Preview.GetOutput(), &FMaterialFunctionPort::Id);
		const char* OutputLabel = Selected != Outputs.end() ? Selected->Name.c_str()
			: Outputs.empty() ? "No outputs" : "Choose output";
		FGuid ChosenOutput;
		ImGui::BeginDisabled(Outputs.empty());
		if (ImGui::BeginCombo("Output", OutputLabel))
		{
			for (const auto& Port : Outputs)
			{
				ImGui::PushID(Port.Id.ToString().c_str());
				if (ImGui::Selectable(Port.Name.c_str(), Port.Id == Preview.GetOutput())) ChosenOutput = Port.Id;
				ImGui::PopID();
			}
			ImGui::EndCombo();
		}
		ImGui::EndDisabled();
		if (ChosenOutput.IsValid()) Preview.SelectOutput(ChosenOutput);
		if (!IsCurrent()) return;
		ImGui::SameLine();
		if (ImGui::Button("Window")) ImGui::OpenPopup("FunctionWindows");
		if (ImGui::BeginPopup("FunctionWindows"))
		{
			ImGui::MenuItem("Preview", nullptr, &ProfileSettings->bPreviewVisible);
			ImGui::MenuItem("Details", nullptr, &ProfileSettings->bDetailsVisible);
			ImGui::MenuItem("Inputs", nullptr, &ProfileSettings->bParametersVisible);
			if (ImGui::MenuItem("Reset Layout")) ResetFunctionLayout();
			ImGui::EndPopup();
		}
		DrawDraftActions();
		if (!IsCurrent()) return;
		if (!ErrorMessage.empty()) ImGui::TextWrapped("%s", ErrorMessage.c_str());
		const auto DockType = Workspace::MakeDockType(GetPresentationRootKey(Workspace::EditorViewLayoutSlot));
		static constexpr std::string_view PanelIds[]{"Graph", "Preview", "Details", "Inputs"};
		RestoreDockLayout(Workspace::EditorViewLayoutSlot, DockType, Workspace::FunctionLayoutVersion, PanelIds);
		const auto Size = ImGui::GetContentRegionAvail();
		if (Size.x <= 0.0f || Size.y <= 0.0f)
		{
			Preview.SetVisible(false);
			Preview.Refresh();
			return;
		}
		if (bPendingLayoutReset || !ImGui::DockBuilderGetNode(TabLayout::MakeDockSpaceId(DockType, Workspace::FunctionLayoutVersion)))
		{
			Workspace::BuildDefaultLayout(DockType, Size, true);
			bPendingLayoutReset = false;
		}
		TabLayout::SubmitDockSpace(DockType, Workspace::FunctionLayoutVersion, Size);
		const auto BeginPanel = [&](const char* Label, const char* Key, bool* bOpen = nullptr) {
			return TabLayout::BeginDockablePanel(DockType, Label, Key, bOpen,
				ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings);
		};
		if (BeginPanel("Material Graph", "Graph"))
			Session.Canvas->Draw(*EditorSession.GetEditor()->GetTransactor(), 0);
		ImGui::End();
		if (!IsCurrent()) return;
		if (ProfileSettings->bDetailsVisible)
		{
			if (BeginPanel("Details", "Details", &ProfileSettings->bDetailsVisible))
			{
				Session.Canvas->DrawSelectionDetails();
				if (IsCurrent()) DrawFunctionCallDetails(Session);
			}
			ImGui::End();
			if (!IsCurrent()) return;
		}
		Session.Canvas->EndNodeLiteralFrame();
		if (!IsCurrent()) return;
		if (ProfileSettings->bParametersVisible)
		{
			if (BeginPanel("Inputs", "Inputs", &ProfileSettings->bParametersVisible)) DrawInputs(Session);
			ImGui::End();
			if (!IsCurrent()) return;
		}
		Preview.Refresh();
		if (!IsCurrent()) return;
		const bool bPreviewPanel = ProfileSettings->bPreviewVisible;
		const bool PreviewVisible = bPreviewPanel
			&& BeginPanel("Preview", "Preview", &ProfileSettings->bPreviewVisible);
		Preview.SetVisible(PreviewVisible);
		std::optional<std::pair<std::string, FGuid>> Navigation;
		if (PreviewVisible)
		{
			const auto DrawDiagnostic = [&](const FMaterialProgramDiagnostic& Diagnostic) {
				if (ImGui::Selectable(Diagnostic.Message.c_str()))
					Navigation.emplace(Diagnostic.FunctionAssetPath, Diagnostic.NodeId);
			};
			if (!Preview.GetOutput().IsValid()) ImGui::TextDisabled("No function outputs to preview.");
			if (const auto* Configuration = Preview.GetConfiguration())
			{
				if (!*Configuration && Configuration->Diagnostics.empty())
					ImGui::TextWrapped("%s", Configuration->Message.c_str());
				for (const auto& Diagnostic : Configuration->Diagnostics) DrawDiagnostic(Diagnostic);
			}
			for (const auto& Diagnostic : Preview.GetCompileDiagnostics()) DrawDiagnostic(Diagnostic);
			Preview.Draw();
		}
		if (bPreviewPanel) ImGui::End();
		if (!IsCurrent()) return;
		if (Navigation)
		{
			const auto& [Path, NodeId] = *Navigation;
			if (Path.empty() || Path == Function.GetObjectPath()) Session.Canvas->SelectAndFrame(NodeId);
			else NavigateToFunctionNode(*this, Path, NodeId);
			if (!IsCurrent()) return;
		}
		SaveDockLayout(Workspace::EditorViewLayoutSlot, DockType, Workspace::FunctionLayoutVersion, PanelIds);
	}
}
