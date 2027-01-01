#pragma once

#include "CoreMinimal.h"
#include "MonaAPI.h"
#include "Styling/MonaBrush.h"

namespace Durin
{
	struct FMonaSplitterStyle
	{
		static auto StyleTypeName() -> FName { return "Mona.Splitter"; }
		MONA_API auto GetResources() const -> std::vector<std::shared_ptr<const FMonaImageData>>;

		float Thickness = 5;
		float HitWidth = 9;
		FMonaBrush Normal = FMonaBrush::Solid(0xff392d24);
		FMonaBrush Hovered = FMonaBrush::Solid(0xff544330);
		FMonaBrush Active = FMonaBrush::Solid(0xffedc36a);
		auto Brushes() const -> std::array<const FMonaBrush*, 3> { return {&Normal, &Hovered, &Active}; }
		MONA_API auto IsValid() const -> bool;
		auto operator==(const FMonaSplitterStyle&) const -> bool = default;
	};
}
