#pragma once

#include "CoreMinimal.h"

#include "Renderers/MeshPassTypes.h"
#include "SceneView.h"

namespace Durin
{
	enum class ESceneColorRoute : uint8 { Forward, Deferred };

	constexpr auto GetSceneColorRoute(const FSceneViewModeSettings& Mode) -> ESceneColorRoute
	{
		return Mode.UsesDeferredSceneColor() ? ESceneColorRoute::Deferred : ESceneColorRoute::Forward;
	}

	// Output routing and RDG policy shared by the entire view family.
	struct FFamilyPipelineState final
	{
		std::optional<ESceneColorRoute> SceneColorRoute;
		bool bFamilyOutput = false;
		bool bPresentOutput = false;
		bool bEnableAsyncCompute = false;
		bool bEnableTransientAliasing = false;

		auto UsesDeferredSceneColor() const -> bool { return SceneColorRoute == ESceneColorRoute::Deferred; }
		auto GetReceiverPass() const -> RendererPrivate::EMeshPipelinePass
		{
			using P = RendererPrivate::EMeshPipelinePass;
			return UsesDeferredSceneColor() ? P::GBuffer : P::Forward;
		}
	};

} // namespace Durin
