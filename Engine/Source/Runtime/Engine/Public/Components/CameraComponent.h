#pragma once

#include "CoreMinimal.h"

#include "Components/SceneComponent.h"
#include "PostProcessSettings.h"

#include "CameraComponent.gen.h"

namespace Durin
{
	// Selects viewport-derived or fixed camera projection framing.
	DENUM()
	enum class ECameraAspectRatioMode : uint8
	{
		Viewport,
		Ratio16By9,
		Ratio16By10,
		Ratio4By3,
		Ratio1By1,
		Custom
	};

	// Defines the perspective projection inputs shared by runtime and editor cameras.
	DSTRUCT()
	struct FCameraProjectionSettings
	{
		GENERATED_BODY()

		// Vertical field of view in degrees.
		DPROPERTY(Edit, Category = "Projection", Units = "Degrees", Step = "0.1", Precision = 1,
			ClampMin = "1", ClampMax = "170")
		float FieldOfViewDegrees = 60.0f;

		DPROPERTY(Edit, Category = "Projection", Step = "0.01", Precision = 3, ClampMin = "0.001")
		float NearClip = 0.1f;

		DPROPERTY(Edit, Category = "Projection", Step = "1", Precision = 1)
		float FarClip = 500000.0f;

		// Preserve the historical viewport-driven framing unless a camera explicitly opts into a fixed output shape.
		DPROPERTY(Edit, Category = "Projection")
		ECameraAspectRatioMode AspectRatioMode = ECameraAspectRatioMode::Viewport;

		// Used only when AspectRatioMode is Custom.
		DPROPERTY(Edit, Category = "Projection", Step = "0.01", Precision = 3, ClampMin = "0.1", ClampMax = "10")
		float CustomAspectRatio = 16.0f / 9.0f;

		auto operator==(const FCameraProjectionSettings&) const -> bool = default;
	};

	// View-level distance policy: where distance-based fade begins and geometry is culled.
	// Kept separate from projection because it is a view policy, not a camera intrinsic.
	DSTRUCT()
	struct FViewDistanceSettings
	{
		GENERATED_BODY()

		DPROPERTY(Edit, Category = "View Distance", Step = "100", Precision = 1, ClampMin = "0")
		float FadeStart = 180000.0f;

		DPROPERTY(Edit, Category = "View Distance", Step = "100", Precision = 1, ClampMin = "0")
		float RenderDistance = 200000.0f;

		auto operator==(const FViewDistanceSettings&) const -> bool = default;
	};

	class DCameraComponent;
	struct FSceneViewInitOptions;

	// One view sample. The optional camera supplies post-processing and history identity.
	struct FMinimalViewInfo
	{
		FVector3 Location{0.};
		FQuat Rotation{1., 0., 0., 0.};
		FCameraProjectionSettings Projection;
		FViewDistanceSettings ViewDistance;
		const DCameraComponent* Camera = nullptr;

		ENGINE_API auto ApplyTo(FSceneViewInitOptions& View, uint32 Width, uint32 Height) const -> void;
	};

	// Provides a scene transform plus validated perspective projection and view matrices.
	DCLASS()
	class DCameraComponent : public DSceneComponent
	{
		GENERATED_BODY()
	public:
		DPROPERTY(Edit, Category = "Camera")
		bool bActive = true;
		ENGINE_API virtual auto GetCameraView() const -> FMinimalViewInfo;

		DPROPERTY(Edit, Category = "Post Process")
		FPostProcessSettings PostProcessSettings;
		DPROPERTY(Edit, Category = "Post Process", ClampMin = "0", ClampMax = "1")
		float PostProcessBlendWeight = 1.f;

		auto AddOrUpdateBlendable(DMaterialInterface* Object, float Weight = 1.f) -> void
		{ PostProcessSettings.AddBlendable(Object, Weight); }
		auto RemoveBlendable(DMaterialInterface* Object) -> void { PostProcessSettings.RemoveBlendable(Object); }

		ENGINE_API auto GetFieldOfViewDegrees() const -> float;
		ENGINE_API auto SetFieldOfViewDegrees(float InFieldOfViewDegrees) -> void;

		ENGINE_API auto GetNearClip() const -> float;
		ENGINE_API auto SetNearClip(float InNearClip) -> void;

		ENGINE_API auto GetFarClip() const -> float;
		ENGINE_API auto SetFarClip(float InFarClip) -> void;
		ENGINE_API auto SetProjectionParameters(float InFieldOfViewDegrees, float InNearClip, float InFarClip) -> void;

		ENGINE_API auto GetViewDistance() const -> const FViewDistanceSettings&;
		ENGINE_API auto SetViewDistance(const FViewDistanceSettings& InSettings) -> void;
		ENGINE_API auto SetViewDistance(float InFadeStart, float InRenderDistance) -> void;
		ENGINE_API auto GetViewFadeStart() const -> float;
		ENGINE_API auto GetViewRenderDistance() const -> float;

		ENGINE_API auto GetAspectRatioMode() const -> ECameraAspectRatioMode;
		ENGINE_API auto GetCustomAspectRatio() const -> float;
		ENGINE_API auto SetAspectRatio(ECameraAspectRatioMode InMode, float InCustomAspectRatio) -> void;
		ENGINE_API auto GetProjectionSettings() const -> const FCameraProjectionSettings&;
		ENGINE_API auto SetProjectionSettings(const FCameraProjectionSettings& InSettings) -> void;
		ENGINE_API auto ResolveAspectRatio(float ViewportAspectRatio) const -> float;
		ENGINE_API auto PreEditChangeProperty(FPropertyEditProposal& Proposal) -> std::expected<void, FObjectValidationError> override;

		ENGINE_API auto SetLookAt(const FVector3& InLocation, const FVector3& InTarget) -> void;
		ENGINE_API auto GetViewMatrix() const -> FMatrix;
		ENGINE_API auto GetProjectionMatrix(float AspectRatio) const -> FMatrix;

	private:
		auto CommitSettings(
			FCameraProjectionSettings InProjectionSettings,
			FViewDistanceSettings InViewDistance) -> void;

		DPROPERTY(Edit, Category = "Projection")
		FCameraProjectionSettings ProjectionSettings;

		DPROPERTY(Edit, Category = "View Distance")
		FViewDistanceSettings ViewDistance;
	};
}
