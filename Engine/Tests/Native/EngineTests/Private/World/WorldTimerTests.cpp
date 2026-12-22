#include "WorldTestSupport.h"
#include "DObject/DObjectArray.h"

namespace Durin
{
	// Captures the public gameplay delta and schedules work from a real PostPhysics callback.
	class FTimerTestActor : public AActor
	{
		static auto GetPrivateStaticClass() -> DClass*;
		DECLARE_CLASS(FTimerTestActor, AActor, FTimerTestActor::GetPrivateStaticClass)
		DEFINE_DEFAULT_OBJECT_INITIALIZER_CONSTRUCTOR_CALL(FTimerTestActor)
	public:
		explicit FTimerTestActor(const FObjectInitializer& Initializer = FObjectInitializer::Get()) : Super(Initializer)
		{
			SetActorTickEnabled(true);
			PrimaryActorTick.SetTickGroup(ETickingGroup::PostPhysics);
		}
		auto Tick(float DeltaSeconds) -> void override { if (Callback) Callback(DeltaSeconds); }
		auto BeginPlay() -> void override { Super::BeginPlay(); if (OnBegin) OnBegin(); }
		std::function<void(float)> Callback;
		std::function<void()> OnBegin;
	};
	IMPLEMENT_CLASS_NO_AUTO_REGISTRATION(FTimerTestActor)
}

namespace
{
	class FWorldTimerTests : public testing::Test
	{
	protected:
		Durin::DWorld* World = nullptr;
		auto SetUp() -> void override
		{
			World = CreateWorld();
			EXPECT_TRUE(World->TryStartPlay());
			ASSERT_EQ(World->GetPlayState(), Durin::EWorldPlayState::Playing);
		}
		auto TearDown() -> void override
		{
			World->EndPlay();
			World->CleanupWorld();
			Durin::MarkObjectHierarchyAsGarbage(World);
			Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
		}
		auto Tick(float Delta = 0.0f) -> void { World->Tick({.DeltaSeconds = Delta}); }
	};
}

TEST_F(FWorldTimerTests, UniqueCapturesSurviveRepeatsAndReleaseOnClear)
{
	auto& Timers = World->GetTimerManager();
	int Calls = 0, Destroyed = 0, NextCalls = 0, ObjectCalls = 0;
	auto Delete = [&Destroyed](int* Value) { delete Value; ++Destroyed; };
	auto Repeating = Timers.SetTimer(0.0,
		[Value = std::unique_ptr<int, decltype(Delete)>(new int(0), Delete), &Calls]() {
			Calls = ++*Value;
		}, 1.0);
	Timers.SetTimerForNextTick([Value = std::make_unique<int>(7), &NextCalls] { NextCalls += *Value; });
	Timers.SetTimerForObject(World, 0.0,
		[Value = std::make_unique<int>(3), &ObjectCalls](Durin::DObject&) { ObjectCalls += *Value; });
	Timers.SetTimerForObjectNextTick(World,
		[Value = std::make_unique<int>(5), &ObjectCalls](Durin::DObject&) { ObjectCalls += *Value; });
	Tick();
	EXPECT_EQ(1, Calls);
	EXPECT_EQ(7, NextCalls);
	EXPECT_EQ(8, ObjectCalls);
	EXPECT_EQ(0, Destroyed);
	Tick(1.0f);
	EXPECT_EQ(2, Calls);
	Timers.ClearTimer(Repeating);
	EXPECT_FALSE(Repeating.IsValid());
	EXPECT_EQ(1, Destroyed);
	Tick(1.0f);
	EXPECT_EQ(2, Calls);
}

