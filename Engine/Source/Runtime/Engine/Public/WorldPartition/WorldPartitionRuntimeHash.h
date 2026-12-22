#pragma once

#include "CoreMinimal.h"
#include "DObject/Object.h"
#include "DObject/ObjectPtr.h"
#include "WorldPartition/WorldPartitionStreamingSource.h"
#include "WorldPartitionRuntimeHash.gen.h"

namespace Durin
{
	class DRuntimePartition;
	class DLevelStreaming;

	DCLASS(Abstract)
	class DWorldPartitionRuntimeHash : public DObject
	{
		GENERATED_BODY()
	public:
		explicit DWorldPartitionRuntimeHash(const FObjectInitializer& Initializer) : Super(Initializer) {}
		using FEntries = std::span<const TObjectPtr<DLevelStreaming>>;
		using FVisitCell = std::function<void(size_t, EStreamingSourceTargetState, double)>;

		virtual auto GetMainPartition() const -> DRuntimePartition* = 0;
		// Report each hit once per source. Return the number of exact bounds checks.
		virtual auto ForEachStreamingCellsSources(FEntries Entries, std::span<const FWorldPartitionStreamingSource> Sources,
			const FVisitCell& Visit) -> size_t = 0;
	};
}
