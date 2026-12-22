#pragma once

#include "CoreMinimal.h"
#include "WorldPartition/RuntimeHashSet/RuntimePartition.h"
#include "RuntimePartitionGrid.gen.h"

namespace Durin
{
	DCLASS()
	class DRuntimePartitionGrid : public DRuntimePartition
	{
		GENERATED_BODY()
	public:
		explicit DRuntimePartitionGrid(const FObjectInitializer& Initializer) : Super(Initializer) {}

		DPROPERTY(Edit, Category = "Grid", ClampMin = "0.001")
		double CellSize = 40.;
		// Project placement and queries onto XY without flattening content bounds.
		DPROPERTY(Edit, Category = "Grid")
		bool bIs2D = true;
		DPROPERTY(Edit, Category = "Grid")
		FVector3 GridOrigin{0.};

		auto GetGrid() const -> FWorldPartitionGrid override { return {GridOrigin, CellSize, bIs2D}; }
		auto GenerateStreaming(std::span<const FActorSet> ActorSets) const -> FGeneratedCells override;

	protected:
		virtual auto GetLevelForBox(const FBox& Bounds, const FVector3& Center) const -> int32 { return 0; }
	};
}
