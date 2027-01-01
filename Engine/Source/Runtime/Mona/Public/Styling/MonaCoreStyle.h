#pragma once

#include "CoreMinimal.h"
#include "MonaAPI.h"
#include "Styling/MonaNamedStyleSet.h"

namespace Durin::MonaCoreStyle
{
	// Shared by desktop and headless hosts. Pass this revision to derived set builders.
	MONA_API auto Get() -> FMonaNamedStyleSet::FRevision;
	inline auto Resolve(const FMonaNamedStyleSet* Set) -> const FMonaNamedStyleSet&
	{
		return Set ? *Set : *Get();
	}
}
