#include "NativeTestEnvironments.h"
#include "NativeObjectEnvironment.h"
#include "DObject/StrongObjectPtr.h"
#include "Engine/Actor.h"
#include "Engine/Level.h"
#include "Engine/World.h"
#include "WorldPartition/RuntimeHashSet/RuntimePartitionLHGrid.h"
#include "WorldPartition/WorldPartitionRuntimeHash.h"

#include <gtest/gtest.h>
#include <iostream>

namespace Durin::Testing
{
	static TTestEnvironments<FObjectEnvironment> Environments;
}

namespace
{
	using namespace Durin;
	using FClock = std::chrono::steady_clock;

	constexpr int Side = 64;
	constexpr int Floors = 4;
	constexpr int Samples = 128;

	auto ElapsedUs(FClock::time_point Start) -> double
	{
		return std::chrono::duration<double, std::micro>(FClock::now() - Start).count();
	}

	// Verify each point on the path independently of bucket membership and ordering.
	void MeasureQueries(DWorldPartitionRuntimeHash& Hash, DWorldPartitionRuntimeHash::FEntries Entries,
		const char* Mode, bool Project, double Radius)
	{
		FWorldPartitionStreamingSource Source;
		Source.Radius = Radius;
		Source.bForce2D = Project;
		const bool IgnoreZ = Project || Hash.GetMainPartition()->GetGrid().bIs2D;
		std::vector<size_t> Hits, Expected;
		Hits.reserve(Entries.size());
		const DWorldPartitionRuntimeHash::FVisitCell Visit = [&](size_t Index, EStreamingSourceTargetState, double) {
			Hits.push_back(Index);
		};
		auto Query = [&] { return Hash.ForEachStreamingCellsSources(Entries, std::span(&Source, 1), Visit); };
		const auto First = FClock::now();
		Query(); // Includes construction of the lazy XY projection on its first use.
		const double FirstUs = ElapsedUs(First);
		std::array<double, Samples> Times;
		size_t Checks = 0, Matches = 0;
		for (int I = 0; I < Samples; ++I)
		{
			Source.Location = {40. * ((I * 17) % Side - Side / 2) + 12.,
				40. * ((I * 31 + I / Side) % Side - Side / 2) + 18., 40. * (I % Floors) + 20.};
			Hits.clear();
			const auto Start = FClock::now();
			Checks += Query();
			Times[I] = ElapsedUs(Start);
			Matches += Hits.size();

			Expected.clear();
			for (size_t Index = 0; Index < Entries.size(); ++Index)
			{
				const auto* Cell = static_cast<DWorldPartitionCell*>(Entries[Index].Get());
				double Squared = 0.;
				for (int Axis = 0; Axis < (IgnoreZ ? 2 : 3); ++Axis)
				{
					const double P = Source.Location[Axis];
					const double D = std::max({0., Cell->BoundsMin[Axis] - P, P - Cell->BoundsMax[Axis]});
					Squared += D * D;
				}
				if (Squared <= Radius * Radius) Expected.push_back(Index);
			}
			std::ranges::sort(Hits);
			ASSERT_EQ(Hits, Expected) << Mode << " sample " << I;
		}
		EXPECT_GT(Matches, 0u);
		std::ranges::sort(Times);
		std::cout << std::format("[LHGrid] {} radius={} samples={} first_us={:.2f} median_us={:.2f} p95_us={:.2f} "
			"checks/query={:.1f} hits/query={:.1f} scanned={:.2f}%\n", Mode, Radius, Samples, FirstUs,
			(Times[Samples / 2 - 1] + Times[Samples / 2]) * .5, Times[(95 * Samples + 99) / 100 - 1],
			double(Checks) / Samples, double(Matches) / Samples, 100. * Checks / (Samples * Entries.size()));
	}
}

TEST(FWorldPartitionQualificationTests, MixedScalePlacementAndMovingSources)
{
	using namespace Durin;
	TStrongObjectPtr<DWorld> Source(NewObject<DWorld>());
	auto* Level = Source->InitializePersistentLevel();
	std::vector<DRuntimePartition::FActorSet> Sets;
	Sets.reserve(Side * Side * Floors);
	const auto Setup = FClock::now();
	for (int Z = 0; Z < Floors; ++Z)
		for (int Y = -Side / 2; Y < Side / 2; ++Y)
			for (int X = -Side / 2; X < Side / 2; ++X)
			{
				const auto Id = Sets.size();
				auto* Actor = Level->SpawnActor<AActor>(FName(std::format("Marker{}", Id)));
				ASSERT_TRUE(Actor);
				const FVector3 Center(40. * X + 20., 40. * Y + 20., 40. * Z + 20.);
				// Include large structures that exceed the 256-bucket insertion limit.
				const FVector3 Extent = Id % 257 == 0 ? FVector3(400., 400., 90.)
					: Id % 17 == 0 ? FVector3(75., 45., 25.) : FVector3(2.);
				Sets.push_back({FBox(Center - Extent, Center + Extent), {Actor}});
			}

	std::cout << std::format("[LHGrid] actors={} spawn_and_bounds_ms={:.2f}\n", Sets.size(), ElapsedUs(Setup) / 1000.);
	for (bool Is2D : {true, false})
	{
		// Independent worlds keep index build timing free of the previous mode's teardown.
		TStrongObjectPtr<DWorld> World(NewObject<DWorld>());
		auto* Partition = World->CreateWorldPartition();
		auto* Layer = Partition->GetRuntimePartition();
		auto* Grid = Cast<DRuntimePartitionLHGrid>(Layer);
		ASSERT_TRUE(Grid);
		Grid->CellSize = 40.;
		Grid->bIs2D = Is2D;
		const auto Start = FClock::now();
		const auto Cells = Layer->GenerateStreaming(Sets);
		const double GenerateUs = ElapsedUs(Start);
		std::vector<TObjectPtr<DLevelStreaming>> Entries;
		Entries.reserve(Cells.size());
		size_t Actors = 0;
		for (const auto& [Coord, Desc] : Cells)
		{
			auto* Cell = NewObject<DWorldPartitionCell>(World.Get(), FName(Desc.Name));
			Cell->BoundsMin = Desc.Bounds.Min;
			Cell->BoundsMax = Desc.Bounds.Max;
			Cell->HierarchicalLevel = Coord.Level;
			Entries.emplace_back(Cell);
			Actors += Desc.Actors.size();
		}
		ASSERT_EQ(Actors, Sets.size());
		ASSERT_FALSE(Cells.empty());
		EXPECT_GT(Cells.rbegin()->first.Level, 0);

		auto& Hash = *Partition->GetRuntimeHash();
		const auto Build = FClock::now();
		Hash.ForEachStreamingCellsSources(Entries, {}, {});
		const double BuildUs = ElapsedUs(Build);
		const auto* Mode = Is2D ? "2D" : "3D";
		std::cout << std::format("[LHGrid] {} groups={} cells={} generation_ms={:.2f} index_ms={:.2f}\n",
			Mode, Sets.size(), Entries.size(), GenerateUs / 1000., BuildUs / 1000.);
		ASSERT_NO_FATAL_FAILURE(MeasureQueries(Hash, Entries, Mode, false, 80.));
		if (!Is2D)
		{
			ASSERT_NO_FATAL_FAILURE(MeasureQueries(Hash, Entries, "3D Force2D", true, 80.));
			ASSERT_NO_FATAL_FAILURE(MeasureQueries(Hash, Entries, "3D full scan", false, 160.));
		}
	}
}
