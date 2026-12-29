#pragma once

#include "CoreMinimal.h"
#include "DObject/Object.h"
#include "DObject/ObjectPtr.h"
#include "WorldPartition/WorldPartitionStreamingSource.h"
#include "WorldPartitionRuntimeHash.gen.h"

namespace Durin
{
	class DRuntimePartition;
	class DWorldPartitionRuntimeCell;

	DCLASS(Abstract)
	class DWorldPartitionRuntimeHash : public DObject
	{
		GENERATED_BODY()
	public:
		explicit DWorldPartitionRuntimeHash(const FObjectInitializer& Initializer) : Super(Initializer) {}
		using FCells = std::vector<TObjectPtr<DWorldPartitionRuntimeCell>>;
		auto GetRuntimeCells() const -> const FCells& { return RuntimeCells; }
		ENGINE_API auto CreateRuntimeCell(const std::string& Name, const std::string& PackageName,
			const FVector3& Min, const FVector3& Max, int32 Level = 0) -> DWorldPartitionRuntimeCell*;
		using FVisitCell = std::function<void(DWorldPartitionRuntimeCell&, EStreamingSourceTargetState, double)>;

		virtual auto GetMainPartition() const -> DRuntimePartition* = 0;
		// Report each hit once per source.
		virtual auto ForEachStreamingCellsSources(std::span<const FWorldPartitionStreamingSource> Sources,
			const FVisitCell& Visit) -> void = 0;

	private:
		friend class FWorldPartitionCook;
		virtual auto InvalidateSpatialIndex() -> void = 0;
		DPROPERTY()
		std::vector<TObjectPtr<DWorldPartitionRuntimeCell>> RuntimeCells;
	};
}
