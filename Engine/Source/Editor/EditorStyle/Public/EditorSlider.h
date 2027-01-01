#pragma once

#include "CoreMinimal.h"
#include "Styling/MonaBrush.h"
#include "Styling/MonaTableStyle.h"
#include "Styling/MonaCoreStyle.h"

namespace Durin
{
	class MEditorSlider final : public MLeafWidget
	{
	public:
		struct FArguments
		{
			float Min = 0, Max = 1, Step = 1;
		};
		auto Construct(FArguments Args) -> void
		{
			Min = Args.Min;
			Max = Args.Max;
			Step = Args.Step;
			Value = Args.Min;
			require(Min < Max && Step > 0);
		}

		std::function<void(float)> Commit;
		auto SetValue(float Next) -> void
		{
			Next = std::clamp(Next, Min, Max);
			if (Next == Value) return;
			Value = Next;
			Invalidate(EMonaInvalidateWidgetReason::Paint);
		}

	private:
		float Min, Max, Step;
		static constexpr float Radius = 5;
		float Value;
		std::optional<float> Drag;

		auto ComputeDesiredSize() const -> FVector2f override { return {104, 22}; }
		auto OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override
		{
			const auto& Style = MonaCoreStyle::Resolve(GetStyleSet());
			const float Y = (Bounds.Min.y + Bounds.Max.y) * .5f;
			const float Left = Bounds.Min.x + Radius, Right = Bounds.Max.x - Radius;
			if (Right <= Left) return;
			const float X = std::lerp(Left, Right, (Drag.value_or(Value) - Min) / (Max - Min));
			const auto Accent = Style.GetWidgetStyle<FMonaTableRowStyle>("TableRow").Selector.Tint;
			FMonaBrush::Rounded(Style.GetWidgetStyle<FMonaBrush>("Separator").Tint, 1).Paint(Out, {{Left, Y - 1}, {Right, Y + 1}}, Clip);
			FMonaBrush::Rounded(Accent, 1).Paint(Out, {{Left, Y - 1}, {X, Y + 1}}, Clip);
			FMonaBrush::Rounded(Accent, Radius).Paint(Out, {{X - Radius, Y - Radius}, {X + Radius, Y + Radius}}, Clip);
		}
		auto OnMouseButtonDoubleClick(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply override
		{
			return OnMouseButtonDown(Geometry, Event);
		}

		auto OnMouseButtonDown(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply override
		{
			if (Event.Button != EMouseButton::Left) return FMonaReply::Unhandled();
			if (!UpdateThumb(Geometry, Event)) return FMonaReply::Unhandled();
			return FMonaReply::Handled().CaptureMouse(shared_from_this());
		}

		auto OnMouseMove(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply override
		{
			if (!Drag) return FMonaReply::Unhandled();
			if (!UpdateThumb(Geometry, Event)) return FMonaReply::Handled().ReleaseMouseCapture();
			return FMonaReply::Handled();
		}

		auto OnMouseButtonUp(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply override
		{
			if (Event.Button != EMouseButton::Left) return FMonaReply::Unhandled();
			if (!Drag) return FMonaReply::Unhandled();
			if (UpdateThumb(Geometry, Event))
			{
				const auto Value = *Drag;
				Drag.reset();
				if (Commit) Commit(Value);
			}
			return FMonaReply::Handled().ReleaseMouseCapture();
		}

		auto OnKeyDown(const FMonaGeometry& Geometry, const FMonaKeyEvent& Event) -> FMonaReply override
		{
			if (!Drag || !Event.IsCancel()) return FMonaReply::Unhandled();
			return FMonaReply::Handled().ReleaseMouseCapture();
		}

		auto OnMouseCaptureLost(const FMonaCaptureLostEvent& Event) -> void override
		{
			if (Drag)
			{
				Drag.reset();
				Invalidate(EMonaInvalidateWidgetReason::Paint);
			}
		}

		auto UpdateThumb(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> bool
		{
			Invalidate(EMonaInvalidateWidgetReason::Paint);
			const auto Point = Geometry.SurfaceToLocal(Event.Position);
			const float Width = Geometry.GetLocalSize().x - 2 * Radius;
			if (Width <= 0)
			{
				Drag.reset();
				return false;
			}
			// Preview the thumb while dragging. Commit only on release.
			const float T = std::clamp((Point.x - Radius) / Width, 0.f, 1.f);
			const float Next = std::min(Max, Min + Step * std::round(T * (Max - Min) / Step));
			Drag = Next;
			return true;
		}
	};
}
