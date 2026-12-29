#pragma once

#include "CoreMinimal.h"
#include "Renderers/MeshPassProcessor.h"

#include "Misc/CoreTypes.h"
#include "RendererAPI.h"
#include "Renderers/MeshRenderPreparationCommon.h"

namespace Durin
{
	class FGPUSceneDynamicContext;
	class FScene;
	struct FMeshDrawCommandPassSet;
	struct FSceneView;
	struct FSceneVisibilityResult;
	// Selects scene commands and prepares frame-local draws for uncached passes.
	class FStaticMeshRenderer final
	{
	public:
		FStaticMeshRenderer() = default;
		FStaticMeshRenderer(const FStaticMeshRenderer&) = delete;
		auto operator=(const FStaticMeshRenderer&)
			-> FStaticMeshRenderer& = delete;

		auto BuildMeshPasses(FScene& Scene, const FSceneView& View,
			FSceneVisibilityResult& Selection, FGPUSceneDynamicContext& Dynamic, FMeshDrawCommandPassSet& Output,
			ERenderPreparationMode Mode, std::optional<std::array<float, 3>> Bias = {}) -> bool;
	};
} // namespace Durin
