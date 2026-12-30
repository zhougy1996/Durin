#pragma once

#include "CoreMinimal.h"
#include "Widgets/MControls.h"

namespace Durin
{
	class MEditorSlider final : public MLeafWidget
	{
	public:
		struct FArguments
		{
			float Min = 0, Max = 1, Step = 1;
		};
		explicit MEditorSlider(FArguments Args)
			: Min(Args.Min), Max(Args.Max), Step(Args.Step), Value(Args.Min)
		{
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
		const float Min, Max, Step;
		static constexpr float Radius = 5;
		float Value;
		std::optional<float> Drag;

		auto ComputeDesiredSize() const -> FVector2f override { return {104, 22}; }
		auto OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override
		{
			const auto& Style = FMonaStyleSet::Resolve(GetStyleSet());
			const float Y = (Bounds.Min.y + Bounds.Max.y) * .5f;
			const float Left = Bounds.Min.x + Radius, Right = Bounds.Max.x - Radius;
			if (Right <= Left) return;
			const float X = std::lerp(Left, Right, (Drag.value_or(Value) - Min) / (Max - Min));
			const auto Accent = Style.TableRow.Selector.Tint;
			FMonaBrush::Rounded(Style.Separator.Tint, 1).Paint(Out, {{Left, Y - 1}, {Right, Y + 1}}, Clip);
			FMonaBrush::Rounded(Accent, 1).Paint(Out, {{Left, Y - 1}, {X, Y + 1}}, Clip);
			FMonaBrush::Rounded(Accent, Radius).Paint(Out, {{X - Radius, Y - Radius}, {X + Radius, Y + Radius}}, Clip);
		}
		auto OnInput(const FMonaInput& Event) -> FMonaReply override
		{
			const bool Start = Event.Type == EMonaInput::Down;
			const bool Done = Event.Type == EMonaInput::Up;
			const bool Cancel = Event.Type == EMonaInput::CaptureLost || Event.IsCancel();
			if (!Start && (!Drag || (!Done && !Cancel && Event.Type != EMonaInput::Move))) return {};
			Invalidate(EMonaInvalidateWidgetReason::Paint);
			const auto Point = Event.GetLocalPosition();
			const float Width = Event.Geometry.GetLocalSize().x - 2 * Radius;
			if (Cancel || !Point || Width <= 0)
			{
				Drag.reset();
				return {.bHandled = true, .bRelease = true};
			}
			// Preview the thumb while dragging. Commit only on release.
			const float T = std::clamp((Point->x - Radius) / Width, 0.f, 1.f);
			const float Next = std::min(Max, Min + Step * std::round(T * (Max - Min) / Step));
			if (Done)
			{
				Drag.reset();
				if (Commit) Commit(Next);
			}
			else Drag = Next;
			return {.bHandled = true, .bCapture = Start, .bRelease = Done};
		}
	};
}
