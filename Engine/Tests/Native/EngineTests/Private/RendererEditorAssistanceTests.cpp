#include <gtest/gtest.h>

#include "Rendering/PrimitiveDrawInterface.h"
#include "Renderers/EditorAssistance/EditorAssistanceRenderer.h"
#include "Renderers/SimpleElement/EditorIconAtlas.h"

namespace Durin
{
	using RendererEditorAssistance::EDrawOperation;
	using RendererEditorAssistance::FRequest;

	TEST(FRendererEditorAssistanceTests, EmptyViewRequestsNoAssistance)
	{
		const FRequest Request = FEditorAssistanceRenderer::AnalyzeRequest(
			FSceneView{});
		EXPECT_TRUE(Request.IsEmpty());
	}

	TEST(FRendererEditorAssistanceTests, EachPreparedOverlayCanKeepThePassDrawable)
	{
		RendererEditorAssistance::FPrepared Prepared;
		EXPECT_FALSE(Prepared.HasDrawableOperation());
		Prepared.Grid.emplace();
		EXPECT_TRUE(Prepared.HasDrawableOperation());
		Prepared.Grid.reset();
		for (auto& Pipeline : Prepared.GizmoPipelines)
		{
			Pipeline.emplace();
			EXPECT_TRUE(Prepared.HasDrawableOperation());
			Pipeline.reset();
			EXPECT_FALSE(Prepared.HasDrawableOperation());
		}
	}

	TEST(FEditorIconAtlasLayoutTests, UploadCoversEveryPackedIconTile)
	{
		EXPECT_EQ(FEditorIconAtlasLayout::Width, 192u);
		EXPECT_EQ(FEditorIconAtlasLayout::Height, 64u);
		EXPECT_EQ(FEditorIconAtlasLayout::RowPitchBytes, 192u * 4u);
		EXPECT_EQ(FEditorIconAtlasLayout::PixelByteCount,
			static_cast<size_t>(FEditorIconAtlasLayout::RowPitchBytes)
				* FEditorIconAtlasLayout::Height);
		EXPECT_EQ(FEditorIconAtlasLayout::GetTileX(0), 0u);
		EXPECT_EQ(FEditorIconAtlasLayout::GetTileX(1), 64u);
		EXPECT_EQ(FEditorIconAtlasLayout::GetTileX(2)
			+ FEditorIconAtlasLayout::IconExtent,
			FEditorIconAtlasLayout::Width);
	}

	TEST(FRendererEditorAssistanceTests,
		GridAndGizmoRequestCarriesViewDepthAndTargetFormat)
	{
		FSceneView View;
		View.EditorGrid.bVisible = true;
		View.DepthConvention = ESceneDepthConvention::ReversedZ;
		View.OverlayPrimitives.push_back({EViewOverlayShape::Arrow});
		const FRequest Request = FEditorAssistanceRenderer::AnalyzeRequest(
			View, EPixelFormat::SBGRA8_UNORM);
		EXPECT_TRUE(Request.bEditorGrid);
		EXPECT_TRUE(Request.bSolidGizmos);
		EXPECT_FALSE(Request.bSimpleElements);
		EXPECT_EQ(Request.DepthConvention, ESceneDepthConvention::ReversedZ);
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
		for (const EDrawOperation Operation : Order)
			EXPECT_EQ(std::ranges::count(Order, Operation), 1);
	}
} // namespace Durin
