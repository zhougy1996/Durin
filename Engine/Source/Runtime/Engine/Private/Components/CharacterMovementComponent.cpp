#include "Components/CharacterMovementComponent.h"

#include "Actors/Character.h"
#include "Components/ShapeComponent.h"
#include "Engine/World.h"
#include "Math/Operations.h"

namespace Durin
{
	namespace
	{
		using EMode = ECharacterMovementMode;
		constexpr int MaxIterations = 10;
		constexpr double MinTime = 1.e-8;

		struct FMotion
		{
			FVector3 Velocity;
			FVector3 Delta;
		};

		auto Integrate(FVector3 Current, FVector3 Target, double Rate, double Seconds) -> FMotion
		{
			const auto Difference = Target - Current;
			const double Distance = Math::Length(Difference);
			if (Rate <= 0) return {Current, Current * Seconds};
			if (Distance <= DoubleSmallNumber) return {Target, Target * Seconds};
			const double Time = std::min(Seconds, Distance / Rate);
			const auto End = Time < Seconds ? Target : Current + Difference * (Rate * Time / Distance);
			return {End, (Current + End) * (0.5 * Time) + Target * (Seconds - Time)};
		}

		struct FFloor
		{
			FHitResult Hit;
			double Distance = 0;
			bool bWalkable = false;
		};

		auto IsWalkable(const FHitResult& Hit, const FCharacterMovementSettings& Settings) -> bool
		{
			return Hit.bBlockingHit && !Hit.bStartPenetrating && Hit.ImpactNormal.z >= Settings.WalkableFloorZ;
		}

		// A short forward slice can land on the rounded contact at a stair lip.
		// Confirm the actual top inside the footprint, on the same obstacle.
		auto FindStepTop(const DCapsuleComponent& Capsule, const FHitResult& Hit,
			const FCharacterMovementSettings& Settings, FHitResult& Top) -> bool
		{
			if (Hit.bStartPenetrating || Hit.ImpactNormal.z <= 0) return false;
			const FVector3 Radial(Hit.ImpactPoint.x - Hit.Location.x, Hit.ImpactPoint.y - Hit.Location.y, 0);
			const double Radius = Capsule.GetCapsuleRadius();
			const double Margin = Radius - Math::Length(Radial);
			if (Margin <= Settings.SkinWidth) return false;
			const auto Inside = Hit.ImpactPoint + Math::NormalizeOr(Radial, FVector3(0)) * (Margin * 0.5);
			FCollisionQueryParams Params;
			Params.AddIgnoredActor(Capsule.GetOwner());
			const FVector3 Probe(0, 0, Settings.MaxStepHeight + Settings.SkinWidth);
			return Capsule.GetPhysicsWorld()->LineTraceSingleByChannel(Top, Inside + Probe, Inside - Probe,
				Capsule.GetCollisionObjectType(), Params) && Top.Component == Hit.Component
				&& IsWalkable(Top, Settings);
		}

		auto FindFloor(const DCapsuleComponent& Capsule, const FCharacterMovementSettings& Settings,
			FVector3 Offset = {}, double Extra = 0) -> FFloor
		{
			FFloor Floor;
			const double Range = Settings.FloorProbeDistance + Extra;
			const double Depth = Range + Capsule.GetCapsuleRadius();
			if (Capsule.SweepForBlockingHit(Offset, {0, 0, -Depth}, Floor.Hit))
			{
				Floor.Distance = Depth * Floor.Hit.Time;
				// Use the verified tread height instead of following the capsule around the lip.
				FHitResult Top;
				if (Floor.Hit.ImpactNormal.z < 1.0 - DoubleSmallNumber
					&& FindStepTop(Capsule, Floor.Hit, Settings, Top))
				{
					const double Distance = Capsule.GetWorldLocation().z + Offset.z - Top.ImpactPoint.z;
					if (Distance >= 0 && Distance < Floor.Distance && Top.ImpactNormal.z > Floor.Hit.ImpactNormal.z + 1.e-5)
					{
						Floor.Hit = Top;
						Floor.Distance = Distance;
					}
				}
				Floor.bWalkable = Floor.Distance <= Range && IsWalkable(Floor.Hit, Settings);
			}
			return Floor;
		}

		struct FMovementSlice
		{
			const FCharacterMovementSettings& Settings;
			EMode Mode;
			FVector3 Initial;
			FVector3 Direction;
			FVector3 FloorNormal;
			FCustomMovementStep Custom;

