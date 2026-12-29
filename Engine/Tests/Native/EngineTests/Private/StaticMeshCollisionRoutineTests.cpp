#include "StaticMesh/DebugTriangle.h"
#include "StaticMesh/StaticMeshDerivedDataKeyTestSupport.h"
#include "Physics/PhysicsDerivedData.h"
#include "StaticMesh/StaticMeshBuildTestSupport.h"
#include "Diagnostics/StaticMeshPayloadInspection.h"
#include <gtest/gtest.h>

#include "DObject/ObjectLifecycle.h"
#include "Hash/XxHash.h"
#include "Misc/Paths.h"
#include "NativeTestSupport.h"
#include "Physics/BodySetup.h"
#include "Serialization/Archive.h"
#include "StaticMesh/StaticMesh.h"
#include "StaticMesh/StaticMeshBuild.h"
#include "AssetForge/Builtins/StaticMeshImport.h"
#include "StaticMesh/StaticMeshResources.h"

#define DURIN_STATIC_MESH_COLLISION_ROUTINE_TEST(Suite, Name) GTEST_TEST(Suite, Name)

namespace
{
	using namespace Durin;

	auto EncodeCollisionPayload(
		const FPhysicsCollisionPayloadData& Payload,
		EAssetPayloadTargetPlatform Platform,
		Durin::FByteBuffer& OutBytes,
		std::string& OutError) -> bool
	{
		Durin::FByteBuffer Candidate;
		FCanonicalMemoryWriter Ar(Candidate,
			EArchivePurpose::DerivedDataPayload,
			{.Target = {Platform == EAssetPayloadTargetPlatform::Win64 ? "Win64" : "", "Game"}});
		const_cast<FPhysicsCollisionPayloadData&>(Payload).Serialize(Ar);
		OutError = Ar.IsError() ? Ar.GetFailure()->Message : std::string{};
		if (Ar.IsError()) return false;
		OutBytes = std::move(Candidate);
		return true;
	}

	auto DecodeCollisionPayload(
		FByteView Bytes,
		EAssetPayloadTargetPlatform Platform,
		FPhysicsCollisionPayloadData& OutPayload) -> std::expected<void, FArchiveFailure>
	{
		FPhysicsCollisionPayloadData Candidate;
		FCanonicalMemoryReader Ar(Bytes,
			EArchivePurpose::DerivedDataPayload,
			{.Target = {Platform == EAssetPayloadTargetPlatform::Win64 ? "Win64" : "", "Game"}});
		Candidate.Serialize(Ar);
		if (Ar.IsError() || !RequireArchiveEnd(Ar))
			return std::unexpected(*Ar.GetFailure());
		OutPayload = std::move(Candidate);
		return {};
	}

	template <typename T>
	auto WriteLittleEndian(Durin::FByteBuffer& Bytes, size_t Offset, T Value) -> void
	{
		using U = std::make_unsigned_t<T>;
		const U Bits = static_cast<U>(Value);
		for (size_t Byte = 0; Byte < sizeof(T); ++Byte)
			Bytes[Offset + Byte] = static_cast<std::byte>(Bits >> (Byte * 8));
	}
}

