#pragma once

#include "CoreMinimal.h"
#include "Modules/ModuleManager.h"

#if DURIN_WITH_EDITOR
namespace Durin::Testing
{
	// Opt-in process-root module setup for native fixtures that execute authored builds.
	inline auto LoadAssetBuildModulesForTests() -> void
	{
		FModuleManager::Get().LoadModuleChecked("TextureCompressor");
		FModuleManager::Get().LoadModuleChecked("MeshBuilder");
	}
}
#endif
