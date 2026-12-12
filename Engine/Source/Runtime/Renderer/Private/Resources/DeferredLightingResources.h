#pragma once

#include "CoreMinimal.h"
#include "RHIResources.h"

namespace Durin
{
	class FRHICommandListImmediate;

	struct FDeferredLightingResources
	{
		FSamplerRHIRef FallbackEnvironmentSampler;
		FSamplerRHIRef FallbackShadowSampler;
		FBlendStateRHIRef AdditiveBlend;

		FVertexDeclarationRHIRef VolumeDeclaration;
		FBufferRHIRef VolumeVertices, VolumeIndices;
		FRasterizerStateRHIRef ExitRasterizer, EntryRasterizer;
		FDepthStencilStateRHIRef NearOrEqual[2];
		static constexpr uint32 Sides = 16, Rings = 8, NumIndices = Sides * Rings * 6;

		auto EnsureCommonResources() -> bool;
		auto EnsureVolumeMesh(FRHICommandListImmediate& Commands) -> bool;
	};
} // namespace Durin
