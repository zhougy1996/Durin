#include "MaterialGraphOperations.h"
#include "MaterialGraphEditInternals.h"
#include "Graph/MaterialGraphInteraction.h"
#include "Materials/MaterialExpressionInputs.h"
#include "Materials/Material.h"
#include "MaterialGraph.h"
#include "Materials/MaterialExpressionEditing.h"
#include "MaterialGraphNodeDisplay.h"

namespace Durin::MaterialEditor
{
	using namespace GraphEditInternals;

	namespace
	{
		auto ApplyPositions(const DMaterialGraph& Graph, std::span<const FMaterialGraphNodePosition> Positions,
			FMaterialGraphPresentation& Presentation, std::string* OutError) -> bool
		{
			for (const auto& Position : Positions)
			{
				const auto* Node = Graph.ResolveNode(Position.Node);
				if (!Node)
					return FailWithError(OutError, "A moved material graph node does not exist.");
				if (Position.X < -MaterialGraphPresentationCoordinateLimit || Position.X > MaterialGraphPresentationCoordinateLimit
					|| Position.Y < -MaterialGraphPresentationCoordinateLimit || Position.Y > MaterialGraphPresentationCoordinateLimit)
					return FailWithError(OutError, "A material graph position is outside the supported coordinate range.");
				const auto Id = Node->GetView().Node.Id;
				const auto It = std::ranges::find(Presentation.Nodes, Id, &FMaterialGraphNodePresentation::NodeId);
				if (It == Presentation.Nodes.end()) Presentation.Nodes.push_back({Id, Position.X, Position.Y});
				else { It->X = Position.X; It->Y = Position.Y; }
			}
			return true;
		}

	}

	auto FMaterialGraphGeometry::GetMetrics()
		-> const FMaterialGraphCanvasMetrics&
	{
		static constexpr FMaterialGraphCanvasMetrics Metrics;
		return Metrics;
	}

	auto FMaterialGraphGeometry::GetNodeHeight(uint32 InputCount) -> float
	{
		const FMaterialGraphCanvasMetrics& Metrics = GetMetrics();
		return Metrics.HeaderHeight + Metrics.SecondaryHeight
			+ Metrics.BodyPadding * 2.0f
			+ Metrics.PinRowHeight * std::max(1u, InputCount);
	}

	auto FMaterialGraphGeometry::SelectDetailLevel(
		float Zoom,
		EMaterialGraphDetailLevel Previous) -> EMaterialGraphDetailLevel
	{
		if (Previous == EMaterialGraphDetailLevel::Overview)
			return Zoom > 0.48f ? EMaterialGraphDetailLevel::Editing : Previous;
		return Zoom < 0.42f ? EMaterialGraphDetailLevel::Overview : EMaterialGraphDetailLevel::Editing;
	}

	auto DMaterialGraph::MoveSelection(std::span<const FMaterialGraphNodePosition> Positions,
		bool bShouldTransact, std::string* OutError) const -> bool
	{
		if (!CanApplyEditorEdit()) return FailWithError(OutError, "Editor edits are unavailable.");
		if (OutError) OutError->clear();
		if (!Owner.IsValid()) return FailWithError(OutError, "The material graph owner is no longer available.");
		if (Positions.empty()) return true;
		return CommitPositions(Positions, bShouldTransact, false, "Move Material Nodes", OutError);
	}

