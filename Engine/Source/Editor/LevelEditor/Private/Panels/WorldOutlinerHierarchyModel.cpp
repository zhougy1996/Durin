#include "Panels/WorldOutlinerHierarchyModel.h"

#include "Widgets/MonaTreeSearch.h"

namespace Durin::LevelEditor
{
	template<typename T>
	static auto RowLess(const T& Left, const T& Right) -> bool
	{
		const bool bLeftFolder = std::holds_alternative<FGuid>(Left.Key);
		const bool bRightFolder = std::holds_alternative<FGuid>(Right.Key);
		if (bLeftFolder != bRightFolder) return bLeftFolder;
		if (Left.Name != Right.Name || bLeftFolder) return Left.Name < Right.Name;
		return std::get<TObjectKey<AActor>>(Left.Key) < std::get<TObjectKey<AActor>>(Right.Key);
	}

	auto FWorldOutlinerHierarchyModel::ResetForLevel() -> void
	{
		// The query belongs to the outliner, expanded keys belong to the level.
		ExpandedKeys = {LevelRootKey};
		Rebuild({});
	}

	auto FWorldOutlinerHierarchyModel::Rebuild(std::span<const FInput> Inputs) -> void
	{
		auto Previous = std::move(Nodes);
		auto PreviousIndices = std::move(KeyToNode);
		Nodes.clear();
		RootNodeIndices.clear();
		KeyToNode.clear();

		std::vector<FInput> SortedInputs(Inputs.begin(), Inputs.end());
		std::unordered_set<FKey> SeenKeys;
		std::erase_if(SortedInputs, [&SeenKeys](const FInput& Input) {
			const auto* FolderId = std::get_if<FGuid>(&Input.Key);
			const bool bValid = FolderId ? FolderId->IsValid() : Input.Key != LevelRootKey;
			return !bValid || !SeenKeys.insert(Input.Key).second;
		});
		std::ranges::stable_sort(SortedInputs, RowLess<FInput>);

		Nodes.reserve(SortedInputs.size());
		KeyToNode.reserve(SortedInputs.size());
		for (const FInput& Input : SortedInputs)
		{
			const uint32 NodeIndex = static_cast<uint32>(Nodes.size());
			const auto It = PreviousIndices.find(Input.Key);
			if (It == PreviousIndices.end() && std::holds_alternative<FGuid>(Input.Key)) ExpandedKeys.insert(Input.Key);
			auto Node = It == PreviousIndices.end() ? std::make_shared<FNode>() : std::move(Previous[It->second]);
			*Node = {.Key = Input.Key, .Name = Input.Name, .TypeLabel = Input.TypeLabel};
			Nodes.push_back(std::move(Node));
			KeyToNode.emplace(Input.Key, NodeIndex);
		}

		for (uint32 NodeIndex = 0; NodeIndex < Nodes.size(); ++NodeIndex)
		{
			const FInput& Input = SortedInputs[NodeIndex];
			if (const auto It = KeyToNode.find(Input.ParentKey); It != KeyToNode.end() && It->second != NodeIndex)
				Nodes[NodeIndex]->Parent = It->second;
		}

		// Break malformed parent cycles at one edge so every node remains reachable from a root.
		std::vector<uint8> VisitState(Nodes.size(), 0);
		std::vector<uint32> Path;
		Path.reserve(Nodes.size());
		for (uint32 StartIndex = 0; StartIndex < Nodes.size(); ++StartIndex)
		{
			if (VisitState[StartIndex] != 0) continue;
			Path.clear();
			uint32 NodeIndex = StartIndex;
			while (NodeIndex != InvalidNodeIndex && VisitState[NodeIndex] == 0)
			{
				VisitState[NodeIndex] = 1;
				Path.push_back(NodeIndex);
				NodeIndex = Nodes[NodeIndex]->Parent;
			}
			if (NodeIndex != InvalidNodeIndex && VisitState[NodeIndex] == 1)
				Nodes[Path.back()]->Parent = InvalidNodeIndex;
			for (uint32 PathNode : Path) VisitState[PathNode] = 2;
		}

		RootNodeIndices.reserve(Nodes.size());
		for (uint32 NodeIndex = 0; NodeIndex < Nodes.size(); ++NodeIndex)
		{
			const uint32 ParentIndex = Nodes[NodeIndex]->Parent;
			if (ParentIndex == InvalidNodeIndex)
				RootNodeIndices.push_back(NodeIndex);
			else
				Nodes[ParentIndex]->Children.push_back(NodeIndex);
		}

		std::erase_if(ExpandedKeys, [this](const auto& Key) { return Key != LevelRootKey && !Contains(Key); });
		RefreshVisibility();
	}

