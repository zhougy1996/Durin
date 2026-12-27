#include "Graph/MaterialGraphCanvas.h"
#include "Graph/MaterialGraphNodeDisplay.h"
#include "Graph/MaterialEditingOperations.h"
#include "Materials/Material.h"
#include "Materials/MaterialFunction.h"

namespace Durin::MaterialEditor
{
	namespace
	{
		std::optional<FMaterialGraphClipboardPayload> GraphClipboard;

		auto GraphSemanticRevision(const DObject& Owner) -> uint64
		{
			if (const auto* Material = Cast<DMaterial>(&Owner)) return Material->GetMaterialContentRevision();
			return Cast<DMaterialFunction>(&Owner)->GetFunctionRevision();
		}
		constexpr float PinExpansionHeight = 20.0f;
		auto Contains(const FVector2f& Minimum, const FVector2f& Maximum,
			const FVector2f& Point) -> bool
		{
			return Point.x >= Minimum.x && Point.y >= Minimum.y
				&& Point.x <= Maximum.x && Point.y <= Maximum.y;
		}

		auto Intersects(
			const FVector2f& AMin, const FVector2f& AMax,
			const FVector2f& BMin, const FVector2f& BMax) -> bool
		{
			return AMin.x <= BMax.x && AMax.x >= BMin.x
				&& AMin.y <= BMax.y && AMax.y >= BMin.y;
		}

	}

	FMaterialGraphCanvas::FMaterialGraphCanvas(DMaterialGraph& Graph, FMaterialGraphEditorServices InServices)
		: EditorGraph(&Graph), Services(std::move(InServices))
	{
		if (const auto* Root = Graph.GetRootNode()) OutputNodeId = Root->GetView().Node.Id;
		GraphSynchronizedHandle = Graph.Synchronized.AddLambda([this](const FMaterialGraphChangeSet& Changes) {
			++Revision;
			using N = EMaterialGraphNodeChange;
			using G = EMaterialGraphChange;
			bVisualGraphTopologyStale |= Changes.Has(G::Reset | G::RootInputs)
				|| std::ranges::any_of(Changes.Nodes, [](const auto& Node) {
					return (Node.Flags & (N::Added | N::Removed | N::Interface | N::Inputs | N::Content)) != N::None;
				});
			if (Changes.Has(G::Reset))
				SelectionManager.RemoveIf([&](const auto& Address) { return !EditorGraph->ResolveNode(Address); });
			else
				for (const auto& Change : Changes.Nodes)
					if ((Change.Flags & N::Removed) != N::None) SelectionManager.Remove(Change.NodeId);
		});
	}

	FMaterialGraphCanvas::~FMaterialGraphCanvas()
	{
		EditorGraph->Synchronized.Remove(GraphSynchronizedHandle);
	}

	auto FMaterialGraphCanvas::ReportError(std::string Message) const -> void
	{
		if (Services.ReportError) Services.ReportError(std::move(Message));
	}

	auto FMaterialGraphCanvas::ConvertConstant(FGuid Id) -> void
	{
		auto* Material = Cast<DMaterial>(EditorGraph->GetMaterialOrFunction());
		FName Name("Parameter");
		for (int I = 1; Material->FindParameterDefinition(Name); ++I) Name = FName(std::format("Parameter{}", I));
		CheckCommand(MaterialEditing::ConvertConstantToParameter(*Material, Id, Name));
	}

	auto FMaterialGraphCanvas::CheckCommand(const FMaterialGraphCommandResult& Result) const -> bool
	{
		if (!Result.HasError()) return true;
		ReportError(FormatMaterialGraphCommandResult(Result));
		return false;
	}

	auto FMaterialGraphCanvas::ClearSharedClipboard() -> void { GraphClipboard.reset(); }

	auto FMaterialGraphCanvas::RestoreSelectionFrom(const FMaterialGraphCanvas& PreviousCanvas) -> void
	{
		SelectionManager = PreviousCanvas.SelectionManager;
		SelectionManager.RemoveIf([&](const auto& Address) { return !EditorGraph->ResolveNode(Address); });
		PendingFrameTarget.reset();
	}

	auto FMaterialGraphCanvas::SelectAndFrame(const FGuid& NodeId) -> bool
	{
		if (!EditorGraph->FindNode(NodeId)) return false;
		const auto Address = SelectionKey(NodeId);
		SelectionManager.SelectOnly(Address);
		PendingFrameTarget = Address;
		return true;
	}

	auto FMaterialGraphCanvas::SelectAndFrameDiagnostic(
		const FMaterialProgramDiagnostic& Diagnostic) -> bool
	{
		return SelectAndFrame(Diagnostic.AttributeID.IsValid() ? OutputNodeId : Diagnostic.NodeId);
	}

