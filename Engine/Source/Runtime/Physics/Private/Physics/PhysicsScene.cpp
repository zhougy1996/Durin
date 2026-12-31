#include "Physics/PhysicsScene.h"

#include "Collision/CollisionGeometry.h"
#include "Profiling/Profiling.h"

namespace Durin
{
	namespace
	{
		auto IsIgnored(FPhysicsActorHandle Handle, const FPhysicsBodyDesc& Body, const FPhysicsQueryFilter& Filter) -> bool
		{
			return std::ranges::contains(Filter.IgnoredActors, Handle)
				|| (Body.OwnerID && std::ranges::contains(Filter.IgnoredSourceObjectIDs, Body.OwnerID))
				|| (Body.ComponentID && std::ranges::contains(Filter.IgnoredComponentIDs, Body.ComponentID));
		}

		auto ResolveResponse(const FPhysicsFilterData& Body, uint8 QueryChannel,
			const std::array<EPhysicsQueryResponse, MaximumPhysicsChannels>& Responses)
			-> EPhysicsQueryResponse
		{
			if (QueryChannel >= MaximumPhysicsChannels || Body.ObjectChannel >= MaximumPhysicsChannels)
				return EPhysicsQueryResponse::Ignore;
			const EPhysicsQueryResponse BodyResponse = Body.Responses[QueryChannel];
			const EPhysicsQueryResponse QueryResponse = Responses[Body.ObjectChannel];
			if (BodyResponse == EPhysicsQueryResponse::Ignore || QueryResponse == EPhysicsQueryResponse::Ignore)
				return EPhysicsQueryResponse::Ignore;
			if (BodyResponse == EPhysicsQueryResponse::Overlap || QueryResponse == EPhysicsQueryResponse::Overlap)
				return EPhysicsQueryResponse::Overlap;
			return EPhysicsQueryResponse::Block;
		}

		auto ResolveResponse(const FPhysicsFilterData& Body, const FPhysicsQueryFilter& Query) -> EPhysicsQueryResponse
		{
			return ResolveResponse(Body, Query.QueryChannel, Query.Responses);
		}

		auto IsCloser(const FPhysicsQueryHit& Candidate, const FPhysicsQueryHit& Current) -> bool
		{
			return !Current.IsHit() || Candidate.Time < Current.Time
				|| (Candidate.Time == Current.Time && Candidate.ActorHandle < Current.ActorHandle);
		}

		auto IsPreferredMovementBlock(const FPhysicsQueryHit& Hit, const FPhysicsQueryHit& Current, const FVector3& Delta) -> bool
		{
			const double NormalDot = Math::Dot(Hit.ImpactNormal, Delta);
			if (Hit.bStartPenetrating && NormalDot > 0.0) return false;
			if (!Current.IsHit() || Hit.Time != Current.Time) return IsCloser(Hit, Current);
			if (Hit.bStartPenetrating != Current.bStartPenetrating) return Hit.bStartPenetrating;
			if (Hit.bStartPenetrating)
			{
				const double PreviousDot = Math::Dot(Current.ImpactNormal, Delta);
				if (NormalDot != PreviousDot) return NormalDot < PreviousDot;
			}
			return Hit.ActorHandle < Current.ActorHandle;
		}

		auto SortMultiResults(std::vector<FPhysicsQueryHit>& Hits) -> void
		{
			std::ranges::sort(Hits, {}, &FPhysicsQueryHit::ActorHandle);
		}

		constexpr uint32 InvalidSpatialIndex = std::numeric_limits<uint32>::max();
		constexpr uint32 SpatialLeafBit = 1u << 31;
		constexpr double BoundsPadding = 1.0e-7;

		auto UnionBounds(const std::array<float, 6>& Left, const std::array<float, 6>& Right)
			-> std::array<float, 6>
		{
			return {std::min(Left[0], Right[0]), std::min(Left[1], Right[1]), std::min(Left[2], Right[2]),
				std::max(Left[3], Right[3]), std::max(Left[4], Right[4]), std::max(Left[5], Right[5])};
		}

		auto BoundsSurfaceArea(const std::array<float, 6>& Bounds) -> double
		{
			const double X = static_cast<double>(Bounds[3]) - Bounds[0];
			const double Y = static_cast<double>(Bounds[4]) - Bounds[1];
			const double Z = static_cast<double>(Bounds[5]) - Bounds[2];
			return 2.0 * (X * Y + Y * Z + Z * X);
		}

		auto ContainsBounds(const std::array<float, 6>& Outer, const std::array<float, 6>& Inner) -> bool
		{
			return Inner[0] >= Outer[0] && Inner[1] >= Outer[1] && Inner[2] >= Outer[2]
				&& Inner[3] <= Outer[3] && Inner[4] <= Outer[4] && Inner[5] <= Outer[5];
		}

		auto ExpandMovingBounds(std::array<float, 6>& Bounds) -> void
		{
			for (uint32 Axis = 0; Axis < 3; ++Axis)
			{
				const float Margin = std::max((Bounds[Axis + 3] - Bounds[Axis]) * 0.1f, 0.01f);
				Bounds[Axis] = std::nextafter(Bounds[Axis] - Margin, -std::numeric_limits<float>::infinity());
				Bounds[Axis + 3] = std::nextafter(
					Bounds[Axis + 3] + Margin, std::numeric_limits<float>::infinity());
			}
		}

		auto MovingProxyBounds(const std::array<float, 6>& ExactBounds) -> std::array<float, 6>
		{
			std::array<float, 6> Result = ExactBounds;
			ExpandMovingBounds(Result);
			return Result;
		}

		auto CompactBounds(const FVector3& Min, const FVector3& Max, std::array<float, 6>& OutBounds) -> bool
		{
			if (!Math::IsFinite(Min) || !Math::IsFinite(Max)
				|| Min.x > Max.x || Min.y > Max.y || Min.z > Max.z) return false;
			for (uint32 Axis = 0; Axis < 3; ++Axis)
			{
				const float Lower = static_cast<float>(Min[Axis] - BoundsPadding);
				const float Upper = static_cast<float>(Max[Axis] + BoundsPadding);
				if (!std::isfinite(Lower) || !std::isfinite(Upper)) return false;
				OutBounds[Axis] = std::nextafter(Lower, -std::numeric_limits<float>::infinity());
				OutBounds[Axis + 3] = std::nextafter(Upper, std::numeric_limits<float>::infinity());
			}
			return true;
		}

