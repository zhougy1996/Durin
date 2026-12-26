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
		Tools->AddChild(MButton::Create("Frame Selection", [Weak] {
			if (auto Self = Weak.lock())
				if (auto* State = Self->CurrentState(); State && State->Preview) State->Preview->ResetView();
		}));
		Wireframe = MCheckBox::Create("Wireframe", false, [Weak](bool Value) {
			if (auto Self = Weak.lock())
				if (auto* State = Self->CurrentState(); State && State->Preview) State->Preview->SetWireframe(Value);
		});
		Wireframe->SetName("MeshWireframe");
		Tools->AddChild(Wireframe, {}, {.Padding = {10, 0, 10, 0}, .Vertical = EMonaAlign::Center});
		Tools->AddChild(LODPicker = std::make_shared<MBorder>());
		Tools->AddChild(Path = std::make_shared<MEllipsisLabel>(""), FMonaBoxSize::Fill(), {.Vertical = EMonaAlign::Center});
		auto Preview = std::make_shared<MVerticalBox>();
		Preview->AddChild(Canvas = std::make_shared<MBorder>(), FMonaBoxSize::Fill());
		Preview->AddChild(Message = std::make_shared<MLabel>(""));
		return {Tools, Preview};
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
		Message->SetText(Status.empty() ? "Left-drag to orbit    Middle-drag to pan    Wheel to zoom" : Status);
		Wireframe->SetChecked(State->Preview->IsWireframe());
		Path->SetText("  " + Mesh.GetObjectPath());

		const auto* Data = Mesh.GetRenderData();
		const auto Count = Data ? uint32(Data->LODResources.size()) : 0u;
		State->SelectedLOD = Count ? std::min(State->SelectedLOD, Count - 1) : 0;
		if (LODCount != Count)
		{
			LODCount = Count;
			LODPicker->SetCollapsed(!Count);
			std::vector<std::string> Options;
			for (uint32 Index = 0; Index < Count; ++Index) Options.push_back(std::format("LOD {}", Index));
			if (!Count) { LODPicker->SetContent(nullptr); LOD.reset(); return; }
			LOD = MComboBox::Create("Statistics", std::move(Options), [Weak = weak_from_this()](size_t Index) {
				if (auto Editor = Weak.lock())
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
			if (State.Preview) State.Preview->ResetView();
		}
	}

	auto FStaticMeshEditor::OnResourceIdRemapped(std::string_view Source, std::string_view Destination) -> void
	{
		if (auto Node = MeshPreviews.extract(std::string(Source)); !Node.empty()) { Node.key() = Destination; MeshPreviews.insert(std::move(Node)); }
	}

}
