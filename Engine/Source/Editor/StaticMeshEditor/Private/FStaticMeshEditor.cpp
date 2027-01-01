#include "FStaticMeshEditor.h"
#include "StaticMesh/StaticMesh.h"
#include "StaticMesh/StaticMeshResources.h"
#include "Workspace/StaticMeshEditorWorkspace.h"
#include "Widgets/MBorder.h"
#include "Widgets/MButton.h"
#include "Widgets/MCheckBox.h"
#include "Widgets/MComboBox.h"
#include "Widgets/MLabel.h"
#include "Widgets/MSeparator.h"
#include "Widgets/SMenuAnchor.h"

namespace Durin::StaticMeshEditor
{
	FStaticMeshEditor::FStaticMeshEditor() = default;
	FStaticMeshEditor::~FStaticMeshEditor() = default;

	auto FStaticMeshEditor::OnClose() -> void
	{
		MeshPreviews.clear();
		FMonaAssetEditorToolkit::OnClose();
	}

	auto FStaticMeshEditor::GetToolkitId() const -> const FAssetEditorToolkitId&
	{
		return Workspace::Type;
	}

	auto FStaticMeshEditor::OnOpenAsset(DObject& Object) -> bool
	{
		auto* Mesh = Cast<DStaticMesh>(&Object);
		if (!Mesh) return false;
		static uint64 NextPreviewId = 1;
		FMeshPreviewState State;
		State.PreviewId = NextPreviewId++;
		MeshPreviews.emplace(Object.GetObjectPath(), std::move(State));
		return true;
	}

	auto FStaticMeshEditor::OnCloseAsset(DObject& Object) -> void
	{
		if (auto It = MeshPreviews.find(Object.GetObjectPath()); It != MeshPreviews.end() && It->second.Preview)
			It->second.Preview->SetVisible(false);
		MeshPreviews.erase(Object.GetObjectPath());
	}

	auto FStaticMeshEditor::CurrentState() -> FMeshPreviewState*
	{
		auto* Asset = GetActiveAsset();
		if (!Asset) return nullptr;
		auto It = MeshPreviews.find(Asset->GetObjectPath());
		return It == MeshPreviews.end() ? nullptr : &It->second;
	}

	auto FStaticMeshEditor::CreatePanels() -> FAssetEditorPanels
	{
		const auto Weak = std::weak_ptr(std::static_pointer_cast<FStaticMeshEditor>(shared_from_this()));
		auto Tools = MNew<MHorizontalBox>({});
		auto Frame = MNew<MButton>({.Caption = "Frame", .OnClick = [Weak] {
			if (auto Self = Weak.lock(); Self && Self->IsActiveEditor())
				if (auto* State = Self->CurrentState(); State && State->Preview) State->Preview->ResetView();
		}});
		Frame->SetStyleName("Tool");
		Tools->AddSlot({.Content = Frame, .Layout = {.Padding = {2, 3, 0, 3}}});
		Tools->AddSlot({.Content = MNew<MSeparator>({}), .Layout = {.Vertical = EMonaAlign::Center}});
		auto Wireframe = MNew<MCheckBox>({.Caption = "Wireframe", .IsChecked = TAttribute<std::optional<bool>>::CreateWeak(Weak, [](auto& Self) {
			auto* State = Self.CurrentState();
			return State && State->Preview && State->Preview->IsWireframe();
		}), .OnChanged = [Weak](bool Value) {
			if (auto Self = Weak.lock(); Self && Self->IsActiveEditor())
				if (auto* State = Self->CurrentState(); State && State->Preview)
					State->Preview->SetWireframe(Value);
		}});
		Wireframe->SetName("MeshWireframe");
		Tools->AddSlot({.Content = Wireframe, .Layout = {.Padding = {10, 0, 10, 0}, .Vertical = EMonaAlign::Center}});
		auto ShowStats = MNew<MCheckBox>({.Caption = "Stats", .IsChecked = TAttribute<std::optional<bool>>::CreateWeak(Weak, [](auto& Self) {
			auto* State = Self.CurrentState();
			return State && State->bShowStats;
		}), .OnChanged = [Weak](bool Value) {
			if (auto Self = Weak.lock(); Self && Self->IsActiveEditor())
				if (auto* State = Self->CurrentState())
				{
					State->bShowStats = Value;
					Self->UpdateStatistics(*State, *static_cast<DStaticMesh*>(Self->GetActiveAsset()));
				}
		}});
		ShowStats->SetName("MeshStats");
		Tools->AddSlot({.Content = ShowStats, .Layout = {.Vertical = EMonaAlign::Center}});
		Tools->AddSlot({.Content = LODPicker = MNew<MBorder>({}), .Placement = FMonaBoxSize::Fill()});
		FMenuEntries Tips;
		for (auto Text : {"Left-drag to orbit", "Middle-drag to pan", "Wheel to zoom"})
			Tips.push_back({Text, {.CanExecute = [] { return false; }}});
		auto Help = MNew<SMenuAnchor>({.Caption = "?", .Entries = std::move(Tips)});
		Tools->AddSlot({.Content = Help});
		Canvas = MNew<MBorder>({});
		Message = MNew<MEllipsisLabel>({.Text = "", .Role = "Status"});
		return {nullptr, MakeViewportPanel(Tools, Canvas, Statistics), Message};
	}