		auto BuildShapeBounds(const FCollisionShape& Shape, const FTransform& Transform,
			FVector3& OutMin, FVector3& OutMax) -> bool
		{
			if (!Shape.IsValid() || !IsValidPhysicsTransform(Transform)) return false;
			FQuat Rotation;
			if (!Math::TryNormalize(Transform.Rotation, Rotation)) return false;
			FVector3 Extent{0.0};
			switch (Shape.GetType())
			{
			case ECollisionShapeType::Box:
			{
				const FVector3 Local = Shape.GetBoxHalfExtent() * Transform.Scale3D;
				const FVector3 X = Math::Abs(Math::RotateVector(Rotation, {Local.x, 0.0, 0.0}));
				const FVector3 Y = Math::Abs(Math::RotateVector(Rotation, {0.0, Local.y, 0.0}));
				const FVector3 Z = Math::Abs(Math::RotateVector(Rotation, {0.0, 0.0, Local.z}));
				Extent = X + Y + Z;
				break;
			}
			case ECollisionShapeType::Sphere:
			{
				const double Radius = Shape.GetSphereRadius()
					* std::max({Transform.Scale3D.x, Transform.Scale3D.y, Transform.Scale3D.z});
				Extent = FVector3(Radius);
				break;
			}
			case ECollisionShapeType::Capsule:
			{
				const double Radius = Shape.GetCapsuleRadius()
					* std::max(Transform.Scale3D.x, Transform.Scale3D.y);
				const double HalfHeight = std::max(Radius,
					Shape.GetCapsuleHalfHeight() * Transform.Scale3D.z);
				const FVector3 Axis = Math::Abs(Math::RotateVector(Rotation, FVectorConstants::Up));
				Extent = Axis * (HalfHeight - Radius) + FVector3(Radius);
				break;
			}
			}
			OutMin = Transform.Translation - Extent;
			OutMax = Transform.Translation + Extent;
			return Math::IsFinite(OutMin) && Math::IsFinite(OutMax);
		}

		auto BuildGeometryBounds(const FCollisionGeometryRef& Geometry, const FTransform& Transform, std::array<float, 6>& OutBounds) -> bool
		{
			if (!IsValidPhysicsTransform(Transform)) return false;
			if (!Geometry.IsValid()) return false;
			if (Geometry.GetKind() == ECollisionGeometryKind::ConvexHull
				|| Geometry.GetKind() == ECollisionGeometryKind::TriangleMesh)
			{
				FVector3 LocalMinimum;
				FVector3 LocalMaximum;
				if (!Geometry.GetLocalBounds(LocalMinimum, LocalMaximum)) return false;
				const FMatrix Matrix = Transform.ToMatrix();
				FVector3 Minimum(std::numeric_limits<double>::infinity());
				FVector3 Maximum(-std::numeric_limits<double>::infinity());
				for (uint32 Corner = 0; Corner < 8; ++Corner)
				{
					const FVector3 Local(
						(Corner & 1u) ? LocalMaximum.x : LocalMinimum.x,
						(Corner & 2u) ? LocalMaximum.y : LocalMinimum.y,
						(Corner & 4u) ? LocalMaximum.z : LocalMinimum.z);
					const FVector3 World(Matrix * FVector4(Local, 1.0));
					Minimum = Math::Min(Minimum, World);
					Maximum = Math::Max(Maximum, World);
				}
				return CompactBounds(Minimum, Maximum, OutBounds);
			}
			FVector3 Min;
			FVector3 Max;
			bool bHasBounds = false;
			for (uint32 Index = 0; Index < Geometry.GetChildCount(); ++Index)
			{
				const FCollisionGeometryChild* Child = Geometry.GetChild(Index);
				if (!Child) return false;
				FVector3 ChildMin;
				FVector3 ChildMax;
				if (Child->Geometry)
				{
					std::array<float, 6> Bounds;
					if (!BuildGeometryBounds(Child->Geometry, FTransform::Combine(Transform, Child->LocalTransform), Bounds)) return false;
					ChildMin = FVector3(Bounds[0], Bounds[1], Bounds[2]);
					ChildMax = FVector3(Bounds[3], Bounds[4], Bounds[5]);
				}
				else if (!BuildShapeBounds(Child->Shape, FTransform::Combine(Transform, Child->LocalTransform),
					ChildMin, ChildMax)) return false;
				if (!bHasBounds)
				{
					Min = ChildMin;
					Max = ChildMax;
					bHasBounds = true;
				}
				else
				{
					Min = Math::Min(Min, ChildMin);
					Max = Math::Max(Max, ChildMax);
				}
			}
			return bHasBounds && CompactBounds(Min, Max, OutBounds);
		}

		// Resolve asset policy once at publication, matching UE's per-shape query flags.
		auto PrepareQueryGeometry(FPhysicsBodyDesc& Desc, uint8& SimpleMask, uint8& ComplexMask) -> bool
		{
			if (Desc.TracePolicy != EPhysicsCollisionTracePolicy::SimpleAndComplex
				&& Desc.TracePolicy != EPhysicsCollisionTracePolicy::SimpleAsComplex
				&& Desc.TracePolicy != EPhysicsCollisionTracePolicy::ComplexAsSimple) return false;
			if ((Desc.SimpleGeometry && !IsValidPhysicsTransform(Desc.SimpleTransform))
				|| (Desc.ComplexGeometry && !IsValidPhysicsTransform(Desc.ComplexTransform))) return false;
			SimpleMask = 1; ComplexMask = 2;
			if (Desc.TracePolicy == EPhysicsCollisionTracePolicy::SimpleAsComplex && Desc.SimpleGeometry)
			{
				Desc.ComplexGeometry = {}; SimpleMask = 3;
			}
			else if (Desc.TracePolicy == EPhysicsCollisionTracePolicy::ComplexAsSimple && Desc.ComplexGeometry)
			{
				Desc.SimpleGeometry = {}; ComplexMask = 3;
			}
			return bool(Desc.SimpleGeometry) || bool(Desc.ComplexGeometry);
		}

