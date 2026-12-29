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
		using FTree = TStaticSpatialIndexRTree<DWorldPartitionRuntimeCell*>;
		FTree Tree;

		explicit FSpatialIndex(const FCells& Cells)
		{
			std::vector<FTree::FElement> Elements;
			Elements.reserve(Cells.size());
			for (const auto& Cell : Cells)
				Elements.push_back({FBox(Cell->GetBoundsMin(), Cell->GetBoundsMax()), Cell.Get()});
			Tree.Init(std::move(Elements));
		}
	};

	auto DWorldPartitionRuntimeHashSet::InvalidateSpatialIndex() -> void
	{
		SpatialIndex.reset();
	}

	DWorldPartitionRuntimeHashSet::DWorldPartitionRuntimeHashSet(const FObjectInitializer& Initializer) : Super(Initializer) {}
	DWorldPartitionRuntimeHashSet::~DWorldPartitionRuntimeHashSet() = default;

	auto DWorldPartitionRuntimeHashSet::ForEachStreamingCellsSources(std::span<const FWorldPartitionStreamingSource> Sources, const FVisitCell& Visit) -> void
	{
		const auto Grid = MainLayer->GetGrid();
		if (!SpatialIndex)
			SpatialIndex = std::make_unique<FSpatialIndex>(GetRuntimeCells());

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
			SpatialIndex->Tree.ForEachIntersectingElement(Overlaps, [&](DWorldPartitionRuntimeCell* Cell, const FBox& Box) {
				const double Distance = QueryGrid.DistanceToBounds(P, Box.Min, Box.Max);
				if (Distance <= Radius) Visit(*Cell, Source.TargetState, Distance);
			});
		}
	}
}
