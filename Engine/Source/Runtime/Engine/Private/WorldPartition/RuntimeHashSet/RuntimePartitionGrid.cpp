#include "WorldPartition/RuntimeHashSet/RuntimePartitionGrid.h"

#include "Engine/Actor.h"

namespace Durin
{
	auto DRuntimePartitionGrid::GenerateStreaming(std::span<const FActorSet> ActorSets) const -> FGeneratedCells
	{
		const auto Grid = GetGrid();
		if (!std::isfinite(Grid.Size) || Grid.Size <= 0.) throw std::runtime_error("Invalid World Partition cell size.");
		FGeneratedCells Cells;
		for (const auto& Set : ActorSets)
		{
			if (Set.Actors.empty()) continue;
			const auto& Bounds = Set.Bounds;
			const auto Center = .5 * Bounds.Min + .5 * Bounds.Max;
			const int32 Level = GetLevelForBox(Bounds, Center);
			auto Layer = Grid;
			Layer.Size = std::ldexp(Grid.Size, Level);
			const auto Coord = Layer.Coordinate(Center);
			if (!Coord) throw std::runtime_error("World Partition coordinate is out of range.");
			auto& Cell = Cells[{Level, *Coord}];
			Cell.Bounds.AddPoint(Bounds.Min);
			Cell.Bounds.AddPoint(Bounds.Max);
			Cell.Actors.insert(Cell.Actors.end(), Set.Actors.begin(), Set.Actors.end());
		}
		for (auto& [Coord, Cell] : Cells)
		{
			const auto& [X, Y, Z] = Coord.Position;
			Cell.Name = Grid.bIs2D ? std::format("L{}_X{}_Y{}", Coord.Level, X, Y)
				: std::format("L{}_X{}_Y{}_Z{}", Coord.Level, X, Y, Z);
			std::ranges::sort(Cell.Actors, {}, [](DObject* Actor) { return static_cast<AActor*>(Actor)->GetActorGuid(); });
		}
		return Cells;
	}
}
