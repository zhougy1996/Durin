#pragma once

#include "CoreMinimal.h"
#include "BufferVisualizationCapture.h"
#include "Renderers/PostProcessMaterial.h"

namespace Durin
{
	struct FPostProcessFeatureInputs;
	struct FPreparedPostProcess;
	struct FVisualizeBufferInputs;

	struct FBufferDisplay
	{
		float Exposure = 0.f; // Zero bypasses tone mapping.
		FVector2f Range{0.f, 1.f};
	};

	struct FVisualizeBufferContext
	{
		FScreenPassTexture Buffer;
		std::vector<FScreenPassTexture> OverviewBuffers;
		FVisualizeBufferInputs* Inputs = nullptr;
		size_t DumpCount = 0;
		FBufferDisplay Display;
	};

	void FinalizeBufferCapture(const FSceneView& View, uint32 ViewIndex, const FVisualizeBufferContext& Context);

	void BeginVisualizeBuffer(FRDGBuilder& Graph, FVisualizeBufferContext& Context, const FPostProcessFeatureInputs& Inputs);
	void AddVisualizeBufferPass(FRDGBuilder& Graph, FRHICommandListImmediate& Commands,
		FSceneViewRect OutputRect, const FVisualizeBufferContext& Context);

	auto AddVisualizeGBufferPass(const FPostProcessFeatureInputs& Inputs, FPreparedPostProcess& Draw,
		FVisualizeBufferContext& Context, FRDGTextureRef Production, FRDGTextureSRVRef& Bloom) -> FRDGTextureRef;

	void AddVisualizeBufferMaterialPass(FRDGBuilder& Graph, FRHICommandListImmediate& Commands,
		const FPostProcessFeatureInputs& Inputs, EBufferVisualizationStage Stage, FPostProcessMaterialInputs MaterialInputs,
		FVisualizeBufferContext& Context);
}
