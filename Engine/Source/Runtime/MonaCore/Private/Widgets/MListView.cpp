#include "Widgets/MListView.h"

namespace Durin
{
	MListViewBase::MListViewBase() = default;

	auto MListViewBase::EnableMeasuredRows() -> void
	{
		if (!CanChange() || IsTileView() || bMeasureRows) return;
		bMeasureRows = true;
		Invalidate(EMonaInvalidateWidgetReason::Arrange);
	}

	auto MListViewBase::RequestAdjacentChild(const MWidget& Child, EMonaNavigation Direction) const -> FNavigationRequest
	{
		const bool Sequential = Direction == EMonaNavigation::Next || Direction == EMonaNavigation::Previous;
		if ((Sequential && !bTabThroughRows) || IsPendingRefresh() || GetChildren().empty()) return {};
		const bool Reverse = Direction == EMonaNavigation::Previous || Direction == EMonaNavigation::Up;
		// Tab has already searched every mounted control. A disabled or read-only row
		// between the focus and the viewport edge must not prevent revealing the next row.
		if (!Sequential && (Reverse ? GetChildren().front() : GetChildren().back()).get() != &Child) return {};
		const int32 Index = Reverse ? First - 1 : First + static_cast<int32>(GetChildren().size());
		if (Index < 0 || Index >= ItemCount()) return {};
		const auto It = std::ranges::find(GetChildren(), &Child, &std::shared_ptr<MWidget>::get);
		if (It == GetChildren().end()) return {};
		const int32 SourceIndex = First + static_cast<int32>(It - GetChildren().begin());
		return {LineBounds(Index / ItemsPerLine), [this, Index, SourceIndex, Version = GetRefreshVersion()](bool LostSource) -> std::shared_ptr<MWidget> {
			if (Version != GetRefreshVersion() || (LostSource && GetVisibleRow(SourceIndex))) return {};
			return GetVisibleRow(Index);
		}};
	}

	auto MListViewBase::GetVisibleRow(int32 Index) const -> std::shared_ptr<MTableRowBase>
	{
		const auto Rows = GetRealizedRows();
		return Index >= First && size_t(Index - First) < Rows.size() ? Rows[Index - First] : nullptr;
	}

	auto MListViewBase::OnArrangeChildren(FMonaRect Bounds, const FArrangeChild& Arrange) const -> void
	{
		int32 Index = First;
		const float Width = (Bounds.Max.x - Bounds.Min.x) / ItemsPerLine;
		for (const auto& Child : GetChildren())
		{
			const int32 Line = Index / ItemsPerLine, Column = Index % ItemsPerLine;
			const float Top = Bounds.Min.y + GetLineOffset(Line) - GetOffset();
			const float Bottom = Bounds.Min.y + GetLineOffset(Line + 1) - GetOffset();
			const float Left = Bounds.Min.x + Column * Width;
			const float Right = Column + 1 == ItemsPerLine ? Bounds.Max.x : Bounds.Min.x + (Column + 1) * Width;
			Arrange(*Child, ItemSlot.Align({}, {{Left, Top}, {Right, Bottom}}));
			++Index;
		}
	}

	auto MListViewBase::MeasureRows() -> float
	{
		const auto Rows = GetRealizedRows();
		if (Rows.empty()) return GetOffset();
		const auto Before = GetScrollMetrics();
		const auto Anchor = GetLineAtOffset(Before.Offset);
		const auto Within = Before.Offset - GetLineOffset(Anchor);
		auto It = std::ranges::lower_bound(LineExtras, First, {}, &FLineExtra::Index);
		float Extra = It == LineExtras.begin() ? 0.f : std::prev(It)->Cumulative;
		float Delta = 0;
		bool Changed = false;
		int32 Index = First;
		for (const auto& Row : Rows)
		{
			const bool Known = It != LineExtras.end() && It->Index == Index;
			const float Old = Known ? It->Cumulative : Extra - Delta;
			const float Height = std::max(0.f, Row->GetCachedDesiredSize().y - GetLineHeight());
			Extra += Height;
			if (Height > 0)
			{
				if (!Known) It = LineExtras.insert(It, {Index, Extra});
				It->Cumulative = Extra;
				++It;
			}
			else if (Known) It = LineExtras.erase(It);
			Delta = Extra - Old;
			Changed |= Delta != 0;
			++Index;
		}
		if (!Changed) return Before.Offset;
		Invalidate(EMonaInvalidateWidgetReason::Arrange);
		if (Delta != 0)
			for (; It != LineExtras.end(); ++It) It->Cumulative += Delta;
		if (Before.MaxOffset() > 0 && Before.Offset == Before.MaxOffset()) return GetScrollMetrics().MaxOffset();
		return GetLineOffset(Anchor) + Within;
	}

	auto MListViewBase::BindRows() -> void
	{
		Bound = true;
		const auto Owner = std::static_pointer_cast<MListViewBase>(shared_from_this());
		int32 Index = First;
		for (const auto& Child : GetChildren())
		{
			auto& Row = static_cast<MTableRowBase&>(*Child);
			Row.Index = Index++;
			if (!Row.Owner.expired()) continue;
			Row.Owner = Owner;
			Row.InitializeRow();
		}
	}

	auto MListViewBase::ReleaseRow(std::shared_ptr<MTableRowBase> Row) -> void
	{
		require(DetachChild(Row));
		Row->Owner.reset();
		Row->Index = -1;
		Row->ResetRow();
		if (OnRowReleased) OnRowReleased(Row);
	}

}
