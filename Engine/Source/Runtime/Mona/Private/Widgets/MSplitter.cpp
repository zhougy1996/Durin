#include "Widgets/MSplitter.h"
#include "Styling/MonaSplitterStyle.h"
#include "Styling/MonaCoreStyle.h"

namespace Durin
{
	auto MSplitterHandle::ApplyStyle(const FMonaSplitterStyle& Value) -> void
	{
		if (Style == Value) return;
		Style = Value;
		Invalidate(EMonaInvalidateWidgetReason::Layout);
	}

	auto MSplitterHandle::ComputeDesiredSize() const -> FVector2f
	{
		return Horizontal ? FVector2f{Style.HitWidth, 0} : FVector2f{0, Style.HitWidth};
	}

	auto MSplitterHandle::OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void
	{
		const auto& Brush = HasCapture() ? Style.Active : IsHovered() ? Style.Hovered : Style.Normal;
		float& Start = Horizontal ? Bounds.Min.x : Bounds.Min.y;
		float& End = Horizontal ? Bounds.Max.x : Bounds.Max.y;
		const float Center = (Start + End) * .5f;
		const float Half = HasCapture() || IsHovered() ? Style.Thickness * .5f : Horizontal ? .5f : 1.f;
		Start = Center - Half;
		End = Center + Half;
		Brush.Paint(Out, Bounds, Clip);
	}

	auto MSplitterHandle::IsCaptureGeometryValid() const -> bool
	{
		return Drag && !IsCollapsed() && GetArrangedGeometry().IsArranged() && GetRange().Extent == Drag->Range.Extent;
	}

