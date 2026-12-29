#pragma once

#include "CoreMinimal.h"
#include "Engine/LevelStreaming.h"
#include "Engine/Actor.h"
#include "WorldPartition/WorldPartitionRuntimeHash.h"
#include "WorldPartition.gen.h"

namespace Durin
{
	class AActor;
	class DWorld;
	class DRuntimePartition;
	class DWorldPartitionRuntimeHash;
	struct FSceneViewInitOptions;

	DCLASS()
	class DWorldPartition : public DObject
	{
		GENERATED_BODY()
	public:
		explicit DWorldPartition(const FObjectInitializer& Initializer) : Super(Initializer) {}
		auto GetRuntimeHash() const -> DWorldPartitionRuntimeHash* { return RuntimeHash.Get(); }
		ENGINE_API auto GetRuntimePartition() const -> DRuntimePartition*;

		// Outstanding loads plus new starts per streaming pass. Zero is unlimited.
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
		DPROPERTY()
		TObjectPtr<DWorldPartitionRuntimeHash> RuntimeHash;
	};

	DCLASS()
	class DWorldPartitionLevelStreaming : public DLevelStreaming
	{
		GENERATED_BODY()
	public:
		explicit DWorldPartitionLevelStreaming(const FObjectInitializer& Initializer) : Super(Initializer) {}
		auto GetRequestedTarget() const -> ELevelPlacementTarget override { return Target; }
		auto ShouldBeLoaded() const -> bool { return Target != ELevelPlacementTarget::Unloaded; }
		auto ShouldBeVisible() const -> bool { return Target == ELevelPlacementTarget::Visible; }
		auto SetWorldAsset(const TSoftObjectPtr<DWorld>& Asset) -> bool override
		{
			if (GetWorldAsset().ToSoftObjectPath().IsTopLevelAsset()) return GetWorldAsset() == Asset;
			return Super::SetWorldAsset(Asset);
		}
		DPROPERTY(Transient)
		TObjectPtr<DWorld> PlayCellSource;

	private:
		friend class FWorldPartitionStreamingPolicy;
		auto GetPlaySource() const -> DWorld* override { return PlayCellSource.Get(); }
		auto RequiresFullVisibility() const -> bool override { return true; }
		auto OnContentReleased() -> void override;
		auto ResetTarget() -> void override { Target = ELevelPlacementTarget::Unloaded; }
		ELevelPlacementTarget Target = ELevelPlacementTarget::Unloaded;
	};

	DCLASS()
	class DWorldPartitionRuntimeCell : public DObject
	{
		GENERATED_BODY()
	public:
		explicit DWorldPartitionRuntimeCell(const FObjectInitializer& Initializer) : Super(Initializer) {}
		auto GetLevelStreaming() const -> DWorldPartitionLevelStreaming* { return LevelStreaming.Get(); }
		auto GetCellId() const -> const FGuid& { return CellId; }
		auto GetHierarchicalLevel() const -> int32 { return HierarchicalLevel; }
		auto GetBoundsMin() const -> const FVector3& { return BoundsMin; }
		auto GetBoundsMax() const -> const FVector3& { return BoundsMax; }

	private:
		friend class DWorldPartitionRuntimeHash;
		DPROPERTY()
		int32 HierarchicalLevel = 0;
		DPROPERTY()
		FVector3 BoundsMin{0.};
		DPROPERTY()
		FVector3 BoundsMax{0.};

		DPROPERTY()
		FGuid CellId;
		DPROPERTY()
		TObjectPtr<DWorldPartitionLevelStreaming> LevelStreaming;
	};
}
