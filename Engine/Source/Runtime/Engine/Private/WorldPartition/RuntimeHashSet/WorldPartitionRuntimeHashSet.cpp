#include "WorldPartition/RuntimeHashSet/WorldPartitionRuntimeHashSet.h"

#include "Hash/XxHash.h"
#include "Math/Operations.h"
#include "WorldPartition/WorldPartition.h"
#include "WorldPartition/WorldPartitionGrid.h"
#include "WorldPartition/WorldPartitionStreamingSource.h"

namespace Durin
{
	// Non-owning placement indices remain stable when the World appends entries.
	struct DWorldPartitionRuntimeHashSet::FSpatialIndex
	{
		using FCoordinate = FWorldPartitionGrid::FCoordinate;
		struct FCoordinateHash
		{
			auto operator()(const FCoordinate& Key) const noexcept -> size_t
			{
				return FXxHash64::HashBuffer(Key.data(), Key.size() * sizeof(int32)).HashValue;
			}
		};

		struct FBuckets
		{
			FWorldPartitionGrid Grid;
			std::unordered_map<FCoordinate, std::vector<size_t>, FCoordinateHash> ByCoordinate;
			std::vector<size_t> Oversized;

			// Limit both bucket expansion and empty probes. Overflow uses an exact scan.
			template<typename F>
			bool Visit(const FVector3& Min, const FVector3& Max, F VisitBucket) const
			{
				const auto First = Grid.Coordinate(Min);
				const auto Last = Grid.Coordinate(Max);
				if (!First || !Last) return false;
				int64 Count = 1;
				for (int Axis = 0; Axis < 3; ++Axis)
				{
					const int64 Length = int64((*Last)[Axis]) - (*First)[Axis] + 1;
					if (Length <= 0 || Length * Count > 256) return false;
					Count *= Length;
				}
				const auto& [X0, Y0, Z0] = *First;
				const auto& [X1, Y1, Z1] = *Last;
				for (int64 X = X0; X <= X1; ++X)
					for (int64 Y = Y0; Y <= Y1; ++Y)
						for (int64 Z = Z0; Z <= Z1; ++Z)
							VisitBucket(FCoordinate{int32(X), int32(Y), int32(Z)});
				return true;
			}

			void Add(const DWorldPartitionCell& Cell, size_t Index)
			{
				if (!Visit(Cell.BoundsMin, Cell.BoundsMax, [&](const FCoordinate& Key) { ByCoordinate[Key].push_back(Index); }))
					Oversized.push_back(Index);
			}
		};

		FSpatialIndex(FEntries Entries, FWorldPartitionGrid Grid)
			: EntryCount(Entries.size()), Primary{Grid}
		{
			for (size_t Index = 0; Index < EntryCount; ++Index)
			{
				if (const auto* Cell = Cast<DWorldPartitionCell>(Entries[Index].Get()))
				{
					Cells.push_back(Index);
					Primary.Add(*Cell, Index);
				}
			}
		}

		bool Matches(size_t Count, const FWorldPartitionGrid& Grid) const
		{
			return EntryCount == Count && Primary.Grid == Grid;
		}

		// Reports each intersecting placement once. The return value counts exact tests.
		template<typename F>
		size_t ForEachIntersectingCell(FEntries Entries, const FVector3& Position, double Radius, bool bForce2D, F Visit)
		{
			if (!Math::IsFinite(Position) || !std::isfinite(Radius) || Radius < 0.) return 0;
			const auto& Spatial = GetBuckets(Entries, bForce2D);
			Candidates = Spatial.Oversized;
			if (Spatial.Visit(Position - Radius, Position + Radius, [&](const FCoordinate& Key) {
				if (auto It = Spatial.ByCoordinate.find(Key); It != Spatial.ByCoordinate.end())
					Candidates.insert(Candidates.end(), It->second.begin(), It->second.end());
			}))
			{
				std::ranges::sort(Candidates);
				Candidates.erase(std::unique(Candidates.begin(), Candidates.end()), Candidates.end());
			}
			else Candidates = Cells;

			for (size_t Index : Candidates)
			{
				const auto* Cell = static_cast<DWorldPartitionCell*>(Entries[Index].Get());
				const double Distance = Spatial.Grid.DistanceToBounds(Position, Cell->BoundsMin, Cell->BoundsMax);
				if (Distance <= Radius) Visit(Index, Distance);
			}
			return Candidates.size();
		}

		const FBuckets& GetBuckets(FEntries Entries, bool bForce2D)
		{
			if (Primary.Grid.bIs2D || !bForce2D) return Primary;
			if (!Projected)
			{
				Projected.emplace(FBuckets{{Primary.Grid.Origin, Primary.Grid.Size, true}});
				for (size_t Index : Cells)
					Projected->Add(*static_cast<DWorldPartitionCell*>(Entries[Index].Get()), Index);
			}
			return *Projected;
		}

		size_t EntryCount;
		FBuckets Primary;
		std::optional<FBuckets> Projected;
		std::vector<size_t> Cells, Candidates;
	};

	DWorldPartitionRuntimeHashSet::DWorldPartitionRuntimeHashSet(const FObjectInitializer& Initializer) : Super(Initializer) {}
	DWorldPartitionRuntimeHashSet::~DWorldPartitionRuntimeHashSet() = default;

	auto DWorldPartitionRuntimeHashSet::ForEachStreamingCellsSources(FEntries Entries,
		std::span<const FWorldPartitionStreamingSource> Sources, const FVisitCell& Visit) -> size_t
	{
		const auto Grid = MainLayer->GetGrid();
		if (!SpatialIndex || !SpatialIndex->Matches(Entries.size(), Grid))
			SpatialIndex = std::make_unique<FSpatialIndex>(Entries, Grid);

		size_t Checks = 0;
		for (const auto& Source : Sources)
			Checks += SpatialIndex->ForEachIntersectingCell(Entries, Source.Location, Source.Radius.value_or(MainLayer->LoadingRange),
				Source.bForce2D, [&](size_t Index, double Distance) { Visit(Index, Source.TargetState, Distance); });
		return Checks;
	}
}
