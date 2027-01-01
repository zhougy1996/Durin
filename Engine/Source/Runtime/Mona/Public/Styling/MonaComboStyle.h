#pragma once

#include "CoreMinimal.h"
#include "MonaAPI.h"
#include "Styling/MonaButtonStyle.h"

namespace Durin
{
	struct FMonaOptionStyle
	{
		static auto StyleTypeName() -> FName { return "Mona.Option"; }
		MONA_API auto GetResources() const -> std::vector<std::shared_ptr<const FMonaImageData>>;

		FMonaLabelStyle Label;
		FMonaFrameStyle Frame;
		FMonaBrush Highlight = FMonaBrush::Solid(0xff624834);
		FMonaBrush Selected = FMonaBrush::Solid(0xffdcb88a, {3, 0});
		MONA_API auto IsValid() const -> bool;
		auto operator==(const FMonaOptionStyle&) const -> bool = default;
	};

	struct FMonaComboStyle
	{
		static auto StyleTypeName() -> FName { return "Mona.Combo"; }
		MONA_API auto GetResources() const -> std::vector<std::shared_ptr<const FMonaImageData>>;

		FMonaButtonStyle Button;
		FMonaOptionStyle Option;
		FMonaIconStyle Arrow = FMonaIconStyle::Arrow();
		FMonaBrush PopupShadow;
		MONA_API auto IsValid() const -> bool;
		auto operator==(const FMonaComboStyle&) const -> bool = default;
	};
}
