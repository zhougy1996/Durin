#include "EndPlayReasonTestSupport.h"
#include "WorldTestSupport.h"

namespace Durin
{
	IMPLEMENT_CLASS_NO_AUTO_REGISTRATION(FEndPlayTestActor)
	IMPLEMENT_CLASS_NO_AUTO_REGISTRATION(FEndPlayTestComponent)

	auto FEndPlayTestComponent::EndPlay(EEndPlayReason Reason) -> void
	{
		static_cast<FEndPlayTestActor*>(GetOwner())->History->Component.push_back(Reason);
		Super::EndPlay(Reason);
	}

	enum class ETestLifecycleEvent : uint8
	{
		BeginEnter,
		BeginMutation,
		BeginExit,
		Tick,
		EndEnter,
		EndMutation,
		EndExit,
	};

	class FActorLifecycleMutationTestActor : public AActor
	{
	private:
		static auto GetPrivateStaticClass() -> DClass*;

		DECLARE_CLASS(FActorLifecycleMutationTestActor, AActor, FActorLifecycleMutationTestActor::GetPrivateStaticClass)
		DEFINE_DEFAULT_OBJECT_INITIALIZER_CONSTRUCTOR_CALL(FActorLifecycleMutationTestActor)

	public:
		explicit FActorLifecycleMutationTestActor(const FObjectInitializer& ObjectInitializer = FObjectInitializer::Get())
			: Super(ObjectInitializer)
		{
		}

		auto BeginPlay() -> void override
		{
			Publish(ETestLifecycleEvent::BeginEnter);
			Super::BeginPlay();
			Publish(ETestLifecycleEvent::BeginMutation);
			Publish(ETestLifecycleEvent::BeginExit);
		}

		auto Tick(float DeltaSeconds) -> void override
		{
			Super::Tick(DeltaSeconds);
			Publish(ETestLifecycleEvent::Tick);
		}

		auto EndPlay(EEndPlayReason Reason) -> void override
		{
			Publish(ETestLifecycleEvent::EndEnter);
			Publish(ETestLifecycleEvent::EndMutation);
			Super::EndPlay(Reason);
			Publish(ETestLifecycleEvent::EndExit);
		}

		inline static std::function<void(FActorLifecycleMutationTestActor&, ETestLifecycleEvent)> Callback;

	private:
		auto Publish(ETestLifecycleEvent Event) -> void
		{
			if (Callback) Callback(*this, Event);
		}
	};

	class FActorLifecycleMutationTestComponent : public DActorComponent
	{
	private:
		static auto GetPrivateStaticClass() -> DClass*;

		DECLARE_CLASS(FActorLifecycleMutationTestComponent, DActorComponent, FActorLifecycleMutationTestComponent::GetPrivateStaticClass)
		DEFINE_DEFAULT_OBJECT_INITIALIZER_CONSTRUCTOR_CALL(FActorLifecycleMutationTestComponent)

	public:
		explicit FActorLifecycleMutationTestComponent(const FObjectInitializer& ObjectInitializer = FObjectInitializer::Get())
			: Super(ObjectInitializer)
		{
		}

		auto BeginPlay() -> void override
		{
			Publish(ETestLifecycleEvent::BeginEnter);
			Super::BeginPlay();
			Publish(ETestLifecycleEvent::BeginMutation);
			Publish(ETestLifecycleEvent::BeginExit);
		}

		auto EndPlay(EEndPlayReason Reason) -> void override
		{
			Publish(ETestLifecycleEvent::EndEnter);
			Publish(ETestLifecycleEvent::EndMutation);
			Super::EndPlay(Reason);
			Publish(ETestLifecycleEvent::EndExit);
		}

		inline static std::function<void(FActorLifecycleMutationTestComponent&, ETestLifecycleEvent)> Callback;

	private:
		auto Publish(ETestLifecycleEvent Event) -> void
		{
			if (Callback) Callback(*this, Event);
		}
	};

	IMPLEMENT_CLASS_NO_AUTO_REGISTRATION(FActorLifecycleMutationTestActor)
	IMPLEMENT_CLASS_NO_AUTO_REGISTRATION(FActorLifecycleMutationTestComponent)
} // namespace Durin

namespace
{
	using Durin::ETestLifecycleEvent;
	using Durin::FActorLifecycleMutationTestActor;
	using Durin::FActorLifecycleMutationTestComponent;

	struct FMutationCallbackScope
	{
		~FMutationCallbackScope()
		{
			FActorLifecycleMutationTestActor::Callback = {};
			FActorLifecycleMutationTestComponent::Callback = {};
		}
	};

	auto SpawnMutationActor(Durin::DWorld* World, std::string_view Name) -> FActorLifecycleMutationTestActor*
	{
		return static_cast<FActorLifecycleMutationTestActor*>(
			World->SpawnActor(FActorLifecycleMutationTestActor::StaticClass(), Durin::FName(Name)));
	}

