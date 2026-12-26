#include "InteractionComponent.h"

#include "ActionLifetime.h"
#include "Actors/Controller.h"
#include "Actors/Pawn.h"
#include "Components/PrimitiveComponent.h"
#include "HealthComponent.h"
#include "Math/Operations.h"

namespace Durin
{
	DInteractionComponent::DInteractionComponent(const FObjectInitializer& Initializer) : Super(Initializer)
	{
		SetComponentTickEnabled(false);
	}

	DInteractionUserComponent::DInteractionUserComponent(const FObjectInitializer& Initializer) : Super(Initializer)
	{
		SetComponentTickEnabled(false);
	}

	auto DInteractionUserComponent::Initialize(const FGameplayTagDictionary& Tags, double Range, double Height) -> bool
	{
		if (Facts || !std::isfinite(Range) || Range <= 0 || !std::isfinite(Height)) return false;
		Facts.emplace(Tags);
		Reach = Range;
		EyeHeight = Height;
		return true;
	}

	auto DInteractionUserComponent::GetFacts() const -> FGameplayTagContainer
	{
		auto Snapshot = Facts.value();
		for (auto* Health : GetOwner()->FindComponentsByClass<DHealthComponent>())
			if (Health->IsDead()) Snapshot.AddTag(Snapshot.GetDictionary().Find("State.Dead"));
		return Snapshot;
	}

	auto DInteractionUserComponent::Discover() const -> std::expected<FInteractionCandidate, EInteractionResult>
	{
		using enum EInteractionResult;
		if (GIsGameThreadIdInitialized) CheckGameThread();
		if (!Actions::Live(this) || !Facts || !bEnabled || !std::isfinite(PitchDegrees)) return std::unexpected(Denied);
		auto* Pawn = Cast<APawn>(GetOwner());
		auto* World = Actions::LiveWorld(Pawn);
		if (!World) return std::unexpected(Interrupted);
		auto* Controller = Pawn->GetController();
		if (Actions::LiveWorld(Controller) != World || Controller->GetPawn() != Pawn) return std::unexpected(Interrupted);
		for (auto* Health : Pawn->FindComponentsByClass<DHealthComponent>())
			if (Health->IsDead()) return std::unexpected(Denied);

		const auto Pose = Pawn->GetActorTransform();
		const auto Start = Pose.Translation + FVector3(0, 0, EyeHeight);
		const auto Pitch = Math::DegreesToRadians(PitchDegrees);
		const auto Aim = Math::RotateVector(Pose.Rotation, FVector3(std::cos(Pitch), 0, std::sin(Pitch)));
		FCollisionQueryParams Params;
		Params.AddIgnoredActor(Pawn);
		if (auto* Root = Cast<DPrimitiveComponent>(Pawn->GetRootComponent())) Params.AddIgnoredComponent(Root);
		FHitResult Hit;
		if (!World->LineTraceSingleByChannel(Hit, Start, Start + Reach * Aim, ECollisionChannel::Visibility, Params)
			|| !Actions::Live(Hit.Component) || Hit.Component->GetOwner() != Hit.Actor
			|| Actions::LiveWorld(Hit.Actor) != World || Hit.Actor == Pawn) return std::unexpected(NoTarget);

		DInteractionComponent* Endpoint = nullptr;
		for (auto* Target : Hit.Actor->FindComponentsByClass<DInteractionComponent>())
		{
			if (!Actions::Live(Target) || !Target->bEnabled) continue;
			if (Endpoint) return std::unexpected(Denied);
			Endpoint = Target;
		}
		if (!Endpoint) return std::unexpected(NoTarget);
		if (Endpoint->bConsumed) return std::unexpected(AlreadyUsed);
		if (Endpoint->bExecuting) return std::unexpected(Interrupted);
		if (!Endpoint->Effect || (Endpoint->Requirement && !Endpoint->Requirement->Matches(*Facts)))
			return std::unexpected(Denied);
		return FInteractionCandidate{Pawn, Controller, Hit.Component, Endpoint};
	}

	auto DInteractionUserComponent::Commit(const FInteractionCandidate& Candidate) -> EInteractionResult
	{
		using enum EInteractionResult;
		auto Current = Discover();
		if (!Current) return Current.error() == NoTarget ? Interrupted : Current.error();
		auto* Target = Candidate.Endpoint.Get();
		if (Current->User.Get() != Candidate.User.Get() || Current->Controller.Get() != Candidate.Controller.Get()
			|| Current->Primitive.Get() != Candidate.Primitive.Get() || Current->Endpoint.Get() != Target) return Interrupted;

		Actions::TDeliveryGuard Guard(Target, &DInteractionComponent::bExecuting);
		const auto Effect = Target->Effect;
		const bool OneShot = Target->bOneShot;
		if (!Effect(*this)) return Denied;
		if (Actions::Live(Candidate.Endpoint.Get()) && Actions::LiveWorld(Target->GetOwner()))
		{
			Target->bConsumed = OneShot;
			auto* Pawn = Candidate.User.Get();
			auto* Controller = Candidate.Controller.Get();
			if (Pawn && Controller && Controller->GetPawn() == Pawn && Pawn->GetController() == Controller
				&& Actions::LiveWorld(Pawn) == Actions::LiveWorld(Target->GetOwner()))
			{
				if (auto Notify = Target->OnApplied) Notify();
			}
		}
		return Applied;
	}

	auto DInteractionUserComponent::Interact() -> EInteractionResult
	{
		auto Candidate = Discover();
		return Candidate ? Commit(*Candidate) : Candidate.error();
	}
}
