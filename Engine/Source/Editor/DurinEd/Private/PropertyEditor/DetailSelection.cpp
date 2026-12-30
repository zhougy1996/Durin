#include "PropertyEditor/DetailLayoutNode.h"
#include "PropertyEditor/DetailTreeTraversal.h"
#include "DObject/Property.h"

namespace Durin
{
	// Index only multi-selection placements. Tree edges, never keys, determine parentage.
	class FDetailIntersection
	{
	public:
		explicit FDetailIntersection(std::span<const std::shared_ptr<IDetailLayoutBuilder>> Layouts)
			: Count(Layouts.size())
		{
			if (Count == 1) return;
			using FKey = std::tuple<const FProperty*, uint32, std::string_view, bool, std::vector<std::string>>;
			std::map<FKey, std::vector<const FDetailTreeNode*>> Matches;
			std::vector<std::string> Path;
			for (size_t I = 0; I < Count; ++I)
			{
				const auto& Layout = *Layouts[I];
				WalkDetailTree(Layout.GetFilteredRootTreeNodes(), [&](const FDetailTreeNode& Node, auto VisitChildren) {
					const auto Group = Node.GetNodeType() == EDetailNodeType::Item ? FDetailGroup{} : Node.GetGroup();
					if (!Group.Id.empty()) Path.push_back(Group.Id);
					if (Node.GetNodeType() != EDetailNodeType::Item) VisitChildren();
					else if (auto* Object = Node.GetObject(); IsValid(Object))
					{
						const auto Row = Node.GetRow();
						const auto* Widget = Node.GetWidgetRow();
						const auto Id = Widget ? Widget->GetMultiObjectId() : std::string_view{};
						if (Row || (Widget && Widget->HasContent() && !Id.empty()))
						{
							auto& Slots = Matches[{Row ? Row->GetPropertyHandle()->GetProperty() : nullptr,
								Row ? Row->GetArrayIndex() : 0, Id, Layout.GetObject() == Object, Path}];
							if (Slots.size() == I) Slots.push_back(&Node);
							else if (Slots.size() > I) Slots[I] = nullptr;
						}
					}
					if (!Group.Id.empty()) Path.pop_back();
				});
			}
			for (auto& [Key, Slots] : Matches)
				if (Slots.size() == Count && std::ranges::find(Slots, nullptr) == Slots.end())
					ByNode.emplace(Slots.front(), std::move(Slots));
		}

		auto Generate(const FDetailNodeList& Nodes) const -> void
		{
			FDetailNodeGeneration Generation{*this};
			for (const auto& Entry : Nodes)
			{
				if (!Entry->MatchesSearch()) continue;
				const auto* Node = Entry.get();
				if (Count == 1) Generation.Matches = {&Node, 1};
				else
				{
					const auto Match = ByNode.find(Node);
					Generation.Matches = Match == ByNode.end() ? decltype(Generation.Matches){} : std::span(Match->second);
				}
				Node->GenerateChildren(Generation);
			}
			Generation.FlushFixed();
		}

	private:
		size_t Count;
		std::unordered_map<const FDetailTreeNode*, std::vector<const FDetailTreeNode*>> ByNode;
	};

	auto FDetailTreeNode::RequestRebuildChildren() const -> void
	{
		for (const auto& Node : Children) Node->RequestRebuildChildren();
	}

	auto FDetailTreeNode::GenerateChildren(FDetailNodeGeneration& Generation) const -> void
	{
		Generation.FlushFixed();
		Generation.Selection.Generate(Children);
	}

	auto FDetailLayoutData::FilterDetailLayout(const FDetailFilter& Query) const -> FDetailNodeList
	{
		FDetailNodeList Visible;
		for (const auto& Node : GetRootTreeNodes())
		{
			Node->Parent.reset();
			Node->FilterNode(Query);
			if (Node->GetVisibility() != ENodeVisibility::Visible) continue;
			if (Node->ShouldShowOnlyChildren()) Node->GetChildren(Visible);
			else Visible.push_back(Node);
		}
		return Visible;
	}

	auto FDetailLayoutData::GetRootTreeNodes() const -> FDetailNodeList
	{
		if (Builders.empty() || std::ranges::any_of(Builders, [](const auto& Layout) { return !Layout; })) return {};
		const auto Roots = Builders.front()->GetFilteredRootTreeNodes();
		FDetailIntersection(Builders).Generate(Roots);
		return Roots;
	}
}