	auto MSplitterHandle::OnMouseButtonDoubleClick(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply
	{
		if (Event.Button != EMouseButton::Left || Drag || !ResetShare()) return OnMouseButtonDown(Geometry, Event);
		Invalidate(EMonaInvalidateWidgetReason::Arrange);
		return FMonaReply::Handled();
	}

	auto MSplitterHandle::OnMouseButtonDown(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply
	{
		if (Event.Button != EMouseButton::Left) return FMonaReply::Unhandled();
		const auto Point = Geometry.Inverse.Point(Event.Position);
		const float Position = Horizontal ? Point.x : Point.y;
		if (Drag || !std::isfinite(Position)) return FMonaReply::Unhandled();
		const auto Range = GetRange();
		if (Range.Extent <= 0 || Range.Minimum >= Range.Maximum) return FMonaReply::Unhandled();
		Drag = FDrag{Position, Range};
		Drag->Range.Current = std::clamp(Range.Current, Range.Minimum, Range.Maximum);
		// Moving focus after the first release would invalidate the root's double-click candidate.
		return FMonaReply::Handled().CaptureMouse(shared_from_this());
	}

	auto MSplitterHandle::OnMouseMove(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply
	{
		const auto Point = Geometry.Inverse.Point(Event.Position);
		const float Position = Horizontal ? Point.x : Point.y;
		return UpdateShare(Position, false);
	}

	auto MSplitterHandle::OnMouseButtonUp(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply
	{
		if (Event.Button != EMouseButton::Left) return FMonaReply::Unhandled();
		const auto Point = Geometry.Inverse.Point(Event.Position);
		const float Position = Horizontal ? Point.x : Point.y;
		return UpdateShare(Position, true);
	}

	auto MSplitterHandle::OnKeyDown(const FMonaGeometry& Geometry, const FMonaKeyEvent& Event) -> FMonaReply
	{
		if (!Event.IsCancel() || !Drag) return FMonaReply::Unhandled();
		CancelShare();
		return FMonaReply::Handled().ReleaseMouseCapture();
	}

	auto MSplitterHandle::OnMouseCaptureLost(const FMonaCaptureLostEvent& Event) -> void
	{
		CancelShare();
	}

	auto MSplitterHandle::CancelShare() -> void
	{
		if (!Drag) return;
		const auto Preference = Drag->Range.Preference;
		Drag.reset();
		ChangeShare(Preference, EChange::Cancel);
		Invalidate(EMonaInvalidateWidgetReason::Arrange);
	}

	auto MSplitterHandle::UpdateShare(float Position, bool Done) -> FMonaReply
	{
		if (!Drag) return FMonaReply::Unhandled();
		if (!std::isfinite(Position))
		{
			CancelShare();
			return FMonaReply::Handled().ReleaseMouseCapture();
		}
		const auto Range = Drag->Range;
		const float Delta = Position - Drag->Origin;
		const float Share = Delta == 0 ? Range.Preference
			: std::clamp(Range.Current + Delta, Range.Minimum, Range.Maximum) / Range.Extent;
		if (Done) Drag.reset();
		ChangeShare(Share, Done ? EChange::Commit : EChange::Preview);
		Invalidate(EMonaInvalidateWidgetReason::Arrange);
		if (Done) return FMonaReply::Handled().ReleaseMouseCapture();
		if (Delta != 0 && SupportsKeyboardFocus()) return FMonaReply::Handled().SetUserFocus(shared_from_this());
		return FMonaReply::Handled();
	}

	class MSplitter::MHandle final : public MLeafWidget
	{
	public:
		struct FArguments { size_t Boundary; };
		auto Construct(FArguments Args) -> void
		{
			Boundary = Args.Boundary;
		}
		FMonaRect Strip;
		bool Resizable = false;

	private:
		auto IsCaptureGeometryValid() const -> bool override
		{
			const auto Owner = std::static_pointer_cast<MSplitter>(GetParent());
			const auto Clip = GetArrangedClip();
			return Resizable && Clip.Max.x > Clip.Min.x && Clip.Max.y > Clip.Min.y
				&& Owner->Drag && Owner->Drag->Initial.Matches(Owner->Layout);
		}

		auto OnPaint(FMonaWindowElementList& Out, FMonaRect, FMonaRect Clip) const -> void override
		{
			const auto Owner = std::static_pointer_cast<MSplitter>(GetParent());
			const auto& Style = Owner->Style;
			const auto& Brush = HasCapture() ? Style.Active
				: Resizable && IsEffectivelyEnabled() && IsHovered() ? Style.Hovered : Style.Normal;
			Brush.Paint(Out, Strip, Clip);
		}

		auto OnMouseButtonDown(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply override
		{
			if (Event.Button != EMouseButton::Left) return FMonaReply::Unhandled();
			if (!Resizable || !std::static_pointer_cast<MSplitter>(GetParent())->BeginResize(Boundary, Event.Position)) return FMonaReply::Unhandled();
			return FMonaReply::Handled().CaptureMouse(shared_from_this());
		}

		auto OnMouseMove(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply override
		{
			return std::static_pointer_cast<MSplitter>(GetParent())->Resize(Boundary, Event.Position, false);
		}

		auto OnMouseButtonUp(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply override
		{
			if (Event.Button != EMouseButton::Left) return FMonaReply::Unhandled();
			return std::static_pointer_cast<MSplitter>(GetParent())->Resize(Boundary, Event.Position, true);
		}

		auto OnMouseCaptureLost(const FMonaCaptureLostEvent& Event) -> void override
		{
			std::static_pointer_cast<MSplitter>(GetParent())->CancelResize(Boundary);
		}

		size_t Boundary;
	};

	auto MSplitter::Construct(FArguments Args) -> void
	{
		Horizontal = Args.Orientation == EMonaOrientation::Horizontal;
		PaneCount = Args.Panes.size();
		OnResizeRequested = std::move(Args.OnResizeRequested);
		std::vector<FSlotArguments> Slots;
		for (auto& Pane : Args.Panes)
		{
			require(Pane.Share.IsValid());
			require(std::isfinite(Pane.Minimum) && Pane.Minimum >= 0);
			Slots.push_back({std::move(Pane.Content), {Pane.Share, Pane.Minimum}});
		}
		// Pane order is keyboard order. Handles paint above the panes.
		for (size_t I = 1; I < PaneCount; ++I)
			Slots.push_back({MNew<MHandle>({.Boundary = I - 1})});
		require(AttachSlots(std::move(Slots)));
	}

	auto MSplitter::SetShare(size_t Index, float Share) -> bool
	{
		if (!CanChange() || Drag || Index >= PaneCount || !SlotAt(Index).Value.Share.IsSet() || !std::isfinite(Share) || Share < 0)
			return false;
		if (SlotAt(Index).Value.Share != Share)
		{
			SlotAt(Index).Value.Share = Share;
			Invalidate(EMonaInvalidateWidgetReason::Arrange);
		}
		return true;
	}

	auto MSplitter::ApplyStyle(const FMonaSplitterStyle& Value) -> void
	{
		if (Style == Value) return;
		const auto Reason = Style.Thickness != Value.Thickness ? EMonaInvalidateWidgetReason::Layout
			: Style.HitWidth != Value.HitWidth ? EMonaInvalidateWidgetReason::Arrange : EMonaInvalidateWidgetReason::Paint;
		Style = Value;
		Invalidate(Reason);
	}

	auto MSplitter::ComputeDesiredSize() const -> FVector2f
	{
		double Length = 0;
		float Across = 0;
		bool First = true;
		for (size_t I = 0; I < PaneCount; ++I)
		{
			const auto& Child = GetChildren().GetChildAt(I);
			if (Child->IsCollapsed()) continue;
			if (!First) Length += Style.Thickness;
			First = false;
			const auto Size = Child->GetCachedDesiredSize();
			Length += std::max(Main(Size), SlotAt(I).Value.Minimum);
			Across = std::max(Across, Cross(Size));
		}
		return Point(float(std::min(Length, double(std::numeric_limits<float>::max()))), Across);
	}

	auto MSplitter::OnArrangeChildren(FMonaRect Bounds, const FArrangeChild& Arrange) const -> void
	{
		const auto& Children = GetChildren();
		std::optional<FLayout> Scratch;
		auto& State = Arrange.Query ? Scratch.emplace() : Layout;
		State.Bounds = Bounds;
		State.Scale = GetSurfaceScale();
		State.Thickness = Style.Thickness;
		State.HitWidth = Style.HitWidth;
		auto& Visible = State.Visible;
		auto& Tracks = State.Tracks;
		Visible.clear();
		Tracks.clear();
		for (size_t I = 0; I < PaneCount; ++I)
		{
			if (Children.GetChildAt(I)->IsCollapsed()) continue;
			Visible.push_back(I);
			auto Track = SlotAt(I).Value;
			if (!Track.Share.IsSet()) Track.Desired = std::max(Track.Minimum, Main(Children.GetChildAt(I)->GetCachedDesiredSize()));
			Tracks.push_back(Track);
		}
		if (Tracks.empty()) return;
		// Apply the preview before allocation. A third pane's minimum can borrow
		// from this pair, so directly shifting their edges would jump on release.
		const bool Preview = Drag && Drag->Initial.Matches(State);
		if (Preview)
		{
			Tracks[Drag->Boundary].Share = Drag->Left;
			Tracks[Drag->Boundary + 1].Share = Drag->Right;
		}
		const auto Available = Main(Bounds.Max - Bounds.Min) - float(Tracks.size() - 1) * Style.Thickness;
		const bool Fits = AllocateSplitTracks(Tracks, Available);
		auto Rect = [&](float Start, float End) -> FMonaRect {
			return {Point(Start, Cross(Bounds.Min)), Point(End, Cross(Bounds.Max))};
		};
		float Edge = Main(Bounds.Min);
		for (size_t I = 0; I < Tracks.size(); ++I)
		{
			const float End = Edge + Tracks[I].Length;
			Arrange(*Children.GetChildAt(Visible[I]), Rect(Edge, End));
			if (I + 1 == Tracks.size()) break;
			auto& Handle = static_cast<MHandle&>(*Children.GetChildAt(PaneCount + I));
			Edge = End + Style.Thickness;
			if (Arrange.Query) continue;
			Handle.Strip = Rect(End, Edge);
			const auto& A = Tracks[I];
			const auto& B = Tracks[I + 1];
			Handle.Resizable = (Preview && Drag->Boundary == I) || (Fits && A.Share.IsSet() && B.Share.IsSet()
				&& (A.Unconstrained > 0 || B.Unconstrained > 0) && A.Length + B.Length > A.Minimum + B.Minimum);
		}
		if (Arrange.Query) return;
		for (size_t I = 0; I + 1 < Tracks.size(); ++I)
		{
			auto& Handle = static_cast<MHandle&>(*Children.GetChildAt(PaneCount + I));
			const float Extra = Handle.Resizable ? (Style.HitWidth - Style.Thickness) * 0.5f : 0;
			Arrange(Handle, Rect(Main(Handle.Strip.Min) - Extra, Main(Handle.Strip.Max) + Extra));
		}
	}

	auto MSplitter::BeginResize(size_t Boundary, FVector2f Point) -> bool
	{
		const float Position = Main(GetArrangedGeometry().Inverse.Point(Point));
		if (Drag || !std::isfinite(Position)) return false;
		// Express the pressed edge relative to the pair's proportional origin.
		// Earlier panes can already have lent or borrowed space at this point.
		double Offset = Layout.Tracks[Boundary].Length;
		for (size_t I = 0; I < Boundary; ++I)
			Offset += double(Layout.Tracks[I].Length) - Layout.Tracks[I].Unconstrained;
		Drag.emplace(FDrag{Layout, Boundary, Position,
			Layout.Tracks[Boundary].Share.Get(), Layout.Tracks[Boundary + 1].Share.Get(), Offset});
		Invalidate(EMonaInvalidateWidgetReason::Paint);
		return true;
	}

	auto MSplitter::CancelResize(size_t Boundary) -> void
	{
		if (!Drag || Drag->Boundary != Boundary) return;
		Drag.reset();
		Invalidate(EMonaInvalidateWidgetReason::Arrange);
	}

	auto MSplitter::Resize(size_t Boundary, FVector2f Point, bool Commit) -> FMonaReply
	{
		const float Position = Main(GetArrangedGeometry().Inverse.Point(Point));
		if (!Drag || Drag->Boundary != Boundary) return FMonaReply::Unhandled();
		if (!std::isfinite(Position))
		{
			Drag.reset();
			Invalidate(EMonaInvalidateWidgetReason::Arrange);
			return FMonaReply::Handled().ReleaseMouseCapture();
		}
		const auto& A = Drag->Initial.Tracks[Boundary];
		const auto& B = Drag->Initial.Tracks[Boundary + 1];
		const float Delta = std::clamp(Position - Drag->Origin, A.Minimum - A.Length, B.Length - B.Minimum);
		const double Total = double(A.Share.Get()) + B.Share.Get();
		const double PairLength = double(A.Unconstrained) + B.Unconstrained;
		const double Ratio = std::clamp((Drag->InitialOffset + Delta) / PairLength, 0., 1.);
		const float Left = Delta == 0 ? A.Share.Get() : float(Total * Ratio);
		const float Right = Delta == 0 ? B.Share.Get() : float(Total * (1 - Ratio));
		const bool Valid = std::isfinite(Left) && std::isfinite(Right);
		if (!Commit)
		{
			if (Valid && (Drag->Left != Left || Drag->Right != Right))
			{
				Drag->Left = Left;
				Drag->Right = Right;
				Invalidate(EMonaInvalidateWidgetReason::Arrange);
			}
			return FMonaReply::Handled();
		}

		const bool Changed = Valid && (Left != A.Share.Get() || Right != B.Share.Get());
		Drag.reset();
		Invalidate(EMonaInvalidateWidgetReason::Arrange);
		if (Changed)
		{
			const size_t Before = Layout.Visible[Boundary], After = Layout.Visible[Boundary + 1];
			if (OnResizeRequested) OnResizeRequested(Before, Left, After, Right);
			else
			{
				SlotAt(Before).Value.Share = Left;
				SlotAt(After).Value.Share = Right;
			}
		}
		return FMonaReply::Handled().ReleaseMouseCapture();
	}

	auto MSplitter::SetStyleName(FName Value) -> void
	{
		if (!CanChange() || Value.IsNone() || StyleName == Value) return;
		StyleName = Value;
		OnStyleChanged();
	}

	auto MSplitter::OnStyleChanged() -> void
	{
		ApplyStyle(MonaCoreStyle::Resolve(GetStyleSet()).GetWidgetStyle<FMonaSplitterStyle>(StyleName));
	}

	auto MSplitterHandle::OnStyleChanged() -> void
	{
		ApplyStyle(MonaCoreStyle::Resolve(GetStyleSet()).GetWidgetStyle<FMonaSplitterStyle>("Splitter"));
	}
}