		auto SelectQueryGeometry(const FPhysicsBodyDesc& Body, uint8 SimpleMask, uint8 ComplexMask,
			EPhysicsQueryComplexity Complexity, FTransform& OutTransform) -> const FCollisionGeometryRef&
		{
			const uint8 Mask = Complexity == EPhysicsQueryComplexity::Simple ? 1 : 2;
			if (Body.SimpleGeometry && (SimpleMask & Mask))
			{
				OutTransform = Body.SimpleTransform;
				return Body.SimpleGeometry;
			}
			if (Body.ComplexGeometry && (ComplexMask & Mask))
			{
				OutTransform = Body.ComplexTransform;
				return Body.ComplexGeometry;
			}
			static const FCollisionGeometryRef Empty;
			return Empty;
		}

		auto HasSameSpatialState(const FPhysicsBodyDesc& Left, const FPhysicsBodyDesc& Right) -> bool
		{
			if (Left.MotionType != Right.MotionType
				|| Left.SimpleGeometry.GetIdentity() != Right.SimpleGeometry.GetIdentity()
				|| Left.ComplexGeometry.GetIdentity() != Right.ComplexGeometry.GetIdentity()
				|| Left.SimpleTransform.Translation != Right.SimpleTransform.Translation
				|| Left.SimpleTransform.Rotation != Right.SimpleTransform.Rotation || Left.SimpleTransform.Scale3D != Right.SimpleTransform.Scale3D
				|| Left.ComplexTransform.Translation != Right.ComplexTransform.Translation
				|| Left.ComplexTransform.Rotation != Right.ComplexTransform.Rotation || Left.ComplexTransform.Scale3D != Right.ComplexTransform.Scale3D) return false;
			return true;
		}

	}

	FPhysicsScene::FPhysicsScene()
		: OwningThread(std::this_thread::get_id())
	{
	}

	FPhysicsScene::~FPhysicsScene() = default;

	auto FPhysicsScene::AddBody(const FPhysicsBodyDesc& InDesc) -> FPhysicsActorHandle
	{
		FPhysicsBodyDesc Desc = InDesc;
		uint8 SimpleMask = 0, ComplexMask = 0;
		if (!IsOwningThread() || !PrepareQueryGeometry(Desc, SimpleMask, ComplexMask)
			|| Desc.Filter.ObjectChannel >= MaximumPhysicsChannels || !IsValidMotionType(Desc.MotionType)) return {};
		std::array<float, 6> Bounds;
		if (!BuildBodyBounds(Desc, Bounds) || Slots.size() >= SpatialLeafBit) return {};
		uint32 SlotIndex = InvalidSpatialIndex;
		if (FreeSlot != InvalidSpatialIndex)
		{
			SlotIndex = FreeSlot;
			FSlot& Slot = Slots[SlotIndex];
			FreeSlot = Slot.DenseOrNext;
		}
		else
		{
			SlotIndex = static_cast<uint32>(Slots.size());
			Slots.push_back({});
		}
		FSlot& Slot = Slots[SlotIndex];
		Slot.DenseOrNext = static_cast<uint32>(Bodies.size());
		Slot.ProxyParent = InvalidSpatialIndex;
		Bodies.push_back({Desc, Bounds, SlotIndex, SimpleMask, ComplexMask});
		if (Desc.MotionType == EPhysicsBodyMotionType::Static) bStaticTreeDirty = true;
		else InsertMovingProxy(SlotIndex);
		return {static_cast<uint64>(SlotIndex) + 1, Slot.Generation};
	}

	auto FPhysicsScene::RemoveBody(FPhysicsActorHandle Handle) -> bool
	{
		if (!IsOwningThread()) return false;
		FBodyRecord* Body = FindBody(Handle);
		if (!Body) return false;
		const uint32 SlotIndex = Body->Slot;
		const uint32 DenseIndex = Slots[SlotIndex].DenseOrNext;
		if (Body->Desc.MotionType == EPhysicsBodyMotionType::Static) bStaticTreeDirty = true;
		else RemoveMovingProxy(SlotIndex);
		if (DenseIndex + 1 != Bodies.size())
		{
			Bodies[DenseIndex] = std::move(Bodies.back());
			Slots[Bodies[DenseIndex].Slot].DenseOrNext = DenseIndex;
		}
		Bodies.pop_back();
		FSlot& Slot = Slots[SlotIndex];
		Slot.ProxyParent = InvalidSpatialIndex;
		if (Slot.Generation != std::numeric_limits<uint32>::max())
		{
			++Slot.Generation;
			Slot.DenseOrNext = FreeSlot;
			FreeSlot = SlotIndex;
		}
		else Slot.DenseOrNext = InvalidSpatialIndex;
		return true;
	}

	auto FPhysicsScene::UpdateBody(FPhysicsActorHandle Handle, const FPhysicsBodyDesc& InDesc) -> bool
	{
		FPhysicsBodyDesc Desc = InDesc;
		uint8 SimpleMask = 0, ComplexMask = 0;
		if (!IsOwningThread() || !PrepareQueryGeometry(Desc, SimpleMask, ComplexMask)
			|| Desc.Filter.ObjectChannel >= MaximumPhysicsChannels || !IsValidMotionType(Desc.MotionType)) return false;
		FBodyRecord* Body = FindBody(Handle);
		if (!Body) return false;
		if (HasSameSpatialState(Body->Desc, Desc))
		{
			Body->Desc = Desc;
			Body->SimpleQueryMask = SimpleMask;
			Body->ComplexQueryMask = ComplexMask;
			return true;
		}
		std::array<float, 6> Bounds;
		if (!BuildBodyBounds(Desc, Bounds)) return false;
		const EPhysicsBodyMotionType OldMotion = Body->Desc.MotionType;
		const bool bMigration = OldMotion != Desc.MotionType;
		const bool bContainedMovingUpdate = !bMigration && OldMotion != EPhysicsBodyMotionType::Static
			&& ContainsBounds(MovingProxyBounds(Body->Bounds), Bounds);
		const bool bSpatialChange = !bContainedMovingUpdate && Body->Bounds != Bounds;
		if (bMigration || bSpatialChange)
		{
			if (OldMotion == EPhysicsBodyMotionType::Static) bStaticTreeDirty = true;
			else RemoveMovingProxy(Body->Slot);
		}
		Body->Desc = Desc;
		Body->SimpleQueryMask = SimpleMask;
		Body->ComplexQueryMask = ComplexMask;
		Body->Bounds = Bounds;
		if (bMigration || bSpatialChange)
		{
			if (Desc.MotionType == EPhysicsBodyMotionType::Static) bStaticTreeDirty = true;
			else InsertMovingProxy(Body->Slot);
		}
		return true;
	}

