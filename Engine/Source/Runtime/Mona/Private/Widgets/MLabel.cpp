#include "Styling/MonaCoreStyle.h"
#include "Styling/MonaBrush.h"
#include "Styling/MonaTextStyle.h"
#include "Widgets/MLabel.h"
#include "Widgets/MTextBlock.h"
#include "Rendering/MonaDrawElements.h"

#include "Fonts/MonaTextMetrics.h"
#include "Widgets/MonaTreeSearch.h"

namespace Durin
{
	auto MTextBlock::GetAttributeDescriptor() const -> const FMonaAttributeDescriptor&
	{
		using F = FMonaAttributeDescriptor;
		static const F Descriptor(MLeafWidget::GetAttributeDescriptor(), {
			F::Member<&MTextBlock::Text>([](MWidget& Owner) {
				auto& Block = static_cast<MTextBlock&>(Owner);
				Block.Layout.reset();
				Block.OnTextUpdated();
			})
		});
		return Descriptor;
	}

	auto MTextBlock::SetText(TAttribute<std::string> Value) -> void
	{
		Text.Assign(*this, std::move(Value));
	}

	auto MTextBlock::ApplyText(std::string Value) -> void
	{
		Text.SetLocal(*this, std::move(Value));
	}

	auto MTextBlock::ApplyLabel(const FMonaLabelStyle& Value) -> void
	{
		if (!CanChange() || Style == Value || !Value.IsValid()) return;
		const bool bFont = !Style.Text.SameMetrics(Value.Text);
		const bool bLayout = bFont || Style.Insets() != Value.Insets();
		if (bFont) Layout.reset();
		Style = Value;
		Invalidate(bLayout ? EMonaInvalidateWidgetReason::Layout : EMonaInvalidateWidgetReason::Paint);
	}

	auto MTextBlock::ComputeDesiredSize() const -> FVector2f
	{
		if (!GetText().empty() && (!Layout || !Layout->IsCurrent()))
			Layout = Mona::ShapeText(GetText(), Style.Text);
		return Style.Insets() * 2.f + (Layout ? Layout->Size : FVector2f{});
	}

	auto MTextBlock::OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void
	{
		PaintText(Out, Bounds, Clip, Layout);
	}

	auto MTextBlock::PaintText(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip,
		const Mona::FShapedGlyphSequencePtr& Run) const -> void
	{
		if (!Run) return;
		const FVector2f Start = Bounds.Min + Style.Insets();
		FMonaDrawElement::MakeShapedText(Out, 0, GetArrangedGeometry().ToPaintGeometry(Start, Run->Size), Run,
			EMonaDrawEffect::None, IsEffectivelyEnabled() ? Style.Text.Foreground : Style.Disabled);
	}

	auto MWrappedLabel::UpdateChildrenAfterLayout() -> void
	{
		const float Available = GetArrangedGeometry().GetLocalSize().x - 2 * GetStyle().Insets().x;
		if (Available <= 0 || Available == Width) return;
		Width = Available;
		Invalidate(EMonaInvalidateWidgetReason::MeasureLeaf);
	}

	auto MWrappedLabel::ComputeDesiredSize() const -> FVector2f
	{
		const auto& Style = GetStyle();
		Wrapped.Reflow(GetText(), Style.Text, Width);
		return Style.Insets() * 2.f + Wrapped.Size;
	}

	auto MWrappedLabel::OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void
	{
		for (const auto& Line : Wrapped.Lines)
		{
			auto Row = Bounds;
			Row.Min.y += Line.Top;
			const float Top = Row.Min.y + GetStyle().Insets().y;
			if (Top >= Clip.Max.y) break;
			if (Top + Line.Run->Size.y <= Clip.Min.y) continue;
			PaintText(Out, Row, Clip, Line.Run);
		}
	}

	auto MEllipsisLabel::GetToolTip() const -> std::shared_ptr<const FMonaToolTip>
	{
		if (auto Explicit = MWidget::GetToolTip()) return Explicit;
		const auto Bounds = GetArrangedGeometry();
		if (!Bounds.IsArranged() || GetText().empty() || GetCachedDesiredSize().x <= Bounds.GetLocalSize().x) return {};
		if (!OverflowTip || OverflowTip->Text != GetText())
			OverflowTip = std::make_shared<FMonaToolTip>(FMonaToolTip{GetText()});
		return OverflowTip;
	}

	auto MEllipsisLabel::SetMiddleEllipsis(bool Enabled, char Separator) -> void
	{
		if (!CanChange() || (bMiddleEllipsis == Enabled && TailSeparator == Separator)) return;
		bMiddleEllipsis = Enabled;
		TailSeparator = Separator;
		Source.reset();
		Invalidate(EMonaInvalidateWidgetReason::Paint);
	}

