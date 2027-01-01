#pragma once

#include "CoreMinimal.h"
#include "MonaAPI.h"
#include "Styling/MonaBrush.h"

namespace Durin
{
	struct FMonaIconStyle
	{
		static auto StyleTypeName() -> FName { return "Mona.Icon"; }
		MONA_API auto GetResources() const -> std::vector<std::shared_ptr<const FMonaImageData>>;

		FMonaBrush Normal, Alternate;
		uint32 DisabledTint = 0xff999999;
		MONA_API static auto Check() -> FMonaIconStyle;
		MONA_API static auto Arrow() -> FMonaIconStyle;
		MONA_API static auto TreeArrow() -> FMonaIconStyle;
		MONA_API auto IsValid() const -> bool;
		auto Extent() const -> FVector2f
		{
			return {std::max(Normal.Size.x, Alternate.Size.x), std::max(Normal.Size.y, Alternate.Size.y)};
		}
		auto operator==(const FMonaIconStyle&) const -> bool = default;
	};
}
