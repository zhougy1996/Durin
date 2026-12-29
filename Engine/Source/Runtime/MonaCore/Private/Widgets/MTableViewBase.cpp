#include "Widgets/MListView.h"

namespace Durin
{
	MTableViewBase::MTableViewBase(float InLineHeight)
		: LineHeight(std::isfinite(InLineHeight) ? std::max(1.f, InLineHeight) : 1.f)
	{
	}

	auto MTableViewBase::GetLineOffset(int32 Index) const -> float
	{
		Index = std::clamp(Index, 0, GetLineCount());
		return LineOffsets.empty() ? std::min(std::numeric_limits<float>::max(), Index * LineHeight) : LineOffsets[Index];
	}

	auto MTableViewBase::GetLineAtOffset(float Position) const -> int32
	{
		if (!(Position > 0)) return 0;
		if (LineOffsets.empty()) return static_cast<int32>(std::min(double(GetLineCount()), double(Position) / LineHeight));
		return static_cast<int32>(std::upper_bound(LineOffsets.begin(), LineOffsets.end(), Position) - LineOffsets.begin() - 1);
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

	auto MTableViewBase::OnInput(const FMonaInput& Event) -> FMonaReply
	{
		return {Event.Type == EMonaInput::Wheel && ScrollBy(-Event.WheelDelta * LineHeight)};
	}

	auto MTableViewBase::RequestListRefresh() -> void
	{
		if (!CanChange()) return;
		++Generation;
		bRefresh = true;
		Invalidate(EMonaInvalidateWidgetReason::Arrange);
	}

	auto MTableViewBase::InsertRow(ERowEdge Edge, std::shared_ptr<MWidget> Row) -> bool
	{
		return Edge == ERowEdge::Start ? PrependChild(Row) : AppendChild(Row);
	}

	auto MTableViewBase::RemoveRow(const std::shared_ptr<MWidget>& Row) -> bool
	{
		return DetachChild(Row);
	}

	auto MTableViewBase::UpdateChildrenAfterLayout() -> void
	{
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
		if (bRefresh || Applied != Offset || PublishedOffset == Offset) return;
		PublishedOffset = Offset;
		if (auto Callback = OnScrolled) Callback(GetScrollMetrics());
	}
}