TEST_F(FWorldTimerTests, DelayLoopAndNextFrameSharePauseStepAndScale)
{
	auto& Timers = World->GetTimerManager();
	int Delayed = 0, Looped = 0, Next = 0;
	Timers.SetTimer(1.0, [&] { ++Delayed; });
	Timers.SetTimer(1.0, [&] { ++Looped; }, 1.0);
	Timers.SetTimerForNextTick([&] { ++Next; });
	World->SetPaused(true);
	Tick(10.0f);
	EXPECT_EQ(Next, 0);
	EXPECT_EQ(Timers.GetGameTimeSeconds(), 0.0);
	ASSERT_TRUE(World->SetTimeScale(0.5f));
	World->RequestSingleStep();
	Tick(1.0f);
	EXPECT_EQ(Next, 1);
	EXPECT_EQ(Delayed, 0);
	EXPECT_EQ(Timers.GetGameTimeSeconds(), 0.5);
	Tick(1.0f);
	EXPECT_EQ(Timers.GetGameTimeSeconds(), 0.5);
	World->SetPaused(false);
	Tick(1.0f);
	EXPECT_EQ(Delayed, 1);
	EXPECT_EQ(Looped, 1);
	Tick(9.0f);
	EXPECT_EQ(Looped, 2);
	Tick(1.0f);
	EXPECT_EQ(Looped, 3); // Original deadlines are 1, 2, ...; the long frame ended at 5.5.
}

TEST_F(FWorldTimerTests, ZeroScaleStillAdmitsNextFrameAndRejectsInvalidTime)
{
	auto& Timers = World->GetTimerManager();
	int Calls = 0;
	Timers.SetTimerForNextTick([&] { ++Calls; });
	Timers.SetTimer(1.0, [&] { Calls += 100; });
	ASSERT_TRUE(World->SetTimeScale(0.0f));
	EXPECT_FALSE(World->SetTimeScale(-1.0f));
	EXPECT_FALSE(World->SetTimeScale(std::numeric_limits<float>::infinity()));
	Tick(-1.0f);
	Tick(std::numeric_limits<float>::quiet_NaN());
	EXPECT_EQ(Calls, 0);
	Tick(100.0f);
	EXPECT_EQ(Calls, 1);
	EXPECT_EQ(Timers.GetGameTimeSeconds(), 0.0);
	EXPECT_FALSE(Timers.IsTimerActive(Timers.SetTimer(-1.0, [] {})));
	EXPECT_FALSE(Timers.IsTimerActive(Timers.SetTimer(0.0, [] {}, -1.0)));
	EXPECT_FALSE(Timers.IsTimerActive(Timers.SetTimer(std::numeric_limits<double>::infinity(), [] {})));
	EXPECT_FALSE(Timers.IsTimerActive(Timers.SetTimer(0.0, {})));
}

TEST_F(FWorldTimerTests, PostPhysicsUsesSnapshotDeltaAndDefersNewTimers)
{
	auto* Actor = World->SpawnActor<Durin::FTimerTestActor>();
	ASSERT_NE(Actor, nullptr);
	auto& Timers = World->GetTimerManager();
	std::vector<int> Events;
	Actor->Callback = [&](float Delta)
	{
		EXPECT_EQ(Delta, 0.5f);
		Events.push_back(1);
		World->SetTimeScale(3.0f);
		Timers.SetTimerForNextTick([&] { Events.push_back(3); });
		Timers.SetTimer(0.0, [&] { Events.push_back(4); });
	};
	World->SetTimeScale(0.5f);
	Timers.SetTimer(0.5, [&] { Events.push_back(2); });
	Tick(1.0f);
	EXPECT_EQ(Events, (std::vector<int>{1, 2}));
	EXPECT_EQ(Timers.GetGameTimeSeconds(), 0.5);
	Actor->Callback = {};
	Tick(1.0f);
	EXPECT_EQ(Events, (std::vector<int>{1, 2, 3, 4}));
	EXPECT_EQ(Timers.GetGameTimeSeconds(), 3.5);
}

