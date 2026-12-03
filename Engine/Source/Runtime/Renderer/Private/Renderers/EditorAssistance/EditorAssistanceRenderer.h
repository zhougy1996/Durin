#pragma once

#include "CoreMinimal.h"
#include "PipelineStateCache.h"

#include "EditorGridRendering.h"
#include "Misc/CoreTypes.h"
#include "RHIResources.h"
#include "RendererAPI.h"
#include "Renderers/SimpleElement/SimpleElementRenderer.h"
#include "SceneView.h"
#include "Shader/GlobalShader.h"

namespace Durin
{
	class FEditorGridFragmentShader;
	class FGizmoVertexShader;

	class FEditorGridRenderer;
	class FGizmoRenderer;
	class FSimpleElementRenderer;
	class FFullscreenGeometryResources;
	class FRHICommandListImmediate;
}

namespace Durin::RendererEditorAssistance
{
	enum class EDepthMode : uint8
	{
		XRay,
		Visible,
	};

	struct FRequest
	{
		EPixelFormat OutputFormat = EPixelFormat::SRGBA8_UNORM;
		ESceneDepthConvention DepthConvention =
			ESceneDepthConvention::ForwardZ;
		bool bEditorGrid = false;
		bool bSolidGizmos = false;
		bool bSimpleElements = false;

		auto IsEmpty() const -> bool
		{
			return !bEditorGrid && !bSolidGizmos
				&& !bSimpleElements;
		}
	};

	inline auto GetVisibleDepthCompareOp(
		ESceneDepthConvention DepthConvention) -> ERHIDepthCompareOp
	{
		return DepthConvention == ESceneDepthConvention::ReversedZ
			? ERHIDepthCompareOp::GreaterOrEqual
			: ERHIDepthCompareOp::Less;
	}

	enum class EDrawOperation : uint8
	{
		EditorGrid,
		XRayGizmos,
		ForegroundSimpleElements,
		VisibleGizmos,
		WorldSimpleElements,
	};

	struct FPreparedGrid
	{
		EditorGridRendering::FEditorGridUniform Uniform;
		FVertexDeclarationRHIRef PipelineVertexDeclaration;
		FGraphicsPipelineStateInitializer PipelineInitializer;
		TShaderMapRef<FEditorGridFragmentShader> FragmentShader;
	};

	struct FPreparedGizmoPipeline
	{
		FVertexDeclarationRHIRef PipelineVertexDeclaration;
		FGraphicsPipelineStateInitializer PipelineInitializer;
		TShaderMapRef<FGizmoVertexShader> VertexShader;
	};

	struct FPrepared
	{
		std::optional<FPreparedGrid> Grid;
		std::array<std::optional<FPreparedGizmoPipeline>, 2> GizmoPipelines;
		FPreparedSimpleElementRendering SimpleElements;

		auto HasDrawableOperation() const -> bool
		{
			return Grid || !SimpleElements.IsEmpty()
				|| std::ranges::any_of(GizmoPipelines, [](const auto& Pipeline) { return Pipeline.has_value(); });
		}
	};
} // namespace Durin::RendererEditorAssistance

namespace Durin
{
	// Owns editor-assistance request preparation, sub-renderer composition, and
	// draw ordering while concrete renderers own their independent GPU resources.
	class FEditorAssistanceRenderer final
	{
	public:
		using FRequest = RendererEditorAssistance::FRequest;
		using FPrepared = RendererEditorAssistance::FPrepared;
		using EDrawOperation = RendererEditorAssistance::EDrawOperation;

		FEditorAssistanceRenderer(
			FFullscreenGeometryResources& InFullscreenGeometry);
		~FEditorAssistanceRenderer();

		FEditorAssistanceRenderer(const FEditorAssistanceRenderer&) = delete;
		auto operator=(const FEditorAssistanceRenderer&)
			-> FEditorAssistanceRenderer& = delete;

		RENDERER_API static auto AnalyzeRequest(
			const FSceneView& View,
			EPixelFormat OutputFormat = EPixelFormat::SRGBA8_UNORM,
			std::span<const FSimpleElement> AdditionalElements = {}) -> FRequest;
		RENDERER_API static auto GetDrawOrder()
			-> std::span<const EDrawOperation>;

		auto Prepare_RenderThread(
			FRHICommandListImmediate& CommandList,
			const FSceneView& View,
			const FRequest& Request,
			std::span<const FSimpleElement> AdditionalElements = {}) -> FPrepared;
		auto Draw_RenderThread(
			FRHICommandListImmediate& CommandList,
			const FSceneView& View,
			const FPrepared& Prepared) -> void;
		auto ReleaseResources_RenderThread() -> void;

	private:
		std::unique_ptr<FEditorGridRenderer> EditorGridRenderer;
		std::unique_ptr<FGizmoRenderer> GizmoRenderer;
		std::unique_ptr<FSimpleElementRenderer> SimpleElementRenderer;
	};
} // namespace Durin
