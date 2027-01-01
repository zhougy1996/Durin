#pragma once

#include "CoreMinimal.h"

namespace Durin
{
	class AActor;
	class DClass;
	class DLevel;
	class FClassIconSet;
	enum class EEditorIcon;
}

namespace Durin::LevelEditor
{
	auto RegisterLevelEditorClassIcons(FClassIconSet& Icons) -> void;
	auto ActorIcon(AActor* Actor) -> EEditorIcon;
	auto ComponentCategory(const DClass* Type) -> std::string_view;
	auto LevelDisplayName(const DLevel* Level) -> std::string;
}
