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
	// The active raster pass owns all attachment state, including resolves and depth access.
	inline void DrawScreenPass(FRHICommandList& Commands, const FScreenPassViewInfo& View,
		const FSceneViewRect& OutputRect, const auto& State, auto&& SetParameters)
	{
		auto Pipeline = State.GetInitializer(View);
		Commands.ApplyCachedRenderTargets(Pipeline);
		SetGraphicsPipelineState(Commands, Pipeline);
		SetViewportAndScissor(Commands, OutputRect);
		Commands.BindVertexBuffer(0, View.Vertices, 0);
		Commands.BindIndexBuffer(View.Indices, 0);
		SetParameters();
		Commands.DrawIndexed(3, 0, 0);
	}

	template<typename VS, typename PS, CRDGParameters Parameters, typename Bind = std::nullptr_t>
	auto AddDrawScreenPass(FRDGBuilder& Graph, FRHIEventNameView Name, const FScreenPassViewInfo& View,
		FScreenPassTextureViewport Output,
		const FScreenPassPipelineState<VS, PS>& State, Parameters* P, Bind SetParameters = {}) -> FRDGPassHandle
	{
		require(bool(View));
		require(Output.IsValid());
		if constexpr (std::same_as<Bind, std::nullptr_t>)
			ClearUnusedGraphResources(State.PixelShader, P);
		return Graph.AddPass(Name, P, ERDGPassFlags::Raster,
			[View, Rect = Output.Rect, State, SetParameters = std::move(SetParameters)]
			(FRHICommandList& Commands, const Parameters& Params) mutable {
				DrawScreenPass(Commands, View, Rect, State, [&] {
					if constexpr (std::same_as<Bind, std::nullptr_t>)
						SetShaderParameters(Commands, State.PixelShader, Params);
					else SetParameters(Commands, Params);
				});
			});
	}

	template<typename VS, typename PS>
	auto AddDrawScreenPass(FRDGBuilder& Graph, FRHIEventNameView Name, const FScreenPassViewInfo& View,
		FScreenPassTextureViewport Output,
		const TShaderMapRef<VS>& Vertex, const TShaderMapRef<PS>& Pixel, typename PS::FParameters* P) -> FRDGPassHandle
	{
		return AddDrawScreenPass(Graph, Name, View, Output, FScreenPassPipelineState{Vertex, Pixel}, P);
	}

	template<typename PS>
	auto AddDrawScreenPass(FRDGBuilder& Graph, FRHIEventNameView Name, const FScreenPassViewInfo& View,
		FScreenPassTextureViewport Output,
		const TShaderMapRef<PS>& Pixel, typename PS::FParameters* P) -> FRDGPassHandle
	{
		return AddDrawScreenPass(Graph, Name, View, Output,
			GetGlobalShaderMap().GetShader<FPostProcessVertexShader>(), Pixel, P);
	}
}