DURIN_STATIC_MESH_COLLISION_ROUTINE_TEST(FPhysicsCookedCollisionStage3Tests, ProductionKeyAndPayloadMatchFrozenGoldenBytes)
{
	const Testing::FPhysicsCookKeyInput KeyInput{
		.GeometryHash = {0x1111222233334444ull, 0xaaaabbbbccccddddull},
		.SourceMode = EBodySetupCollisionSourceMode::TriangleMeshFromLOD0,
		.WeldToleranceBits = std::bit_cast<uint32>(1.0e-5f),
		.BuilderVersion = 0x123456789abcdef0ull,
		.TargetPlatform = EAssetPayloadTargetPlatform::Win64};
	std::string Error;
	const auto Action = Testing::MakePhysicsCookBuildAction(KeyInput);
	ASSERT_TRUE(Action);
	const auto KeyBytes = Action->GetCanonicalBytes();
	EXPECT_EQ(KeyBytes.size(), 399u);
	EXPECT_EQ(FXxHash128::HashBuffer(KeyBytes).ToString(), "8ab2887b8dd4b1edca2e8142bf3cfa6f");
	EXPECT_EQ(Action->GetKey().ToString(),
		"8ab2887b8dd4b1edca2e8142bf3cfa6f");

	const FVector3 Positions[] = {{1, 1, 1}, {-1, -1, 1}, {-1, 1, -1}, {1, -1, -1}};
	const uint32 Indices[] = {0, 2, 1, 0, 1, 3, 0, 3, 2, 1, 2, 3};
	const auto Geometry = FCollisionGeometryRef::BuildTriangleMesh(Positions, Indices);
	ASSERT_TRUE(Geometry.IsValid());
	FPhysicsCollisionPayloadData Payload;
	ASSERT_TRUE(MakePhysicsCollisionPayloadData(Geometry, Payload));
	Durin::FByteBuffer First;
	Durin::FByteBuffer Second;
	ASSERT_TRUE(EncodeCollisionPayload(
		Payload, EAssetPayloadTargetPlatform::Win64, First, Error)) << Error;
	ASSERT_TRUE(EncodeCollisionPayload(
		Payload, EAssetPayloadTargetPlatform::Win64, Second, Error)) << Error;
	EXPECT_EQ(First, Second);
	EXPECT_EQ(First.size(), 336u);
	const auto SavedIndices = Payload.Indices;
	const auto SavedOrdinals = Payload.SourceOrdinals;
	const auto SavedLeaves = Payload.LeafTriangles;
	FCountingArchive Counter(EArchivePurpose::DerivedDataPayload, {.Target = {"Win64", "Game"}});
	Payload.Serialize(Counter);
	ASSERT_FALSE(Counter.IsError()) << Counter.GetError();
	EXPECT_EQ(Counter.Tell(), First.size());
	FHashingArchive Hasher(EArchivePurpose::DerivedDataPayload, {.Target = {"Win64", "Game"}});
	Payload.Serialize(Hasher);
	ASSERT_FALSE(Hasher.IsError());
	EXPECT_EQ(Hasher.Finalize(), FXxHash128::HashBuffer(First));
	EXPECT_EQ(Payload.Indices, SavedIndices);
	EXPECT_EQ(Payload.SourceOrdinals, SavedOrdinals);
	EXPECT_EQ(Payload.LeafTriangles, SavedLeaves);
	for (size_t Size = 0; Size < First.size(); ++Size)
	{
		FPhysicsCollisionPayloadData Discarded;
		FCanonicalMemoryReader Reader(FByteView(First).first(Size),
			EArchivePurpose::DerivedDataPayload,
			{.Target = {"Win64", "Game"}});
		Discarded.Serialize(Reader);
		ASSERT_TRUE(Reader.IsError()) << Size;
	}
	FByteBuffer Adjacent = First;
	Adjacent.insert(Adjacent.end(), First.begin(), First.end());
	FCanonicalMemoryReader Parent(Adjacent, EArchivePurpose::DerivedDataPayload, {.Target = {"Win64", "Game"}});
	FPhysicsCollisionPayloadData Replaced = Payload;
	Replaced.Nodes.push_back({});
	Replaced.Serialize(Parent);
	ASSERT_FALSE(Parent.IsError()) << Parent.GetError();
	EXPECT_EQ(Replaced.Nodes.size(), Payload.Nodes.size());
	EXPECT_EQ(Parent.GetRemainingPayloadBytes(), First.size());
	EXPECT_FALSE(RequireArchiveEnd(Parent));
	FByteBuffer OverflowBytes = First;
	WriteLittleEndian<uint64>(OverflowBytes, PhysicsCollisionPayloadHeaderSize + 24, std::numeric_limits<uint64>::max());
	WriteLittleEndian<uint64>(OverflowBytes, 44, FXxHash64::HashBuffer(FByteView(OverflowBytes).subspan(PhysicsCollisionPayloadHeaderSize)).HashValue);
	FCanonicalMemoryReader OverflowReader(OverflowBytes,
		EArchivePurpose::DerivedDataPayload,
		{.Target = {"Win64", "Game"}});
	FPhysicsCollisionPayloadData Discarded;
	Discarded.Serialize(OverflowReader);
	ASSERT_TRUE(OverflowReader.IsError());
	EXPECT_EQ(OverflowReader.GetFailure()->Code, EArchiveFailureCode::Overflow);
	EXPECT_TRUE(Discarded.Positions.empty());

	EXPECT_EQ(FXxHash128::HashBuffer(First).ToString(), "fd9b1d8ebeb683486f5347cffcea4884");
	FPhysicsCollisionPayloadData Decoded;
	ASSERT_TRUE(DecodeCollisionPayload(
		First, EAssetPayloadTargetPlatform::Win64, Decoded));
	FCollisionGeometryRef RoundTrip;
	ASSERT_TRUE(MakePhysicsCollisionGeometry(Decoded, RoundTrip));
	EXPECT_EQ(RoundTrip.GetTriangleCount(), Geometry.GetTriangleCount());
	EXPECT_EQ(RoundTrip.GetNodeCount(), Geometry.GetNodeCount());
	for (const uint32 Schema : {PhysicsCollisionPayloadSchemaVersion - 1, PhysicsCollisionPayloadSchemaVersion + 1})
	{
		FByteBuffer Incompatible = First;
		WriteLittleEndian<uint32>(Incompatible, 4, Schema);
		FPhysicsCollisionPayloadData Rejected;
		FCanonicalMemoryReader Reader(Incompatible, EArchivePurpose::DerivedDataPayload, {.Target = {"Win64", "Game"}});
		Rejected.Serialize(Reader);
		ASSERT_TRUE(Reader.IsError());
		EXPECT_EQ(Reader.GetFailure()->Code, EArchiveFailureCode::UnsupportedVersion);
	}
	Durin::FByteBuffer Corrupt = First;
	Corrupt.back() ^= std::byte{0x80};
	FPhysicsCollisionPayloadData Preserved = Decoded;
	EXPECT_FALSE(DecodeCollisionPayload(
		Corrupt, EAssetPayloadTargetPlatform::Win64, Preserved));
	EXPECT_EQ(Preserved.Indices, Decoded.Indices);
}