TEST_F(FWorldTimerTests, MutationCancelsDueTimersAndDoesNotReviveReusedSlots)
{
	auto& Timers = World->GetTimerManager();
	std::vector<int> Events;
	Durin::FTimerHandle First, Second, Replacement;
	First = Timers.SetTimer(0.0, [&]
	{
		Events.push_back(1);
		auto Stale = First;
		Timers.ClearTimer(First);
		Timers.ClearTimer(Second);
		Replacement = Timers.SetTimer(0.0, [&] { Events.push_back(3); });
		EXPECT_TRUE(Stale.IsValid());
		EXPECT_FALSE(Timers.IsTimerActive(Stale));
		Timers.ClearTimer(Stale);
		EXPECT_FALSE(Stale.IsValid());
		// Grow backing storage while the current callback remains on the stack.
		for (int Index = 0; Index < 256; ++Index) Timers.SetTimer(100.0, [] {});
	}, 1.0);
	Second = Timers.SetTimer(0.0, [&] { Events.push_back(2); });
	Tick();
	EXPECT_EQ(Events, (std::vector<int>{1}));
	EXPECT_FALSE(Timers.IsTimerActive(First));
	EXPECT_TRUE(Timers.IsTimerActive(Replacement));
	Tick();
	EXPECT_EQ(Events, (std::vector<int>{1, 3}));
}

TEST_F(FWorldTimerTests, PauseResumePreservesRemainingAndSelfPauseUsesNextPeriod)
{
	auto& Timers = World->GetTimerManager();
	int Calls = 0;
	Durin::FTimerHandle Handle;
	Handle = Timers.SetTimer(2.0, [&] { ++Calls; Timers.PauseTimer(Handle); }, 2.0);
	Tick(0.5f);
	EXPECT_TRUE(Timers.PauseTimer(Handle));
	EXPECT_EQ(Timers.GetTimerRemaining(Handle), 1.5);
	Tick(10.0f);
	EXPECT_EQ(Timers.GetTimerRemaining(Handle), 1.5);
	EXPECT_TRUE(Timers.UnpauseTimer(Handle));
	Tick(1.5f);
	EXPECT_EQ(Calls, 1);
	EXPECT_TRUE(Timers.IsTimerPaused(Handle));
	EXPECT_FALSE(Timers.IsTimerActive(Handle));
	EXPECT_EQ(Timers.GetTimerRemaining(Handle), 2.0);
	Timers.UnpauseTimer(Handle);
	Tick(1.0f);
	EXPECT_EQ(Calls, 1);
	Tick(1.0f);
	EXPECT_EQ(Calls, 2);
}

TEST_F(FWorldTimerTests, ObjectDestructionCancelsBoundWorkAndReleasesCaptures)
{
	auto& Timers = World->GetTimerManager();
	auto* Actor = World->SpawnActor<Durin::AActor>();
	auto* Component = Actor->AddInstanceComponent(Durin::DActorComponent::StaticClass(), "TimerOwner");
	ASSERT_NE(Component, nullptr);
	int Calls = 0;
	auto Capture = std::make_shared<int>(1);
	std::weak_ptr<int> Weak = Capture;
	Timers.SetTimerForNextTick([this, Key = Durin::TObjectKey<Durin::AActor>(Actor)] {
		if (auto* Target = Key.ResolveObjectPtr()) World->DestroyActor(Target);
	});
	const auto A = Timers.SetTimerForObject(Actor, 0.0, [&, Capture](Durin::DObject&) { ++Calls; });
	const auto C = Timers.SetTimerForObject(Component, 0.0, [&](Durin::DObject&) { ++Calls; });
	Capture.reset();
	Tick();
	EXPECT_EQ(Calls, 0);
	EXPECT_FALSE(Timers.IsTimerActive(A));
	EXPECT_FALSE(Timers.IsTimerActive(C));
	EXPECT_TRUE(Weak.expired());
}

TEST_F(FWorldTimerTests, LiveBindingsRunAfterEndPlayAndComponentUnregistration)
{
	auto& Timers = World->GetTimerManager();
	auto* Actor = World->SpawnActor<Durin::AActor>();
	auto* Component = Actor->AddInstanceComponent(Durin::DActorComponent::StaticClass(), "TimerOwner");
	int Calls = 0;
	Actor->RouteEndPlay(Durin::EEndPlayReason::RemovedFromWorld);
	Component->UnregisterComponent();
	Timers.SetTimerForObjectNextTick(Component, [&](Durin::DObject& Target) { EXPECT_EQ(&Target, Component); ++Calls; });
	Timers.SetTimerForObject(Actor, 0.0, [&](Durin::DObject& Target) { EXPECT_EQ(&Target, Actor); ++Calls; });
	Tick();
	EXPECT_EQ(Calls, 2);
}

