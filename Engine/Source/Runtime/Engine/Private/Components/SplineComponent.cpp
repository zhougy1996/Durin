#include "Components/SplineComponent.h"

#include "DObject/Property.h"
#include "DObject/PropertyChange.h"
#include "DObject/Class.h"
#include "Math/Operations.h"
#include "Threading/RunnableThread.h"

namespace Durin
{
	namespace
	{
		auto SafeNormalize(const FVector3& Value) -> FVector3
		{
			const double LengthSquared = Math::LengthSquared(Value);
			return LengthSquared > SmallNumber ? Value / std::sqrt(LengthSquared) : FVectorConstants::Zero;
		}

		auto AreValidSplinePoints(std::span<const FSplinePoint> Points) -> bool
		{
			return std::ranges::all_of(Points, [](const FSplinePoint& Point) {
				return Math::IsFinite(Point.Position) && Math::IsFinite(Point.ArriveTangent)
					&& Math::IsFinite(Point.LeaveTangent) && Math::IsFinite(Point.Scale)
					&& std::isfinite(glm::dot(Point.Rotation, Point.Rotation))
					&& (Point.OutgoingInterpolation == ESplineSegmentInterpolation::Linear
						|| Point.OutgoingInterpolation == ESplineSegmentInterpolation::Cubic
						|| Point.OutgoingInterpolation == ESplineSegmentInterpolation::Constant)
					&& Point.TangentMode <= ESplineTangentMode::ManualBroken;
			});
		}

		constexpr auto StructuralChange = ESplineChangeFlags::Topology | ESplineChangeFlags::Geometry | ESplineChangeFlags::Build;
	} // namespace

	DSplineComponent::DSplineComponent(const FObjectInitializer& ObjectInitializer)
		: Super(ObjectInitializer)
	{
		UpdateSpline(ESplineChangeFlags::Topology | ESplineChangeFlags::Geometry | ESplineChangeFlags::Build);
	}

	auto DSplineComponent::SetSplinePoints(std::vector<FSplinePoint> InPoints, std::optional<double> LoopKey) -> bool
	{
		if (bPublishingMutation || !AreValidSplinePoints(InPoints)) return false;

		FSplineCurve Candidate = SplineCurve;
		if (!Candidate.SetPoints(std::move(InPoints), LoopKey)) return false;
		if (Candidate.GetPoints() == SplineCurve.GetPoints() && Candidate.IsClosedLoop() == IsClosedLoop()
			&& Candidate.LoopKeyOverride == SplineCurve.LoopKeyOverride) return true;

		auto Evaluation = Candidate.BuildEvaluationData();
		if (!std::isfinite(Evaluation->GetLocalLength())) return false;
		SplineCurve = std::move(Candidate);
		PublishSplineEvaluation(ESplineChangeFlags::Topology | ESplineChangeFlags::Geometry | ESplineChangeFlags::Build,
			std::move(Evaluation));
		MarkPackageDirty();
		return true;
	}

	auto DSplineComponent::AddSplinePoint(FSplinePoint Point) -> uint32
	{
		const uint32 PointIndex = GetNumSplinePoints();
		if (!InsertSplinePoint(PointIndex, Point)) throw std::invalid_argument("Invalid spline point insertion");
		return PointIndex;
	}

	auto DSplineComponent::InsertSplinePoint(uint32 PointIndex, FSplinePoint Point) -> bool
	{
		if (bPublishingMutation) return false;
		const auto InputKey = SplineCurve.ResolveInsertionKey(PointIndex, Point.InputKey);
		if (!InputKey) return false;
		Point.InputKey = *InputKey;
		auto& Points = SplineCurve.Points;
		Points.insert(Points.begin() + PointIndex, std::move(Point));
		UpdateSpline(StructuralChange);
		MarkPackageDirty();
		return true;
	}

