#include "Widgets/MControls.h"

#include "Fonts/MonaFontServices.h"

namespace Durin
{
	MLabel::MLabel(std::string InText, FMonaStyle InStyle) : Text(std::move(InText))
	{
		SetStyle(std::move(InStyle));
	}

	auto MLabel::SetText(std::string Value) -> void
	{
		if (!CanChange() || Text == Value) return;
		Text = std::move(Value);
		Mask.reset();
		Invalidate(EMonaDirty::Layout);
	}

	auto MLabel::SetStyle(FMonaStyle Value) -> void
	{
		if (!CanChange() || Style == Value || !std::isfinite(Value.FontSize) || Value.FontSize <= 0
			|| !std::isfinite(Value.Padding) || Value.Padding < 0) return;
		const bool bFont = Style.Family != Value.Family || Style.FontSize != Value.FontSize;
		const bool bLayout = bFont || Style.Padding != Value.Padding;
		if (bFont) Mask.reset();
		Style = std::move(Value);
		Invalidate(bLayout ? EMonaDirty::Layout : EMonaDirty::Paint);
	}

	auto MLabel::ComputeDesiredSize() const -> FVector2f
	{
		if (!Mask && !Text.empty()) Mask = Mona::FMonaFontServices::Shape(Text, Style);
		const float Margin = Style.Padding * 2;
		return {Margin + (Mask ? Mask->Width : 0), Margin + (Mask ? Mask->Height : 0)};
	}

	auto MLabel::OnPaint(FMonaPaintList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void
	{
		if (!Mask) return;
		const FVector2f Start = Bounds.Min + FVector2f{Style.Padding, Style.Padding};
		const FVector2f Size{static_cast<float>(Mask->Width), static_cast<float>(Mask->Height)};
		Out.push_back({.Bounds = {Start, Start + Size}, .Clip = Clip, .Color = Style.Foreground, .Text = Mask});
	}
}