TEST_F(FWorldTimerTests, HandlesAreWorldLocalButLiveTargetsCanBelongToAnotherWorld)
{
	auto& Timers = World->GetTimerManager();
	auto* Other = CreateWorld();
	auto* Actor = Other->SpawnActor<Durin::AActor>();
	ASSERT_NE(Actor, nullptr);
	ASSERT_FALSE(Actor->HasBegunPlay());
	int Calls = 0;
	const auto Handle = Timers.SetTimerForObjectNextTick(Actor, [&](Durin::DObject& Target) { EXPECT_EQ(&Target, Actor); ++Calls; });
	auto& OtherTimers = Other->GetTimerManager();
	const auto OtherHandle = OtherTimers.SetTimerForNextTick([] {});
	ASSERT_TRUE(OtherHandle.IsValid());
	EXPECT_NE(Handle, OtherHandle);
	auto Foreign = Handle;
	OtherTimers.ClearTimer(Foreign);
	EXPECT_FALSE(Foreign.IsValid());
	EXPECT_TRUE(Timers.IsTimerActive(Handle));
	EXPECT_TRUE(OtherTimers.IsTimerActive(OtherHandle));
	Tick();
	EXPECT_EQ(Calls, 1);
	Other->CleanupWorld();
	Durin::MarkObjectHierarchyAsGarbage(Other);
}

TEST_F(FWorldTimerTests, GarbageMarkedTargetsAreRejectedAtRegistrationAndDispatch)
{
	auto& Timers = World->GetTimerManager();
	auto* Actor = World->SpawnActor<Durin::AActor>();
	const auto Handle = Timers.SetTimerForObjectNextTick(Actor, [](Durin::DObject&) { ADD_FAILURE(); });
	ASSERT_TRUE(Timers.IsTimerActive(Handle));
	Durin::MarkAsGarbage(Actor);
	EXPECT_FALSE(Timers.SetTimerForObjectNextTick(Actor, [](Durin::DObject&) {}).IsValid());
	Tick();
	EXPECT_FALSE(Timers.IsTimerActive(Handle));
}

TEST_F(FWorldTimerTests, TeardownStopsTimerBatchAndCleanupInvalidatesHandles)
{
	auto& Timers = World->GetTimerManager();
	int Calls = 0;
	Timers.SetTimerForNextTick([&] { World->BeginTearingDown(); });
	const auto Old = Timers.SetTimerForNextTick([&] { ++Calls; });
	Tick();
	EXPECT_TRUE(World->HasBegunPlay());
	EXPECT_FALSE(Timers.SetTimerForNextTick([] {}).IsValid());
	World->EndPlay();
	Tick();
	EXPECT_EQ(Calls, 0);
	World->CleanupWorld();
	EXPECT_FALSE(Timers.IsTimerActive(Old));
	EXPECT_FALSE(Timers.SetTimerForNextTick([] {}).IsValid());
}

TEST_F(FWorldTimerTests, ResumingInsideLoopCallbackSchedulesOneNextPeriod)
{
	auto& Timers = World->GetTimerManager();
	Durin::FTimerHandle Handle;
	int Calls = 0;
	Handle = Timers.SetTimer(0.0, [&] {
		++Calls;
		EXPECT_TRUE(Timers.PauseTimer(Handle));
		EXPECT_TRUE(Timers.UnpauseTimer(Handle));
	}, 1.0);
	Tick();
	Tick(1.0f);
	EXPECT_EQ(Calls, 2);
	Timers.ClearTimer(Handle);
	Tick(1.0f);
	EXPECT_EQ(Calls, 2);
}

