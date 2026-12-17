#pragma once

#include "Engine/Engine.h"

namespace Durin
{
	struct FMapChangeTestAccess
	{
		static auto Tick(DEngine& Engine) -> void { Engine.TickMapChange(); }
		static auto SetRenderer(DEngine& Engine, IRendererModule& Renderer) -> void { Engine.RendererModule = &Renderer; }
		static auto SetAssetManager(DEngine& Engine, DAssetManager* Manager) -> void { Engine.AssetManager = Manager; }
	};
}
