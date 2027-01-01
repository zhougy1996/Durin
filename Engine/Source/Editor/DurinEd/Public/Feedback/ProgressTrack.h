#pragma once

#include "CoreMinimal.h"
#include "Styling/MonaBrush.h"
#include "Styling/MonaButtonStyle.h"
#include "Styling/MonaTableStyle.h"

#include "Misc/FeedbackContext.h"
#include "Styling/MonaCoreStyle.h"

namespace Durin
{
	class MProgressTrack final : public MLeafWidget
	{
	public:
		auto Update(const FSlowTaskSnapshot& Task) -> void
		{
			const float NextWidth = Task.Fraction ? static_cast<float>(std::clamp(*Task.Fraction, 0., 1.)) : .25f;
			const float NextLeft = Task.Fraction ? 0.f : .375f * (1.f - std::cos(float(Task.ElapsedSeconds) * 4.f));
			if (NextWidth == Width && NextLeft == Left) return;
			Width = NextWidth;
			Left = NextLeft;
			Invalidate(EMonaInvalidateWidgetReason::Paint);
		}

	private:
		float Left = 0, Width = 0;
		auto ComputeDesiredSize() const -> FVector2f override { return {120, 8}; }
		auto OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override
		{
			const auto& Style = MonaCoreStyle::Resolve(GetStyleSet());
			FMonaBrush::Rounded(Style.GetWidgetStyle<FMonaTableScrollBarStyle>("TableScrollBar").Track.Tint, 4).Paint(Out, Bounds, Clip);
			if (Width <= 0) return;
			const float Size = Bounds.Max.x - Bounds.Min.x;
			Bounds.Min.x += Size * Left;
			Bounds.Max.x = Bounds.Min.x + Size * Width;
			FMonaBrush::Rounded(Style.GetWidgetStyle<FMonaButtonStyle>("Primary").Frame.Background.Tint, 4).Paint(Out, Bounds, Clip);
		}
	};
}
