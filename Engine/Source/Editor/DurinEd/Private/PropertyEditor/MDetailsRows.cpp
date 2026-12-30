#include "PropertyEditor/MDetailsRows.h"
#include "PropertyEditor/DetailRowLayout.h"
#include "Engine/Actor.h"
#include "Mona.h"

namespace Durin::PropertyEditor
{
	auto MDetailsRows::InitializeTree() -> void
	{
		const auto Weak = WeakRows();
		Tree = MNew<MTreeView>({.ItemHeight = 24,
			.OnGenerateRow = [Weak](FMonaListItemId Id, std::shared_ptr<MWidget>) {
				auto Self = Weak.lock();
				return Self ? Self->Generate(Id) : nullptr;
			},
			.OnRowReleased = [Weak](const auto& Widget) {
				if (auto Self = Weak.lock()) Self->Release(Widget);
			}
		});
		Tree->EnableMeasuredRows();
		Tree->SetTabThroughRows(true);
		Tree->SetOnItemsProjected([Weak] {
			if (auto Self = Weak.lock(); Self && Self->Anchor)
			{
				Self->Tree->RestoreScrollAnchor(*Self->Anchor);
				Self->Anchor.reset();
			}
		});
		ReplaceContent(Tree);
	}

	auto MDetailsRows::InvalidateProperty(DObject& Owner, const FProperty* Member) -> void
	{
		FilterBindings.Invalidate(Owner, Member);
		EditorBindings.Invalidate(Owner, Member);
	}

	auto MDetailsRows::UpdateBindings() -> bool
	{
		const bool Current = FilterBindings.Update();
		return EditorBindings.Update() && Current;
	}

	auto MDetailsRows::AssignId(FDetailPlacement& Row, uint64& Id) -> void
	{
		// Mona keeps a mounted widget for a surviving ID. Replace it only when its editor changes.
		if (const auto It = Index.find(Id); It != Index.end())
		{
			const auto& Old = Rows[It->second];
			auto Live = Old.Live.lock();
			const bool Same = std::ranges::equal(Old.Cells, Row.Cells, [](const auto& A, const auto& B) {
				return A.Editor.Binding == B.Editor.Binding && A.Starred == B.Starred && A.Actions == B.Actions;
			});
			if (!Same || Old.Group.Label != Row.Group.Label || Old.Path != Row.Path || Old.Custom != Row.Custom
				|| Old.Expandable != Row.Expandable || (Live && Live->Bindings.NeedsRebuild()))
				Id = 0;
			else Row.Live = Live;
		}
		if (!Id) Id = ++NextId;
		Row.Id = Id;
	}

	auto MDetailsRows::Populate(FDetailTreeNodes Roots, std::string RootId, FDetailRowProjection Args) -> void
	{
		if (!Tree) InitializeTree();
		auto NextWatches = std::make_unique<FDetailBindingSet>();
		FDetailRowContext Context{Args, *this, *NextWatches, {std::move(RootId)}};
		for (const auto* Root : Roots) Root->ProjectRows(Context);
		if (Context.Rows.empty())
		{
			auto& Empty = Context.Add();
			Empty.Id = ++NextId;
			Empty.Custom = std::make_shared<FDetailRowInstance>();
			Empty.Custom->Custom = MNew<MWrappedLabel>({.Text = !Args.Filtering() ? "No properties."
				: Args.Filters.Favorites && !Args.Searching && !Args.Filters.Modified ? "No favorites yet."
				: "No matches.", .Role = &FMonaStyles::Caption});
		}

		Factory = std::move(Args.Factory);
		Rows = std::move(Context.Rows);
		Index.clear();
		HasCategories = false;
		std::vector<FMonaTreeItemsSource::FItem> Items;
		std::vector<FMonaListItemId> Expanded;
		Items.reserve(Rows.size());
		for (const auto& Row : Rows)
		{
			const bool Top = Row.Parent == FDetailPlacement::Root;
			Index.emplace(Row.Id, Items.size());
			Items.push_back({{Row.Id}, {Top ? 0 : Rows[Row.Parent].Id}, false});
			if (Row.Expandable && Row.Expanded) Expanded.push_back({Row.Id});
			if (Top && Row.Expandable && !Row.Path.empty()) HasCategories = true;
		}
		FilterBindings = {};
		Watches = std::move(NextWatches);
		FilterBindings.Include(*Watches);
		if (!Anchor) Anchor = Tree->CaptureScrollAnchor();
		Tree->RequestTreeRefresh(FMonaTreeItemsSource::Create(Items), std::move(Expanded));
	}

