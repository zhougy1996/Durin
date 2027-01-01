#pragma once

#include "CoreMinimal.h"
#include "DObject/ObjectKey.h"

namespace Durin
{
	class DClass;
	class FMenuBuilder;
	class MModalLayer;
	class MWidget;
}

namespace Durin::LevelEditor
{
	struct FOutlinerActorTargets;

	// Shared by the level row and empty space in the scene viewport.
	auto AddActorPicker(FMenuBuilder& Menu, std::function<void(TObjectKey<DClass>)> Create) -> void;
	auto AskDeleteActors(const std::shared_ptr<MModalLayer>& Layer, const std::shared_ptr<MWidget>& Background,
		const std::shared_ptr<MWidget>& Restore, const FOutlinerActorTargets& Targets, std::function<void()> Confirm) -> void;
}