	auto AddMutationComponent(Durin::AActor* Actor, std::string_view Name) -> FActorLifecycleMutationTestComponent*
	{
		return static_cast<FActorLifecycleMutationTestComponent*>(
			Actor->AddInstanceComponent(FActorLifecycleMutationTestComponent::StaticClass(), Durin::FName(Name)));
	}

	auto EventName(const Durin::DObject& Object, ETestLifecycleEvent Event) -> std::string
	{
		std::string Suffix;
		switch (Event)
		{
		case ETestLifecycleEvent::BeginEnter: Suffix = "BeginEnter"; break;
		case ETestLifecycleEvent::BeginMutation: Suffix = "BeginMutation"; break;
		case ETestLifecycleEvent::BeginExit: Suffix = "BeginExit"; break;
		case ETestLifecycleEvent::Tick: Suffix = "Tick"; break;
		case ETestLifecycleEvent::EndEnter: Suffix = "EndEnter"; break;
		case ETestLifecycleEvent::EndMutation: Suffix = "EndMutation"; break;
		case ETestLifecycleEvent::EndExit: Suffix = "EndExit"; break;
		}
		return std::format("{}.{}", Object.GetFName().ToString(), Suffix);
	}

	auto RetainActorCapacity(Durin::DWorld* World) -> void
	{
		std::vector<Durin::TObjectPtr<Durin::AActor>> Padding;
		for (uint32 Index = 0; Index < 8; ++Index)
		{
			Padding.emplace_back(SpawnMutationActor(World, std::format("Padding{}", Index)));
		}
		for (const Durin::TObjectPtr<Durin::AActor>& Actor : Padding)
		{
			ASSERT_TRUE(World->DestroyActor(Actor.Get()));
		}
	}

	auto RetainComponentCapacity(Durin::AActor* Actor) -> void
	{
		std::vector<Durin::TObjectPtr<Durin::DActorComponent>> Padding;
		for (uint32 Index = 0; Index < 8; ++Index)
		{
			Padding.emplace_back(AddMutationComponent(Actor, std::format("Padding{}", Index)));
		}
		for (const Durin::TObjectPtr<Durin::DActorComponent>& Component : Padding)
		{
			ASSERT_TRUE(Actor->DestroyInstanceComponent(Component.Get()));
		}
	}
} // namespace

TEST(FWorldLifecycleMutationTests, BeginPlaySpawnUsesTheSpawnPathExactlyOnce)
{
	FMutationCallbackScope CallbackScope;
	Durin::DWorld* World = CreateWorld();
	FActorLifecycleMutationTestActor* Spawner = SpawnMutationActor(World, "Spawner");
	ASSERT_NE(Spawner, nullptr);
	RetainActorCapacity(World);
	std::vector<std::string> Events;
	FActorLifecycleMutationTestActor* Spawned = nullptr;
	FActorLifecycleMutationTestActor::Callback =
		[&](FActorLifecycleMutationTestActor& Actor, ETestLifecycleEvent Event)
		{
			Events.push_back(EventName(Actor, Event));
			if (&Actor == Spawner && Event == ETestLifecycleEvent::BeginMutation)
			{
				Spawned = SpawnMutationActor(World, "Spawned");
			}
		};

	World->BeginPlay({});

	ASSERT_NE(Spawned, nullptr);
	EXPECT_TRUE(Spawned->HasBegunPlay());
	EXPECT_EQ(std::ranges::count(Events, "Spawner.BeginEnter"), 1);
	EXPECT_EQ(std::ranges::count(Events, "Spawned.BeginEnter"), 1);
	Durin::MarkObjectHierarchyAsGarbage(World);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FWorldLifecycleMutationTests, BeginPlaySkipsAnActorDestroyedBeforeItsTurn)
{
	FMutationCallbackScope CallbackScope;
	Durin::DWorld* World = CreateWorld();
	FActorLifecycleMutationTestActor* Destroyer = SpawnMutationActor(World, "Destroyer");
	FActorLifecycleMutationTestActor* Target = SpawnMutationActor(World, "Target");
	ASSERT_NE(Destroyer, nullptr);
	ASSERT_NE(Target, nullptr);
	RetainActorCapacity(World);
	std::vector<std::string> Events;
	FActorLifecycleMutationTestActor::Callback =
		[&](FActorLifecycleMutationTestActor& Actor, ETestLifecycleEvent Event)
		{
			Events.push_back(EventName(Actor, Event));
			if (&Actor == Destroyer && Event == ETestLifecycleEvent::BeginMutation)
			{
				EXPECT_TRUE(World->DestroyActor(Target));
			}
		};

	World->BeginPlay({});

	EXPECT_EQ(std::ranges::count(Events, "Target.BeginEnter"), 0);
	EXPECT_FALSE(World->ContainsActor(Target));
	Durin::MarkObjectHierarchyAsGarbage(World);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FWorldLifecycleMutationTests, DeferredWorldStopPreservesFirstReasonThroughBeginPlay)
{
	using namespace Durin;
	FMutationCallbackScope CallbackScope;
	auto* World = CreateWorld();
	auto* Observer = World->SpawnActor<FEndPlayTestActor>();
	ASSERT_NE(Observer, nullptr);
	ASSERT_NE(SpawnMutationActor(World, "Stopper"), nullptr);
	FActorLifecycleMutationTestActor::Callback = [&](auto&, ETestLifecycleEvent Event) {
		if (Event == ETestLifecycleEvent::BeginMutation)
		{
			World->EndPlay(EEndPlayReason::EndPlayInEditor);
			World->EndPlay(EEndPlayReason::Quit);
		}
	};
	World->BeginPlay();
	EXPECT_EQ(Observer->History->Actor, std::vector{EEndPlayReason::EndPlayInEditor});
	EXPECT_EQ(Observer->History->Component, Observer->History->Actor);
	FActorLifecycleMutationTestActor::Callback = {};
	World->BeginPlay();
	World->EndPlay();
	EXPECT_EQ(Observer->History->Actor, (std::vector{EEndPlayReason::EndPlayInEditor, EEndPlayReason::Quit}));
	EXPECT_EQ(Observer->History->Component, Observer->History->Actor);
	MarkObjectHierarchyAsGarbage(World);
	CollectGarbage(EObjectFlags::Standalone);
}

