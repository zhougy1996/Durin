#include "Graph/MaterialGraphCanvas.h"
#include "Graph/MaterialGraphNodeDisplay.h"
#include "Graph/MaterialEditingOperations.h"
#include "Materials/Material.h"
#include "Materials/MaterialFunction.h"
#include "Materials/MaterialExpressionFunctionCall.h"
#include "MaterialGraphSchema.h"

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
			Link && !Link->Pin.Resolve(*EditorGraph)) ResetInteraction();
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

	auto FMaterialGraphCanvas::BreakPinLinks(const FMaterialGraphPin& Pin) -> void
	{
		EditorGraph->GetSchema().BreakPinLinks(&Pin);
	}

	auto FMaterialGraphCanvas::DropAsset(DObject& Asset, FVector2f Position) -> bool
	{
		auto* Node = EditorGraph->GetSchema().DroppedAssetOnGraph(*EditorGraph, Asset, int32(Position.x), int32(Position.y));
		if (!Node) return false;
		SelectionManager.SelectOnly(Node->GetView().Node.Id);
		return true;
	}

	auto FMaterialGraphCanvas::SelectAll() -> void
	{
		SelectionManager.Replace(EditorGraph->GetNodes() | std::views::transform([this](const auto& Node) {
			return SelectionKey(Node->GetView().Node.Id);
		}));
	}

	auto FMaterialGraphCanvas::CopyNodes() -> void
	{
		if (auto Payload = EditorGraph->CopySelection(GetSelectedProgramNodes())) GraphClipboard = std::move(Payload);
	}

	auto FMaterialGraphCanvas::CutNodes() -> void
	{
		auto Payload = EditorGraph->CutSelection(GetSelectedProgramNodes());
		if (!Payload) return;
		GraphClipboard = std::move(Payload);
		SelectionManager.Clear();
	}

	auto FMaterialGraphCanvas::DuplicateNodes() -> void
	{
		const auto Duplicated = EditorGraph->DuplicateNodes(GetSelectedProgramNodes(), 40, 40);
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

	auto FMaterialGraphCanvas::RemoveNodes() -> void
	{
		const auto Removed = EditorGraph->RemoveNodes(GetSelectedProgramNodes());
		if (CheckCommand(Removed)) SelectionManager.Clear();
	}

	auto FMaterialGraphCanvas::CanPaste() const -> bool
	{
		return GraphClipboard && EditorGraph->CanPaste(*GraphClipboard);
	}

	auto FMaterialGraphCanvas::HitTest(FVector2f Size, FVector2f Mouse) -> FPointerHit
	{
		auto& Graph = UpdateGraphGeometry();
		ProjectGraphGeometry(Graph, {});
		if (!Contains({}, Size, Mouse)) return {};
		// Reverse paint order prevents pins on covered nodes from receiving a gesture.
		for (auto It = Graph.Nodes.rbegin(); It != Graph.Nodes.rend(); ++It)
		{
			const auto& Visual = *It;
			if (!Intersects(Visual.Minimum, Visual.Maximum, {}, Size)) continue;
			FPointerHit Hit;
			const bool Inside = Contains(Visual.Minimum, Visual.Maximum, Mouse);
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
				const auto Input = FindNearestPin(Visual.InputPins);
				const auto Output = FindNearestPin(Visual.OutputPins);
				if (!Inside && !Input && !Output) continue;
				Hit.Node = EditorGraph->FindNode(Visual.View->Node.Id);
				if (!Hit.Node) continue;
				if (Input) Hit.Pin = Hit.Node->GetInputPin(int32(Visual.InputOrdinals[*Input]));
				else if (Output) Hit.Pin = Hit.Node->GetOutputPin(int32(Visual.OutputOrdinals[*Output]));
				if (Hit.Pin || !Visual.bCanExpand) return Hit;
				const float CenterX = (Visual.Minimum.x + Visual.Maximum.x) * 0.5f;
				Hit.bPinExpansion = Contains({CenterX - 16.0f * Zoom, Visual.Maximum.y - PinExpansionHeight * Zoom},
					{CenterX + 16.0f * Zoom, Visual.Maximum.y}, Mouse);
			}
			else if (Inside) Hit.Node = EditorGraph->FindNode(Visual.View->Node.Id);
			if (Hit.Node) return Hit;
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

	auto FMaterialGraphCanvas::ZoomAt(FVector2f Mouse, float Delta) -> void
	{
		const auto Anchor = ScreenToGraph(Mouse, {});
		const float Next = std::clamp(Zoom * std::pow(1.15f, Delta), .25f, 2.f);
		SetViewport(Next, Mouse - Anchor * Next);
	}

	auto FMaterialGraphCanvas::SelectNode(const DMaterialGraphNode& Node, bool Toggle) -> bool
	{
		auto Address = SelectionKey(Node.GetView().Node.Id);
		if (Toggle) return SelectionManager.Toggle(Address);
		if (!SelectionManager.Contains(Address)) SelectionManager.SelectOnly(Address);
		return true;
	}

	auto FMaterialGraphCanvas::OpenNode(DMaterialGraphNode& Node) const -> bool
	{
		auto* Call = Cast<DMaterialExpressionFunctionCall>(Node.GetMaterialExpression());
		if (!Call || !Call->Function || !Services.OpenFunction) return false;
		Services.OpenFunction(Call->Function->GetObjectPath());
		return true;
	}

	auto FMaterialGraphCanvas::BeginMarquee(FVector2f Mouse, bool Extend) -> void
	{
		if (!Extend) SelectionManager.Clear();
		Interaction = FMarqueeInteraction{Mouse};
	}

	auto FMaterialGraphCanvas::FinishDrag(FVector2f Mouse, const FMaterialGraphPin* Target, bool Replace)
		-> const FMaterialGraphPin*
	{
		if (std::holds_alternative<FMovingInteraction>(Interaction))
		{
			UpdateMove(Mouse, true);
			return nullptr;
		}
		if (auto* Box = std::get_if<FMarqueeInteraction>(&Interaction))
		{
			const FVector2f Min{std::min(Box->Start.x, Mouse.x), std::min(Box->Start.y, Mouse.y)};
			const FVector2f Max{std::max(Box->Start.x, Mouse.x), std::max(Box->Start.y, Mouse.y)};
			for (const auto& Node : CachedVisualGraph.Nodes)
				if (Node.Minimum.x < Max.x && Node.Maximum.x > Min.x && Node.Minimum.y < Max.y && Node.Maximum.y > Min.y)
					SelectionManager.Add(SelectionKey(Node.View->Node.Id));
		}
		auto* Link = std::get_if<FLinkingInteraction>(&Interaction);
		const auto* From = Link ? Link->Pin.Resolve(*EditorGraph) : nullptr;
		ResetInteraction();
		if (!From || !Target) return From;
		if (From->Direction != Target->Direction
			&& !EditorGraph->GetSchema().TryCreateConnection(From, Target, Replace || From->Direction == EMaterialGraphPinDirection::Input))
			ReportError("Incompatible pins or occupied input. Shift allows replacing a link.");
		return nullptr;
	}

	auto FMaterialGraphCanvas::BeginMove(FVector2f Mouse) -> void
	{
		FMovingInteraction Move{.StartMouse = Mouse, .SemanticRevision = GraphSemanticRevision(*EditorGraph->GetMaterialOrFunction())};
		for (const auto& Node : CachedVisualGraph.Nodes)
			if (IsNodeSelected(Node.View->Node.Id))
				Move.StartPositions.push_back({SelectionKey(Node.View->Node.Id), Node.View->Presentation.X, Node.View->Presentation.Y});
		Interaction = std::move(Move);
	}

	auto FMaterialGraphCanvas::UpdateMove(FVector2f Mouse, bool Released) -> void
	{
		auto* Move = std::get_if<FMovingInteraction>(&Interaction);
		if (!Move) return;
		const auto Delta = (Mouse - Move->StartMouse) / Zoom;
		const int32 X = int32(std::round(Delta.x));
		const int32 Y = int32(std::round(Delta.y));
		Move->Draft = Move->StartPositions;
		for (auto& Position : Move->Draft)
		{
			Position.X += X;
			Position.Y += Y;
		}
		if (!Released) return;
		auto Draft = std::move(Move->Draft);
		ResetInteraction();
		if (!X && !Y) return;
		std::string Error;
		if (!EditorGraph->MoveSelection(Draft, true, &Error)) ReportError(Error);
	}

	auto FMaterialGraphCanvas::CreateNode(const FMaterialGraphCreationAction& Action, FVector2f Position,
		const FMaterialGraphPin* From) -> void
	{
		auto* Node = Action.PerformAction(*EditorGraph, int32(std::round(Position.x)), int32(std::round(Position.y)), From);
		if (!Node)
		{
			ReportError("Unable to create " + Action.Name);
			return;
		}
		SelectionManager.SelectOnly(Node->GetView().Node.Id);
		const std::string Key = Action.Id;
		std::erase(RecentCreationMenuEntries, Key);
		RecentCreationMenuEntries.insert(RecentCreationMenuEntries.begin(), Key);
		if (RecentCreationMenuEntries.size() > 8) RecentCreationMenuEntries.resize(8);
	}
}
