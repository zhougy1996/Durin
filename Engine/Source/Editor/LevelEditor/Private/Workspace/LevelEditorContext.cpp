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
