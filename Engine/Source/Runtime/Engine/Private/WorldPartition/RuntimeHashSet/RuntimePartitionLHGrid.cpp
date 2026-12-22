#include "WorldPartition/RuntimeHashSet/RuntimePartitionLHGrid.h"

namespace Durin
{
	auto DRuntimePartitionLHGrid::GetLevelForBox(const FBox& Bounds, const FVector3& Center) const -> int32
	{
		const auto Size = Bounds.Max - Bounds.Min;
		const double Length = std::max({Size.x, Size.y, bIs2D ? 0. : Size.z});
		if (Length <= CellSize) return 0;
		const double Ratio = Length / CellSize;
		if (!std::isfinite(Ratio)) throw std::runtime_error("World Partition bounds are out of range.");
		const int32 Level = static_cast<int32>(std::ceil(std::log2(Ratio)));
		if (!Level) return 0;

		// UE permits one finer level only when every overhang is below a quarter of the base size.
		auto Finer = GetGrid();
		Finer.Size = std::ldexp(CellSize, Level - 1);
		const auto Coord = Finer.Coordinate(Center);
		if (!Coord) return Level;
		for (int Axis = 0; Axis < (bIs2D ? 2 : 3); ++Axis)
		{
			const double Min = GridOrigin[Axis] + (*Coord)[Axis] * Finer.Size;
			const double Max = Min + Finer.Size;
			if (Min - Bounds.Min[Axis] >= CellSize * .25 || Bounds.Max[Axis] - Max >= CellSize * .25)
				return Level;
		}
		return Level - 1;
	}
}
