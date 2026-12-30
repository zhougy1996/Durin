#include "NativeTestEnvironments.h"
#include "NativeObjectEnvironment.h"
#include "NativeTestSupport.h"
#include "Misc/MountPathTestSupport.h"
#include "DObject/StrongObjectPtr.h"
#include "Engine/Actor.h"
#include "Engine/Level.h"
#include "Engine/World.h"
#include "WorldPartition/RuntimeHashSet/RuntimePartitionLHGrid.h"
#include "WorldPartition/WorldPartitionRuntimeHash.h"
#include "WorldPartition/WorldPartition.h"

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

	// Verify each point on the path independently of tree traversal order.
	void MeasureQueries(DWorldPartitionRuntimeHash& Hash,
		const char* Mode, bool Project, double Radius)
	{
		FWorldPartitionStreamingSource Source;
		Source.Radius = Radius;
		Source.bForce2D = Project;
		const bool IgnoreZ = Project || Hash.GetMainPartition()->GetGrid().bIs2D;
		const auto& Entries = Hash.GetRuntimeCells();
		std::vector<const DWorldPartitionRuntimeCell*> Hits, Expected;
		Hits.reserve(Entries.size());
		const DWorldPartitionRuntimeHash::FVisitCell Visit = [&](DWorldPartitionRuntimeCell& Cell, EStreamingSourceTargetState, double) {
			Hits.push_back(&Cell);
		};
		auto Query = [&] { Hash.ForEachStreamingCellsSources(std::span(&Source, 1), Visit); };
		const auto First = FClock::now();
		Query();
		const double FirstUs = ElapsedUs(First);
		std::array<double, Samples> Times;
		size_t Matches = 0;
		for (int I = 0; I < Samples; ++I)
		{
			Source.Location = {40. * ((I * 17) % Side - Side / 2) + 12.,
				40. * ((I * 31 + I / Side) % Side - Side / 2) + 18., 40. * (I % Floors) + 20.};
			Hits.clear();
			const auto Start = FClock::now();
			Query();
			Times[I] = ElapsedUs(Start);
			Matches += Hits.size();

			Expected.clear();
			for (size_t Index = 0; Index < Entries.size(); ++Index)
			{
				const auto* Cell = Entries[Index].Get();
				double Squared = 0.;
				for (int Axis = 0; Axis < (IgnoreZ ? 2 : 3); ++Axis)
				{
					const double P = Source.Location[Axis];
					const double D = std::max({0., Cell->GetBoundsMin()[Axis] - P, P - Cell->GetBoundsMax()[Axis]});
					Squared += D * D;
				}
				if (Squared <= Radius * Radius) Expected.push_back(Cell);
			}
			std::ranges::sort(Hits);
			std::ranges::sort(Expected);
			ASSERT_EQ(Hits, Expected) << Mode << " sample " << I;
		}
		EXPECT_GT(Matches, 0u);
		std::ranges::sort(Times);
		std::cout << std::format("{} {} {:.1f} {:.2f} {:.2f} {:.1f}\n",
			Mode, Radius, FirstUs, (Times[Samples / 2 - 1] + Times[Samples / 2]) * .5,
			Times[(95 * Samples + 99) / 100 - 1], double(Matches) / Samples);
	}
}

TEST(FWorldPartitionQualificationTests, MixedScalePlacementAndMovingSources)
{
	using namespace Durin;
	const std::array Definitions{FMountPoint{.VirtualRoot = "/Qualification/", .Owner = EMountOwner::Test,
		.Root = Testing::CreateTestFixtureDirectory("QualificationCells")}};
	Testing::FScopedMountRegistryFixture Mounts(Definitions);
	ASSERT_TRUE(Mounts.IsValid());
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
				// Mix large structures with small bounds across multiple floors.
				const FVector3 Extent = Id % 257 == 0 ? FVector3(400., 400., 90.)
					: Id % 17 == 0 ? FVector3(75., 45., 25.) : FVector3(2.);
				Sets.push_back({FBox(Center - Extent, Center + Extent), {Actor}});
			}

	std::cout << std::format("[LHGrid] actors={} setup_ms={:.1f}\n", Sets.size(), ElapsedUs(Setup) / 1000.);
	std::cout << "mode m first_us p50 p95 hits\n";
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
		auto& Hash = *Partition->GetRuntimeHash();
		size_t Actors = 0;
		for (const auto& [Coord, Desc] : Cells)
		{
			Hash.CreateRuntimeCell(Desc.Name, "/Qualification/" + Desc.Name, Desc.Bounds.Min, Desc.Bounds.Max, Coord.Level);
			Actors += Desc.Actors.size();
		}
		ASSERT_EQ(Actors, Sets.size());
		ASSERT_FALSE(Cells.empty());
		EXPECT_GT(Cells.rbegin()->first.Level, 0);

		const auto Build = FClock::now();
		Hash.ForEachStreamingCellsSources({}, {});
		const double BuildUs = ElapsedUs(Build);
		const auto* Mode = Is2D ? "2D" : "3D";
		std::cout << std::format("{} cells={} gen/index_ms={:.1f}/{:.1f}\n",
			Mode, Hash.GetRuntimeCells().size(), GenerateUs / 1000., BuildUs / 1000.);
		ASSERT_NO_FATAL_FAILURE(MeasureQueries(Hash, Mode, false, 80.));
		if (!Is2D)
		{
			ASSERT_NO_FATAL_FAILURE(MeasureQueries(Hash, "Force2D", true, 80.));
			ASSERT_NO_FATAL_FAILURE(MeasureQueries(Hash, "3D", false, 160.));
		}
	}
}
