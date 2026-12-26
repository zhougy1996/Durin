#include "Actors/PostProcessVolume.h"
#include "DObject/ObjectDelegates.h"
#include "DObject/Property.h"
#include "Engine/World.h"
#include "Math/DurinMath.h"

namespace Durin
{
	namespace
	{
		auto ValidBox(const FTransform& Transform, const FVector3& Extent) -> bool
		{
			return Math::IsFinite(Transform.Translation) && Math::IsFinite(Extent)
				&& glm::all(glm::greaterThan(Extent, FVector3(0.)))
				&& std::abs(glm::dot(Transform.Rotation, Transform.Rotation) - 1.) < 1.e-6;
		}

		auto BoundsVolume(const DBoxComponent& Box) -> double
		{
			const auto& Transform = Box.GetWorldTransform();
			const auto Extent = glm::abs(Transform.Scale3D) * Box.GetBoxHalfExtent();
			if (!ValidBox(Transform, Extent)) return 0.;
			const auto Axes = glm::mat3_cast(Transform.Rotation);
			const auto AABB = glm::abs(Axes[0]) * Extent.x + glm::abs(Axes[1]) * Extent.y + glm::abs(Axes[2]) * Extent.z;
			const double Size = 8. * AABB.x * AABB.y * AABB.z;
			return std::isfinite(Size) ? Size : 0.;
		}

		auto Contribution(const IInterface_PostProcessVolume& Volume, const FPostProcessVolumeProperties& Props,
			const FVector3& Location) -> float
		{
			if (!Props.bIsEnabled || !std::isfinite(Props.BlendWeight) || !std::isfinite(Props.Priority)) return 0.f;
			const float Weight = std::clamp(Props.BlendWeight, 0.f, 1.f);
			if (Props.bIsUnbound || Weight == 0.f) return Weight;
			if (!std::isfinite(Props.BlendRadius)) return 0.f;
			const double Radius = std::max(Props.BlendRadius, 0.);
			double Distance = -1.;
			// A miss still supplies the exterior distance. Negative means the query failed.
			Volume.EncompassesPoint(Location, 0., &Distance);
			if (!(Distance >= 0. && Distance <= Radius)) return 0.f;
			return Radius < 1. ? Weight : static_cast<float>(Weight * (1. - Distance / Radius));
		}
	}

	DPostProcessVolumeBox::DPostProcessVolumeBox(const FObjectInitializer& Initializer) : Super(Initializer)
	{
		SetGenerateOverlapEvents(false);
	}

	auto DPostProcessVolumeBox::OnRegister() -> void
	{
		Super::OnRegister();
		auto* Volume = Cast<APostProcessVolume>(GetOwner());
		if (!Volume || Volume->GetBox() != this || !Volume->GetLevel()) return;
		if (auto* World = Volume->GetLevel()->GetWorld())
		{
			RegisteredWorld = World;
			World->AddPostProcessVolume(*Volume);
		}
	}

	auto DPostProcessVolumeBox::OnUnregister() -> void
	{
		if (auto* World = RegisteredWorld.Get())
			if (auto* Volume = Cast<APostProcessVolume>(GetOwner())) World->RemovePostProcessVolume(*Volume);
		RegisteredWorld = nullptr;
		Super::OnUnregister();
	}

	auto DPostProcessVolumeBox::PostEditChangeProperty(const FPropertyChangedEvent& Event) -> void
	{
		Super::PostEditChangeProperty(Event);
		if (auto* Volume = Cast<APostProcessVolume>(GetOwner())) Volume->RefreshRegistration();
	}

	auto DPostProcessVolumeBox::CanEditChange(const FProperty* Property) const -> bool
	{
		if (!Super::CanEditChange(Property)) return false;
		const auto* Volume = Cast<APostProcessVolume>(GetOwner());
		if (Volume && Volume->IsUnbound() && Property->NamePrivate == FName("BoxHalfExtent")) return false;
		return Property->NamePrivate != FName("BodyInstance") && Property->NamePrivate != FName("bGenerateOverlapEvents");
	}

	auto APostProcessVolume::CanEditChange(const FProperty* Property) const -> bool
	{
		return Super::CanEditChange(Property) && !(bUnbound && Property->NamePrivate == FName("BlendRadius"));
	}

	APostProcessVolume::APostProcessVolume(const FObjectInitializer& Initializer) : Super(Initializer)
	{
		Box = CreateDefaultComponent<DPostProcessVolumeBox>("VolumeBox");
		SetRootComponent(Box);
	}

