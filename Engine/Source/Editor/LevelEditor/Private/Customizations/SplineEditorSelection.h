#pragma once

#include "CoreMinimal.h"
#include "Components/SplineComponent.h"
#include "ComponentElementSelection.h"

namespace Durin::LevelEditor::SplineEditorSelection
{
	inline auto IsValidIndex(const DSplineComponent& Spline, const FEditorSubElementSelection& Element) -> bool
	{
		const uint32 Count = Element.Kind == EEditorSubElementKind::Segment
			? Spline.GetNumSplineSegments() : Spline.GetNumSplinePoints();
		return Element.IsValid() && static_cast<uint32>(Element.Index) < Count;
	}

	inline auto GetSelectedPointIndices(const FComponentElementSelection& Selection, const DSplineComponent& Spline) -> std::vector<uint32>
	{
		std::vector<uint32> Result;
		if (Selection.GetSelectedComponent() != &Spline) return Result;
		for (const FEditorSubElementSelection& Element : Selection.GetElements())
			if (Element.Kind == EEditorSubElementKind::Point)
				Result.push_back(static_cast<uint32>(Element.Index));
		return Result;
	}
}
