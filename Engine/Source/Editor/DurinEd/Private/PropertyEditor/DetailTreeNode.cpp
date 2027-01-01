#include "PropertyEditor/DetailFilter.h"
#include "PropertyEditor/DetailLayoutNode.h"
#include "PropertyEditor/MDetailsViewBase.h"
#include "PropertyEditor/DetailRowLayout.h"
#include "DObject/Property.h"
#include "Engine/Actor.h"
#include "Widgets/MLabel.h"
#include "Widgets/MNumericDrag.h"

namespace Durin
{
	using namespace PropertyEditor;

	auto FDetailTreeNode::GetNodeName() const -> FName
	{
		if (const auto Handle = CreatePropertyHandle())
			if (auto* Field = Handle->GetProperty()) return Field->NamePrivate;
		return FName(GetGroup().Id);
	}

	auto FDetailTreeNode::CreatePropertyHandle() const -> std::shared_ptr<IPropertyHandle>
	{
		if (const auto* Binding = GetPropertyBinding()) return Binding->GetHandle();
		if (auto Row = GetRow())
		{
			auto Handle = Row->GetPropertyHandle();
			if (Handle && !Handle->GetIndexInArray())
				if (auto Fixed = Handle->AsFixedArray()) return Fixed->GetElement(Row->GetArrayIndex());
			return Handle;
		}
		return {};
	}

	auto FDetailTreeNode::FilterNode(const FDetailFilter& Filter) -> void
	{
		FilteredChildren.clear();
		bool HasContent = false;
		const auto Group = GetGroup();
		for (const auto& Child : Children)
		{
			if (!Child->bMatchesSearch) continue;
			Child->Parent = weak_from_this();
			Child->FilterNode(Filter);
			if (Child->Visibility != ENodeVisibility::Visible) continue;
			if (Child->ShouldShowOnlyChildren())
				Child->GetChildren(FilteredChildren);
			else if (Child->GetPropertyBinding() && (Group.bInlineComponents || static_cast<FDetailItemNode&>(*Child).IsHeadingCell()))
				HasContent = true;
			else FilteredChildren.push_back(Child);
		}
		Visibility = HasContent || !FilteredChildren.empty() ? ENodeVisibility::Visible : ENodeVisibility::HiddenDueToFiltering;
	}

	auto FDetailItemNode::RefreshPermission(uint64 Epoch) -> bool
	{
		if (PermissionEpoch == Epoch) return bPermissionChanged;
		const auto Handle = Editor->GetHandle();
		const auto Next = Handle ? Handle->GetEditState() : EPropertyEditState::ReadOnly;
		// A policy hook may advance the epoch again before filtering consumes the change.
		bPermissionChanged |= PermissionEpoch && EditState != Next;
		PermissionEpoch = Epoch;
		EditState = Next;
		return bPermissionChanged;
	}

	auto FDetailItemNode::FilterNode(const FDetailFilter& Filter) -> void
	{
		if (!Editor && !CustomWidget) return FDetailTreeNode::FilterNode(Filter);
		FilteredChildren.clear();
		Visibility = ENodeVisibility::ForcedHidden;
		if (!IsValid(GetObject())) return;
		const auto& Options = Filter.Options;
		if (Editor)
		{
			auto Owner = Parent.lock();
			Filter.Permissions.push_back(std::static_pointer_cast<FDetailItemNode>(shared_from_this()));
			if (RefreshPermission(Filter.PermissionEpoch))
			{
				// Inline axes and collection actions are mounted on their parent's row.
				if (Owner && (Owner->GetGroup().bInlineComponents || IsHeadingCell())) Owner->bRebuildRow = true;
				else bRebuildRow = true;
				bPermissionChanged = false;
			}
			if (EditState == EPropertyEditState::Hidden) return;
			Visibility = ENodeVisibility::HiddenDueToFiltering;
			FDetailFilterTarget Target(*Editor, Owner && Owner->GetGroup().bInlineComponents);
			Starred = Target.IsFavorite();
			if (Options.Favorites && !Starred) return;
			if (Target.Advanced && !Options.Advanced && !Filter.Filtering()) return;
			if (Options.Modified && !Target.MatchesModified(Filter.Watches, Filter.ModifiedChanged)) return;
		}
		else
		{
			if (!CustomWidget->IsAvailable(Filter.ShowFunctions)) return;
			if (Options.RestrictsRows())
			{
				Visibility = ENodeVisibility::HiddenDueToFiltering;
				return;
			}
		}
		Visibility = ENodeVisibility::Visible;
	}

