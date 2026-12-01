#include "Workspace/LevelEditorContext.h"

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
	auto FLevelEditorContext::SynchronizeSelection(bool bDocumentChanged) -> void
	{
		if (bDocumentChanged)
		{
			SelectionSet.ClearSelection();
			return;
		}

		SelectionSet.Synchronize();
		ElementSelection.Synchronize();
	}

} // namespace Durin::LevelEditor
