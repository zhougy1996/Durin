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

	auto ResolveDefaultComponent(AActor*) -> DActorComponent*
	{
		return nullptr;
	}

	auto ResolveSelectedComponent(AActor* Actor, DActorComponent* SelectedComponent) -> DActorComponent*
	{
		if (!SelectedComponent) return nullptr;
		if (Actor && Actor->OwnsComponent(SelectedComponent)) return SelectedComponent;
		return ResolveDefaultComponent(Actor);
	}
	auto ResolveSelectedSceneComponent(const FLevelEditorSelectionSet* Selection) -> DSceneComponent*
	{
		if (!Selection || Selection->GetSelectedActors().size() != 1) return nullptr;
		auto* Actor = Selection->GetPrimarySelectedActor();
		if (!Actor || Actor->IsPendingKill()) return nullptr;
		auto* Component = Cast<DSceneComponent>(ResolveSelectedComponent(Actor, Selection->GetSelectedComponent()));
		return Component && !Component->IsPendingKill() && !Component->IsBeingDestroyed() ? Component : nullptr;
	}

	auto CanEditComponent(const DSceneComponent* Component, bool bReadOnly) -> bool
	{
		return Component && !bReadOnly && Component->GetCreationMethod() != EComponentCreationMethod::Generated;
	}
} // namespace Durin::LevelEditor::DetailsPanelTargeting