	auto DSplineComponent::InsertSplinePointWithNeighbors(uint32 PointIndex, FSplinePoint Point,
		const FSplinePoint& Previous, const FSplinePoint& Next, std::optional<double> LoopKey) -> bool
	{
		const uint32 Num = GetNumSplinePoints();
		if (bPublishingMutation || Num < 2 || PointIndex == 0 || PointIndex > Num
			|| (PointIndex == Num && !IsClosedLoop()) || (LoopKey && PointIndex != Num)) return false;
		const uint32 PreviousIndex = PointIndex - 1;
		const uint32 NextIndex = PointIndex == Num ? 0 : PointIndex;
		if (Previous.InputKey != SplineCurve.Points[PreviousIndex].InputKey
			|| Next.InputKey != SplineCurve.Points[NextIndex].InputKey) return false;

		FSplineCurve Candidate = SplineCurve;
		auto CandidatePoints = std::move(Candidate.Points);
		CandidatePoints[PreviousIndex] = Previous;
		CandidatePoints[NextIndex] = Next;
		CandidatePoints.insert(CandidatePoints.begin() + PointIndex, std::move(Point));
		if (!SplineCurve.HasValidInputKeys()) return SetSplinePoints(std::move(CandidatePoints), LoopKey);
		if (!AreValidSplinePoints(CandidatePoints) || !Candidate.SetPoints(std::move(CandidatePoints), LoopKey)) return false;
		auto Evaluation = Candidate.BuildEvaluationData();
		if (!std::isfinite(Evaluation->GetLocalLength())) return false;

		SplineCurve = std::move(Candidate);
		PublishSplineEvaluation(StructuralChange, std::move(Evaluation));
		MarkPackageDirty();
		return true;
	}

	auto DSplineComponent::DuplicateSplinePoint(uint32 PointIndex) -> std::optional<uint32>
	{
		const auto* Source = GetSplinePoint(PointIndex);
		if (!Source) return std::nullopt;
		const uint32 DuplicateIndex = PointIndex + 1;
		FSplinePoint Duplicate = *Source;
		Duplicate.InputKey = FSplinePoint::AutoInputKey;
		if (!InsertSplinePoint(DuplicateIndex, Duplicate)) return std::nullopt;
		return DuplicateIndex;
	}

	auto DSplineComponent::SetSplinePoint(uint32 PointIndex, FSplinePoint Point, bool bUpdateSpline) -> bool
	{
		CheckGameThread();
		if (bPublishingMutation || !SplineCurve.UpdatePoint(PointIndex, std::move(Point))) return false;
		if (bUpdateSpline) UpdateSpline(ESplineChangeFlags::Geometry | ESplineChangeFlags::Build);
		return true;
	}

	auto DSplineComponent::RemoveSplinePoint(uint32 PointIndex) -> bool
	{
		if (bPublishingMutation || PointIndex >= GetNumSplinePoints()) return false;
		SplineCurve.RemovePoint(PointIndex);
		UpdateSpline(StructuralChange);
		MarkPackageDirty();
		return true;
	}

	auto DSplineComponent::RemoveSplinePoints(std::span<const uint32> PointIndices) -> bool
	{
		if (bPublishingMutation || PointIndices.empty()) return false;
		std::vector<uint32> Sorted(PointIndices.begin(), PointIndices.end());
		std::ranges::sort(Sorted);
		Sorted.erase(std::unique(Sorted.begin(), Sorted.end()), Sorted.end());
		if (Sorted.back() >= GetNumSplinePoints()) return false;

		FSplineCurve Candidate = SplineCurve;
		auto CandidatePoints = std::move(Candidate.Points);
		uint32 Index = 0;
		auto Next = Sorted.begin();
		std::erase_if(CandidatePoints, [&](const FSplinePoint&) {
			const uint32 Current = Index++;
			const bool bRemove = Next != Sorted.end() && *Next == Current;
			if (bRemove) ++Next;
			return bRemove;
		});
		if (!SplineCurve.HasValidInputKeys()) return SetSplinePoints(std::move(CandidatePoints));
		if (!AreValidSplinePoints(CandidatePoints) || !Candidate.SetPoints(std::move(CandidatePoints))) return false;
		auto Evaluation = Candidate.BuildEvaluationData();
		if (!std::isfinite(Evaluation->GetLocalLength())) return false;

		SplineCurve = std::move(Candidate);
		PublishSplineEvaluation(StructuralChange, std::move(Evaluation));
		MarkPackageDirty();
		return true;
	}

