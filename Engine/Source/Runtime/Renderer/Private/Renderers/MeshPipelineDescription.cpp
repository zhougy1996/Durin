#include "Renderers/MeshPipelineDescription.h"
#include "Materials/MaterialCompiledLayout.h"

#include "Renderers/MeshPassProcessor.h"

namespace Durin::RendererPrivate
{
	auto MakeMeshPipelineState(const FMaterialStaticProperties& Material,
		const FMeshPipelineRasterOptions& Options) -> FMeshPipelineState
	{
		FMeshPipelineState Result;
		Result.Rasterizer.PolygonMode = Options.bWireframe ? ERHIPolygonMode::Line : ERHIPolygonMode::Fill;
		Result.Rasterizer.CullMode = Material.bTwoSided || Options.bOrientationChanging ? ERHICullMode::None : ERHICullMode::Back;
		Result.Rasterizer.FrontFace = Options.bReverseCulling ? ERHIFrontFace::CounterClockwise : ERHIFrontFace::Clockwise;
		Result.Depth.bEnableTest = true;
		Result.Depth.CompareOp = ERHIDepthCompareOp::DepthNearOrEqual;
		const bool Translucent = Material.BlendMode == EMaterialBlendMode::Translucent;
		Result.Depth.bEnableWrite = Material.DepthWritePolicy == EMaterialDepthWritePolicy::Enabled
			|| (Material.DepthWritePolicy == EMaterialDepthWritePolicy::Automatic && !Translucent);
		if (Translucent) Result.ColorBlend = FRHIColorBlendState::StraightAlpha();
		return Result;
	}

	auto MakeShadowMeshPipelineState(const FMeshPipelineState& Source) -> FMeshPipelineState
	{
		auto Result = Source;
		Result.Rasterizer.PolygonMode = ERHIPolygonMode::Fill;
		Result.Rasterizer.bEnableDepthBias = true;
		Result.Rasterizer.DepthBiasConstantFactor = 0.0f;
		Result.Rasterizer.DepthBiasSlopeFactor = 0.0f;
		Result.Rasterizer.DepthBiasClamp = 0.0f;
		Result.Depth.bEnableTest = true;
		Result.Depth.bEnableWrite = true;
		Result.Depth.CompareOp = ERHIDepthCompareOp::Less;
		Result.ColorBlend = {};
		return Result;
	}

	auto DescribeMeshPipeline(EMeshPipelinePass Pass, const FMeshPipelineState& State,
		FGraphicsPipelineStateInitializer::EPrimitiveTopology Topology,
		EMaterialBlendMode BlendMode) -> FMeshPipelineDescription
	{
		return FPassProcessorManager::GetMeshPassProcessor(EShadingPath::Deferred, Pass).DescribeMeshDraw(State, Topology, BlendMode);
	}

	auto FMeshPipelineDescription::MakeMinimalInitializer(FRHIShader* Vertex, FRHIShader* Fragment,
		FRHIVertexDeclaration* Declaration, std::shared_ptr<const FPipelineLayoutDesc> Layout) const -> FGraphicsMinimalPipelineStateInitializer
	{
		return {{.VertexShader = Vertex, .FragmentShader = Fragment, .VertexDeclaration = Declaration,
			.PipelineLayout = std::move(Layout), .PrimitiveTopology = Topology}, Rasterizer, Depth, ColorBlends};
	}

	auto FMeshPipelineDescription::MakeInitializer(FRHIShader* Vertex, FRHIShader* Fragment,
		FRHIVertexDeclaration* Declaration, const FPipelineLayoutDesc& Layout) const -> FGraphicsPipelineStateInitializer
	{
		FGraphicsPipelineStateInitializer Result{.BoundShaders = {Vertex, Fragment}, .VertexDeclaration = Declaration,
			.PipelineLayout = Layout, .RasterizerState = RHICreateRasterizerState(Rasterizer),
			.DepthStencilState = RHICreateDepthStencilState(Depth), .BlendState = RHICreateBlendState(ColorBlends),
			.PrimitiveTopology = Topology};
		Result.SetRenderTargets(RenderTargets);
		return Result;
	}
}
