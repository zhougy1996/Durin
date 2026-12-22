#include "Components/ShapeComponent.h"

namespace Durin
{
	DBoxComponent::DBoxComponent(const FObjectInitializer& ObjectInitializer)
		: Super(ObjectInitializer)
	{
	}

	auto DBoxComponent::SetBoxHalfExtent(const FVector3& HalfExtent) -> bool
	{
		if (!FCollisionShape::MakeBox(HalfExtent).IsValid()) return false;
		BoxHalfExtent = HalfExtent;
		MarkPackageDirty();
		RecreatePhysicsState();
		return true;
	}

	auto DBoxComponent::GetStreamingBounds() const -> FBox
	{
		const auto Extent = BoxHalfExtent;
		return FBox(-Extent, Extent).TransformBy(GetWorldTransform().ToMatrix());
	}

	auto DBoxComponent::BuildCollisionShape(
		FCollisionShape& OutShape, FTransform& OutWorldTransform) const -> bool
	{
		OutShape = FCollisionShape::MakeBox(BoxHalfExtent);
		OutWorldTransform = GetWorldTransform();
		return OutShape.IsValid() && IsValidPhysicsTransform(OutWorldTransform);
	}

	DSphereComponent::DSphereComponent(const FObjectInitializer& ObjectInitializer)
		: Super(ObjectInitializer)
	{
	}

	auto DSphereComponent::GetStreamingBounds() const -> FBox
	{
		const auto Extent = FVector3(SphereRadius);
		return FBox(-Extent, Extent).TransformBy(GetWorldTransform().ToMatrix());
	}

	auto DSphereComponent::BuildCollisionShape(
		FCollisionShape& OutShape, FTransform& OutWorldTransform) const -> bool
	{
		OutShape = FCollisionShape::MakeSphere(SphereRadius);
		OutWorldTransform = GetWorldTransform();
		return OutShape.IsValid() && IsValidPhysicsTransform(OutWorldTransform);
	}

	DCapsuleComponent::DCapsuleComponent(const FObjectInitializer& ObjectInitializer)
		: Super(ObjectInitializer)
	{
	}

	auto DCapsuleComponent::SetCapsuleSize(double Radius, double HalfHeight) -> bool
	{
		if (!FCollisionShape::MakeCapsule(Radius, HalfHeight).IsValid()) return false;
		CapsuleRadius = Radius;
		CapsuleHalfHeight = HalfHeight;
		MarkPackageDirty();
		RecreatePhysicsState();
		return true;
	}

	auto DCapsuleComponent::SetCapsuleLocalPose(const FTransform& Pose) -> bool
	{
		if (!IsValidPhysicsTransform(Pose)) return false;
		CapsuleLocalPose = Pose;
		if (IsRegistered()) RecreatePhysicsState();
		MarkPackageDirty();
		return true;
	}

	auto DCapsuleComponent::GetStreamingBounds() const -> FBox
	{
		const auto Extent = FVector3(CapsuleRadius, CapsuleRadius, CapsuleHalfHeight);
		return FBox(-Extent, Extent).TransformBy(FTransform::Combine(GetWorldTransform(), CapsuleLocalPose).ToMatrix());
	}

	auto DCapsuleComponent::BuildCollisionShape(
		FCollisionShape& OutShape, FTransform& OutWorldTransform) const -> bool
	{
		OutShape = FCollisionShape::MakeCapsule(CapsuleRadius, CapsuleHalfHeight);
		OutWorldTransform = FTransform::Combine(GetWorldTransform(), CapsuleLocalPose);
		return OutShape.IsValid() && IsValidPhysicsTransform(OutWorldTransform);
	}
}
