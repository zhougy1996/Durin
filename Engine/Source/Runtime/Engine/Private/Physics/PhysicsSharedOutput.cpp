#include "PhysicsSharedOutput.h"
#if DURIN_WITH_EDITOR
#include "Physics/PhysicsDerivedData.h"
#include "Asset/CookedAsset.h"
#include "Serialization/MemoryArchive.h"

namespace Durin::PhysicsPrivate
{
	using namespace DerivedData;
	namespace
	{
		constexpr uint64 MaximumMetadataBytes = 20 + 2 * (4 + 48 + 7 * 4);
		struct FArrayDescriptor
		{
			FSharedByteBuffer FCollisionCookedBlocks::*Member;
			uint64 ElementSize;
		};
		constexpr std::array Arrays{
			FArrayDescriptor{&FCollisionCookedBlocks::Vertices, sizeof(FVector3)},
			FArrayDescriptor{&FCollisionCookedBlocks::Triangles, sizeof(FCollisionGeometryTriangle)},
			FArrayDescriptor{&FCollisionCookedBlocks::Nodes, sizeof(FCollisionGeometryNode)},
			FArrayDescriptor{&FCollisionCookedBlocks::LeafTriangles, sizeof(uint32)},
			FArrayDescriptor{&FCollisionCookedBlocks::HullPlanes, sizeof(FCollisionHullPlane)},
			FArrayDescriptor{&FCollisionCookedBlocks::HullHalfEdges, sizeof(FCollisionHullHalfEdge)},
			FArrayDescriptor{&FCollisionCookedBlocks::HullFaces, sizeof(FCollisionHullFace)}};
		auto ValueId(size_t Geometry, size_t Array) -> FValueId
		{ return FValueId::FromName("Durin.Physics.CollisionBlock").MakeIndexed(uint32(Geometry * Arrays.size() + Array)); }
		auto ValidSettings(EBodySetupCollisionSourceMode Mode) -> bool
		{
			return (Mode == EBodySetupCollisionSourceMode::None || Mode == EBodySetupCollisionSourceMode::ConvexHullFromLOD0
				|| Mode == EBodySetupCollisionSourceMode::TriangleMeshFromLOD0);
		}
		auto ActiveArray(size_t Array, size_t Geometry) -> bool
		{
			return Array < 2 || (Geometry == 0 ? Array >= 4 : Array == 2 || Array == 3);
		}
	}

	auto PrepareSharedOutput(const FBuildOutput& Output, EBodySetupCollisionSourceMode Mode,
		FCookLayout& Layout) -> std::string
	{
		const auto Metadata = GetBuildMetadataPayload(Output);
		if (!ValidSettings(Mode) || Output.GetSchema() != "Physics.CollisionOutput" || Output.GetSchemaVersion() != 3
			|| Metadata.GetSize() > MaximumMetadataBytes
			|| !Output.CheckLimits({.MaximumTotalBytes = MaximumPhysicsCollisionPayloadBytes}))
			return "Collision output schema, settings or size is invalid.";
		FMemoryReader Reader(Metadata.GetBytes(), {.MaximumTotalBytes = MaximumMetadataBytes});
		uint32 Platform = 0, Profile = 0, SourceMode = 0;
		std::array<uint32, 2> Present{};
		if (!Reader.ReadInteger<uint32>(Platform) || !Reader.ReadInteger<uint32>(Profile) || !Reader.ReadInteger<uint32>(SourceMode)
			|| !Reader.ReadInteger<uint32>(Present[0]) || !Reader.ReadInteger<uint32>(Present[1])
			|| Platform != uint32(ECookTargetPlatform::Win64) || Profile != uint32(ECookTargetProfile::Game)
			|| SourceMode != uint32(Mode)
			|| Present[0] != uint32(Mode == EBodySetupCollisionSourceMode::ConvexHullFromLOD0)
			|| Present[1] != uint32(Mode == EBodySetupCollisionSourceMode::TriangleMeshFromLOD0))
			return "Collision output header or geometry presence is invalid.";
		size_t ValueCount = 0;
		if (Mode != EBodySetupCollisionSourceMode::None)
		{
			Layout.bSimple = Present[0] != 0;
			const size_t Geometry = Layout.bSimple ? 0 : 1;
			FCollisionCookedBlocks Blocks;
			uint32 Kind = 0;
			if (!Reader.ReadInteger<uint32>(Kind) || Kind != uint32(Geometry == 0
				? ECollisionGeometryKind::ConvexHull : ECollisionGeometryKind::TriangleMesh))
				return "Collision output geometry kind is invalid.";
			Blocks.Kind = ECollisionGeometryKind(Kind);
			for (uint32 Axis = 0; Axis < 3; ++Axis)
				if (!Reader.ReadFloat(Blocks.LocalMin[Axis])) return "Collision output bounds are truncated.";
			for (uint32 Axis = 0; Axis < 3; ++Axis)
				if (!Reader.ReadFloat(Blocks.LocalMax[Axis])) return "Collision output bounds are truncated.";
			for (size_t Array = 0; Array < Arrays.size(); ++Array)
			{
				const auto& Descriptor = Arrays[Array];
				uint32 Count = 0;
				if (!Reader.ReadInteger<uint32>(Count)) return "Collision output array count is truncated.";
				const auto* Value = Output.FindValue(ValueId(Geometry, Array));
				if (!ActiveArray(Array, Geometry))
				{
					if (Count || Value) return "Collision output contains an inactive array.";
					continue;
				}
				if (!Count || !Value || Value->GetRawSize() != uint64(Count) * Descriptor.ElementSize)
					return "Collision output array size is invalid.";
				Blocks.*Descriptor.Member = Value->GetData();
				++ValueCount;
			}
			Layout.Geometry = FCollisionCookedData::ValidateBlocks(std::move(Blocks));
			if (!Layout.Geometry)
				return "Collision output array semantics are invalid.";
		}
		if (!Reader.IsAtEnd() || Output.GetValues().size() != ValueCount)
			return "Collision output contains extra metadata or arrays.";

		return {};
	}

