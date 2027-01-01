#include "Widgets/MListViewBase.h"

namespace Durin
{
	MListViewBase::MListViewBase() = default;

	auto MListViewBase::ConstructRows(float Height, FRowReleased Released) -> void
	{
		LineHeight = std::isfinite(Height) ? std::max(1.f, Height) : 1.f;
		OnRowReleased = std::move(Released);
	}

	auto MListViewBase::ResolveListOffset(bool Reset) -> float
	{
		const auto Clip = GetArrangedClip();
		if (Clip.Max.y <= Clip.Min.y) return GetOffset();
		const float Measured = !bMeasureRows || Reset ? GetOffset() : MeasureRows();
		if (HasPendingReveal())
		{
			if (auto Index = ConsumeScrollTarget())
				return GetOffset() + RevealDelta(LineBounds(*Index / ItemsPerLine));
		}
		else if (Reset && Bound && HasFocusWithin() && !bMeasureRows)
		{
			for (size_t I = 0; I < GetChildren().Num(); ++I)
			{
				if (!GetChildren().GetChildAt(I)->HasFocusWithin()) continue;
				const int32 Index = First + static_cast<int32>(I);
				if (auto Next = FindPreviousItem(I))
					return GetOffset() + (*Next / ItemsPerLine - Index / ItemsPerLine) * GetLineHeight();
				break;
			}
		}
		return Measured;
	}

	auto MListViewBase::CanKeepRows(int32 Begin, size_t Count, bool Reset) const -> bool
	{
		if (!Bound || First != Begin || GetChildren().Num() != Count) return false;
		if (!Reset) return true;
		for (size_t I = 0; I < Count; ++I)
		{
			const auto& Row = static_cast<const MTableRowBase&>(*GetChildren().GetChildAt(I));
			if (!MatchesItem(I) || !Row.CanReuseRow()) return false;
		}
		return true;
	}

	auto MListViewBase::ReconcileRows(int32 Begin, size_t Count, const FFindPosition& FindPosition, const FGenerateRow& Generate) -> void
	{
		Bound = false;
		const auto Owner = std::static_pointer_cast<MTableViewBase>(shared_from_this());
		std::vector<std::shared_ptr<MWidget>> Ordered(Count);
		for (size_t I = GetChildren().Num(); I-- > 0;)
		{
			const auto Position = FindPosition(I);
			auto Row = std::static_pointer_cast<MTableRowBase>(GetChildren().GetChildAt(I));
			if (Position && Row->CanReuseRow()) Ordered[*Position] = std::move(Row);
			else ReleaseRow(std::move(Row));
		}
		for (size_t I = 0; I < Count; ++I)
		{
			if (Ordered[I]) continue;
			auto Row = Generate(Begin + int32(I), Owner);
			requiref(Row && AppendChild(Row), "Expected a detached table row at index {}", Begin + I);
			Ordered[I] = std::move(Row);
		}
		require(SetChildOrder(std::move(Ordered)));
		if (First != Begin)
		{
			First = Begin;
			Invalidate(EMonaInvalidateWidgetReason::Arrange);
		}
	}

	auto MListViewBase::EnableMeasuredRows() -> void
	{
		if (!CanChange() || IsTileView() || bMeasureRows) return;
		bMeasureRows = true;
		Invalidate(EMonaInvalidateWidgetReason::Arrange);
	}

	auto MListViewBase::RequestAdjacentChild(const MWidget& Child, EMonaNavigation Direction) const -> FNavigationRequest
	{
		const bool Sequential = Direction == EMonaNavigation::Next || Direction == EMonaNavigation::Previous;
		const auto Count = GetNumRealizedRows();
		if ((Sequential && !bTabThroughRows) || !Count) return {};
		const bool Reverse = Direction == EMonaNavigation::Previous || Direction == EMonaNavigation::Up;
		// Tab has already searched every mounted control. A disabled or read-only row
		// between the focus and the viewport edge must not prevent revealing the next row.
		if (!Sequential && GetChildren().GetChildAt(Reverse ? 0 : Count - 1).get() != &Child) return {};
		const int32 Index = Reverse ? First - 1 : First + static_cast<int32>(Count);
		if (Index < 0 || Index >= ItemCount()) return {};
		const auto Position = GetChildren().FindChildIndex(Child);
		if (!Position) return {};
		const int32 SourceIndex = First + static_cast<int32>(*Position);
		return {LineBounds(Index / ItemsPerLine), [this, Index, SourceIndex, Version = GetRefreshVersion()](bool LostSource) -> std::shared_ptr<MWidget> {
			if (Version != GetRefreshVersion() || (LostSource && GetVisibleRow(SourceIndex))) return {};
			return GetVisibleRow(Index);
		}};
	}

	auto MListViewBase::GetNumRealizedRows() const -> size_t
	{
		return Bound && !IsPendingRefresh() ? GetChildren().Num() : 0;
	}

	auto MListViewBase::GetRealizedRowAt(size_t Position) const -> std::shared_ptr<MTableRowBase>
	{
		check(Position < GetNumRealizedRows());
		return std::static_pointer_cast<MTableRowBase>(GetChildren().GetChildAt(Position));
	}

	auto MListViewBase::GetVisibleRow(int32 Index) const -> std::shared_ptr<MTableRowBase>
	{
		if (Index < First || size_t(Index - First) >= GetNumRealizedRows()) return {};
		return GetRealizedRowAt(Index - First);
	}

	auto MListViewBase::OnArrangeChildren(FMonaRect Bounds, const FArrangeChild& Arrange) const -> void
	{
		int32 Index = First;
		const float Width = (Bounds.Max.x - Bounds.Min.x) / ItemsPerLine;
		for (size_t I = 0; I < GetChildren().Num(); ++I)
		{
			const auto& Child = GetChildren().GetChildAt(I);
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
		const auto Count = GetNumRealizedRows();
		if (!Count) return GetOffset();
		const auto Before = GetScrollMetrics();
		const auto Anchor = GetLineAtOffset(Before.Offset);
		const auto Within = Before.Offset - GetLineOffset(Anchor);
		auto It = std::ranges::lower_bound(LineExtras, First, {}, &FLineExtra::Index);
		float Extra = It == LineExtras.begin() ? 0.f : std::prev(It)->Cumulative;
		float Delta = 0;
		bool Changed = false;
		int32 Index = First;
		for (size_t I = 0; I < Count; ++I)
		{
			const auto& Row = GetChildren().GetChildAt(I);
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
		for (size_t I = 0; I < GetChildren().Num(); ++I)
		{
			const auto& Child = GetChildren().GetChildAt(I);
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
