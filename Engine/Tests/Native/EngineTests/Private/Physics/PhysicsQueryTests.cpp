#include "Collision/CollisionGeometry.h"
#include "Math/Operations.h"
#include "Physics/PhysicsScene.h"

#include <gtest/gtest.h>

namespace
{
	struct FDeterministicGenerator
	{
		uint64 State;

		auto NextUnit() -> double
		{
			State = State * 6'364'136'223'846'793'005ull + 1'442'695'040'888'963'407ull;
			return static_cast<double>(State >> 11) * (1.0 / 9'007'199'254'740'992.0);
		}
	};

	auto MakeBoxBody(
		const Durin::FVector3& Center,
		uint64 ComponentID,
		const Durin::FVector3& HalfExtent = Durin::FVector3(0.5)) -> Durin::FPhysicsBodyDesc
	{
		Durin::FPhysicsBodyDesc Desc;
		Desc.SimpleGeometry = Durin::FCollisionGeometryRef::MakePrimitive(
			Durin::FCollisionShape::MakeBox(HalfExtent));
		Desc.SimpleTransform = Durin::FTransform();
		Desc.SimpleTransform.Translation = Center;
		Desc.ComponentID = ComponentID;
		return Desc;
	}

	auto ExpectVectorNear(
		const Durin::FVector3& Actual,
		const Durin::FVector3& Expected,
		double Tolerance) -> void
	{
		EXPECT_NEAR(Actual.x, Expected.x, Tolerance);
		EXPECT_NEAR(Actual.y, Expected.y, Tolerance);
		EXPECT_NEAR(Actual.z, Expected.z, Tolerance);
	}

	auto ExpectClearedHit(const Durin::FPhysicsQueryHit& Hit) -> void
	{
		EXPECT_FALSE(Hit.ActorHandle.IsValid());
		EXPECT_EQ(Hit.Response, Durin::EPhysicsQueryResponse::Ignore);
		EXPECT_DOUBLE_EQ(Hit.Time, 1.0);
		EXPECT_DOUBLE_EQ(Hit.Distance, 0.0);
		ExpectVectorNear(Hit.Location, Durin::FVector3(0.0), 0.0);
		ExpectVectorNear(Hit.ImpactPoint, Durin::FVector3(0.0), 0.0);
		ExpectVectorNear(Hit.ImpactNormal, Durin::FVector3(0.0), 0.0);
		EXPECT_DOUBLE_EQ(Hit.PenetrationDepth, 0.0);
		EXPECT_EQ(Hit.ComponentID, 0u);
		EXPECT_FALSE(Hit.bStartPenetrating);
	}

