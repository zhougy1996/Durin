#include "Workspace/LevelEditorContext.h"
#include "DObject/ObjectLifecycle.h"

#include "Engine/World.h"
#include "Engine/Level.h"
#include "Components/ActorComponent.h"
#include "Engine/Actor.h"
#include "Editor/EditorEngine.h"
#include "Actors/EditorActorSubsystem.h"

namespace Durin::LevelEditor
{
	auto FLevelEditorContext::GetActorEditor() const -> DEditorActorSubsystem*
	{
		return EditorHost ? EditorHost->GetEditorSubsystem<DEditorActorSubsystem>() : nullptr;
	}
	auto FLevelEditorContext::Synchronize(DWorld* CurrentWorld) -> void
	{
		DLevel* CurrentLevel = CurrentWorld ? CurrentWorld->GetCurrentLevel() : nullptr;
		if (World != CurrentWorld || Level != CurrentLevel)
		{
            ScriptEditPolicy.reset();
			World = CurrentWorld;
			Level = CurrentLevel;
            if (IsValid(EditorHost) && IsValid(Level))
                ScriptEditPolicy = std::make_unique<FEditorScriptTargetPolicyRegistration>(*EditorHost, *Level, [this] {
                    if (!IsValid(EditorHost) || !IsValid(Level) || !IsValid(World) || Level->GetWorld() != World
                        || World->GetCurrentLevel() != Level) return EEditorScriptTargetAccess::Unavailable;
                    return bReadOnly || !EditorHost->GetCapabilities().bEditWorld || !EditorHost->CanTransact() ? EEditorScriptTargetAccess::ReadOnly : EEditorScriptTargetAccess::Writable;
                });
			ClearSelection();
			return;
		}

		SelectionSet.Synchronize(World);
		ElementSelection.Synchronize();
	}

	auto FLevelEditorContext::SelectActor(AActor* Actor) -> void
	{
		ElementSelection.Clear();
		SelectionSet.SelectActor(World, Actor);
		OnActorSelectionApplied.Broadcast(GetPrimarySelectedActor());
	}

	auto FLevelEditorContext::ToggleActorSelection(AActor* Actor) -> void
	{
		if (World == nullptr || !World->ContainsActor(Actor)) return;
		if (GetSelectedComponent()) ElementSelection.Clear();
		SelectionSet.ToggleActorSelection(Actor);
		OnActorSelectionApplied.Broadcast(Actor);
	}

	auto FLevelEditorContext::SetSelectedActors(const std::vector<AActor*>& Actors, AActor* PrimaryActor) -> void
	{
		if (GetSelectedComponent()) ElementSelection.Clear();
		SelectionSet.SetSelectedActors(World, Actors, PrimaryActor);
		OnActorSelectionApplied.Broadcast(GetPrimarySelectedActor());
	}

	auto FLevelEditorContext::ClearSelection() -> void
	{
		SelectionSet.Clear();
		ElementSelection.Clear();
		OnActorSelectionApplied.Broadcast(nullptr);
	}

	auto FLevelEditorContext::SelectComponent(DActorComponent* Component) -> void
	{
		auto* Previous = GetSelectedComponent();
		SelectionSet.SelectComponent(Component);
		if (GetSelectedComponent() != Previous) ElementSelection.Clear();
	}

} // namespace Durin::LevelEditor
