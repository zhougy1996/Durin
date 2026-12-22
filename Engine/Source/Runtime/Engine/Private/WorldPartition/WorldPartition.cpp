#include "WorldPartition/WorldPartition.h"

#include "Actors/PlayerController.h"
#include "DObject/DObjectArray.h"
#include "DObject/DObjectGlobals.h"
#include "Engine/World.h"
#include "WorldPartition/RuntimeHashSet/RuntimePartitionLHGrid.h"
#include "WorldPartition/RuntimeHashSet/WorldPartitionRuntimeHashSet.h"
#include "WorldPartition/WorldPartitionStreamingPolicy.h"
#include "WorldPartition/WorldPartitionSubsystem.h"

namespace Durin
{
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

	auto DWorldPartition::UpdateStreamingState(DWorld& Host) -> void
	{
		if (!StreamingPolicy)
			StreamingPolicy = NewObject<DWorldPartitionStreamingPolicy>(this, "StreamingPolicy", EObjectFlags::Transient);

		std::vector<FWorldPartitionStreamingSource> Sources;
		if (const auto* Subsystem = Host.GetSubsystem<DWorldPartitionSubsystem>()) Subsystem->GetStreamingSources(Sources);
		else if (const auto* Controller = Host.GetLocalPlayerController()) Controller->GetStreamingSources(Sources);
		StreamingPolicy->UpdateStreamingState(Host, *this, *RuntimeHash, Sources);
	}
}