TEST(FWorldLifecycleMutationTests, OwnerRetirementKeepsResourcesThroughEndPlay)
{
	using namespace Durin;
	FMutationCallbackScope CallbackScope;
	auto* World = CreateWorld();
	auto* Level = World->GetPersistentLevel();
	auto* Observer = World->SpawnActor<FEndPlayTestActor>();
	ASSERT_NE(Observer, nullptr);
	auto History = Observer->History;
	ASSERT_NE(SpawnMutationActor(World, "EndProbe"), nullptr);
	ASSERT_TRUE(World->BeginPlay());
	int Ends = 0;
	FActorLifecycleMutationTestActor::Callback = [&](auto&, ETestLifecycleEvent Event) {
		if (Event != ETestLifecycleEvent::EndMutation) return;
		++Ends;
		EXPECT_TRUE(World->IsShutdownRequested());
		EXPECT_TRUE(World->AreSubsystemsInitialized());
		EXPECT_EQ(Level->GetWorld(), World);
		EXPECT_EQ(World->GetPlayState(), EWorldPlayState::EndingPlay);
	};
	World->BeginTearingDown();
	EXPECT_TRUE(World->HasBegunPlay());
	EXPECT_EQ(World->SpawnActor<AActor>(), nullptr);
	World->EndPlay(EEndPlayReason::LevelTransition);
	EXPECT_TRUE(World->AreSubsystemsInitialized());
	EXPECT_EQ(Level->GetWorld(), World);
	EXPECT_FALSE(World->BeginPlay());
	World->CleanupWorld();
	World->CleanupWorld();
	EXPECT_EQ(Ends, 1);
	EXPECT_EQ(History->Actor, std::vector{EEndPlayReason::LevelTransition});
	EXPECT_EQ(History->Component, History->Actor);
	EXPECT_FALSE(World->AreSubsystemsInitialized());
	EXPECT_EQ(Level->GetWorld(), nullptr);
	MarkObjectHierarchyAsGarbage(World);
	CollectGarbage(EObjectFlags::Standalone);
}

TEST(FWorldLifecycleMutationTests, ExplicitCleanupDuringEndPlayWaitsForAllActors)
{
	using namespace Durin;
	FMutationCallbackScope CallbackScope;
	auto* World = CreateWorld();
	auto* Observer = World->SpawnActor<FEndPlayTestActor>();
	ASSERT_NE(Observer, nullptr);
	auto History = Observer->History;
	ASSERT_NE(SpawnMutationActor(World, "Stopper"), nullptr);
	ASSERT_TRUE(World->BeginPlay());
	FActorLifecycleMutationTestActor::Callback = [&](auto&, ETestLifecycleEvent Event) {
		if (Event != ETestLifecycleEvent::EndMutation) return;
		World->CleanupWorld();
		World->CleanupWorld();
		EXPECT_TRUE(World->IsShutdownRequested());
		EXPECT_TRUE(World->AreSubsystemsInitialized());
		EXPECT_TRUE(History->Actor.empty());
	};
	World->EndPlay(EEndPlayReason::EndPlayInEditor);
	EXPECT_EQ(History->Actor, std::vector{EEndPlayReason::EndPlayInEditor});
	EXPECT_EQ(History->Component, History->Actor);
	EXPECT_FALSE(World->AreSubsystemsInitialized());
	EXPECT_FALSE(World->IsPersistentLevelActive());
	MarkObjectHierarchyAsGarbage(World);
	CollectGarbage(EObjectFlags::Standalone);
}

