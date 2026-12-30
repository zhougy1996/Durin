#pragma once

#include "Widgets/MControls.h"

namespace Durin
{
	// A panel borrows its stack's focus state. A document keeps its marker
	// when focus moves to another stack.
	class MTabButton : public MPressable
	{
	public:
		struct FArguments { std::function<void()> OnSelect; };
		auto Construct(FArguments Args) -> void
		{
			Select = std::move(Args.OnSelect);
			OnStyleChanged();
		}
		std::weak_ptr<MWidget> Stack;
		auto IsForeground() const -> bool { return bForeground; }
		auto SetForeground(bool Value) -> void
		{
			if (bForeground == Value) return;
			bForeground = Value;
			OnStyleChanged();
			Invalidate(EMonaInvalidateWidgetReason::Paint);
		}

	private:
		bool bForeground = false;
		std::function<void()> Select;
		auto Activate(EMonaInputSource) -> void override { Select(); }
		FMonaBrush Active;
		auto OnStyleChanged() -> void override
		{
			const auto& Style = FMonaStyleSet::Resolve(GetStyleSet()).Dock;
			ApplyFrame(bForeground ? Style.Foreground : Style.Tab);
			if (Active != Style.Active)
			{
				Active = Style.Active;
				Invalidate(EMonaInvalidateWidgetReason::Paint);
			}
		}
		auto OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override
		{
			MPressable::OnPaint(Out, Bounds, Clip);
			if (!bForeground) return;
			auto Owner = Stack.lock();
			if (Active.Size.x <= 0)
			{
				if (!Owner || Owner->HasFocusWithin()) Active.PaintBottom(Out, Bounds, Clip);
			}
			else if (Owner)
			{
				auto Mark = Active;
				if (!Owner->HasFocusWithin())
				{
					Mark.Tint = FMonaStyleSet::Resolve(GetStyleSet()).Caption.Text.Foreground;
					Mark.ScaleTintOpacity(.65f);
				}
				Bounds.Min.x += 3;
				Bounds.Min.y += 7;
				Bounds.Max.y -= 7;
				if (Bounds.Max.y > Bounds.Min.y) Mark.PaintLeft(Out, Bounds, Clip);
			}
			else
			{
				Bounds.Min.x += 10;
				Bounds.Max.x -= 10;
				Bounds.Max.y = Bounds.Min.y + Active.Size.y;
				if (Bounds.Max.x > Bounds.Min.x) Active.Paint(Out, Bounds, Clip);
			}
		}
	};

	class MTabCloseButton final : public MPressable
	{
	public:
		std::weak_ptr<MTabButton> Tab;
		struct FArguments { std::function<void()> OnClose; };
		auto Construct(FArguments Args) -> void
		{
			Close = std::move(Args.OnClose);
			OnStyleChanged();
		}
	private:
		FMonaBrush Icon;
		std::function<void()> Close;
		auto Activate(EMonaInputSource) -> void override { Close(); }
		auto OnStyleChanged() -> void override
		{
			const auto& Style = FMonaStyleSet::Resolve(GetStyleSet());
			ApplyFrame(Style.Tool.Frame);
			if (Icon == Style.Dock.Close) return;
			const bool Resize = Icon.Size != Style.Dock.Close.Size;
			Icon = Style.Dock.Close;
			Invalidate(Resize ? EMonaInvalidateWidgetReason::MeasureLeaf : EMonaInvalidateWidgetReason::Paint);
		}
		auto ComputeDesiredSize() const -> FVector2f override { return Icon.Size + FVector2f(6); }
		auto OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override
		{
			MPressable::OnPaint(Out, Bounds, Clip);
			if (auto Owner = Tab.lock(); Owner && !Owner->IsForeground() && !GetParent()->IsHovered()
				&& !IsHovered() && !HasFocusWithin()) return;
			const auto Min = (Bounds.Min + Bounds.Max - Icon.Size) * .5f;
			Icon.Paint(Out, {Min, Min + Icon.Size}, Clip, GetSurfaceScale());
		}
	};
}
