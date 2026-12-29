#include "WorldPartition/WorldPartition.h"

#include "DObject/DObjectArray.h"
#include "DObject/DObjectGlobals.h"
#include "Engine/World.h"
#include "DObject/ObjectLifecycle.h"
#include "Hash/XxHash.h"
#include "WorldPartition/RuntimeHashSet/RuntimePartitionLHGrid.h"
#include "WorldPartition/RuntimeHashSet/WorldPartitionRuntimeHashSet.h"

namespace Durin
{
	auto DWorldPartitionRuntimeHash::CreateRuntimeCell(const std::string& Name, const std::string& PackageName,
		const FVector3& Min, const FVector3& Max, int32 Level) -> DWorldPartitionRuntimeCell*
	{
		auto* Host = GetOuter() ? Cast<DWorld>(GetOuter()->GetOuter()) : nullptr;
		FSoftObjectPath Asset;
		if (!Host || !FSoftObjectPath::TryCreate(PackageName + "." + Name, Asset)
			|| !Asset.IsTopLevelAsset() || Asset.ToString() == Host->GetObjectPath())
			throw std::runtime_error("Invalid generated cell path: " + PackageName);
		FName StreamingName("WP_" + Name);
		if (!GDObjectArray.IsObjectNameAvailable(Host, StreamingName))
			StreamingName = MakeUniqueObjectName(Host, DWorldPartitionLevelStreaming::StaticClass(), StreamingName);
		auto* Cell = NewObject<DWorldPartitionRuntimeCell>(this, FName(Name));
		const auto Identity = FXxHash128::HashBuffer(PackageName);
		Cell->CellId = FGuid(uint32(Identity.HashHigh >> 32), uint32(Identity.HashHigh),
			uint32(Identity.HashLow >> 32), uint32(Identity.HashLow));
		Cell->HierarchicalLevel = Level;
		Cell->BoundsMin = Min;
		Cell->BoundsMax = Max;
		Cell->LevelStreaming = NewObject<DWorldPartitionLevelStreaming>(Host, StreamingName);
		if (!Cell->LevelStreaming->SetWorldAsset(TSoftObjectPtr<DWorld>(Asset)))
			throw std::runtime_error("Cannot bind generated cell: " + PackageName);
		InvalidateSpatialIndex();
		RuntimeCells.emplace_back(Cell);
		return Cell;
	}

	auto DWorldPartitionLevelStreaming::OnContentReleased() -> void
	{
		RequestGarbageCollection();
	}

	auto DWorld::CreateWorldPartition() -> DWorldPartition*
	{
		if (!WorldPartition)
		{
			// Undo may retain the previous partition for redo.
			FName Name("WorldPartition");
			if (!GDObjectArray.IsObjectNameAvailable(this, Name))
				Name = MakeUniqueObjectName(this, DWorldPartition::StaticClass(), Name);
			auto* Partition = NewObject<DWorldPartition>(this, Name);
			auto* Hash = NewObject<DWorldPartitionRuntimeHashSet>(Partition, "RuntimeHash");
			Hash->MainLayer = NewObject<DRuntimePartitionLHGrid>(Hash, "MainLayer");
			Partition->RuntimeHash = Hash;
			WorldPartition = Partition;
		}
		return WorldPartition.Get();
	}

	auto DWorldPartition::GetRuntimePartition() const -> DRuntimePartition*
	{
		return RuntimeHash->GetMainPartition();
	}
}
