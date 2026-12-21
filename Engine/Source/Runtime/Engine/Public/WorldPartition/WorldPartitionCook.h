#pragma once

#include "CoreMinimal.h"
#include "WorldPartition/WorldPartition.h"
#include "Asset/Cook.h"

namespace Durin
{
	class FWorldPartitionCook
	{
	public:
#if DURIN_WITH_EDITOR
		ENGINE_API static auto DuplicatePlayWorld(DWorld& Source, DPackage& Package,
			std::unordered_map<DObject*, DObject*>& Copies) -> DWorld*;
#endif
		using FTryReuse = std::function<bool(const FPackagePath&, FXxHash128)>;
		ENGINE_API static auto Capture(DWorld& World, FCookContext& Context, const FTryReuse& TryReuse) -> FCookPlanResult;
	};
}
