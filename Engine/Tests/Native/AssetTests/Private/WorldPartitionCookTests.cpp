#include "WorldPartition/RuntimeHashSet/RuntimePartitionLHGrid.h"
#include "Actors/GameMode.h"
#include "Actors/Pawn.h"
#include "Actors/PlayerController.h"
#include "Actors/PlayerStart.h"
#include "Asset/Asset.h"
#include "Asset/Cook.h"
#include "Asset/Load.h"
#include "Asset/Mutation.h"
#include "Asset/PackageInventory.h"
#include "AssetRegistry/Catalog.h"
#include "Components/SceneComponent.h"
#include "DObject/Class.h"
#include "DObject/DurinPropertyTypes.h"
#include "DObject/ObjectLifecycle.h"
#include "DObject/Package.h"
#include "DObject/Property.h"
#include "DObject/StrongObjectPtr.h"
#include "DObject/WeakObjectPtr.h"
#include "Engine/Level.h"
#include "Engine/StreamableManager.h"
#include "Engine/World.h"
#include "Misc/MountPathTestSupport.h"
#include "NativeAssetRuntimeTestSupport.h"
#include "NativeCookFixture.h"
#include "NativeDObjectTestSupport.h"
#include "NativePackageUnloadTestSupport.h"
#include "NativeTaskEnvironment.h"
#include "NativeTestSupport.h"
#include "WorldPartition/WorldPartitionCook.h"

#include <gtest/gtest.h>

using namespace Durin;

namespace
{
	// A persisted actor-to-actor property, registered only in this test executable.
	class ALinkedMarker final : public APlayerStart
	{
	public:
		using APlayerStart::APlayerStart;
		TObjectPtr<AActor> Peer;
		TWeakObjectPtr<AActor> WeakPeer;
		TObjectPtr<AActor> TransientPeer;
		static auto __DefaultConstructor(const FObjectInitializer& I) -> void { new (I.GetObj()) ALinkedMarker(I); }
		static auto StaticClassNoRegister() -> DClass*
		{
			static DClass* Class = [] {
				auto* C = new DClass(EC_StaticConstructor, "ALinkedMarker", sizeof(ALinkedMarker), alignof(ALinkedMarker),
					EObjectFlags::NoFlags, EClassFlags::None, EClassCastFlags::DClass, &InternalConstructor<ALinkedMarker>);
				C->SetSuperStructBase(APlayerStart::StaticClass());
				C->Register(DClass::StaticClass, "", "ALinkedMarker");
				return C;
			}();
			return Class;
		}
		static auto StaticClass() -> DClass*
		{
			using namespace DurinCodeGen;
			static const auto Property = FObjectPropertyParams::ObjectPtr<AActor>("Peer",
				EPropertyFlags::None, 1, STRUCT_OFFSET_UINT16(ALinkedMarker, Peer), &AActor::StaticClass);
			static const auto Transient = FObjectPropertyParams::ObjectPtr<AActor>("TransientPeer",
				EPropertyFlags::Transient, 1, STRUCT_OFFSET_UINT16(ALinkedMarker, TransientPeer), &AActor::StaticClass);
			static const auto Weak = FWeakObjectPropertyParams::Create<TWeakObjectPtr<AActor>>("WeakPeer",
				EPropertyFlags::None, 1, STRUCT_OFFSET_UINT16(ALinkedMarker, WeakPeer), &AActor::StaticClass);
			static const FPropertyParamsBase* Properties[]{&Property, &Transient, &Weak};
			static const FClassParams Params{&StaticClassNoRegister, "ALinkedMarker", "ALinkedMarker", Properties, std::size(Properties)};
			static DClass* Class = ConstructDClass(Params);
			return Class;
		}
	};

	using FWorldPartitionCookTests = Testing::TTaskTest<2, true>;
}

