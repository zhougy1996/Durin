#include "Widgets/MControls.h"

#include "Fonts/MonaFontServices.h"

namespace Durin
{
	MLabel::MLabel(std::string InText, FMonaStyle InStyle) : Text{std::move(InText)}
	{
		SetStyle(std::move(InStyle));
	}

	auto MLabel::SetText(std::string Value) -> void
	{
		if (!CanChange() || Text == Value) return;
		Text = std::move(Value);
		Layout.reset();
		Invalidate(EMonaDirty::MeasureLeaf);
	}

	auto MLabel::SetStyle(FMonaStyle Value) -> void
	{
		if (!CanChange() || Style == Value || !std::isfinite(Value.Text.FontSize) || Value.Text.FontSize <= 0
			|| !std::isfinite(Value.Padding) || Value.Padding < 0) return;
		const bool bFont = Style.Text.Family != Value.Text.Family || Style.Text.FontSize != Value.Text.FontSize
			|| Style.Text.bUseGlyphAtlas != Value.Text.bUseGlyphAtlas;
		const bool bLayout = bFont || Style.Padding != Value.Padding;
		if (bFont) Layout.reset();
		Style = std::move(Value);
		Invalidate(bLayout ? EMonaDirty::Layout : EMonaDirty::Paint);
	}

	auto MLabel::ComputeDesiredSize() const -> FVector2f
	{
		const float Scale = GetSurfaceScale();
		if (!Text.empty() && (!Layout || Layout->Scale != Scale))
			Layout = Mona::FMonaFontServices::Shape(Text, Style.Text, Scale);
		const float Margin = Style.Padding * 2;
		return FVector2f{Margin, Margin} + (Layout ? Layout->Size : FVector2f{});
	}

	auto MLabel::OnPaint(FMonaPaintList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void
	{
		if (!Layout || !Layout->Mask) return;
		const FVector2f Start = Bounds.Min + FVector2f{Style.Padding, Style.Padding};
		Out.push_back({.Bounds = {Start, Start + Layout->Size}, .Clip = Clip, .Color = Style.Text.Foreground,
			.Text = Layout});
	}
}