	auto FPhysicsScene::GetBodyPairResponse(FPhysicsActorHandle First, FPhysicsActorHandle Second) const
		-> EPhysicsQueryResponse
	{
		if (!IsOwningThread()) return EPhysicsQueryResponse::Ignore;
		const auto* A = FindBody(First);
		const auto* B = FindBody(Second);
		if (!A || !B || A == B) return EPhysicsQueryResponse::Ignore;
		return ResolveResponse(A->Desc.Filter, B->Desc.Filter.ObjectChannel, B->Desc.Filter.Responses);
	}

	auto FPhysicsScene::SweepBody(FPhysicsActorHandle Handle, const FVector3& Delta, uint64 IgnoredOwnerID,
		std::vector<FPhysicsQueryHit>* Touches, FPhysicsQueryHit& Block, const FVector3& StartOffset,
		FPhysicsActorHandle IgnoredBody) const -> bool
	{
		if (Touches) Touches->clear();
		Block = {};
		if (!IsOwningThread() || !Math::IsFinite(Delta) || !Math::IsFinite(StartOffset)) return false;
		const auto* Source = FindBody(Handle);
		if (!Source) return false;
		FTransform Start;
		const auto& Moving = SelectQueryGeometry(Source->Desc, Source->SimpleQueryMask, Source->ComplexQueryMask,
			EPhysicsQueryComplexity::Simple, Start);
		if (!Moving || Moving.GetKind() == ECollisionGeometryKind::TriangleMesh) return true;
		Start.Translation += StartOffset;
		const auto& Filter = Source->Desc.Filter;
		const auto* Ignored = FindBody(IgnoredBody);
		const double Length = Math::Length(Delta);
		auto Visit = [&](const FBodyRecord& Body) {
			if (&Body == Source || &Body == Ignored || (Body.Desc.OwnerID && (Body.Desc.OwnerID == IgnoredOwnerID
				|| Body.Desc.OwnerID == Source->Desc.OwnerID))) return;
			const auto Response = ResolveResponse(Body.Desc.Filter, Filter.ObjectChannel, Filter.Responses);
			if (Response == EPhysicsQueryResponse::Ignore || (Response == EPhysicsQueryResponse::Overlap
				&& (!Touches || !Source->Desc.bGenerateOverlapEvents || !Body.Desc.bGenerateOverlapEvents))) return;
			FTransform Pose;
			const auto& Geometry = SelectQueryGeometry(Body.Desc, Body.SimpleQueryMask, Body.ComplexQueryMask,
				EPhysicsQueryComplexity::Simple, Pose);
			if (!Geometry) return;
			FPhysicsQueryHit FirstTouch;
			CollisionGeometry::VisitGeometrySweepHits(Moving, Start, Delta, Geometry, Pose, [&](FPhysicsQueryHit Hit) {
				Hit.ActorHandle = GetHandle(Body);
				Hit.ComponentID = Body.Desc.ComponentID;
				Hit.Response = Response;
				Hit.Distance = Length * Hit.Time;
				if (Response == EPhysicsQueryResponse::Overlap)
				{
					if (IsCloser(Hit, FirstTouch)) FirstTouch = Hit;
					return;
				}
				if (IsPreferredMovementBlock(Hit, Block, Delta)) Block = Hit;
			});
			if (FirstTouch.IsHit()) Touches->push_back(FirstTouch);
		};
		const auto& Bounds = Source->Bounds;
		const auto Min = FVector3(Bounds[0], Bounds[1], Bounds[2]) + StartOffset;
		const auto Max = FVector3(Bounds[3], Bounds[4], Bounds[5]) + StartOffset;
		std::array<float, 6> SweptBounds;
		if (!CompactBounds(Math::Min(Min, Min + Delta), Math::Max(Max, Max + Delta), SweptBounds)) return false;
		if (!TraverseCandidates(SweptBounds, {}, {}, {}, nullptr, Visit))
		{
			if (Touches) Touches->clear();
			Block = {};
			for (const auto& Body : Bodies) Visit(Body);
		}
		if (!Touches) return true;
		if (Block.IsHit()) std::erase_if(*Touches, [&](const auto& Hit) { return Hit.Time > Block.Time; });
		std::ranges::sort(*Touches, [](const auto& A, const auto& B) {
			return A.Time != B.Time ? A.Time < B.Time : A.ActorHandle < B.ActorHandle;
		});
		return true;
	}

	auto FPhysicsScene::FindBodyOverlaps(FPhysicsActorHandle Handle) const -> std::vector<uint64>
	{
		std::vector<uint64> ComponentIDs;
		if (!IsOwningThread()) return ComponentIDs;
		const FBodyRecord* Source = FindBody(Handle);
		if (!Source || !Source->Desc.bGenerateOverlapEvents) return ComponentIDs;
		FTransform SourceTransform;
		const auto& SourceGeometry = SelectQueryGeometry(Source->Desc, Source->SimpleQueryMask,
			Source->ComplexQueryMask, EPhysicsQueryComplexity::Simple, SourceTransform);
		if (!SourceGeometry) return ComponentIDs;
		const auto& Filter = Source->Desc.Filter;
		auto Visit = [&](const FBodyRecord& Other) {
			if (&Other == Source || !Other.Desc.bGenerateOverlapEvents || !Other.Desc.ComponentID
				|| ResolveResponse(Other.Desc.Filter, Filter.ObjectChannel, Filter.Responses) != EPhysicsQueryResponse::Overlap) return;
			FTransform Transform;
			const auto& Geometry = SelectQueryGeometry(Other.Desc, Other.SimpleQueryMask,
				Other.ComplexQueryMask, EPhysicsQueryComplexity::Simple, Transform);
			if (Geometry && CollisionGeometry::OverlapGeometry(SourceGeometry, SourceTransform, Geometry, Transform)
				== CollisionGeometry::ECollisionQueryStatus::Hit)
				ComponentIDs.push_back(Other.Desc.ComponentID);
		};
		if (!TraverseCandidates(Source->Bounds, {}, {}, {}, nullptr, Visit))
		{
			ComponentIDs.clear();
			for (const auto& Body : Bodies) Visit(Body);
		}
		std::ranges::sort(ComponentIDs);
		ComponentIDs.erase(std::unique(ComponentIDs.begin(), ComponentIDs.end()), ComponentIDs.end());
		return ComponentIDs;
	}

