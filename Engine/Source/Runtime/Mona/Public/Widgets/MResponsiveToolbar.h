#pragma once

#include "Widgets/MWidget.h"

namespace Durin
{
	// Keep the same focus path when the middle group wraps below the two ends.
	class MResponsiveToolbar final : public MFixedPanel
	{
	public:
		struct FArguments
		{
			std::shared_ptr<MWidget> Leading, Middle, Trailing;
			float LeadingMinimum = 0, MiddleShrink = 0;
		};
		auto Construct(FArguments Args) -> void
		{
			require(std::isfinite(Args.LeadingMinimum) && Args.LeadingMinimum >= 0);
			require(std::isfinite(Args.MiddleShrink) && Args.MiddleShrink >= 0);
			LeadingMinimum = Args.LeadingMinimum;
			ShrinkBudget = Args.MiddleShrink;
			require(AttachChildren({Args.Leading, Args.Middle, Args.Trailing}));
		}

	private:
		auto MinimumMiddleWidth() const -> float
		{
			return std::max(0.f, GetChildren().GetChildAt(1)->GetCachedDesiredSize().x - ShrinkBudget);
		}
		float LeadingMinimum = 0, ShrinkBudget = 0;
		bool Wrapped = false;
		static constexpr float Gap = 6, Padding = 4;
		auto GetClipping() const -> EMonaClipping override { return EMonaClipping::ClipToBounds; }
		auto HasDynamicChildren() const -> bool override { return true; }
		auto UpdateChildrenAfterLayout() -> void override
		{
			const float Available = GetArrangedGeometry().GetLocalSize().x;
			const bool Wrap = Available < LeadingMinimum + MinimumMiddleWidth() + GetChildren().GetChildAt(2)->GetCachedDesiredSize().x
				+ 2 * (Padding + Gap);
			if (Wrapped == Wrap) return;
			Wrapped = Wrap;
			Invalidate(EMonaInvalidateWidgetReason::Layout);
		}
		auto ComputeDesiredSize() const -> FVector2f override
		{
			float Height = 0;
			for (size_t I = 0; I < GetChildren().Num(); ++I)
				Height = std::max(Height, GetChildren().GetChildAt(I)->GetCachedDesiredSize().y);
			const float Ends = LeadingMinimum + Gap + GetChildren().GetChildAt(2)->GetCachedDesiredSize().x;
			const float Width = Wrapped ? std::max(Ends, MinimumMiddleWidth()) : Ends + Gap + MinimumMiddleWidth();
			return {Width + 2 * Padding, (Height + 2 * Padding) * (Wrapped ? 2.f : 1.f)};
		}
		auto OnArrangeChildren(FMonaRect Bounds, const FArrangeChild& Arrange) const -> void override
		{
			const auto& Groups = GetChildren();
			const float Left = Bounds.Min.x + Padding, Right = std::max(Left, Bounds.Max.x - Padding);
			const float Height = (Bounds.Max.y - Bounds.Min.y) / (Wrapped ? 2.f : 1.f);
			const float End = std::max(Left, Right - Groups.GetChildAt(2)->GetCachedDesiredSize().x);
			const float Limit = Wrapped ? Right : std::max(Left, End - Gap);
			// Shrink the middle before clipping the leading group's preferred content.
			const float Preferred = std::max(LeadingMinimum, Groups.GetChildAt(0)->GetCachedDesiredSize().x);
			const float Middle = std::clamp(Limit - Left - Preferred - Gap, MinimumMiddleWidth(),
				Groups.GetChildAt(1)->GetCachedDesiredSize().x);
			const float Start = Wrapped ? Left : std::max(Left, Limit - Middle);
			auto Place = [&](size_t Index, float X, float MaxX, float Y) {
				const float H = std::min(Height, Groups.GetChildAt(Index)->GetCachedDesiredSize().y);
				const float Top = Y + (Height - H) * .5f;
				Arrange(*Groups.GetChildAt(Index), {{X, Top}, {std::max(X, MaxX), Top + H}});
			};
			Place(0, Left, (Wrapped ? End : Start) - Gap, Bounds.Min.y);
			Place(1, Start, Limit, Bounds.Min.y + (Wrapped ? Height : 0));
			Place(2, End, Right, Bounds.Min.y);
		}
	};
}
