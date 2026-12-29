#include "PropertyEditor/MDetailsRows.h"
#include "PropertyEditor/DetailRowLayout.h"
#include "PropertyEditor/DetailTreeNode.h"
#include "Mona.h"

namespace Durin::PropertyEditor
{
	auto MDetailsRows::Populate(FDetailTreeNodes Roots, std::string RootId, const FDetailRowProjection& Args) -> void
	{
		if (!Body->GetParent()) AddChild(Body);
		ColumnSize = Args.ColumnSize;
		Categories.clear();
		// Keep previous instances alive while nodes claim surviving editors.
		auto Previous = std::exchange(Items, {});
		for (auto& Row : Previous) Row->Bindings.Current = false;
		FDetailRowContext Context{*this, Args, {std::move(RootId)}};
		for (const auto* Root : Roots) Root->GenerateWidgetForTableView(Context);
		if (Items.empty())
		{
			auto Empty = std::make_shared<MSizeBox>();
			Empty->SetContent(std::make_shared<MWrappedLabel>(!Args.Filtering() ? "No properties."
				: Args.Filters.Favorites && !Args.Searching && !Args.Filters.Modified ? "No favorites yet."
				: "No matches.", &FMonaStyles::Caption), {.Padding = DetailSingleColumnPadding});
			Context.Order.push_back(Empty);
		}
		Args.Rows.FinishRefresh();
		Body->Reconcile(std::move(Context.Order));
	}

	auto MDetailsRows::CategoryActions() -> std::vector<FDetailMenuItem>
	{
		if (Categories.empty()) return {};
		auto Set = [Weak = weak_from_this()](bool Open) {
			if (auto Rows = std::static_pointer_cast<MDetailsRows>(Weak.lock()))
				for (auto& Category : Rows->Categories) Category->Expand(Open);
		};
		return {
			{"Expand All Categories", [Set] { Set(true); }},
			{"Collapse All Categories", [Set] { Set(false); }}
		};
	}

	auto MDetailsRows::HasCapturedRow() const -> bool
	{
		return std::ranges::any_of(Items, [](const auto& Row) { return Row->Item.Control->HasCapture(); });
	}

	auto MDetailsRows::UpdateChildrenAfterLayout() -> void
	{
		// Mona updates the parent before its columns. Sample capture once for the entire list.
		ColumnSize->bDeferReflow = HasCapturedRow();
		const float Width = GetArrangedGeometry().GetLocalSize().x;
		if (!ColumnSize->bDeferReflow && Width > 0 && Width != PreviousWidth)
		{
			PreviousWidth = Width;
			RequestRevealFocus();
		}
	}
}
