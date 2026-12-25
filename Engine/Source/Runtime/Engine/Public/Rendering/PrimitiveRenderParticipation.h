#pragma once

#include "CoreMinimal.h"

namespace Durin
{
	enum class EMeshCollectionPurpose : uint8
	{
		Receiver,
		Shadow,
	};

	// Per-view participation only. Proxies may provide disjoint static and dynamic geometry.
	struct FPrimitiveViewRelevance
	{
		bool bDrawRelevance : 1 = false;
		bool bStaticRelevance : 1 = false;
		bool bDynamicRelevance : 1 = false;
		bool bRenderInMainPass : 1 = false;
		bool bShadowRelevance : 1 = false;
	};

	// Copied primitive intent shared by scene publication and PSO collection.
	struct FPrimitiveRenderParticipation
	{
		bool bCastShadow = true;
		bool bRenderInMainPass = true;
		auto IsRelevant(EMeshCollectionPurpose Purpose) const -> bool
		{ return Purpose == EMeshCollectionPurpose::Shadow ? bCastShadow : bRenderInMainPass; }
		auto operator==(const FPrimitiveRenderParticipation&) const -> bool = default;
	};
}