TEST_F(FWorldTimerTests, ThrowingCallbackPreservesReplacementAndOtherDueTimers)
{
	auto& Timers = World->GetTimerManager();
	Durin::FTimerHandle First, Replacement;
	int Calls = 0;
	First = Timers.SetTimerForNextTick([&] {
		Timers.ClearTimer(First);
		Replacement = Timers.SetTimerForNextTick([&] { ++Calls; });
		throw std::runtime_error("Timer failed");
	});
	Timers.SetTimerForNextTick([&] { ++Calls; });
	EXPECT_THROW(Tick(), std::runtime_error);
	EXPECT_FALSE(Timers.IsTimerActive(First));
	EXPECT_TRUE(Timers.IsTimerActive(Replacement));
	EXPECT_EQ(Calls, 0);
	Tick();
	EXPECT_EQ(Calls, 2);
}

TEST_F(FWorldTimerTests, PausingAndResumingADueSiblingDefersItUntilNextFrame)
{
	auto& Timers = World->GetTimerManager();
	Durin::FTimerHandle Sibling;
	int Calls = 0;
	Timers.SetTimerForNextTick([&]
	{
		EXPECT_TRUE(Timers.PauseTimer(Sibling));
		EXPECT_TRUE(Timers.UnpauseTimer(Sibling));
		Timers.SetTimerForNextTick([&] { ++Calls; });
		World->Tick({.DeltaSeconds = 100.0f}); // Reentry cannot admit the newly queued work.
	});
	Sibling = Timers.SetTimerForNextTick([&] { ++Calls; });
	Tick();
	EXPECT_EQ(Calls, 0);
	EXPECT_EQ(Timers.GetGameTimeSeconds(), 0.0);
	Tick();
	EXPECT_EQ(Calls, 2);
}

TEST_F(FWorldTimerTests, BoundCallbackCanDestroyItselfAndRequestGarbageCollection)
{
	auto& Timers = World->GetTimerManager();
	auto* Actor = World->SpawnActor<Durin::AActor>();
	const auto Identity = Durin::FObjectKey(Actor);
	int Calls = 0;
	const auto Handle = Timers.SetTimerForObject(Actor, 0.0, [&](Durin::DObject& Target)
	{
		++Calls;
		EXPECT_EQ(&Target, Actor);
		EXPECT_TRUE(World->DestroyActor(Actor));
		Durin::RequestGarbageCollection();
		EXPECT_TRUE(Durin::IsGarbageCollectionRequested());
		EXPECT_EQ(Durin::GDObjectArray.Resolve(Identity), &Target);
	}, 1.0);
	Tick();
	EXPECT_EQ(Calls, 1);
	EXPECT_FALSE(Timers.IsTimerActive(Handle));
	Tick(1.0f);
	EXPECT_EQ(Calls, 1);
}

TEST_F(FWorldTimerTests, PhysicsAndFrameTailObserveTheSameScaledStep)
{
	auto* Actor = World->SpawnActor<Durin::AStaticMeshActor>();
	auto* Physics = Durin::Cast<Durin::DPhysicsComponent>(
		Actor->AddInstanceComponent(Durin::DPhysicsComponent::StaticClass(), "TimerPhysics"));
	ASSERT_NE(Physics, nullptr);
	Actor->GetRootComponent()->SetWorldLocation({0.0, 0.0, 10.0});
	World->SetTimeScale(0.5f);
	bool bCalled = false;
	World->GetTimerManager().SetTimer(0.5, [&]
	{
		bCalled = true;
		EXPECT_NEAR(Physics->GetLinearVelocity().z, -9.81 * 0.5, 0.0001);
		EXPECT_NEAR(Actor->GetActorTransform().Translation.z, 10.0 - 9.81 * 0.25, 0.0001);
	});
	Tick(1.0f);
	EXPECT_TRUE(bCalled);
}

