#pragma once

#include "CoreMinimal.h"

#include "Collision/CollisionShape.h"
#include "Math/Transform.h"

namespace Durin
{
	struct FPhysicsQueryHit;

	struct FCollisionGeometryChild;

	// Identifies the immutable payload behind a geometry reference without exposing storage.
	enum class ECollisionGeometryKind : uint8
	{
		Primitive = 0,
		Compound = 1,
		ConvexHull = 2,
		TriangleMesh = 3
	};

	// Stable indexed triangle retained by hull and mesh resources.
	struct FCollisionGeometryTriangle
	{
		uint32 First = 0;
		uint32 Second = 0;
		uint32 Third = 0;
		uint32 SourceOrdinal = 0;
	};

	// Frozen 32-byte deterministic binary BVH node. Leaf counts carry the high-bit marker.
	struct FCollisionGeometryNode
	{
		FVector3f Minimum{0.0f};
		uint32 First = 0;
		FVector3f Maximum{0.0f};
		uint32 CountOrSecond = 0;

		auto IsLeaf() const -> bool { return (CountOrSecond & 0x80000000u) != 0; }
		auto GetLeafCount() const -> uint32 { return CountOrSecond & 0x7fffffffu; }
	};

	struct FCollisionHullPlane
	{
		FVector3f Normal{0.0f};
		float Distance = 0.0f;
	};

	struct FCollisionHullHalfEdge
	{
		uint32 Origin = 0;
		uint32 Twin = 0;
		uint32 Next = 0;
		uint32 Face = 0;
	};

	struct FCollisionHullFace
	{
		uint32 FirstEdge = 0;
		uint32 EdgeCount = 0;
		uint32 SourceOrdinal = 0;
		uint32 Reserved = 0;
	};

	enum class ECollisionGeometryBuildStatus : uint8
	{
		Success,
		InvalidInput,
		EmptyAfterCleanup,
		LimitExceeded,
		DepthExceeded,
		AllocationFailed,
		Cancelled
	};

	struct FCollisionGeometryBuildDiagnostics
	{
		ECollisionGeometryBuildStatus Status = ECollisionGeometryBuildStatus::InvalidInput;
		uint32 SourceVertices = 0;
		uint32 RetainedVertices = 0;
		uint32 SourceTriangles = 0;
		uint32 RetainedTriangles = 0;
		uint32 RemovedTriangles = 0;
		uint32 NodeCount = 0;
		uint32 MaximumDepth = 0;
		uint64 RetainedBytes = 0;
		uint64 EstimatedPeakBytes = 0;
		uint64 HashNanoseconds = 0;
		uint64 MatchNanoseconds = 0;
		uint64 SampleCopyNanoseconds = 0;
		uint64 TreeBuildNanoseconds = 0;
	};

	// Fixed-width array storage, including serialized blocks with no native provenance.
	struct FCollisionCookedBlocks
	{
		ECollisionGeometryKind Kind = ECollisionGeometryKind::TriangleMesh;
		FVector3 LocalMin{0.0};
		FVector3 LocalMax{0.0};
		FSharedByteBuffer Vertices;
		FSharedByteBuffer Triangles;
		FSharedByteBuffer Nodes;
		FSharedByteBuffer LeafTriangles;
		FSharedByteBuffer HullPlanes;
		FSharedByteBuffer HullHalfEdges;
		FSharedByteBuffer HullFaces;
	};

	class FCollisionCookedStorage;

