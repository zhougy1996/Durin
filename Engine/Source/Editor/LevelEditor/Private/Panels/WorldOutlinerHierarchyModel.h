#pragma once

#include "CoreMinimal.h"
#include "Misc/Guid.h"

namespace Durin::LevelEditor
{
	// Builds the searchable hierarchy and tracks its expansion independently of the view.
	class FWorldOutlinerHierarchyModel
	{
	public:
		static constexpr uint32 InvalidNodeIndex = ~uint32{0};
		using FKey = std::variant<uint64, FGuid>;
		static constexpr FKey LevelRootKey{uint64{0}};

		// Carries the stable identity and display metadata needed to build one hierarchy node.
		struct FInput
		{
			FKey Key;
			FKey ParentKey;
			std::string Name;
			std::string TypeLabel;
		};

		// Stores one flattened hierarchy row and indices into the same node array.
		struct FNode
		{
			FKey Key;
			std::string Name;
			std::string TypeLabel;
			std::vector<uint32> Children;
			uint32 Parent = InvalidNodeIndex;
		};

		auto ResetForLevel() -> void;
		auto Rebuild(std::span<const FInput> Inputs) -> void;
		// Supply one operation per actor or folder key. False requires a full rebuild before the next read.
		auto ApplyChanges(std::span<const FKey> Removed, std::span<const FInput> Changed) -> bool;
		auto SetFilter(std::string_view Filter) -> void;
		auto IsExpanded(const FKey& Key) const -> bool;
		auto SetExpanded(const FKey& Key, bool bExpanded) -> void;
		auto SetAllExpanded(bool bExpanded) -> void;

		auto GetNodes() const -> const std::vector<FNode>& { return Nodes; }
		auto GetRootNodeIndices() const -> const std::vector<uint32>& { return RootNodeIndices; }
		auto GetFilter() const -> const std::string& { return CachedFilter; }
		auto Contains(const FKey& Key) const -> bool;
		auto FindIndex(const FKey& Key) const -> uint32
		{
			const auto It = KeyToNode.find(Key);
			return It == KeyToNode.end() ? InvalidNodeIndex : It->second;
		}
		auto Position(const FKey& Key) const -> std::pair<uint32, uint32>;
		const auto& GetExpansionOverrides() const { return RowExpansion; }
		auto IsNodeVisible(uint32 NodeIndex) const -> bool;
		auto GetFilterBranches() const -> const std::vector<uint32>& { return FilterBranches; }
		auto HasVisibleChildren(uint32 Index) const -> bool
		{
			return CachedFilter.empty() ? !Nodes[Index].Children.empty() : FilterVisibility[Index] == Ancestor;
		}

	private:
		auto RefreshVisibility() -> void;
		std::vector<FNode> Nodes;
		std::vector<uint32> RootNodeIndices;
		std::unordered_map<FKey, uint32> KeyToNode;
		std::unordered_map<FKey, bool> RowExpansion;
		enum : uint8 { Visible = 1, Ancestor = 2 };
		std::vector<uint8> FilterVisibility;
		std::vector<uint32> FilterBranches;
		std::string CachedFilter;
	};
} // namespace Durin::LevelEditor
