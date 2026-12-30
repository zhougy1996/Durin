#include "PropertyEditor/MDetailsViewBase.h"
#include "PropertyEditor/DetailLayoutNode.h"
#include "DObject/Class.h"
#include "Engine/Actor.h"

namespace Durin
{
	using namespace PropertyEditor;
	using FId = FMonaListItemId;

	auto MDetailsViewBase::ConstructTreeView() -> void
	{
		auto Weak = WeakView();
		DetailTree = MNew<MTreeView>({.ItemHeight = 24,
			.OnGenerateRow = [Weak](FId Id, std::shared_ptr<MWidget>) -> std::shared_ptr<MWidget> {
				auto Self = Weak.lock();
				if (!Self) return {};
				auto It = Self->Nodes.find(Id.Value);
				if (It == Self->Nodes.end()) return {};
				return Self->OnGenerateRowForDetailTree(It->second, Self->DetailTree);
			},
			.OnRowReleased = [Weak](const auto& Widget) {
				if (auto Self = Weak.lock())
					Self->OnRowReleasedForDetailTree(std::static_pointer_cast<MDetailTableRowBase>(Widget));
			}});
		DetailTree->EnableMeasuredRows();
		DetailTree->SetTabThroughRows(true);
		DetailTree->SetOnExpansionChanged([Weak](FId Id, bool Open) {
			if (auto Self = Weak.lock()) Self->OnItemExpansionChanged(Id, Open);
		});
		DetailTree->SetOnItemsProjected([Weak] {
			auto Self = Weak.lock();
			if (!Self || !Self->DetailTree || Self->DetailTree->IsTreeRefreshPending()) return;
			for (const auto& Widget : Self->DetailTree->GetRealizedRows())
			{
				auto& Row = static_cast<MDetailTableRowBase&>(*Widget);
				auto It = Self->Nodes.find(Row.NodeId);
				if (Row.Header && It != Self->Nodes.end())
					Row.Header->RefreshHeader(It->second->GetGroup(), It->second->IsFavoriteGroup());
			}
			if (!Self->Anchor) return;
			Self->DetailTree->RestoreScrollAnchor(*Self->Anchor);
			Self->Anchor.reset();
		});
	}

	auto MDetailsViewBase::RetireTree() -> void
	{
		Provider.reset();
		Nodes.clear();
		RootTreeNodes.clear();
		Anchor.reset();
		FilterBindings = {};
		EditorBindings = {};
		Permissions.clear();
		Watches.reset();
		DetailTree.reset();
	}

	auto MDetailsViewBase::PublishDetails(bool Filtering) -> void
	{
		if (RootTreeNodes.empty())
		{
			struct FEmptyNode final : FDetailTreeNode
			{
				auto GetNodeType() const -> EDetailNodeType override { return EDetailNodeType::Item; }
			};
			auto Empty = std::make_shared<FEmptyNode>();
			Empty->EmptyMessage = !Filtering ? "No properties."
				: Filters.Favorites && Filter.empty() && !Filters.Modified ? "No favorites yet." : "No matches.";
			RootTreeNodes.push_back(Empty);
		}

		std::vector<FId> Roots, Expanded;
		std::vector<std::string> Path{DetailLayouts.Builders.front()->GetObject()->GetClass()->GetQualifiedName().ToString()};
		auto Register = [&](auto& Self, const auto& Node, const std::shared_ptr<FDetailTreeNode>& Parent) -> void {
			Node->View = WeakView();
			Node->Parent = Parent;
			const auto Group = Node->GetGroup();
			if (!Group.Id.empty()) Path.push_back(Group.Id);
			Node->ExpansionPath.clear();
			if (!Filtering && !Group.Id.empty() && (!Group.bInlineComponents || Group.bInitiallyCollapsed))
				Node->ExpansionPath = Path;
			if (Node->ItemId)
			{
				auto Row = std::static_pointer_cast<MDetailTableRowBase>(DetailTree->GetVisibleRow(FId{Node->ItemId}));
				const bool Expandable = !Node->FilteredChildren.empty() || (Group.bInlineComponents && !Node->ExpansionPath.empty());
				if (Row && (Row->Bindings.NeedsRebuild() || (Row->Header && Row->Header->CanExpand() != Expandable)))
					Node->ItemId = 0;
			}
			if (!Node->ItemId) Node->ItemId = ++NextId;
			require(Nodes.emplace(Node->ItemId, Node).second);
			if (!Node->FilteredChildren.empty() && Node->ShouldBeExpanded()) Expanded.push_back({Node->ItemId});
			for (const auto& Child : Node->FilteredChildren) Self(Self, Child, Node);
			if (!Group.Id.empty()) Path.pop_back();
		};
		for (const auto& Node : RootTreeNodes)
		{
			Register(Register, Node, nullptr);
			Roots.push_back({Node->ItemId});
		}

		auto Weak = WeakView();
		Provider = std::make_shared<FMonaTreeItemsSource::FProvider>();
		Provider->OnGetItem = [Weak](FId Id) -> std::optional<FMonaTreeItemsSource::FInfo> {
			auto Self = Weak.lock();
			if (!Self) return {};
			const auto It = Self->Nodes.find(Id.Value);
			if (It == Self->Nodes.end()) return {};
			auto Parent = It->second->Parent.lock();
			return FMonaTreeItemsSource::FInfo{{Parent ? Parent->ItemId : 0}, false, !It->second->FilteredChildren.empty()};
		};
		Provider->OnGetChildren = [Weak](FId Id, auto& Out) {
			if (auto Self = Weak.lock()) Self->OnGetChildrenForDetailTree(Id, Out);
		};
		auto Source = FMonaTreeItemsSource::Bind(Roots, Provider, Nodes.size());
		if (!Source || !DetailTree->RequestTreeRefresh(Source, std::move(Expanded)))
		{
			Provider.reset();
			Nodes.clear();
			Anchor.reset();
			Filters.Dirty = true;
		}
	}