	auto MakeSeededHit() -> Durin::FPhysicsQueryHit
	{
		Durin::FPhysicsQueryHit Hit;
		Hit.ActorHandle = {99, 7};
		Hit.Response = Durin::EPhysicsQueryResponse::Block;
		Hit.Time = 0.25;
		Hit.Distance = 17.0;
		Hit.Location = {1.0, 2.0, 3.0};
		Hit.ImpactPoint = {4.0, 5.0, 6.0};
		Hit.ImpactNormal = {0.0, 0.0, 1.0};
		Hit.PenetrationDepth = 8.0;
		Hit.ComponentID = 123;
		Hit.bStartPenetrating = true;
		return Hit;
	}

}

TEST(FPhysicsQueryTests, LineTraceReportsImpactAndClearsInvalidResults)
{
	Durin::FPhysicsScene Scene;
	const Durin::FPhysicsActorHandle Handle = Scene.AddBody(MakeBoxBody({0.0, 0.0, 0.0}, 41, {1.0, 1.0, 1.0}));
	ASSERT_TRUE(Handle.IsValid());

	Durin::FPhysicsQueryHit Hit = MakeSeededHit();
	ASSERT_TRUE(Scene.LineTraceSingle({-3.0, 0.0, 0.0}, {3.0, 0.0, 0.0}, {}, Hit));
	EXPECT_EQ(Hit.ActorHandle, Handle);
	EXPECT_EQ(Hit.Response, Durin::EPhysicsQueryResponse::Block);
	EXPECT_NEAR(Hit.Time, 1.0 / 3.0, 1.0e-12);
	EXPECT_NEAR(Hit.Distance, 2.0, 1.0e-12);
	ExpectVectorNear(Hit.Location, {-1.0, 0.0, 0.0}, 1.0e-12);
	ExpectVectorNear(Hit.ImpactPoint, {-1.0, 0.0, 0.0}, 1.0e-12);
	ExpectVectorNear(Hit.ImpactNormal, {-1.0, 0.0, 0.0}, 1.0e-12);
	EXPECT_DOUBLE_EQ(Hit.PenetrationDepth, 0.0);
	EXPECT_EQ(Hit.ComponentID, 41u);
	EXPECT_FALSE(Hit.bStartPenetrating);

	ASSERT_TRUE(Scene.LineTraceSingle({0.0, 0.0, 0.0}, {0.0, 0.0, 0.0}, {}, Hit));
	EXPECT_EQ(Hit.ActorHandle, Handle);
	EXPECT_DOUBLE_EQ(Hit.Time, 0.0);
	EXPECT_DOUBLE_EQ(Hit.Distance, 0.0);
	ExpectVectorNear(Hit.Location, {0.0, 0.0, 0.0}, 0.0);
	ExpectVectorNear(Hit.ImpactPoint, {0.0, 0.0, 0.0}, 0.0);
	const auto& Normal = Hit.ImpactNormal;
	EXPECT_NEAR(Durin::Math::LengthSquared(Normal), 1.0, 1e-6);
	EXPECT_NEAR(std::max({std::abs(Normal.x), std::abs(Normal.y), std::abs(Normal.z)}), 1.0, 1e-6);
	EXPECT_DOUBLE_EQ(Hit.PenetrationDepth, 1.0);
	EXPECT_TRUE(Hit.bStartPenetrating);

	Hit = MakeSeededHit();
	EXPECT_FALSE(Scene.LineTraceSingle({3.0, 3.0, 3.0}, {3.0, 3.0, 3.0}, {}, Hit));
	ExpectClearedHit(Hit);
	Hit = MakeSeededHit();
	EXPECT_FALSE(Scene.LineTraceSingle(
		{std::numeric_limits<double>::quiet_NaN(), 0.0, 0.0}, {1.0, 0.0, 0.0}, {}, Hit));
	ExpectClearedHit(Hit);
	Durin::FPhysicsQueryFilter InvalidFilter;
	InvalidFilter.QueryChannel = Durin::MaximumPhysicsChannels;
	Hit = MakeSeededHit();
	EXPECT_FALSE(Scene.LineTraceSingle({-3.0, 0.0, 0.0}, {3.0, 0.0, 0.0}, InvalidFilter, Hit));
	ExpectClearedHit(Hit);
}

TEST(FPhysicsQueryTests, SweepReportsPenetrationAndClearsInvalidResults)
{
	Durin::FPhysicsScene Scene;
	const Durin::FPhysicsActorHandle Handle = Scene.AddBody(MakeBoxBody({0.0, 0.0, 0.0}, 42, {0.5, 3.0, 3.0}));
	ASSERT_TRUE(Handle.IsValid());
	const Durin::FCollisionShape Capsule = Durin::FCollisionShape::MakeCapsule(0.4, 1.0);
	Durin::FTransform StartTransform;
	StartTransform.Translation = {-3.0, 0.0, 0.0};
	Durin::FPhysicsQueryHit Hit = MakeSeededHit();
	ASSERT_TRUE(Scene.SweepSingle(Capsule, StartTransform, {6.0, 0.0, 0.0}, {}, Hit));
	EXPECT_EQ(Hit.ActorHandle, Handle);
	EXPECT_EQ(Hit.Response, Durin::EPhysicsQueryResponse::Block);
	EXPECT_NEAR(Hit.Time, 0.35, 2.0e-3);
	EXPECT_NEAR(Hit.Distance, 6.0 * Hit.Time, 1.0e-12);
	ExpectVectorNear(Hit.Location, StartTransform.Translation + Durin::FVector3(6.0, 0.0, 0.0) * Hit.Time, 1.0e-12);
	EXPECT_LT(Hit.ImpactNormal.x, -0.99);
	EXPECT_NEAR(Durin::Math::Length(Hit.ImpactNormal), 1.0, 1.0e-8);
	EXPECT_DOUBLE_EQ(Hit.PenetrationDepth, 0.0);
	EXPECT_EQ(Hit.ComponentID, 42u);
	EXPECT_FALSE(Hit.bStartPenetrating);

	StartTransform.Translation = {0.0, 0.0, 0.0};
	ASSERT_TRUE(Scene.SweepSingle(Capsule, StartTransform, {0.0, 0.0, 0.0}, {}, Hit));
	EXPECT_EQ(Hit.ActorHandle, Handle);
	EXPECT_DOUBLE_EQ(Hit.Time, 0.0);
	EXPECT_DOUBLE_EQ(Hit.Distance, 0.0);
	ExpectVectorNear(Hit.Location, StartTransform.Translation, 0.0);
	EXPECT_GT(Hit.PenetrationDepth, 0.0);
	EXPECT_TRUE(Hit.bStartPenetrating);

	Hit = MakeSeededHit();
	EXPECT_FALSE(Scene.SweepSingle({}, StartTransform, {1.0, 0.0, 0.0}, {}, Hit));
	ExpectClearedHit(Hit);
	StartTransform.Scale3D = {1.0, 0.0, 1.0};
	Hit = MakeSeededHit();
	EXPECT_FALSE(Scene.SweepSingle(Capsule, StartTransform, {1.0, 0.0, 0.0}, {}, Hit));
	ExpectClearedHit(Hit);
}

TEST(FPhysicsQueryTests, FilteringAndOverlapOrderingRemainTwoSidedAndHandleStable)
{
	Durin::FPhysicsScene Scene;
	Durin::FPhysicsBodyDesc Block = MakeBoxBody({0.0, 0.0, 0.0}, 51, {1.0, 1.0, 1.0});
	Block.Filter.ObjectChannel = 1;
	Durin::FPhysicsBodyDesc BodyOverlap = Block;
	BodyOverlap.ComponentID = 52;
	BodyOverlap.Filter.Responses[0] = Durin::EPhysicsQueryResponse::Overlap;
	const Durin::FPhysicsActorHandle BlockHandle = Scene.AddBody(Block);
	const Durin::FPhysicsActorHandle BodyOverlapHandle = Scene.AddBody(BodyOverlap);
	ASSERT_TRUE(BlockHandle.IsValid());
	ASSERT_TRUE(BodyOverlapHandle.IsValid());

	Durin::FPhysicsQueryFilter Filter;
	Filter.Responses[1] = Durin::EPhysicsQueryResponse::Overlap;
	Durin::FPhysicsQueryHit Single = MakeSeededHit();
	EXPECT_FALSE(Scene.LineTraceSingle({-2.0, 0.0, 0.0}, {2.0, 0.0, 0.0}, Filter, Single));
	ExpectClearedHit(Single);

	const Durin::FCollisionShape Capsule = Durin::FCollisionShape::MakeCapsule(0.5, 1.0);
	Durin::FTransform Transform;
	std::vector<Durin::FPhysicsQueryHit> Hits{MakeSeededHit()};
	ASSERT_TRUE(Scene.OverlapMulti(Capsule, Transform, Filter, Hits));
	ASSERT_EQ(Hits.size(), 2u);
	EXPECT_EQ(Hits[0].ActorHandle, BlockHandle);
	EXPECT_EQ(Hits[0].Response, Durin::EPhysicsQueryResponse::Overlap);
	EXPECT_EQ(Hits[0].ComponentID, 51u);
	EXPECT_EQ(Hits[1].ActorHandle, BodyOverlapHandle);
	EXPECT_EQ(Hits[1].Response, Durin::EPhysicsQueryResponse::Overlap);
	EXPECT_EQ(Hits[1].ComponentID, 52u);
	for (const Durin::FPhysicsQueryHit& Hit : Hits)
	{
		EXPECT_DOUBLE_EQ(Hit.Time, 0.0);
		EXPECT_DOUBLE_EQ(Hit.Distance, 0.0);
		ExpectVectorNear(Hit.Location, Transform.Translation, 0.0);
		EXPECT_TRUE(Hit.bStartPenetrating);
	}

	Filter.IgnoredActors.push_back(BlockHandle);
	ASSERT_TRUE(Scene.OverlapMulti(Capsule, Transform, Filter, Hits));
	ASSERT_EQ(Hits.size(), 1u);
	EXPECT_EQ(Hits.front().ActorHandle, BodyOverlapHandle);
	Filter.QueryChannel = Durin::MaximumPhysicsChannels;
	Hits = {MakeSeededHit()};
	EXPECT_FALSE(Scene.OverlapMulti(Capsule, Transform, Filter, Hits));
	EXPECT_TRUE(Hits.empty());
}

TEST(FPhysicsQueryTests, EveryQueryRejectsOffThreadAndClearsOutputs)
{
	Durin::FPhysicsScene Scene;
	const auto Handle = Scene.AddBody(MakeBoxBody({0.0, 0.0, 0.0}, 61));
	ASSERT_TRUE(Handle.IsValid());
	Durin::FPhysicsQueryHit TraceHit = MakeSeededHit();
	Durin::FPhysicsQueryHit SweepHit = MakeSeededHit();
	std::vector<Durin::FPhysicsQueryHit> OverlapHits{MakeSeededHit()};
	bool bTrace = true;
	bool bSweep = true;
	bool bOverlap = true;
	bool bRemoved = true;
	std::thread Worker([&] {
		bTrace = Scene.LineTraceSingle({-2.0, 0.0, 0.0}, {2.0, 0.0, 0.0}, {}, TraceHit);
		Durin::FTransform Transform;
		const Durin::FCollisionShape Capsule = Durin::FCollisionShape::MakeCapsule(0.5, 1.0);
		bSweep = Scene.SweepSingle(Capsule, Transform, {1.0, 0.0, 0.0}, {}, SweepHit);
		bOverlap = Scene.OverlapMulti(Capsule, Transform, {}, OverlapHits);
		bRemoved = Scene.RemoveBody(Handle);
	});
	Worker.join();
	EXPECT_FALSE(bRemoved);
	EXPECT_TRUE(Scene.ContainsBody(Handle));
	EXPECT_FALSE(bTrace);
	EXPECT_FALSE(bSweep);
	EXPECT_FALSE(bOverlap);
	ExpectClearedHit(TraceHit);
	ExpectClearedHit(SweepHit);
	EXPECT_TRUE(OverlapHits.empty());
}

TEST(FPhysicsQueryTests, TieBreakingAndTangentOverlapSemanticsAreExplicit)
{
	Durin::FPhysicsScene Scene;
	const Durin::FPhysicsActorHandle First = Scene.AddBody(MakeBoxBody({0.0, 0.0, 0.0}, 71));
	const Durin::FPhysicsActorHandle Second = Scene.AddBody(MakeBoxBody({0.0, 0.0, 0.0}, 72));
	ASSERT_TRUE(First.IsValid());
	ASSERT_TRUE(Second.IsValid());
	Durin::FPhysicsQueryHit Hit;
	ASSERT_TRUE(Scene.LineTraceSingle({-2.0, 0.0, 0.0}, {2.0, 0.0, 0.0}, {}, Hit));
	EXPECT_EQ(Hit.ActorHandle, First);
	Durin::FTransform SweepStart;
	SweepStart.Translation = {-2.0, 0.0, 0.0};
	const Durin::FCollisionShape Capsule = Durin::FCollisionShape::MakeCapsule(0.5, 1.0);
	ASSERT_TRUE(Scene.SweepSingle(Capsule, SweepStart, {4.0, 0.0, 0.0}, {}, Hit));
	EXPECT_EQ(Hit.ActorHandle, First);

	Durin::FTransform Tangent;
	Tangent.Translation = {1.0, 0.0, 0.0};
	std::vector<Durin::FPhysicsQueryHit> Hits{MakeSeededHit()};
	EXPECT_FALSE(Scene.OverlapMulti(Capsule, Tangent, {}, Hits));
	EXPECT_TRUE(Hits.empty());
}

TEST(FPhysicsSceneAccelerationTests, RemovedHandleStaysInvalidAfterReplacement)
{
	Durin::FPhysicsScene Scene;
	const Durin::FPhysicsActorHandle First = Scene.AddBody(MakeBoxBody({0.0, 0.0, 0.0}, 1));
	const Durin::FPhysicsActorHandle Middle = Scene.AddBody(MakeBoxBody({2.0, 0.0, 0.0}, 2));
	const Durin::FPhysicsActorHandle Last = Scene.AddBody(MakeBoxBody({4.0, 0.0, 0.0}, 3));
	ASSERT_TRUE(First.IsValid());
	ASSERT_TRUE(Middle.IsValid());
	ASSERT_TRUE(Last.IsValid());
	ASSERT_TRUE(Scene.RemoveBody(Middle));
	EXPECT_FALSE(Scene.ContainsBody(Middle));
	EXPECT_TRUE(Scene.ContainsBody(First));
	EXPECT_TRUE(Scene.ContainsBody(Last));

	const Durin::FPhysicsActorHandle Reused = Scene.AddBody(MakeBoxBody({2.0, 0.0, 0.0}, 4));
	EXPECT_FALSE(Scene.ContainsBody(Middle));
	EXPECT_TRUE(Scene.ContainsBody(Reused));
	EXPECT_FALSE(Scene.UpdateBody(Middle, MakeBoxBody({8.0, 0.0, 0.0}, 5)));
	EXPECT_FALSE(Scene.RemoveBody(Middle));
}

TEST(FPhysicsSceneAccelerationTests, BuildsConservativeBoundsForEveryShapeAndRejectsOverflow)
{
	Durin::FPhysicsScene Scene;
	Durin::FPhysicsBodyDesc Box = MakeBoxBody({10.0, 20.0, 30.0}, 1, {2.0, 1.0, 0.5});
	Box.SimpleTransform.Rotation = Durin::Math::MakeQuaternionFromAxisAngleDegrees(90.0, Durin::FVectorConstants::Up);
	const Durin::FPhysicsActorHandle BoxHandle = Scene.AddBody(Box);
	ASSERT_TRUE(BoxHandle.IsValid());
	Durin::FPhysicsQueryHit Hit;
	ASSERT_TRUE(Scene.LineTraceSingle({8, 21.99, 30}, {12, 21.99, 30}, {}, Hit));
	EXPECT_EQ(Hit.ActorHandle, BoxHandle);

	Durin::FPhysicsBodyDesc Sphere;
	Sphere.SimpleGeometry = Durin::FCollisionGeometryRef::MakePrimitive(
		Durin::FCollisionShape::MakeSphere(2.0));
	Sphere.SimpleTransform.Scale3D = {1.0, 2.0, 3.0};
	const auto SphereHandle = Scene.AddBody(Sphere);
	ASSERT_TRUE(SphereHandle.IsValid());
	ASSERT_TRUE(Scene.LineTraceSingle({-7, 0, 0}, {-5.99, 0, 0}, {}, Hit));
	EXPECT_EQ(Hit.ActorHandle, SphereHandle);
	ASSERT_TRUE(Scene.RemoveBody(SphereHandle));

	Durin::FPhysicsBodyDesc Capsule;
	Capsule.SimpleGeometry = Durin::FCollisionGeometryRef::MakePrimitive(
		Durin::FCollisionShape::MakeCapsule(1.0, 3.0));
	Capsule.SimpleTransform.Rotation = Durin::Math::MakeQuaternionFromAxisAngleDegrees(90.0, Durin::FVectorConstants::Right);
	const auto CapsuleHandle = Scene.AddBody(Capsule);
	ASSERT_TRUE(CapsuleHandle.IsValid());
	ASSERT_TRUE(Scene.LineTraceSingle({-4, 0, 0}, {-2.99, 0, 0}, {}, Hit));
	EXPECT_EQ(Hit.ActorHandle, CapsuleHandle);

	Durin::FPhysicsBodyDesc Overflow = Box;
	Overflow.SimpleTransform.Translation.x = std::numeric_limits<double>::max();
	EXPECT_FALSE(Scene.AddBody(Overflow).IsValid());
}

TEST(FPhysicsSceneAccelerationTests, ChangingMotionMovesTheBodyWithoutLeavingStaleHits)
{
	using namespace Durin;
	FPhysicsScene Scene;
	auto Body = MakeBoxBody({}, 1);
	const auto Handle = Scene.AddBody(Body);
	ASSERT_TRUE(Handle.IsValid());
	FPhysicsQueryHit Hit;
	auto Trace = [&](double X) { return Scene.LineTraceSingle({X, -2, 0}, {X, 2, 0}, {}, Hit); };
	ASSERT_TRUE(Trace(0));
	for (auto Motion : {EPhysicsBodyMotionType::Static, EPhysicsBodyMotionType::Dynamic})
	{
		const double OldX = Body.SimpleTransform.Translation.x;
		Body.SimpleTransform.Translation.x += 5;
		Body.MotionType = Motion;
		ASSERT_TRUE(Scene.UpdateBody(Handle, Body));
		EXPECT_FALSE(Trace(OldX));
		ASSERT_TRUE(Trace(OldX + 5));
		EXPECT_EQ(Hit.ActorHandle, Handle);
	}
}

TEST(FPhysicsQueryParityTests, IndexedQueriesMatchBruteForceAfterBodyChanges)
{
	using namespace Durin;
	using namespace Durin::CollisionGeometry;
	constexpr uint64 ParitySeed = 0xA37E'5041'5459'0001ull;
	for (size_t Scenario = 0; Scenario < 16; ++Scenario)
	{
		const uint64 ScenarioSeed = ParitySeed + static_cast<uint64>(Scenario);
		SCOPED_TRACE(std::format("seed={}, scenario={}", ScenarioSeed, Scenario));
		FDeterministicGenerator Generator{ScenarioSeed};
		std::vector<Durin::FPhysicsBodyDesc> Descs;
		Descs.reserve(32);
		for (size_t Index = 0; Index < 32; ++Index)
		{
			Durin::FPhysicsBodyDesc Desc = MakeBoxBody(
				{
					(Generator.NextUnit() - 0.5) * 20.0,
					(Generator.NextUnit() - 0.5) * 20.0,
					(Generator.NextUnit() - 0.5) * 6.0},
				static_cast<uint64>(Scenario * 100 + Index + 1),
				{
					0.2 + Generator.NextUnit() * 1.8,
					0.2 + Generator.NextUnit() * 1.8,
					0.2 + Generator.NextUnit() * 1.8});
			Desc.SimpleTransform.Rotation = Durin::Math::MakeQuaternionFromAxisAngleDegrees(
				Generator.NextUnit() * 180.0,
				Index % 2 == 0 ? Durin::FVectorConstants::Up : Durin::FVectorConstants::Right);
			Desc.SimpleTransform.Scale3D = {
				0.25 + Generator.NextUnit() * 2.0,
				0.25 + Generator.NextUnit() * 2.0,
				0.25 + Generator.NextUnit() * 2.0};
			if (Index % 2 == 0) Desc.MotionType = EPhysicsBodyMotionType::Static;
			Descs.push_back(Desc);
		}

		FPhysicsScene Scene;
		std::vector<FPhysicsActorHandle> Handles;
		for (const auto& Desc : Descs) Handles.push_back(Scene.AddBody(Desc));
		ASSERT_TRUE(std::ranges::all_of(Handles, &FPhysicsActorHandle::IsValid));

		const Durin::FCollisionShape Capsule = Durin::FCollisionShape::MakeCapsule(
			0.25 + Generator.NextUnit() * 0.75, 1.0 + Generator.NextUnit() * 1.5);
		Durin::FTransform CapsuleTransform;
		CapsuleTransform.Translation = {
			(Generator.NextUnit() - 0.5) * 8.0,
			(Generator.NextUnit() - 0.5) * 8.0,
			(Generator.NextUnit() - 0.5) * 4.0};
		const Durin::FVector3 Delta{
			(Generator.NextUnit() - 0.5) * 12.0,
			(Generator.NextUnit() - 0.5) * 12.0,
			(Generator.NextUnit() - 0.5) * 4.0};
		auto CheckQueries = [&](const FVector3& Motion)
		{
			const FVector3 Start(-12, 0, 0), End(12, 0, 0);
			FPhysicsQueryHit Ray, SweepHit;
			std::vector<FPhysicsActorHandle> Overlaps;
			for (const auto& [Handle, Desc] : Scene.CaptureBodies())
			{
				const auto& Geometry = Desc.SimpleGeometry;
				const auto& Pose = Desc.SimpleTransform;
				FPhysicsQueryHit Hit;
				auto KeepClosest = [&](FPhysicsQueryHit& Best)
				{
					Hit.ActorHandle = Handle;
					if (!Best.IsHit() || Hit.Time < Best.Time || (Hit.Time == Best.Time && Handle < Best.ActorHandle))
						Best = Hit;
				};
				if (Raycast(Start, End, Geometry, Pose, Hit) == ECollisionQueryStatus::Hit)
					KeepClosest(Ray);
				if (Sweep(Capsule, CapsuleTransform, Motion, Geometry, Pose, Hit) == ECollisionQueryStatus::Hit)
					KeepClosest(SweepHit);
				if (Overlap(Capsule, CapsuleTransform, Geometry, Pose, Hit) == ECollisionQueryStatus::Hit)
					Overlaps.push_back(Handle);
			}
			FPhysicsQueryHit Actual;
			EXPECT_EQ(Scene.LineTraceSingle(Start, End, {}, Actual), Ray.IsHit());
			EXPECT_EQ(Actual.ActorHandle, Ray.ActorHandle);
			EXPECT_NEAR(Actual.Time, Ray.Time, 1.e-6);
			EXPECT_EQ(Scene.SweepSingle(Capsule, CapsuleTransform, Motion, {}, Actual), SweepHit.IsHit());
			EXPECT_EQ(Actual.ActorHandle, SweepHit.ActorHandle);
			EXPECT_NEAR(Actual.Time, SweepHit.Time, 1.e-6);
			std::ranges::sort(Overlaps);
			std::vector<FPhysicsQueryHit> Hits;
			EXPECT_EQ(Scene.OverlapMulti(Capsule, CapsuleTransform, {}, Hits), !Overlaps.empty());
			EXPECT_TRUE(std::ranges::equal(Hits, Overlaps, {}, &FPhysicsQueryHit::ActorHandle));
		};
		CheckQueries(Delta);
		const size_t RemovedIndex = Scenario % Handles.size();
		EXPECT_TRUE(Scene.RemoveBody(Handles[RemovedIndex]));
		Durin::FPhysicsBodyDesc Updated = Descs[(Scenario + 1) % Descs.size()];
		Updated.SimpleTransform.Translation += Durin::FVector3(0.125, -0.25, 0.5);
		const size_t UpdatedIndex = (RemovedIndex + 1) % Handles.size();
		EXPECT_TRUE(Scene.UpdateBody(Handles[UpdatedIndex], Updated));
		EXPECT_TRUE(Scene.AddBody(Descs[(Scenario + 2) % Descs.size()]).IsValid());
		CheckQueries(-Delta);
	}
}
