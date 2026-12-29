#pragma once

#include "CoreMinimal.h"
#include "SceneViewExtension.h"
#include "Renderers/SceneTextures.h"

#include "Renderers/SceneColorRendering.h"
#include "RDG/RDGParameterStruct.h"

namespace Durin
{
	struct FGBufferGraphOutput;
	struct FPreparedPostProcess;

	struct FPostProcessFeatureInputs final
	{
		const FSceneView& View;
		const FSceneColorGraphOutput& SceneColor;
		const FGBufferGraphOutput& GBuffer;
		FRDGTextureRef AmbientOcclusion = nullptr;
		FRDGTextureRef Output = nullptr;
		std::span<const FSceneViewExtensionRef> Extensions;
		uint32 ViewIndex = 0;
		FPreparedPostProcess&& Draw;
	};

	inline constexpr std::string_view PostProcessPassName = "Scene.PostProcess";
	auto AddPostProcessPasses(FRDGBuilder& Graph, FRHICommandListImmediate& Commands, const FPostProcessFeatureInputs& Inputs)
		-> void;
} // namespace Durin
