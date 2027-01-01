#include "PropertyEditor/MDetailsViewBase.h"
#include "Widgets/MTreeView.h"
#include "PropertyEditor/DetailLayoutNode.h"
#include "DObject/Class.h"
#include "Engine/Actor.h"

namespace Durin
{
	using namespace PropertyEditor;

	auto MDetailsViewBase::ConstructTreeView() -> void
	{
		auto Weak = WeakView();
		DetailTree = MNew<MTreeView<std::shared_ptr<FDetailTreeNode>>>({.ItemHeight = 24, .TreeItemsSource = &RootTreeNodes,
			.OnGenerateRow = [Weak](const auto& Node, const auto& Owner) {
				auto Self = Weak.lock();
				require(Self);
				return Self->OnGenerateRowForDetailTree(Node, Owner);
			},
			.OnGetChildren = [](const auto& Node, auto& Out) { Out = Node->FilteredChildren; },
			.OnGetParent = [](const auto& Node) { return Node->Parent.lock(); },
			.OnRowReleased = [Weak](const auto& Widget) {
				if (auto Self = Weak.lock())
					Self->OnRowReleasedForDetailTree(std::static_pointer_cast<MDetailTableRowBase>(Widget));
			},
			.OnExpansionChanged = [](const auto& Node, bool Open) { Node->OnItemExpansionChanged(Open, true); }});
		DetailTree->EnableMeasuredRows();
		DetailTree->SetTabThroughRows(true);
		DetailTree->SetOnItemsProjected([Weak] {
			auto Self = Weak.lock();
			if (!Self || !Self->DetailTree || Self->DetailTree->IsTreeRefreshPending()) return;
			if (!Self->Anchor) return;
			Self->DetailTree->RestoreScrollAnchor(*Self->Anchor);
			Self->Anchor.reset();
		});
	}

	auto MDetailsViewBase::RetireTree() -> void
	{
		if (DetailTree) DetailTree->SetTreeItemsSource(nullptr);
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

		FDetailNodeList Expanded;
		std::vector<std::string> Path{DetailLayouts.Builders.front()->GetObject()->GetClass()->GetQualifiedName().ToString()};
		auto Register = [&](auto& Self, const auto& Node, const std::shared_ptr<FDetailTreeNode>& Parent) -> void {
			Node->View = WeakView();
			Node->Parent = Parent;
			const auto Group = Node->GetGroup();
			if (!Group.Id.empty()) Path.push_back(Group.Id);
			Node->ExpansionPath.clear();
			if (!Filtering && !Group.Id.empty() && (!Group.bInlineComponents || Group.bInitiallyCollapsed))
				Node->ExpansionPath = Path;
			Nodes.insert(Node);
			auto Row = std::static_pointer_cast<MDetailTableRowBase>(DetailTree->WidgetFromItem(Node));
			const bool Expandable = !Node->FilteredChildren.empty() || (Group.bInlineComponents && !Node->ExpansionPath.empty());
			const bool Rebuild = std::exchange(Node->bRebuildRow, false);
			if (Row && (Rebuild || Row->Bindings.NeedsRebuild() || (Row->Header && Row->Header->CanExpand() != Expandable)))
			{
				Row->Bindings.Current = false;
			}
			else if (Row && Row->Header) Row->Header->RefreshHeader(Group, Node->IsFavoriteGroup());
			if (!Node->FilteredChildren.empty() && Node->ShouldBeExpanded()) Expanded.push_back(Node);
			for (const auto& Child : Node->FilteredChildren) Self(Self, Child, Node);
			if (!Group.Id.empty()) Path.pop_back();
		};
		for (const auto& Node : RootTreeNodes) Register(Register, Node, nullptr);
		DetailTree->SetExpandedItems(Expanded);
	}

	auto MDetailsViewBase::OnGenerateRowForDetailTree(const std::shared_ptr<FDetailTreeNode>& Node,
		const std::shared_ptr<MTableViewBase>& OwnerTable) -> std::shared_ptr<MDetailTableRowBase>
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

	auto MDetailsViewBase::SetNodeExpansionState(const std::shared_ptr<FDetailTreeNode>& Node, bool Open) -> void
	{
		if (!DetailTree || DetailTree->IsTreeRefreshPending() || !Nodes.contains(Node)) return;
		if (Node->GetGroup().bInlineComponents)
		{
			Node->OnItemExpansionChanged(Open, true);
			if (auto Row = std::static_pointer_cast<MDetailTableRowBase>(DetailTree->WidgetFromItem(Node)))
				Row->Header->RefreshHeader(Node->GetGroup(), Node->IsFavoriteGroup());
		}
		else DetailTree->ExpandFromInput(Node, Open);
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
			FDetailNodeList Expanded;
			for (const auto& Node : Self->Nodes)
			{
				if (Node->FilteredChildren.empty()) continue;
				bool Next = Tree->IsItemExpanded(Node);
				if (Node->Parent.expired() && !Node->ExpansionPath.empty())
				{
					Next = Open;
					Node->OnItemExpansionChanged(Open, true);
				}
				if (Next) Expanded.push_back(Node);
			}
			Tree->SetExpandedItems(Expanded);
		};
		return {{"Expand All Categories", [Set] { Set(true); }}, {"Collapse All Categories", [Set] { Set(false); }}};
	}

	auto MDetailsViewBase::HasCapturedRow() const -> bool
	{
		if (DetailTree)
			for (size_t I = 0; I < DetailTree->GetNumRealizedRows(); ++I)
			{
				const auto Row = DetailTree->GetRealizedRowAt(I);
				if (static_cast<MDetailTableRowBase&>(*Row).HasCapturedControl()) return true;
			}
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