	auto DMaterialGraph::CommitPositions(std::span<const FMaterialGraphNodePosition> Positions,
		bool bShouldTransact, bool bAuthorDefaultPositions, std::string_view Description, std::string* OutError) const -> bool
	{
		auto& Asset = *Owner.Get();
		auto* Material = Cast<DMaterial>(&Asset);
		const auto& Expressions = FMaterialExpressionEditing::GetExpressions(Asset);
		std::unordered_set<FGuid> Requested;
		std::vector<std::pair<DMaterialExpression*, const FMaterialGraphNodePosition*>> Changes;
		const FMaterialGraphNodePosition* RootPosition = nullptr;
		for (const auto& Position : Positions)
		{
			const auto* Node = ResolveNode(Position.Node);
			if (!Node) return FailWithError(OutError, "A moved material graph node does not exist.");
			const auto Id = Node->GetView().Node.Id;
			if (!Requested.insert(Id).second)
				return FailWithError(OutError, "A material graph move request contains a duplicate node GUID.");
			if (Position.X < -MaterialGraphPresentationCoordinateLimit || Position.X > MaterialGraphPresentationCoordinateLimit
				|| Position.Y < -MaterialGraphPresentationCoordinateLimit || Position.Y > MaterialGraphPresentationCoordinateLimit)
				return FailWithError(OutError, "A material graph position is outside the supported coordinate range.");
			if (Material && Id == RootViewId)
			{
				if (Material->GetRootPosition() != std::pair{Position.X, Position.Y}) RootPosition = &Position;
				continue;
			}
			auto* Expression = FindMaterialExpression(Expressions, Id);
			if (!Expression || Expression != Node->GetMaterialExpression())
				return FailWithError(OutError, "A moved material graph node no longer belongs to the asset.");
			const auto& Before = Node->GetView().Presentation;
			if (Before.X != Position.X || Before.Y != Position.Y || (bAuthorDefaultPositions && !Expression->EditorLayout.bAuthored))
				Changes.emplace_back(Expression, &Position);
		}
		if (!RootPosition && Changes.empty()) return true;
		std::vector<DObject*> Objects;
		if (RootPosition) Objects.push_back(Material);
		for (const auto& Change : Changes) Objects.push_back(Change.first);
		const auto Result = RecordGraphObjects(Asset, bShouldTransact, Description, Objects, /*bBatchGraphChanges=*/true, [&]() -> FMaterialGraphCommandResult {
			std::vector<FGuid> MovedNodes;
			MovedNodes.reserve(Changes.size());
			for (const auto& [Expression, Position] : Changes)
			{
				auto& Layout = Expression->EditorLayout;
				Layout.bAuthored = true;
				Layout.X = Position->X;
				Layout.Y = Position->Y;
				MovedNodes.push_back(Expression->Id);
			}
			if (RootPosition) Material->SetRootPosition(RootPosition->X, RootPosition->Y);
			else Asset.MarkPackageDirty();
			if (!MovedNodes.empty()) GetMaterialGraphChangeSource(Asset).PublishPositions(Asset, MovedNodes);
			return {};
		});
		if (!Result) return FailWithError(OutError, Result.Message);
		return true;
	}

	auto DMaterialGraph::CalculateLayout(
		std::span<const FGuid> NodeIds,
		FMaterialGraphPresentation& OutPresentation, std::string* OutError) const -> bool
	{
		if (OutError) OutError->clear();
		if (!Owner.IsValid()) return FailWithError(OutError, "The material graph owner is no longer available.");
		OutPresentation = ReadGraphPresentation(*Owner.Get());
		std::vector<FMaterialGraphNodePosition> Positions;
		if (!CalculateLayoutPositions(NodeIds, OutPresentation, Positions, OutError)) return false;
		return ApplyPositions(*this, Positions, OutPresentation, OutError);
	}

