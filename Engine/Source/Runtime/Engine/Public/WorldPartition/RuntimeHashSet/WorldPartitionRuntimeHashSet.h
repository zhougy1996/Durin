#pragma once

#include "CoreMinimal.h"
#include "DObject/ObjectPtr.h"
#include "WorldPartition/RuntimeHashSet/RuntimePartition.h"
#include "WorldPartition/WorldPartitionRuntimeHash.h"
#include "WorldPartitionRuntimeHashSet.gen.h"

namespace Durin
{
	DCLASS()
	class DWorldPartitionRuntimeHashSet : public DWorldPartitionRuntimeHash
	{
		GENERATED_BODY()
	public:
		explicit DWorldPartitionRuntimeHashSet(const FObjectInitializer& Initializer);
		~DWorldPartitionRuntimeHashSet() override;
		auto GetMainPartition() const -> DRuntimePartition* override { return MainLayer.Get(); }
		auto ForEachStreamingCellsSources(std::span<const FWorldPartitionStreamingSource> Sources,
			const FVisitCell& Visit) -> void override;

	private:
		friend class DWorld;
		DPROPERTY()
		TObjectPtr<DRuntimePartition> MainLayer;

		auto InvalidateSpatialIndex() -> void override;
		struct FSpatialIndex;
		std::unique_ptr<FSpatialIndex> SpatialIndex;
	};
}
