#include "Renderers/AmbientOcclusionRendering.h"
#include "Renderers/DeferredDirectionalLightingRenderer.h"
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

	auto FAmbientOcclusionLightingParameters::GetRDGParametersMetadata() -> const FRDGParametersMetadata*
	{
		using P = FAmbientOcclusionLightingParameters;
		static const std::array Members{
			MakeRDGTextureReadMetadata<P, decltype(P::Filtered)>("Filtered", offsetof(P, Filtered)),
			MakeRDGTextureReadMetadata<P, decltype(P::RawDiagnostic)>("RawDiagnostic", offsetof(P, RawDiagnostic)),
			MakeRDGTextureReadMetadata<P, decltype(P::Resolved)>("Resolved", offsetof(P, Resolved)),
			MakeRDGTextureReadMetadata<P, decltype(P::Selector)>("Selector", offsetof(P, Selector))};
		static const auto Metadata = MakeInlineRDGParametersMetadata<P>("FAmbientOcclusionLightingParameters", Members);
		return &Metadata;
	}

	auto FAmbientOcclusionLightingParameters::Resolve(const FRDGParameterResolver& Resolver,
		const FGroundTruthAmbientOcclusionPassResult& Result, FRHITexture* White) const -> FAmbientOcclusionLightingTextures
	{
		if (!Result.IsComplete() || !Filtered.Texture) return {White, White, White, White};
		auto* FilteredTexture = Resolver.GetTexture(Filtered);
		return {
			.Raw = Result.bRawDiagnosticUsesScratch ? Resolver.GetTexture(RawDiagnostic) : FilteredTexture,
			.Filtered = FilteredTexture,
			.Resolved = Resolved.Texture ? Resolver.GetTexture(Resolved) : FilteredTexture,
			.Selector = Selector.Texture ? Resolver.GetTexture(Selector) : White,
			.bEnabled = true,
			.bHalfResolution = bool(Resolved.Texture)
		};
	}
} // namespace Durin