	auto FWorldOutlinerHierarchyModel::ApplyChanges(std::span<const FKey> Removed, std::span<const FInput> Changed) -> bool
	{
		auto Siblings = [this](uint32 Parent) -> std::vector<uint32>& {
			return Parent == InvalidNodeIndex ? RootNodeIndices : Nodes[Parent]->Children;
		};

		// Cut old edges as a batch. Deleting a folder can promote children and
		// retire several nested folders in the same drain, in any event order.
		auto Unlink = [&](const FKey& Key) {
			const auto Index = FindIndex(Key);
			if (Index == InvalidNodeIndex) return;
			std::erase(Siblings(Nodes[Index]->Parent), Index);
			Nodes[Index]->Parent = InvalidNodeIndex;
		};
		for (const auto& Key : Removed) Unlink(Key);
		for (const auto& Input : Changed) Unlink(Input.Key);

		// Dense storage is private to this publication. Only keys survive a refresh.
		for (const FKey& Key : Removed)
		{
			const auto It = KeyToNode.find(Key);
			if (It == KeyToNode.end()) continue;
			const uint32 Index = It->second;
			if (!Nodes[Index]->Children.empty()) return false;
			KeyToNode.erase(It);
			ExpandedKeys.erase(Key);
			const uint32 Last = static_cast<uint32>(Nodes.size() - 1);
			if (Index != Last)
			{
				Nodes[Index] = std::move(Nodes.back());
				const FNode& Moved = *Nodes[Index];
				KeyToNode.at(Moved.Key) = Index;
				std::ranges::replace(Siblings(Moved.Parent), Last, Index);
				for (uint32 Child : Moved.Children) Nodes[Child]->Parent = Index;
			}
			Nodes.pop_back();
		}

		// Register all additions first so a child can arrive before its parent.
		for (const FInput& Input : Changed)
		{
			if (Input.Key == LevelRootKey || Input.Key == FKey{FGuid{}}) return false;
			if (KeyToNode.try_emplace(Input.Key, static_cast<uint32>(Nodes.size())).second)
			{
				if (std::holds_alternative<FGuid>(Input.Key)) ExpandedKeys.insert(Input.Key);
				Nodes.push_back(std::make_shared<FNode>(FNode{.Key = Input.Key}));
			}
		}

		for (const FInput& Input : Changed)
		{
			const uint32 Index = KeyToNode.at(Input.Key);
			FNode& Node = *Nodes[Index];
			Node.Name = Input.Name;
			Node.TypeLabel = Input.TypeLabel;
			if (Input.ParentKey != LevelRootKey)
			{
				const auto It = KeyToNode.find(Input.ParentKey);
				if (It == KeyToNode.end()) return false;
				for (uint32 Ancestor = It->second; Ancestor != InvalidNodeIndex; Ancestor = Nodes[Ancestor]->Parent)
					if (Ancestor == Index) return false;
				Node.Parent = It->second;
			}
			auto& Rows = Siblings(Node.Parent);
			const auto Position = std::ranges::lower_bound(Rows, Index, [this](uint32 A, uint32 B) {
				return RowLess(*Nodes[A], *Nodes[B]);
			});
			Rows.insert(Position, Index);
		}
		if (!CachedFilter.empty()) RefreshVisibility();
		return true;
	}

	auto FWorldOutlinerHierarchyModel::Position(const FKey& Key) const -> std::pair<uint32, uint32>
	{
		const auto Index = FindIndex(Key);
		if (Index == InvalidNodeIndex) return {InvalidNodeIndex, InvalidNodeIndex};
		const auto Parent = Nodes[Index]->Parent;
		const auto& Siblings = Parent == InvalidNodeIndex ? RootNodeIndices : Nodes[Parent]->Children;
		const auto Slot = std::ranges::lower_bound(Siblings, Index, [this](uint32 A, uint32 B) {
			return RowLess(*Nodes[A], *Nodes[B]);
		});
		return {Parent, static_cast<uint32>(Slot - Siblings.begin())};
	}

	auto FWorldOutlinerHierarchyModel::SetExpanded(const FKey& Key, bool bExpanded) -> void
	{
		if (bExpanded) ExpandedKeys.insert(Key);
		else ExpandedKeys.erase(Key);
	}

	auto FWorldOutlinerHierarchyModel::SetAllExpanded(bool bExpanded) -> void
	{
		ExpandedKeys.clear();
		if (!bExpanded) return;
		ExpandedKeys.insert(LevelRootKey);
		for (const auto& Node : Nodes)
			if (!Node->Children.empty() || std::holds_alternative<FGuid>(Node->Key)) ExpandedKeys.insert(Node->Key);
	}

	auto FWorldOutlinerHierarchyModel::SetFilter(std::string_view Filter) -> void
	{
		CachedFilter = Filter;
		RefreshVisibility();
	}

	auto FWorldOutlinerHierarchyModel::RefreshVisibility() -> void
	{
		const std::string_view Filter = CachedFilter;
		FilterExpansion.clear();
		if (Filter.empty())
		{
			FilterVisibility.clear();
			return;
		}
		FilterVisibility.assign(Nodes.size(), 0);
		FilterExpansion.insert(LevelRootKey);

		// Mark each ancestor once, even for a deep chain of matches.
		for (uint32 Index = 0; Index < Nodes.size(); ++Index)
		{
			const auto& Node = *Nodes[Index];
			if (FMonaTreeSearch::Match(Node.Name, Node.TypeLabel, Filter) == FMonaTreeSearch::EMatch::None) continue;
			if (!FilterVisibility[Index]) FilterVisibility[Index] = Visible;
			for (uint32 Parent = Node.Parent; Parent != InvalidNodeIndex; Parent = Nodes[Parent]->Parent)
			{
				if (FilterVisibility[Parent] == Ancestor) break;
				FilterVisibility[Parent] = Ancestor;
				FilterExpansion.insert(Nodes[Parent]->Key);
			}
		}
	}

	auto FWorldOutlinerHierarchyModel::IsNodeVisible(uint32 NodeIndex) const -> bool
	{
		return NodeIndex < Nodes.size() && (CachedFilter.empty() || FilterVisibility[NodeIndex] != 0);
	}

	auto FWorldOutlinerHierarchyModel::Contains(const FKey& Key) const -> bool
	{
		return KeyToNode.contains(Key);
	}
} // namespace Durin::LevelEditor