TEST_F(FWorldPartitionCookTests, PIECellCannotRetainActorsFromItsHostWorldInTheSamePackage)
{
	auto* Package = NewObject<DPackage>(nullptr, "/Temp/PIE/PartitionBoundary", EObjectFlags::Transient);
	Package->SetPlayInEditor(true);
	auto* Host = NewObject<DWorld>(Package, "Host");
	auto* Cell = NewObject<DWorld>(Host, "Cell");
	auto* Marker = Cell->InitializePersistentLevel()->SpawnActor<ALinkedMarker>("Marker");
	ASSERT_TRUE(Marker);
	Marker->Peer = Host->InitializePersistentLevel()->SpawnActor<APlayerStart>("Persistent");
	ASSERT_TRUE(Marker->Peer);
	const auto Result = StaticDuplicateObjectEx({.SourceObject = Cell, .DestOuter = Host,
		.DestName = "Instance", .DuplicateMode = EDuplicateMode::PIE});
	ASSERT_FALSE(Result);
	Marker->Peer = Marker;
	const auto Retry = StaticDuplicateObjectEx({.SourceObject = Cell, .DestOuter = Host,
		.DestName = "Instance", .DuplicateMode = EDuplicateMode::PIE});
	ASSERT_TRUE(Retry) << ToString(Retry.error());
	auto* Copy = Cast<DWorld>(*Retry)->GetPersistentLevel()->FindActorByName("Marker");
	ASSERT_TRUE(Copy && Copy->IsA(ALinkedMarker::StaticClass()));
	EXPECT_EQ(static_cast<ALinkedMarker*>(Copy)->Peer.Get(), Copy);
	MarkObjectHierarchyAsGarbage(Package);
}

TEST_F(FWorldPartitionCookTests, LHGridUsesOneFinerLevelOnlyBelowTheBaseQuarterOverhang)
{
	TStrongObjectPtr<DWorld> World(NewObject<DWorld>());
	auto* Actor = World->InitializePersistentLevel()->SpawnActor<APlayerStart>();
	ASSERT_TRUE(Actor);
	auto* Layer = World->CreateWorldPartition()->GetRuntimePartition();
	auto* Grid = Cast<DRuntimePartitionLHGrid>(Layer);
	ASSERT_TRUE(Grid);
	Grid->GridOrigin = {10., -4., 7.};
	auto Check = [&](double Min, double Max, const char* Name) {
		const DRuntimePartition::FActorSet Set{FBox({Min, -4., 7.}, {Max, -4., 7.}), {Actor}};
		const auto Cells = Layer->GenerateStreaming(std::span(&Set, 1));
		ASSERT_EQ(Cells.size(), 1u);
		EXPECT_EQ(Cells.begin()->second.Name, Name) << Min << " to " << Max;
	};
	Check(10., 10., "L0_X0_Y0");
	Check(10., 50., "L0_X0_Y0");
	Check(1., 59., "L0_X0_Y0");
	Check(0., 60., "L1_X0_Y0");
	Check(10., 90., "L1_X0_Y0");
	Check(10., 99., "L1_X0_Y0");
	Check(10., 100., "L2_X0_Y0");
	Check(-150., 10., "L2_X-1_Y0");
	Check(10., 810., "L5_X0_Y0");
}

TEST_F(FWorldPartitionCookTests, RecaptureRebuildsSpatialIndexAtEqualCellCount)
{
	const auto Root = Testing::CreateTestFixtureDirectory("RecaptureCatalog");
	Testing::FScopedMountRegistryFixture Mounts;
	Testing::RegisterMountPointForTests("/Game/", (Root / "Content").generic_string() + "/");
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/Game/Recapture", Path));
	DWorld* Map = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Map));
	auto* Hash = Map->CreateWorldPartition()->GetRuntimeHash();
	auto* Actor = Map->GetPersistentLevel()->SpawnActor<APlayerStart>("Moving");
	ASSERT_TRUE(Actor);
	Actor->SetIsSpatiallyLoaded(true);
	for (double X : {1., 10001.})
	{
		ASSERT_TRUE(Actor->SetActorLocation({X, 0., 0.}));
		FCookContext Context(ECookTargetPlatform::Win64, ECookTargetProfile::Game);
		FWorldPartitionStreamingSource Source{"Point", {X, 0., 0.}, 0.};
		int Hits = 0;
		auto Result = FWorldPartitionCook::Capture(*Map, Context, [&](const FPackagePath&, FXxHash128) {
			Hash->ForEachStreamingCellsSources(std::span(&Source, 1), [&](auto& Cell, auto, double) {
				EXPECT_EQ(&Cell, Hash->GetRuntimeCells().front().Get());
				++Hits;
			});
			return true;
		});
		ASSERT_TRUE(Result) << FormatCookPlanError(Result.Error);
		EXPECT_EQ(Hits, 1);
		EXPECT_TRUE(Hash->GetRuntimeCells().empty());
	}
}