	auto DMaterialGraph::CalculateLayoutPositions(std::span<const FGuid> NodeIds, const FMaterialGraphPresentation& Presentation,
		std::vector<FMaterialGraphNodePosition>& Positions, std::string* OutError) const -> bool
	{
		struct FLayoutNode
		{
			FGuid Id;
			std::vector<FGuid> Inputs;
			float Width, Height;
			size_t Pending = 0;
			uint32 Distance = 0;
		};
		std::vector<FLayoutNode> Nodes;
		for (const auto& GraphNode : GetNodes())
		{
			auto* Expression = GraphNode->MaterialExpression.Get();
			const auto& Visual = GraphNode->GetView();
			FLayoutNode Node{Visual.Node.Id, {}, GraphNodeWidth(Visual), GraphNodeHeight(Visual)};
			// Retained inputs still constrain layout when the current root mode hides their pins.
			const auto AddInput = [&](const FMaterialExpressionInput& Input) {
				if (const auto* Source = Input.Expression.Get()) Node.Inputs.push_back(Source->Id);
			};
			if (Expression) VisitStoredMaterialInputs(*Expression, AddInput);
			else if (auto* Material = Cast<DMaterial>(Owner.Get())) FMaterialExpressionEditing::VisitRootConnections(*Material, AddInput);
			Nodes.push_back(std::move(Node));
		}
		std::unordered_map<FGuid, FLayoutNode*> ById;
		for (auto& Node : Nodes) ById.emplace(Node.Id, &Node);
		const auto FindLayoutNode = [&](const FGuid& Id) -> FLayoutNode* {
			const auto It = ById.find(Id);
			return It == ById.end() ? nullptr : It->second;
		};
		std::unordered_set<FGuid> Requested(NodeIds.begin(), NodeIds.end());
		if (NodeIds.empty())
			for (const FLayoutNode& Node : Nodes)
				Requested.insert(Node.Id);
		if (Requested.size() != (NodeIds.empty() ? Nodes.size() : NodeIds.size()))
			return FailWithError(OutError, "The material graph layout request contains duplicate node GUIDs.");
		for (const FGuid& Id : Requested)
			if (!FindLayoutNode(Id))
				return FailWithError(OutError, "A material graph layout node does not exist.");

		std::unordered_map<FGuid, std::vector<FGuid>> Consumers;
		for (const FLayoutNode& Node : Nodes)
			for (const FGuid& Input : Node.Inputs)
				Consumers[Input].push_back(Node.Id);
		// Traverse from sinks so long chains do not consume the editor call stack.
		std::vector<FLayoutNode*> Ready;
		for (auto& Node : Nodes)
			if (auto It = Consumers.find(Node.Id); It != Consumers.end())
				Node.Pending = It->second.size();
			else Ready.push_back(&Node);
		uint32 MaximumDistance = 0;
		while (!Ready.empty())
		{
			const auto* Node = Ready.back();
			Ready.pop_back();
			const uint32 Distance = Node->Distance;
			MaximumDistance = std::max(MaximumDistance, Distance);
			for (const auto& Input : Node->Inputs)
			{
				auto* Source = FindLayoutNode(Input);
				if (!Source) continue;
				Source->Distance = std::max(Source->Distance, Distance + 1);
				if (--Source->Pending == 0) Ready.push_back(Source);
			}
		}
		if (std::ranges::any_of(Nodes, [](const auto& Node) { return Node.Pending != 0; }))
			return FailWithError(OutError, "Material graph layout requires acyclic connections.");

		std::map<uint32, std::vector<FGuid>> Columns;
		for (const FGuid& Id : Requested)
			Columns[MaximumDistance - ById.at(Id)->Distance].push_back(Id);
		std::unordered_map<FGuid, uint32> NodeColumns;
		std::unordered_map<FGuid, size_t> Ranks;
		for (auto& [Column, Nodes] : Columns)
		{
			std::ranges::sort(Nodes, [&](const FGuid& A, const FGuid& B) {
				return std::pair(A == RootViewId, A) < std::pair(B == RootViewId, B);
			});
			for (size_t Index = 0; Index < Nodes.size(); ++Index)
			{
				NodeColumns.emplace(Nodes[Index], Column);
				Ranks[Nodes[Index]] = Index;
			}
		}

		auto Median = [&](const FGuid& Id, uint32 NeighborColumn,
			bool bUseInputs) -> float {
			std::vector<size_t> NeighborRanks;
			if (bUseInputs)
			{
				const FLayoutNode* Node = FindLayoutNode(Id);
				if (Node)
					for (const FGuid& Input : Node->Inputs)
						if (NodeColumns.contains(Input)
							&& NodeColumns[Input] == NeighborColumn)
							NeighborRanks.push_back(Ranks[Input]);
			}
			else if (const auto It = Consumers.find(Id); It != Consumers.end())
			{
				for (const FGuid& Consumer : It->second)
					if (NodeColumns.contains(Consumer)
						&& NodeColumns[Consumer] == NeighborColumn)
						NeighborRanks.push_back(Ranks[Consumer]);
			}
			if (NeighborRanks.empty()) return static_cast<float>(Ranks[Id]);
			std::ranges::sort(NeighborRanks);
			const size_t Middle = NeighborRanks.size() / 2;
			if (NeighborRanks.size() % 2) return static_cast<float>(NeighborRanks[Middle]);
			return (static_cast<float>(NeighborRanks[Middle - 1])
				+ static_cast<float>(NeighborRanks[Middle])) * 0.5f;
		};
		auto SortColumn = [&](uint32 Column, uint32 NeighborColumn,
			bool bUseInputs) {
			auto It = Columns.find(Column);
			if (It == Columns.end()) return;
			auto& Nodes = It->second;
			const auto PreviousRanks = Ranks;
			std::ranges::stable_sort(Nodes, [&](const FGuid& A, const FGuid& B) {
				const float MedianA = Median(A, NeighborColumn, bUseInputs);
				const float MedianB = Median(B, NeighborColumn, bUseInputs);
				if (MedianA != MedianB) return MedianA < MedianB;
				if (PreviousRanks.at(A) != PreviousRanks.at(B))
					return PreviousRanks.at(A) < PreviousRanks.at(B);
				return A < B;
			});
			for (size_t Index = 0; Index < Nodes.size(); ++Index)
				Ranks[Nodes[Index]] = Index;
		};
		if (!Columns.empty())
			for (uint32 Sweep = 0; Sweep < 4; ++Sweep)
			{
				for (auto It = std::next(Columns.begin()); It != Columns.end(); ++It)
					SortColumn(It->first, std::prev(It)->first, true);
				for (auto It = Columns.rbegin(); It != Columns.rend(); ++It)
				{
					const auto Next = std::next(It);
					if (Next != Columns.rend()) SortColumn(Next->first, It->first, false);
				}
			}

		const FMaterialGraphCanvasMetrics& Metrics = FMaterialGraphGeometry::GetMetrics();
		struct FRect { float MinX; float MinY; float MaxX; float MaxY; };
		std::vector<FRect> Occupied;
		if (!NodeIds.empty() && !Requested.contains(RootViewId))
			if (const auto* Root = GetRootNode())
			{
				const auto& View = Root->GetView();
				const auto& P = View.Presentation;
				Occupied.push_back({static_cast<float>(P.X), static_cast<float>(P.Y), P.X + GraphNodeWidth(View), P.Y + GraphNodeHeight(View)});
			}
		if (!NodeIds.empty())
			for (const FMaterialGraphNodePresentation& Existing : Presentation.Nodes)
				if (!Requested.contains(Existing.NodeId))
				{
					const FLayoutNode* Node = FindLayoutNode(Existing.NodeId);
					if (!Node) continue;
					Occupied.push_back({static_cast<float>(Existing.X), static_cast<float>(Existing.Y),
						Existing.X + Node->Width,
						Existing.Y + Node->Height});
				}
		for (auto& [Column, Nodes] : Columns)
		{
			float Y = 0.0f;
			for (const FGuid& Id : Nodes)
			{
				const FLayoutNode* Node = FindLayoutNode(Id);
				const float Height = Node ? Node->Height : Metrics.HeaderHeight;
				const float X = Column * (Metrics.NodeWidth + Metrics.ColumnGap);
				for (size_t Attempt = 0; Attempt <= Occupied.size(); ++Attempt)
				{
					const FRect Candidate{X, Y, X + (Node ? Node->Width : Metrics.NodeWidth), Y + Height};
					const auto Collision = std::ranges::find_if(Occupied,
						[&](const FRect& Rect) {
							return Candidate.MinX < Rect.MaxX && Candidate.MaxX > Rect.MinX
								&& Candidate.MinY < Rect.MaxY && Candidate.MaxY > Rect.MinY;
						});
					if (Collision == Occupied.end()) break;
					Y = Collision->MaxY + Metrics.RowGap;
					if (Attempt == Occupied.size())
						return FailWithError(OutError, "The selected material graph layout has no collision-free placement.");
				}
				Positions.push_back({Id, static_cast<int32>(std::round(X)),
					static_cast<int32>(std::round(Y))});
				Occupied.push_back({X, Y, X + (Node ? Node->Width : Metrics.NodeWidth), Y + Height});
				Y += Height + Metrics.RowGap;
			}
		}
		return true;
	}

	auto DMaterialGraph::Layout(std::span<const FGuid> NodeIds,
		bool bShouldTransact, std::string* OutError) const -> bool
	{
		if (OutError) OutError->clear();
		if (!CanApplyEditorEdit()) return FailWithError(OutError, "Editor edits are unavailable.");
		if (!Owner.IsValid()) return FailWithError(OutError, "The material graph owner is no longer available.");
		auto Presentation = ReadGraphPresentation(*Owner.Get());
		std::vector<FMaterialGraphNodePosition> Positions;
		if (!CalculateLayoutPositions(NodeIds, Presentation, Positions, OutError)) return false;
		return CommitPositions(Positions, bShouldTransact, true, "Layout Graph Nodes", OutError);
	}
}
