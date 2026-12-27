#include "FStaticMeshEditor.h"
#include "StaticMesh/StaticMesh.h"
#include "StaticMesh/StaticMeshResources.h"
#include "Workspace/StaticMeshEditorWorkspace.h"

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
		auto Tools = std::make_shared<MHorizontalBox>();
		auto Frame = MButton::Create("Frame", [Weak] {
			if (auto Self = Weak.lock(); Self && Self->IsActiveEditor())
				if (auto* State = Self->CurrentState(); State && State->Preview) State->Preview->ResetView();
		});
		Frame->SetStyleRole(&FMonaStyles::Tool);
		Tools->AddChild(Frame, {}, {.Padding = {2, 3, 0, 3}});
		Tools->AddChild(std::make_shared<MSeparator>(), {}, {.Vertical = EMonaAlign::Center});
		Wireframe = MCheckBox::Create("Wireframe", false, [Weak](bool Value) {
			if (auto Self = Weak.lock(); Self && Self->IsActiveEditor())
				if (auto* State = Self->CurrentState(); State && State->Preview) State->Preview->SetWireframe(Value);
		});
		Wireframe->SetName("MeshWireframe");
		Tools->AddChild(Wireframe, {}, {.Padding = {10, 0, 10, 0}, .Vertical = EMonaAlign::Center});
		ShowStats = MCheckBox::Create("Stats", true, [Weak](bool Value) {
			if (auto Self = Weak.lock(); Self && Self->IsActiveEditor())
				if (auto* State = Self->CurrentState()) State->bShowStats = Value;
		});
		ShowStats->SetName("MeshStats");
		Tools->AddChild(ShowStats, {}, {.Vertical = EMonaAlign::Center});
		Tools->AddChild(LODPicker = std::make_shared<MBorder>(), FMonaBoxSize::Fill());
		auto Help = MMenuAnchor::CreateMenu("?", 3, [](size_t Index) {
			constexpr const char* Tips[]{"Left-drag to orbit", "Middle-drag to pan", "Wheel to zoom"};
			return FMonaMenuEntry{Tips[Index], {}, false};
		}, [](size_t) {});
		Tools->AddChild(Help);
		Canvas = std::make_shared<MBorder>();
		Message = std::make_shared<MEllipsisLabel>("", &FMonaStyles::Status);
		return {nullptr, MakeViewportPanel(Tools, Canvas, Statistics), Message};
	}

	auto FStaticMeshEditor::SuspendPreview() -> void
	{
		if (auto Preview = VisiblePreview.lock()) Preview->SetVisible(false);
	}

	auto FStaticMeshEditor::UpdatePanels(DObject& Asset) -> void
	{
		auto& Mesh = static_cast<DStaticMesh&>(Asset);
		auto* State = CurrentState();
		if (!State) return;
		if (!State->Preview) State->Preview = std::make_shared<FStaticMeshPreview>(State->PreviewId);
		if (VisiblePreview.lock() != State->Preview)
		{
			SuspendPreview();
			VisiblePreview = State->Preview;
			Canvas->SetContent(State->Preview->GetViewportWidget());
		}
		const auto Status = State->Preview->Update(Mesh);
		Canvas->SetCollapsed(!Status.empty());
		Message->SetStyleRole(Status.empty() ? &FMonaStyles::Status : &FMonaStyles::Alert);
		Message->SetText(Status);
		Wireframe->SetChecked(State->Preview->IsWireframe());
		ShowStats->SetChecked(State->bShowStats);

		const auto* Data = Mesh.GetRenderData();
		const auto Count = Data ? uint32(Data->LODResources.size()) : 0u;
		State->SelectedLOD = Count ? std::min(State->SelectedLOD, Count - 1) : 0;
		LODPicker->SetCollapsed(!Count || !State->bShowStats);
		Statistics->SetCollapsed(!Count || !State->bShowStats || !Status.empty());
		if (!Statistics->IsCollapsed())
		{
			const auto& Sample = Data->LODResources[State->SelectedLOD];
			Statistics->SetText(std::format("LOD {} statistics only · Render LOD unchanged\n{} triangles    {} vertices",
				State->SelectedLOD, Sample.GetNumIndices() / 3, Sample.GetNumVertices()));
		}
		if (LODCount != Count)
		{
			LODCount = Count;
			std::vector<std::string> Options;
			for (uint32 Index = 0; Index < Count; ++Index) Options.push_back(std::format("LOD {}", Index));
			if (!Count) { LODPicker->SetContent(nullptr); LOD.reset(); return; }
			LOD = MComboBox::Create("Sample", std::move(Options), [Weak = weak_from_this()](size_t Index) {
				if (auto Editor = Weak.lock(); Editor && Editor->IsActiveEditor())
					if (auto* Current = static_cast<FStaticMeshEditor&>(*Editor).CurrentState()) Current->SelectedLOD = uint32(Index);
			});
			LODPicker->SetContent(LOD);
		}
		if (LOD) LOD->SetSelection(State->SelectedLOD);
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
	}

	auto FStaticMeshEditor::OnResourceIdRemapped(std::string_view Source, std::string_view Destination) -> void
	{
		if (auto Node = MeshPreviews.extract(std::string(Source)); !Node.empty()) { Node.key() = Destination; MeshPreviews.insert(std::move(Node)); }
	}

}
