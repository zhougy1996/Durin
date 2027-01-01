#pragma once

#include "CoreMinimal.h"

namespace Durin
{
	struct FMonaWindowStyle
	{
		static auto StyleTypeName() -> FName { return "Mona.Window"; }

		// No background leaves the surface clear color to its host.
		std::optional<uint32> Background;
		auto IsValid() const -> bool { return true; }
	};
}