	auto DSplineComponent::MoveSplinePoint(uint32 FromIndex, uint32 ToIndex) -> bool
	{
		if (bPublishingMutation || FromIndex >= GetNumSplinePoints() || ToIndex >= GetNumSplinePoints() || FromIndex == ToIndex) return false;
		const uint32 First = std::min(FromIndex, ToIndex), Last = std::max(FromIndex, ToIndex);
		const auto& Points = SplineCurve.GetPoints();
		const auto SameValue = [&](FSplinePoint Point) {
			Point.InputKey = Points[First].InputKey;
			return Point == Points[First];
		};
		if (std::all_of(Points.begin() + First + 1, Points.begin() + Last + 1, SameValue)) return false;
		if (!SplineCurve.MovePoint(FromIndex, ToIndex)) return false;
		UpdateSpline(StructuralChange);
		MarkPackageDirty();
		return true;
	}

	auto DSplineComponent::ClearSplinePoints() -> void
	{
		if (bPublishingMutation || SplineCurve.GetNumPoints() == 0) return;
		SplineCurve.ClearPoints();
		UpdateSpline(StructuralChange);
		MarkPackageDirty();
	}

	auto DSplineComponent::SetClosedLoop(bool bClosedLoop) -> void
	{
		if (SplineCurve.IsClosedLoop() == bClosedLoop && SplineCurve.LoopKeyOverride == FSplinePoint::AutoInputKey) return;
		SplineCurve.SetClosedLoop(bClosedLoop);
		UpdateSpline(StructuralChange);
		MarkPackageDirty();
	}

	auto DSplineComponent::SetClosedLoopAtPosition(double InputKey) -> bool
	{
		if (GetNumSplinePoints() == 0 || !std::isfinite(InputKey - SplineCurve.GetPoints().back().InputKey)
			|| InputKey <= SplineCurve.GetPoints().back().InputKey) return false;
		if (IsClosedLoop() && SplineCurve.LoopKeyOverride == InputKey) return true;
		SplineCurve.SetClosedLoopAtPosition(InputKey);
		UpdateSpline(StructuralChange);
		MarkPackageDirty();
		return true;
	}

	auto DSplineComponent::GetEvaluationData() const -> std::shared_ptr<const FSplineEvaluationData>
	{
		return std::atomic_load_explicit(&EvaluationData, std::memory_order_acquire);
	}

	auto DSplineComponent::GetScaledEvaluationData() const -> std::shared_ptr<const FSplineEvaluationData>
	{
		const auto Source = GetEvaluationData();
		const FVector3 Scale = GetWorldScale3D();
		if (Scale == FVector3(1.0)) return Source;
		const std::scoped_lock Lock(ScaledEvaluationMutex);
		if (ScaledSource != Source || EvaluationScale != Scale)
		{
			ScaledEvaluation = Source->BuildScaledDistanceData(Scale);
			ScaledSource = Source;
			EvaluationScale = Scale;
		}
		return ScaledEvaluation;
	}

	auto DSplineComponent::GetInputKeyValueAtSplinePoint(uint32 PointIndex) const -> double
	{
		const auto* Point = GetSplinePoint(PointIndex);
		return Point ? Point->InputKey : 0.0;
	}

	auto DSplineComponent::GetQuaternionAtSplineInputKey(double InputKey, ESplineCoordinateSpace Space) const -> FQuat
	{
		return GetTransformAtSplineInputKey(InputKey, Space).Rotation;
	}

	auto DSplineComponent::GetScaleAtSplineInputKey(double InputKey) const -> FVector3
	{
		return GetSampleAtSplineInputKey(InputKey).Scale;
	}