TEST(FWorldLifecycleMutationTests, EndPlayFaultsDrainSiblingsAndAllowReplay)
{
	using namespace Durin;
	FMutationCallbackScope CallbackScope;
	auto* World = CreateWorld();
	auto* Observer = World->SpawnActor<FEndPlayTestActor>();
	auto* Fault = SpawnMutationActor(World, "Fault");
	ASSERT_NE(Observer, nullptr);
	ASSERT_NE(Fault, nullptr);
	auto* Sibling = AddMutationComponent(Fault, "Sibling");
	auto* Throwing = AddMutationComponent(Fault, "Throwing");
	ASSERT_NE(Sibling, nullptr);
	ASSERT_NE(Throwing, nullptr);
	int Components = 0;
	FActorLifecycleMutationTestActor::Callback = [&](auto&, ETestLifecycleEvent Event) {
		if (Event == ETestLifecycleEvent::EndMutation && !Components)
			throw std::runtime_error("Actor failed before Super");
	};
	FActorLifecycleMutationTestComponent::Callback = [&](auto& Component, ETestLifecycleEvent Event) {
		if (Event != ETestLifecycleEvent::EndMutation) return;
		++Components;
		if (&Component == Throwing) throw std::runtime_error("Component exit fault");
	};
	for (int Pass = 1; Pass <= 2; ++Pass)
	{
		ASSERT_TRUE(World->BeginPlay());
		EXPECT_NO_THROW(World->EndPlay());
		EXPECT_EQ(Components, Pass * 2);
		EXPECT_EQ(Observer->History->Actor.size(), Pass);
		EXPECT_EQ(Observer->History->Component, Observer->History->Actor);
		EXPECT_FALSE(Sibling->HasBegunPlay());
		EXPECT_FALSE(Throwing->HasBegunPlay());
		EXPECT_FALSE(Fault->HasBegunPlay());
		EXPECT_EQ(World->GetPlayState(), EWorldPlayState::Stopped);
	}
	World->CleanupWorld();
	MarkObjectHierarchyAsGarbage(World);
	CollectGarbage(EObjectFlags::Standalone);
}

TEST(FWorldLifecycleMutationTests, DeferredAndGarbageCollectionExitContainEndPlayFaults)
{
	using namespace Durin;
	for (bool Deferred : {true, false})
	{
		auto* World = CreateWorld();
		auto* Fault = World->SpawnActor<FEndPlayTestActor>();
		ASSERT_NE(Fault, nullptr);
		auto History = Fault->History;
		Fault->AfterEndPlay = [] { throw 42; };
		ASSERT_TRUE(World->BeginPlay());
		if (Deferred)
		{
			World->GetTimerManager().SetTimerForNextTick([&] {
				World->EndPlay(EEndPlayReason::EndPlayInEditor);
				World->CleanupWorld();
				EXPECT_TRUE(World->HasBegunPlay());
			});
			EXPECT_NO_THROW(World->Tick({}));
			EXPECT_FALSE(World->AreSubsystemsInitialized());
			EXPECT_EQ(World->GetPlayState(), EWorldPlayState::Stopped);
		}
		MarkObjectHierarchyAsGarbage(World);
		EXPECT_NO_THROW(CollectGarbage(EObjectFlags::Standalone));
		EXPECT_EQ(History->Actor, std::vector{Deferred ? EEndPlayReason::EndPlayInEditor : EEndPlayReason::Quit});
		EXPECT_EQ(History->Component, History->Actor);
	}
}

TEST(FWorldLifecycleMutationTests, MapTravelAndShutdownRouteTheWorldReason)
{
	using namespace Durin;
	auto* World = CreateWorld();
	auto* Actor = World->SpawnActor<FEndPlayTestActor>();
	ASSERT_NE(Actor, nullptr);
	auto First = Actor->History;
	World->BeginPlay();
	World->EndPlay(EEndPlayReason::LevelTransition);
	EXPECT_EQ(First->Actor, std::vector{EEndPlayReason::LevelTransition});
	EXPECT_EQ(First->Component, First->Actor);
	World->BeginPlay();
	auto* Next = World->SpawnActor<FEndPlayTestActor>();
	ASSERT_NE(Next, nullptr);
	auto Second = Next->History;
	World->CleanupWorld();
	EXPECT_EQ(Second->Actor, std::vector{EEndPlayReason::Quit});
	EXPECT_EQ(Second->Component, Second->Actor);
	MarkObjectHierarchyAsGarbage(World);
	CollectGarbage(EObjectFlags::Standalone);
}