	// Completing a pointer gesture must not cancel edits in the Details panel.
	auto FMaterialGraphCanvas::ResetInteraction() -> void
	{
		Interaction = FIdleInteraction{};
	}

	auto FMaterialGraphCanvas::ToggleNodePins(const FGuid& NodeId) -> void
	{
		if (!ExpandedPinNodes.erase(NodeId)) ExpandedPinNodes.insert(NodeId);
		bVisualGraphTopologyStale = true;
	}

	auto FMaterialGraphCanvas::ValidateInteraction() -> void
	{
		std::erase_if(ExpandedPinNodes, [&](const auto& Id) { return !EditorGraph->FindNode(Id); });
		if (const auto* Link = std::get_if<FLinkingInteraction>(&Interaction);
			Link && !Link->Source.Resolve(*EditorGraph)) ResetInteraction();
		if (const auto* Reconnect = std::get_if<FReconnectingInputInteraction>(&Interaction);
			Reconnect && !Reconnect->Destination.Resolve(*EditorGraph)) ResetInteraction();
	}

	auto FMaterialGraphCanvas::IsCollapsibleInput(const FMaterialGraphPinView& Pin) -> bool
	{
		return Pin.bAdvanced && Pin.Default.IsSet() && !Pin.Link.SourceNodeId.IsValid();
	}

	auto FMaterialGraphCanvas::IsCollapsibleOutput(const DMaterialGraphNode& Node, size_t Ordinal) -> bool
	{
		return Node.GetView().Node.IsTextureSample()
			&& Node.GetView().Outputs[Ordinal].Type == EMaterialProgramValueType::Texture2D
			&& Node.GetOutputPin(static_cast<int32>(Ordinal))->LinkedTo.empty();
	}

	auto FMaterialGraphCanvas::UpdateGraphGeometry() -> FVisualGraph&
	{
		if (const auto* Moving = std::get_if<FMovingInteraction>(&Interaction);
			Moving && Moving->SemanticRevision != GraphSemanticRevision(*EditorGraph->GetMaterialOrFunction())) ResetInteraction();
		FVisualGraph& Result = CachedVisualGraph;
		if (bVisualGraphTopologyStale)
		{
			ValidateInteraction();
			Result.Nodes.clear();
			Result.Indices.clear();
			Result.Nodes.reserve(EditorGraph->GetNodes().size());
			Result.Indices.reserve(EditorGraph->GetNodes().size());
			for (const auto& GraphNode : EditorGraph->GetNodes())
			{
				const auto& Node = GraphNode->GetView();
				FVisualNode Visual;
				Visual.View = &Node;
				const bool bExpanded = ExpandedPinNodes.contains(Node.Node.Id);
				for (size_t I = 0; I < Node.Inputs.size(); ++I)
				{
					const bool bAdvanced = IsCollapsibleInput(Node.Inputs[I]);
					Visual.bCanExpand |= bAdvanced;
					if (bExpanded || !bAdvanced) Visual.InputOrdinals.push_back(I);
				}
				for (size_t I = 0; I < Node.Outputs.size(); ++I)
				{
					const bool bAdvanced = IsCollapsibleOutput(*GraphNode, I);
					Visual.bCanExpand |= bAdvanced;
					if (bExpanded || !bAdvanced) Visual.OutputOrdinals.push_back(I);
				}
				Visual.InputPins.resize(Visual.InputOrdinals.size());
				Visual.OutputPins.resize(Visual.OutputOrdinals.size());
				Visual.GraphSize = {GraphNodeWidth(Node), GraphNodeHeight(Node, Visual.InputPins.size(), Visual.OutputPins.size())
					+ (Visual.bCanExpand ? PinExpansionHeight : 0.f)};
				Result.Indices.emplace(Node.Node.Id, Result.Nodes.size());
				Result.Nodes.push_back(std::move(Visual));
			}
			bVisualGraphTopologyStale = false;
		}
		for (auto& Visual : Result.Nodes)
			Visual.GraphPosition = {static_cast<float>(Visual.View->Presentation.X), static_cast<float>(Visual.View->Presentation.Y)};
		if (const auto* Moving = std::get_if<FMovingInteraction>(&Interaction))
			for (const auto& Position : Moving->Draft)
				if (const auto* Node = EditorGraph->ResolveNode(Position.Node))
					Result.Nodes[Result.Indices.at(Node->GetView().Node.Id)].GraphPosition = {static_cast<float>(Position.X), static_cast<float>(Position.Y)};
		return Result;
	}

