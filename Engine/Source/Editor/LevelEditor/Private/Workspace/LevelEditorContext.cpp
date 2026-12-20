#include "Workspace/LevelEditorContext.h"

#include "DObject/ObjectLifecycle.h"
#include "Engine/Engine.h"
#include "Engine/World.h"
#include "Engine/Level.h"
#include "Components/ActorComponent.h"
#include "Engine/Actor.h"
#include "Editor/EditorEngine.h"
#include "Actors/EditorActorSubsystem.h"

namespace Durin::LevelEditor
{
	auto EditActorSelection(EKey Key, DEditorActorSubsystem* Editor, DLevel& Level, FLevelEditorSelectionSet& Selection) -> bool
	{
		if (!Editor) return false;
		std::vector<AActor*> Actors;
		if (Key != EKey::V)
			for (const auto& Actor : Selection.GetSelectedActors()) Actors.push_back(Actor.Get());
		if (Key == EKey::C) return Editor->CopyActors(Level, Actors, {false});
		if (Key == EKey::Delete)
		{
			if (!Editor->DestroyActors(Level, Actors, {false})) return false;
			Selection.ClearSelection();
			return true;
		}
		if (Key != EKey::V && Key != EKey::D) return false;
		const auto Copies = Key == EKey::V ? Editor->PasteActors(Level, {false}) : Editor->DuplicateActors(Level, Actors, {false});
		if (Copies.empty()) return false;
		Actors.clear();
		for (const auto& Actor : Copies) Actors.push_back(Actor.Get());
		Selection.SetSelectedActors(Actors);
		return true;
	}

	auto FLevelEditorContext::GetActorEditor() const -> DEditorActorSubsystem*
	{
		return EditorHost ? EditorHost->GetEditorSubsystem<DEditorActorSubsystem>() : nullptr;
	}

	auto FLevelEditorContext::SynchronizeActiveWorld() -> void
	{
		auto* Editor = EditorHost;
		bReadOnly = Editor && !Editor->GetCapabilities().bEditWorld;
		SynchronizeWorld(Editor ? (Editor->IsPlaying() ? Editor->GetPlayWorld() : Editor->GetEditorWorld())
			: (GEngine ? GEngine->GetWorld() : nullptr));
	}

	auto FLevelEditorContext::SynchronizeWorld(DWorld* CurrentWorld) -> void
	{
		auto* Editor = EditorHost;
		auto* CurrentLevel = CurrentWorld ? CurrentWorld->GetCurrentLevel() : nullptr;
		if (World != CurrentWorld || Level != CurrentLevel)
		{
			ScriptEditPolicy.reset();
			World = CurrentWorld;
			Level = CurrentLevel;
			if (IsValid(Editor) && IsValid(Level))
				ScriptEditPolicy.emplace(*Editor, *Level, [this, Editor] {
					if (!IsValid(Editor) || !IsValid(Level) || !IsValid(World) || Level->GetWorld() != World
						|| World->GetCurrentLevel() != Level) return EEditorScriptTargetAccess::Unavailable;
					if (bReadOnly || !Editor->GetCapabilities().bEditWorld || !Editor->CanTransact())
						return EEditorScriptTargetAccess::ReadOnly;
					return EEditorScriptTargetAccess::Writable;
				});
			SelectionSet.ClearSelection();
			return;
		}

		SelectionSet.Synchronize();
		ElementSelection.Synchronize();
	}

} // namespace Durin::LevelEditor
