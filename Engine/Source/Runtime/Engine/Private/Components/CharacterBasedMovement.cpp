#include "Components/CharacterMovementComponent.h"

#include "Actors/Character.h"
#include "Components/ShapeComponent.h"
#include "Engine/World.h"
#include "Math/Operations.h"

namespace Durin
{
	auto DCharacterMovementComponent::GetMovementBase() const -> DPrimitiveComponent*
	{
		auto* Base = BasedMovement.Component.ResolveObjectPtr();
		if (!Base || !Base->IsRegistered() || Base->IsBeingDestroyed() || !Base->GetPhysicsActorHandle().IsValid())
			return nullptr;
		auto* Character = GetValidCharacter();
		auto* Owner = Base->GetOwner();
		if (!Character || !Durin::IsValid(Owner) || Owner->IsBeingDestroyed() || Owner == Character
			|| Base->GetPhysicsWorld() != Character->GetCapsuleComponent()->GetPhysicsWorld()) return nullptr;
		const auto& Scene = Base->GetPhysicsWorld()->GetPhysicsScene();
		return Scene.GetBodyPairResponse(Base->GetPhysicsActorHandle(), Character->GetCapsuleComponent()->GetPhysicsActorHandle())
			== EPhysicsQueryResponse::Block ? Base : nullptr;
	}

	auto DCharacterMovementComponent::NeedsPostPhysicsUpdate() const -> bool
	{
		auto* Base = GetMovementBase();
		if (!Base || Base->GetPhysicsBodyMotionType() == EPhysicsBodyMotionType::Static) return false;
		auto* Owner = Base->GetOwner();
		if (Owner->IsActorTickEnabled() && Owner->PrimaryActorTick.GetTickGroup() == ETickingGroup::Physics)
			return true;
		for (const auto& Component : Owner->GetComponents())
		{
			if (Component && Component->IsComponentTickEnabled()
				&& Component->GetPrimaryComponentTick().GetTickGroup() == ETickingGroup::Physics) return true;
		}
		return false;
	}

	auto DCharacterMovementComponent::SaveBaseLocation(DPrimitiveComponent* Base) -> void
	{
		auto* Character = GetValidCharacter();
		if (!Character || !Base)
		{
			BasedMovement = {};
			return;
		}
		if (Base != BasedMovement.Component.ResolveObjectPtr())
		{
			BasedMovement = {};
			// A chain of stacked characters must never introduce a Tick cycle.
			for (auto* Support = Base; Support;)
			{
				auto* Rider = Cast<ACharacter>(Support->GetOwner());
				if (!Rider) break;
				if (Rider == Character) return;
				Support = Rider->GetMovementBase();
			}
			BasedMovement.Component = TObjectKey<DPrimitiveComponent>(Base);
		}
		BasedMovement.Transform = Base->GetWorldTransform();
		BasedMovement.Feet = Character->GetCapsuleComponent()->GetWorldLocation();
	}

	auto DCharacterMovementComponent::GetImpartedMovementBaseVelocity() const -> FVector3
	{
		auto* Base = GetMovementBase();
		if (!Base || Base->GetPhysicsBodyMotionType() == EPhysicsBodyMotionType::Static) return FVector3(0);
		auto Velocity = BasedMovement.LinearVelocity;
		if (Settings.bImpartBaseAngularVelocity)
		{
			const auto Radius = GetPawnOwner()->GetActorTransform().Translation - Base->GetWorldLocation();
			Velocity += Math::Cross(BasedMovement.AngularVelocity, Radius);
		}
		if (!Settings.bImpartBaseVelocityX) Velocity.x = 0;
		if (!Settings.bImpartBaseVelocityY) Velocity.y = 0;
		if (!Settings.bImpartBaseVelocityZ) Velocity.z = 0;
		return Velocity;
	}

	auto DCharacterMovementComponent::UpdateBasedMovement(double DeltaSeconds) -> void
	{
		auto* Base = GetMovementBase();
		if (!Base)
		{
			BasedMovement = {};
			return;
		}
		auto* Character = GetValidCharacter();
		auto& Capsule = *Character->GetCapsuleComponent();
		const auto& Old = BasedMovement.Transform;
		const auto Current = Base->GetWorldTransform();
		// A teleported rider or resized platform needs a new floor query, not stale transport.
		if (Capsule.GetWorldLocation() != BasedMovement.Feet || Current.Scale3D != Old.Scale3D
			|| Capsule.IsAttachedTo(Base))
		{
			BasedMovement = {};
			return;
		}
		if (Base->GetPhysicsBodyMotionType() == EPhysicsBodyMotionType::Static) return;

		const auto Translation = Current.Translation - Old.Translation;
		auto Rotation = Current.Rotation * Math::Inverse(Old.Rotation);
		if (Rotation.w < 0) Rotation = -Rotation;
		const FVector3 Axis(Rotation.x, Rotation.y, Rotation.z);
		const double Sine = Math::Length(Axis);
		BasedMovement.LinearVelocity = Translation / DeltaSeconds;
		BasedMovement.AngularVelocity = Sine > DoubleSmallNumber
			? Axis * (2.0 * std::atan2(Sine, Rotation.w) / (Sine * DeltaSeconds)) : FVector3(0);

		// The actor origin is already the foot point. Preserve its rigid offset without scaling the capsule.
		FVector3 Delta = Translation;
		auto Facing = Capsule.GetWorldRotation();
		if (Sine > DoubleSmallNumber)
		{
			const auto Radius = BasedMovement.Feet - Old.Translation;
			Delta += Math::RotateVector(Rotation, Radius) - Radius;
			if (!Settings.bIgnoreBaseRotation)
			{
				const auto Yaw = Math::QuaternionToEulerRadians(Rotation).z;
				Facing = Math::MakeQuaternionFromAxisAngleRadians(Yaw, FVectorConstants::Up) * Facing;
			}
		}
		if (Delta == FVector3(0) && Facing == Capsule.GetWorldRotation()) return;
		FHitResult Hit;
		const auto Target = BasedMovement.Feet + Delta;
		Capsule.MoveComponent(Delta, Facing, true, &Hit, Base);
		if (GetValidCharacter() != Character) return;
		SaveBaseLocation(Base);
		if (Math::LengthSquared(Target - Capsule.GetWorldLocation()) > 1.e-12)
			Character->OnUnableToFollowBaseMove(Delta, Hit);
	}
}
