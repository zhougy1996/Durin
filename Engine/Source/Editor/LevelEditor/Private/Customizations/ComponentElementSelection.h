#pragma once

#include "CoreMinimal.h"
#include "DObject/StrongObjectPtr.h"
#include "LevelEditorSelection.h"

namespace Durin
{
	class DActorComponent;
	class DLevelEditorSelectionState;
}

namespace Durin::LevelEditor
{
	struct FLevelEditorContext;

	// One ordered, transactional element selection shared by the workspace's component tools.
	class FComponentElementSelection
	{
	public:
		explicit FComponentElementSelection(FLevelEditorContext& InContext) : Context(InContext) {}
		FComponentElementSelection(const FComponentElementSelection&) = delete;
		auto operator=(const FComponentElementSelection&) -> FComponentElementSelection& = delete;

		auto Select(DActorComponent* Component, const FEditorSubElementSelection& Element) -> void;
		auto Toggle(DActorComponent* Component, const FEditorSubElementSelection& Element) -> void;
		auto GetPrimary() const -> const FEditorSubElementSelection&;
		auto GetElements() const -> const std::vector<FEditorSubElementSelection>&;
		auto Modify() -> void;
		auto Clear() -> void;
		auto Synchronize() -> void;

	private:
		FLevelEditorContext& Context;
		TStrongObjectPtr<DLevelEditorSelectionState> SelectionState;
	};
}
