#pragma once

#include "CoreMinimal.h"
#include "WorldPartition/RuntimeHashSet/RuntimePartitionGrid.h"
#include "RuntimePartitionLHGrid.gen.h"

namespace Durin
{
	DCLASS()
	class DRuntimePartitionLHGrid : public DRuntimePartitionGrid
	{
		GENERATED_BODY()
	public:
		explicit DRuntimePartitionLHGrid(const FObjectInitializer& Initializer) : Super(Initializer) {}

	private:
		auto GetLevelForBox(const FBox& Bounds, const FVector3& Center) const -> int32 override;
	};
}