	// Immutable recipe arrays without a runtime geometry identity. Copies retain the same native blocks.
	class FCollisionCookedData
	{
	public:
		// Nonzero opaque identity of the linked cooker, stable for the process lifetime.
		// Compare for equality only; this does not describe serialized payload compatibility.
		PHYSICSCORE_API static auto GetBuildVersion() -> uint64;
		FCollisionCookedData() = default;
		// Only validation can create this immutable snapshot. Native allocation can wait for admission.
		class FValidatedBlocks
		{
		public:
			PHYSICSCORE_API auto MakeNative(const std::function<bool()>& ShouldCancel = {}) const -> FCollisionCookedData;
		private:
			friend class FCollisionCookedData;
			explicit FValidatedBlocks(FCollisionCookedBlocks InBlocks) : Data(std::move(InBlocks)) {}
			FCollisionCookedBlocks Data;
		};
		PHYSICSCORE_API static auto ValidateBlocks(FCollisionCookedBlocks Blocks,
			const std::function<bool()>& ShouldCancel = {}) -> std::optional<FValidatedBlocks>;
		// Retains native arrays; constructs each serialized native array once after validation.
		PHYSICSCORE_API static auto FromBlocks(FCollisionCookedBlocks Blocks,
			const std::function<bool()>& ShouldCancel = {}) -> FCollisionCookedData;
		PHYSICSCORE_API auto GetBlocks() const -> FCollisionCookedBlocks;
		PHYSICSCORE_API static auto BuildConvexHull(
			std::span<const FVector3> Points,
			FCollisionGeometryBuildDiagnostics* Diagnostics = nullptr,
			const std::function<bool()>& ShouldCancel = {}) -> FCollisionCookedData;
		PHYSICSCORE_API static auto BuildTriangleMesh(
			std::span<const FVector3> Vertices, std::span<const uint32> Indices,
			FCollisionGeometryBuildDiagnostics* Diagnostics = nullptr,
			const std::function<bool()>& ShouldCancel = {}) -> FCollisionCookedData;
		auto IsValid() const -> bool { return Storage != nullptr; }
		explicit operator bool() const { return IsValid(); }
		PHYSICSCORE_API auto GetKind() const -> ECollisionGeometryKind;
		PHYSICSCORE_API auto GetLocalBounds(FVector3& OutMin, FVector3& OutMax) const -> bool;
		PHYSICSCORE_API auto GetRetainedBytes() const -> uint64;
		PHYSICSCORE_API auto GetVertices() const -> FSharedByteBuffer;
		PHYSICSCORE_API auto GetTriangles() const -> FSharedByteBuffer;
		PHYSICSCORE_API auto GetNodes() const -> FSharedByteBuffer;
		PHYSICSCORE_API auto GetLeafTriangles() const -> FSharedByteBuffer;
		PHYSICSCORE_API auto GetHullPlanes() const -> FSharedByteBuffer;
		PHYSICSCORE_API auto GetHullHalfEdges() const -> FSharedByteBuffer;
		PHYSICSCORE_API auto GetHullFaces() const -> FSharedByteBuffer;

	private:
		friend class FCollisionGeometryRef;
		explicit FCollisionCookedData(std::shared_ptr<const FCollisionCookedStorage> InStorage)
			: Storage(std::move(InStorage)) {}
		static auto MakeConvexHull(std::span<const FVector3> Vertices, std::span<const uint32> Indices,
			const std::function<bool()>& ShouldCancel) -> FCollisionCookedData;
		std::shared_ptr<const FCollisionCookedStorage> Storage;
	};

	class FCollisionGeometry;