	auto APostProcessVolume::SetPriority(float Value) -> void
	{
		if (Priority == Value) return;
		Priority = Value;
		RefreshRegistration();
	}

	auto APostProcessVolume::SetUnbound(bool Value) -> void
	{
		if (bUnbound == Value) return;
		bUnbound = Value;
		InvalidatePropertyEditState();
		RefreshRegistration();
	}

	auto APostProcessVolume::RefreshRegistration() -> void
	{
		if (Box && Box->IsRegistered() && GetLevel())
			if (auto* World = GetLevel()->GetWorld()) World->AddPostProcessVolume(*this);
	}

	auto APostProcessVolume::PostEditChangeProperty(const FPropertyChangedEvent& Event) -> void
	{
		Super::PostEditChangeProperty(Event);
		RefreshRegistration();
	}

	auto APostProcessVolume::GetProperties() const -> FPostProcessVolumeProperties
	{
		return Snapshot(Box ? BoundsVolume(*Box) : 0.);
	}

	auto APostProcessVolume::Snapshot(double Size) const -> FPostProcessVolumeProperties
	{
		return {bEnabled, bUnbound, Priority, BlendRadius, BlendWeight, &Settings, Size, GetActorGuid()};
	}

	auto APostProcessVolume::EncompassesPoint(const FVector3& Point, double SphereRadius, double* OutDistanceToPoint) const -> bool
	{
		if (OutDistanceToPoint) *OutDistanceToPoint = -1.;
		if (!Box || !Math::IsFinite(Point) || !std::isfinite(SphereRadius) || SphereRadius < 0.) return false;
		const auto& Transform = Box->GetWorldTransform();
		const auto Extent = glm::abs(Transform.Scale3D) * Box->GetBoxHalfExtent();
		if (!ValidBox(Transform, Extent)) return false;
		const auto Local = glm::conjugate(Transform.Rotation) * (Point - Transform.Translation);
		const double Distance = glm::length(glm::max(glm::abs(Local) - Extent, FVector3(0.)));
		if (!std::isfinite(Distance)) return false;
		if (OutDistanceToPoint) *OutDistanceToPoint = Distance;
		return Distance <= SphereRadius;
	}

	auto DWorld::RemovePostProcessVolume(APostProcessVolume& Volume) -> void
	{
		std::erase_if(PostProcessVolumes, [&](const FVolumeEntry& Entry) {
			auto* Owner = Entry.Owner.Get();
			return !Owner || Owner == &Volume;
		});
	}

	auto DWorld::AddPostProcessVolume(APostProcessVolume& Volume) -> void
	{
		RemovePostProcessVolume(Volume);
		if (Volume.IsTemplateObject() || !Volume.GetBox() || !Volume.GetBox()->IsRegistered()
			|| Volume.GetRootComponent() != Volume.GetBox() || !Volume.GetLevel()
			|| Volume.GetLevel()->GetWorld() != this || !Volume.GetLevel()->ContainsActor(&Volume)) return;
		const auto Props = Volume.GetProperties();
		if (!std::isfinite(Props.Priority)) return;
		auto Position = std::ranges::find_if(PostProcessVolumes, [&](const FVolumeEntry& Entry) {
			const auto Current = Entry.Owner.Get()->Snapshot(Entry.Size);
			if (Props.Priority != Current.Priority) return Props.Priority < Current.Priority;
			if (Props.bIsUnbound != Current.bIsUnbound) return Props.bIsUnbound;
			if (Props.Size != Entry.Size) return Props.Size > Entry.Size;
			return Props.VolumeGuid < Current.VolumeGuid;
		});
		PostProcessVolumes.insert(Position, FVolumeEntry{TWeakObjectPtr<APostProcessVolume>(&Volume), Props.Size});
	}

	auto DWorld::AddPostProcessingSettings(const FVector3& ViewLocation, FSceneView& View) const -> void
	{
		if (PostProcessVolumes.empty() || !Math::IsFinite(ViewLocation)) return;
		for (const auto& Entry : PostProcessVolumes)
		{
			const auto* Volume = Entry.Owner.Get();
			if (!Volume || Volume->IsBeingDestroyed()) continue;
			// Membership ends before incremental component teardown finishes.
			const auto* Level = Volume->GetLevel();
			if (!Level || !Level->IsVisible() || Level->GetWorld() != this) continue;
			const auto Props = Volume->Snapshot(Entry.Size);
			const float Weight = Contribution(*Volume, Props, ViewLocation);
			if (Weight > 0.f) View.OverridePostProcessSettings(*Props.Settings, Weight);
		}
	}
}
