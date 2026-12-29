#include "Widgets/MTableView.h"
#include "Widgets/MListView.h"

namespace Durin
{
	namespace
	{
		class MTableScrollBar final : public TMonaStyled<MLeafWidget, &FMonaStyles::TableScrollBar>
		{
		public:
			explicit MTableScrollBar(const std::shared_ptr<MTableViewBase>& InBody) : Body(InBody) {}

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

			auto ApplyStyle(const FMonaTableScrollBarStyle& Value) -> void override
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

			auto OnInput(const FMonaInput& Event) -> FMonaReply override
			{
				auto View = Body.lock();
				if (!View || !View->IsEffectivelyEnabled()) return {};
				const auto Metrics = View->GetScrollMetrics();
				if (Metrics.MaxOffset() <= 0) return {};
				if (Event.Type == EMonaInput::Down)
				{
					const auto Track = Event.Geometry.Bounds;
					const auto Handle = Thumb(Track, Metrics);
					const auto Point = Event.Geometry.Inverse.Point(Event.Position);
					if (!Handle.Bounds.Contains(Point))
					{
						View->ScrollBy(Point.y < Handle.Bounds.Min.y ? -Metrics.Viewport : Metrics.Viewport);
						return {true};
					}
					if (Handle.Travel <= 0) return {};
					PressTrack = Track;
					PressTravel = Handle.Travel;
					PressContent = Metrics.Content;
					Grab = Point.y - Handle.Bounds.Min.y;
					return {.bHandled = true, .bCapture = true};
				}
				if (!HasCapture() || (Event.Type != EMonaInput::Move && Event.Type != EMonaInput::Up)) return {};
				const float Position = (Event.Geometry.SurfaceToLocal(Event.Position).y - Grab) / PressTravel;
				View->SetScrollOffset(std::clamp(Position, 0.f, 1.f) * Metrics.MaxOffset());
				return {.bHandled = true, .bRelease = Event.Type == EMonaInput::Up};
			}

			std::weak_ptr<MTableViewBase> Body;
			FMonaTableScrollBarStyle Style;
			FMonaRect PressTrack;
			float PressTravel = 0, PressContent = 0, Grab = 0;
		};
	}

	auto MTableView::Create(std::shared_ptr<MTableViewBase> Body, std::shared_ptr<MHeaderRow> Header,
		EMonaTableScrollBar Visibility) -> std::shared_ptr<MTableView>
	{
		auto Table = std::shared_ptr<MTableView>(new MTableView);
		if (!Body || (Header && !Table->AppendChild(Header)) || !Table->AppendChild(Body)) return {};
		Table->Body = std::move(Body);
		Table->Header = std::move(Header);
		Table->Visibility = Visibility;
		Table->ScrollBar = std::make_shared<MTableScrollBar>(Table->Body);
		Table->AppendChild(Table->ScrollBar);
		return Table;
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

	auto MTableView::OnInput(const FMonaInput& Event) -> FMonaReply
	{
		if (Event.Type != EMonaInput::Wheel || Body->IsHovered() || Body->IsCollapsed() || !Body->IsEnabled()) return {};
		return {Body->ScrollBy(-Event.WheelDelta * Body->GetLineHeight())};
	}
}