	// Copyable owning reference to one validated immutable collision payload.
	class FCollisionGeometryRef
	{
	public:
		FCollisionGeometryRef() = default;
		// Publishes already cooked immutable arrays without copying their allocations.
		PHYSICSCORE_API static auto MakeCooked(FCollisionCookedData Data,
			const std::function<bool()>& ShouldCancel = {}) -> FCollisionGeometryRef;
		PHYSICSCORE_API static auto MakePrimitive(const FCollisionShape& Shape) -> FCollisionGeometryRef;
		PHYSICSCORE_API static auto MakeCompound(std::span<const FCollisionGeometryChild> Children) -> FCollisionGeometryRef;
		PHYSICSCORE_API static auto MakeConvexHull(
			std::span<const FVector3> Vertices,
			std::span<const uint32> Indices,
			const std::function<bool()>& ShouldCancel = {}) -> FCollisionGeometryRef;
		PHYSICSCORE_API static auto MakeTriangleMesh(
			std::span<const FVector3> Vertices,
			std::span<const uint32> Indices,
			std::span<const uint32> SourceOrdinals = {},
			const std::function<bool()>& ShouldCancel = {}) -> FCollisionGeometryRef;
		PHYSICSCORE_API static auto MakeCookedTriangleMesh(
			std::span<const FVector3> Vertices,
			std::span<const uint32> Indices,
			std::span<const uint32> SourceOrdinals,
			std::span<const FCollisionGeometryNode> Nodes,
			std::span<const uint32> LeafTriangles,
			const std::function<bool()>& ShouldCancel = {}) -> FCollisionGeometryRef;
		// Cancellation is borrowed for this synchronous call; cancellation never returns partial geometry.
		PHYSICSCORE_API static auto BuildConvexHull(
			std::span<const FVector3> Points,
			FCollisionGeometryBuildDiagnostics* Diagnostics = nullptr,
			const std::function<bool()>& ShouldCancel = {}) -> FCollisionGeometryRef;
		PHYSICSCORE_API static auto BuildTriangleMesh(
			std::span<const FVector3> Vertices,
			std::span<const uint32> Indices,
			FCollisionGeometryBuildDiagnostics* Diagnostics = nullptr,
			const std::function<bool()>& ShouldCancel = {}) -> FCollisionGeometryRef;
		auto IsValid() const -> bool { return Payload != nullptr; }
		explicit operator bool() const { return IsValid(); }
		PHYSICSCORE_API auto GetKind() const -> ECollisionGeometryKind;
		PHYSICSCORE_API auto GetIdentity() const -> uint64;
		PHYSICSCORE_API auto GetChildCount() const -> uint32;
		PHYSICSCORE_API auto GetChild(uint32 Index) const -> const FCollisionGeometryChild*;
		PHYSICSCORE_API auto GetVertexCount() const -> uint32;
		PHYSICSCORE_API auto GetVertex(uint32 Index) const -> const FVector3*;
		PHYSICSCORE_API auto GetTriangleCount() const -> uint32;
		PHYSICSCORE_API auto GetTriangle(uint32 Index) const -> const FCollisionGeometryTriangle*;
		PHYSICSCORE_API auto GetTriangleVertices(
			uint32 Index, FVector3& OutFirst, FVector3& OutSecond, FVector3& OutThird,
			uint32* OutSourceOrdinal = nullptr) const -> bool;
		PHYSICSCORE_API auto GetNodeCount() const -> uint32;
		PHYSICSCORE_API auto GetNode(uint32 Index) const -> const FCollisionGeometryNode*;
		PHYSICSCORE_API auto GetLeafTriangleCount() const -> uint32;
		PHYSICSCORE_API auto GetLeafTriangle(uint32 Index) const -> uint32;
		PHYSICSCORE_API auto GetHullPlaneCount() const -> uint32;
		PHYSICSCORE_API auto GetHullPlane(uint32 Index) const -> const FCollisionHullPlane*;
		PHYSICSCORE_API auto GetHullHalfEdgeCount() const -> uint32;
		PHYSICSCORE_API auto GetHullHalfEdge(uint32 Index) const -> const FCollisionHullHalfEdge*;
		PHYSICSCORE_API auto GetHullFaceCount() const -> uint32;
		PHYSICSCORE_API auto GetHullFace(uint32 Index) const -> const FCollisionHullFace*;
		PHYSICSCORE_API auto GetLocalBounds(FVector3& OutMin, FVector3& OutMax) const -> bool;
		PHYSICSCORE_API auto GetRetainedBytes() const -> uint64;

	private:
		explicit FCollisionGeometryRef(std::shared_ptr<const FCollisionGeometry> InPayload)
			: Payload(std::move(InPayload))
		{}

		std::shared_ptr<const FCollisionGeometry> Payload;
	};
	// A flat simple aggregate accepts an analytic shape or a convex resource, never both.
	// Nested aggregates and triangle meshes are rejected at construction.
	struct FCollisionGeometryChild
	{
		FCollisionShape Shape;
		FTransform LocalTransform;
		FCollisionGeometryRef Geometry;
	};

}

namespace Durin::CollisionGeometry
{
	// Reports the complete internal outcome without changing scene bool query APIs.
	enum class ECollisionQueryStatus : uint8
	{
		Hit,
		Miss,
		Invalid,
		Unsupported,
		NonConverged
	};

