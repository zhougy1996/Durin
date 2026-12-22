#pragma once

#include "CoreMinimal.h"
#include "BufferVisualizationCapture.h"
#include "Renderers/PostProcessMaterial.h"

namespace Durin
{
	struct FPostProcessFeatureInputs;
	struct FPreparedPostProcess;
	struct FVisualizeBufferInputs;

	struct FVisualizeBufferContext
	{
		FScreenPassTexture Buffer;
		std::vector<FScreenPassTexture> OverviewBuffers;
		FVisualizeBufferInputs* Inputs = nullptr;
		size_t DumpCount = 0;
		bool bUnavailable = false;
		bool bApplyAutoExposure = false;
	};

	inline bool IsVisualizeGBufferDumpToFileEnabled(const FSceneView& View)
	{
		const auto& Capture = View.Settings.BufferCapture;
		return Capture && Capture->GetState() == EBufferCaptureState::Requested
			&& Capture->Request.Output != EBufferCaptureOutput::Pipe;
	}

	inline bool IsVisualizeGBufferDumpToPipeEnabled(const FSceneView& View)
	{
		const auto& Capture = View.Settings.BufferCapture;
		return Capture && Capture->GetState() == EBufferCaptureState::Requested
			&& Capture->Request.Output == EBufferCaptureOutput::Pipe;
	}

	void FinalizeBufferCapture(const FSceneView& View, uint32 ViewIndex, const FVisualizeBufferContext& Context);

	void BeginVisualizeBuffer(FRDGBuilder& Graph, FVisualizeBufferContext& Context, const FPostProcessFeatureInputs& Inputs);
	void AddVisualizeBufferPass(FRDGBuilder& Graph, FRHICommandListImmediate& Commands,
		FSceneViewRect OutputRect, const FVisualizeBufferContext& Context);

	auto AddVisualizeGBufferPass(const FPostProcessFeatureInputs& Inputs, FPreparedPostProcess& Draw,
		FVisualizeBufferContext& Context, FRDGTextureRef Production, FRDGTextureSRVRef& Bloom) -> FRDGTextureRef;

	void AddVisualizeBufferMaterialPass(FRDGBuilder& Graph, FRHICommandListImmediate& Commands,
		const FPostProcessFeatureInputs& Inputs, FPostProcessMaterialInputs MaterialInputs,
		FVisualizeBufferContext& Context);
}