	auto FDetailTreeNode::IsFavoriteGroup() const -> bool
	{
		if (!GetGroup().bInlineComponents) return false;
		for (const auto& Child : Children)
			if (Child->GetPropertyBinding() && Child->Visibility == ENodeVisibility::Visible)
				return static_cast<FDetailItemNode&>(*Child).Starred;
		return false;
	}

	auto FDetailTreeNode::ShouldBeExpanded() const -> bool
	{
		auto Owner = View.lock();
		if (!Owner || ExpansionPath.empty()) return true;
		auto It = Owner->Expansion.find(ExpansionPath);
		return It == Owner->Expansion.end() ? !GetInitiallyCollapsed() : It->second;
	}

	auto FDetailTreeNode::OnItemExpansionChanged(bool Expanded, bool Save) -> void
	{
		if (auto Owner = View.lock(); Owner && Save && !ExpansionPath.empty())
			Owner->Expansion[ExpansionPath] = Expanded;
	}

	auto FDetailItemNode::MakeValue(const std::shared_ptr<MDetailTableRowBase>& Row, size_t Depth,
		const FDetailGroup* Group, bool AllowFavorites) -> std::shared_ptr<MWidget>
	{
		auto Owner = View.lock();
		auto* Object = GetObject();
		if (!Owner || !Object) return {};
		auto Context = Owner->WidgetContext(*Object, Row);
		if (CustomWidget)
		{
			auto Control = CustomWidget->Create(Context);
			if (!Control) return {};
			Row->Controls.push_back(Control);
			if (auto Columns = std::dynamic_pointer_cast<MDetailColumnGroup>(Control))
			{
				Columns->ColumnSize = Owner->ColumnSize;
				Columns->GroupDepth = Depth;
				Columns->Menu = Owner->MenuHost;
				return Columns;
			}
			return MNew<MSizeBox>({.Content = Control, .Layout = {.Padding = DetailSingleColumnPadding}});
		}
		const FPropertyEditorFactory::FEditNumber Edit = [Weak = View, Item = std::weak_ptr(Row), Current = Context.IsCurrent]
			(const auto& Binding, EMonaEdit Phase, FNumericValue Next) -> std::optional<FNumericValue> {
			auto Self = Weak.lock();
			if (!Self) return {};
			if (!Current())
			{
				if (Phase != EMonaEdit::Commit && Phase != EMonaEdit::Cancel) return {};
				Phase = EMonaEdit::Cancel;
			}
			auto Result = Self->Edit(Binding, Phase, Next);
			if (Phase == EMonaEdit::Begin && Result) Self->ActiveRow = Item;
			return Result;
		};
		const FPropertyEditorFactory Builder{Row->Bindings, Context, Owner->ContextActor, Edit, Group, ElementActions, EditState};
		const bool Inline = Group && Group->bInlineComponents;
		FDetailFilterTarget Target(*Editor, Inline);
		auto Favorite = TAttribute<bool>::CreateWeak(weak_from_this(), [AllowFavorites](const FDetailTreeNode& Node) {
			return AllowFavorites && static_cast<const FDetailItemNode&>(Node).Starred;
		});
		auto Cell = MDetailValueCell::Create(*Editor, Target, std::move(Favorite), Builder, Owner->MenuHost,
			Owner->ColumnSize, Inline ? Row->Header.get() : nullptr, Depth);
		Row->Controls.push_back(Cell.Control);
		return Cell.Widget;
	}

