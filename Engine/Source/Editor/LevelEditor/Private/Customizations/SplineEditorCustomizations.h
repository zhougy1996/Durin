#pragma once

#include "CoreMinimal.h"
#include "PropertyEditor/DetailCustomization.h"

#include "LevelEditorCustomizations.h"
#include "EditorModeManager.h"

namespace Durin
{
	class DSplineComponent;
	enum class ESplineTangentMode : uint8;
}

namespace Durin::LevelEditor
{
	auto CreateSplineComponentVisualizer() -> std::shared_ptr<IComponentEditorVisualizer>;
	auto CreateSplineDetailsCustomization() -> std::shared_ptr<IDetailCustomization>;
	auto CreateSplineMeshActorDetailsCustomization() -> std::shared_ptr<IDetailCustomization>;
	auto RegisterSplineViewportEditMode() -> FLevelViewportEditModeHandle;

	auto CalculateSplineAppendPosition(const DSplineComponent& Spline) -> FVector3;
	class FComponentElementSelection;
	auto InsertSplinePointOnSegment(FComponentElementSelection& Selection, DSplineComponent& Spline, uint32 SegmentIndex,
		double T, bool bShouldTransact) -> bool;
	auto SplitSplineSegment(DSplineComponent& Spline, uint32 SegmentIndex, double T) -> bool;
	auto SetSelectedSplineTangentMode(ILevelEditor& Editor, DSplineComponent& Spline,
		bool bShouldTransact, ESplineTangentMode Mode) -> bool;
} // namespace Durin::LevelEditor
