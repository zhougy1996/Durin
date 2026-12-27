#pragma once

#include "CoreMinimal.h"

#include "DObject/ObjectPtr.h"

namespace Durin
{
	class AActor;
	class DActorComponent;
	class DSceneComponent;
}

namespace Durin::LevelEditor
{
	class ILevelEditor;
	struct FLevelEditorContext;

	// Owns component-tree selection, mutation workflows, and immediate-mode component presentation.
	class FDetailsComponentTree final
	{
	public:
		explicit FDetailsComponentTree(std::function<bool()> InPrepareDelete) : PrepareDelete(std::move(InPrepareDelete)) {}
		auto Draw(ILevelEditor& Editor, FLevelEditorContext& Context, AActor* Actor) -> void;
		auto ResetExpansion() -> void;

	private:
		std::function<bool()> PrepareDelete;
		std::array<char, 128> ComponentTypeSearchText{};
		TObjectPtr<DActorComponent> PendingDeleteComponent;
		TObjectPtr<DSceneComponent> AddComponentParent;
		TObjectPtr<DSceneComponent> PendingExpandComponent;
		bool bAddComponentAsChild = false;
	};
} // namespace Durin::LevelEditor