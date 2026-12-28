#pragma once

#include "Widgets/MControls.h"

namespace Durin
{
	// Panel stacks add drag and docking semantics. Document strips use the same
	// focus ring, foreground fill and active indicator without a dock session.
	class MTabButton : public MPressable
	{
	public:
		explicit MTabButton(std::function<void()> InSelect)
			: Select(std::move(InSelect)) { OnStyleChanged(); }
		std::weak_ptr<MWidget> Stack;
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
			if (auto Owner = Stack.lock(); bForeground && (!Owner || Owner->HasFocusWithin()))
				Active.PaintBottom(Out, Bounds, Clip);
		}
	};

	class MTabCloseButton final : public MPressable
	{
	public:
		explicit MTabCloseButton(std::function<void()> InClose) : Close(std::move(InClose)) { OnStyleChanged(); }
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
			const auto Min = (Bounds.Min + Bounds.Max - Icon.Size) * .5f;
			Icon.Paint(Out, {Min, Min + Icon.Size}, Clip, GetSurfaceScale());
		}
	};
}