	auto DSplineComponent::GetLocationAtDistanceAlongSpline(double Distance, ESplineCoordinateSpace Space) const -> FVector3
	{
		return GetLocationAtSplineInputKey(GetInputKeyValueAtDistanceAlongSpline(Distance), Space);
	}

	auto DSplineComponent::GetLocationAtTime(double Time, ESplineCoordinateSpace Space, bool bUseConstantVelocity) const -> FVector3
	{
		if (bUseConstantVelocity)
			return GetLocationAtDistanceAlongSpline(Duration > 0.0 ? std::clamp(Time / Duration, 0.0, 1.0) * GetSplineLength() : 0.0, Space);
		return GetLocationAtSplineInputKey(GetInputKeyValueAtTime(Time), Space);
	}

	auto DSplineComponent::GetTimeAtDistanceAlongSpline(double Distance) const -> double
	{
		const auto Data = GetEvaluationData();
		if (Data->GetNumSegments() == 0 || !(Duration > 0.0)) return 0.0;
		const double FirstKey = Data->GetSegments().front().StartKey;
		const double LastKey = Data->GetSegments().back().EndKey;
		return Duration * (GetInputKeyValueAtDistanceAlongSpline(Distance) - FirstKey) / (LastKey - FirstKey);
	}

	auto DSplineComponent::GetSampleAtSplineInputKey(double InputKey, ESplineCoordinateSpace Space) const -> FSplineSample
	{
		const FSplineSample Sample = GetEvaluationData()->EvaluateAtInputKey(InputKey);
		return Space == ESplineCoordinateSpace::Local ? Sample : TransformSampleToWorld(Sample);
	}

	auto DSplineComponent::GetLocationAtSplineInputKey(double InputKey, ESplineCoordinateSpace Space) const -> FVector3
	{
		return GetSampleAtSplineInputKey(InputKey, Space).Position;
	}

	auto DSplineComponent::GetTangentAtSplineInputKey(double InputKey, ESplineCoordinateSpace Space) const -> FVector3
	{
		return GetSampleAtSplineInputKey(InputKey, Space).FirstDerivative;
	}

	auto DSplineComponent::GetTransformAtSplineInputKey(double InputKey, ESplineCoordinateSpace Space, bool bUseScale) const -> FTransform
	{
		const FSplineSample Sample = GetSampleAtSplineInputKey(InputKey);
		const FVector3 Forward = Math::NormalizeOr(Sample.Direction, FVector3(1.0, 0.0, 0.0));
		const FVector3 Up = Sample.Rotation * DefaultUpVector;
		const FVector3 Fallback = std::abs(Forward.z) < 0.9 ? FVector3(0.0, 0.0, 1.0) : FVector3(0.0, 1.0, 0.0);
		const FVector3 Right = Math::NormalizeOr(Math::Cross(Up, Forward), SafeNormalize(Math::Cross(Fallback, Forward)));
		FTransform Transform;
		Transform.Translation = Sample.Position;
		Transform.Rotation = Math::QuaternionFromMatrix(FMatrix(
			FVector4(Forward, 0.0), FVector4(Right, 0.0), FVector4(Math::Cross(Forward, Right), 0.0), FVector4(0.0, 0.0, 0.0, 1.0)));
		if (bUseScale) Transform.Scale3D = Sample.Scale;
		return Space == ESplineCoordinateSpace::Local ? Transform : FTransform::Combine(GetWorldTransform(), Transform);
	}

	auto DSplineComponent::GetTransformAtDistanceAlongSpline(double Distance, ESplineCoordinateSpace Space, bool bUseScale) const -> FTransform
	{
		return GetTransformAtSplineInputKey(GetInputKeyValueAtDistanceAlongSpline(Distance), Space, bUseScale);
	}

