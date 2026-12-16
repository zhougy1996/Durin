#pragma once

#include "CoreMinimal.h"
#include "RDG/RDGShaderParameters.h"
#include "PipelineStateCache.h"
#include "RDG/RDG.h"
#include "Shader/GlobalShader.h"
#include "Shader/Shader.h"
#include "RHI.h"
#include "Renderers/SceneViewPreparation.h"
#include "Renderers/ScreenPassTypes.h"
#include "Resources/FullscreenGeometryResources.h"
#include "RHICommandList.h"
#include "SceneView.h"

namespace Durin
{
	class FPostProcessVertexShader : public FGlobalShader
	{
	public:
		DURIN_DECLARE_GLOBAL_SHADER(
			FPostProcessVertexShader,
			FGlobalShader,
			"/Engine/PostProcess",
			EShaderFrequency::Vertex,
			"VertexMain");
	};
}

namespace Durin::RendererPrivate
{
	inline auto CreateScreenPassPipeline(
		FRHIShader* VertexShader,
		FRHIShader* FragmentShader,
		const FVertexDeclarationRHIRef& VertexDeclaration,
		const FPipelineLayoutDesc& PipelineLayout,
		const FRHIRenderTargetLayout& RenderTargetLayout)
		-> FGraphicsPipelineStateInitializer
	{
		FGraphicsPipelineStateInitializer Initializer;
		Initializer.RenderTargetLayout = RenderTargetLayout;
		Initializer.BoundShaders.VertexShader = VertexShader;
		Initializer.BoundShaders.FragmentShader = FragmentShader;
		Initializer.VertexDeclaration = VertexDeclaration;
		Initializer.RasterizerState = RHICreateRasterizerState({.CullMode = ERHICullMode::None});
		Initializer.PipelineLayout = PipelineLayout;
		return Initializer;
	}

	// Record inside the caller's raster pass.
	inline void DrawScreenPass(FRHICommandList& Commands, FRHIBuffer* Vertices, FRHIBuffer* Indices,
		const FSceneViewRect& OutputRect, const FGraphicsPipelineStateInitializer& Pipeline,
		auto&& SetParameters, FName PipelineName = {})
	{
		SetGraphicsPipelineState(Commands, Pipeline, PipelineName);
		SetViewportAndScissor(Commands, OutputRect);
		Commands.BindVertexBuffer(0, Vertices, 0);
		Commands.BindIndexBuffer(Indices, 0);
		SetParameters();
		Commands.DrawIndexed(3, 0, 0);
	}

	inline void DrawScreenPass(FRHICommandListImmediate& Commands, const FFullscreenGeometryResources& Geometry,
		const FSceneViewRect& OutputRect, const FGraphicsPipelineStateInitializer& Pipeline,
		auto&& SetParameters, FName PipelineName = {})
	{
		DrawScreenPass(Commands, Geometry.GetVertexBuffer_RenderThread(), Geometry.GetIndexBuffer_RenderThread(),
			OutputRect, Pipeline, SetParameters, PipelineName);
	}

	template<typename PixelShaderType, typename VertexShaderType>
		requires CRDGParameters<typename PixelShaderType::FParameters>
	auto AddFullscreenPass(FRDGBuilder& Graph, std::string_view Name,
		TRDGParametersRef<typename PixelShaderType::FParameters>& Parameters,
		const FFullscreenGeometryResources& Geometry,
		const TPreparedFullscreenPass<PixelShaderType, VertexShaderType>& Draw,
		const FSceneViewRect& OutputRect, FRDGRasterPassOptions Options = {})
		-> FRDGPassHandle
	{
		ClearUnusedGraphResources(Parameters, {Draw.VertexShader.GetShader(), Draw.FragmentShader.GetShader()});
		Options.Workload = 1;
		return Graph.AddRasterPass(Name, Parameters,
			[Vertices = Geometry.GetVertexBuffer_RenderThread(), Indices = Geometry.GetIndexBuffer_RenderThread(),
			 Draw, OutputRect](FRHICommandList& Commands, const typename PixelShaderType::FParameters& P) {
				DrawScreenPass(Commands, Vertices, Indices, OutputRect, Draw.Pipeline,
					[&] { SetShaderParameters(Commands, Draw.FragmentShader, P); });
			}, Options);
	}
}