			// Re-evaluate at time of impact so the next mode inherits only elapsed acceleration.
			auto At(double Time) const -> FMotion
			{
				if (Mode == EMode::Custom) return {Custom.Velocity, Custom.Velocity * Time};
				const bool bFlying = Mode == EMode::Flying;
				const auto Input = bFlying ? Direction : FVector3(Direction.x, Direction.y, 0);
				const auto Desired = Input * (Settings.MaxSpeed / std::max(1.0, Math::Length(Input)));
				double Rate = Math::LengthSquared(Desired) > DoubleSmallNumber ? Settings.Acceleration : Settings.Braking;
				if (Mode == EMode::Falling) Rate *= Settings.AirControl;
				auto Motion = Integrate(bFlying ? Initial : FVector3(Initial.x, Initial.y, 0), Desired, Rate, Time);
				if (Mode == EMode::Falling)
				{
					Motion.Velocity.z = Initial.z + Settings.Gravity * Time;
					Motion.Delta.z = (Initial.z + Motion.Velocity.z) * 0.5 * Time;
				}
				else if (Mode == EMode::Walking)
				{
					Motion.Delta.z = -Math::Dot(Motion.Delta, FloorNormal) / FloorNormal.z;
				}
				return Motion;
			}
		};

		struct FStepPath
		{
			FVector3 Up;
			FVector3 Forward;
			FVector3 Down;
		};

		auto PlanStep(const DCapsuleComponent& Capsule, FVector3 Forward,
			const FCharacterMovementSettings& Settings) -> std::optional<FStepPath>
		{
			Forward.z = 0;
			if (Math::LengthSquared(Forward) <= DoubleSmallNumber) return {};
			const FVector3 Up(0, 0, Settings.MaxStepHeight);
			FHitResult Hit;
			if (Capsule.SweepForBlockingHit({}, Up, Hit) || Capsule.SweepForBlockingHit(Up, Forward, Hit)) return {};
			const auto Floor = FindFloor(Capsule, Settings, Up + Forward, Up.z);
			if (!Floor.bWalkable || Floor.Distance >= Up.z
				|| Floor.Hit.ImpactPoint.z - Capsule.GetWorldLocation().z > Up.z + Settings.SkinWidth) return {};
			return FStepPath{Up, Forward, {0, 0, Settings.SkinWidth - Floor.Distance}};
		}

		auto Slide(FVector3 Delta, FVector3 Normal, FVector3 Previous) -> FVector3
		{
			const double Into = Math::Dot(Delta, Normal);
			if (Into >= 0) return Delta;
			Delta -= Normal * Into;
			if (Math::Dot(Delta, Previous) >= 0) return Delta;
			const auto Crease = Math::NormalizeOr(Math::Cross(Previous, Normal), FVector3(0));
			return Crease * Math::Dot(Delta, Crease);
		}
	}

	DCharacterMovementComponent::DCharacterMovementComponent(const FObjectInitializer& ObjectInitializer)
		: Super(ObjectInitializer)
	{
		SetComponentTickGroup(ETickingGroup::PostPhysics);
	}

	auto DCharacterMovementComponent::GetValidCharacter() const -> ACharacter*
	{
		auto* Owner = Cast<ACharacter>(GetPawnOwner());
		if (!Durin::IsValid(Owner) || Owner->IsBeingDestroyed() || Owner->GetMovementComponent() != this
			|| IsBeingDestroyed() || !IsRegistered()) return nullptr;
		auto* Capsule = Owner->GetCapsuleComponent();
		return Durin::IsValid(Capsule) && Capsule->GetOwner() == Owner && Capsule == Owner->GetRootComponent()
			&& Capsule->IsRegistered() && !Capsule->IsBeingDestroyed() && Capsule->GetPhysicsWorld()
			&& Capsule->GetPhysicsActorHandle().IsValid() ? Owner : nullptr;
	}

	auto DCharacterMovementComponent::BeginPlay() -> void
	{
		Super::BeginPlay();
		if (auto* Owner = GetValidCharacter(); Owner && Mode == EMode::Walking)
		{
			const auto Floor = FindFloor(*Owner->GetCapsuleComponent(), Settings);
			if (Floor.bWalkable) SaveBaseLocation(Floor.Hit.Component);
		}
	}

	auto DCharacterMovementComponent::EndPlay(EEndPlayReason Reason) -> void
	{
		SetComponentTickEnabled(false);
		BasedMovement = {};
		Super::EndPlay(Reason);
	}

	auto DCharacterMovementComponent::TickComponent(float DeltaSeconds) -> void
	{
		// One-shot follow after a Physics driver. Never consume intent or integrate a second time.
		SetComponentTickEnabled(false);
		auto* Owner = GetValidCharacter();
		if (!Owner || Mode != EMode::Walking || !std::isfinite(DeltaSeconds) || DeltaSeconds <= 0) return;
		const TObjectKey<DCharacterMovementComponent> Self(this);
		UpdateBasedMovement(DeltaSeconds);
		if (!Self.ResolveObjectPtr() || GetValidCharacter() != Owner || Mode != EMode::Walking) return;
		const auto Floor = FindFloor(*Owner->GetCapsuleComponent(), Settings);
		if (Floor.bWalkable) SaveBaseLocation(Floor.Hit.Component);
		else SetMovementMode(EMode::Falling);
	}

