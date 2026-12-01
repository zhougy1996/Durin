#include "Documents/LevelDocumentState.h"

#include "Workspace/LevelEditorContext.h"
#include "Editor/EditorEngine.h"
#include "Engine/Engine.h"
#include "Engine/World.h"
#include "Engine/Level.h"
#include "DObject/ObjectLifecycle.h"

namespace Durin::LevelEditor
{
	FLevelDocumentState::FLevelDocumentState(FLevelEditorContext& InContext) : Context(InContext)
	{
		Context.Document = this;
	}

	FLevelDocumentState::~FLevelDocumentState()
	{
		Context.Document = nullptr;
	}

	auto FLevelDocumentState::SynchronizeActiveWorld() -> void
	{
		auto* Editor = Context.EditorHost;
		bReadOnly = Editor && !Editor->GetCapabilities().bEditWorld;
		Synchronize(Editor ? (Editor->IsPlaying() ? Editor->GetPlayWorld() : Editor->GetEditorWorld())
			: (GEngine ? GEngine->GetWorld() : nullptr));
	}

	auto FLevelDocumentState::Synchronize(DWorld* CurrentWorld) -> void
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
