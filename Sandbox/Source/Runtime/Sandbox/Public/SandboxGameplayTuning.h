#pragma once

#include "CoreMinimal.h"

#include "Math/Vector.h"

namespace Durin::Sandbox::GameplayTuning
{
	inline constexpr double MaxHealth = 100.0;
	inline constexpr double InteractionReach = 3.0;
	inline constexpr double EyeHeight = 1.6;
	inline constexpr double HazardDamage = 40.0;
	inline constexpr double PickupHealth = 25.0;
	inline constexpr double RespawnDelay = 0.25;
	inline constexpr double DigitalMoveScale = 1.0;
	inline constexpr double LookDegreesPerIntent = 8.0;
	inline constexpr double MouseDegreesPerPixel = 0.12;
	inline constexpr double MouseIntentPerPixel = MouseDegreesPerPixel / LookDegreesPerIntent;
	inline constexpr double MouseMinorAxisNoiseCounts = 1.0;
	inline constexpr double MouseDominantAxisThresholdCounts = 4.0;
	inline constexpr double MinimumPitchDegrees = -80.0;
	inline constexpr double MaximumPitchDegrees = 80.0;
	inline constexpr double MaximumHorizontalSpeed = 6.0;
	inline constexpr double HorizontalAcceleration = 24.0;
	inline constexpr double HorizontalDeceleration = 32.0;
	inline constexpr double Gravity = -20.0;
	inline constexpr double JumpImpulse = 8.0;
	inline constexpr double CapsuleRadius = 0.4;
	inline constexpr double CapsuleHalfHeight = 1.0;
	inline constexpr double CollisionSkinWidth = 0.001;
	inline constexpr double FloorProbeDistance = 0.08;
	inline constexpr double MaximumStepHeight = 0.45;
	inline constexpr double WalkableFloorZ = 0.7;
	inline constexpr FVector3 CameraOffset{-6.0, 0.0, 3.0};
}