DURIN_STATIC_MESH_COLLISION_ROUTINE_TEST(FPhysicsCookedCollisionStage5Tests, InspectionReportsBoundedReadOnlyCollisionFacts)
{
	const std::filesystem::path Source = std::filesystem::path(DURIN_TEST_DATA_DIR) / "MultiSection.gltf";
	const auto Created = AssetForge::Builtins::CreateTransientStaticMeshFromFile(Source.generic_string(), nullptr, "M3CollisionInspectionFixture");
	ASSERT_TRUE(Created) << Created.error();
	auto* Mesh = *Created;
	ASSERT_NE(Mesh, nullptr);
	Mesh->FinishCompilation();
	Mesh->SetCollisionSourceMode(EBodySetupCollisionSourceMode::TriangleMeshFromLOD0);
	StaticMeshBuildTestSupport::FinishMeshBuildForTests(*Mesh);
	ASSERT_NE(Mesh->GetCollisionBuildStatus(), Durin::EPhysicsMeshBuildStatus::Failed)
		<< (Mesh->GetCollisionBuildError() ? *Mesh->GetCollisionBuildError() : std::string{});
	const FStaticMeshCollisionInspection Inspection = InspectStaticMeshCollision(*Mesh);
	EXPECT_EQ(Inspection.Mode, EBodySetupCollisionSourceMode::TriangleMeshFromLOD0);
	EXPECT_EQ(Inspection.Policy, EBodySetupCollisionQueryPolicy::SimpleAndComplex);
	EXPECT_TRUE(Inspection.bHasGeometry);
	EXPECT_EQ(Inspection.GeometryKind, ECollisionGeometryKind::TriangleMesh);
	EXPECT_GT(Inspection.SourceTriangles, 0u);
	EXPECT_GT(Inspection.RetainedTriangles, 0u);
	EXPECT_EQ(Inspection.SourceTriangles,
		Inspection.RetainedTriangles + Inspection.RemovedTriangles);
	EXPECT_GT(Inspection.Nodes, 0u);
	EXPECT_TRUE(Inspection.Bounds.has_value());
	EXPECT_GT(Inspection.RuntimeBytes, 0u);
	EXPECT_EQ(Inspection.BuilderVersion, FCollisionCookedData::GetBuildVersion());
	EXPECT_EQ(Inspection.SchemaVersion, PhysicsCollisionPayloadSchemaVersion);
	MarkObjectHierarchyAsGarbage(Mesh);
	CollectGarbage(Durin::EObjectFlags::Standalone);
}