	auto FPhysicsScene::ContainsBody(FPhysicsActorHandle Handle) const -> bool
	{
		return IsOwningThread() && FindBody(Handle) != nullptr;
	}

	auto FPhysicsScene::GetBodyCount() const -> size_t
	{
		return IsOwningThread() ? Bodies.size() : 0;
	}

	auto FPhysicsScene::CaptureBodies() const -> std::vector<FPhysicsBodySnapshot>
	{
		std::vector<FPhysicsBodySnapshot> Result;
		if (!IsOwningThread()) return Result;
		Result.reserve(Bodies.size());
		for (const FBodyRecord& Body : Bodies) Result.push_back({GetHandle(Body), Body.Desc});
		return Result;
	}

	auto FPhysicsScene::IsLineTraceValid(
		const FVector3& Start,
		const FVector3& End,
		const FPhysicsQueryFilter& Filter) const -> bool
	{
		return IsOwningThread() && Math::IsFinite(Start) && Math::IsFinite(End)
			&& Filter.QueryChannel < MaximumPhysicsChannels
			&& (Filter.Complexity == EPhysicsQueryComplexity::Simple
				|| Filter.Complexity == EPhysicsQueryComplexity::Complex);
	}

	auto FPhysicsScene::IsSweepValid(
		const FCollisionShape& Shape,
		const FTransform& StartTransform,
		const FVector3& Delta,
		const FPhysicsQueryFilter& Filter) const -> bool
	{
		return IsOwningThread() && Shape.IsValid() && IsValidPhysicsTransform(StartTransform)
			&& Math::IsFinite(Delta) && Filter.QueryChannel < MaximumPhysicsChannels
			&& (Filter.Complexity == EPhysicsQueryComplexity::Simple
				|| Filter.Complexity == EPhysicsQueryComplexity::Complex);
	}

	auto FPhysicsScene::IsOverlapValid(
		const FCollisionShape& Shape,
		const FTransform& Transform,
		const FPhysicsQueryFilter& Filter) const -> bool
	{
		return IsOwningThread() && Shape.IsValid() && IsValidPhysicsTransform(Transform)
			&& Filter.QueryChannel < MaximumPhysicsChannels
			&& (Filter.Complexity == EPhysicsQueryComplexity::Simple
				|| Filter.Complexity == EPhysicsQueryComplexity::Complex);
	}

