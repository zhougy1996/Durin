#include "Widgets/MListView.h"

namespace Durin
{
	auto MTableViewBase::GetLineOffset(int32 Index) const -> float
	{
		Index = std::clamp(Index, 0, GetLineCount());
		const auto It = std::ranges::lower_bound(LineExtras, Index, {}, &FLineExtra::Index);
		const float Extra = It == LineExtras.begin() ? 0.f : std::prev(It)->Cumulative;
		return std::min(std::numeric_limits<float>::max(), Index * LineHeight + Extra);
	}

	auto MTableViewBase::GetLineAtOffset(float Position) const -> int32
	{
		if (!(Position > 0)) return 0;
		const auto It = std::ranges::upper_bound(LineExtras, Position, {}, [this](const FLineExtra& Line) {
			return (Line.Index + 1) * LineHeight + Line.Cumulative;
		});
		const float Extra = It == LineExtras.begin() ? 0.f : std::prev(It)->Cumulative;
		const int32 Limit = It == LineExtras.end() ? GetLineCount() : std::min(It->Index, GetLineCount());
		return static_cast<int32>(std::min(double(Limit), double(Position - Extra) / LineHeight));
	}

	auto MTableViewBase::GetContentHeight() const -> float
	{
		return GetLineOffset(GetLineCount());
	}

	auto MTableViewBase::GetScrollMetrics() const -> FMonaTableScrollMetrics
	{
		const auto Bounds = GetArrangedBounds();
		return {Offset, Bounds.Max.y - Bounds.Min.y, GetContentHeight()};
	}

	auto MTableViewBase::LineBounds(int32 Index) const -> FMonaRect
	{
		auto Row = GetArrangedBounds();
		Row.Max.y = Row.Min.y + GetLineOffset(Index + 1) - Offset;
		Row.Min.y += GetLineOffset(Index) - Offset;
		return Row;
	}

	auto MTableViewBase::ApplyOffset(float Value) -> bool
	{
		const float Next = std::clamp(Value, 0.f, GetScrollMetrics().MaxOffset());
		if (Next == Offset) return false;
		Offset = Next;
		Invalidate(EMonaInvalidateWidgetReason::Arrange);
		return true;
	}

	auto MTableViewBase::SetScrollOffset(float Value) -> bool
	{
		if (!CanChange() || !std::isfinite(Value) || !ApplyOffset(Value)) return false;
		OnManualScroll();
		return true;
	}

	auto MTableViewBase::ScrollBy(float Delta) -> bool
	{
		return SetScrollOffset(Offset + Delta);
	}

	auto MTableViewBase::SetOnScrolled(FOnScrolled Callback) -> void
	{
		if (CanChange()) OnScrolled = std::move(Callback);
	}

	auto MTableViewBase::ScrollAtEdge(FVector2f Position, float DeltaSeconds) -> bool
	{
		const auto Geometry = GetArrangedGeometry();
		const auto Clip = Geometry.Inverse.BoundsOf(Geometry.Clip);
		const float Band = std::min(24.f, (Clip.Max.y - Clip.Min.y) * 0.25f);
		if (Band <= 0 || !Geometry.Contains(Position) || DeltaSeconds <= 0) return false;
		Position = Geometry.Inverse.Point(Position);
		const float Speed = std::max(0.f, 1.f - (Clip.Max.y - Position.y) / Band)
			- std::max(0.f, 1.f - (Position.y - Clip.Min.y) / Band);
		return Speed != 0 && ScrollBy(Speed * LineHeight * 10.f * DeltaSeconds);
	}

	auto MTableViewBase::RevealRect(FMonaRect Target) -> float
	{
		const float Before = Offset;
		ScrollBy(RevealDelta(Target));
		return Offset - Before;
	}

	auto MTableViewBase::OnMouseWheel(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply
	{
		return ScrollBy(-Event.WheelDelta * LineHeight) ? FMonaReply::Handled() : FMonaReply::Unhandled();
	}

	auto MTableViewBase::RequestListRefresh() -> void
	{
		if (!CanChange()) return;
		++Generation;
		bRefresh = true;
		Invalidate(EMonaInvalidateWidgetReason::Arrange);
	}

	auto MTableViewBase::UpdateChildrenAfterLayout() -> void
	{
		if (bRefreshDeferred) return;
		if (bRefresh)
		{
			const auto Version = Generation;
			if (bMeasureRows)
			{
				LineExtras.clear();
				Invalidate(EMonaInvalidateWidgetReason::Arrange);
			}
			PrepareRefresh();
			if (Version != Generation) return;
		}
		const bool Reset = std::exchange(bRefresh, false);
		ApplyOffset(ResolveOffset(Reset));
		const auto Geometry = GetArrangedGeometry();
		const auto Clip = Geometry.Inverse.BoundsOf(Geometry.Clip);
		const double Top = static_cast<double>(Offset) - GetArrangedBounds().Min.y;
		const int32 Begin = GetLineAtOffset(static_cast<float>(Top + Clip.Min.y));
		int32 End = Begin;
		if (Clip.Max.y > Clip.Min.y)
		{
			const float Bottom = static_cast<float>(Top + Clip.Max.y);
			End = GetLineAtOffset(Bottom);
			if (End < GetLineCount() && GetLineOffset(End) < Bottom) ++End;
		}
		const float Applied = Offset;
		RegenerateItems(Begin, End, Reset);
		if (bRefresh)
		{
			// A replacement source superseded this realization. Let sibling views finish this frame.
			bRefreshDeferred = true;
			RequestWidgetUpdate();
			return;
		}
		if (Applied != Offset || PublishedOffset == Offset) return;
		PublishedOffset = Offset;
		if (auto Callback = OnScrolled) Callback(GetScrollMetrics());
	}
}
