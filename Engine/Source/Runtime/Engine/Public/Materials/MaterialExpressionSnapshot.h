#pragma once

#include "CoreMinimal.h"
#include "Misc/Build.h"

#if DURIN_WITH_EDITORONLY_DATA
#include "EngineAPI.h"

namespace Durin
{
	class DMaterialExpression;
	class FPropertyValueSnapshotPayload;

	// Appends reflected values in property and array order, excluding editor layout.
	// Returns false if any value could not be captured.
	[[nodiscard]] ENGINE_API auto CaptureMaterialExpressionProperties(const DMaterialExpression& Expression,
		std::vector<FPropertyValueSnapshotPayload>& OutProperties) -> bool;
}
#endif