	auto FMaterialGraphCanvas::ProjectGraphGeometry(FVisualGraph& Graph, const FVector2f& CanvasMinimum) const -> void
	{
		for (auto& Visual : Graph.Nodes)
		{
			const auto& Node = *Visual.View;
			Visual.Minimum = GraphToScreen(Visual.GraphPosition, CanvasMinimum);
			Visual.Maximum = Visual.Minimum + Visual.GraphSize * Zoom;
			Visual.OutputPin = {
				Visual.Maximum.x,
				Visual.Minimum.y + GraphNodePinOffset(Node) * Zoom};
			const float PinSpacing = GraphNodePinRowHeight(Node) * Zoom;
			for (size_t Index = 0; Index < Visual.OutputPins.size(); ++Index)
				Visual.OutputPins[Index] = {Visual.OutputPin.x, Visual.OutputPin.y + PinSpacing * Index};
			for (size_t Index = 0; Index < Visual.InputPins.size(); ++Index)
				Visual.InputPins[Index] = {
					Visual.Minimum.x,
					Visual.OutputPin.y + PinSpacing * Index};
		}
	}

	auto FMaterialGraphCanvas::GetSelectedProgramNodes() const -> std::vector<FGuid>
	{
		std::vector<FGuid> Nodes;
		for (const FMaterialGraphNodeAddress& Id : SelectionManager.GetAddresses())
			if (const auto* Node = std::get_if<FGuid>(&Id)) Nodes.push_back(*Node);
			else if (OutputNodeId.IsValid()) Nodes.push_back(OutputNodeId);
		return Nodes;
	}

	auto FMaterialGraphCanvas::ReplaceNodeSelection(std::span<const FGuid> NodeIds) -> void
	{
		SelectionManager.Replace(NodeIds | std::views::transform([this](const FGuid& Id) { return SelectionKey(Id); }));
	}

	auto FMaterialGraphCanvas::FrameNodes(
		const FVector2f& CanvasSize, EFrameScope Scope) -> void
	{
		bool bFound = false;
		FVector2f Minimum{};
		FVector2f Maximum{};
		for (const auto& Visual : UpdateGraphGeometry().Nodes)
		{
			if (Scope == EFrameScope::Selection && !IsNodeSelected(Visual.View->Node.Id)) continue;
			const auto Position = Visual.GraphPosition;
			if (!bFound)
			{
				Minimum = Position;
				Maximum = Position + Visual.GraphSize;
				bFound = true;
			}
			else
			{
				Minimum.x = std::min(Minimum.x, Position.x);
				Minimum.y = std::min(Minimum.y, Position.y);
				Maximum.x = std::max(Maximum.x, Position.x + Visual.GraphSize.x);
				Maximum.y = std::max(Maximum.y, Position.y + Visual.GraphSize.y);
			}
		}
		if (!bFound) return;
		const FVector2f Extent = Maximum - Minimum;
		const float FrameZoom = std::clamp(std::min(
			(CanvasSize.x - 80.0f) / std::max(Extent.x, 1.0f),
			(CanvasSize.y - 80.0f) / std::max(Extent.y, 1.0f)), 0.25f, 1.5f);
		const FVector2f Center = (Minimum + Maximum) * 0.5f;
		SetViewport(FrameZoom, CanvasSize * 0.5f - Center * FrameZoom);
	}

	auto FMaterialGraphCanvas::CopyNodes(std::span<const FGuid> NodeIds) -> void
	{
		if (auto Payload = EditorGraph->CopySelection(NodeIds)) GraphClipboard = std::move(Payload);
	}

	auto FMaterialGraphCanvas::CutNodes(std::span<const FGuid> NodeIds) -> void
	{
		auto Payload = EditorGraph->CutSelection(NodeIds);
		if (!Payload) return;
		GraphClipboard = std::move(Payload);
		SelectionManager.Clear();
	}

	auto FMaterialGraphCanvas::DuplicateNodes(std::span<const FGuid> NodeIds) -> void
	{
		if (NodeIds.empty()) return;
		const auto Duplicated = EditorGraph->DuplicateNodes(NodeIds, 40, 40);
		if (Duplicated.empty()) return;
		ReplaceNodeSelection(Duplicated);
	}

