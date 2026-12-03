#include "Renderers/EditorAssistance/EditorGridRenderer.h"

#include "RenderPipelineCreation.h"
#include "Resources/RenderTargetLayouts.h"
#include "Resources/FullscreenGeometryResources.h"
#include "CoreGlobals.h"
#include "Misc/AssertionMacros.h"
#include "RHI.h"
#include "RHICommandList.h"
#include "RenderingThread.h"
#include "Shader/GlobalShader.h"
#include "Shader/ShaderCompilerCore.h"

namespace Durin
{
	using namespace RendererEditorAssistance;

	class FEditorGridVertexShader : public FGlobalShader
	{
	public:
		DURIN_DECLARE_GLOBAL_SHADER(
			FEditorGridVertexShader,
			FGlobalShader,
			"/Engine/EditorGrid",
			EShaderFrequency::Vertex,
			"VertexMain");
	};

	class FEditorGridFragmentShader : public FGlobalShader
	{
	public:
		DURIN_BEGIN_SHADER_PARAMETERS(FEditorGridFragmentShader)
			DURIN_SHADER_PARAMETER_UNIFORM_BUFFER_DYNAMIC(Grid);
		DURIN_END_SHADER_PARAMETERS();

		DURIN_DECLARE_GLOBAL_SHADER(
			FEditorGridFragmentShader,
			FGlobalShader,
			"/Engine/EditorGrid",
			EShaderFrequency::Fragment,
			"FragmentMain");
	};

	DURIN_IMPLEMENT_GLOBAL_SHADER(FEditorGridVertexShader);
	DURIN_IMPLEMENT_GLOBAL_SHADER(FEditorGridFragmentShader);
	namespace
	{
		const FGlobalShaderSetRegistration GEditorGridShaderSet(
			"Renderer", "EditorAssistance.EditorGrid",
			EShaderRequestEligibility::EditorOnly,
			{&FEditorGridVertexShader::StaticType(),
			 &FEditorGridFragmentShader::StaticType()});

	} // namespace

	FEditorGridRenderer::FEditorGridRenderer(
		FFullscreenGeometryResources& InFullscreenGeometry)
		: FullscreenGeometry(InFullscreenGeometry)
	{
	}

	FEditorGridRenderer::~FEditorGridRenderer() = default;

	auto FEditorGridRenderer::Prepare_RenderThread(
		FRHICommandListImmediate& CommandList,
		const FSceneView& View,
		EPixelFormat OutputFormat,
		FPrepared& Prepared) -> void
	{
		check(IsInRenderingThread());
		EditorGridRendering::FEditorGridUniform Uniform;
		if (!EditorGridRendering::BuildUniform(View, Uniform)
			|| !FullscreenGeometry.EnsureResources_RenderThread(CommandList))
		{
			return;
		}

		TShaderMapRef<FEditorGridVertexShader> VertexShader(GetGlobalShaderMap());
		TShaderMapRef<FEditorGridFragmentShader> FragmentShader(GetGlobalShaderMap());

		if (!VertexShader.GetRHIShader(false) || !FragmentShader.GetRHIShader(false)) return;

		FGraphicsPipelineStateInitializer Initializer;
		Initializer.RenderTargetLayout =
			RenderTargetLayouts::MakeEditorAssistanceOutput(OutputFormat);
		Initializer.BoundShaders.VertexShader =
			VertexShader.GetRHIShader();
		Initializer.BoundShaders.FragmentShader =
			FragmentShader.GetRHIShader();
		Initializer.VertexDeclaration =
			FullscreenGeometry.GetVertexDeclaration_RenderThread();
		Initializer.BlendState = RHICreateBlendState({FRHIColorBlendState::StraightAlpha()});
		Initializer.RasterizerState = RHICreateRasterizerState({.CullMode = ERHICullMode::None});
		Initializer.DepthStencilState = RHICreateDepthStencilState({
			.bEnableTest = true,
			.CompareOp = GetVisibleDepthCompareOp(View.DepthConvention)});
		Initializer.PipelineLayout =
			FragmentShader.GetPipelineLayout();

		if (FRenderPipelinePreparationBatch::ShouldPrecachePipelines())
		{
			auto Request = PipelineStateCache::PrecacheGraphicsPipelineState(Initializer, "EditorGridPipeline");
			if (!Request) return;
			FRenderPipelinePreparationBatch::Add(Request);
			if (Request->GetState() == ERHIPipelineState::Failed || Request->GetState() == ERHIPipelineState::Canceled) return;
		}
		Prepared.Grid = FPreparedGrid{
			.Uniform = Uniform,
			.PipelineVertexDeclaration = Initializer.VertexDeclaration,
			.PipelineInitializer = Initializer,
			.FragmentShader = FragmentShader,
		};
	}

	auto FEditorGridRenderer::Draw_RenderThread(
		FRHICommandListImmediate& CommandList,
		const FPrepared& Prepared) -> void
	{
		check(IsInRenderingThread());
		const auto& Grid = Prepared.Grid;
		if (!Grid
			|| FullscreenGeometry.GetVertexBuffer_RenderThread() == nullptr
			|| FullscreenGeometry.GetIndexBuffer_RenderThread() == nullptr)
		{
			return;
		}
		SetGraphicsPipelineState(CommandList, Grid->PipelineInitializer);
		CommandList.BindVertexBuffer(
			0, FullscreenGeometry.GetVertexBuffer_RenderThread(), 0);
		CommandList.BindIndexBuffer(
			FullscreenGeometry.GetIndexBuffer_RenderThread(), 0);
		FEditorGridFragmentShader::FParameters Parameters;
		Parameters.Grid = CommandList.CreateUniformBufferRange(
			&Grid->Uniform,
			sizeof(Grid->Uniform));
		SetShaderParameters(CommandList,
			Grid->FragmentShader,
			Parameters);
		CommandList.DrawIndexed(3, 0, 0);
	}

} // namespace Durin