TEST(FWorldTimerStartupTests, TimersAdvanceBeforeBeginPlayWithoutTickingActors)
{
	auto* World = CreateWorld();
	auto* Actor = World->SpawnActor<Durin::FTimerTestActor>();
	int Calls = 0;
	auto& Timers = World->GetTimerManager();
	int ActorTicks = 0;
	Actor->Callback = [&](float) { ++ActorTicks; };
	Timers.SetTimer(0.5, [&] { ++Calls; });
	World->Tick({.DeltaSeconds = 0.5f});
	EXPECT_EQ(Timers.GetGameTimeSeconds(), 0.5);
	EXPECT_EQ(Calls, 1);
	EXPECT_EQ(ActorTicks, 0);
	Actor->OnBegin = [&]
	{
		const auto Handle = Timers.SetTimerForObjectNextTick(Actor,
			[&](Durin::DObject& Target) { EXPECT_EQ(&Target, Actor); ++Calls; });
		EXPECT_TRUE(Handle.IsValid());
	};
	EXPECT_TRUE(World->TryStartPlay());
	ASSERT_EQ(World->GetPlayState(), Durin::EWorldPlayState::Playing);
	EXPECT_EQ(Calls, 1);
	World->Tick({.DeltaSeconds = 0.5f});
	EXPECT_EQ(Timers.GetGameTimeSeconds(), 1.0);
	EXPECT_EQ(Calls, 2);
	EXPECT_EQ(ActorTicks, 1);
	World->EndPlay();
	World->CleanupWorld();
	Durin::MarkObjectHierarchyAsGarbage(World);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FWorldTimerStartupTests, PauseAndSingleStepApplyBeforePlayAcrossWorldTypes)
{
	using namespace Durin;
	for (auto Type : {EWorldType::Game, EWorldType::PIE, EWorldType::Editor, EWorldType::EditorPreview})
	{
		auto* World = CreateWorld(nullptr, Type);
		auto& Timers = World->GetTimerManager();
		ASSERT_TRUE(World->SetTimeScale(0.5f));
		World->SetPaused(true);
		int Calls = 0;
		Timers.SetTimerForNextTick([&] { ++Calls; });
		World->Tick({.DeltaSeconds = 1});
		EXPECT_EQ(Calls, 0);
		World->RequestSingleStep();
		World->Tick({.DeltaSeconds = 1});
		EXPECT_EQ(Calls, 1);
		World->Tick({.DeltaSeconds = 1});
		EXPECT_EQ(Timers.GetGameTimeSeconds(), 0.5);
		World->CleanupWorld();
		MarkObjectHierarchyAsGarbage(World);
	}
	CollectGarbage(EObjectFlags::Standalone);
}

TEST(FWorldTimerStartupTests, CleanupReleasesTimersWithoutBeginPlay)
{
	auto* World = CreateWorld();
	auto& Timers = World->GetTimerManager();
	auto Capture = std::make_shared<int>(1);
	std::weak_ptr<int> Weak = Capture;
	const auto Handle = Timers.SetTimerForNextTick([Capture] { ADD_FAILURE(); });
	Capture.reset();
	ASSERT_FALSE(Weak.expired());
	World->CleanupWorld();
	EXPECT_TRUE(Weak.expired());
	EXPECT_FALSE(Timers.IsTimerActive(Handle));
	Durin::MarkObjectHierarchyAsGarbage(World);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST_F(FWorldTimerTests, ExplicitClearReleasesPausedCapturesAfterEndPlay)
{
	auto* Actor = World->SpawnActor<Durin::AActor>();
	auto& Timers = World->GetTimerManager();
	auto Capture = std::make_shared<int>(1);
	std::weak_ptr<int> Weak = Capture;
	const auto Handle = Timers.SetTimerForObject(Actor, 100.0, [Capture](Durin::DObject&) {});
	Capture.reset();
	ASSERT_TRUE(Timers.PauseTimer(Handle));
	Actor->RouteEndPlay(Durin::EEndPlayReason::RemovedFromWorld);
	EXPECT_FALSE(Weak.expired());
	Timers.ClearAllTimersForObject(Actor);
	EXPECT_TRUE(Weak.expired());
}
