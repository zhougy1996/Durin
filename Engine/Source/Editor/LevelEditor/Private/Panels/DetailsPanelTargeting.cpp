#include "Panels/DetailsPanelTargeting.h"

#include "Components/SceneComponent.h"
#include "Engine/Actor.h"
#include "DObject/DObjectArray.h"
#include "LevelEditorSelectionSet.h"
#include "Actors/PostProcessVolume.h"
#include "PropertyEditor/PropertyHandle.h"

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
		std::vector<DObject*> Objects;
		for (const auto& Actor : Actors) Objects.push_back(Actor.Get());
		if (const auto Handle = PropertyEditor::MakePropertyHandle(Objects, Name)) Handle->SetValue(Value);
	}

	auto GetComponentRevision(const AActor& Actor) -> FComponentRevision
	{
		return {Actor.GetComponentRevision(), GDObjectArray.GetRevision(), GDObjectArray.GetNameRevision()};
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
		FTarget Target{.Actor = TObjectKey(Actor), .Component = TObjectKey(Component),
			.bGenerated = Generated, .bReadOnly = bReadOnly || Generated};
		if (Locked) Target.Actors = Locked->Actors;
		else if (Selection->GetSelectedActors().size() > 1)
			for (const auto& Entry : Selection->GetSelectedActors()) Target.Actors.emplace_back(Entry.Get());
		for (const auto& Key : Target.Actors)
		{
			auto* Selected = Key.ResolveObjectPtr();
			if (!Selected || Selected->IsPendingKill() || !Selection->CanSelectActor(Selected)) return {.bReadOnly = bReadOnly};
		}
		Target.bMultiple = !Target.Actors.empty();
		return Target;
	}
} // namespace Durin::LevelEditor::DetailsPanelTargeting
