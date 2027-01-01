#include "CoreMinimal.h"
#include "Styling/MonaBrush.h"
#include "Styling/MonaButtonStyle.h"
#include "Styling/MonaComboStyle.h"
#include "Styling/MonaDockStyle.h"
#include "Styling/MonaEditableStyle.h"
#include "Styling/MonaFrameStyle.h"
#include "Styling/MonaIconStyle.h"
#include "Styling/MonaSplitterStyle.h"
#include "Styling/MonaTableStyle.h"
#include "Styling/MonaTextStyle.h"

namespace Durin
{
	// White, straight-alpha masks. Keep RGB white in transparent texels for linear filtering.
	static auto Icon(std::array<uint16, 16> Rows) -> FMonaBrush
	{
		std::array<uint8, 16 * 16 * 4> Pixels;
		Pixels.fill(255);
		for (int Y = 0; Y < 16; ++Y)
			for (int X = 0; X < 16; ++X)
				if (!(Rows[Y] & (0x8000 >> X))) Pixels[(Y * 16 + X) * 4 + 3] = 0;
		return {EMonaBrushDraw::Image, 0xfff6f3ed, FMonaImageData::Create(16, 16, Pixels), {16, 16}};
	}

	auto FMonaIconStyle::Check() -> FMonaIconStyle
	{
		static const FMonaIconStyle Style{
			Icon({0xffff, 0xffff, 0xc003, 0xc003, 0xc003, 0xc003, 0xc003, 0xc003,
				0xc003, 0xc003, 0xc003, 0xc003, 0xc003, 0xc003, 0xffff, 0xffff}),
			Icon({0xffff, 0xffff, 0xc003, 0xc003, 0xc01b, 0xc03b, 0xc073, 0xcce3,
				0xdfc3, 0xcf83, 0xc703, 0xc203, 0xc003, 0xc003, 0xffff, 0xffff})};
		return Style;
	}

	auto FMonaIconStyle::Arrow() -> FMonaIconStyle
	{
		static const FMonaIconStyle Style{
			Icon({0, 0, 0, 0, 0, 0x1ff8, 0x1ff8, 0x07e0, 0x07e0, 0x0180, 0x0180}),
			Icon({0, 0, 0, 0, 0, 0x0180, 0x0180, 0x07e0, 0x07e0, 0x1ff8, 0x1ff8})};
		return Style;
	}

	auto FMonaIconStyle::TreeArrow() -> FMonaIconStyle
	{
		static const FMonaIconStyle Style{
			Icon({0, 0, 0x0600, 0x0700, 0x0780, 0x07c0, 0x07e0, 0x07f0,
				0x07f0, 0x07e0, 0x07c0, 0x0780, 0x0700, 0x0600}),
			Arrow().Normal};
		return Style;
	}

	auto FMonaIconStyle::IsValid() const -> bool
	{
		return Normal.IsValid() && Alternate.IsValid();
	}

	auto FMonaCheckBoxStyle::IsValid() const -> bool
	{
		return Button.IsValid() && Indicator.IsValid() && Undetermined.IsValid();
	}

	auto FMonaComboStyle::IsValid() const -> bool
	{
		return Button.IsValid() && Option.IsValid() && Arrow.IsValid() && PopupShadow.IsValid();
	}

	auto FMonaOptionStyle::IsValid() const -> bool
	{
		return Label.IsValid() && Frame.IsValid() && Highlight.IsValid() && Selected.IsValid();
	}

	auto FMonaEditableStyle::IsValid() const -> bool
	{
		return Label.IsValid() && Frame.IsValid()
			&& std::ranges::all_of(Brushes(), [](const auto* Brush) { return Brush->IsValid(); });
	}

	auto FMonaDockStyle::DefaultClose() -> FMonaBrush
	{
		static const auto Cross = Icon({0, 0, 0, 0x1008, 0x0810, 0x0420, 0x0240, 0x0180,
			0x0180, 0x0240, 0x0420, 0x0810, 0x1008});
		return Cross;
	}

	auto FMonaDockStyle::IsValid() const -> bool
	{
		return Tab.IsValid() && Foreground.IsValid() && Active.Size.y > 0 && Insertion.Size.x > 0
			&& std::ranges::all_of(Brushes(), [](const auto* Brush) { return Brush->IsValid(); });
	}

