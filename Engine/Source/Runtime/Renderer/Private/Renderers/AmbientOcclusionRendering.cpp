#include "Renderers/AmbientOcclusionRendering.h"
#include "Renderers/DeferredDirectionalLightingRenderer.h"

namespace Durin
{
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
		if (!Result.IsComplete() || !Filtered) return {White, White, White, White};
		auto* FilteredTexture = Resolver.GetTexture(Filtered);
		return {
			.Raw = Result.bRawDiagnosticUsesScratch ? Resolver.GetTexture(RawDiagnostic) : FilteredTexture,
			.Filtered = FilteredTexture,
			.Resolved = Resolved ? Resolver.GetTexture(Resolved) : FilteredTexture,
			.Selector = Selector ? Resolver.GetTexture(Selector) : White,
			.bEnabled = true,
			.bHalfResolution = Resolved.has_value()
		};
	}
} // namespace Durin
