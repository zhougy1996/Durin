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
		const bool bLayout = bFont || Style.Padding != Value.Padding;
		if (bFont) Layout.reset();
		Style = Value;
		Invalidate(bLayout ? EMonaDirty::Layout : EMonaDirty::Paint);
	}

	auto MTextBlock::ComputeDesiredSize() const -> FVector2f
	{
		const float Scale = GetSurfaceScale();
		if (!Text.empty() && (!Layout || Layout->Scale != Scale))
			Layout = Mona::FMonaFontServices::Shape(Text, Style.Text, Scale);
		const float Margin = Style.Padding * 2;
		return FVector2f{Margin, Margin} + (Layout ? Layout->Size : FVector2f{});
	}

	auto MTextBlock::OnPaint(FMonaPaintList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void
	{
		if (!Layout || !Layout->Mask) return;
		const FVector2f Start = Bounds.Min + FVector2f{Style.Padding, Style.Padding};
		Out.push_back({.Bounds = {Start, Start + Layout->Size}, .Clip = Clip, .Color = IsEffectivelyEnabled() ? Style.Text.Foreground : Style.Disabled,
			.Text = Layout});
	}
}
