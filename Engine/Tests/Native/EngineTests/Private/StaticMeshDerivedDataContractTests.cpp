#include "StaticMesh/StaticMeshDerivedDataKeyTestSupport.h"

#include "Runtime/Engine/Private/Physics/PhysicsCookDerivedDataKey.h"
#include <gtest/gtest.h>

#include "StaticMesh/StaticMeshDerivedData.h"
#include "Runtime/Engine/Private/StaticMesh/StaticMeshDerivedDataKey.h"
#include "StaticMesh/StaticMeshResources.h"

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

TEST(FStaticMeshDerivedDataContractTests, KeyEncodingIsCanonicalAndDeterministic)
{
	const Durin::Testing::FStaticMeshBuildKeyInput Input = MakeKeyInput();
	const Durin::FByteBuffer First =
		Durin::Testing::BuildStaticMeshDerivedDataKeyBytes(Input).value();
	ASSERT_FALSE(First.empty());
	const Durin::FByteBuffer Second =
		Durin::Testing::BuildStaticMeshDerivedDataKeyBytes(Input).value();


	EXPECT_EQ(First, Second);
	EXPECT_EQ(Durin::Testing::BuildStaticMeshDerivedDataKey(Input).value().ToString(),
		"158d60232650c33ef1889412ec2ad8f1");
}

TEST(FStaticMeshDerivedDataContractTests, EverySemanticInputChangesTheKey)
{
	const Durin::Testing::FStaticMeshBuildKeyInput Baseline = MakeKeyInput();
	const Durin::FCacheKeyProxy BaselineKey =
		Durin::Testing::BuildStaticMeshDerivedDataKey(Baseline).value();

	auto ExpectChanged = [&](auto Mutate)
	{
		Durin::Testing::FStaticMeshBuildKeyInput Changed = Baseline;
		Mutate(Changed);
		const auto Key = Durin::Testing::BuildStaticMeshDerivedDataKey(Changed);
		if (Changed.TargetPlatform == Durin::EAssetPayloadTargetPlatform::Unknown)
		{
			ASSERT_FALSE(Key);
			EXPECT_EQ(Key.error().Code, Durin::Testing::EStaticMeshBuildKeyError::UnsupportedTarget);
		}
		else
		{
			ASSERT_TRUE(Key);
			EXPECT_NE(*Key, BaselineKey);
		}
	};

	ExpectChanged([](auto& Value) { ++Value.SourceHash.HashLow; });
	ExpectChanged([](auto& Value) { ++Value.ReconciliationHash.HashLow; });
	ExpectChanged([](auto& Value) { ++Value.BuilderVersion; });
	ExpectChanged([](auto& Value) { Value.BuilderVersion ^= uint64{1} << 63; });
	ExpectChanged([](auto& Value) { ++Value.FunctionVersion; });
	ExpectChanged([](auto& Value) { ++Value.OutputSchemaVersion; });
	ExpectChanged([](auto& Value) { ++Value.MaterialSlotCount; });
	ExpectChanged([](auto& Value) { Value.TargetPlatform = Durin::EAssetPayloadTargetPlatform::Unknown; });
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
	EXPECT_EQ(Action->GetFunction().Version, Durin::PhysicsCollisionBuildFunctionVersion);
	const auto& Constants = Action->GetConstants();
	const auto Identity = std::ranges::find(Constants, "BuilderVersion", &Durin::DerivedData::FBuildConstant::Name);
	ASSERT_NE(Identity, Constants.end());
	ASSERT_NE(std::get_if<uint64>(&Identity->Value), nullptr);
	EXPECT_EQ(*std::get_if<uint64>(&Identity->Value), Baseline.BuilderVersion);
	auto MissingIdentity = Baseline;
	MissingIdentity.BuilderVersion = 0;
	EXPECT_FALSE(Durin::Testing::MakePhysicsCookBuildAction(MissingIdentity));
	EXPECT_EQ(std::ranges::find(Constants, "QueryPolicy", &Durin::DerivedData::FBuildConstant::Name), Constants.end());
	const auto BaselineKey = Action->GetKey();
	EXPECT_EQ(BaselineKey.ToString(), "11aa7e1de294855eb7dd08c48ac21c38");

	auto ExpectChanged = [&](auto Mutate)
	{
		Durin::Testing::FPhysicsCookKeyInput Changed = Baseline;
		Mutate(Changed);
		const auto Action = Durin::Testing::MakePhysicsCookBuildAction(Changed);
		if (Changed.TargetPlatform == Durin::EAssetPayloadTargetPlatform::Unknown)
		{
			ASSERT_FALSE(Action);
			EXPECT_EQ(Action.error().Code, Durin::Testing::EPhysicsCookKeyError::UnsupportedTarget);
		}
		else
		{
			ASSERT_TRUE(Action);
			EXPECT_NE(Action->GetKey(), BaselineKey);
		}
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
	ExpectChanged([](auto& Value) {
		Value.TargetPlatform = Durin::EAssetPayloadTargetPlatform::Unknown;
	});
}

TEST(FStaticMeshDerivedDataContractTests, FormatConstantsRemainWithinReaderLimits)
{
	EXPECT_EQ(Durin::StaticMeshPayloadHeaderSize, 60u);
	EXPECT_EQ(Durin::StaticMeshPayloadChunkEntrySize, 32u);
	EXPECT_EQ(Durin::StaticMeshPayloadAlignment, 16u);
	EXPECT_GE(Durin::MaximumStaticMeshPayloadChunks, 6u);
	EXPECT_GE(Durin::MaxStaticMeshUVChannels, 4u);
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
	Collision = MakeCollisionKeyInput();
	ASSERT_FALSE(CollisionAction);
	EXPECT_EQ(CollisionAction.error().Code, Testing::EPhysicsCookKeyError::UnsupportedTarget);
	EXPECT_EQ(CollisionAction.error().TargetPlatform, EAssetPayloadTargetPlatform::Unknown);
	const auto Valid = Testing::MakePhysicsCookBuildAction(Collision);
	ASSERT_TRUE(Valid);
	EXPECT_TRUE(Valid->GetKey().IsValid());
}

TEST(FStaticMeshDerivedDataContractTests, BuilderIdentityIsAConstantIndependentOfFunctionVersion)
{
	using namespace Durin;
	const auto Input = MakeKeyInput();
	const auto Baseline = MakeStaticMeshBuildAction(Input);
	ASSERT_TRUE(Baseline);
	EXPECT_EQ(Baseline->GetFunction().Version, StaticMeshRenderBuildFunctionVersion);
	const auto& Constants = Baseline->GetConstants();
	const auto It = std::ranges::find(Constants, "BuilderVersion", &DerivedData::FBuildConstant::Name);
	ASSERT_NE(It, Constants.end());
	const auto* Identity = std::get_if<uint64>(&It->Value);
	ASSERT_NE(Identity, nullptr);
	EXPECT_EQ(*Identity, Input.BuilderVersion);
	auto Changed = Input;
	Changed.BuilderVersion ^= uint64{1} << 63;
	const auto Other = MakeStaticMeshBuildAction(Changed);
	ASSERT_TRUE(Other);
	EXPECT_EQ(Other->GetFunction(), Baseline->GetFunction());
	EXPECT_NE(Other->GetKey(), Baseline->GetKey());
	Changed.BuilderVersion = 0;
	EXPECT_FALSE(MakeStaticMeshSessionDefinition(1, 0));
	EXPECT_FALSE(MakeStaticMeshBuildAction(Changed));
}
