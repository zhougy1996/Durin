#pragma once

#include "Widgets/MWidget.h"

namespace Durin
{
	// Keep the same focus path when the middle group wraps below the two ends.
	class MResponsiveToolbar final : public MFixedPanel
	{
	public:
		static auto Create(const std::shared_ptr<MWidget>& Leading, const std::shared_ptr<MWidget>& Middle,
			const std::shared_ptr<MWidget>& Trailing, float LeadingMin, float MiddleShrink) -> std::shared_ptr<MResponsiveToolbar>
		{
			if (!std::isfinite(LeadingMin) || LeadingMin < 0 || !std::isfinite(MiddleShrink) || MiddleShrink < 0) return {};
			auto Bar = std::shared_ptr<MResponsiveToolbar>(new MResponsiveToolbar);
			if (!Bar->AppendChild(Leading) || !Bar->AppendChild(Middle) || !Bar->AppendChild(Trailing)) return {};
			Bar->LeadingMinimum = LeadingMin;
			Bar->ShrinkBudget = MiddleShrink;
			return Bar;
		}

	private:
		MResponsiveToolbar() = default;
		auto MinimumMiddleWidth() const -> float
		{
			return std::max(0.f, GetChildren()[1]->GetCachedDesiredSize().x - ShrinkBudget);
		}
		float LeadingMinimum = 0, ShrinkBudget = 0;
		bool Wrapped = false;
		static constexpr float Gap = 6, Padding = 4;
		auto GetClipping() const -> EMonaClipping override { return EMonaClipping::ClipToBounds; }
		auto HasDynamicChildren() const -> bool override { return true; }
		auto UpdateChildrenAfterLayout() -> void override
		{
			const float Available = GetArrangedGeometry().GetLocalSize().x;
			const bool Wrap = Available < LeadingMinimum + MinimumMiddleWidth() + GetChildren()[2]->GetCachedDesiredSize().x
				+ 2 * (Padding + Gap);
			if (Wrapped == Wrap) return;
			Wrapped = Wrap;
			Invalidate(EMonaInvalidateWidgetReason::Layout);
		}
		auto ComputeDesiredSize() const -> FVector2f override
		{
			float Height = 0;
			for (const auto& Group : GetChildren()) Height = std::max(Height, Group->GetCachedDesiredSize().y);
			const float Ends = LeadingMinimum + Gap + GetChildren()[2]->GetCachedDesiredSize().x;
			const float Width = Wrapped ? std::max(Ends, MinimumMiddleWidth()) : Ends + Gap + MinimumMiddleWidth();
			return {Width + 2 * Padding, (Height + 2 * Padding) * (Wrapped ? 2.f : 1.f)};
		}
		auto OnArrangeChildren(FMonaRect Bounds, const FArrangeChild& Arrange) const -> void override
		{
			const auto& Groups = GetChildren();
			const float Left = Bounds.Min.x + Padding, Right = std::max(Left, Bounds.Max.x - Padding);
			const float Height = (Bounds.Max.y - Bounds.Min.y) / (Wrapped ? 2.f : 1.f);
			const float End = std::max(Left, Right - Groups[2]->GetCachedDesiredSize().x);
			const float Limit = Wrapped ? Right : std::max(Left, End - Gap);
			// Shrink the middle before clipping the leading group's preferred content.
			const float Preferred = std::max(LeadingMinimum, Groups[0]->GetCachedDesiredSize().x);
			const float Middle = std::clamp(Limit - Left - Preferred - Gap, MinimumMiddleWidth(),
				Groups[1]->GetCachedDesiredSize().x);
			const float Start = Wrapped ? Left : std::max(Left, Limit - Middle);
			auto Place = [&](size_t Index, float X, float MaxX, float Y) {
				const float H = std::min(Height, Groups[Index]->GetCachedDesiredSize().y);
				const float Top = Y + (Height - H) * .5f;
				Arrange(*Groups[Index], {{X, Top}, {std::max(X, MaxX), Top + H}});
			};
			Place(0, Left, (Wrapped ? End : Start) - Gap, Bounds.Min.y);
			Place(1, Start, Limit, Bounds.Min.y + (Wrapped ? Height : 0));
			Place(2, End, Right, Bounds.Min.y);
		}
	};
}
