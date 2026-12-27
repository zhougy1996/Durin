#include "Widgets/MWidget.h"

namespace Durin
{
	MTableViewBase::MTableViewBase(float InLineHeight)
		: LineHeight(std::isfinite(InLineHeight) ? std::max(1.f, InLineHeight) : 1.f)
	{
	}

	auto MTableViewBase::GetContentHeight() const -> float
	{
		return std::min(std::numeric_limits<float>::max(), GetLineCount() * LineHeight);
	}

	auto MTableViewBase::GetScrollMetrics() const -> FMonaTableScrollMetrics
	{
		const auto Bounds = GetArrangedBounds();
		return {Offset, Bounds.Max.y - Bounds.Min.y, GetContentHeight()};
	}

	auto MTableViewBase::LineBounds(int32 Index) const -> FMonaRect
	{
		auto Row = GetArrangedBounds();
		Row.Min.y += Index * LineHeight - Offset;
		Row.Max.y = Row.Min.y + LineHeight;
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
		const auto Clip = GetArrangedClip();
		const float Band = std::min(24.f, (Clip.Max.y - Clip.Min.y) * 0.25f);
		if (Band <= 0 || !Clip.Contains(Position) || DeltaSeconds <= 0) return false;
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
		return EditChild(Edge == ERowEdge::Start ? EEdit::Prepend : EEdit::Append, std::move(Row));
	}

	auto MTableViewBase::RemoveRow(const std::shared_ptr<MWidget>& Row) -> bool
	{
		return EditChild(EEdit::Remove, Row);
	}

	auto MTableViewBase::UpdateChildrenAfterLayout() -> void
	{
		const bool Reset = std::exchange(bRefresh, false);
		ApplyOffset(ResolveOffset(Reset));
		const auto Clip = GetArrangedClip();
		const double Top = static_cast<double>(Offset) - GetArrangedBounds().Min.y;
		const double Count = GetLineCount();
		auto ClampIndex = [Count](double Index) {
			return static_cast<int32>(std::clamp(Index, 0., Count));
		};
		const int32 Begin = ClampIndex(std::floor((Top + Clip.Min.y) / LineHeight));
		const int32 End = Clip.Max.y > Clip.Min.y ? ClampIndex(std::ceil((Top + Clip.Max.y) / LineHeight)) : Begin;
		const float Applied = Offset;
		RegenerateItems(Begin, End, Reset);
		if (bRefresh || Applied != Offset || PublishedOffset == Offset) return;
		PublishedOffset = Offset;
		if (auto Callback = OnScrolled) Callback(GetScrollMetrics());
	}
}
