#pragma once

#include "CoreMinimal.h"
#include "LevelEditorAPI.h"

namespace Durin
{
	class AActor;
	class DEditorEngine;

	namespace LevelEditor
	{
		enum class EKeepSimulationScope { SelectedActors, AllActors };

		LEVELEDITOR_API auto KeepSimulationChanges(DEditorEngine& Host, EKeepSimulationScope Scope,
			std::span<AActor* const> Selection = {}) -> std::expected<uint32, std::string>;
	}
}