	auto DCharacterMovementComponent::IsGrounded() const -> bool
	{
		const auto* Owner = GetValidCharacter();
		return Owner && Mode == EMode::Walking && GetVelocity().z <= 0
			&& FindFloor(*Owner->GetCapsuleComponent(), Settings).bWalkable;
	}

	auto DCharacterMovementComponent::SetMovementMode(EMode NewMode, uint8 CustomId) -> void
	{
		if (NewMode != EMode::Custom) CustomId = 0;
		if ((Mode == NewMode && CustomMode == CustomId) || TransitionDepth >= MaxIterations) return;
		const auto Previous = Mode;
		const auto PreviousCustom = CustomMode;
		if (Previous == EMode::Walking && NewMode == EMode::Falling)
			SetVelocity(GetVelocity() + GetImpartedMovementBaseVelocity());
		BasedMovement = {};
		Mode = NewMode;
		CustomMode = CustomId;
		if (Mode == EMode::Disabled) SetVelocity(FVector3(0));
		if (Mode == EMode::Walking) SetVelocity({GetVelocity().x, GetVelocity().y, 0});
		if (auto* Owner = GetValidCharacter())
		{
			if (Mode == EMode::Walking)
			{
				const auto Floor = FindFloor(*Owner->GetCapsuleComponent(), Settings);
				if (Floor.bWalkable) SaveBaseLocation(Floor.Hit.Component);
			}
			const TObjectKey<DCharacterMovementComponent> Self(this);
			++TransitionDepth;
			Owner->OnMovementModeChanged(Previous, PreviousCustom);
			if (Self.ResolveObjectPtr()) --TransitionDepth;
		}
	}

	auto DCharacterMovementComponent::ProcessLanded(const FHitResult& Hit) -> void
	{
		auto* Owner = GetValidCharacter();
		if (!Owner || Mode != EMode::Falling) return;
		const auto ImpactVelocity = GetVelocity();
		const TObjectKey<DCharacterMovementComponent> Self(this);
		Owner->Landed(Hit, ImpactVelocity);
		if (Self.ResolveObjectPtr() && Mode == EMode::Falling && GetValidCharacter()
			&& FindFloor(*Owner->GetCapsuleComponent(), Settings).bWalkable)
			SetMovementMode(EMode::Walking);
	}

