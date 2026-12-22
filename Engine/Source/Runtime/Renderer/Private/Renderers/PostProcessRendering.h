#pragma once

#include "CoreMinimal.h"
#include "SceneViewExtension.h"
#include "Renderers/SceneTextures.h"

#include "Renderers/SceneColorRendering.h"
#include "RDG/RDGParameterStruct.h"

namespace Durin
{
	class FFullscreenGeometryResources;
	struct FGBufferGraphOutput;
	struct FPreparedPostProcess;
	struct FVisualizeBufferContext;

	template<typename P, typename T>
	constexpr auto MakePostProcessSRVMetadata(const char* Name, uint32 Offset)
	{
		return MakeRDGTextureSRVMetadata<P, T, ERDGPassType::Graphics>(Name, Offset);
	}

	BEGIN_RDG_PARAMETERS(FPostProcessPassResources, RENDERER_API)
		RDG_PARAMETER_FIELD(RenderTargets, (FRenderTargetBindingSlots), MakeRDGNestedFieldMetadata)
		RDG_PARAMETER_FIELD(SceneColor, (FRDGTextureSRVRef), MakePostProcessSRVMetadata)
		RDG_PARAMETER_FIELD(Bloom, (FRDGTextureSRVRef), MakePostProcessSRVMetadata)
	END_RDG_PARAMETERS();

	struct FPostProcessFeatureInputs final
	{
		const FSceneView& View;
		const FSceneColorGraphOutput& SceneColor;
		const FGBufferGraphOutput& GBuffer;
		FRDGTextureRef AmbientOcclusion = nullptr;
		FFullscreenGeometryResources& FullscreenGeometry;
		FRDGTextureRef Output = nullptr;
		std::span<const FSceneViewExtensionRef> Extensions;
		FVisualizeBufferContext& Visualization;
		FPreparedPostProcess&& Draw;
	};

	inline constexpr std::string_view PostProcessPassName = "Scene.PostProcess";
	auto AddPostProcessPasses(FRDGBuilder& Graph, FRHICommandListImmediate& Commands, const FPostProcessFeatureInputs& Inputs)
		-> void;
} // namespace Durin
