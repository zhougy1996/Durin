#pragma once

#include "CoreMinimal.h"
#include "MaterialEditorAPI.h"

namespace Durin::MaterialEditor
{
	struct FMaterialGraphCanvasMetrics
	{
		float NodeWidth = 224.0f;
		float HeaderHeight = 30.0f;
		float SecondaryHeight = 20.0f;
		float PinRowHeight = 24.0f;
		float BodyPadding = 10.0f;
		float ColumnGap = 96.0f;
		float RowGap = 28.0f;
		float SurfaceWidth = 268.0f;
		float SurfaceLabelWidth = 144.0f;
		float SurfaceValueGap = 12.0f;
		float SurfaceValueWidth = 92.0f;
		float MinimumHitDiameter = 16.0f;
	};

	enum class EMaterialGraphDetailLevel : uint8
	{
		Overview,
		Editing,
	};

	// Provides deterministic presentation calculations without mutable ImGui state.
	class FMaterialGraphGeometry
	{
	public:
		MATERIALEDITOR_API static auto GetMetrics()
			-> const FMaterialGraphCanvasMetrics&;
		MATERIALEDITOR_API static auto GetNodeHeight(uint32 InputCount) -> float;
		MATERIALEDITOR_API static auto SelectDetailLevel(
			float Zoom,
			EMaterialGraphDetailLevel Previous) -> EMaterialGraphDetailLevel;
	};
}
