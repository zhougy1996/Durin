#include "Components/MovingPlatformComponent.h"

#include "Components/PrimitiveComponent.h"
#include "Engine/Actor.h"
#include "Math/Operations.h"

namespace Durin
{
	DMovingPlatformComponent::DMovingPlatformComponent(const FObjectInitializer& ObjectInitializer)
		: Super(ObjectInitializer)
	{
		SetComponentTickEnabled(true);
	}

	auto DMovingPlatformComponent::BeginPlay() -> void
	{
		Super::BeginPlay();
		TravelPhase = 0.0;
		if (auto* Root = Cast<DPrimitiveComponent>(GetOwner()->GetRootComponent());
			Root && Root->GetPhysicsBodyMotionType() == EPhysicsBodyMotionType::Static)
		{
			PromotedRoot = TObjectKey<DPrimitiveComponent>(Root);
			Root->SetPhysicsBodyMotionType(EPhysicsBodyMotionType::Kinematic);
		}
	}

	auto DMovingPlatformComponent::EndPlay(EEndPlayReason Reason) -> void
	{
		if (auto* Root = PromotedRoot.ResolveObjectPtr();
			Root && Root->GetPhysicsBodyMotionType() == EPhysicsBodyMotionType::Kinematic)
			Root->SetPhysicsBodyMotionType(EPhysicsBodyMotionType::Static);
		PromotedRoot = {};
		Super::EndPlay(Reason);
	}

	auto DMovingPlatformComponent::TickComponent(float DeltaSeconds) -> void
	{
		Super::TickComponent(DeltaSeconds);
		auto* Root = GetOwner() ? GetOwner()->GetRootComponent() : nullptr;
		if (!Root || !std::isfinite(DeltaSeconds) || DeltaSeconds <= 0
			|| !Math::IsFinite(LinearVelocity) || !Math::IsFinite(AngularVelocityDegrees)) return;
		const double Seconds = DeltaSeconds;
		auto Rotation = Root->GetWorldRotation();
		const double Speed = Math::Length(AngularVelocityDegrees);
		if (Speed > DoubleSmallNumber)
			Rotation = Math::MakeQuaternionFromAxisAngleDegrees(Speed * Seconds, AngularVelocityDegrees / Speed) * Rotation;
		double TravelSeconds = Seconds;
		if (std::isfinite(OneWaySeconds) && OneWaySeconds > DoubleSmallNumber)
		{
			// Fold phase over both legs so a long frame never drops endpoint overshoot.
			const double NextPhase = std::fmod(TravelPhase + Seconds / OneWaySeconds, 2.0);
			TravelSeconds = (std::abs(1.0 - TravelPhase) - std::abs(1.0 - NextPhase)) * OneWaySeconds;
			TravelPhase = NextPhase;
		}
		else TravelPhase = 0.0;
		Root->MoveComponent(LinearVelocity * TravelSeconds, Rotation, false);
	}
}