	auto FMaterialGraphCanvas::PasteNodes(const FVector2f& GraphPosition) -> void
	{
		if (!GraphClipboard) return;
		const bool bRepeated = LastPasteAnchor && LastPasteAnchor->x == GraphPosition.x && LastPasteAnchor->y == GraphPosition.y;
		const uint32 Offset = bRepeated ? RepeatedPasteCount + 1 : 0;
		const auto Pasted = EditorGraph->Paste(*GraphClipboard, static_cast<int32>(std::round(GraphPosition.x)) + 24 * Offset, static_cast<int32>(std::round(GraphPosition.y)) + 24 * Offset);
		if (Pasted.empty()) return;
		LastPasteAnchor = GraphPosition;
		RepeatedPasteCount = Offset;
		ReplaceNodeSelection(Pasted);
	}

	auto FMaterialGraphCanvas::RemoveNodes(std::span<const FGuid> NodeIds) -> void
	{
		if (NodeIds.empty()) return;
		const FMaterialGraphCommandResult Removed =
			EditorGraph->RemoveNodes(NodeIds);
		if (CheckCommand(Removed)) SelectionManager.Clear();
	}

	auto FMaterialGraphCanvas::HasClipboard() const -> bool
	{
		return GraphClipboard.has_value();
	}

	auto FMaterialGraphCanvas::HitTest(const FVisualGraph& Graph, const FVector2f& Minimum,
		const FVector2f& Maximum, const FVector2f& Mouse) const -> FPointerHit
	{
		if (!Contains(Minimum, Maximum, Mouse)) return {};
		// Reverse paint order prevents pins on covered nodes from receiving a gesture.
		for (auto It = Graph.Nodes.rbegin(); It != Graph.Nodes.rend(); ++It)
		{
			const auto& Visual = *It;
			if (!Intersects(Visual.Minimum, Visual.Maximum, Minimum, Maximum)) continue;
			FPointerHit Hit;
			if (Contains(Visual.Minimum, Visual.Maximum, Mouse)) Hit.Node = &Visual;
			if (DetailLevel != EMaterialGraphDetailLevel::Overview)
			{
				const auto FindNearestPin = [&](std::span<const FVector2f> Pins) -> std::optional<size_t> {
					std::optional<size_t> Nearest;
					float Distance = FMaterialGraphGeometry::GetMetrics().MinimumHitDiameter * 0.5f;
					for (size_t Index = 0; Index < Pins.size(); ++Index)
					{
						const float Candidate = std::hypot(Mouse.x - Pins[Index].x, Mouse.y - Pins[Index].y);
						if (Candidate <= Distance)
						{
							Nearest = Index;
							Distance = Candidate;
						}
					}
					return Nearest;
				};
				if (const auto Input = FindNearestPin(Visual.InputPins))
					{ Hit.InputNode = &Visual; Hit.InputIndex = static_cast<uint32>(Visual.InputOrdinals[*Input]); }
				if (const auto Output = FindNearestPin(Visual.OutputPins))
					{ Hit.OutputNode = &Visual; Hit.OutputIndex = Visual.OutputOrdinals[*Output]; }
			}
			if (Hit.Node && !Hit.InputNode && !Hit.OutputNode
				&& Visual.bCanExpand
				&& DetailLevel != EMaterialGraphDetailLevel::Overview)
			{
				const float CenterX = (Visual.Minimum.x + Visual.Maximum.x) * 0.5f;
				Hit.bPinExpansion = Contains({CenterX - 16.0f * Zoom, Visual.Maximum.y - PinExpansionHeight * Zoom},
					{CenterX + 16.0f * Zoom, Visual.Maximum.y}, Mouse);
			}
			if (Hit.Node || Hit.InputNode || Hit.OutputNode) return Hit;
		}
		return {};
	}

	auto FMaterialGraphCanvas::GraphToScreen(const FVector2f& GraphPosition, const FVector2f& CanvasMinimum) const -> FVector2f
	{
		return CanvasMinimum + Pan + GraphPosition * Zoom;
	}

	auto FMaterialGraphCanvas::ScreenToGraph(const FVector2f& ScreenPosition, const FVector2f& CanvasMinimum) const -> FVector2f
	{
		const auto Offset = ScreenPosition - CanvasMinimum - Pan;
		return {Offset.x / Zoom, Offset.y / Zoom};
	}

	auto FMaterialGraphCanvas::ResolveSingleSelectedNode() const -> DMaterialGraphNode*
	{
		const auto Address = SelectionManager.GetSingle();
		return Address ? EditorGraph->ResolveNode(*Address) : nullptr;
	}

	auto FMaterialGraphCanvas::RememberCreation(const FMaterialGraphCreationAction& Node) -> void
	{
		const std::string Key = Node.Id;
		std::erase(RecentCreationMenuEntries, Key);
		RecentCreationMenuEntries.insert(RecentCreationMenuEntries.begin(), Key);
		if (RecentCreationMenuEntries.size() > 8) RecentCreationMenuEntries.resize(8);
	}
}
