#pragma once

#include "Engine/LevelStreaming.h"
#include "Engine/Actor.h"
#include "WorldPartition.gen.h"

namespace Durin
{
	class AActor;
	class DWorld;

	// Local bounds select a whole actor's home cell by its center. Fragment providers
	// may instead contribute geometry to each intersected cell.
	DSTRUCT()
	struct FWorldPartitionActorDesc
	{
		GENERATED_BODY()

		DPROPERTY()
		TObjectPtr<AActor> Actor;
		DPROPERTY(Edit)
		FVector2 LocalMin{0.};
		DPROPERTY(Edit)
		FVector2 LocalMax{0.};
	};

	DCLASS()
	class DWorldPartition : public DObject
	{
		GENERATED_BODY()
	public:
		ENGINE_API explicit DWorldPartition(const FObjectInitializer& Initializer);
		ENGINE_API ~DWorldPartition() override;
		DPROPERTY(Edit)
		double CellSize = 40.;
		DPROPERTY(Edit)
		FVector2 GridOrigin{0., -20.};
		// Maximum hidden-to-visible cell transitions started per World tick. Zero pauses activation.
		DPROPERTY(Edit)
		uint32 MaxCellActivationsPerFrame = 1;
#if DURIN_WITH_EDITOR
		bool bShowPlayCellBounds = true;
#endif
		DPROPERTY(EditorOnly)
		std::vector<FWorldPartitionActorDesc> ActorDescs;
	private:
		friend class DWorld;
#if DURIN_WITH_EDITOR
		friend struct FWorldLevelTestAccess;
		size_t LastBoundsChecks = 0;
		size_t LastCellAdvances = 0;
#endif
		struct FStreamingState;
		std::unique_ptr<FStreamingState> Streaming;
		auto UpdateStreamingState(DWorld& Host, uint32& Remaining) -> void;
		uint32 CellActivationsThisFrame = 0;
	};

	DCLASS()
	class DWorldPartitionCell : public DLevelStreaming
	{
		GENERATED_BODY()
	public:
		explicit DWorldPartitionCell(const FObjectInitializer& Initializer) : Super(Initializer) {}
		DPROPERTY()
		FVector2 BoundsMin{0.};
		DPROPERTY()
		FVector2 BoundsMax{0.};
		DPROPERTY()
		std::vector<FGuid> ActorIds;
#if DURIN_WITH_EDITOR
		std::optional<std::pair<int32, int32>> PlayGridCoordinate;
#endif
		DPROPERTY(Transient)
		TObjectPtr<DWorld> PlayCellSource;
	};
}
