#include "Widgets/MControls.h"

#include "Fonts/MonaFontServices.h"

namespace Durin
{
	auto MTextBlock::SetText(std::string Value) -> void
	{
		if (!CanChange() || Text == Value) return;
		Text = std::move(Value);
		Layout.reset();
		Invalidate(EMonaDirty::MeasureLeaf);
	}

	auto MTextBlock::ApplyLabel(const FMonaLabelStyle& Value) -> void
	{
		if (!CanChange() || Style == Value || !Value.IsValid()) return;
		const bool bFont = !Style.Text.SameMetrics(Value.Text);
		const bool bLayout = bFont || Style.Insets() != Value.Insets();
		if (bFont) Layout.reset();
		Style = Value;
		Invalidate(bLayout ? EMonaDirty::Layout : EMonaDirty::Paint);
	}

	auto MTextBlock::ComputeDesiredSize() const -> FVector2f
	{
		const float Scale = GetSurfaceScale();
		if (!Text.empty() && (!Layout || Layout->Scale != Scale))
			Layout = Mona::FMonaFontServices::Shape(Text, Style.Text, Scale);
		return Style.Insets() * 2.f + (Layout ? Layout->Size : FVector2f{});
	}

	auto MTextBlock::OnPaint(FMonaPaintList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void
	{
		PaintText(Out, Bounds, Clip, Layout);
	}

	auto MTextBlock::PaintText(FMonaPaintList& Out, FMonaRect Bounds, FMonaRect Clip,
		const std::shared_ptr<const FMonaTextLayout>& Run) const -> void
	{
		if (!Run || !Run->Mask) return;
		const FVector2f Start = Bounds.Min + Style.Insets();
		Out.push_back({.Bounds = {Start, Start + Run->Size}, .Clip = Clip, .Color = IsEffectivelyEnabled() ? Style.Text.Foreground : Style.Disabled,
			.Text = Run});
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
		std::vector<Mona::FCaretStop> Stops;
		Mona::FMonaFontServices::Shape(GetText(), Style, Full->Scale, &Stops);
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

	auto MEllipsisLabel::OnPaint(FMonaPaintList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void
	{
		FitText(std::floor(Bounds.Max.x - Bounds.Min.x - 2 * GetStyle().Insets().x));
		PaintText(Out, Bounds, Clip, Display);
	}
}