	auto DSplineComponent::GetTransformAtTime(double Time, ESplineCoordinateSpace Space, bool bUseConstantVelocity, bool bUseScale) const -> FTransform
	{
		if (bUseConstantVelocity)
			return GetTransformAtDistanceAlongSpline(Duration > 0.0 ? std::clamp(Time / Duration, 0.0, 1.0) * GetSplineLength() : 0.0,
				Space, bUseScale);
		return GetTransformAtSplineInputKey(GetInputKeyValueAtTime(Time), Space, bUseScale);
	}

	auto DSplineComponent::FindInputKeyClosestToWorldLocation(const FVector3& Position) const -> double
	{
		return GetEvaluationData()->GetInputKeyAtParameter(FindNearestParameter(Position, ESplineCoordinateSpace::World));
	}

	auto DSplineComponent::GetInputKeyValueAtDistanceAlongSpline(double Distance) const -> double
	{
		const auto Data = GetScaledEvaluationData();
		if (Distance >= Data->GetLocalLength() && Data->GetNumSegments() > 0)
			return Data->GetSegments().back().EndKey;
		return Data->GetInputKeyAtParameter(Data->GetParameterAtLocalDistance(std::max(0.0, Distance)));
	}

	auto DSplineComponent::GetDistanceAlongSplineAtSplineInputKey(double InputKey) const -> double
	{
		const auto Data = GetScaledEvaluationData();
		return Data->GetLocalDistanceAtParameter(Data->GetParameterAtInputKey(InputKey));
	}

	auto DSplineComponent::GetInputKeyValueAtTime(double Time) const -> double
	{
		const auto Data = GetEvaluationData();
		const double Start = Data->GetInputKeyAtParameter({});
		if (Data->GetNumSegments() == 0 || !(Duration > 0.0)) return Start;
		return std::lerp(Start, Data->GetSegments().back().EndKey, std::clamp(Time / Duration, 0.0, 1.0));
	}

	auto DSplineComponent::GetSplineLength() const -> double
	{
		return GetScaledEvaluationData()->GetLocalLength();
	}

	auto DSplineComponent::GetSampleAtParameter(FSplineParameter Parameter, ESplineCoordinateSpace Space) const -> FSplineSample
	{
		const FSplineSample LocalSample = GetEvaluationData()->Evaluate(Parameter);
		return Space == ESplineCoordinateSpace::Local ? LocalSample : TransformSampleToWorld(LocalSample);
	}

	auto DSplineComponent::GetSampleAtLocalDistance(double LocalDistance, ESplineCoordinateSpace Space) const -> FSplineSample
	{
		const FSplineSample LocalSample = GetEvaluationData()->EvaluateAtLocalDistance(LocalDistance);
		return Space == ESplineCoordinateSpace::Local ? LocalSample : TransformSampleToWorld(LocalSample);
	}

	auto DSplineComponent::GetLocalDistanceAtParameter(FSplineParameter Parameter) const -> double
	{
		return GetEvaluationData()->GetLocalDistanceAtParameter(Parameter);
	}

	auto DSplineComponent::GetParameterAtLocalDistance(double LocalDistance) const -> FSplineParameter
	{
		return GetEvaluationData()->GetParameterAtLocalDistance(LocalDistance);
	}

	auto DSplineComponent::FindNearestParameter(const FVector3& Position, ESplineCoordinateSpace Space) const -> FSplineParameter
	{
		FVector3 LocalPosition = Position;
		if (Space == ESplineCoordinateSpace::World)
		{
			LocalPosition = FVector3(Math::Inverse(GetComponentToWorldMatrix()) * FVector4(Position, 1.0));
		}
		return GetEvaluationData()->FindNearestParameter(LocalPosition);
	}

	auto DSplineComponent::UpdateSpline(ESplineChangeFlags ChangeFlags) -> void
	{
		checkf(!bPublishingMutation, "Spline mutation listeners must not mutate the publishing Spline component reentrantly.");
		if (SplineCurve.RepairInputKeys()) ChangeFlags |= ESplineChangeFlags::Geometry;
		PublishSplineEvaluation(ChangeFlags, SplineCurve.BuildEvaluationData());
	}

