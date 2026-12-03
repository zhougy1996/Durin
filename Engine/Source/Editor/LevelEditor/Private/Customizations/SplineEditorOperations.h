#pragma once

#include "CoreMinimal.h"
#include "Components/SplineComponent.h"
#include "LevelEditorSelection.h"
#include "Transactions/Transactor.h"

namespace Durin::LevelEditor
{
	class ILevelEditor;
	class FComponentElementSelection;

	auto IsValidSplineElement(const DSplineComponent& Spline, const FEditorSubElementSelection& Element) -> bool;
	auto GetSelectedSplinePointIndices(const FComponentElementSelection& Selection, const DSplineComponent& Spline) -> std::vector<uint32>;

	inline auto SplineElement(EEditorSubElementKind Kind, uint32 Index) -> FEditorSubElementSelection
	{
		return {Kind, static_cast<int32>(Index)};
	}

	auto AppendPoint(FComponentElementSelection& Selection, DSplineComponent& Spline, bool bShouldTransact) -> bool;
	auto DuplicateSelected(FComponentElementSelection& Selection, DSplineComponent& Spline, bool bShouldTransact) -> bool;
	auto DeleteSelectedSplinePoints(FComponentElementSelection& Selection, DSplineComponent& Spline, bool bShouldTransact) -> bool;
	auto GetKeySpan(const DSplineComponent& Spline, uint32 SegmentIndex) -> double;
	auto CalculateSplineAppendPosition(const DSplineComponent& Spline) -> FVector3;
	auto InsertSplinePointOnSegment(FComponentElementSelection& Selection, DSplineComponent& Spline, uint32 SegmentIndex,
		double T, bool bShouldTransact) -> bool;
	auto SplitSplineSegment(DSplineComponent& Spline, uint32 SegmentIndex, double T, std::optional<FVector3> Position = {}) -> bool;
	auto SetSelectedSplineTangentMode(ILevelEditor& Editor, DSplineComponent& Spline,
		bool bShouldTransact, ESplineTangentMode Mode) -> bool;

	template<typename F>
	auto CommitSplineEdit(DSplineComponent& Spline, bool bShouldTransact, std::string Description, F&& Edit) -> bool
	{
		auto Service = ResolveEditorTransactor(bShouldTransact);
		if (!Service) return false;
		FScopedTransaction Transaction("SplineEdit", Description, nullptr, bShouldTransact);
		if (bShouldTransact && !Transaction.IsOutstanding()) return false;
		if (GUndo && !Spline.IsTemplateObject()) Spline.SetFlags(EObjectFlags::Transactional);
		if (GUndo) (void)Spline.Modify(false);
		if (!Edit()) return false;
		return true;
	}

	template<typename F>
	auto EditSplinePoints(std::span<const uint32> Indices, DSplineComponent& Spline, bool bShouldTransact,
		std::string Description, F&& Edit) -> bool
	{
		if (Indices.empty()) return false;
		return CommitSplineEdit(Spline, bShouldTransact, std::move(Description), [&] {
			bool bChanged = false;
			for (uint32 Index : Indices)
			{
				const FSplinePoint* Existing = Spline.GetSplinePoint(Index);
				if (!Existing) continue;
				FSplinePoint Point = *Existing;
				if (!Edit(Index, Point)) continue;
				if (Point.InputKey == FSplinePoint::AutoInputKey) Point.InputKey = Existing->InputKey;
				if (Point == *Existing || !Spline.GetSplineCurve().IsValidPointKey(Index, Point.InputKey)) continue;
				bChanged |= Spline.SetSplinePoint(Index, Point, /*bUpdateSpline=*/false);
			}
			if (bChanged)
			{
				Spline.UpdateSpline(ESplineChangeFlags::Geometry | ESplineChangeFlags::Build);
				Spline.MarkPackageDirty();
			}
			return bChanged;
		});
	}
} // namespace Durin::LevelEditor