	auto MDetailsViewBase::OnGetChildrenForDetailTree(FId Parent, std::vector<FMonaTreeItemsSource::FChild>& Out) const -> void
	{
		auto It = Nodes.find(Parent.Value);
		if (It == Nodes.end()) return;
		for (const auto& Child : It->second->FilteredChildren)
			Out.push_back({{Child->ItemId}, false, !Child->FilteredChildren.empty()});
	}

	auto MDetailsViewBase::OnGenerateRowForDetailTree(const std::shared_ptr<FDetailTreeNode>& Node,
		const std::shared_ptr<MTreeView>& OwnerTable) -> std::shared_ptr<MDetailTableRowBase>
	{
		auto Row = Node->GenerateWidgetForTableView(OwnerTable, true);
		EditorBindings.Include(Row->Bindings);
		return Row;
	}

	auto MDetailsViewBase::OnRowReleasedForDetailTree(const std::shared_ptr<MDetailTableRowBase>& Row) -> void
	{
		Row->Bindings.Current = false;
		EditorBindings.RemoveRetired();
		Row->ReleaseContent();
	}

	auto MDetailsViewBase::OnItemExpansionChanged(FId Id, bool Open) -> void
	{
		if (auto It = Nodes.find(Id.Value); It != Nodes.end()) It->second->OnItemExpansionChanged(Open, true);
	}

	auto MDetailsViewBase::SetNodeExpansionState(const std::shared_ptr<FDetailTreeNode>& Node, bool Open) -> void
	{
		if (!DetailTree || DetailTree->IsTreeRefreshPending() || !Nodes.contains(Node->ItemId)) return;
		if (Node->GetGroup().bInlineComponents)
		{
			Node->OnItemExpansionChanged(Open, true);
			if (auto Row = std::static_pointer_cast<MDetailTableRowBase>(DetailTree->GetVisibleRow(FId{Node->ItemId})))
				Row->Header->RefreshHeader(Node->GetGroup(), Node->IsFavoriteGroup());
		}
		else DetailTree->ExpandFromInput({Node->ItemId}, Open);
	}

	auto MDetailsViewBase::CategoryActions() -> std::vector<FDetailMenuItem>
	{
		if (std::ranges::none_of(RootTreeNodes, [](const auto& Root) {
			return !Root->ExpansionPath.empty() && !Root->FilteredChildren.empty();
		})) return {};
		auto Set = [Weak = WeakView()](bool Open) {
			auto Self = Weak.lock();
			if (!Self || !Self->DetailTree || Self->DetailTree->IsTreeRefreshPending()) return;
			auto Tree = Self->DetailTree;
			std::vector<FId> Expanded;
			for (const auto& [Key, Node] : Self->Nodes)
			{
				if (Node->FilteredChildren.empty()) continue;
				const FId Id{Key};
				bool Next = Tree->IsItemExpanded(Id);
				if (Node->Parent.expired() && !Node->ExpansionPath.empty())
				{
					Next = Open;
					Self->OnItemExpansionChanged(Id, Open);
				}
				if (Next) Expanded.push_back(Id);
			}
			Tree->RequestTreeRefresh(Tree->GetTreeItemsSource(), std::move(Expanded));
		};
		return {{"Expand All Categories", [Set] { Set(true); }}, {"Collapse All Categories", [Set] { Set(false); }}};
	}

	auto MDetailsViewBase::HasCapturedRow() const -> bool
	{
		if (DetailTree)
			for (const auto& Row : DetailTree->GetRealizedRows())
				if (static_cast<MDetailTableRowBase&>(*Row).HasCapturedControl()) return true;
		return false;
	}

	auto MDetailsViewBase::UpdateChildrenAfterLayout() -> void
	{
		if (!DetailTree) return;
		ColumnSize->bDeferReflow = HasCapturedRow();
		const float Width = GetArrangedGeometry().GetLocalSize().x;
		if (!ColumnSize->bDeferReflow && Width > 0 && Width != PreviousWidth)
		{
			PreviousWidth = Width;
			RequestRevealFocus();
		}
	}
}
