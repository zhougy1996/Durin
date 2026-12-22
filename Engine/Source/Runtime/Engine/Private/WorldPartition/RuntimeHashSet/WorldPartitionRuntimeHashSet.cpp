#include "WorldPartition/RuntimeHashSet/WorldPartitionRuntimeHashSet.h"

#include "Math/StaticSpatialIndex.h"
#include "Math/Operations.h"
#include "WorldPartition/WorldPartition.h"
#include "WorldPartition/WorldPartitionGrid.h"
#include "WorldPartition/WorldPartitionStreamingSource.h"

namespace Durin
{
	struct DWorldPartitionRuntimeHashSet::FSpatialIndex
	{
		explicit FSpatialIndex(FEntries Entries) : EntryCount(Entries.size())
		{
			std::vector<TStaticSpatialIndexRTree<size_t>::FElement> Elements;
			Elements.reserve(EntryCount);
			for (size_t Index = 0; Index < EntryCount; ++Index)
			{
				if (const auto* Cell = Cast<DWorldPartitionCell>(Entries[Index].Get()))
					Elements.push_back({FBox(Cell->BoundsMin, Cell->BoundsMax), Index});
			}
			Tree.Init(std::move(Elements));
		}

		size_t EntryCount;
		TStaticSpatialIndexRTree<size_t> Tree;
	};

	DWorldPartitionRuntimeHashSet::DWorldPartitionRuntimeHashSet(const FObjectInitializer& Initializer) : Super(Initializer) {}
	DWorldPartitionRuntimeHashSet::~DWorldPartitionRuntimeHashSet() = default;

	auto DWorldPartitionRuntimeHashSet::ForEachStreamingCellsSources(FEntries Entries,
		std::span<const FWorldPartitionStreamingSource> Sources, const FVisitCell& Visit) -> size_t
	{
		const auto Grid = MainLayer->GetGrid();
		if (!SpatialIndex || SpatialIndex->EntryCount != Entries.size())
			SpatialIndex = std::make_unique<FSpatialIndex>(Entries);

		size_t Checks = 0;
		for (const auto& Source : Sources)
		{
			const auto& P = Source.Location;
			const double Radius = Source.Radius.value_or(MainLayer->LoadingRange);
			if (!Math::IsFinite(P) || !std::isfinite(Radius) || Radius < 0.) continue;

			auto QueryGrid = Grid;
			QueryGrid.bIs2D = Grid.bIs2D || Source.bForce2D;
			auto Overlaps = [&](const FBox& Box) {
				return Box.Min.x - P.x <= Radius && P.x - Box.Max.x <= Radius
					&& Box.Min.y - P.y <= Radius && P.y - Box.Max.y <= Radius
					&& (QueryGrid.bIs2D || (Box.Min.z - P.z <= Radius && P.z - Box.Max.z <= Radius));
			};
			SpatialIndex->Tree.ForEachIntersectingElement(Overlaps, [&](size_t Index, const FBox& Box) {
				++Checks;
				const double Distance = QueryGrid.DistanceToBounds(P, Box.Min, Box.Max);
				if (Distance <= Radius) Visit(Index, Source.TargetState, Distance);
			});
		}
		return Checks;
	}
}
