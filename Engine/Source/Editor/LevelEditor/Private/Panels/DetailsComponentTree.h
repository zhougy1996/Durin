#pragma once

#include "CoreMinimal.h"

#include "DObject/ObjectPtr.h"
#include "Widgets/EditorRenameDialog.h"

namespace Durin
{
	class AActor;
	class DActorComponent;
	class DSceneComponent;
}

namespace Durin::LevelEditor
{
	class ILevelEditor;

	// Owns component-tree selection, mutation workflows, and immediate-mode component presentation.
	class FDetailsComponentTree final
	{
	public:
		explicit FDetailsComponentTree(std::function<bool()> InPrepareDelete) : PrepareDelete(std::move(InPrepareDelete)) {}
		auto Draw(ILevelEditor& Editor, AActor* Actor) -> void;
		auto ResetRenameState() -> void;

	private:
		std::function<bool()> PrepareDelete;
		std::array<char, 128> ComponentTypeSearchText{};
		TObjectPtr<DActorComponent> PendingDeleteComponent;
		TObjectPtr<DSceneComponent> AddComponentParent;
		TObjectPtr<DSceneComponent> PendingExpandComponent;
		TObjectPtr<DActorComponent> RenamingComponent;
		FEditorRenameDialog RenameDialog;
		bool bAddComponentAsChild = false;
	};
} // namespace Durin::LevelEditor