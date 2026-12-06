#pragma once

#include "CoreMinimal.h"
#include "Renderers/SceneTextures.h"

#include "Renderers/SceneRenderResults.h"

#include "Renderers/SceneColorRendering.h"
#include "RDG/RDGParameterStruct.h"

namespace Durin
{
	class FGBufferDebugRenderer;
	struct FGBufferGraphOutput;
	enum class EGBufferDebugMode : uint8;
	class FPostProcessRenderer;
	struct FPreparedPostProcess;
	struct FSceneRenderTelemetry;

	template<typename P, typename T>
	constexpr auto MakePostProcessSRVMetadata(const char* Name, uint32 Offset)
	{
		return MakeRDGTextureSRVMetadata<P, T, ERDGPassType::Graphics>(Name, Offset);
	}

	BEGIN_RDG_PARAMETERS(FPostProcessPassResources, RENDERER_API)
		RDG_PARAMETER_FIELD(Output, (FRDGColorAttachmentBinding), MakeRDGColorAttachmentBindingMetadata)
		RDG_PARAMETER_FIELD(SceneColor, (FRDGTextureSRVRef), MakePostProcessSRVMetadata)
		RDG_PARAMETER_FIELD(InputColor, (FRDGTextureSRVRef), MakePostProcessSRVMetadata)
		RDG_PARAMETER_FIELD(Bloom, (FRDGTextureSRVRef), MakePostProcessSRVMetadata)
	END_RDG_PARAMETERS();

	BEGIN_RDG_PARAMETERS(FPostProcessPassParameters, RENDERER_API)
		RDG_PARAMETER_FIELD(OutputReady, (TRDGValueRead<FSceneColorPassResult>), MakeRDGValueFieldMetadata)
		RDG_PARAMETER_FIELD(Resources, (FPostProcessPassResources), MakeRDGNestedFieldMetadata)
	END_RDG_PARAMETERS();

	struct FPostProcessFeatureInputs final
	{
		const FSceneView& View;
		EGBufferDebugMode GBufferDebugMode;
		const FSceneColorGraphOutput& SceneColor;
		const FGBufferGraphOutput& GBuffer;
		FRDGTextureRef IsolatedDisplayColor = nullptr;
		FGBufferDebugRenderer& GBufferDebug;
		FPostProcessRenderer& Renderer;
		FSceneRenderTelemetry& Telemetry;
		FRDGTextureRef Output = nullptr;
		FSceneTextureExtent Extent;
		bool bGBufferDebug;
		bool bFailDebugUniform = false;
		TRDGValueHandle<FSceneColorPassResult> OutputReady;
		bool bPresentOutput;
		FPreparedPostProcess&& Draw;
	};

	inline constexpr std::string_view PostProcessPassName = "Scene.PostProcess";
	auto AddPostProcessPasses(FRDGBuilder& Graph, FRHICommandListImmediate& Commands, const FPostProcessFeatureInputs& Inputs)
		-> void;
} // namespace Durin
