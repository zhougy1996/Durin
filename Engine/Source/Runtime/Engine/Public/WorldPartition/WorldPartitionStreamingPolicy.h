#pragma once

#include "CoreMinimal.h"
#include "DObject/Object.h"
#include "Engine/LevelStreaming.h"
#include "WorldPartition/WorldPartitionStreamingSource.h"
#include "WorldPartitionStreamingPolicy.gen.h"

namespace Durin
{
	class DWorldPartition;
	class DWorldPartitionRuntimeHash;

	DCLASS()
	class DWorldPartitionStreamingPolicy : public DObject
	{
		GENERATED_BODY()
		using FEntries = std::span<const TObjectPtr<DLevelStreaming>>;
	public:
		explicit DWorldPartitionStreamingPolicy(const FObjectInitializer& Initializer) : Super(Initializer) {}
		void UpdateStreamingState(DWorld& Host, DWorldPartition& Partition, DWorldPartitionRuntimeHash& RuntimeHash,
			std::span<const FWorldPartitionStreamingSource> Sources);

	private:
		using EState = DLevelStreaming::ECurrentState;
		using ETarget = ELevelPlacementTarget;

		struct FDemand
		{
			ETarget Target = ETarget::Unloaded;
			double Distance = std::numeric_limits<double>::infinity();
		};

		using FTargets = std::unordered_map<size_t, FDemand>;
		enum class EPriority { Remove, ContinueActivation, Activate, Preload };
		struct FWork
		{
			size_t Index;
			EPriority Priority;
			double Distance;
		};

		auto Schedule(FEntries Entries, FTargets Targets) -> std::vector<FWork>;

		size_t EntryCount = 0;
		std::vector<size_t> Direct, Tracked;
	};
}
