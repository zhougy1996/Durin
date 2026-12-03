#include "Lifecycle/ActiveLevelState.h"

#include "Workspace/LevelEditorContext.h"
#include "Editor/EditorEngine.h"
#include "Engine/Engine.h"
#include "Engine/World.h"
#include "Engine/Level.h"
#include "DObject/ObjectLifecycle.h"

namespace Durin::LevelEditor
{
	FActiveLevelState::FActiveLevelState(FLevelEditorContext& InContext) : Context(InContext)
	{
		Context.ActiveLevelState = this;
	}

	FActiveLevelState::~FActiveLevelState()
	{
		Context.ActiveLevelState = nullptr;
	}

	auto FActiveLevelState::SynchronizeActiveWorld() -> void
	{
		auto* Editor = Context.EditorHost;
		bReadOnly = Editor && !Editor->GetCapabilities().bEditWorld;
		Synchronize(Editor ? (Editor->IsPlaying() ? Editor->GetPlayWorld() : Editor->GetEditorWorld())
			: (GEngine ? GEngine->GetWorld() : nullptr));
	}

	auto FActiveLevelState::Synchronize(DWorld* CurrentWorld) -> void
	{
		auto* Editor = Context.EditorHost;
		auto* CurrentLevel = CurrentWorld ? CurrentWorld->GetCurrentLevel() : nullptr;
		const bool bChanged = World != CurrentWorld || Level != CurrentLevel;
		if (bChanged)
		{
			ScriptEditPolicy.reset();
			World = CurrentWorld;
			Level = CurrentLevel;
			if (IsValid(Editor) && IsValid(Level))
				ScriptEditPolicy = std::make_unique<FEditorScriptTargetPolicyRegistration>(*Editor, *Level, [this, Editor] {
					if (!IsValid(Editor) || !IsValid(Level) || !IsValid(World) || Level->GetWorld() != World
						|| World->GetCurrentLevel() != Level) return EEditorScriptTargetAccess::Unavailable;
					if (bReadOnly || !Editor->GetCapabilities().bEditWorld || !Editor->CanTransact())
						return EEditorScriptTargetAccess::ReadOnly;
					return EEditorScriptTargetAccess::Writable;
				});
		}
		Context.SynchronizeSelection(bChanged);
	}
}