TEST_F(FWorldPartitionCookTests, WholeSpatialActorsShareHomeCellAndPreserveNegativeCoordinates)
{
	const auto Root = Testing::CreateTestFixtureDirectory("WholeActorCells");
	Testing::FScopedMountRegistryFixture Mounts;
	Testing::RegisterMountPointForTests("/Game/", (Root / "Content").generic_string() + "/");
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/Game/Spatial", Path));
	DWorld* Map = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Map));
	auto* Partition = Map->CreateWorldPartition();
	auto* Grid = Cast<DRuntimePartitionLHGrid>(Partition->GetRuntimePartition());
	ASSERT_NE(Grid, nullptr);
	auto* Level = Map->GetPersistentLevel();
	ASSERT_TRUE(Level->SpawnActor<APlayerStart>("PersistentMarker"));
	for (const auto& [Name, X] : std::initializer_list<std::pair<const char*, double>>{
		{"Negative", -3.}, {"First", 3.}, {"Second", 8.}})
	{
		auto* Marker = Level->SpawnActor<APlayerStart>(Name);
		ASSERT_TRUE(Marker->SetActorLocation({X, 0, 0}));
		ASSERT_FALSE(Marker->GetIsSpatiallyLoaded());
		Marker->SetIsSpatiallyLoaded(true);
	}
	ASSERT_TRUE(Level->FindActorByName("Second")->SetActorLocation({3., 0., 90.}));
	auto* Excluded = Level->SpawnActor<APlayerStart>("Excluded");
	ASSERT_TRUE(Excluded && Excluded->SetActorLocation({900., 0., 0.}));
	Excluded->SetIsSpatiallyLoaded(true);
	Excluded->SetFlags(EObjectFlags::Transient);
	Grid->GridOrigin.z = 10.;
	Grid->bIs2D = false;
	{
		FCookContext Volume(ECookTargetPlatform::Win64, ECookTargetProfile::Game);
		std::vector<std::string> Names;
		auto Plan = FWorldPartitionCook::Capture(*Map, Volume, [&](const FPackagePath& Cell, FXxHash128) {
			Names.emplace_back(Cell.GetPackageName());
			return true;
		});
		ASSERT_TRUE(Plan) << FormatCookPlanError(Plan.Error);
		std::ranges::sort(Names);
		EXPECT_EQ(Names, (std::vector<std::string>{"L0_X-1_Y0_Z-1", "L0_X0_Y0_Z-1", "L0_X0_Y0_Z2"}));
	}
	Grid->bIs2D = true;
	const auto Original = Level->GetActors();
	{
		FCookContext Interrupted(ECookTargetPlatform::Win64, ECookTargetProfile::Game);
		int Seen = 0;
		struct FInterrupted {};
		EXPECT_THROW(FWorldPartitionCook::Capture(*Map, Interrupted, [&](const FPackagePath&, FXxHash128) {
			if (++Seen == 2) throw FInterrupted{};
			return false;
		}), FInterrupted);
		EXPECT_EQ(Level->GetActors(), Original);
		EXPECT_TRUE(Partition->GetRuntimeHash()->GetRuntimeCells().empty());
	}
	// Reuse every cell so cancellation occurs during source capture, after selection.
	FCookContext Canceled(ECookTargetPlatform::Win64, ECookTargetProfile::Game);
	Canceled.SetCancellationCheck([] { return true; });
	const auto Failed = FWorldPartitionCook::Capture(*Map, Canceled, [](const FPackagePath&, FXxHash128) { return true; });
	EXPECT_EQ(Failed.Error.Code, ECookPlanError::Canceled);
	EXPECT_EQ(Level->GetActors(), Original);
	EXPECT_TRUE(Map->GetLevelPlacements().empty());
	EXPECT_TRUE(Map->GetWorldPartition()->GetRuntimeHash()->GetRuntimeCells().empty());
	for (const auto& Entry : Original)
		EXPECT_EQ(Entry->HasAnyObjectFlags(EObjectFlags::Transient), Entry.Get() == Excluded);

	FCookContext Context(ECookTargetPlatform::Win64, ECookTargetProfile::Game);
	auto Result = FWorldPartitionCook::Capture(*Map, Context, [](const FPackagePath&, FXxHash128) { return false; });
	ASSERT_TRUE(Result) << FormatCookPlanError(Result.Error);
	EXPECT_EQ(Level->GetActors(), Original);
	EXPECT_TRUE(Map->GetLevelPlacements().empty());
	EXPECT_TRUE(Map->GetWorldPartition()->GetRuntimeHash()->GetRuntimeCells().empty());
	const auto Published = Durin::Testing::PublishCookFixture(Context, Root / "Cook");
	ASSERT_TRUE(Published);
	auto Check = [&](const char* Package, const std::set<std::string>& Expected) {
		FPackagePath Identity;
		ASSERT_TRUE(FPackagePath::TryCreate("/Game/" + std::filesystem::path(Package).replace_extension().generic_string(), Identity));
		const auto Inspected = ReadAssetPackageInventory((Root / "Cook/Content/Game" / Package).generic_string(), Identity);
		ASSERT_TRUE(Inspected) << Inspected.error().ToString();
		ASSERT_EQ(Inspected->Header.TopLevelAssets.size(), 1u);
		EXPECT_TRUE(EnumHasAnyFlags(Inspected->Header.PackageFlags, EPackageFlags::ContainsMap));
		EXPECT_EQ(EnumHasAnyFlags(Inspected->Header.PackageFlags, EPackageFlags::CookGenerated), Identity != Path);
		EXPECT_TRUE(Inspected->Header.TopLevelAssets.front().TagsAndValues.empty());
		std::set<std::string> Markers;
		for (const auto& Object : Inspected->Exports)
			if (Object.ClassName == "Durin::APlayerStart") Markers.emplace(Object.ObjectName);
		EXPECT_EQ(Markers, Expected);
	};
	Check("Spatial.dmap", {"PersistentMarker"});
	Check("Spatial_Cells/L0_X-1_Y0.dasset", {"Negative"});
	Check("Spatial_Cells/L0_X0_Y0.dasset", {"First", "Second"});
	ASSERT_TRUE(UnloadPackage(Path, EAssetPackageUnloadPolicy::DiscardUnsaved));
}

