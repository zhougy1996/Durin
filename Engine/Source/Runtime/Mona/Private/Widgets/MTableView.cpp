#include "Widgets/MTableView.h"
#include "Styling/MonaTableStyle.h"
#include "Styling/MonaCoreStyle.h"
#include "Widgets/MTableViewBase.h"

namespace Durin
{
	MTableView::MTableView() = default;

	namespace
	{
		class MTableScrollBar final : public MLeafWidget
		{
		public:
			struct FArguments { std::shared_ptr<MTableViewBase> Body; };
			auto Construct(FArguments Args) -> void
			{
				Body = Args.Body;
			}

		private:
			struct FThumb
			{
				FMonaRect Bounds;
				float Travel;
			};

			auto Thumb(FMonaRect Track, FMonaTableScrollMetrics Metrics) const -> FThumb
			{
				const float Length = Track.Max.y - Track.Min.y;
				const float Size = std::min(Length, std::max(Style.MinimumThumb, Length * Metrics.ThumbFraction()));
				const float Travel = Length - Size;
				Track.Min.y += Travel * Metrics.Position();
				Track.Max.y = Track.Min.y + Size;
				return {Track, Travel};
			}

			auto ApplyStyle(const FMonaTableScrollBarStyle& Value) -> void
			{
				if (Style == Value) return;
				const bool Resize = Value.Thickness != Style.Thickness;
				Style = Value;
				Invalidate(Resize ? EMonaInvalidateWidgetReason::Layout : EMonaInvalidateWidgetReason::Paint);
			}

			auto ComputeDesiredSize() const -> FVector2f override { return {Style.Thickness, 0}; }

			auto OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override
			{
				Style.Track.Paint(Out, Bounds, Clip);
				auto View = Body.lock();
				if (!View) return;
				const auto Metrics = View->GetScrollMetrics();
				if (Metrics.MaxOffset() <= 0) return;
				const auto& Brush = HasCapture() ? Style.Active : IsHovered() ? Style.Hovered : Style.Thumb;
				Brush.Paint(Out, Thumb(Bounds, Metrics).Bounds, Clip);
			}

			auto IsCaptureGeometryValid() const -> bool override
			{
				const auto Clip = GetArrangedClip();
				auto View = Body.lock();
				return View && View->IsEffectivelyEnabled() && Clip.Max.x > Clip.Min.x && Clip.Max.y > Clip.Min.y
					&& GetArrangedBounds() == PressTrack && View->GetContentHeight() == PressContent
					&& Thumb(PressTrack, View->GetScrollMetrics()).Travel == PressTravel;
			}

			auto OnMouseButtonDoubleClick(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply override
			{
				return OnMouseButtonDown(Geometry, Event);
			}

			auto OnMouseButtonDown(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply override
			{
				if (Event.Button != EMouseButton::Left) return FMonaReply::Unhandled();
				auto View = Body.lock();
				if (!View || !View->IsEffectivelyEnabled()) return FMonaReply::Unhandled();
				const auto Metrics = View->GetScrollMetrics();
				if (Metrics.MaxOffset() <= 0) return FMonaReply::Unhandled();
				const auto Track = Geometry.Bounds;
				const auto Handle = Thumb(Track, Metrics);
				const auto Point = Geometry.Inverse.Point(Event.Position);
				if (!Handle.Bounds.Contains(Point))
				{
					View->ScrollBy(Point.y < Handle.Bounds.Min.y ? -Metrics.Viewport : Metrics.Viewport);
					return FMonaReply::Handled();
				}
				if (Handle.Travel <= 0) return FMonaReply::Unhandled();
				PressTrack = Track;
				PressTravel = Handle.Travel;
				PressContent = Metrics.Content;
				Grab = Point.y - Handle.Bounds.Min.y;
				return FMonaReply::Handled().CaptureMouse(shared_from_this());
			}

			auto OnMouseMove(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply override
			{
				if (!HasCapture()) return FMonaReply::Unhandled();
				auto View = Body.lock();
				if (!View || !View->IsEffectivelyEnabled()) return FMonaReply::Unhandled();
				const auto Metrics = View->GetScrollMetrics();
				if (Metrics.MaxOffset() <= 0) return FMonaReply::Unhandled();
				const float Position = (Geometry.SurfaceToLocal(Event.Position).y - Grab) / PressTravel;
				View->SetScrollOffset(std::clamp(Position, 0.f, 1.f) * Metrics.MaxOffset());
				return FMonaReply::Handled();
			}

			auto OnMouseButtonUp(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply override
			{
				if (Event.Button != EMouseButton::Left) return FMonaReply::Unhandled();
				if (!HasCapture()) return FMonaReply::Unhandled();
				OnMouseMove(Geometry, Event);
				return FMonaReply::Handled().ReleaseMouseCapture();
			}

			std::weak_ptr<MTableViewBase> Body;
			FMonaTableScrollBarStyle Style;
			FMonaRect PressTrack;
			float PressTravel = 0, PressContent = 0, Grab = 0;

		protected:
			auto OnStyleChanged() -> void override
			{
				ApplyStyle(MonaCoreStyle::Resolve(GetStyleSet()).GetWidgetStyle<FMonaTableScrollBarStyle>("TableScrollBar"));
			}
		};
	}

	auto MTableView::Construct(FArguments Args) -> void
	{
		require(Args.Body);
		if (Args.Header) require(AppendChild(Args.Header));
		require(AppendChild(Args.Body));
		Body = std::move(Args.Body);
		Header = std::move(Args.Header);
		Visibility = Args.Visibility;
		ScrollBar = MNew<MTableScrollBar>({.Body = Body});
		require(AppendChild(ScrollBar));
	}

	auto MTableView::SetScrollBarVisibility(EMonaTableScrollBar Value) -> void
	{
		if (!CanChange() || Visibility == Value) return;
		Visibility = Value;
		Invalidate(EMonaInvalidateWidgetReason::Layout);
	}

	auto MTableView::ComputeDesiredSize() const -> FVector2f
	{
		auto Desired = Header ? Header->GetCachedDesiredSize() : FVector2f{};
		if (Visibility == EMonaTableScrollBar::Always) Desired.x += ScrollBar->GetCachedDesiredSize().x;
		return Desired;
	}

	auto MTableView::OnArrangeChildren(FMonaRect Bounds, const FArrangeChild& Arrange) const -> void
	{
		const float Top = Bounds.Min.y;
		if (Header) Bounds.Min.y = std::min(Bounds.Max.y, Top + Header->GetCachedDesiredSize().y);
		const float Height = Bounds.Max.y - Bounds.Min.y;
		const bool Show = !Body->IsCollapsed() && (Visibility == EMonaTableScrollBar::Always
			|| (Visibility == EMonaTableScrollBar::Auto && Body->GetContentHeight() > Height));
		const float Right = Bounds.Max.x;
		if (Show) Bounds.Max.x = std::max(Bounds.Min.x, Right - ScrollBar->GetCachedDesiredSize().x);
		if (Header) Arrange(*Header, {{Bounds.Min.x, Top}, {Bounds.Max.x, Bounds.Min.y}});
		Arrange(*Body, Bounds);
		if (Show) Arrange(*ScrollBar, {{Bounds.Max.x, Bounds.Min.y}, {Right, Bounds.Max.y}});
	}

	auto MTableView::OnMouseWheel(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply
	{
		if (Body->IsHovered() || Body->IsCollapsed() || !Body->IsEnabled()) return FMonaReply::Unhandled();
		return Body->ScrollBy(-Event.WheelDelta * Body->GetLineHeight()) ? FMonaReply::Handled() : FMonaReply::Unhandled();
	}
}