	auto DSplineComponent::PublishSplineEvaluation(ESplineChangeFlags ChangeFlags,
		std::shared_ptr<const FSplineEvaluationData> PublishedEvaluation) -> void
	{
		std::atomic_store_explicit(&EvaluationData, PublishedEvaluation, std::memory_order_release);
		++SplineRevision;
		if (EnumHasAnyFlags(ChangeFlags, ESplineChangeFlags::Topology)) ++SplineTopologyRevision;
		LastSplineChangeFlags = ChangeFlags;
		bPublishingMutation = true;
		std::vector<uint64> ListenerIds;
		ListenerIds.reserve(MutationListeners.size());
		for (const auto& Entry : MutationListeners) ListenerIds.push_back(Entry.first);
		for (uint64 ListenerId : ListenerIds)
		{
			const auto Found = std::ranges::find(MutationListeners, ListenerId,
				[](const auto& Entry) { return Entry.first; });
			if (Found != MutationListeners.end() && Found->second)
				Found->second(SplineRevision, ChangeFlags, PublishedEvaluation);
		}
		bPublishingMutation = false;
	}

	auto DSplineComponent::AddSplineMutationListener(FSplineMutationListener Listener) -> uint64
	{
		if (!Listener) return 0;
		const uint64 Id = NextMutationListenerId++;
		MutationListeners.emplace_back(Id, std::move(Listener));
		return Id;
	}

	auto DSplineComponent::RemoveSplineMutationListener(uint64 ListenerId) -> bool
	{
		return std::erase_if(MutationListeners,
			[ListenerId](const auto& Entry) { return Entry.first == ListenerId; }) != 0;
	}

	auto DSplineComponent::PostLoad() -> void
	{
		Super::PostLoad();
		UpdateSpline(ESplineChangeFlags::Topology | ESplineChangeFlags::Geometry | ESplineChangeFlags::Build);
	}

	auto DSplineComponent::PreEditChangeProperty(FPropertyEditProposal& Proposal) -> std::expected<void, FObjectValidationError>
	{
		return Super::PreEditChangeProperty(Proposal);
	}

	auto DSplineComponent::PostEditChangeProperty(const FPropertyChangedEvent& Event) -> void
	{
		Super::PostEditChangeProperty(Event);
		if (Event.Origin == EPropertyChangeOrigin::Edit && (!Event.MemberProperty || Event.MemberProperty->NamePrivate == FName("SplineCurve")))
		{
			ESplineChangeFlags Flags = ESplineChangeFlags::Geometry | ESplineChangeFlags::Build;
			const FProperty* Points = FSplineCurve::StaticStruct()->FindPropertyByName("Points");
			const FProperty* ClosedLoop = FSplineCurve::StaticStruct()->FindPropertyByName("bClosedLoop");
			if ((Event.ChangeType & (EPropertyChangeType::ArrayAdd | EPropertyChangeType::ArrayRemove)) || !Event.LeafProperty
				|| Event.LeafProperty == Event.MemberProperty || Event.LeafProperty == Points || Event.LeafProperty == ClosedLoop)
				Flags |= ESplineChangeFlags::Topology;
			UpdateSpline(Flags);
		}
	}

	auto DSplineComponent::TransformSampleToWorld(const FSplineSample& LocalSample) const -> FSplineSample
	{
		FSplineSample Result = LocalSample;
		Result.Position = FVector3(GetComponentToWorldMatrix() * FVector4(LocalSample.Position, 1.0));
		Result.FirstDerivative = GetWorldRotation() * (GetWorldScale3D() * LocalSample.FirstDerivative);
		Result.SecondDerivative = GetWorldRotation() * (GetWorldScale3D() * LocalSample.SecondDerivative);
		Result.Direction = SafeNormalize(Result.FirstDerivative);
		Result.Rotation = GetWorldRotation() * LocalSample.Rotation;
		return Result;
	}
} // namespace Durin
