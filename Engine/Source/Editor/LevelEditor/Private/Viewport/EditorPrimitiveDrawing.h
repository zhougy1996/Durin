#pragma once

#include "CoreMinimal.h"

#include "Math/Operations.h"
#include "Viewport/EditorVisualization.h"
#include "Rendering/PrimitiveDrawInterface.h"

namespace Durin::LevelEditor
{
	// Vertical pixel scale at the anchor. Points behind the eye have no screen size.
	inline auto WorldUnitsPerPixel(const FSceneView& View, const FVector3& Position) -> double
	{
		const FVector4 Clip = View.ViewProjectionMatrix * FVector4(Position, 1.0);
		const double ProjectionScale = Math::Length(FVector3(
			View.ProjectionMatrix[0][1], View.ProjectionMatrix[1][1], View.ProjectionMatrix[2][1]));
		if (!std::isfinite(Clip.w) || Clip.w <= 1.e-8 || !std::isfinite(ProjectionScale) || ProjectionScale <= 1.e-8) return 0.0;
		return 2.0 * Clip.w / (ProjectionScale * std::max(1u, View.ViewRect.Height));
	}

	inline auto SubmitXRayVisibleLine(FSceneView& View,
		const FVector3& Start, const FVector3& End, const FVector4f& Color,
		const FSimpleElementLineStyle& Style = {}) -> void
	{
		FViewPrimitiveDrawInterface PDI(View);
		FVector4f ForegroundColor = Color;
		ForegroundColor.w *= 0.32f;
		PDI.DrawTranslucentLine(Start, End, ForegroundColor,
			ESceneDepthPriorityGroup::Foreground, Style);
		if (Color.w < 1.0f)
			PDI.DrawTranslucentLine(Start, End, Color,
				ESceneDepthPriorityGroup::World, Style);
		else
			PDI.DrawLine(Start, End, Color,
				ESceneDepthPriorityGroup::World, Style);
	}

	inline auto SubmitXRayVisibleIcon(FSceneView& View,
		EEditorVisualizationIcon Icon, const FVector3& WorldPosition,
		const FVector4f& Color, float SizePixels) -> void
	{
		constexpr float IconCount = 3.0f;
		const float MinU = static_cast<float>(Icon) / IconCount;
		const float MaxU = (static_cast<float>(Icon) + 1.0f) / IconCount;
		FViewPrimitiveDrawInterface PDI(View);
		FVector4f ForegroundColor = Color;
		ForegroundColor.w *= 0.3f;
		PDI.DrawSprite(WorldPosition, FVector2f(SizePixels),
			FSimpleElementTexture::EditorIconAtlas(), {MinU, 0.0f}, {MaxU, 1.0f},
			ForegroundColor, ESceneDepthPriorityGroup::Foreground);
		PDI.DrawSprite(WorldPosition, FVector2f(SizePixels),
			FSimpleElementTexture::EditorIconAtlas(), {MinU, 0.0f}, {MaxU, 1.0f},
			Color, ESceneDepthPriorityGroup::World);
	}

	inline auto SubmitXRayVisibleWireBox(FSceneView& View,
		const FMatrix& LocalToWorld, const FVector4f& Color,
		float WidthPixels = 1.0f) -> void
	{
		std::array<FVector3, 8> Corners;
		for (uint32 Corner = 0; Corner < Corners.size(); ++Corner)
		{
			Corners[Corner] = FVector3(LocalToWorld * FVector4(
				(Corner & 1) ? 0.5 : -0.5,
				(Corner & 2) ? 0.5 : -0.5,
				(Corner & 4) ? 0.5 : -0.5, 1.0));
		}
		static constexpr std::array<std::array<uint32, 2>, 12> Edges{{
			{0, 1}, {0, 2}, {0, 4}, {1, 3}, {1, 5}, {2, 3},
			{2, 6}, {3, 7}, {4, 5}, {4, 6}, {5, 7}, {6, 7},
		}};
		for (const auto& Edge : Edges)
			SubmitXRayVisibleLine(View, Corners[Edge[0]], Corners[Edge[1]],
				Color, {.WidthPixels = WidthPixels});
	}
} // namespace Durin::LevelEditor
