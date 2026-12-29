#include "Widgets/MControls.h"
#include "Rendering/MonaDrawContext.h"

#include "Fonts/MonaFontServices.h"
#include "Widgets/MonaTreeSearch.h"

namespace Durin
{
	auto MTextBlock::ShapeText(const std::string& Text, const FMonaTextStyle& Style, float Scale)
		-> std::shared_ptr<const FMonaTextLayout>
	{
		return Mona::FMonaFontServices::Shape(Text, Style, Scale);
	}

	auto MTextBlock::GetAttributeDescriptor() const -> const FMonaAttributeDescriptor&
	{
		using F = FMonaAttributeDescriptor;
		static const F Descriptor(MLeafWidget::GetAttributeDescriptor(), {
			F::Member<&MTextBlock::Text>({.Name = "Text", .Reason = EMonaInvalidateWidgetReason::MeasureLeaf,
				.OnChanged = [](MWidget& Owner) {
					auto& Block = static_cast<MTextBlock&>(Owner);
					Block.Layout.reset();
					Block.OnTextUpdated();
				}})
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
		const float Scale = GetSurfaceScale();
		if (!GetText().empty() && (!Layout || Layout->Scale != Scale))
			Layout = Mona::FMonaFontServices::Shape(GetText(), Style.Text, Scale, ClusterStops());
		return Style.Insets() * 2.f + (Layout ? Layout->Size : FVector2f{});
	}

	auto MTextBlock::OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void
	{
		PaintText(Out, Bounds, Clip, Layout);
	}

	auto MTextBlock::PaintText(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip,
		const std::shared_ptr<const FMonaTextLayout>& Run) const -> void
	{
		if (!Run || !Run->Mask) return;
		const FVector2f Start = Bounds.Min + Style.Insets();
		FMonaDrawContext(Out, Clip).MakeText(0, Start, Run, IsEffectivelyEnabled() ? Style.Text.Foreground : Style.Disabled);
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
		Wrapped.Reflow(GetText(), Style.Text, GetSurfaceScale(), Width);
		return Style.Insets() * 2.f + Wrapped.Size;
	}

	auto MWrappedLabel::OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void
	{
		for (const auto& Line : Wrapped.Lines)
		{
			auto Row = Bounds;
			Row.Min.y += Line.Top;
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
		Display = Mona::FMonaFontServices::Shape("…", Style, Full->Scale);
		if (!Display || Display->Size.x > Width)
		{
			Display.reset();
			return;
		}
		if (Stops.size() < 2 || Stops.back().Byte != GetText().size()) return;

		const float Budget = Width - Display->Size.x;
		size_t Head = 0, Tail = Stops.size() - 1;
		if (bMiddleEllipsis)
		{
			const auto& Text = GetText();
			const auto Split = TailSeparator ? Text.rfind(TailSeparator) : std::string::npos;
			const bool Segment = Split != std::string::npos && Split + 1 < Text.size();
			// For unsegmented text reserve about a fifth for the prefix, but
			// never at the expense of the last cluster.
			const float Last = Stops.back().Advance - Stops[Tail - 1].Advance;
			const float Limit = Segment ? Budget : std::min(Budget, std::max(Last, Budget * .8f));
			while (Tail > 1 && (!Segment || Stops[Tail].Byte > Split + 1)
				&& Stops.back().Advance - Stops[Tail - 1].Advance <= Limit)
				--Tail;
		}
		const float Remaining = Budget - (Stops.back().Advance - Stops[Tail].Advance);
		while (Head + 1 < Tail && Stops[Head + 1].Advance <= Remaining) ++Head;

		// Joining the runs changes kerning and ink bounds. Trim the prefix first.
		while (Head || Tail + 1 < Stops.size())
		{
			auto Text = GetText().substr(0, Stops[Head].Byte);
			Text += "…";
			Text.append(GetText(), Stops[Tail].Byte);
			auto Short = Mona::FMonaFontServices::Shape(Text, Style, Full->Scale);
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
		if (!Highlight.empty() && !bMiddleEllipsis && Stops.size() > 1)
		{
			const auto& Text = GetText();
			const auto Start = Bounds.Min + GetStyle().Insets();
			float Limit = Display->Size.x;
			if (Display != GetTextLayout())
			{
				const auto Dots = Mona::FMonaFontServices::Shape("…", GetStyle().Text, Display->Scale);
				if (Dots) Limit -= Dots->Size.x;
			}
			const auto Tint = FMonaStyleSet::Resolve(GetStyleSet()).Alert.Text.Foreground;
			const auto Mark = FMonaBrush::Solid((Tint & 0x00ffffff) | 0x30000000);
			for (size_t Next = 0; Next < Text.size();)
			{
				const auto Offset = FMonaTreeSearch::Find(std::string_view(Text).substr(Next), Highlight);
				if (Offset == std::string_view::npos) break;
				const auto Found = Next + Offset;
				Next = Found + Highlight.size();
				for (const auto Span : Mona::SelectionSpans(Stops, Found, Next))
				{
					const float Right = std::min(Span.Right, Limit);
					if (Span.Left < Right)
						Mark.Paint(Out, {{Start.x + Span.Left, Start.y}, {Start.x + Right, Start.y + Display->Size.y}}, Clip);
				}
			}
		}
		PaintText(Out, Bounds, Clip, Display);
	}
}
