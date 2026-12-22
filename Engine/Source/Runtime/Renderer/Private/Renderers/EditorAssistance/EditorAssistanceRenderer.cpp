#include "Renderers/EditorAssistance/EditorAssistanceRenderer.h"
#include "Renderers/SceneViewPreparation.h"

#include "Renderers/EditorAssistance/EditorGridRenderer.h"
#include "Renderers/EditorAssistance/GizmoRenderer.h"
#include "Renderers/SimpleElement/SimpleElementRenderer.h"
#include "Misc/AssertionMacros.h"
#include "RHICommandList.h"
#include "RenderingThread.h"

namespace Durin
{
	using namespace RendererEditorAssistance;

	FEditorAssistanceRenderer::FEditorAssistanceRenderer(
		FFullscreenGeometryResources& InFullscreenGeometry)
		: EditorGridRenderer(std::make_unique<FEditorGridRenderer>(
			InFullscreenGeometry))
		, GizmoRenderer(std::make_unique<FGizmoRenderer>())
		, SimpleElementRenderer(
			std::make_unique<FSimpleElementRenderer>())
	{
	}

	FEditorAssistanceRenderer::~FEditorAssistanceRenderer() = default;

	auto FEditorAssistanceRenderer::AnalyzeRequest(
		const FSceneView& View,
		EPixelFormat OutputFormat,
		std::span<const FSimpleElement> AdditionalElements) -> FRequest
	{
		FRequest Request;
		Request.OutputFormat = OutputFormat;
		if (View.Settings.bVisualizeBuffer) return Request;
		Request.bEditorGrid = View.EditorGrid.bVisible;
		Request.bSimpleElements = !View.SimpleElements.GetElements().empty()
			|| !AdditionalElements.empty();
		Request.bSolidGizmos = !View.OverlayPrimitives.empty();
		return Request;
	}

	auto FEditorAssistanceRenderer::GetDrawOrder()
		-> std::span<const EDrawOperation>
	{
		static constexpr std::array DrawOrder{
			EDrawOperation::EditorGrid,
			EDrawOperation::XRayGizmos,
			EDrawOperation::ForegroundSimpleElements,
			EDrawOperation::VisibleGizmos,
			EDrawOperation::WorldSimpleElements,
		};
		return DrawOrder;
	}

	auto FEditorAssistanceRenderer::Prepare_RenderThread(
		FRHICommandListImmediate& CommandList,
		const FSceneView& View,
		const FRequest& Request,
		std::span<const FSimpleElement> AdditionalElements) -> FPrepared
	{
		check(IsInRenderingThread());
		FPrepared Prepared;
		if (Request.bEditorGrid)
		{
			EditorGridRenderer->Prepare_RenderThread(
				CommandList, View, Request.OutputFormat, Prepared);
		}
		if (Request.bSolidGizmos)
		{
			GizmoRenderer->Prepare_RenderThread(
				CommandList, Request, Prepared);
		}
		if (Request.bSimpleElements)
		{
			Prepared.SimpleElements = SimpleElementRenderer->Prepare_RenderThread(
				CommandList, View, AdditionalElements,
				Request.OutputFormat);
		}
		return Prepared;
	}

	auto FEditorAssistanceRenderer::Draw_RenderThread(
		FRHICommandListImmediate& CommandList,
		const FSceneView& View,
		const FPrepared& Prepared) -> void
	{
		check(IsInRenderingThread());
		RendererPrivate::SetViewportAndScissor(CommandList, View.ViewRect);

		for (const EDrawOperation Operation : GetDrawOrder())
		{
			switch (Operation)
			{
			case EDrawOperation::EditorGrid:
				EditorGridRenderer->Draw_RenderThread(CommandList, Prepared);
				break;
			case EDrawOperation::XRayGizmos:
				GizmoRenderer->Draw_RenderThread(
					CommandList, View, Prepared, EDepthMode::XRay);
				break;
			case EDrawOperation::ForegroundSimpleElements:
				SimpleElementRenderer->Draw_RenderThread(CommandList,
					Prepared.SimpleElements,
					ESceneDepthPriorityGroup::Foreground);
				break;
			case EDrawOperation::VisibleGizmos:
				GizmoRenderer->Draw_RenderThread(
					CommandList, View, Prepared, EDepthMode::Visible);
				break;
			case EDrawOperation::WorldSimpleElements:
				SimpleElementRenderer->Draw_RenderThread(CommandList,
					Prepared.SimpleElements,
					ESceneDepthPriorityGroup::World);
				break;
			}
		}
	}

	auto FEditorAssistanceRenderer::ReleaseResources_RenderThread() -> void
	{
		check(IsInRenderingThread());
		GizmoRenderer->ReleaseResources_RenderThread();
		SimpleElementRenderer->ReleaseResources_RenderThread();
	}
} // namespace Durin
