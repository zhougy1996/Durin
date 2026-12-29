#include "Renderers/EditorAssistance/EditorGridRenderer.h"

#include "Renderers/ScreenPass.h"
#include "Resources/FullscreenGeometryResources.h"
#include "CoreGlobals.h"
#include "Misc/AssertionMacros.h"
#include "RHI.h"
#include "RHICommandList.h"
#include "RenderingThread.h"
#include "Shader/GlobalShader.h"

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
		BEGIN_SHADER_PARAMETERS(FEditorGridFragmentShader)
			SHADER_PARAMETER_UNIFORM_BUFFER(Grid);
		END_SHADER_PARAMETERS();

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
		FPrepared& Prepared) -> void
	{
		check(IsInRenderingThread());
		EditorGridRendering::FEditorGridUniform Uniform;
		if (!EditorGridRendering::BuildUniform(View, Uniform)) return;

		const auto Screen = RendererPrivate::FScreenPassViewInfo::Prepare(CommandList, FullscreenGeometry);
		auto State = RendererPrivate::TryPrepareScreenPass<FEditorGridVertexShader, FEditorGridFragmentShader>(Screen);
		if (!State) return;
		State->Blend = RHICreateBlendState({FRHIColorBlendState::StraightAlpha()});
		State->DepthStencil = RHICreateDepthStencilState({
			.bEnableTest = true, .CompareOp = ERHIDepthCompareOp::DepthNearOrEqual});
		Prepared.Grid = FPreparedGrid{Uniform, Screen, std::move(*State), View.ViewRect};
	}

	auto FEditorGridRenderer::Record(
		FRHICommandList& CommandList,
		const FPrepared& Prepared) -> void
	{
		const auto& Grid = Prepared.Grid;
		if (!Grid) return;
		RendererPrivate::DrawScreenPass(CommandList, Grid->Screen, Grid->Rect, Grid->State, [&] {
			FEditorGridFragmentShader::FParameters Parameters;
			Parameters.Grid = CommandList.CreateUniformBufferRange(&Grid->Uniform, sizeof(Grid->Uniform));
			SetShaderParameters(CommandList, Grid->State.PixelShader, Parameters);
		});
	}

} // namespace Durin