	auto WriteSharedOutput(DerivedData::FBuildOutputWriter Output, FCollisionCookedData Cooked, EBodySetupCollisionSourceMode Mode)
		-> std::string
	{
		if (!ValidSettings(Mode) || bool(Cooked) != (Mode != EBodySetupCollisionSourceMode::None))
			return "Collision recipe presence or settings are invalid.";
		FByteBuffer MetadataStorage;
		FMemoryWriter Metadata(MetadataStorage, {.MaximumTotalBytes = MaximumMetadataBytes});
		Metadata.WriteInteger(uint32(ECookTargetPlatform::Win64)); Metadata.WriteInteger(uint32(ECookTargetProfile::Game));
		Metadata.WriteInteger(uint32(Mode));
		Metadata.WriteInteger<uint32>(Mode == EBodySetupCollisionSourceMode::ConvexHullFromLOD0);
		Metadata.WriteInteger<uint32>(Mode == EBodySetupCollisionSourceMode::TriangleMeshFromLOD0);
		if (Cooked)
		{
			const auto Blocks = Cooked.GetBlocks();
			const size_t Geometry = Mode == EBodySetupCollisionSourceMode::ConvexHullFromLOD0 ? 0 : 1;
			Metadata.WriteInteger(uint32(Blocks.Kind));
			for (uint32 Axis = 0; Axis < 3; ++Axis) Metadata.WriteFloat<double>(Blocks.LocalMin[Axis]);
			for (uint32 Axis = 0; Axis < 3; ++Axis) Metadata.WriteFloat<double>(Blocks.LocalMax[Axis]);
			for (size_t Array = 0; Array < Arrays.size(); ++Array)
			{
				const auto& Descriptor = Arrays[Array];
				const auto& Block = Blocks.*Descriptor.Member;
				if (Block.GetSize() % Descriptor.ElementSize || Block.GetSize() / Descriptor.ElementSize > std::numeric_limits<uint32>::max())
					return "Collision recipe array size exceeds its bound.";
				Metadata.WriteInteger<uint32>(uint32(Block.GetSize() / Descriptor.ElementSize));
				if (ActiveArray(Array, Geometry)) Output.AddValue(ValueId(Geometry, Array), Block);
			}
		}
		if (Metadata.IsError()) return "Collision metadata exceeds its bound.";
		auto Meta = MakeBuildMetadata(FSharedByteBuffer::Take(std::move(MetadataStorage)));
		if (!Meta || !Output.AddMeta(FValueId::FromName("Metadata"), std::move(*Meta))) return "Collision metadata is invalid.";
		return {};
	}

	auto AssembleSharedOutput(const FCookLayout& Layout, FPhysicsCookResult& Result) -> std::string
	{
		if (!Layout.Geometry) return {};
		auto Cooked = Layout.Geometry->MakeNative();
		if (!Cooked) return "Collision output assembly failed.";
		auto Published = FCollisionGeometryRef::MakeCooked(std::move(Cooked));
		if (!Published) return "Collision output publication failed.";
		(Layout.bSimple ? Result.Simple : Result.Complex) = std::move(Published);
		return {};
	}
}
#endif
