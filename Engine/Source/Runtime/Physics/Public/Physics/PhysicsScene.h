#pragma once

#include "CoreMinimal.h"

#include "PhysicsAPI.h"
#include "Physics/PhysicsTypes.h"

namespace Durin
{
	// Immutable debug copy of one low-level scene entry.
	struct FPhysicsBodySnapshot
	{
		FPhysicsActorHandle Handle;
		FPhysicsBodyDesc Desc;
	};

	// Owns deterministic query-only body state for one World without Engine object pointers.
	class FPhysicsScene
	{
	public:
		PHYSICS_API FPhysicsScene();
		PHYSICS_API ~FPhysicsScene();
		FPhysicsScene(const FPhysicsScene&) = delete;
		auto operator=(const FPhysicsScene&) -> FPhysicsScene& = delete;

		PHYSICS_API auto AddBody(const FPhysicsBodyDesc& Desc) -> FPhysicsActorHandle;
		PHYSICS_API auto RemoveBody(FPhysicsActorHandle Handle) -> bool;
		PHYSICS_API auto UpdateBody(FPhysicsActorHandle Handle, const FPhysicsBodyDesc& Desc) -> bool;
		// The same two-sided response used by body sweeps. Missing bodies resolve to Ignore.
		PHYSICS_API auto GetBodyPairResponse(FPhysicsActorHandle First, FPhysicsActorHandle Second) const
			-> EPhysicsQueryResponse;
		// Ordered touches through the nearest accepted block for one component translation.
		// A null touch list requests only blocking hits; StartOffset translates the query pose.
		// IgnoredBody excludes only this generation, leaving sibling bodies eligible.
		PHYSICS_API auto SweepBody(FPhysicsActorHandle Handle, const FVector3& Delta, uint64 IgnoredOwnerID,
			std::vector<FPhysicsQueryHit>* Touches, FPhysicsQueryHit& Block, const FVector3& StartOffset = FVector3(0.0),
			FPhysicsActorHandle IgnoredBody = {}) const -> bool;
		// Returns component IDs in stable order for pairs with a two-sided Overlap response.
		PHYSICS_API auto FindBodyOverlaps(FPhysicsActorHandle Handle) const -> std::vector<uint64>;
		PHYSICS_API auto ContainsBody(FPhysicsActorHandle Handle) const -> bool;
		PHYSICS_API auto GetBodyCount() const -> size_t;
		PHYSICS_API auto CaptureBodies() const -> std::vector<FPhysicsBodySnapshot>;

		PHYSICS_API auto LineTraceSingle(
			const FVector3& Start,
			const FVector3& End,
			const FPhysicsQueryFilter& Filter,
			FPhysicsQueryHit& OutHit) const -> bool;
		PHYSICS_API auto SweepSingle(
			const FCollisionShape& Shape,
			const FTransform& StartTransform,
			const FVector3& Delta,
			const FPhysicsQueryFilter& Filter,
			FPhysicsQueryHit& OutHit) const -> bool;
		PHYSICS_API auto OverlapMulti(
			const FCollisionShape& Shape,
			const FTransform& Transform,
			const FPhysicsQueryFilter& Filter,
			std::vector<FPhysicsQueryHit>& OutHits) const -> bool;

	private:
		// Dense body payload retaining the owning slot and exact outward-rounded bound.
		struct FBodyRecord
		{
			FPhysicsBodyDesc Desc;
			std::array<float, 6> Bounds{};
			uint32 Slot = 0;
			uint8 SimpleQueryMask = 0;
			uint8 ComplexQueryMask = 0;
		};

		// Resolves one generation-checked identity or links one free-list entry.
		struct FSlot
		{
			uint32 DenseOrNext = std::numeric_limits<uint32>::max();
			uint32 Generation = 1;
			uint32 ProxyParent = std::numeric_limits<uint32>::max();
		};

		// Compact internal binary-tree node; leaves are encoded stable slot references.
		struct FSpatialNode
		{
			std::array<float, 6> Bounds{};
			uint32 Parent = std::numeric_limits<uint32>::max();
			uint32 Left = std::numeric_limits<uint32>::max();
			uint32 Right = std::numeric_limits<uint32>::max();
		};