	// Keeps the retained oracle distinct from bounded production selection.
	enum class ECollisionQueryAlgorithm : uint8
	{
		Reference,
		Production
	};

	// Optional zero-allocation sink for bounded reference-geometry work.
	struct FCollisionGeometryCounters
	{
		uint64 DistanceEvaluations = 0;
		uint64 SearchIterations = 0;
		uint64 LeafTests = 0;
		uint64 FeatureTests = 0;
		uint64 AssetNodeTests = 0;
		uint64 AssetLeafTests = 0;
		uint64 CompoundChildren = 0;
		uint64 AnalyticDispatches = 0;
		uint64 GenericDispatches = 0;
		uint64 SupportEvaluations = 0;
		uint64 NonConverged = 0;
		uint64 Unsupported = 0;
		uint64 ReferenceFallbacks = 0;
		bool bOverflowed = false;
	};

	PHYSICSCORE_API auto Raycast(
		const FVector3& Start,
		const FVector3& End,
		const FCollisionGeometryRef& Target,
		const FTransform& TargetTransform,
		ECollisionQueryAlgorithm Algorithm,
		FPhysicsQueryHit& OutHit,
		FCollisionGeometryCounters* Counters = nullptr) -> ECollisionQueryStatus;

	PHYSICSCORE_API auto Sweep(
		const FCollisionShape& Query,
		const FTransform& QueryTransform,
		const FVector3& Delta,
		const FCollisionGeometryRef& Target,
		const FTransform& TargetTransform,
		ECollisionQueryAlgorithm Algorithm,
		FPhysicsQueryHit& OutHit,
		FCollisionGeometryCounters* Counters = nullptr) -> ECollisionQueryStatus;

	PHYSICSCORE_API auto Overlap(
		const FCollisionShape& Query,
		const FTransform& QueryTransform,
		const FCollisionGeometryRef& Target,
		const FTransform& TargetTransform,
		ECollisionQueryAlgorithm Algorithm,
		FPhysicsQueryHit& OutHit,
		FCollisionGeometryCounters* Counters = nullptr) -> ECollisionQueryStatus;

	// Translates the convex leaves of a published body at its initial orientation.
	// Visit leaf-pair hits before any body-level reduction or movement-specific rejection.
	PHYSICSCORE_API auto VisitGeometrySweepHits(const FCollisionGeometryRef& Source, const FTransform& Start,
		const FVector3& Delta, const FCollisionGeometryRef& Target, const FTransform& TargetTransform,
		const std::function<void(const FPhysicsQueryHit&)>& VisitHit) -> void;

	// Symmetric boolean overlap of published geometry, including aggregate children.
	// Triangle meshes are surfaces and require a convex partner.
	PHYSICSCORE_API auto OverlapGeometry(
		const FCollisionGeometryRef& A, const FTransform& TransformA,
		const FCollisionGeometryRef& B, const FTransform& TransformB,
		FCollisionGeometryCounters* Counters = nullptr) -> ECollisionQueryStatus;

	// Traces a finite segment against a positive-scale oriented box.
	PHYSICSCORE_API auto RaycastBox(
		const FVector3& Start,
		const FVector3& End,
		const FCollisionShape& Box,
		const FTransform& BoxTransform,
		FPhysicsQueryHit& OutHit,
		FCollisionGeometryCounters* Counters = nullptr) -> bool;

	// Tests a capsule against a positive-scale oriented box and reports bounded penetration.
	PHYSICSCORE_API auto OverlapCapsuleBox(
		const FCollisionShape& Capsule,
		const FTransform& CapsuleTransform,
		const FCollisionShape& Box,
		const FTransform& BoxTransform,
		FPhysicsQueryHit& OutHit,
		FCollisionGeometryCounters* Counters = nullptr) -> bool;

	// Sweeps a capsule by Delta against a positive-scale oriented box.
	PHYSICSCORE_API auto SweepCapsuleBox(
		const FCollisionShape& Capsule,
		const FTransform& CapsuleTransform,
		const FVector3& Delta,
		const FCollisionShape& Box,
		const FTransform& BoxTransform,
		FPhysicsQueryHit& OutHit,
		FCollisionGeometryCounters* Counters = nullptr) -> bool;
}
