#pragma once

#include "CoreMinimal.h"
#include "DObject/Object.h"
#include "Engine/LevelStreaming.h"
#include "EngineAPI.h"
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
		friend struct FStreamingPolicyTestAccess;
		using EState = DLevelStreaming::ECurrentState;
		using ETarget = ELevelPlacementTarget;

		struct FDemand
		{
			ETarget Target = ETarget::Unloaded;
			double Distance = std::numeric_limits<double>::infinity();

			void Merge(EStreamingSourceTargetState State, double InDistance)
			{
				const auto Requested = State == EStreamingSourceTargetState::Activated ? ETarget::Visible : ETarget::LoadedHidden;
				if (Requested > Target || (Requested == Target && InDistance < Distance))
					*this = {Requested, InDistance};
			}
		};

		using FTargets = std::unordered_map<size_t, FDemand>;
		enum class EPriority { Remove, ContinueActivation, Activate, Preload };
		struct FWork
		{
			size_t Index;
			EPriority Priority;
			double Distance;
		};

		auto MakeTargets() const -> FTargets
		{
			FTargets Targets;
			Targets.reserve(Tracked.size());
			return Targets;
		}

		ENGINE_API auto BuildPending(FEntries Entries, FTargets Targets) -> std::vector<FWork>;
		static ENGINE_API void SortPending(std::vector<FWork>& Pending);

		size_t EntryCount = 0;
		std::vector<size_t> Direct, Tracked;
	};
}
