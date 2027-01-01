#pragma once

#include "CoreMinimal.h"
#include "MonaAPI.h"
#include "Styling/MonaFrameStyle.h"

namespace Durin
{
	struct FMonaDockStyle
	{
		static auto StyleTypeName() -> FName { return "Mona.Dock"; }
		MONA_API auto GetResources() const -> std::vector<std::shared_ptr<const FMonaImageData>>;

		MONA_API static auto DefaultClose() -> FMonaBrush;
		FMonaFrameStyle Tab;
		FMonaFrameStyle Foreground{.Background = FMonaBrush::Solid(0xff504537)};
		FMonaBrush Body, Well, Close = DefaultClose();
		FMonaBrush Active = FMonaBrush::Solid(0xffedc36a, {0, 2});
		FMonaBrush Insertion = FMonaBrush::Solid(0xffedc36a, {3, 0});
		FMonaBrush Preview = FMonaBrush::Solid(0x884faaff);
		FMonaBrush Invalid = FMonaBrush::Rounded(0, 2, 2, 0xff7777ff);
		auto Brushes() const -> std::array<const FMonaBrush*, 7>
		{
			return {&Body, &Well, &Close, &Active, &Insertion, &Preview, &Invalid};
		}
		MONA_API auto IsValid() const -> bool;
		auto operator==(const FMonaDockStyle&) const -> bool = default;
	};
}
