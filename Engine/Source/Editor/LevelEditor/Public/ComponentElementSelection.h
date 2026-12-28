#pragma once

#include "CoreMinimal.h"
#include "DObject/StrongObjectPtr.h"
#include "LevelEditorAPI.h"
#include "LevelEditorSelection.h"
#include "LevelEditorSelectionSet.h"

namespace Durin
{
	class DActorComponent;
	class DLevelEditorSelectionState;
}

namespace Durin::LevelEditor
{
	// One ordered, transactional element selection shared by the workspace's component tools.
	class FComponentElementSelection
	{
	public:
		explicit FComponentElementSelection(FLevelEditorSelectionSet& InSelection) : Selection(InSelection) {}
		FComponentElementSelection(const FComponentElementSelection&) = delete;
		auto operator=(const FComponentElementSelection&) -> FComponentElementSelection& = delete;

		auto GetSelectedComponent() const -> DActorComponent* { return Selection.GetSelectedComponent(); }
		LEVELEDITOR_API auto Select(DActorComponent* Component, const FEditorSubElementSelection& Element) -> void;
		LEVELEDITOR_API auto Toggle(DActorComponent* Component, const FEditorSubElementSelection& Element) -> void;
		LEVELEDITOR_API auto GetRevision() const -> uint64;
		LEVELEDITOR_API auto GetPrimary() const -> const FEditorSubElementSelection&;
		LEVELEDITOR_API auto GetElements() const -> const std::vector<FEditorSubElementSelection>&;
		LEVELEDITOR_API auto Modify() -> void;
		LEVELEDITOR_API auto Clear() -> void;
		LEVELEDITOR_API auto Synchronize() -> void;

	private:
		FLevelEditorSelectionSet& Selection;
		TStrongObjectPtr<DLevelEditorSelectionState> SelectionState;
	};
}