TEST(FWorldLifecycleMutationTests, BeginPlaySelfDestructionCompletesAfterTheCallbackUnwinds)
{
	FMutationCallbackScope CallbackScope;
	Durin::DWorld* World = CreateWorld();
	FActorLifecycleMutationTestActor* Actor = SpawnMutationActor(World, "Self");
	ASSERT_NE(Actor, nullptr);
	std::vector<std::string> Events;
	FActorLifecycleMutationTestActor::Callback =
		[&](FActorLifecycleMutationTestActor& Candidate, ETestLifecycleEvent Event)
		{
			Events.push_back(EventName(Candidate, Event));
			if (&Candidate == Actor && Event == ETestLifecycleEvent::BeginMutation)
			{
				EXPECT_TRUE(World->DestroyActor(Actor));
			}
		};

	World->BeginPlay({});

	EXPECT_EQ(Events, (std::vector<std::string>{
		"Self.BeginEnter",
		"Self.BeginMutation",
		"Self.BeginExit",
		"Self.EndEnter",
		"Self.EndMutation",
		"Self.EndExit",
	}));
	EXPECT_FALSE(World->ContainsActor(Actor));
	Durin::MarkObjectHierarchyAsGarbage(World);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FWorldLifecycleMutationTests, EndPlayRejectsSpawnBeforeAllocation)
{
	FMutationCallbackScope CallbackScope;
	Durin::DWorld* World = CreateWorld();
	FActorLifecycleMutationTestActor* Actor = SpawnMutationActor(World, "Actor");
	ASSERT_NE(Actor, nullptr);
	World->BeginPlay({});
	const size_t ActorCountBeforeEndPlay = World->GetActors().size();
	FActorLifecycleMutationTestActor* SpawnResult = Actor;
	FActorLifecycleMutationTestActor::Callback =
		[&](FActorLifecycleMutationTestActor& Candidate, ETestLifecycleEvent Event)
		{
			if (&Candidate == Actor && Event == ETestLifecycleEvent::EndMutation)
			{
				SpawnResult = SpawnMutationActor(World, "Rejected");
			}
		};

	World->EndPlay();

	EXPECT_EQ(SpawnResult, nullptr);
	EXPECT_EQ(World->GetActors().size(), ActorCountBeforeEndPlay);
	EXPECT_EQ(World->FindActorByName("Rejected"), nullptr);
	Durin::MarkObjectHierarchyAsGarbage(World);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FWorldLifecycleMutationTests, EndPlayNeverBeginsAnActorRequestedByACallback)
{
	FMutationCallbackScope CallbackScope;
	Durin::DWorld* World = CreateWorld();
	FActorLifecycleMutationTestActor* Actor = SpawnMutationActor(World, "Actor");
	ASSERT_NE(Actor, nullptr);
	World->BeginPlay({});
	bool bObservedWorldPlaying = true;
	FActorLifecycleMutationTestActor* SpawnResult = nullptr;
	FActorLifecycleMutationTestActor::Callback =
		[&](FActorLifecycleMutationTestActor& Candidate, ETestLifecycleEvent Event)
		{
			if (&Candidate == Actor && Event == ETestLifecycleEvent::EndMutation)
			{
				bObservedWorldPlaying = World->HasBegunPlay();
				SpawnResult = SpawnMutationActor(World, "Requested");
			}
		};

	World->EndPlay();

	EXPECT_FALSE(bObservedWorldPlaying);
	EXPECT_TRUE(!SpawnResult || !SpawnResult->HasBegunPlay());
	Durin::MarkObjectHierarchyAsGarbage(World);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FWorldLifecycleMutationTests, EndPlaySkipsASiblingDestroyedBeforeItsTurn)
{
	FMutationCallbackScope CallbackScope;
	Durin::DWorld* World = CreateWorld();
	FActorLifecycleMutationTestActor* Target = SpawnMutationActor(World, "Target");
	FActorLifecycleMutationTestActor* Destroyer = SpawnMutationActor(World, "Destroyer");
	ASSERT_NE(Target, nullptr);
	ASSERT_NE(Destroyer, nullptr);
	RetainActorCapacity(World);
	World->BeginPlay({});
	std::vector<std::string> Events;
	uint32 DestroyRequests = 0;
	bool bDestroyResult = false;
	FActorLifecycleMutationTestActor::Callback =
		[&](FActorLifecycleMutationTestActor& Actor, ETestLifecycleEvent Event)
		{
			Events.push_back(EventName(Actor, Event));
			if (&Actor == Destroyer && Event == ETestLifecycleEvent::EndMutation)
			{
				++DestroyRequests;
				bDestroyResult = World->DestroyActor(Target);
			}
		};

	World->EndPlay();

	EXPECT_EQ(DestroyRequests, 1u);
	EXPECT_TRUE(bDestroyResult);
	EXPECT_EQ(std::ranges::count(Events, "Target.EndEnter"), 1);
	EXPECT_FALSE(World->ContainsActor(Target));
	Durin::MarkObjectHierarchyAsGarbage(World);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FWorldLifecycleMutationTests, EndPlaySelfDestructionIsIdempotent)
{
	FMutationCallbackScope CallbackScope;
	Durin::DWorld* World = CreateWorld();
	FActorLifecycleMutationTestActor* Actor = SpawnMutationActor(World, "Self");
	ASSERT_NE(Actor, nullptr);
	World->BeginPlay({});
	std::vector<std::string> Events;
	FActorLifecycleMutationTestActor::Callback =
		[&](FActorLifecycleMutationTestActor& Candidate, ETestLifecycleEvent Event)
		{
			Events.push_back(EventName(Candidate, Event));
			if (&Candidate == Actor && Event == ETestLifecycleEvent::EndMutation)
			{
				EXPECT_TRUE(World->DestroyActor(Actor));
			}
		};

	World->EndPlay();

	EXPECT_EQ(std::ranges::count(Events, "Self.EndEnter"), 1);
	EXPECT_EQ(std::ranges::count(Events, "Self.EndExit"), 1);
	EXPECT_FALSE(World->ContainsActor(Actor));
	Durin::MarkObjectHierarchyAsGarbage(World);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FWorldLifecycleMutationTests, RepeatedWorldLifecycleCallsAreIdempotent)
{
	FMutationCallbackScope CallbackScope;
	Durin::DWorld* World = CreateWorld();
	ASSERT_NE(SpawnMutationActor(World, "Actor"), nullptr);
	std::vector<std::string> Events;
	FActorLifecycleMutationTestActor::Callback =
		[&](FActorLifecycleMutationTestActor& Actor, ETestLifecycleEvent Event)
		{
			Events.push_back(EventName(Actor, Event));
			if (Event == ETestLifecycleEvent::BeginMutation) World->BeginPlay({});
			if (Event == ETestLifecycleEvent::EndMutation) World->EndPlay();
		};

	World->BeginPlay({});
	World->BeginPlay({});
	World->EndPlay();
	World->EndPlay();

	EXPECT_EQ(std::ranges::count(Events, "Actor.BeginEnter"), 1);
	EXPECT_EQ(std::ranges::count(Events, "Actor.EndEnter"), 1);
	Durin::MarkObjectHierarchyAsGarbage(World);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FWorldLifecycleMutationTests, EndPlayRejectsDetachAndCompletesBatch)
{
	FMutationCallbackScope CallbackScope;
	Durin::DWorld* World = CreateWorld();
	FActorLifecycleMutationTestActor* Stale = SpawnMutationActor(World, "Stale");
	FActorLifecycleMutationTestActor* Switcher = SpawnMutationActor(World, "Switcher");
	ASSERT_NE(Stale, nullptr);
	ASSERT_NE(Switcher, nullptr);
	World->BeginPlay({});
	std::vector<std::string> Events;
	FActorLifecycleMutationTestActor::Callback =
		[&](FActorLifecycleMutationTestActor& Actor, ETestLifecycleEvent Event)
		{
			Events.push_back(EventName(Actor, Event));
			if (&Actor == Switcher && Event == ETestLifecycleEvent::EndMutation)
			{
				EXPECT_FALSE(World->DeactivatePersistentLevel());
			}
		};

	World->EndPlay();
	EXPECT_TRUE(World->ContainsActor(Stale));
	EXPECT_EQ(std::ranges::count(Events, "Stale.EndEnter"), 1);
	Durin::MarkObjectHierarchyAsGarbage(World);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FWorldLifecycleMutationTests, DestroyActorIsIdempotentBeforeAndAfterPlay)
{
	FMutationCallbackScope CallbackScope;
	Durin::DWorld* World = CreateWorld();
	FActorLifecycleMutationTestActor* NotBegun = SpawnMutationActor(World, "NotBegun");
	FActorLifecycleMutationTestActor* Playing = SpawnMutationActor(World, "Playing");
	ASSERT_NE(NotBegun, nullptr);
	ASSERT_NE(Playing, nullptr);
	std::vector<std::string> Events;
	FActorLifecycleMutationTestActor::Callback =
		[&](FActorLifecycleMutationTestActor& Actor, ETestLifecycleEvent Event)
		{
			Events.push_back(EventName(Actor, Event));
		};

	EXPECT_TRUE(World->DestroyActor(NotBegun));
	EXPECT_TRUE(World->DestroyActor(NotBegun));
	EXPECT_EQ(std::ranges::count(Events, "NotBegun.EndEnter"), 0);

	World->BeginPlay({});
	EXPECT_TRUE(World->DestroyActor(Playing));
	EXPECT_TRUE(World->DestroyActor(Playing));
	EXPECT_EQ(std::ranges::count(Events, "Playing.EndEnter"), 1);
	EXPECT_FALSE(World->ContainsActor(NotBegun));
	EXPECT_FALSE(World->ContainsActor(Playing));
	Durin::MarkObjectHierarchyAsGarbage(World);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FWorldLifecycleMutationTests, BeginPlayStopRequestPreventsLaterActorAdmission)
{
	FMutationCallbackScope CallbackScope;
	Durin::DWorld* World = CreateWorld();
	FActorLifecycleMutationTestActor* Switcher = SpawnMutationActor(World, "Switcher");
	FActorLifecycleMutationTestActor* Stale = SpawnMutationActor(World, "Stale");
	ASSERT_NE(Switcher, nullptr);
	ASSERT_NE(Stale, nullptr);
	std::vector<std::string> Events;
	FActorLifecycleMutationTestActor::Callback =
		[&](FActorLifecycleMutationTestActor& Actor, ETestLifecycleEvent Event)
		{
			Events.push_back(EventName(Actor, Event));
			if (&Actor == Switcher && Event == ETestLifecycleEvent::BeginMutation)
			{
				World->EndPlay();
			}
		};

	World->BeginPlay({});
	EXPECT_EQ(World->GetPlayState(), Durin::EWorldPlayState::Stopped);
	EXPECT_TRUE(World->ContainsActor(Stale));
	EXPECT_EQ(std::ranges::count(Events, "Stale.BeginEnter"), 0);
	Durin::MarkObjectHierarchyAsGarbage(World);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FWorldLifecycleMutationTests, BeginPlayStopsWhenACallbackEndsTheWorld)
{
	FMutationCallbackScope CallbackScope;
	Durin::DWorld* World = CreateWorld();
	FActorLifecycleMutationTestActor* Stopper = SpawnMutationActor(World, "Stopper");
	FActorLifecycleMutationTestActor* Stale = SpawnMutationActor(World, "Stale");
	ASSERT_NE(Stopper, nullptr);
	ASSERT_NE(Stale, nullptr);
	FActorLifecycleMutationTestActor::Callback =
		[&](FActorLifecycleMutationTestActor& Actor, ETestLifecycleEvent Event)
		{
			if (&Actor == Stopper && Event == ETestLifecycleEvent::BeginMutation) World->EndPlay();
		};

	World->BeginPlay({});

	EXPECT_FALSE(World->HasBegunPlay());
	EXPECT_EQ(std::ranges::count_if(
		World->GetActors(),
		[](const Durin::TObjectPtr<Durin::AActor>& Actor) { return Actor && Actor->HasBegunPlay(); }), 0);
	Durin::MarkObjectHierarchyAsGarbage(World);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FWorldLifecycleMutationTests, DirectLevelDeactivationIsRejectedWhilePlaying)
{
	Durin::DWorld* World = CreateWorld();
	Durin::DLevel* Original = World->GetCurrentLevel();
	World->BeginPlay({});
	ASSERT_EQ(World->GetPlayState(), Durin::EWorldPlayState::Playing);

	EXPECT_FALSE(World->DeactivatePersistentLevel());
	EXPECT_EQ(World->GetCurrentLevel(), Original);
	EXPECT_TRUE(World->HasBegunPlay());
	World->EndPlay();
	Durin::MarkObjectHierarchyAsGarbage(World);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FComponentLifecycleMutationTests, BeginPlayAdditionUsesTheAddPathExactlyOnce)
{
	FMutationCallbackScope CallbackScope;
	Durin::DWorld* World = CreateWorld();
	Durin::AActor* Actor = World->SpawnActor(Durin::AActor::StaticClass(), "Actor");
	FActorLifecycleMutationTestComponent* Adder = AddMutationComponent(Actor, "Adder");
	ASSERT_NE(Actor, nullptr);
	ASSERT_NE(Adder, nullptr);
	RetainComponentCapacity(Actor);
	std::vector<std::string> Events;
	FActorLifecycleMutationTestComponent* Added = nullptr;
	FActorLifecycleMutationTestComponent::Callback =
		[&](FActorLifecycleMutationTestComponent& Component, ETestLifecycleEvent Event)
		{
			Events.push_back(EventName(Component, Event));
			if (&Component == Adder && Event == ETestLifecycleEvent::BeginMutation)
			{
				Added = AddMutationComponent(Actor, "Added");
			}
		};

	World->BeginPlay({});

	ASSERT_NE(Added, nullptr);
	EXPECT_TRUE(Added->HasBegunPlay());
	EXPECT_EQ(std::ranges::count(Events, "Added.BeginEnter"), 1);
	Durin::MarkObjectHierarchyAsGarbage(World);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FComponentLifecycleMutationTests, BeginPlaySkipsAComponentDestroyedBeforeItsTurn)
{
	FMutationCallbackScope CallbackScope;
	Durin::DWorld* World = CreateWorld();
	Durin::AActor* Actor = World->SpawnActor(Durin::AActor::StaticClass(), "Actor");
	FActorLifecycleMutationTestComponent* Destroyer = AddMutationComponent(Actor, "Destroyer");
	FActorLifecycleMutationTestComponent* Target = AddMutationComponent(Actor, "Target");
	ASSERT_NE(Actor, nullptr);
	ASSERT_NE(Destroyer, nullptr);
	ASSERT_NE(Target, nullptr);
	RetainComponentCapacity(Actor);
	std::vector<std::string> Events;
	FActorLifecycleMutationTestComponent::Callback =
		[&](FActorLifecycleMutationTestComponent& Component, ETestLifecycleEvent Event)
		{
			Events.push_back(EventName(Component, Event));
			if (&Component == Destroyer && Event == ETestLifecycleEvent::BeginMutation)
			{
				EXPECT_TRUE(Actor->DestroyInstanceComponent(Target));
			}
		};

	World->BeginPlay({});

	EXPECT_EQ(std::ranges::count(Events, "Target.BeginEnter"), 0);
	EXPECT_FALSE(Actor->IsInstanceComponent(Target));
	Durin::MarkObjectHierarchyAsGarbage(World);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FComponentLifecycleMutationTests, BeginPlaySelfDestructionCompletesAfterTheCallbackUnwinds)
{
	FMutationCallbackScope CallbackScope;
	Durin::DWorld* World = CreateWorld();
	Durin::AActor* Actor = World->SpawnActor(Durin::AActor::StaticClass(), "Actor");
	FActorLifecycleMutationTestComponent* Component = AddMutationComponent(Actor, "Self");
	ASSERT_NE(Actor, nullptr);
	ASSERT_NE(Component, nullptr);
	std::vector<std::string> Events;
	FActorLifecycleMutationTestComponent::Callback =
		[&](FActorLifecycleMutationTestComponent& Candidate, ETestLifecycleEvent Event)
		{
			Events.push_back(EventName(Candidate, Event));
			if (&Candidate == Component && Event == ETestLifecycleEvent::BeginMutation)
			{
				EXPECT_TRUE(Actor->DestroyInstanceComponent(Component));
			}
		};

	World->BeginPlay({});

	EXPECT_EQ(Events, (std::vector<std::string>{
		"Self.BeginEnter",
		"Self.BeginMutation",
		"Self.BeginExit",
		"Self.EndEnter",
		"Self.EndMutation",
		"Self.EndExit",
	}));
	EXPECT_FALSE(Actor->IsInstanceComponent(Component));
	Durin::MarkObjectHierarchyAsGarbage(World);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FComponentLifecycleMutationTests, EndPlayAdditionDoesNotBegin)
{
	FMutationCallbackScope CallbackScope;
	Durin::DWorld* World = CreateWorld();
	Durin::AActor* Actor = World->SpawnActor(Durin::AActor::StaticClass(), "Actor");
	FActorLifecycleMutationTestComponent* Adder = AddMutationComponent(Actor, "Adder");
	ASSERT_NE(Actor, nullptr);
	ASSERT_NE(Adder, nullptr);
	World->BeginPlay({});
	FActorLifecycleMutationTestComponent* Added = nullptr;
	FActorLifecycleMutationTestComponent::Callback =
		[&](FActorLifecycleMutationTestComponent& Component, ETestLifecycleEvent Event)
		{
			if (&Component == Adder && Event == ETestLifecycleEvent::EndMutation)
			{
				Added = AddMutationComponent(Actor, "Added");
			}
		};

	World->EndPlay();

	ASSERT_NE(Added, nullptr);
	EXPECT_FALSE(Added->HasBegunPlay());
	Durin::MarkObjectHierarchyAsGarbage(World);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FComponentLifecycleMutationTests, EndPlaySiblingDestructionIsExactlyOnce)
{
	FMutationCallbackScope CallbackScope;
	Durin::DWorld* World = CreateWorld();
	Durin::AActor* Actor = World->SpawnActor(Durin::AActor::StaticClass(), "Actor");
	FActorLifecycleMutationTestComponent* Target = AddMutationComponent(Actor, "Target");
	FActorLifecycleMutationTestComponent* Destroyer = AddMutationComponent(Actor, "Destroyer");
	ASSERT_NE(Actor, nullptr);
	ASSERT_NE(Target, nullptr);
	ASSERT_NE(Destroyer, nullptr);
	RetainComponentCapacity(Actor);
	World->BeginPlay({});
	std::vector<std::string> Events;
	FActorLifecycleMutationTestComponent::Callback =
		[&](FActorLifecycleMutationTestComponent& Component, ETestLifecycleEvent Event)
		{
			Events.push_back(EventName(Component, Event));
			if (&Component == Destroyer && Event == ETestLifecycleEvent::EndMutation)
			{
				EXPECT_TRUE(Actor->DestroyInstanceComponent(Target));
			}
		};

	World->EndPlay();

	EXPECT_EQ(std::ranges::count(Events, "Target.EndEnter"), 1);
	EXPECT_FALSE(Actor->IsInstanceComponent(Target));
	Durin::MarkObjectHierarchyAsGarbage(World);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FComponentLifecycleMutationTests, EndPlaySelfDestructionIsIdempotent)
{
	FMutationCallbackScope CallbackScope;
	Durin::DWorld* World = CreateWorld();
	Durin::AActor* Actor = World->SpawnActor(Durin::AActor::StaticClass(), "Actor");
	FActorLifecycleMutationTestComponent* Component = AddMutationComponent(Actor, "Self");
	ASSERT_NE(Actor, nullptr);
	ASSERT_NE(Component, nullptr);
	World->BeginPlay({});
	std::vector<std::string> Events;
	FActorLifecycleMutationTestComponent::Callback =
		[&](FActorLifecycleMutationTestComponent& Candidate, ETestLifecycleEvent Event)
		{
			Events.push_back(EventName(Candidate, Event));
			if (&Candidate == Component && Event == ETestLifecycleEvent::EndMutation)
			{
				EXPECT_TRUE(Actor->DestroyInstanceComponent(Component));
			}
		};

	World->EndPlay();

	EXPECT_EQ(std::ranges::count(Events, "Self.EndEnter"), 1);
	EXPECT_EQ(std::ranges::count(Events, "Self.EndExit"), 1);
	EXPECT_FALSE(Actor->IsInstanceComponent(Component));
	Durin::MarkObjectHierarchyAsGarbage(World);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}
