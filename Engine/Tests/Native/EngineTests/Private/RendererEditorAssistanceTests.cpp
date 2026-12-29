#include <gtest/gtest.h>

#include "Rendering/PrimitiveDrawInterface.h"
#include "Renderers/EditorAssistance/EditorAssistanceRenderer.h"

namespace Durin
{
	using RendererEditorAssistance::EDrawOperation;
	using RendererEditorAssistance::FRequest;

	TEST(FRendererEditorAssistanceTests,
		GridAndGizmoRequestCarriesViewDepthAndTargetFormat)
	{
		FSceneView View;
		EXPECT_TRUE(FEditorAssistanceRenderer::AnalyzeRequest(View).IsEmpty());
		View.EditorGrid.bVisible = true;
		View.OverlayPrimitives.push_back({EViewOverlayShape::Arrow});
		const FRequest Request = FEditorAssistanceRenderer::AnalyzeRequest(
			View, EPixelFormat::SBGRA8_UNORM);
		EXPECT_TRUE(Request.bEditorGrid);
		EXPECT_TRUE(Request.bSolidGizmos);
		EXPECT_FALSE(Request.bSimpleElements);
		EXPECT_EQ(Request.OutputFormat, EPixelFormat::SBGRA8_UNORM);
	}

	TEST(FRendererEditorAssistanceTests,
		SimpleElementsAloneRequestOnlySimpleElementPreparation)
	{
		FSceneView View;
		FViewPrimitiveDrawInterface PDI(View);
		PDI.DrawPoint({0.0, 0.0, 1.0}, FVector4f(1.0f), 4.0f,
			ESceneDepthPriorityGroup::Foreground);
		PDI.DrawPoint({0.0, 0.0, 1.0}, FVector4f(1.0f), 4.0f,
			ESceneDepthPriorityGroup::World);
		PDI.Seal();
		const FRequest Request = FEditorAssistanceRenderer::AnalyzeRequest(
			View);
		EXPECT_TRUE(Request.bSimpleElements);
		EXPECT_FALSE(Request.bEditorGrid);
		EXPECT_FALSE(Request.bSolidGizmos);
	}

	TEST(FRendererEditorAssistanceTests,
		DrawOrderKeepsGridFirstAndWorldSimpleElementsLast)
	{
		const std::span<const EDrawOperation> Order =
			FEditorAssistanceRenderer::GetDrawOrder();
		const std::array Expected{
			EDrawOperation::EditorGrid,
			EDrawOperation::XRayGizmos,
			EDrawOperation::ForegroundSimpleElements,
			EDrawOperation::VisibleGizmos,
			EDrawOperation::WorldSimpleElements,
		};
		EXPECT_TRUE(std::ranges::equal(Order, Expected));
	}
} // namespace Durin
