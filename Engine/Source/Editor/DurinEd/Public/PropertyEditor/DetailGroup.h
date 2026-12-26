#pragma once

#include "CoreMinimal.h"

namespace Durin
{
	// A path segment in a Details layout. Captions need not be unique.
	struct FDetailGroup
	{
		std::string Id;
		std::string Label;
		bool bInitiallyCollapsed = false;
		bool bInlineComponents = false;
	};
}