TEST_F(FWorldPartitionCookTests, HardReferencesBundleAcrossCellsAndSurviveStreaming)
{
	const auto Root = Testing::CreateTestFixtureDirectory("PartitionActorReferences");
	Testing::FScopedMountRegistryFixture Mounts;
	Testing::RegisterMountPointForTests("/Game/", (Root / "Content").generic_string() + "/");
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/Game/Linked", Path));
	DWorld* Map = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Map));
	auto* Level = Map->GetPersistentLevel();
	ASSERT_TRUE(Level->SpawnActor<APlayerStart>("PlayerStart"));
	auto* Partition = Map->CreateWorldPartition();
	auto* Grid = Cast<DRuntimePartitionLHGrid>(Partition->GetRuntimePartition());
	ASSERT_NE(Grid, nullptr);
	Grid->LoadingRange = 12.;
	Grid->bIs2D = false;
	auto Spatial = [&](const char* Name, double X) {
		auto* Actor = Level->SpawnActor<ALinkedMarker>(Name);
		EXPECT_TRUE(Actor->SetActorLocation({X,0,0}));
		Actor->SetIsSpatiallyLoaded(true);
		return Actor;
	};
	auto* A = Spatial("West", 5);
	auto* B = Spatial("East", 95);
	auto* C = Spatial("Middle", 55);
	const auto Cook = Root / "Cook";
	auto Capture = [&](std::vector<std::string> Expected, bool Publish) {
		FCookContext Context(ECookTargetPlatform::Win64, ECookTargetProfile::Game);
		std::vector<std::string> Cells;
		auto Result = FWorldPartitionCook::Capture(*Map, Context, [&](const FPackagePath& Cell, FXxHash128) {
			Cells.emplace_back(Cell.GetPackageName());
			return false;
		});
		ASSERT_TRUE(Result) << FormatCookPlanError(Result.Error);
		std::ranges::sort(Cells);
		std::ranges::sort(Expected);
		EXPECT_EQ(Cells, Expected);
		if (Publish) ASSERT_TRUE(Durin::Testing::PublishCookFixture(Context, Cook));
	};
	A->TransientPeer = B;
	ASSERT_NO_FATAL_FAILURE(Capture({"L0_X0_Y0_Z0", "L0_X1_Y0_Z0", "L0_X2_Y0_Z0"}, false));
	A->Peer = Level->FindActorByName("PlayerStart");
	{
		FCookContext Context(ECookTargetPlatform::Win64, ECookTargetProfile::Game);
		EXPECT_THROW(FWorldPartitionCook::Capture(*Map, Context, [](const FPackagePath&, FXxHash128) { return false; }), std::runtime_error);
	}
	A->Peer = nullptr;
	A->WeakPeer = B;
	ASSERT_NO_FATAL_FAILURE(Capture({"L0_X1_Y0_Z0", "L2_X0_Y0_Z0"}, false));
	A->Peer = B;
	ASSERT_NO_FATAL_FAILURE(Capture({"L0_X1_Y0_Z0", "L2_X0_Y0_Z0"}, false));
	B->Peer = A;
	ASSERT_TRUE(C->GetRootComponent()->AttachToComponent(B->GetRootComponent(), EAttachmentTransformRule::KeepWorld));
	ASSERT_NO_FATAL_FAILURE(Capture({"L2_X0_Y0_Z0"}, true));
	ASSERT_TRUE(UnloadPackage(Path, EAssetPackageUnloadPolicy::DiscardUnsaved));
	Testing::FScopedAssetRuntimeForTests Runtime;
	Testing::RegisterMountPointForTests("/Game/", (Cook / "Content/Game").generic_string() + "/");
	ASSERT_TRUE(Runtime.RestartCooked(Cook));
	auto* Source = LoadObject<DWorld>(Testing::MakePackageLeafAssetObjectPathForTests(Path));
	ASSERT_TRUE(Source);
	const auto Copy = DuplicateObject(Source, GetTransientPackage(), "PartitionRuntime");
	ASSERT_TRUE(Copy) << ToString(Copy.error());
	TStrongObjectPtr<DWorld> Host(*Copy);
	ASSERT_TRUE(Host->InitWorld({.Type = EWorldType::Game}));
	const auto Started = Host->TryStartPlay(AGameMode::StaticClass());
	ASSERT_TRUE(Started) << Started.error();
	ASSERT_TRUE(Host->GetWorldPartition());
	EXPECT_EQ(Host->GetWorldPartition()->GetRuntimePartition()->LoadingRange, 12.);
	auto* CookedGrid = Cast<DRuntimePartitionLHGrid>(Host->GetWorldPartition()->GetRuntimePartition());
	ASSERT_NE(CookedGrid, nullptr);
	EXPECT_FALSE(CookedGrid->bIs2D);
	ASSERT_TRUE(Host->GetLocalPlayerController());
	ASSERT_TRUE(Host->GetLocalPlayerController()->GetPawn());
	ASSERT_TRUE(Host->GetLevelPlacements().empty());
	auto* Hash = Host->GetWorldPartition()->GetRuntimeHash();
	ASSERT_EQ(Hash->GetRuntimeCells().size(), 1u);
	auto* Descriptor = Hash->GetRuntimeCells().front().Get();
	ASSERT_TRUE(Descriptor && Descriptor->GetOuter() == Hash);
	auto* Cell = Descriptor->GetLevelStreaming();
	ASSERT_TRUE(Cell && Cell->GetOuter() == Host.Get());
	const auto CellPath = Cell->GetWorldAsset().ToSoftObjectPath();
	auto CheckGenerated = [&] {
		const auto Query = CaptureAssetQuerySnapshot();
		const auto* Data = Query.FindPackageExact(CellPath.GetPackagePath());
		ASSERT_TRUE(Data);
		EXPECT_TRUE(EnumHasAnyFlags(Data->PackageFlags, EPackageFlags::ContainsMap));
		EXPECT_TRUE(Data->IsCookGenerated());
		const auto* Export = Query.FindAssetExact(CellPath.GetAssetPath());
		ASSERT_TRUE(Export);
		EXPECT_TRUE(Export->IsMapAsset());
		EXPECT_FALSE(Export->FindTag("Durin.MapRole"));
		EXPECT_FALSE(Export->FindTag("Durin.PackageFlags"));
		FSoftObjectPath SelectedMap;
		EXPECT_FALSE(ResolveLevelPackage(CellPath.GetPackagePath(), SelectedMap));
	};
	ASSERT_NO_FATAL_FAILURE(CheckGenerated());
	EXPECT_FALSE(Cell->GetWorldAsset().Get());
	CollectGarbage(EObjectFlags::Standalone);
	ASSERT_TRUE(Host->ValidateLoadedObjectGraph({}));
	EXPECT_FALSE(Cell->GetWorldAsset().Get());
	EXPECT_EQ(Descriptor->GetBoundsMin().x, 5.);
	EXPECT_EQ(Descriptor->GetBoundsMax().x, 95.);
	auto Visit = [&](double X, bool Visible, double Z = 0.) {
		ASSERT_TRUE(Host->GetLocalPlayerController()->GetPawn()->SetActorLocation({X,0,Z}));
		const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
		do {
			ProcessAsyncLoading();
			Host->Tick({.DeltaSeconds = 1.f / 60});
			Host->UpdateLevelStreaming();
			if (Cell->GetCurrentState() == DLevelStreaming::ECurrentState::FailedToLoad) FAIL() << Cell->GetLastError();
			if (Visible ? Cell->IsLevelVisible() : !Cell->IsLevelLoaded()) return;
		} while (std::chrono::steady_clock::now() < Deadline);
		FAIL() << "Streaming timeout at " << X;
	};
	auto CheckLinks = [&]() {
		auto* Instance = Cell->GetLoadedLevel();
		ASSERT_TRUE(Instance);
		auto* West = Instance->FindActorByName("West");
		auto* East = Instance->FindActorByName("East");
		auto* Middle = Instance->FindActorByName("Middle");
		ASSERT_TRUE(West && East && Middle);
		ASSERT_TRUE(West->IsA(ALinkedMarker::StaticClass()) && East->IsA(ALinkedMarker::StaticClass()));
		EXPECT_EQ(static_cast<ALinkedMarker*>(West)->Peer.Get(), East);
		EXPECT_EQ(static_cast<ALinkedMarker*>(West)->WeakPeer.Get(), East);
		EXPECT_EQ(static_cast<ALinkedMarker*>(East)->Peer.Get(), West);
		EXPECT_EQ(Middle->GetRootComponent()->GetAttachParent(), East->GetRootComponent());
	};
	ASSERT_NO_FATAL_FAILURE(Visit(5, true));
	auto* CellSource = Cell->GetWorldAsset().Get();
	ASSERT_TRUE(CellSource);
	EXPECT_TRUE(EnumHasAnyFlags(CellSource->GetPackage()->GetPackageFlags(), EPackageFlags::CookGenerated));
	ASSERT_NO_FATAL_FAILURE(CheckGenerated());
	ASSERT_NO_FATAL_FAILURE(CheckLinks());
	TWeakObjectPtr<AActor> OldWest(Cell->GetLoadedLevel()->FindActorByName("West"));
	TWeakObjectPtr<AActor> OldEast(Cell->GetLoadedLevel()->FindActorByName("East"));
	ASSERT_NO_FATAL_FAILURE(Visit(95, true));
	EXPECT_EQ(OldWest.Get(), Cell->GetLoadedLevel()->FindActorByName("West"));
	ASSERT_NO_FATAL_FAILURE(Visit(95, false, 13.));
	ASSERT_NO_FATAL_FAILURE(Visit(95, true, 12.));
	ASSERT_NO_FATAL_FAILURE(Visit(150, false));
	CollectGarbage(EObjectFlags::Standalone);
	EXPECT_FALSE(OldWest.IsValid());
	EXPECT_FALSE(OldEast.IsValid());
	ASSERT_NO_FATAL_FAILURE(Visit(95, true));
	ASSERT_NO_FATAL_FAILURE(CheckLinks());
	Host->BeginTearingDown();
	Host->FlushLevelStreamingForShutdown();
	Host->EndPlay();
	Host->CleanupWorld();
}
