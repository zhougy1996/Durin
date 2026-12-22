#pragma once

#include "CoreMinimal.h"
#include "Components/ShapeComponent.h"
#include "DObject/WeakObjectPtr.h"
#include "Engine/Actor.h"
#include "PostProcessSettings.h"
#include "PostProcessVolume.gen.h"

namespace Durin
{
	class DWorld;

	struct FPostProcessVolumeProperties
	{
		bool bIsEnabled;
		bool bIsUnbound;
		float Priority;
		double BlendRadius;
		float BlendWeight;
		const FPostProcessSettings* Settings;
		double Size;
		FGuid VolumeGuid;
	};

	class IInterface_PostProcessVolume
	{
	public:
		virtual ~IInterface_PostProcessVolume() = default;
		virtual auto GetProperties() const -> FPostProcessVolumeProperties = 0;
		virtual auto EncompassesPoint(const FVector3& Point, double SphereRadius = 0,
			double* OutDistanceToPoint = nullptr) const -> bool = 0;
	};

	DCLASS()
	class DPostProcessVolumeBox : public DBoxComponent
	{
		GENERATED_BODY()
	public:
		ENGINE_API explicit DPostProcessVolumeBox(const FObjectInitializer& Initializer);
		ENGINE_API auto OnRegister() -> void override;
		ENGINE_API auto OnUnregister() -> void override;
		ENGINE_API auto CanEditChange(const FProperty* Property) const -> bool override;
		ENGINE_API auto PostEditChangeProperty(const FPropertyChangedEvent& Event) -> void override;
		auto BuildCollisionShape(FCollisionShape&, FTransform&) const -> bool override { return false; }
	private:
		TWeakObjectPtr<DWorld> RegisteredWorld;
	};

	DCLASS(DisplayName = "Post Process Volume", DefaultObjectName = "PostProcessVolume")
	class APostProcessVolume : public AActor, public IInterface_PostProcessVolume
	{
		GENERATED_BODY()
	public:
		ENGINE_API explicit APostProcessVolume(const FObjectInitializer& Initializer);
		DPROPERTY(Edit, Category = "Post Process")
		FPostProcessSettings Settings;
		DPROPERTY(Edit, Category = "Volume", ClampMin = "0")
		double BlendRadius = 100.;
		DPROPERTY(Edit, Category = "Volume", ClampMin = "0", ClampMax = "1")
		float BlendWeight = 1.f;
		DPROPERTY(Edit, Category = "Volume")
		bool bEnabled = true;

		auto GetBox() const -> DPostProcessVolumeBox* { return Box.Get(); }
		auto IsUnbound() const -> bool { return bUnbound; }
		ENGINE_API auto CanEditChange(const FProperty* Property) const -> bool override;
		ENGINE_API auto SetPriority(float Value) -> void;
		ENGINE_API auto SetUnbound(bool Value) -> void;
		ENGINE_API auto RefreshRegistration() -> void;
		ENGINE_API auto PostEditChangeProperty(const FPropertyChangedEvent& Event) -> void override;
		ENGINE_API auto GetProperties() const -> FPostProcessVolumeProperties override;
		ENGINE_API auto EncompassesPoint(const FVector3& Point, double SphereRadius = 0,
			double* OutDistanceToPoint = nullptr) const -> bool override;
		auto AddOrUpdateBlendable(DMaterialInterface* Object, float Weight = 1.f) -> void
		{ Settings.AddBlendable(Object, Weight); }
		auto RemoveBlendable(DMaterialInterface* Object) -> void { Settings.RemoveBlendable(Object); }

	private:
		friend class DWorld;
		auto Snapshot(double Size) const -> FPostProcessVolumeProperties;
		DPROPERTY()
		TObjectPtr<DPostProcessVolumeBox> Box;
		DPROPERTY(Edit, Category = "Volume")
		float Priority = 0.f;
		DPROPERTY(Edit, Category = "Volume", DisplayName = "Infinite Extent (Unbound)")
		bool bUnbound = false;
	};
}
