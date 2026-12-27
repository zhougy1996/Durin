#include "Widgets/MControls.h"

#include "Fonts/MonaFontServices.h"

namespace Durin
{
	auto MTextBlock::ShapeText(const std::string& Text, const FMonaTextStyle& Style, float Scale)
		-> std::shared_ptr<const FMonaTextLayout>
	{
		return Mona::FMonaFontServices::Shape(Text, Style, Scale);
	}

	auto MTextBlock::SetText(std::string Value) -> void
	{
		if (!CanChange() || Text == Value) return;
		Text = std::move(Value);
		Layout.reset();
		Invalidate(EMonaInvalidateWidgetReason::MeasureLeaf);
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
		if (!Text.empty() && (!Layout || Layout->Scale != Scale))
			Layout = Mona::FMonaFontServices::Shape(Text, Style.Text, Scale, ClusterStops());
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
		Out.push_back({.Bounds = {Start, Start + Run->Size}, .Clip = Clip, .Color = IsEffectivelyEnabled() ? Style.Text.Foreground : Style.Disabled,
			.Text = Run});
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
		const auto& Text = GetText();
		const auto& Style = GetStyle();
		const auto Scale = GetSurfaceScale();
		std::string Display;
		for (size_t Begin = 0; Begin < Text.size();)
		{
			const auto End = Text.find('\n', Begin);
			const auto Line = Text.substr(Begin, End - Begin);
			std::vector<Mona::FCaretStop> Stops;
			if (Width > 0) Mona::FMonaFontServices::Shape(Line, Style.Text, Scale, &Stops);
			size_t Start = 0;
			float Left = Stops.empty() ? 0 : Stops.front().X;
			for (size_t I = 1; I < Stops.size(); ++I)
			{
				const auto& Previous = Stops[I - 1];
				if (Stops[I].X - Left <= Width || Previous.Byte <= Start) continue;
				Display.append(Line, Start, Previous.Byte - Start);
				Display += '\n';
				Left = Previous.X;
				Start = Previous.Byte;
			}
			Display.append(Line, Start);
			if (End == std::string::npos) break;
			Display += '\n';
			Begin = End + 1;
		}
		Wrapped = Display.empty() ? nullptr : Mona::FMonaFontServices::Shape(Display, Style.Text, Scale);
		return Style.Insets() * 2.f + (Wrapped ? Wrapped->Size : FVector2f{});
	}

	auto MWrappedLabel::OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void
	{
		PaintText(Out, Bounds, Clip, Wrapped);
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
		// Keep combining sequences intact. Recheck ink bounds after shaping the new ending.
		for (auto It = Stops.rbegin(); It != Stops.rend(); ++It)
		{
			if (!It->Byte || It->X + Display->Size.x > Width) continue;
			auto Short = Mona::FMonaFontServices::Shape(GetText().substr(0, It->Byte) + "…", Style, Full->Scale);
			if (Short && Short->Size.x <= Width)
			{
				Display = std::move(Short);
				break;
			}
		}
	}

	auto MEllipsisLabel::OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void
	{
		FitText(std::floor(Bounds.Max.x - Bounds.Min.x - 2 * GetStyle().Insets().x));
		PaintText(Out, Bounds, Clip, Display);
	}
}
