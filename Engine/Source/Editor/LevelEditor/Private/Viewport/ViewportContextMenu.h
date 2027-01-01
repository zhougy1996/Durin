#pragma once

#include "CoreMinimal.h"

namespace Durin
{
	class IMenu;
	class MModalLayer;
	class MWidget;
}

namespace Durin::LevelEditor
{
	struct FLevelEditorCommands;
	struct FLevelEditorContext;
	struct FOutlinerActorTargets;
	struct FViewportPickResult;

	struct FViewportContextMenu
	{
		FViewportContextMenu();
		auto GetLayer() const -> std::shared_ptr<MWidget>;
		auto Refresh(const FLevelEditorContext& Context, bool Visible) -> void;
		auto Open(FLevelEditorContext& Context, const std::shared_ptr<const FLevelEditorCommands>& Commands,
			const std::shared_ptr<MWidget>& Scene, FVector2f Point, const FViewportPickResult& Pick) -> void;

	private:
		std::weak_ptr<IMenu> Menu;
		std::shared_ptr<MModalLayer> Layer;
		std::shared_ptr<const FOutlinerActorTargets> Targets;
	};
}
