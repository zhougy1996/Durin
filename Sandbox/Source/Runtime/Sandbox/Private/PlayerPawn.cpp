#include "PlayerPawn.h"

#include "DefaultGameMode.h"
#include "Engine/Level.h"
#include "Engine/World.h"
#include "HealthComponent.h"
#include "InteractionComponent.h"

#include "Asset/Asset.h"
#include "Asset/Load.h"
#include "Components/CameraComponent.h"
#include "Components/ShapeComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Logging/LogMacros.h"
#include "Math/Operations.h"
#include "SandboxGameplayTuning.h"
#include "StaticMesh/StaticMesh.h"
#include "PlayerPawnDefaults.h"
#include "Engine/ProjectGameSettings.h"

namespace Durin::Sandbox
{
	APlayerPawn::APlayerPawn(const FObjectInitializer& ObjectInitializer)
		: Super(ObjectInitializer, GameplayTuning::CapsuleRadius, GameplayTuning::CapsuleHalfHeight)
	{
		Abilities = CreateDefaultComponent<DAbilitySystemComponent>("Abilities");
		Health = CreateDefaultComponent<DHealthComponent>("Health");
		InteractionUser = CreateDefaultComponent<DInteractionUserComponent>("InteractionUser");
		GetCharacterMovement()->Settings = {
			.MaxSpeed = GameplayTuning::MaximumHorizontalSpeed,
			.Acceleration = GameplayTuning::HorizontalAcceleration,
			.Braking = GameplayTuning::HorizontalDeceleration,
			.Gravity = GameplayTuning::Gravity,
			.JumpSpeed = GameplayTuning::JumpImpulse,
			.AirControl = 1.0,
			.MaxStepHeight = GameplayTuning::MaximumStepHeight,
			.WalkableFloorZ = GameplayTuning::WalkableFloorZ,
			.FloorProbeDistance = GameplayTuning::FloorProbeDistance,
			.SkinWidth = GameplayTuning::CollisionSkinWidth};

		VisualComponent = CreateDefaultComponent<DStaticMeshComponent>("GrayboxVisual");
		verify(VisualComponent->SetCollisionProfileName(CollisionProfile::NoCollision));
		verify(VisualComponent->SetupAttachment(GetCapsuleComponent()));
		VisualComponent->SetRelativeLocation({0, 0, GameplayTuning::CapsuleHalfHeight});

		CameraComponent = CreateDefaultComponent<DCameraComponent>("GameplayCamera");
		verify(CameraComponent->SetupAttachment(GetCapsuleComponent()));
		CameraComponent->SetRelativeLocation(GameplayTuning::CameraOffset);
	}

	auto APlayerPawn::BeginPlay() -> void
	{
		if (auto* Mode = Cast<ADefaultGameMode>(GetLevel()->GetWorld()->GetGameMode()))
		{
			verify(Health->Initialize(GameplayTuning::MaxHealth, Mode->GetTags()));
			verify(InteractionUser->Initialize(Mode->GetTags(), GameplayTuning::InteractionReach, GameplayTuning::EyeHeight));
			const auto& Tags = Mode->GetTags();
			const auto Energy = Tags.Find("Attribute.Energy");
			const auto Power = Tags.Find("Attribute.MendPower");
			const FAttributeSpec Schema[]{
				{Energy, EAttributeKind::Resource, 100, 0, 100},
				{Power, EAttributeKind::Parameter, 25, 0, 100}};
			verify(Abilities->Initialize(Tags, Schema, InteractionUser.Get()));
			verify(Abilities->RegisterEffect({.Identity = Tags.Find("Effect.MendBonus"), .Duration = 2,
				.StackLimit = 2, .Modifiers = {{Power, EAttributeOp::Add, 5}}}));
			verify(Abilities->RegisterEffect({.Identity = Tags.Find("Effect.EnergyRecovery"), .Duration = 3.5,
				.Pulse = FPeriodicResource{Energy, 10, 1}}));
			Focus = Abilities->Grant({Tags.Find("Ability.Focus"), 20, {Tags.Find("Cooldown.Focus"), 5},
				FTimedAbilityTag{Tags.Find("State.Focused"), 3}}).value();
			auto Requirement = FGameplayTagQuery::Build(Tags,
				{.Operands = FGameplayTagQueryExpression::FTags{Tags.Find("State.Focused")}}).value();
			Mend = Abilities->Grant({Tags.Find("Ability.Mend"), 30, {Tags.Find("Cooldown.Mend"), 1},
				Power, Requirement}).value();
			Health->OnDeath = [WeakMode = TWeakObjectPtr<ADefaultGameMode>(Mode), this](const FHealthChange&) {
				Abilities->Shutdown();
				if (auto* Active = WeakMode.Get()) Active->ScheduleRespawn(*this);
			};
		}
        const auto& DefaultData = GetGameSettings().DefaultData;
        auto* Defaults = DefaultData.IsTopLevelAsset()
            ? LoadObject<DPlayerPawnDefaults>(DefaultData, EObjectLoadFlags::NoWarn) : nullptr;
        if (Defaults && Defaults->Mesh)
        {
            auto* Mesh = Defaults->Mesh.Get();
            const double BoxSide = Mesh->GetNormalizedSize();
            const double Diameter = 2.0 * GetCapsuleComponent()->GetCapsuleRadius();
            const double Height = 2.0 * GetCapsuleComponent()->GetCapsuleHalfHeight();
            VisualComponent->SetRelativeScale3D(FVector3(Diameter, Diameter, Height) / BoxSide);
            VisualComponent->SetStaticMesh(Mesh);
        }
        else
            DURIN_WARN("Sandbox pawn defaults '{}' could not supply a mesh; the pawn remains playable without a visual.", DefaultData.ToString());

		Super::BeginPlay();
	}

	auto APlayerPawn::GetPitchDegrees() const -> double
	{
		return InteractionUser->PitchDegrees;
	}

	auto APlayerPawn::GetYawDegrees() const -> double
	{
		return Math::QuaternionToEulerDegrees(GetActorTransform().Rotation).z;
	}

	auto APlayerPawn::BuildMovementRequest(const FPawnControlIntent& Intent) -> FCharacterMovementRequest
	{
		const auto& Look = Intent.Look;
		const double YawDegrees = GetYawDegrees() + Look.x * GameplayTuning::LookDegreesPerIntent;
		auto& PitchDegrees = InteractionUser->PitchDegrees;
		const double PreviousPitchDegrees = PitchDegrees;
		PitchDegrees = std::clamp(
			PitchDegrees + Look.y * GameplayTuning::LookDegreesPerIntent,
			GameplayTuning::MinimumPitchDegrees,
			GameplayTuning::MaximumPitchDegrees);
		if (PitchDegrees != PreviousPitchDegrees)
		{
			CameraComponent->SetRelativeRotation(Math::MakeQuaternionFromAxisAngleDegrees(
				-PitchDegrees, FVectorConstants::Right));
		}
		const double Yaw = Math::DegreesToRadians(YawDegrees);
		const FVector3 Forward(std::cos(Yaw), std::sin(Yaw), 0);
		const FVector3 Right(-Forward.y, Forward.x, 0);
		FCharacterMovementRequest Request;
		Request.Direction = Forward * Intent.Move.y + Right * Intent.Move.x;
		if (Look.x != 0.0) Request.YawDegrees = YawDegrees;
		return Request;
	}
}
