#pragma once

#include "CoreMinimal.h"
#include "MonaCoreAPI.h"
#include "Styling/MonaNamedStyleSet.h"

namespace Durin
{
	// Publishers retain their revision. Stale teardown cannot remove a successor.
	namespace MonaStyleRegistry
	{
		using FRevision = FMonaNamedStyleSet::FRevision;

		MONACORE_API auto Register(FRevision Revision) -> bool;
		MONACORE_API auto Find(FName Name) -> FRevision;
		MONACORE_API auto Replace(const FRevision& Expected, FRevision Next) -> bool;
		MONACORE_API auto Unregister(const FRevision& Expected) -> bool;
	}
}
