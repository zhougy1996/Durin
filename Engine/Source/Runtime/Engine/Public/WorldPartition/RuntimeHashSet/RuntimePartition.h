#pragma once

#include "CoreMinimal.h"
#include "DObject/Object.h"
#include "EngineAPI.h"
#include "Math/Box.h"
#include "WorldPartition/WorldPartitionGrid.h"
#include "RuntimePartition.gen.h"

namespace Durin
{
	class AActor;
	DCLASS(Abstract)
	class DRuntimePartition : public DObject
	{
		GENERATED_BODY()
	public:
		explicit DRuntimePartition(const FObjectInitializer& Initializer) : Super(Initializer) {}

		DPROPERTY(Edit, Category = "Streaming", ClampMin = "0")
		double LoadingRange = 80.;
		struct FActorSet
		{
			FBox Bounds;
			std::vector<AActor*> Actors;
		};

		struct FCellDesc
		{
			std::string Name;
			FBox Bounds;
			std::vector<DObject*> Actors;
		};

		// Level and coordinate order also break streaming ties.
		struct FCellCoord
		{
			int32 Level;
			FWorldPartitionGrid::FCoordinate Position;
			auto operator<=>(const FCellCoord&) const = default;
		};
		using FGeneratedCells = std::map<FCellCoord, FCellDesc>;

		virtual auto GetGrid() const -> FWorldPartitionGrid = 0;
		virtual auto GenerateStreaming(std::span<const FActorSet> ActorSets) const -> FGeneratedCells = 0;
	};
}