	auto FDetailTreeNode::GenerateWidgetForTableView(const std::shared_ptr<MTableViewBase>& OwnerTable, bool AllowFavorites)
		-> std::shared_ptr<MDetailTableRowBase>
	{
		auto Owner = View.lock();
		require(Owner && OwnerTable == Owner->DetailTree);
		const auto Info = Owner->DetailTree->GetRowInfo(shared_from_this());
		require(Info);
		const auto Group = GetGroup();
		const bool Category = !Info->Depth && !Group.bInlineComponents;
		auto Row = std::make_shared<MDetailCategoryTableRow>();
		Row->Node = weak_from_this();
		if (!EmptyMessage.empty())
		{
			Row->SetContent(MNew<MWrappedLabel>({.Text = EmptyMessage, .Role = "Caption"}), {.Padding = DetailSingleColumnPadding});
			return Row;
		}
		std::function<void(bool)> Save;
		if (!FilteredChildren.empty() || (Group.bInlineComponents && !ExpansionPath.empty()))
			Save = [Weak = weak_from_this()](bool Open) {
				if (auto Node = Weak.lock())
					if (auto View = Node->View.lock()) View->SetNodeExpansionState(Node, Open);
			};
		auto Expanded = Group.bInlineComponents
			? TAttribute<bool>::CreateWeak(weak_from_this(), [](const auto& Node) { return Node.ShouldBeExpanded(); })
			: TAttribute<bool>::CreateWeak(std::weak_ptr(Owner->DetailTree), [Weak = weak_from_this()](const auto& Tree) {
				return Tree.IsItemExpanded(Weak.lock());
			});
		const bool Favorite = AllowFavorites && IsFavoriteGroup();
		if (Category)
		{
			auto Header = MNew<MDetailCategoryHeader>({Group, Info->Depth, Expanded, Save, Favorite, Owner->ColumnSize});
			if (Save) Header->SetMenu(Owner->MenuHost, [Weak = View] {
				if (auto Self = Weak.lock()) return Self->CategoryActions();
				return std::vector<FDetailMenuItem>{};
			});
			Row->Header = Header;
		}
		else
		{
			Row->Header = MNew<MDetailGroupRow>({Group, Info->Depth, Expanded, std::move(Save), Favorite, Owner->ColumnSize});
		}
		for (const auto& Child : Children)
		{
			if (!Child->GetPropertyBinding() || Child->Visibility != ENodeVisibility::Visible) continue;
			auto& Cell = static_cast<FDetailItemNode&>(*Child);
			if (!Group.bInlineComponents && !Cell.IsHeadingCell()) continue;
			Cell.View = View;
			if (auto Control = Cell.MakeValue(Row, DetailGroupLevel(Info->Depth), &Group, AllowFavorites))
				Row->Header->AddCell(Control);
		}
		Row->SetContent(Row->Header);
		return Row;
	}

	auto FDetailItemNode::GenerateWidgetForTableView(const std::shared_ptr<MTableViewBase>& OwnerTable, bool AllowFavorites)
		-> std::shared_ptr<MDetailTableRowBase>
	{
		if (!Editor && !CustomWidget) return FDetailTreeNode::GenerateWidgetForTableView(OwnerTable, AllowFavorites);
		auto Owner = View.lock();
		require(Owner && OwnerTable == Owner->DetailTree);
		auto Row = std::make_shared<MDetailSingleItemRow>();
		Row->Node = weak_from_this();
		const auto ParentNode = Parent.lock();
		const auto Group = ParentNode ? ParentNode->GetGroup() : FDetailGroup{};
		const auto Depth = DetailGroupLevel(Owner->DetailTree->GetRowInfo(shared_from_this())->Depth);
		auto Control = MakeValue(Row, Depth, ParentNode ? &Group : nullptr, AllowFavorites);
		if (!Control) Control = MNew<MLabel>({.Text = "Unavailable"});
		require(Row->SetContent(Control));
		return Row;
	}
}