		auto IsOwningThread() const -> bool;
		auto FindBody(FPhysicsActorHandle Handle) -> FBodyRecord*;
		auto FindBody(FPhysicsActorHandle Handle) const -> const FBodyRecord*;
		auto IsLineTraceValid(
			const FVector3& Start,
			const FVector3& End,
			const FPhysicsQueryFilter& Filter) const -> bool;
		auto IsSweepValid(
			const FCollisionShape& Shape,
			const FTransform& StartTransform,
			const FVector3& Delta,
			const FPhysicsQueryFilter& Filter) const -> bool;
		auto IsOverlapValid(
			const FCollisionShape& Shape,
			const FTransform& Transform,
			const FPhysicsQueryFilter& Filter) const -> bool;
		auto BuildBodyBounds(const FPhysicsBodyDesc& Desc, std::array<float, 6>& OutBounds) const -> bool;
		auto BuildQueryBounds(
			const FCollisionShape& Shape,
			const FTransform& Transform,
			const FVector3& Delta,
			std::array<float, 6>& OutBounds) const -> bool;
		auto InsertMovingProxy(uint32 Slot) -> bool;
		auto RemoveMovingProxy(uint32 Slot) -> void;
		auto RebuildMovingTree() -> bool;
		auto RebuildStaticTree() const -> bool;
		auto IsValidMotionType(EPhysicsBodyMotionType MotionType) const -> bool;
		auto GetHandle(const FBodyRecord& Body) const -> FPhysicsActorHandle;
		auto GetBodyBySlot(uint32 Slot) const -> const FBodyRecord*;
		auto GetBodyBySlot(uint32 Slot) -> FBodyRecord*;

		template <typename Visitor>
		auto TraverseCandidates(const std::array<float, 6>& QueryBounds,
			const FVector3& SweepStartCenter,
			const FVector3& SweepHalfExtent,
			const FVector3& SweepDelta,
			const FPhysicsQueryHit* BestHit,
			Visitor&& Visit) const -> bool
		{
			constexpr uint32 Invalid = std::numeric_limits<uint32>::max();
			constexpr uint32 LeafBit = 1u << 31;
			if (!RebuildStaticTree()) return false;
			std::array<std::pair<bool, uint32>, 128> Stack{};
			size_t StackSize = 0;
			auto Push = [&](bool bMoving, uint32 Reference) -> bool
			{
				if (Reference == Invalid) return true;
				if (StackSize == Stack.size()) return false;
				Stack[StackSize++] = {bMoving, Reference};
				return true;
			};
			if (!Push(false, StaticRoot) || !Push(true, MovingRoot)) return false;
			while (StackSize)
			{
				const auto [bMoving, Reference] = Stack[--StackSize];
				const std::array<float, 6>* Bounds = nullptr;
				const FBodyRecord* Body = nullptr;
				if ((Reference & LeafBit) != 0)
				{
					Body = GetBodyBySlot(Reference & ~LeafBit);
					if (!Body) continue;
					Bounds = &Body->Bounds;
				}
				else
				{
					const std::vector<FSpatialNode>& Nodes = bMoving ? MovingNodes : StaticNodes;
					if (Reference >= Nodes.size()) continue;
					Bounds = &Nodes[Reference].Bounds;
				}
				const bool bIntersects = (*Bounds)[0] <= QueryBounds[3] && (*Bounds)[3] >= QueryBounds[0]
					&& (*Bounds)[1] <= QueryBounds[4] && (*Bounds)[4] >= QueryBounds[1]
					&& (*Bounds)[2] <= QueryBounds[5] && (*Bounds)[5] >= QueryBounds[2];
				if (!bIntersects)
				{
					continue;
				}
				if (BestHit && BestHit->IsHit())
				{
					double NearTime = 0.0;
					double FarTime = 1.0;
					bool bPathIntersects = true;
					for (uint32 Axis = 0; Axis < 3; ++Axis)
					{
						const double Lower = static_cast<double>((*Bounds)[Axis]) - SweepHalfExtent[Axis];
						const double Upper = static_cast<double>((*Bounds)[Axis + 3]) + SweepHalfExtent[Axis];
						if (std::abs(SweepDelta[Axis]) <= 1.0e-12)
						{
							if (SweepStartCenter[Axis] < Lower || SweepStartCenter[Axis] > Upper)
								bPathIntersects = false;
							continue;
						}
						double A = (Lower - SweepStartCenter[Axis]) / SweepDelta[Axis];
						double B = (Upper - SweepStartCenter[Axis]) / SweepDelta[Axis];
						if (A > B) std::swap(A, B);
						NearTime = std::max(NearTime, A);
						FarTime = std::min(FarTime, B);
						if (NearTime > FarTime) bPathIntersects = false;
					}
					if (!bPathIntersects || NearTime > BestHit->Time)
					{
						continue;
					}
				}
				if (Body)
				{
					Visit(*Body);
					continue;
				}
				const FSpatialNode& Node = (bMoving ? MovingNodes : StaticNodes)[Reference];
				if (!Push(bMoving, Node.Right)
					|| !Push(bMoving, Node.Left)) return false;
			}
			return true;
		}

		std::thread::id OwningThread;
		std::vector<FBodyRecord> Bodies;
		std::vector<FSlot> Slots;
		uint32 FreeSlot = std::numeric_limits<uint32>::max();
		std::vector<FSpatialNode> MovingNodes;
		uint32 FreeMovingNode = std::numeric_limits<uint32>::max();
		uint32 MovingRoot = std::numeric_limits<uint32>::max();
		mutable std::vector<FSpatialNode> StaticNodes;
		mutable uint32 StaticRoot = std::numeric_limits<uint32>::max();
		mutable bool bStaticTreeDirty = false;
	};
}
