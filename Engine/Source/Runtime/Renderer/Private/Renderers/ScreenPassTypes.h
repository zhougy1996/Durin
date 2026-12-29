#pragma once

#include "CoreMinimal.h"
#include "Renderers/ScreenPassTexture.h"
#include "Resources/FullscreenGeometryResources.h"
#include "RHIResources.h"
#include "Resources/RenderTargetLayouts.h"
#include "Shader/GlobalShader.h"

namespace Durin::RendererPrivate
{
	struct FScreenPassViewInfo
	{
		FBufferRHIRef Vertices;
		FBufferRHIRef Indices;
		FVertexDeclarationRHIRef VertexDeclaration;
		FRasterizerStateRHIRef Rasterizer;

		explicit operator bool() const { return Vertices && Indices && VertexDeclaration && Rasterizer; }

		static auto Prepare(FRHICommandListImmediate& Commands, FFullscreenGeometryResources& Geometry) -> FScreenPassViewInfo
		{
			Geometry.EnsureResources_RenderThread(Commands);
			return {Geometry.GetVertexBuffer_RenderThread(), Geometry.GetIndexBuffer_RenderThread(),
				Geometry.GetVertexDeclaration_RenderThread(), Geometry.GetRasterizerState_RenderThread()};
		}
	};

	template<typename VS, typename PS>
	struct FScreenPassPipelineState
	{
		VS VertexShader;
		PS PixelShader;
		FBlendStateRHIRef Blend;
		FDepthStencilStateRHIRef DepthStencil;
		FRasterizerStateRHIRef Rasterizer;

		static auto Native(const FShaderRHIRef& Shader) -> FRHIShader* { return Shader.GetReference(); }
		static auto Native(const auto& Shader) -> FRHIShader* { return Shader.GetRHIShader(); }

		auto GetInitializer(const FScreenPassViewInfo& View) const -> FGraphicsPipelineStateInitializer
		{
			FGraphicsPipelineStateInitializer Pipeline;
			Pipeline.VertexDeclaration = View.VertexDeclaration;
			Pipeline.BoundShaders.VertexShader = Native(VertexShader);
			Pipeline.BoundShaders.FragmentShader = Native(PixelShader);
			Pipeline.RasterizerState = Rasterizer ? Rasterizer : View.Rasterizer;
			if (Blend) Pipeline.BlendState = Blend;
			if (DepthStencil) Pipeline.DepthStencilState = DepthStencil;
			return Pipeline;
		}

		auto GetPrecacheInitializer(const FScreenPassViewInfo& View, EPixelFormat Format,
			ERHIRenderTargetLoadAction Load = ERHIRenderTargetLoadAction::Clear, uint8 Samples = 1) const
			-> FGraphicsPipelineStateInitializer
		{
			auto Pipeline = GetInitializer(View);
			Pipeline.SetRenderTargets(RenderTargetLayouts::MakeScreenPassOutput(Format, Load, Samples));
			return Pipeline;
		}

		auto GetPrecacheInitializer(const FScreenPassViewInfo& View, const FScreenPassRenderTarget& Output) const
			-> FGraphicsPipelineStateInitializer
		{
			const auto& Desc = Output.Texture->Desc;
			return GetPrecacheInitializer(View, Desc.Format, Output.LoadAction, Desc.NumSamples);
		}
	};

	template<typename VS, typename PS>
	using TGlobalScreenPass = FScreenPassPipelineState<TShaderMapRef<VS>, TShaderMapRef<PS>>;

	template<typename VS, typename PS>
	auto TryPrepareScreenPass(const FScreenPassViewInfo& View) -> std::optional<TGlobalScreenPass<VS, PS>>
	{
		if (!View) return {};
		const auto& Map = GetGlobalShaderMap();
		TGlobalScreenPass<VS, PS> State{Map.GetShader<VS>(), Map.GetShader<PS>()};
		if (!State.VertexShader.GetRHIShader(false) || !State.PixelShader.GetRHIShader(false)) return {};
		return State;
	}
}
