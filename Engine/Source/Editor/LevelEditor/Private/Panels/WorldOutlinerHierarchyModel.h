#pragma once

#include "CoreMinimal.h"
#include "Misc/Guid.h"

namespace Durin::LevelEditor
{
	// Builds the searchable hierarchy and tracks its expansion independently of ImGui.
	class FWorldOutlinerHierarchyModel
	{
	public:
		static constexpr uint32 InvalidNodeIndex = ~uint32{0};
		using FKey = std::variant<const void*, FGuid>;
		static constexpr FKey LevelRootKey{};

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
			uint32 Depth = 0;
			uint32 TraversalBegin = 0;
			uint32 TraversalEnd = 0;
		};

		auto Reset() -> void;
		auto Rebuild(std::span<const FInput> Inputs) -> void;
		auto SetFilter(std::string_view Filter) -> void;
		auto IsExpanded(const FKey& Key) const -> bool;
		auto SetExpanded(const FKey& Key, bool bExpanded) -> void;
		auto SetAllExpanded(bool bExpanded) -> void;

		auto GetNodes() const -> std::span<const FNode> { return Nodes; }
		auto GetRootNodeIndices() const -> std::span<const uint32> { return RootNodeIndices; }
		auto GetFilter() const -> const std::string& { return CachedFilter; }
		auto Contains(const FKey& Key) const -> bool;
		auto IsNodeVisible(uint32 NodeIndex) const -> bool;
		auto IsDescendantOf(const void* Key, const void* CandidateAncestor) const -> bool;
		auto GetDepth(const void* Key) const -> uint32;

	private:
		auto FindNode(const FKey& Key) const -> uint32;

		std::vector<FNode> Nodes;
		std::vector<uint32> RootNodeIndices;
		std::unordered_map<FKey, uint32> KeyToNode;
		std::unordered_map<FKey, bool> RowExpansion;
		std::vector<uint8> FilterVisibility;
		std::string CachedFilter;
	};
} // namespace Durin::LevelEditor