DURIN_STATIC_MESH_COLLISION_ROUTINE_TEST(FPhysicsCookedCollisionStage3Tests, StaticMeshAuthorshipInvalidatesFailedCollisionAndRetries)
{
	const std::string PreviousCache = FPaths::DerivedDataCacheDir();
	const std::filesystem::path Cache = Testing::GetTestWorkDirectory() / "CollisionDDC";
	Testing::RemoveTestWorkDirectory(Cache);
	FPaths::SetDerivedDataCacheDir(Cache.generic_string());
	DStaticMesh* Mesh = Durin::Testing::CreateDebugTriangle();
	ASSERT_NE(Mesh, nullptr);
	Mesh->SetCollisionSourceMode(EBodySetupCollisionSourceMode::TriangleMeshFromLOD0);
	StaticMeshBuildTestSupport::FinishMeshBuildForTests(*Mesh);
	ASSERT_NE(Mesh->GetCollisionBuildStatus(), Durin::EPhysicsMeshBuildStatus::Failed)
		<< (Mesh->GetCollisionBuildError() ? *Mesh->GetCollisionBuildError() : std::string{});
	DBodySetup* Setup = Mesh->GetBodySetup();
	ASSERT_NE(Setup, nullptr);
	EXPECT_EQ(Setup->GetCollisionSourceMode(),
		EBodySetupCollisionSourceMode::TriangleMeshFromLOD0);
	FCollisionGeometryRef FirstGeometry;
	ASSERT_TRUE(Setup->BuildComplexGeometry(FirstGeometry));
	const uint64 FirstIdentity = FirstGeometry.GetIdentity();
	Mesh->RebuildCollision();
	StaticMeshBuildTestSupport::FinishMeshBuildForTests(*Mesh);
	ASSERT_EQ(Mesh->GetCollisionBuildStatus(), EPhysicsMeshBuildStatus::Ready);
	FCollisionGeometryRef CachedGeometry;
	ASSERT_TRUE(Setup->BuildComplexGeometry(CachedGeometry));
	EXPECT_NE(CachedGeometry.GetIdentity(), FirstIdentity);
	EXPECT_EQ(CachedGeometry.GetTriangleCount(), FirstGeometry.GetTriangleCount());

	const auto* RenderData = Mesh->GetRenderData();
	Mesh->SetCollisionSourceMode(EBodySetupCollisionSourceMode::ConvexHullFromLOD0);
	StaticMeshBuildTestSupport::FinishMeshBuildForTests(*Mesh);
	EXPECT_EQ(Setup->GetCollisionSourceMode(), EBodySetupCollisionSourceMode::ConvexHullFromLOD0);
	EXPECT_EQ(Mesh->GetCollisionBuildStatus(), EPhysicsMeshBuildStatus::Failed);
	const auto Rejected = Mesh->GetCollisionBuildError();
	ASSERT_TRUE(Rejected);

	EXPECT_FALSE(Rejected->empty());
	FCollisionGeometryRef Preserved;
	EXPECT_FALSE(Setup->BuildComplexGeometry(Preserved));
	EXPECT_FALSE(Setup->BuildSimpleGeometry(Preserved));
	EXPECT_EQ(Mesh->GetRenderData(), RenderData);
	Mesh->RebuildCollision();
	StaticMeshBuildTestSupport::FinishMeshBuildForTests(*Mesh);
	EXPECT_EQ(Mesh->GetCollisionBuildStatus(), EPhysicsMeshBuildStatus::Failed);
	Mesh->SetCollisionSourceMode(EBodySetupCollisionSourceMode::TriangleMeshFromLOD0);
	StaticMeshBuildTestSupport::FinishMeshBuildForTests(*Mesh);
	EXPECT_EQ(Mesh->GetCollisionBuildStatus(), EPhysicsMeshBuildStatus::Ready);
	EXPECT_FALSE(Mesh->GetCollisionBuildError());
	EXPECT_TRUE(Setup->BuildComplexGeometry(Preserved));
	Mesh->SetCollisionQueryPolicy(EBodySetupCollisionQueryPolicy::ComplexOnly);
	StaticMeshBuildTestSupport::FinishMeshBuildForTests(*Mesh);
	ASSERT_NE(Mesh->GetCollisionBuildStatus(), Durin::EPhysicsMeshBuildStatus::Failed)
		<< (Mesh->GetCollisionBuildError() ? *Mesh->GetCollisionBuildError() : std::string{});
	EXPECT_EQ(Setup->GetCollisionQueryPolicy(), EBodySetupCollisionQueryPolicy::ComplexOnly);
	Mesh->SetCollisionSourceMode(EBodySetupCollisionSourceMode::None);
	StaticMeshBuildTestSupport::FinishMeshBuildForTests(*Mesh);
	ASSERT_NE(Mesh->GetCollisionBuildStatus(), Durin::EPhysicsMeshBuildStatus::Failed)
		<< (Mesh->GetCollisionBuildError() ? *Mesh->GetCollisionBuildError() : std::string{});
	EXPECT_FALSE(Setup->BuildComplexGeometry(Preserved));
	FPaths::SetDerivedDataCacheDir(PreviousCache);
	MarkObjectHierarchyAsGarbage(Mesh);
	CollectGarbage(Durin::EObjectFlags::Standalone);
}
