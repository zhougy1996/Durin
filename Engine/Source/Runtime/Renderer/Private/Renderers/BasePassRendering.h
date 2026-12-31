#pragma once

#include "Renderers/RendererUniformBufferSlots.h"
#include "CoreMinimal.h"
#include "RDG/RDGParameters.h"
#include "Renderers/ForwardLighting.h"

namespace Durin
{
	struct FBasePassUniformParameters
	{
		FViewLightingUniform Lighting{};
		FRDGBufferSRVRef LocalLights = nullptr;
		FRDGBufferSRVRef SkyIrradianceSH = nullptr;
		FRDGTextureSRVRef EnvironmentPrefiltered = nullptr;
		FRDGTextureSRVRef EnvironmentBrdfLut = nullptr;
		FRHISampler* EnvironmentSampler = nullptr;
		FRDGTextureSRVRef DirectionalShadowTexture = nullptr;
		FRHISampler* DirectionalShadowSampler = nullptr;

		static constexpr auto StaticSlot = RendererUniformSlots["BasePass"];
		static constexpr auto GetUniformMembers()
		{
			using P = FBasePassUniformParameters;
			return std::array{
				RDG_UNIFORM_CONSTANTS(P, Lighting),
				RDG_MEMBER(P, LocalLights),
				RDG_MEMBER(P, SkyIrradianceSH),
				RDG_MEMBER(P, EnvironmentPrefiltered),
				RDG_MEMBER(P, EnvironmentBrdfLut),
				RDG_MEMBER(P, EnvironmentSampler),
				RDG_MEMBER(P, DirectionalShadowTexture),
				RDG_MEMBER(P, DirectionalShadowSampler)};
		}

		static auto GetStructMetadata() -> const FShaderParametersMetadata*;
	};
}
