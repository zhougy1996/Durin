#pragma once

#include "CoreMinimal.h"
#include "PipelineStateCache.h"
#include "RDG/RDGShaderPass.h"
#include "Shader/GlobalShader.h"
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
	inline void DrawScreenPass(FRHICommandListImmediate& Commands, const FFullscreenGeometryResources& Geometry,
		const FSceneViewRect& OutputRect, const FGraphicsPipelineStateInitializer& Pipeline,
		auto&& SetParameters, FName PipelineName = {})
	{
		SetGraphicsPipelineState(Commands, Pipeline, PipelineName);
		SetViewportAndScissor(Commands, OutputRect);
		Commands.BindVertexBuffer(0, Geometry.GetVertexBuffer_RenderThread(), 0);
		Commands.BindIndexBuffer(Geometry.GetIndexBuffer_RenderThread(), 0);
		SetParameters();
		Commands.DrawIndexed(3, 0, 0);
	}

	// BeforeDraw runs inside the RDG raster pass. Returning false skips parameter
	// binding and drawing. RDG still applies the attachment load and clear actions.
	template<typename PixelShaderType, typename BeforeDrawFunction = std::nullptr_t>
		requires CRDGParameters<typename PixelShaderType::FParameters>
	auto AddFullscreenPass(FRDGBuilder& Graph, std::string_view Name,
		TRDGParametersRef<typename PixelShaderType::FParameters>&& Parameters,
		const FFullscreenGeometryResources& Geometry,
		const TPreparedFullscreenPass<PixelShaderType>& Draw,
		const FSceneViewRect& OutputRect, BeforeDrawFunction BeforeDraw = nullptr,
		std::initializer_list<std::string_view> PreserveBindings = {}, const FRDGRasterPassOptions& RasterOptions = {})
		-> FRDGPassHandle
	{
		return Durin::AddFullscreenPass(Graph, Name, std::move(Parameters),
			{Draw.VertexShader.GetShader(), Draw.FragmentShader.GetShader()},
			[&Geometry, Draw, OutputRect, BeforeDraw = std::move(BeforeDraw)](
				FRHICommandListImmediate& Commands, const typename PixelShaderType::FParameters& P,
				const FRDGParameterResolver& Resolver) mutable {
				if constexpr (!std::same_as<BeforeDrawFunction, std::nullptr_t>)
					if (!BeforeDraw(P, Resolver)) return;
				DrawScreenPass(Commands, Geometry, OutputRect, Draw.Pipeline,
					[&] { SetShaderParameters(Commands, Draw.FragmentShader, P, Resolver); });
			}, PreserveBindings, RasterOptions);
	}
}