	auto MEllipsisLabel::FitText(float Available) const -> void
	{
		const auto& Full = GetTextLayout();
		if (Width == Available && Source.lock() == Full && Full) return;
		Source = Full;
		Width = Available;
		Display = Full;
		if (!Full || Full->Size.x <= Width) return;

		const auto& Style = GetStyle().Text;
		Display = Mona::ShapeText("…", Style);
		if (!Display || Display->Size.x > Width)
		{
			Display.reset();
			return;
		}
		const auto& Stops = Full->GetCaretStops();
		if (Stops.size() < 2) return;

		MarkerWidth = Display->Size.x;
		const float Budget = Width - MarkerWidth;
		size_t Tail = Stops.size() - 1;
		if (bMiddleEllipsis)
		{
			const auto& Text = GetText();
			const auto Split = TailSeparator ? Text.rfind(TailSeparator) : std::string::npos;
			const bool Segment = Split != std::string::npos && Split + 1 < Text.size();
			// For unsegmented text reserve about a fifth for the prefix, but
			// never at the expense of the last cluster.
			const float Last = *Full->GetMeasuredWidth(Stops[Tail - 1].Byte, Text.size());
			const float Limit = Segment ? Budget : std::min(Budget, std::max(Last, Budget * .8f));
			const auto Earliest = Segment ? Full->Stop(Split + 1) : Stops.begin() + 1;
			const auto Fit = std::ranges::lower_bound(Earliest, Stops.end(), Stops.back().Advance - Limit,
				{}, &Mona::FCaretStop::Advance);
			Tail = size_t(Fit - Stops.begin());
		}
		const float Remaining = Budget - *Full->GetMeasuredWidth(Stops[Tail].Byte, GetText().size());
		const auto Prefix = std::ranges::upper_bound(Stops.begin(), Stops.begin() + Tail,
			std::max(0.f, Remaining), {}, &Mona::FCaretStop::Advance);
		size_t Head = size_t(Prefix - Stops.begin()) - 1;

		// Joining the runs changes kerning and ink bounds. Trim the prefix first.
		while (Head || Tail + 1 < Stops.size())
		{
			auto Text = GetText().substr(0, Stops[Head].Byte);
			Text += "…";
			Text.append(GetText(), Stops[Tail].Byte);
			auto Short = Mona::ShapeText(Text, Style);
			if (Short && Short->Size.x <= Width)
			{
				Display = std::move(Short);
				return;
			}
			if (Head) --Head;
			else ++Tail;
		}
	}

	auto MEllipsisLabel::OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void
	{
		PaintEllipsized(Out, Bounds, Clip, {});
	}

	auto MEllipsisLabel::PaintEllipsized(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip,
		std::string_view Highlight) const -> void
	{
		FitText(std::floor(Bounds.Max.x - Bounds.Min.x - 2 * GetStyle().Insets().x));
		if (!Display) return;
		// Align the fitted run, keeping the full label available for hit testing.
		const float Spare = Bounds.Max.x - Bounds.Min.x - 2 * GetStyle().Insets().x - Display->Size.x;
		if (Alignment == EMonaAlign::Center) Bounds.Min.x += Spare * .5f;
		else if (Alignment == EMonaAlign::End) Bounds.Min.x += Spare;
		if (!Highlight.empty() && !bMiddleEllipsis)
		{
			const auto& Text = GetText();
			const auto Start = Bounds.Min + GetStyle().Insets();
			const float Limit = Display->Size.x - (Display == GetTextLayout() ? 0.f : MarkerWidth);
			const auto Tint = MonaCoreStyle::Resolve(GetStyleSet()).GetWidgetStyle<FMonaLabelStyle>("Alert").Text.Foreground;
			const auto Mark = FMonaBrush::Solid((Tint & 0x00ffffff) | 0x30000000);
			for (size_t Next = 0; Next < Text.size();)
			{
				const auto Offset = FMonaTreeSearch::Find(std::string_view(Text).substr(Next), Highlight);
				if (Offset == std::string_view::npos) break;
				const auto Found = Next + Offset;
				Next = Found + Highlight.size();
				for (const auto Span : GetTextLayout()->SelectionSpans(Found, Next))
				{
					const float Right = std::min(Span.Right, Limit);
					if (Span.Left < Right)
						Mark.Paint(Out, {{Start.x + Span.Left, Start.y}, {Start.x + Right, Start.y + Display->Size.y}}, Clip);
				}
			}
		}
		PaintText(Out, Bounds, Clip, Display);
	}

	auto MLabel::SetStyleName(FName Value) -> void
	{
		if (!CanChange() || Value.IsNone() || StyleName == Value) return;
		StyleName = Value;
		if (!LocalStyle) OnStyleChanged();
	}

	auto MLabel::SetStyle(FMonaLabelStyle Value) -> void
	{
		if (!CanChange() || !Value.IsValid() || (LocalStyle && *LocalStyle == Value)) return;
		LocalStyle = std::make_unique<FMonaLabelStyle>(std::move(Value));
		ApplyStyle(*LocalStyle);
	}

	auto MLabel::ClearStyle() -> void
	{
		if (!CanChange() || !LocalStyle) return;
		LocalStyle.reset();
		OnStyleChanged();
	}

	auto MLabel::InitializeStyle(std::optional<FMonaLabelStyle> Value) -> void
	{
		if (Value && Value->IsValid()) LocalStyle = std::make_unique<FMonaLabelStyle>(std::move(*Value));
		OnStyleChanged();
	}

	auto MLabel::OnStyleChanged() -> void
	{
		ApplyStyle(LocalStyle ? *LocalStyle : MonaCoreStyle::Resolve(GetStyleSet()).GetWidgetStyle<FMonaLabelStyle>(StyleName));
	}
}
