#include "Panels/DetailsPanelTargeting.h"

#include "Components/SceneComponent.h"
#include "Engine/Actor.h"
#include "LevelEditorSelectionSet.h"
#include "Actors/PostProcessVolume.h"
#include "DObject/Class.h"
#include "DObject/PropertyChange.h"
#include "Transactions/Transactor.h"

namespace Durin::LevelEditor::DetailsPanelTargeting
{
	auto GetVolumeSelection(std::span<const TObjectPtr<AActor>> Actors) -> std::optional<FVolumeSelection>
	{
		std::optional<FVolumeSelection> Result;
		for (const auto& Actor : Actors)
		{
			const auto* Volume = Cast<APostProcessVolume>(Actor.Get());
			if (!Volume) return {};
			if (!Result) Result = FVolumeSelection{Volume->bEnabled, Volume->IsUnbound()};
			Result->MixedEnabled |= Result->Enabled != Volume->bEnabled;
			Result->MixedUnbound |= Result->Unbound != Volume->IsUnbound();
		}
		return Result;
	}

	auto SetVolumeFlag(std::span<const TObjectPtr<AActor>> Actors, FName Name, bool Value) -> void
	{
		const bool Enabled = Name == FName("bEnabled");
		if ((!Enabled && Name != FName("bUnbound")) || !GetVolumeSelection(Actors)) return;
		const auto* Field = APostProcessVolume::StaticClass()->FindPropertyByName(Name);
		FScopedTransaction Transaction("Edit post process volumes");
		for (const auto& Actor : Actors)
		{
			auto* Volume = Cast<APostProcessVolume>(Actor.Get());
			if ((Enabled ? Volume->bEnabled : Volume->IsUnbound()) == Value) continue;
			Volume->Modify();
			if (Enabled) Volume->bEnabled = Value;
			else Volume->SetUnbound(Value);
			Volume->PostEditChangeProperty({.MemberProperty = Field, .LeafProperty = Field});
		}
	}

	auto IsLiveComponent(const DActorComponent* Component) -> bool
	{
		return Component && !Component->IsPendingKill() && !Component->IsBeingDestroyed();
	}

	auto ResolveSelectedComponent(AActor* Actor, DActorComponent* SelectedComponent) -> DActorComponent*
	{
		return Actor && Actor->OwnsComponent(SelectedComponent) && IsLiveComponent(SelectedComponent) ? SelectedComponent : nullptr;
	}

	auto FTarget::InspectedObject() const -> DObject*
	{
		return (Component.IsNull() ? Actor.GetKey() : Component.GetKey()).ResolveObjectPtr();
	}

	auto FTarget::SceneComponent() const -> DSceneComponent*
	{
		return Cast<DSceneComponent>(Component.ResolveObjectPtr());
	}

	auto ResolveTarget(const FLevelEditorSelectionSet* Selection, bool bReadOnly, const FTarget* Locked) -> FTarget
	{
		if (!Selection) return {.bReadOnly = bReadOnly};
		auto* Actor = Locked ? Locked->Actor.ResolveObjectPtr() : Selection->GetPrimarySelectedActor();
		if (!Actor || Actor->IsPendingKill() || !Selection->CanSelectActor(Actor)) return {.bReadOnly = bReadOnly};
		auto* Component = ResolveSelectedComponent(Actor, Locked ? Locked->Component.ResolveObjectPtr() : Selection->GetSelectedComponent());
		const bool Generated = Component && Component->GetCreationMethod() == EComponentCreationMethod::Generated;
		return {.Actor = TObjectKey(Actor), .Component = TObjectKey(Component),
			.bMultiple = !Locked && Selection->GetSelectedActors().size() > 1, .bGenerated = Generated, .bReadOnly = bReadOnly || Generated};
	}
} // namespace Durin::LevelEditor::DetailsPanelTargeting
