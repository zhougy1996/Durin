#pragma once

#include "CoreMinimal.h"
#include "Engine/LevelStreaming.h"
#include "Engine/Actor.h"
#include "WorldPartition.gen.h"

namespace Durin
{
	class AActor;
	class DWorld;
	class DRuntimePartition;
	class DWorldPartitionRuntimeHash;
	class DWorldPartitionStreamingPolicy;
	struct FSceneViewInitOptions;

	DCLASS()
	class DWorldPartition : public DObject
	{
		GENERATED_BODY()
	public:
		explicit DWorldPartition(const FObjectInitializer& Initializer) : Super(Initializer) {}
		auto GetRuntimeHash() const -> DWorldPartitionRuntimeHash* { return RuntimeHash.Get(); }
		ENGINE_API auto GetRuntimePartition() const -> DRuntimePartition*;

		// Maximum simultaneous cell loads, shared by preload and activation. Zero is unlimited.
		DPROPERTY(Edit)
		uint32 MaxLoadingStreamingCells = 4;

		// Maximum hidden-to-visible cell transitions started per World tick. Zero pauses activation.
		DPROPERTY(Edit)
		uint32 MaxCellActivationsPerFrame = 1;
#if DURIN_WITH_EDITOR
		bool bShowPlayCellBounds = false;
		static auto DrawPlayCellBounds(const DWorld& World, FSceneViewInitOptions& View) -> void;
#endif
	private:
		friend class DWorld;
		friend class DWorldPartitionStreamingPolicy;
#if DURIN_WITH_EDITOR
		friend struct FWorldLevelTestAccess;
		size_t LastBoundsChecks = 0;
		size_t LastCellAdvances = 0;
#endif
		DPROPERTY()
		TObjectPtr<DWorldPartitionRuntimeHash> RuntimeHash;
		DPROPERTY(Transient, NonTransactional)
		TObjectPtr<DWorldPartitionStreamingPolicy> StreamingPolicy;
		auto UpdateStreamingState(DWorld& Host) -> void;
		uint32 CellActivationsThisFrame = 0;
	};

	DCLASS()
	class DWorldPartitionCell : public DLevelStreaming
	{
		GENERATED_BODY()
	public:
		explicit DWorldPartitionCell(const FObjectInitializer& Initializer) : Super(Initializer) {}
		DPROPERTY()
		int32 HierarchicalLevel = 0;
		DPROPERTY()
		FVector3 BoundsMin{0.};
		DPROPERTY()
		FVector3 BoundsMax{0.};
		DPROPERTY()
		std::vector<FGuid> ActorIds;
		DPROPERTY(Transient)
		TObjectPtr<DWorld> PlayCellSource;
	};
}