	auto MDetailsRows::Generate(FMonaListItemId Id) -> std::shared_ptr<MWidget>
	{
		const auto It = Index.find(Id.Value);
		if (It == Index.end()) return {};
		auto& Row = Rows[It->second];
		const size_t Depth = Tree->GetRowInfo(Id)->Depth;
		const auto Level = DetailGroupLevel(Depth);
		auto Instance = Row.Custom ? Row.Custom : std::make_shared<FDetailRowInstance>();
		Instance->Bindings.Current = true;
		std::shared_ptr<MWidget> Widget;
		std::shared_ptr<MDetailGroupRow> Group;
		if (Row.Custom)
		{
			if (auto Columns = std::dynamic_pointer_cast<MDetailColumnGroup>(Instance->Custom))
			{
				Columns->ColumnSize = Factory.ColumnSize;
				Columns->GroupDepth = Level;
				Columns->Menu = Factory.Menu;
				Widget = Columns;
			}
			else
			{
				auto Box = MNew<MSizeBox>({});
				Box->SetContent(Instance->Custom, {.Padding = DetailSingleColumnPadding});
				Widget = Box;
			}
		}
		else if (!Row.Group.Id.empty())
		{
			std::function<void(bool)> Save;
			if (!Row.Path.empty())
				Save = [Weak = WeakRows(), Id](bool Open) {
					if (auto Self = Weak.lock()) Self->Expand(Id, Open);
				};
			const bool Favorite = Row.Group.bInlineComponents && !Row.Cells.empty() && Row.Cells.front().Starred;
			if (!Depth && !Row.Group.bInlineComponents)
			{
				auto Category = std::make_shared<MDetailCategoryTableRow>();
				Category->Initialize(Row.Group, Depth, Row.Expanded, Save, false, Factory.ColumnSize);
				if (Save) Category->SetMenu(Factory.Menu, [Weak = WeakRows()] {
					auto Self = Weak.lock();
					return Self ? Self->CategoryActions() : std::vector<FDetailMenuItem>{};
				});
				Group = Category;
			}
			else
			{
				Group = std::make_shared<MDetailGroupRow>();
				Group->Initialize(Row.Group, Depth, Row.Expanded, std::move(Save), Favorite, Factory.ColumnSize);
			}
			Widget = Group;
		}

		for (const auto& Cell : Row.Cells)
		{
			auto* Owner = Cell.Editor.Owner.Get();
			if (!Owner) return {};
			const auto Context = Factory.WidgetContext(*Owner, Instance);
			if (!Context.PrepareWrite) return {};
			const FPropertyEditorFactory::FEditNumber Edit = [Weak = std::weak_ptr(Instance), Submit = Factory.EditNumber]
				(const auto& Binding, EMonaEdit Phase, FNumericValue Value) { return Submit(Weak, Binding, Phase, Value); };
			const auto* Parent = Group ? &Row.Group : Depth ? &Rows[Row.Parent].Group : nullptr;
			const FPropertyEditorFactory Builder{Instance->Bindings, Context, Factory.ContextActor, Edit, Parent, Cell.Actions};
			auto Item = MDetailSingleItemRow::Create(Cell.Editor, Cell.Target, Cell.Starred, Builder, Factory.Menu,
				Factory.ColumnSize, Row.Group.bInlineComponents ? Group.get() : nullptr, Level);
			Instance->Controls.push_back(Item.Control);
			if (Group) Group->AddCell(Item.Widget);
			else Widget = Item.Widget;
		}
		EditorBindings.Include(Instance->Bindings);
		Row.Live = Instance;
		Mounted.emplace(Widget.get(), Instance);
		return Widget;
	}

	auto MDetailsRows::Release(const std::shared_ptr<MWidget>& Widget) -> void
	{
		auto Item = Mounted.extract(Widget.get());
		if (Item.empty()) return;
		Item.mapped()->Bindings.Current = false;
		EditorBindings.RemoveRetired();
	}

	auto MDetailsRows::Expand(FMonaListItemId Id, bool Open) -> void
	{
		const auto It = Index.find(Id.Value);
		if (It == Index.end() || Tree->IsTreeRefreshPending()) return;
		auto& Row = Rows[It->second];
		if (Row.Path.empty()) return;
		Row.Expanded = Open;
		Factory.SaveExpansion(Row.Path, Open);
		if (Row.Expandable) Tree->SetItemExpansion(Id, Open);
	}

	auto MDetailsRows::CategoryActions() -> std::vector<FDetailMenuItem>
	{
		if (!HasCategories) return {};
		auto Set = [Weak = WeakRows()](bool Open) {
			auto Self = Weak.lock();
			if (!Self || Self->Tree->IsTreeRefreshPending()) return;
			// Publish once, after updating every mounted heading and the offscreen preferences.
			std::vector<FMonaListItemId> Expanded;
			for (auto& Row : Self->Rows)
			{
				if (!Row.Expandable) continue;
				const FMonaListItemId Id{Row.Id};
				if (Row.Parent == FDetailPlacement::Root && !Row.Path.empty())
				{
					Row.Expanded = Open;
					Self->Factory.SaveExpansion(Row.Path, Open);
					if (auto Category = std::dynamic_pointer_cast<MDetailCategoryTableRow>(Self->Tree->GetVisibleRow(Id)))
						Category->SetExpanded(Open);
				}
				if (Row.Expanded) Expanded.push_back(Id);
			}
			Self->Tree->RequestTreeRefresh(Self->Tree->GetTreeItemsSource(), std::move(Expanded));
		};
		return {
			{"Expand All Categories", [Set] { Set(true); }},
			{"Collapse All Categories", [Set] { Set(false); }}
		};
	}

	auto MDetailsRows::HasCapturedRow() const -> bool
	{
		return std::ranges::any_of(Mounted, [](const auto& Pair) {
			if (Pair.second->Custom && Pair.second->Custom->HasCapture()) return true;
			return std::ranges::any_of(Pair.second->Controls, [](const auto& Control) { return Control->HasCapture(); });
		});
	}

	auto MDetailsRows::UpdateChildrenAfterLayout() -> void
	{
		Factory.ColumnSize->bDeferReflow = HasCapturedRow();
		const float Width = GetArrangedGeometry().GetLocalSize().x;
		if (!Factory.ColumnSize->bDeferReflow && Width > 0 && Width != PreviousWidth)
		{
			PreviousWidth = Width;
			RequestRevealFocus();
		}
	}
}
