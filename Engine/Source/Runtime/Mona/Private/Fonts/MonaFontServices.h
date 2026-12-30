#pragma once

#include "CoreMinimal.h"
#include "Fonts/MonaTextMetrics.h"
#include "Rendering/MonaDrawElements.h"

namespace Durin::Mona
{
	auto WarmUpFonts() -> void;
	auto ResolveTextCoverage(const FShapedGlyphSequencePtr& Sequence, float Scale, FVector2f Offset,
		FVector2f Pixels, FVector2f Extent) -> std::shared_ptr<const FMonaTextLayout>;
}