	auto FStaticMeshEditor::Tick(float DeltaSeconds) -> void
	{
		FMonaAssetEditorToolkit::Tick(DeltaSeconds);
		auto* Mesh = static_cast<DStaticMesh*>(GetPresentedAsset());
		if (!Mesh)
		{
			if (PresentedMesh != FObjectKey{})
				if (auto Preview = VisiblePreview.lock()) Preview->SetVisible(false);
			PresentedMesh = {};
			return;
		}
		// Revisions are local to the mesh and may repeat after a package replacement.
		const FObjectKey Key(Mesh);
		const auto Resources = Mesh->GetRenderResourceStatus();
		if (PresentedMesh == Key && PresentedResources.Revision == Resources.Revision
			&& PresentedResources.Readiness == Resources.Readiness) return;
		auto* State = CurrentState();
		if (!State) return;
		if (!State->Preview) State->Preview = std::make_shared<FStaticMeshPreview>(State->PreviewId);
		if (VisiblePreview.lock() != State->Preview)
		{
			if (auto Previous = VisiblePreview.lock()) Previous->SetVisible(false);
			VisiblePreview = State->Preview;
			Canvas->SetContent(State->Preview->GetViewportWidget());
		}
		PresentedMesh = Key;
		PresentedResources = Resources;
		const auto Status = State->Preview->Update(*Mesh);
		Canvas->SetCollapsed(!Status.empty());
		Message->SetStyleName(Status.empty() ? "Status" : "Alert");
		Message->SetText(Status);
		UpdateStatistics(*State, *Mesh);
	}

	auto FStaticMeshEditor::UpdateStatistics(FMeshPreviewState& State, const DStaticMesh& Mesh) -> void
	{

		const auto* Data = Mesh.GetRenderData();
		const auto Count = Data ? uint32(Data->LODResources.size()) : 0u;
		State.SelectedLOD = Count ? std::min(State.SelectedLOD, Count - 1) : 0;
		LODPicker->SetCollapsed(!Count || !State.bShowStats);
		Statistics->SetCollapsed(!Count || !State.bShowStats || Canvas->IsCollapsed());
		if (!Statistics->IsCollapsed())
		{
			const auto& Sample = Data->LODResources[State.SelectedLOD];
			Statistics->SetText(std::format("LOD {} statistics only · Render LOD unchanged\n{} triangles    {} vertices",
				State.SelectedLOD, Sample.GetNumIndices() / 3, Sample.GetNumVertices()));
		}
		if (LODCount != Count)
		{
			LODCount = Count;
			std::vector<std::string> Options;
			for (uint32 Index = 0; Index < Count; ++Index) Options.push_back(std::format("LOD {}", Index));
			if (!Count) { LODPicker->SetContent(nullptr); return; }
			const auto Weak = std::weak_ptr(std::static_pointer_cast<FStaticMeshEditor>(shared_from_this()));
			auto LOD = MNew<MComboBox>(MComboBox::FArguments{}.Caption("Sample").Options(std::move(Options))
				.Selection_Weak(Weak, [](auto& Self) -> std::optional<size_t> {
					if (auto* State = Self.CurrentState()) return State->SelectedLOD;
					return {};
				})
				.OnSelect([Weak](size_t Index) {
					auto Editor = Weak.lock();
					if (!Editor || !Editor->IsActiveEditor()) return;
					if (auto* Current = Editor->CurrentState())
					{
						Current->SelectedLOD = uint32(Index);
						Editor->UpdateStatistics(*Current, *static_cast<DStaticMesh*>(Editor->GetActiveAsset()));
					}
				}));
			LODPicker->SetContent(LOD);
		}
	}

	auto FStaticMeshEditor::ResetLayout() -> void
	{
		FMonaAssetEditorToolkit::ResetLayout();
		for (auto& [ResourceId, State] : MeshPreviews)
		{
			State.SelectedLOD = 0;
			State.bShowStats = true;
			if (State.Preview) State.Preview->ResetView();
		}
		if (auto* Mesh = static_cast<DStaticMesh*>(GetPresentedAsset()))
			if (auto* State = CurrentState()) UpdateStatistics(*State, *Mesh);
	}

	auto FStaticMeshEditor::OnResourceIdRemapped(std::string_view Source, std::string_view Destination) -> void
	{
		if (auto Node = MeshPreviews.extract(std::string(Source)); !Node.empty()) { Node.key() = Destination; MeshPreviews.insert(std::move(Node)); }
	}

}
