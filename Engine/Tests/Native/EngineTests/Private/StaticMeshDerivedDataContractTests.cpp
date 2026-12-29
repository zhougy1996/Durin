#include "StaticMesh/StaticMeshDerivedDataKeyTestSupport.h"

#include "Runtime/Engine/Private/Physics/PhysicsCookDerivedDataKey.h"
#include <gtest/gtest.h>

using namespace Durin::Testing;

namespace
{
	auto MakeKeyInput() -> Durin::Testing::FStaticMeshBuildKeyInput
	{
		Durin::Testing::FStaticMeshBuildKeyInput Input;
		Input.SourceHash = Durin::FXxHash128{
			0x0123456789abcdefull,
			0xfedcba9876543210ull};
		Input.ReconciliationHash = Durin::FXxHash128{
			0x1111111111111111ull,
			0x2222222222222222ull};
		Input.BuilderVersion = 0xfedcba9876543210ull;
		Input.TargetPlatform = Durin::EAssetPayloadTargetPlatform::Win64;
		return Input;
	}

	auto MakeCollisionKeyInput() -> Durin::Testing::FPhysicsCookKeyInput
	{
		return {
			.GeometryHash = {0x0123456789abcdefull, 0xfedcba9876543210ull},
			.SourceMode = Durin::EBodySetupCollisionSourceMode::TriangleMeshFromLOD0,
			.WeldToleranceBits = 0x3a83126fu,
			.BuilderVersion = 0x123456789abcdef0ull,
			.TargetPlatform = Durin::EAssetPayloadTargetPlatform::Win64};
	}
}

TEST(FStaticMeshDerivedDataContractTests, EverySemanticInputChangesTheKey)
{
	const Durin::Testing::FStaticMeshBuildKeyInput Baseline = MakeKeyInput();
	const Durin::FCacheKeyProxy BaselineKey =
		Durin::Testing::BuildStaticMeshDerivedDataKey(Baseline).value();
	EXPECT_EQ(BaselineKey, Durin::Testing::BuildStaticMeshDerivedDataKey(Baseline).value());

	auto ExpectChanged = [&](auto Mutate)
	{
		Durin::Testing::FStaticMeshBuildKeyInput Changed = Baseline;
		Mutate(Changed);
		const auto Key = Durin::Testing::BuildStaticMeshDerivedDataKey(Changed);
		ASSERT_TRUE(Key);
		EXPECT_NE(*Key, BaselineKey);
	};

	ExpectChanged([](auto& Value) { ++Value.SourceHash.HashLow; });
	ExpectChanged([](auto& Value) { ++Value.ReconciliationHash.HashLow; });
	ExpectChanged([](auto& Value) { ++Value.BuilderVersion; });
	ExpectChanged([](auto& Value) { Value.BuilderVersion ^= uint64{1} << 63; });
	ExpectChanged([](auto& Value) { ++Value.FunctionVersion; });
	ExpectChanged([](auto& Value) { ++Value.OutputSchemaVersion; });
	ExpectChanged([](auto& Value) { ++Value.MaterialSlotCount; });
	auto MissingIdentity = Baseline;
	MissingIdentity.BuilderVersion = 0;
	EXPECT_FALSE(Durin::Testing::MakeStaticMeshBuildAction(MissingIdentity));
}

TEST(FStaticMeshDerivedDataContractTests, CollisionKeyCoversCanonicalGeometryAndRecipe)
{
	const Durin::Testing::FPhysicsCookKeyInput Baseline =
		MakeCollisionKeyInput();
	const auto Action = Durin::Testing::MakePhysicsCookBuildAction(Baseline);
	ASSERT_TRUE(Action);
	const auto Bytes = Action->GetCanonicalBytes();
	ASSERT_FALSE(Bytes.empty());

	const auto Repeated = Durin::Testing::MakePhysicsCookBuildAction(Baseline);
	ASSERT_TRUE(Repeated);
	EXPECT_TRUE(std::ranges::equal(Bytes, Repeated->GetCanonicalBytes()));
	auto MissingIdentity = Baseline;
	MissingIdentity.BuilderVersion = 0;
	EXPECT_FALSE(Durin::Testing::MakePhysicsCookBuildAction(MissingIdentity));
	const auto BaselineKey = Action->GetKey();

	auto ExpectChanged = [&](auto Mutate)
	{
		Durin::Testing::FPhysicsCookKeyInput Changed = Baseline;
		Mutate(Changed);
		const auto Action = Durin::Testing::MakePhysicsCookBuildAction(Changed);
		ASSERT_TRUE(Action);
		EXPECT_NE(Action->GetKey(), BaselineKey);
	};
	ExpectChanged([](auto& Value) { ++Value.GeometryHash.HashLow; });
	ExpectChanged([](auto& Value) {
		Value.SourceMode = Durin::EBodySetupCollisionSourceMode::None;
	});
	ExpectChanged([](auto& Value) { ++Value.WeldToleranceBits; });
	ExpectChanged([](auto& Value) { ++Value.BuilderVersion; });
	ExpectChanged([](auto& Value) { Value.BuilderVersion ^= uint64{1} << 63; });
	ExpectChanged([](auto& Value) { ++Value.FunctionVersion; });
	ExpectChanged([](auto& Value) { ++Value.OutputSchemaVersion; });
}

TEST(FStaticMeshDerivedDataContractTests, KeyRejectionOwnsTargetAndHasNoPartialOutput)
{
	using namespace Durin;
	auto Render = MakeKeyInput();
	Render.TargetPlatform = static_cast<EAssetPayloadTargetPlatform>(99);
	const auto RenderBytes = BuildStaticMeshDerivedDataKeyBytes(Render);
	const auto RenderKey = BuildStaticMeshDerivedDataKey(Render);
	Render = {};
	ASSERT_FALSE(RenderBytes);
	ASSERT_FALSE(RenderKey);
	EXPECT_EQ(RenderBytes.error().Code, EStaticMeshBuildKeyError::UnsupportedTarget);
	EXPECT_EQ(RenderKey.error().Code, EStaticMeshBuildKeyError::UnsupportedTarget);
	EXPECT_EQ(RenderBytes.error().TargetPlatform, static_cast<EAssetPayloadTargetPlatform>(99));
	EXPECT_EQ(RenderKey.error().TargetPlatform, static_cast<EAssetPayloadTargetPlatform>(99));
	auto Collision = MakeCollisionKeyInput();
	Collision.TargetPlatform = EAssetPayloadTargetPlatform::Unknown;
	const auto CollisionAction = Testing::MakePhysicsCookBuildAction(Collision);
	ASSERT_FALSE(CollisionAction);
	EXPECT_EQ(CollisionAction.error().Code, Testing::EPhysicsCookKeyError::UnsupportedTarget);
	EXPECT_EQ(CollisionAction.error().TargetPlatform, EAssetPayloadTargetPlatform::Unknown);
}
