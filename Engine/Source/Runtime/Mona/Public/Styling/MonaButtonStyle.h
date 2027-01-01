#pragma once

#include "CoreMinimal.h"
#include "MonaAPI.h"
#include "Styling/MonaFrameStyle.h"
#include "Styling/MonaTextStyle.h"
#include "Styling/MonaIconStyle.h"
#include "Widgets/MWidget.h"

namespace Durin
{
	struct FMonaButtonStyle
	{
		static auto StyleTypeName() -> FName { return "Mona.Button"; }
		MONA_API auto GetResources() const -> std::vector<std::shared_ptr<const FMonaImageData>>;

		FMonaLabelStyle Label;
		FMonaFrameStyle Frame;
		EMonaAlign CaptionAlignment = EMonaAlign::Fill;
		auto IsValid() const -> bool { return Label.IsValid() && Frame.IsValid(); }
		auto operator==(const FMonaButtonStyle&) const -> bool = default;
	};

	struct FMonaCheckBoxStyle
	{
		static auto StyleTypeName() -> FName { return "Mona.CheckBox"; }
		MONA_API auto GetResources() const -> std::vector<std::shared_ptr<const FMonaImageData>>;

		FMonaButtonStyle Button;
		FMonaIconStyle Indicator = FMonaIconStyle::Check();
		FMonaBrush Undetermined = FMonaBrush::Solid(0xfff6f3ed, {10, 3});
		MONA_API auto IsValid() const -> bool;
		auto operator==(const FMonaCheckBoxStyle&) const -> bool = default;
	};
}
