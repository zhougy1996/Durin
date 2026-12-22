#pragma once

#include "CoreMinimal.h"
#include "DObject/DObjectFwd.h"
#include "DObject/ObjectPtr.h"
#include "WorldPartition/RuntimeHashSet/RuntimePartition.h"

namespace Durin
{
	class DLevel;
	class DWorldPartition;
	class ITargetPlatform;

	namespace WorldPartition
	{
		auto GenerateStreaming(const DWorldPartition& Partition, const DLevel& Level, const ITargetPlatform* CookTarget,
			bool RetainEditorOnly, std::vector<TObjectPtr<AActor>>& PersistentActors) -> DRuntimePartition::FGeneratedCells;
	}
}
