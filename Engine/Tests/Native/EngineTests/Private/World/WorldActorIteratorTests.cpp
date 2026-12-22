#include "WorldTestSupport.h"

#include "Engine/ActorIterator.h"
#include "DObject/DObjectArray.h"

static_assert(std::forward_iterator<Durin::FActorIterator>);
static_assert(std::ranges::forward_range<Durin::FActorRange>);

TEST(FActorIteratorTests, EmptyWorldAndLevelProduceEmptyRanges)
{
	Durin::DWorld* World = Durin::NewObject<Durin::DWorld>();
	Durin::FActorRange WithoutLevel(World);
	EXPECT_EQ(WithoutLevel.begin(), WithoutLevel.end());
	EXPECT_EQ(WithoutLevel.GetInitialCandidateCount(), 0u);

	ASSERT_TRUE(World->InitWorld());
	Durin::FActorRange EmptyLevel(World);
	EXPECT_EQ(EmptyLevel.begin(), EmptyLevel.end());
	EXPECT_EQ(EmptyLevel.GetInitialCandidateCount(), 0u);
	Durin::MarkObjectHierarchyAsGarbage(World);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FActorIteratorTests, PreservesSnapshotOrderAndFiltersByReflectedClass)
{
	Durin::DWorld* World = CreateWorld();
	Durin::ACameraActor* FirstCamera = World->SpawnActor<Durin::ACameraActor>("FirstCamera");
	Durin::AStaticMeshActor* Mesh = World->SpawnActor<Durin::AStaticMeshActor>("Mesh");
	Durin::ACameraActor* SecondCamera = World->SpawnActor<Durin::ACameraActor>("SecondCamera");
	ASSERT_NE(FirstCamera, nullptr);
	ASSERT_NE(Mesh, nullptr);
	ASSERT_NE(SecondCamera, nullptr);

	std::vector<Durin::AActor*> AllActors;
	for (Durin::AActor* Actor : Durin::FActorRange(World)) AllActors.push_back(Actor);
	EXPECT_EQ(AllActors, (std::vector<Durin::AActor*>{FirstCamera, Mesh, SecondCamera}));

	std::vector<Durin::AActor*> Cameras;
	for (Durin::AActor* Actor : Durin::FActorRange(World, {.ActorClass = Durin::ACameraActor::StaticClass()}))
	{
		Cameras.push_back(Actor);
	}
	EXPECT_EQ(Cameras, (std::vector<Durin::AActor*>{FirstCamera, SecondCamera}));
	Durin::MarkObjectHierarchyAsGarbage(World);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FActorIteratorTests, SpawnDuringIterationIsNotObserved)
{
	Durin::DWorld* World = CreateWorld();
	Durin::AActor* First = World->SpawnActor(Durin::AActor::StaticClass(), "First");
	Durin::AActor* Second = World->SpawnActor(Durin::AActor::StaticClass(), "Second");
	ASSERT_NE(First, nullptr);
	ASSERT_NE(Second, nullptr);
	Durin::FActorRange Actors(World);
	std::vector<Durin::AActor*> Visited;
	Durin::AActor* Spawned = nullptr;

	for (Durin::AActor* Actor : Actors)
	{
		Visited.push_back(Actor);
		if (!Spawned) Spawned = World->SpawnActor(Durin::AActor::StaticClass(), "Spawned");
	}

	ASSERT_NE(Spawned, nullptr);
	EXPECT_EQ(Actors.GetInitialCandidateCount(), 2u);
	EXPECT_EQ(Visited, (std::vector<Durin::AActor*>{First, Second}));
	Durin::MarkObjectHierarchyAsGarbage(World);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FActorIteratorTests, DestroyedCurrentAndNextCandidatesAreNotRepublished)
{
	Durin::DWorld* World = CreateWorld();
	Durin::AActor* First = World->SpawnActor(Durin::AActor::StaticClass(), "First");
	Durin::AActor* Second = World->SpawnActor(Durin::AActor::StaticClass(), "Second");
	Durin::AActor* Third = World->SpawnActor(Durin::AActor::StaticClass(), "Third");
	ASSERT_NE(First, nullptr);
	ASSERT_NE(Second, nullptr);
	ASSERT_NE(Third, nullptr);
	Durin::FActorRange Actors(World);
	auto It = Actors.begin();
	ASSERT_NE(It, Actors.end());
	EXPECT_EQ(*It, First);

	const Durin::FObjectKey FirstKey(First);
	const Durin::FObjectKey SecondKey(Second);
	EXPECT_TRUE(World->DestroyActor(First));
	EXPECT_TRUE(World->DestroyActor(Second));
	EXPECT_EQ(FirstKey.ResolveObjectPtr(), nullptr);
	EXPECT_EQ(Durin::GDObjectArray.Resolve(FirstKey), First);
	Durin::AddToRoot(World);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
	Durin::RemoveFromRoot(World);
	ASSERT_NE(World->SpawnActor(Durin::AActor::StaticClass(), "Replacement"), nullptr);
	EXPECT_EQ(Durin::GDObjectArray.Resolve(FirstKey), nullptr);
	EXPECT_EQ(Durin::GDObjectArray.Resolve(SecondKey), nullptr);
	++It;

	ASSERT_NE(It, Actors.end());
	EXPECT_EQ(*It, Third);
	++It;
	EXPECT_EQ(It, Actors.end());
	Durin::MarkObjectHierarchyAsGarbage(World);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FActorIteratorTests, CleanupInvalidatesCapturedCandidates)
{
	Durin::DWorld* World = CreateWorld();
	ASSERT_NE(World->SpawnActor(Durin::AActor::StaticClass(), "Actor"), nullptr);
	Durin::FActorRange Actors(World);
	auto It = Actors.begin();
	ASSERT_NE(It, Actors.end());
	World->CleanupWorld();

	EXPECT_EQ(It, Actors.end());
	Durin::MarkObjectHierarchyAsGarbage(World);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FActorIteratorTests, CopiedIteratorsOwnStableSharedCandidateState)
{
	Durin::DWorld* World = CreateWorld();
	Durin::AActor* First = World->SpawnActor(Durin::AActor::StaticClass(), "First");
	Durin::AActor* Second = World->SpawnActor(Durin::AActor::StaticClass(), "Second");
	ASSERT_NE(First, nullptr);
	ASSERT_NE(Second, nullptr);
	Durin::FActorRange Actors(World);
	auto FirstIterator = Actors.begin();
	auto Copy = FirstIterator;

	EXPECT_EQ(*FirstIterator, First);
	EXPECT_EQ(*Copy, First);
	++Copy;
	EXPECT_EQ(*FirstIterator, First);
	EXPECT_EQ(*Copy, Second);
	Durin::MarkObjectHierarchyAsGarbage(World);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FActorIteratorTests, GarbageCollectionInvalidatesHandlesWithoutRetainingObjects)
{
	Durin::DWorld* World = CreateWorld();
	ASSERT_NE(World->SpawnActor(Durin::AActor::StaticClass(), "Actor"), nullptr);
	Durin::FActorRange Actors(World);
	auto It = Actors.begin();
	ASSERT_NE(It, Actors.end());

	Durin::MarkObjectHierarchyAsGarbage(World);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);

	EXPECT_EQ(It, Actors.end());
}