	auto FMonaFrameStyle::IsValid() const -> bool
	{
		return std::ranges::all_of(Brushes(), [](const auto* Brush) { return Brush->IsValid(); });
	}

	auto FMonaTableScrollBarStyle::IsValid() const -> bool
	{
		return std::isfinite(Thickness) && Thickness > 0 && std::isfinite(MinimumThumb) && MinimumThumb > 0
			&& std::ranges::all_of(Brushes(), [](const auto* Brush) { return Brush->IsValid(); });
	}

	auto FMonaTableRowStyle::IsValid() const -> bool
	{
		return std::isfinite(BackgroundInset.x) && BackgroundInset.x >= 0
			&& std::isfinite(BackgroundInset.y) && BackgroundInset.y >= 0
			&& std::ranges::all_of(Brushes(), [](const auto* Brush) { return Brush->IsValid(); });
	}

	auto FMonaSplitterStyle::IsValid() const -> bool
	{
		return std::isfinite(Thickness) && Thickness >= 0 && std::isfinite(HitWidth) && HitWidth > 0 && HitWidth >= Thickness
			&& std::ranges::all_of(Brushes(), [](const auto* Brush) { return Brush->IsValid(); });
	}

	auto FMonaNumericStyle::IsValid() const -> bool
	{
		return Field.IsValid() && Range.IsValid();
	}

	namespace
	{
		using FImages = std::vector<std::shared_ptr<const FMonaImageData>>;

		void AddImage(FImages& Images, const std::shared_ptr<const FMonaImageData>& Image)
		{
			if (Image && !std::ranges::contains(Images, Image)) Images.push_back(Image);
		}

		void Append(FImages& Images, const FMonaBrush& Brush)
		{
			AddImage(Images, Brush.Image);
			if (Brush.IconSource)
				for (const auto& Image : Brush.IconSource->Levels) AddImage(Images, Image);
		}

		void Append(FImages& Images, std::span<const FMonaBrush* const> Brushes)
		{
			for (const auto* Brush : Brushes) Append(Images, *Brush);
		}

		template<typename T> requires requires(const T& Style) { Style.GetResources(); }
		void Append(FImages& Images, const T& Style)
		{
			for (const auto& Image : Style.GetResources()) AddImage(Images, Image);
		}

		template<typename... T>
		auto Collect(const T&... Parts) -> FImages
		{
			FImages Images;
			(Append(Images, Parts), ...);
			return Images;
		}
	}

	auto FMonaBrush::GetResources() const -> FImages
	{
		return Collect(*this);
	}

	auto FMonaFrameStyle::GetResources() const -> FImages
	{
		return Collect(Brushes());
	}

	auto FMonaIconStyle::GetResources() const -> FImages
	{
		return Collect(Normal, Alternate);
	}

	auto FMonaButtonStyle::GetResources() const -> FImages
	{
		return Collect(Frame);
	}

	auto FMonaCheckBoxStyle::GetResources() const -> FImages
	{
		return Collect(Button, Indicator, Undetermined);
	}

	auto FMonaOptionStyle::GetResources() const -> FImages
	{
		return Collect(Frame, Highlight, Selected);
	}

	auto FMonaComboStyle::GetResources() const -> FImages
	{
		return Collect(Button, Option, Arrow, PopupShadow);
	}

	auto FMonaEditableStyle::GetResources() const -> FImages
	{
		return Collect(Frame, Brushes());
	}

	auto FMonaNumericStyle::GetResources() const -> FImages
	{
		return Collect(Field, Range);
	}

	auto FMonaSplitterStyle::GetResources() const -> FImages
	{
		return Collect(Brushes());
	}

	auto FMonaTableRowStyle::GetResources() const -> FImages
	{
		return Collect(Brushes());
	}

	auto FMonaTableScrollBarStyle::GetResources() const -> FImages
	{
		return Collect(Brushes());
	}

	auto FMonaDockStyle::GetResources() const -> FImages
	{
		return Collect(Tab, Foreground, Brushes());
	}
}
