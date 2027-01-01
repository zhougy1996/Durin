#include "Widgets/MIndexListView.h"

namespace Durin
{
	auto MIndexListView::Construct(FArguments Args) -> void
	{
		require(Args.OnGenerateRow);
		ConstructRows(Args.ItemHeight, std::move(Args.OnRowReleased));
		Generate = std::move(Args.OnGenerateRow);
	}

	auto MIndexListView::SetItemCount(int32 Count) -> bool
	{
		if (!CanChange() || Count < 0) return false;
		NumItems = Count;
		RebuildList();
		return true;
	}

	auto MIndexListView::RebuildList() -> void
	{
		if (!CanChange()) return;
		Bound = false;
		ScrollTarget.reset();
		RequestListRefresh();
	}

	auto MIndexListView::ScrollToRow(int32 Index) -> void
	{
		if (!CanChange() || Index < 0 || Index >= NumItems) return;
		ScrollTarget = Index;
		Invalidate(EMonaInvalidateWidgetReason::Arrange);
	}

	auto MIndexListView::RegenerateItems(int32 Begin, int32 End, bool Reset) -> void
	{
		const auto Count = size_t(End - Begin);
		if (CanKeepRows(Begin, Count, Reset)) return;
		const bool Reuse = Bound;
		ReconcileRows(Begin, Count, [&](size_t I) -> std::optional<size_t> {
			const int32 Index = First + int32(I);
			if (!Reuse || Index < Begin || Index >= End) return {};
			return size_t(Index - Begin);
		}, Generate);
		BindRows();
		// A generator may have replaced the positional source while this window was built.
		if (IsPendingRefresh()) Bound = false;
	}
}