	auto FPhysicsScene::LineTraceSingle(
		const FVector3& Start,
		const FVector3& End,
		const FPhysicsQueryFilter& Filter,
		FPhysicsQueryHit& OutHit) const -> bool
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("Physics.Query.LineTraceSingle");
		OutHit = {};
		if (!IsLineTraceValid(Start, End, Filter)) return false;
		std::array<float, 6> QueryBounds;
		if (!CompactBounds(Math::Min(Start, End), Math::Max(Start, End), QueryBounds)) return false;
		auto Visit = [&](const FBodyRecord& Body) {
			if (IsIgnored(GetHandle(Body), Body.Desc, Filter)) return;
			const EPhysicsQueryResponse Response = ResolveResponse(Body.Desc.Filter, Filter);
			if (Response != EPhysicsQueryResponse::Block) return;
			FPhysicsQueryHit Candidate;
			FTransform QueryTargetTransform;
			const auto& QueryTarget = SelectQueryGeometry(Body.Desc, Body.SimpleQueryMask, Body.ComplexQueryMask, Filter.Complexity, QueryTargetTransform);
			CollisionGeometry::ECollisionQueryStatus Status;
			{
				DURIN_PROFILE_CPU_ZONE_NAMED("Physics.Query.Pair.Raycast");
				Status = CollisionGeometry::Raycast(Start, End, QueryTarget, QueryTargetTransform,
					Candidate);
			}
			if (Status != CollisionGeometry::ECollisionQueryStatus::Hit) return;
			Candidate.ActorHandle = GetHandle(Body);
			Candidate.Response = Response;
			Candidate.Distance = Math::Length(End - Start) * Candidate.Time;
			Candidate.ComponentID = Body.Desc.ComponentID;
			if (IsCloser(Candidate, OutHit)) OutHit = Candidate;
		};
		if (!TraverseCandidates(QueryBounds, Start, FVector3(0.0), End - Start, &OutHit, Visit))
		{
			OutHit = {};
			for (const auto& Body : Bodies) Visit(Body);
		}
		return OutHit.IsHit();
	}

	auto FPhysicsScene::SweepSingle(
		const FCollisionShape& Shape,
		const FTransform& StartTransform,
		const FVector3& Delta,
		const FPhysicsQueryFilter& Filter,
		FPhysicsQueryHit& OutHit) const -> bool
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("Physics.Query.SweepSingle");
		OutHit = {};
		if (!IsSweepValid(Shape, StartTransform, Delta, Filter)) return false;
		std::array<float, 6> QueryBounds;
		if (!BuildQueryBounds(Shape, StartTransform, Delta, QueryBounds)) return false;
		FVector3 SweepMin;
		FVector3 SweepMax;
		if (!BuildShapeBounds(Shape, StartTransform, SweepMin, SweepMax)) return false;
		auto Visit = [&](const FBodyRecord& Body) {
			if (IsIgnored(GetHandle(Body), Body.Desc, Filter)) return;
			const EPhysicsQueryResponse Response = ResolveResponse(Body.Desc.Filter, Filter);
			if (Response != EPhysicsQueryResponse::Block) return;
			FPhysicsQueryHit Candidate;
			FTransform QueryTargetTransform;
			const auto& QueryTarget = SelectQueryGeometry(Body.Desc, Body.SimpleQueryMask, Body.ComplexQueryMask, Filter.Complexity, QueryTargetTransform);
			CollisionGeometry::ECollisionQueryStatus Status;
			{
				DURIN_PROFILE_CPU_ZONE_NAMED("Physics.Query.Pair.Sweep");
				Status = CollisionGeometry::Sweep(
					Shape,
					StartTransform,
					Delta,
					QueryTarget,
					QueryTargetTransform,
					Candidate);
			}
			if (Status != CollisionGeometry::ECollisionQueryStatus::Hit) return;
			Candidate.ActorHandle = GetHandle(Body);
			Candidate.Response = Response;
			Candidate.Distance = Math::Length(Delta) * Candidate.Time;
			Candidate.ComponentID = Body.Desc.ComponentID;
			if (IsCloser(Candidate, OutHit)) OutHit = Candidate;
		};
		if (!TraverseCandidates(QueryBounds, (SweepMin + SweepMax) * 0.5, (SweepMax - SweepMin) * 0.5, Delta, &OutHit, Visit))
		{
			OutHit = {};
			for (const auto& Body : Bodies) Visit(Body);
		}
		return OutHit.IsHit();
	}

	auto FPhysicsScene::OverlapMulti(
		const FCollisionShape& Shape,
		const FTransform& Transform,
		const FPhysicsQueryFilter& Filter,
		std::vector<FPhysicsQueryHit>& OutHits) const -> bool
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("Physics.Query.OverlapMulti");
		OutHits.clear();
		if (!IsOverlapValid(Shape, Transform, Filter)) return false;
		std::array<float, 6> QueryBounds;
		if (!BuildQueryBounds(Shape, Transform, FVector3(0.0), QueryBounds)) return false;
		auto Visit = [&](const FBodyRecord& Body) {
			if (IsIgnored(GetHandle(Body), Body.Desc, Filter)) return;
			const EPhysicsQueryResponse Response = ResolveResponse(Body.Desc.Filter, Filter);
			if (Response == EPhysicsQueryResponse::Ignore) return;
			FPhysicsQueryHit Hit;
			FTransform QueryTargetTransform;
			const auto& QueryTarget = SelectQueryGeometry(Body.Desc, Body.SimpleQueryMask, Body.ComplexQueryMask, Filter.Complexity, QueryTargetTransform);
			CollisionGeometry::ECollisionQueryStatus Status;
			{
				DURIN_PROFILE_CPU_ZONE_NAMED("Physics.Query.Pair.Overlap");
				Status = CollisionGeometry::Overlap(Shape, Transform, QueryTarget, QueryTargetTransform,
					Hit);
			}
			if (Status != CollisionGeometry::ECollisionQueryStatus::Hit) return;
			Hit.ActorHandle = GetHandle(Body);
			Hit.Response = Response;
			Hit.ComponentID = Body.Desc.ComponentID;
			OutHits.push_back(Hit);
		};
		if (!TraverseCandidates(QueryBounds, FVector3(0.0), FVector3(0.0), FVector3(0.0), nullptr, Visit))
		{
			OutHits.clear();
			for (const auto& Body : Bodies) Visit(Body);
		}
		SortMultiResults(OutHits);
		return !OutHits.empty();
	}

	auto FPhysicsScene::IsOwningThread() const -> bool
	{
		return std::this_thread::get_id() == OwningThread;
	}

	auto FPhysicsScene::FindBody(FPhysicsActorHandle Handle) -> FBodyRecord*
	{
		if (!Handle.IsValid() || Handle.Id > Slots.size()) return nullptr;
		FSlot& Slot = Slots[static_cast<size_t>(Handle.Id - 1)];
		if (Slot.Generation != Handle.Generation || Slot.DenseOrNext >= Bodies.size()) return nullptr;
		FBodyRecord& Body = Bodies[Slot.DenseOrNext];
		return Body.Slot == Handle.Id - 1 ? &Body : nullptr;
	}

	auto FPhysicsScene::FindBody(FPhysicsActorHandle Handle) const -> const FBodyRecord*
	{
		if (!Handle.IsValid() || Handle.Id > Slots.size()) return nullptr;
		const FSlot& Slot = Slots[static_cast<size_t>(Handle.Id - 1)];
		if (Slot.Generation != Handle.Generation || Slot.DenseOrNext >= Bodies.size()) return nullptr;
		const FBodyRecord& Body = Bodies[Slot.DenseOrNext];
		return Body.Slot == Handle.Id - 1 ? &Body : nullptr;
	}

	auto FPhysicsScene::GetBodyBySlot(uint32 SlotIndex) -> FBodyRecord*
	{
		if (SlotIndex >= Slots.size()) return nullptr;
		FSlot& Slot = Slots[SlotIndex];
		if (Slot.DenseOrNext >= Bodies.size()) return nullptr;
		FBodyRecord& Body = Bodies[Slot.DenseOrNext];
		return Body.Slot == SlotIndex ? &Body : nullptr;
	}

	auto FPhysicsScene::GetBodyBySlot(uint32 SlotIndex) const -> const FBodyRecord*
	{
		if (SlotIndex >= Slots.size()) return nullptr;
		const FSlot& Slot = Slots[SlotIndex];
		if (Slot.DenseOrNext >= Bodies.size()) return nullptr;
		const FBodyRecord& Body = Bodies[Slot.DenseOrNext];
		return Body.Slot == SlotIndex ? &Body : nullptr;
	}

	auto FPhysicsScene::GetHandle(const FBodyRecord& Body) const -> FPhysicsActorHandle
	{
		return {static_cast<uint64>(Body.Slot) + 1, Slots[Body.Slot].Generation};
	}

	auto FPhysicsScene::IsValidMotionType(EPhysicsBodyMotionType MotionType) const -> bool
	{
		return MotionType == EPhysicsBodyMotionType::Static
			|| MotionType == EPhysicsBodyMotionType::Kinematic
			|| MotionType == EPhysicsBodyMotionType::Dynamic;
	}

	auto FPhysicsScene::BuildBodyBounds(const FPhysicsBodyDesc& Desc, std::array<float, 6>& OutBounds) const -> bool
	{
		bool bHasBounds = false;
		for (uint32 Index = 0; Index < 2; ++Index)
		{
			const auto& Geometry = Index == 0 ? Desc.SimpleGeometry : Desc.ComplexGeometry;
			if (!Geometry) continue;
			std::array<float, 6> Other;
			if (!BuildGeometryBounds(Geometry, Index == 0 ? Desc.SimpleTransform : Desc.ComplexTransform, Other)) return false;
			if (!bHasBounds) OutBounds = Other;
			else for (uint32 Axis = 0; Axis < 3; ++Axis)
			{
				OutBounds[Axis] = std::min(OutBounds[Axis], Other[Axis]);
				OutBounds[Axis + 3] = std::max(OutBounds[Axis + 3], Other[Axis + 3]);
			}
			bHasBounds = true;
		}
		return bHasBounds;
	}

	auto FPhysicsScene::BuildQueryBounds(const FCollisionShape& Shape, const FTransform& Transform,
		const FVector3& Delta, std::array<float, 6>& OutBounds) const -> bool
	{
		if (!Math::IsFinite(Delta)) return false;
		FVector3 StartMin;
		FVector3 StartMax;
		if (!BuildShapeBounds(Shape, Transform, StartMin, StartMax)) return false;
		return CompactBounds(Math::Min(StartMin, StartMin + Delta),
			Math::Max(StartMax, StartMax + Delta), OutBounds);
	}

	auto FPhysicsScene::InsertMovingProxy(uint32 SlotIndex) -> bool
	{
		FBodyRecord* Body = GetBodyBySlot(SlotIndex);
		if (!Body) return false;
		const uint32 Leaf = SpatialLeafBit | SlotIndex;
		Slots[SlotIndex].ProxyParent = InvalidSpatialIndex;
		if (MovingRoot == InvalidSpatialIndex)
		{
			MovingRoot = Leaf;
			return true;
		}
		auto GetBounds = [&](uint32 Reference) -> std::array<float, 6>
		{
			if ((Reference & SpatialLeafBit) != 0)
				return MovingProxyBounds(GetBodyBySlot(Reference & ~SpatialLeafBit)->Bounds);
			return MovingNodes[Reference].Bounds;
		};
		uint32 Sibling = MovingRoot;
		uint32 Depth = 0;
		while ((Sibling & SpatialLeafBit) == 0)
		{
			const FSpatialNode& Node = MovingNodes[Sibling];
			const double LeftCost = BoundsSurfaceArea(UnionBounds(GetBounds(Node.Left), MovingProxyBounds(Body->Bounds)))
				- BoundsSurfaceArea(GetBounds(Node.Left));
			const double RightCost = BoundsSurfaceArea(UnionBounds(GetBounds(Node.Right), MovingProxyBounds(Body->Bounds)))
				- BoundsSurfaceArea(GetBounds(Node.Right));
			Sibling = LeftCost < RightCost || (LeftCost == RightCost && Node.Left < Node.Right)
				? Node.Left : Node.Right;
			++Depth;
		}
		auto GetParent = [&](uint32 Reference) -> uint32
		{
			return (Reference & SpatialLeafBit) != 0
				? Slots[Reference & ~SpatialLeafBit].ProxyParent : MovingNodes[Reference].Parent;
		};
		auto SetParent = [&](uint32 Reference, uint32 Parent)
		{
			if ((Reference & SpatialLeafBit) != 0) Slots[Reference & ~SpatialLeafBit].ProxyParent = Parent;
			else MovingNodes[Reference].Parent = Parent;
		};
		const uint32 OldParent = GetParent(Sibling);
		uint32 NewParent;
		if (FreeMovingNode != InvalidSpatialIndex)
		{
			NewParent = FreeMovingNode;
			FreeMovingNode = MovingNodes[NewParent].Parent;
			MovingNodes[NewParent] = {};
		}
		else
		{
			NewParent = static_cast<uint32>(MovingNodes.size());
			MovingNodes.push_back({});
		}
		FSpatialNode& ParentNode = MovingNodes[NewParent];
		ParentNode.Bounds = UnionBounds(GetBounds(Sibling), MovingProxyBounds(Body->Bounds));
		ParentNode.Parent = OldParent;
		ParentNode.Left = Sibling;
		ParentNode.Right = Leaf;
		SetParent(Sibling, NewParent);
		SetParent(Leaf, NewParent);
		if (OldParent == InvalidSpatialIndex) MovingRoot = NewParent;
		else
		{
			FSpatialNode& Node = MovingNodes[OldParent];
			(Node.Left == Sibling ? Node.Left : Node.Right) = NewParent;
		}
		uint32 Current = NewParent;
		while (Current != InvalidSpatialIndex)
		{
			FSpatialNode& Node = MovingNodes[Current];
			Node.Bounds = UnionBounds(GetBounds(Node.Left), GetBounds(Node.Right));
			Current = Node.Parent;
		}
		return Depth < 64 || RebuildMovingTree();
	}

	auto FPhysicsScene::RemoveMovingProxy(uint32 SlotIndex) -> void
	{
		if (SlotIndex >= Slots.size()) return;
		const uint32 Leaf = SpatialLeafBit | SlotIndex;
		const uint32 Parent = Slots[SlotIndex].ProxyParent;
		if (MovingRoot == Leaf)
		{
			MovingRoot = InvalidSpatialIndex;
			Slots[SlotIndex].ProxyParent = InvalidSpatialIndex;
			return;
		}
		if (Parent == InvalidSpatialIndex || Parent >= MovingNodes.size()) return;
		auto GetBounds = [&](uint32 Reference) -> std::array<float, 6>
		{
			if ((Reference & SpatialLeafBit) != 0)
				return MovingProxyBounds(GetBodyBySlot(Reference & ~SpatialLeafBit)->Bounds);
			return MovingNodes[Reference].Bounds;
		};
		auto SetParent = [&](uint32 Reference, uint32 NewParent)
		{
			if ((Reference & SpatialLeafBit) != 0) Slots[Reference & ~SpatialLeafBit].ProxyParent = NewParent;
			else MovingNodes[Reference].Parent = NewParent;
		};
		FSpatialNode& ParentNode = MovingNodes[Parent];
		const uint32 Sibling = ParentNode.Left == Leaf ? ParentNode.Right : ParentNode.Left;
		const uint32 GrandParent = ParentNode.Parent;
		if (GrandParent == InvalidSpatialIndex) MovingRoot = Sibling;
		else
		{
			FSpatialNode& GrandNode = MovingNodes[GrandParent];
			(GrandNode.Left == Parent ? GrandNode.Left : GrandNode.Right) = Sibling;
		}
		SetParent(Sibling, GrandParent);
		Slots[SlotIndex].ProxyParent = InvalidSpatialIndex;
		MovingNodes[Parent].Parent = FreeMovingNode;
		MovingNodes[Parent].Left = InvalidSpatialIndex;
		MovingNodes[Parent].Right = InvalidSpatialIndex;
		FreeMovingNode = Parent;
		uint32 Current = GrandParent;
		while (Current != InvalidSpatialIndex)
		{
			FSpatialNode& Node = MovingNodes[Current];
			Node.Bounds = UnionBounds(GetBounds(Node.Left), GetBounds(Node.Right));
			Current = Node.Parent;
		}
	}

	auto FPhysicsScene::RebuildMovingTree() -> bool
	{
		std::vector<uint32> Leaves;
		Leaves.reserve(Bodies.size());
		for (const FBodyRecord& Body : Bodies)
			if (Body.Desc.MotionType != EPhysicsBodyMotionType::Static) Leaves.push_back(Body.Slot);
		MovingNodes.clear();
		FreeMovingNode = InvalidSpatialIndex;
		MovingRoot = InvalidSpatialIndex;
		if (Leaves.empty()) return true;
		MovingNodes.reserve(Leaves.size() - 1);
		std::function<uint32(size_t, size_t, uint32)> Build = [&](size_t Begin, size_t End, uint32 Parent) -> uint32
		{
			if (End - Begin == 1)
			{
				Slots[Leaves[Begin]].ProxyParent = Parent;
				return SpatialLeafBit | Leaves[Begin];
			}
			std::array<float, 6> Bounds = MovingProxyBounds(GetBodyBySlot(Leaves[Begin])->Bounds);
			for (size_t Index = Begin + 1; Index < End; ++Index)
				Bounds = UnionBounds(Bounds, MovingProxyBounds(GetBodyBySlot(Leaves[Index])->Bounds));
			const float X = Bounds[3] - Bounds[0];
			const float Y = Bounds[4] - Bounds[1];
			const float Z = Bounds[5] - Bounds[2];
			const uint32 Axis = Z > std::max(X, Y) ? 2u : (Y > X ? 1u : 0u);
			std::stable_sort(Leaves.begin() + Begin, Leaves.begin() + End, [&](uint32 A, uint32 B)
			{
				const auto& BA = GetBodyBySlot(A)->Bounds;
				const auto& BB = GetBodyBySlot(B)->Bounds;
				const float CA = BA[Axis] + BA[Axis + 3];
				const float CB = BB[Axis] + BB[Axis + 3];
				return CA < CB || (CA == CB && A < B);
			});
			const uint32 NodeIndex = static_cast<uint32>(MovingNodes.size());
			MovingNodes.push_back({});
			const size_t Middle = Begin + (End - Begin) / 2;
			const uint32 Left = Build(Begin, Middle, NodeIndex);
			const uint32 Right = Build(Middle, End, NodeIndex);
			MovingNodes[NodeIndex] = {Bounds, Parent, Left, Right};
			return NodeIndex;
		};
		MovingRoot = Build(0, Leaves.size(), InvalidSpatialIndex);
		return true;
	}

	auto FPhysicsScene::RebuildStaticTree() const -> bool
	{
		if (!bStaticTreeDirty) return true;
		std::vector<uint32> Leaves;
		Leaves.reserve(Bodies.size());
		for (const FBodyRecord& Body : Bodies)
			if (Body.Desc.MotionType == EPhysicsBodyMotionType::Static) Leaves.push_back(Body.Slot);
		StaticNodes.clear();
		StaticRoot = InvalidSpatialIndex;
		if (!Leaves.empty())
		{
			StaticNodes.reserve(Leaves.size() - 1);
			std::function<uint32(size_t, size_t)> Build = [&](size_t Begin, size_t End) -> uint32
			{
				if (End - Begin == 1) return SpatialLeafBit | Leaves[Begin];
				std::array<float, 6> Bounds = GetBodyBySlot(Leaves[Begin])->Bounds;
				for (size_t Index = Begin + 1; Index < End; ++Index)
					Bounds = UnionBounds(Bounds, GetBodyBySlot(Leaves[Index])->Bounds);
				const float X = Bounds[3] - Bounds[0];
				const float Y = Bounds[4] - Bounds[1];
				const float Z = Bounds[5] - Bounds[2];
				const uint32 Axis = Z > std::max(X, Y) ? 2u : (Y > X ? 1u : 0u);
				std::stable_sort(Leaves.begin() + Begin, Leaves.begin() + End, [&](uint32 A, uint32 B)
				{
					const auto& BA = GetBodyBySlot(A)->Bounds;
					const auto& BB = GetBodyBySlot(B)->Bounds;
					const float CA = BA[Axis] + BA[Axis + 3];
					const float CB = BB[Axis] + BB[Axis + 3];
					return CA < CB || (CA == CB && A < B);
				});
				const uint32 NodeIndex = static_cast<uint32>(StaticNodes.size());
				StaticNodes.push_back({});
				const size_t Middle = Begin + (End - Begin) / 2;
				const uint32 Left = Build(Begin, Middle);
				const uint32 Right = Build(Middle, End);
				StaticNodes[NodeIndex] = {Bounds, InvalidSpatialIndex, Left, Right};
				return NodeIndex;
			};
			StaticRoot = Build(0, Leaves.size());
		}
		bStaticTreeDirty = false;
		return true;
	}
}
