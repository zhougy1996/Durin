#pragma once

#include "CoreMinimal.h"
#include "WorldPartition/WorldPartition.h"
#include "Asset/Cook.h"
#include "Modules/ModularFeature.h"

namespace Durin
{
	class DLevel;
	class AActor;

	struct FPartitionBounds
	{
		FVector2 Min;
		FVector2 Max;
	};

	struct FWorldPartitionFragment
	{
		// Fingerprint the complete local payload, including the provider version.
		FXxHash128 ContentKey;
		std::function<void(DLevel&)> Populate;
	};

	// Prepared once per indexing pass. An empty fragment denotes an unoccupied intersection.
	struct FWorldPartitionFragmentSource
	{
		FPartitionBounds Bounds;
		std::function<FWorldPartitionFragment(const FPartitionBounds&)> Describe;
	};

	class IWorldPartitionFragmentProvider : public IModularFeature
	{
	public:
		static constexpr const char* FeatureName = "WorldPartitionFragmentProvider";
		virtual auto Supports(const AActor& Actor) const -> bool = 0;
		virtual auto Prepare(const FWorldPartitionActorDesc& Actor, const DWorldPartition& Grid) const
			-> FWorldPartitionFragmentSource = 0;
	};

	class FWorldPartitionCook
	{
	public:
#if DURIN_WITH_EDITOR
		ENGINE_API static auto DuplicatePlayWorld(DWorld& Source, DPackage& Package,
			std::unordered_map<DObject*, DObject*>& Copies) -> DWorld*;
#endif
		using FTryReuse = std::function<bool(const FPackagePath&, FXxHash128)>;
		ENGINE_API static auto Capture(DWorld& World, FCookContext& Context, const FTryReuse& TryReuse) -> FCookPlanResult;
	};
}
