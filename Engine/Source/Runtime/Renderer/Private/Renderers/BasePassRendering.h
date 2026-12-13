#pragma once

#include "CoreMinimal.h"
#include "RDG/RDGParameters.h"
#include "Renderers/ForwardLighting.h"

namespace Durin
{
	struct FViewInfo;
	struct FRendererResources;
	class FRHICommandListImmediate;

	void SetupSharedBasePassParameters(FRDGBuilder& Graph, FRHICommandListImmediate& Commands, FViewInfo& View,
		FRendererResources& Resources, FRDGTextureRef DirectionalShadow, bool bDeferredSceneColor);

	struct FBasePassUniformParameters
	{
		FViewLightingUniform Lighting{};
		FRDGBufferSRVRef LocalLights = nullptr;
		FRDGTextureSRVRef EnvironmentIrradiance = nullptr;
		FRDGTextureSRVRef EnvironmentPrefiltered = nullptr;
		FRDGTextureSRVRef EnvironmentBrdfLut = nullptr;
		FRHISampler* EnvironmentSampler = nullptr;
		FRDGTextureSRVRef DirectionalShadowTexture = nullptr;
		FRHISampler* DirectionalShadowSampler = nullptr;

		static auto GetRDGParametersMetadata() -> const FRDGParametersMetadata*;
	};

	template<typename P, typename T>
	auto MakeBasePassUniformMetadata(const char* Name, uint32 Offset)
	{
		static_assert(std::is_same_v<T, TRDGUniformBufferRef<FBasePassUniformParameters>>);
		return MakeRDGUniformBufferMetadata<FBasePassUniformParameters>(Name, Offset);
	}
}
