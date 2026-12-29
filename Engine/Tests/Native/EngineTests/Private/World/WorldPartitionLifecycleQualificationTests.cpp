#include "NativeTestEnvironments.h"
#include "NativeObjectEnvironment.h"
#include "NativeTestSupport.h"
#include "DObject/Package.h"
#include "DObject/StrongObjectPtr.h"
#include "Actors/PlayerStart.h"
#include "Engine/Level.h"
#include "Engine/World.h"
#include "Misc/MountPathTestSupport.h"
#include "Modules/ModuleManager.h"
#include "WorldPartition/WorldPartition.h"
#include "WorldPartition/WorldPartitionCook.h"
#include "WorldPartition/WorldPartitionSubsystem.h"

#include <gtest/gtest.h>
#include <iostream>

namespace Durin::Testing
{
	static TTestEnvironments<FObjectEnvironment> Environments;
}

TEST(FWorldPartitionLifecycleQualificationTests, CreateStreamAndRetirePlayCells)
{
	using namespace Durin;
	using FClock = std::chrono::steady_clock;
	using EState = DLevelStreaming::ECurrentState;
	using ETarget = EStreamingSourceTargetState;
	constexpr size_t Count = 4096;
	constexpr size_t Window = 128;
	FModuleManager::Get().LoadModuleChecked("Engine");
	const std::array Definitions{FMountPoint{.VirtualRoot = "/Temp/", .Owner = EMountOwner::Test,
		.Root = Testing::CreateTestFixtureDirectory("PartitionLifecycle")}};
	Testing::FScopedMountRegistryFixture Mounts(Definitions);
	ASSERT_TRUE(Mounts.IsValid());

	TStrongObjectPtr<DWorld> Source(NewObject<DWorld>());
	auto* Level = Source->InitializePersistentLevel();
	auto* Partition = Source->CreateWorldPartition();
	Partition->MaxCellActivationsPerFrame = 8;
	for (size_t I = 0; I < Count; ++I)
	{
		auto* Actor = Level->SpawnActor<APlayerStart>(FName(std::format("Marker{}", I)));
		ASSERT_TRUE(Actor);
		const FVector3 Point(40. * I + 20., 0., 0.);
		Actor->SetIsSpatiallyLoaded(true);
		ASSERT_TRUE(Actor->SetActorLocation(Point));
	}

	struct FProvider final : IWorldPartitionStreamingSourceProvider
	{
		FWorldPartitionStreamingSource Source;
		bool Enabled = true;
		bool GetStreamingSource(FWorldPartitionStreamingSource& Out) const override
		{
			Out = Source;
			return Enabled;
		}
	} Provider;
	Provider.Source = {"Window", {0., 0., 0.}, 40. * Window, ETarget::Loaded};
	TStrongObjectPtr<DPackage> Package(NewObject<DPackage>(nullptr, "/Temp/PIE/Lifecycle", EObjectFlags::Transient));
	Package->SetPlayInEditor(true);
	std::unordered_map<DObject*, DObject*> Copies;
	const auto Start = FClock::now();
	TStrongObjectPtr<DWorld> Play(FWorldPartitionCook::DuplicatePlayWorld(*Source, *Package, Copies));
	const double CreateMs = std::chrono::duration<double, std::milli>(FClock::now() - Start).count();
	const auto& Entries = Play->GetWorldPartition()->GetRuntimeHash()->GetRuntimeCells();
	ASSERT_EQ(Entries.size(), Count);
	ASSERT_TRUE(Play->ValidateLoadedObjectGraph({.bPrivateGraph = true}));

	ASSERT_TRUE(Play->InitWorld({.Type = EWorldType::PIE}));
	auto* Subsystem = Play->GetSubsystem<DWorldPartitionSubsystem>();
	ASSERT_TRUE(Subsystem && Subsystem->RegisterStreamingSourceProvider(&Provider));
	std::cout << std::format("[PIE] cells={} window={} create_ms={:.2f}\n", Count, Window, CreateMs);

	auto Advance = [&](const char* Phase, EState Goal) {
		double TotalMs = 0., PeakMs = 0.;
		size_t PeakLoading = 0, PeakStarts = 0, PreviousLoading = 0;
		size_t PreviousResident = std::ranges::count_if(Entries, [](const auto& Entry) { return Entry->GetLevelStreaming()->IsLevelLoaded(); });
		for (size_t Step = 1; Step <= Window * 4; ++Step)
		{
			Play->Tick({});
			const auto Begin = FClock::now();
			Play->UpdateLevelStreaming();
			const double Ms = std::chrono::duration<double, std::milli>(FClock::now() - Begin).count();
			TotalMs += Ms;
			PeakMs = std::max(PeakMs, Ms);
			size_t Loading = 0, Ready = 0, Resident = 0;
			for (size_t I = 0; I < Count; ++I)
			{
				const auto State = Entries[I]->GetLevelStreaming()->GetCurrentState();
				Loading += State == EState::Loading;
				Resident += Entries[I]->GetLevelStreaming()->IsLevelLoaded();
				const auto* Cell = Entries[I].Get();
				ASSERT_TRUE(Cell);
				Ready += State == (Cell->GetBoundsMin().x <= *Provider.Source.Radius ? Goal : EState::Unloaded);
			}
			const auto Limit = Play->GetWorldPartition()->MaxLoadingStreamingCells;
			// This stationary window only grows or shrinks within a phase. Include synchronous PIE loads.
			const auto Before = PreviousResident + PreviousLoading;
			const auto Starts = Resident + Loading > Before ? Resident + Loading - Before : 0;
			if (Limit) ASSERT_LE(PreviousLoading + Starts, Limit);
			PreviousResident = Resident;
			PreviousLoading = Loading;
			PeakStarts = std::max(PeakStarts, Starts);
			PeakLoading = std::max(PeakLoading, Loading);
			if (Ready != Count) continue;
			std::cout << std::format("[PIE] {} steps={} peak_loading={} peak_starts={} peak_ms={:.2f} total_ms={:.2f}\n",
				Phase, Step, PeakLoading, PeakStarts, PeakMs, TotalMs);
			return;
		}
		FAIL() << Phase << " did not converge";
	};
	ASSERT_NO_FATAL_FAILURE(Advance("preload", EState::LoadedNotVisible));
	Provider.Source.TargetState = ETarget::Activated;
	ASSERT_NO_FATAL_FAILURE(Advance("activate", EState::LoadedVisible));
	Provider.Enabled = false;
	ASSERT_NO_FATAL_FAILURE(Advance("unload", EState::Unloaded));
	Provider.Enabled = true;
	ASSERT_NO_FATAL_FAILURE(Advance("reload", EState::LoadedVisible));
	Provider.Enabled = false;
	ASSERT_NO_FATAL_FAILURE(Advance("evict", EState::Unloaded));
	Play->GetWorldPartition()->MaxLoadingStreamingCells = 0;
	Provider.Enabled = true;
	ASSERT_NO_FATAL_FAILURE(Advance("unlimited", EState::LoadedVisible));
	ASSERT_TRUE(Subsystem->UnregisterStreamingSourceProvider(&Provider));
	ASSERT_NO_FATAL_FAILURE(Advance("retire", EState::Unloaded));
	EXPECT_EQ(Play->GetLevels().size(), 1u);
	Play->CleanupWorld();
}
