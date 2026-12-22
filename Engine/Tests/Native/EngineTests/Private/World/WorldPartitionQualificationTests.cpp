#include "NativeTestEnvironments.h"
#include "NativeObjectEnvironment.h"
#include "DObject/StrongObjectPtr.h"
#include "Engine/Actor.h"
#include "Engine/Level.h"
#include "Engine/World.h"
#include "WorldPartition/RuntimeHashSet/RuntimePartitionLHGrid.h"
#include "WorldPartition/WorldPartitionRuntimeHash.h"
#include "WorldPartition/WorldPartitionStreamingPolicy.h"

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
		Query();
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
		EXPECT_LT(Checks, Samples * Entries.size() / 10) << Mode;
		std::ranges::sort(Times);
		std::cout << std::format("{} {} {:.1f} {:.2f} {:.2f} {:.1f} {:.1f} {:.2f}\n",
			Mode, Radius, FirstUs, (Times[Samples / 2 - 1] + Times[Samples / 2]) * .5,
			Times[(95 * Samples + 99) / 100 - 1], double(Checks) / Samples, double(Matches) / Samples,
			100. * Checks / (Samples * Entries.size()));
	}
}

namespace Durin
{
	struct FStreamingPolicyTestAccess
	{
		using FPolicy = DWorldPartitionStreamingPolicy;
		using ETarget = EStreamingSourceTargetState;
		using EPriority = FPolicy::EPriority;
		using FTimes = std::array<double, Samples>;

		static void Measure(DWorldPartitionRuntimeHash& Hash, FPolicy::FEntries Entries, int Count, bool Clustered)
		{
			struct FHit { size_t Index; ETarget State; double Distance; };
			struct FExpected
			{
				double Activate = std::numeric_limits<double>::infinity();
				double Preload = std::numeric_limits<double>::infinity();
			};

			TStrongObjectPtr<FPolicy> Policy(NewObject<FPolicy>());
			std::vector<FWorldPartitionStreamingSource> Sources(Count);
			std::vector<FHit> Hits;
			std::vector<FExpected> Expected(Entries.size());
			FTimes Query, Merge, Build, Sort, Schedule;
			size_t TotalHits = 0, TotalPending = 0;
			// Keep cells unloaded to model a backlog. Warm up before sampling.
			for (int Frame = -1; Frame < Samples; ++Frame)
			{
				for (int I = 0; I < Count; ++I)
				{
					auto& Source = Sources[I];
					const double Phase = Frame * .05 + I * .35;
					const double Spacing = Clustered ? 24. : 480.;
					Source.Location = {Spacing * (I % 4 - 1.5) + 240. * std::cos(Phase),
						Spacing * (I / 4 - 1.5) + 240. * std::sin(Phase), 80. + 60. * std::sin(Phase)};
					Source.Radius = 160.;
					Source.TargetState = I % 2 ? ETarget::Loaded : ETarget::Activated;
				}

				Hits.clear();
				const auto Start = FClock::now();
				Hash.ForEachStreamingCellsSources(Entries, Sources, [&](size_t Index, ETarget State, double Distance) {
					Hits.push_back({Index, State, Distance});
				});
				const double QueryUs = ElapsedUs(Start);
				const auto MergeStart = FClock::now();
				auto Targets = Policy->MakeTargets();
				for (const auto& Hit : Hits) Targets[Hit.Index].Merge(Hit.State, Hit.Distance);
				const double MergeUs = ElapsedUs(MergeStart);

				const auto BuildStart = FClock::now();
				auto Pending = Policy->BuildPending(Entries, std::move(Targets));
				const double BuildUs = ElapsedUs(BuildStart);

				const auto SortStart = FClock::now();
				FPolicy::SortPending(Pending);
				const double SortUs = ElapsedUs(SortStart);
				if (Frame < 0) continue;
				Query[Frame] = QueryUs;
				Merge[Frame] = MergeUs;
				Build[Frame] = BuildUs;
				Sort[Frame] = SortUs;
				Schedule[Frame] = MergeUs + BuildUs + SortUs;
				TotalHits += Hits.size();
				TotalPending += Pending.size();

				// Independently find the nearest source for each state at each placement.
				size_t Unique = 0;
				for (const auto& Hit : Hits)
				{
					auto& Best = Expected[Hit.Index];
					if (!std::isfinite(Best.Activate) && !std::isfinite(Best.Preload)) ++Unique;
					auto& Distance = Hit.State == ETarget::Activated ? Best.Activate : Best.Preload;
					Distance = std::min(Distance, Hit.Distance);
				}
				ASSERT_EQ(Pending.size(), Unique);
				ASSERT_TRUE(std::ranges::is_sorted(Pending, {}, [](const auto& Work) {
					return std::tie(Work.Priority, Work.Distance, Work.Index);
				}));
				for (const auto& Work : Pending)
				{
					auto& Best = Expected[Work.Index];
					const bool Activate = std::isfinite(Best.Activate);
					ASSERT_EQ(Work.Priority, Activate ? EPriority::Activate : EPriority::Preload);
					ASSERT_EQ(Work.Distance, Activate ? Best.Activate : Best.Preload);
					Best = {};
				}
			}
			Policy->BuildPending(Entries, {}); // Withdraw requests before the next layout.
			ASSERT_GT(TotalPending, 0u);
			if (Clustered) EXPECT_GT(TotalHits, TotalPending);
			// Keep the full summary within CTest's passed-output limit.
			auto Stats = [](FTimes& Times) {
				std::ranges::sort(Times);
				return std::format("{:.0f}/{:.0f}", (Times[Samples / 2 - 1] + Times[Samples / 2]) * .5,
					Times[(95 * Samples + 99) / 100 - 1]);
			};
			std::cout << std::format("{} {} {:.0f} {:.0f} {} {} {} {} {}\n", Count,
				Clustered ? "near" : "far", double(TotalHits) / Samples, double(TotalPending) / Samples,
				Stats(Query), Stats(Merge), Stats(Build), Stats(Sort), Stats(Schedule));
		}
	};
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
				// Mix large structures with small bounds across multiple floors.
				const FVector3 Extent = Id % 257 == 0 ? FVector3(400., 400., 90.)
					: Id % 17 == 0 ? FVector3(75., 45., 25.) : FVector3(2.);
				Sets.push_back({FBox(Center - Extent, Center + Extent), {Actor}});
			}

	std::cout << std::format("[LHGrid] actors={} setup_ms={:.1f}\n", Sets.size(), ElapsedUs(Setup) / 1000.);
	std::cout << "mode m first_us p50 p95 checks hits exact%\n";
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
		std::cout << std::format("{} cells={} gen/index_ms={:.1f}/{:.1f}\n",
			Mode, Entries.size(), GenerateUs / 1000., BuildUs / 1000.);
		ASSERT_NO_FATAL_FAILURE(MeasureQueries(Hash, Entries, Mode, false, 80.));
		if (!Is2D)
		{
			ASSERT_NO_FATAL_FAILURE(MeasureQueries(Hash, Entries, "Force2D", true, 80.));
			ASSERT_NO_FATAL_FAILURE(MeasureQueries(Hash, Entries, "3D", false, 160.));
			std::cout << "[StreamingPolicy] n layout hits jobs query merge build sort schedule (us p50/p95)\n";
			for (int Count : {1, 4, 16})
			{
				ASSERT_NO_FATAL_FAILURE(FStreamingPolicyTestAccess::Measure(Hash, Entries, Count, false));
				if (Count > 1)
					ASSERT_NO_FATAL_FAILURE(FStreamingPolicyTestAccess::Measure(Hash, Entries, Count, true));
			}
		}
	}
}
