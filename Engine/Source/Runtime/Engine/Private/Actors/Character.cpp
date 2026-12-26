#include "Actors/Character.h"

#include "Components/ShapeComponent.h"

namespace Durin
{
	ACharacter::ACharacter(const FObjectInitializer& ObjectInitializer)
		: ACharacter(ObjectInitializer, 0.42, 0.96)
	{
	}

	ACharacter::ACharacter(const FObjectInitializer& ObjectInitializer, double Radius, double HalfHeight)
		: Super(ObjectInitializer, false)
	{
		CapsuleComponent = CreateDefaultComponent<DCapsuleComponent>("CollisionCapsule");
		verify(SetRootComponent(CapsuleComponent.Get()));
		verify(CapsuleComponent->SetCapsuleSize(Radius, HalfHeight));
		FTransform Pose;
		Pose.Translation.z = HalfHeight;
		verify(CapsuleComponent->SetCapsuleLocalPose(Pose));
		verify(CapsuleComponent->SetCollisionProfileName(CollisionProfile::Pawn));
		verify(SetMovementComponent(CreateDefaultComponent<DCharacterMovementComponent>("CharacterMovement")));
	}

	auto ACharacter::GetCharacterMovement() const -> DCharacterMovementComponent*
	{
		return Cast<DCharacterMovementComponent>(GetMovementComponent());
	}

	auto ACharacter::GetMovementBase() const -> DPrimitiveComponent*
	{
		auto* Movement = GetCharacterMovement();
		return Movement ? Movement->GetMovementBase() : nullptr;
	}

	auto ACharacter::GatherTickPrerequisites(std::vector<FTickFunction*>& Out) const -> void
	{
		auto* Base = GetMovementBase();
		if (!Base || Base->GetPhysicsBodyMotionType() == EPhysicsBodyMotionType::Static) return;
		auto* Owner = Base->GetOwner();
		const auto Group = PrimaryActorTick.GetTickGroup();
		if (Owner->IsActorTickEnabled() && Owner->PrimaryActorTick.GetTickGroup() <= Group)
			Out.push_back(&Owner->PrimaryActorTick);
		for (const auto& Component : Owner->GetComponents())
		{
			if (!Component || !Component->IsComponentTickEnabled()) continue;
			auto& Tick = Component->GetPrimaryComponentTick();
			if (Tick.GetTickGroup() <= Group) Out.push_back(&Tick);
		}
	}

	auto ACharacter::BuildMovementRequest(const FPawnControlIntent& Intent) -> FCharacterMovementRequest
	{
		return {.Direction = {Intent.Move.y, Intent.Move.x, 0.0}};
	}
}