	auto DCharacterMovementComponent::PerformMovement(const FPawnControlIntent& Intent, float DeltaSeconds) -> void
	{
		auto* Owner = GetValidCharacter();
		if (!Owner || Mode == EMode::Disabled || !std::isfinite(DeltaSeconds) || DeltaSeconds <= 0) return;
		const TObjectKey<DCharacterMovementComponent> Self(this);
		const auto StillValid = [&] { return Self.ResolveObjectPtr() && GetValidCharacter() == Owner; };
		if (Mode == EMode::Walking && !NeedsPostPhysicsUpdate())
		{
			UpdateBasedMovement(DeltaSeconds);
			if (!StillValid() || Mode == EMode::Disabled) return;
		}
		const auto Request = Owner->BuildMovementRequest(Intent);
		if (!StillValid() || Mode == EMode::Disabled || !Math::IsFinite(Request.Direction)
			|| (Request.YawDegrees && !std::isfinite(*Request.YawDegrees))) return;
		auto& Capsule = *Owner->GetCapsuleComponent();
		if (Request.YawDegrees)
		{
			const auto Facing = Math::MakeQuaternionFromAxisAngleDegrees(*Request.YawDegrees, FVectorConstants::Up);
			Capsule.MoveComponent({}, Facing, false);
			if (!StillValid()) return;
		}

		double Remaining = std::min<double>(DeltaSeconds, 0.05);
		bool bJump = Intent.bJumpPressed;
		FVector3 Normal(0), Previous(0);
		for (int Iteration = 0; Iteration < MaxIterations && Remaining > MinTime; ++Iteration)
		{
			if (!StillValid() || Mode == EMode::Disabled) return;
			FFloor Floor;
			if (Mode == EMode::Walking)
			{
				Floor = FindFloor(Capsule, Settings);
				if (Floor.bWalkable && Floor.Hit.Component != GetMovementBase()) SaveBaseLocation(Floor.Hit.Component);
				if (!Floor.bWalkable || GetVelocity().z > 0 || bJump)
				{
					if (bJump && Floor.bWalkable && GetVelocity().z <= 0)
						SetVelocity({GetVelocity().x, GetVelocity().y, Settings.JumpSpeed});
					bJump = false;
					SetMovementMode(EMode::Falling);
					continue;
				}
			}
			bJump = false;
			const auto StartMode = Mode;
			const auto Initial = GetVelocity();
			double Seconds = Remaining;
			FCustomMovementStep Custom;
			if (Mode == EMode::Custom)
			{
				const auto Id = CustomMode;
				Custom = Owner->GetCustomMovement(Id, Remaining);
				if (!StillValid()) return;
				if (Mode != StartMode || Id != CustomMode) continue;
				if (!std::isfinite(Custom.Seconds) || Custom.Seconds <= MinTime || !Math::IsFinite(Custom.Velocity))
				{
					SetVelocity(FVector3(0));
					SetMovementMode(EMode::Falling);
					continue;
				}
				Seconds = std::min(Remaining, Custom.Seconds);
			}
			else if (Mode == EMode::Falling && Initial.z > 0 && Settings.Gravity < 0)
			{
				const double Apex = -Initial.z / Settings.Gravity;
				if (Apex > MinTime) Seconds = std::min(Seconds, Apex);
			}

			const FMovementSlice Slice{Settings, StartMode, Initial, Request.Direction, Floor.Hit.ImpactNormal, Custom};
			const auto Motion = Slice.At(Seconds);
			const auto Delta = Slide(Motion.Delta, Normal, Previous);
			FHitResult Hit;
			const bool bMoved = Capsule.MoveComponent(Delta, Capsule.GetWorldRotation(), true, &Hit);
			if (!StillValid() || Mode != StartMode || (!bMoved && !Hit.bBlockingHit && Delta != FVector3(0))) return;
			if (Hit.bStartPenetrating)
			{
				const double Push = std::min(Hit.PenetrationDepth + Settings.SkinWidth, Capsule.GetCapsuleRadius());
				if (!Capsule.MoveComponent(Hit.ImpactNormal * Push, Capsule.GetWorldRotation(), true)) return;
				continue;
			}

			const double Elapsed = Seconds * Hit.Time;
			Remaining -= Elapsed;
			SetVelocity(Hit.bBlockingHit ? Slice.At(Elapsed).Velocity : Motion.Velocity);
			if (Mode == EMode::Custom)
			{
				if (Hit.bBlockingHit) SetVelocity(FVector3(0));
				SetMovementMode(Hit.bBlockingHit ? EMode::Falling : Custom.NextMode, CustomMode);
				continue;
			}
			if (Hit.bBlockingHit)
			{
				if (Mode == EMode::Falling && GetVelocity().z <= 0 && IsWalkable(Hit, Settings)
					&& Hit.ImpactPoint.z < Capsule.GetWorldLocation().z + Capsule.GetCapsuleRadius()
					&& FindFloor(Capsule, Settings).bWalkable)
				{
					ProcessLanded(Hit);
					Normal = Previous = FVector3(0);
					continue;
				}
				if (Mode == EMode::Walking && std::abs(Hit.ImpactNormal.z) < Settings.WalkableFloorZ)
				{
					if (const auto Step = PlanStep(Capsule, Delta * (1 - Hit.Time), Settings))
					{
						for (const auto& Segment : {Step->Up, Step->Forward, Step->Down})
						{
							const auto End = Capsule.GetWorldLocation() + Segment;
							FHitResult Block;
							Capsule.MoveComponent(Segment, Capsule.GetWorldRotation(), true, &Block);
							if (!StillValid() || Mode != StartMode || Block.bBlockingHit
								|| Math::LengthSquared(Capsule.GetWorldLocation() - End) > 1.e-12) return;
						}
						SetVelocity(Motion.Velocity);
						break;
					}
				}
				Previous = Normal;
				Normal = Hit.ImpactNormal;
				if (Mode == EMode::Walking && Normal.z < Settings.WalkableFloorZ)
					Normal = Math::NormalizeOr(FVector3(Normal.x, Normal.y, 0), Normal);
				if (Normal.z <= -Settings.WalkableFloorZ && GetVelocity().z > 0)
					SetVelocity({GetVelocity().x, GetVelocity().y, 0});
				if (Mode == EMode::Flying) SetVelocity(Slide(GetVelocity(), Normal, Previous));
			}
		}

		if (!StillValid() || Mode != EMode::Walking) return;
		const auto Support = FindFloor(Capsule, Settings);
		if (!Support.bWalkable) SetMovementMode(EMode::Falling);
		else
		{
			Capsule.MoveComponent({0, 0, Settings.SkinWidth - Support.Distance}, Capsule.GetWorldRotation(), true);
			if (StillValid() && Mode == EMode::Walking)
			{
				SaveBaseLocation(Support.Hit.Component);
				if (NeedsPostPhysicsUpdate()) SetComponentTickEnabled(true);
			}
		}
	}
}
