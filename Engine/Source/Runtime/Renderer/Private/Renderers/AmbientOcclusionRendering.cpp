#include "Renderers/AmbientOcclusionRendering.h"
#include "Renderers/GroundTruthAmbientOcclusionRenderer.h"
#include "Renderers/SceneRendererProfiling.h"
#include "Renderers/SceneViewPreparation.h"

namespace Durin
{
	auto AnalyzeAmbientOcclusionRequest(const FSceneView& View, const FSceneViewRenderOptions& Options,
		const FRendererQualificationPolicy& Qualification, bool bProductionDeferred)
		-> std::optional<FAmbientOcclusionPassSettings>
	{
		const auto& Settings = View.Settings.AmbientOcclusion;
		const auto DebugMode = Options.GroundTruthAmbientOcclusionDebugMode;
		const bool bRequested = (bProductionDeferred && Settings.bEnabled) || Qualification.bEnableGroundTruthAmbientOcclusion
			|| DebugMode != EGroundTruthAmbientOcclusionDebugMode::Disabled;
		if (!bRequested) return std::nullopt;
		return FAmbientOcclusionPassSettings{.Quality = Settings.Quality, .DebugMode = DebugMode};
	}

	auto PrepareAmbientOcclusion_RenderThread(FRHICommandListImmediate& Commands,
		FGroundTruthAmbientOcclusionRenderer& Renderer, FViewResourcePreparation& Demand,
		const FRendererQualificationPolicy& Qualification, const std::optional<FAmbientOcclusionPassSettings>& Request)
		-> std::optional<FAmbientOcclusionPassSettings>
	{
		if (!Request) return std::nullopt;
		FViewResourcePreparation::FBatch Batch(Demand);
		if (Qualification.ApplyPreparationPending(EScenePreparationPending::AmbientOcclusion)
			|| !Renderer.EnsureResources_RenderThread(Commands, Batch, Request->Quality))
			return std::nullopt;
		return Request;
	}

} // namespace Durin
