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
		std::shared_ptr<FVisualizeBufferInputs> Inputs;
		uint32 DumpCount = 0;
		bool bUnavailable = false;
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

	inline auto GetVisualizationOutputFormat(const FSceneView& View, const FBufferVisualizationTarget& Target)
	{
		const auto& Capture = View.Settings.BufferCapture;
		return Target.bCapture && Capture && Capture->GetState() == EBufferCaptureState::Requested &&
			Capture->Request.Output != EBufferCaptureOutput::PNG ? EPixelFormat::RGBA32_FLOAT : EPixelFormat::RGBA16_FLOAT;
	}

	inline bool IsVisualizeGBufferEnabled(const FSceneView& View)
	{
		return View.GetBufferDisplayCount() != 0;
	}

	inline bool IsVisualizeGBufferOverviewEnabled(const FSceneView& View)
	{
		return IsVisualizeGBufferEnabled(View) && View.Settings.CurrentBufferVisualizationMode.IsNone();
	}

	// The frozen canonical name identifies one material, location and display policy.
	inline auto GetActiveBufferVisualizationMaterial(const FSceneView& View, size_t Slot) -> const FMaterialRenderProxy*
	{
		const auto& Target = View.GetBufferVisualizationTargets()[Slot];
		return Target.SourceSlot == Slot ? Target.Material : nullptr;
	}

	void BeginVisualizeBuffer(FVisualizeBufferContext& Context, const FSceneView& View,
		const FPreparedPostProcess& Draw, FFullscreenGeometryResources& Geometry, FRDGTextureRef Output);
	void AddVisualizeBufferResult(FRDGBuilder& Graph, FRHICommandListImmediate& Commands,
		const FSceneView& View, FVisualizeBufferContext& Context, size_t Slot, FScreenPassTexture Buffer, bool bUnavailable = false);

	void AddVisualizeBufferPass(FRDGBuilder& Graph, FRHICommandListImmediate& Commands,
		FSceneViewRect OutputRect, const FVisualizeBufferContext& Context);

	auto AddVisualizeGBufferPass(const FPostProcessFeatureInputs& Inputs, FPreparedPostProcess& Draw,
		FVisualizeBufferContext& Context, FRDGTextureRef Production, FRDGTextureSRVRef& Bloom) -> FRDGTextureRef;

	void AddVisualizeBufferMaterialPass(FRDGBuilder& Graph, FRHICommandListImmediate& Commands,
		const FPostProcessFeatureInputs& Inputs, FPostProcessMaterialInputs MaterialInputs,
		FVisualizeBufferContext& Context);
}
