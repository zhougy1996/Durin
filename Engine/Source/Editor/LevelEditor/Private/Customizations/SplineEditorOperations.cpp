#include "Customizations/SplineEditorOperations.h"
#include "ComponentElementSelection.h"
#include "ILevelEditor.h"
#include "LevelEditorSelectionSet.h"
#include "Math/Operations.h"

namespace Durin::LevelEditor
{
	namespace
	{
		template<typename F>
		auto EditAndSelectPoint(FComponentElementSelection& Selection, DSplineComponent& Spline, bool bShouldTransact,
			std::string Description, F&& Edit) -> bool
		{
			return CommitSplineEdit(Spline, bShouldTransact, std::move(Description), [&] {
				Selection.Modify();
				const std::optional<uint32> Index = Edit();
				if (!Index) return false;
				Selection.Select(&Spline, SplineElement(EEditorSubElementKind::Point, *Index));
				return true;
			});
		}

		bool NeedsTangentModeEdit(const FSplinePoint& Point, ESplineTangentMode Mode)
		{
			return Point.TangentMode != Mode
				|| (Mode == ESplineTangentMode::ManualAligned && Point.ArriveTangent != Point.LeaveTangent);
		}

		auto SetTangentMode(DSplineComponent& Spline, uint32 Index, FSplinePoint& Point, ESplineTangentMode Mode) -> bool
		{
			if (!NeedsTangentModeEdit(Point, Mode)) return false;
			const bool bAutomatic = Point.TangentMode == ESplineTangentMode::Automatic || Point.TangentMode == ESplineTangentMode::AutomaticClamped;
			if ((Mode == ESplineTangentMode::ManualAligned && bAutomatic) || Mode == ESplineTangentMode::ManualBroken)
			{
				if (Index < Spline.GetNumSplineSegments()) Point.LeaveTangent = Spline.GetSampleAtParameter({Index, 0.0}).FirstDerivative / GetKeySpan(Spline, Index);
				if (Index > 0 || Spline.IsClosedLoop())
				{
					const uint32 Previous = Index == 0 ? Spline.GetNumSplineSegments() - 1 : Index - 1;
					Point.ArriveTangent = Spline.GetSampleAtParameter({Previous, 1.0}).FirstDerivative / GetKeySpan(Spline, Previous);
				}
			}
			if (Mode == ESplineTangentMode::ManualAligned) Point.ArriveTangent = Point.LeaveTangent;
			Point.TangentMode = Mode;
			return true;
		}
	} // namespace

	auto IsValidSplineElement(const DSplineComponent& Spline, const FEditorSubElementSelection& Element) -> bool
	{
		const uint32 Count = Element.Kind == EEditorSubElementKind::Segment
			? Spline.GetNumSplineSegments() : Spline.GetNumSplinePoints();
		return Element.IsValid() && static_cast<uint32>(Element.Index) < Count;
	}

	auto GetSelectedSplinePointIndices(const FComponentElementSelection& Selection, const DSplineComponent& Spline) -> std::vector<uint32>
	{
		std::vector<uint32> Result;
		if (Selection.GetSelectedComponent() != &Spline) return Result;
		for (const FEditorSubElementSelection& Element : Selection.GetElements())
			if (Element.Kind == EEditorSubElementKind::Point && IsValidSplineElement(Spline, Element))
				Result.push_back(static_cast<uint32>(Element.Index));
		return Result;
	}

	auto AppendPoint(FComponentElementSelection& Selection, DSplineComponent& Spline, bool bShouldTransact) -> bool
	{
		return EditAndSelectPoint(Selection, Spline, bShouldTransact, "Append Spline Point", [&]() -> std::optional<uint32> {
			const uint32 Index = Spline.GetNumSplinePoints();
			if (!Spline.InsertSplinePoint(Index, FSplinePoint(CalculateSplineAppendPosition(Spline)))) return {};
			return Index;
		});
	}

	auto DuplicateSelected(FComponentElementSelection& Selection, DSplineComponent& Spline, bool bShouldTransact) -> bool
	{
		const auto Selected = GetSelectedSplinePointIndices(Selection, Spline);
		if (Selected.empty()) return false;
		return CommitSplineEdit(Spline, bShouldTransact, "Duplicate Spline Points", [&] {
			auto Sorted = Selected;
			std::ranges::sort(Sorted);
			auto Curve = Spline.GetSplineCurve();
			for (uint32 Index : Sorted | std::views::reverse)
				if (!Curve.DuplicatePoint(Index)) return false;
			Selection.Modify();
			if (!Spline.SetSplinePoints(Curve.GetPoints())) return false;
			Selection.Clear();
			for (uint32 Index : Selected)
			{
				const auto Offset = std::ranges::upper_bound(Sorted, Index) - Sorted.begin();
				Selection.Toggle(&Spline, SplineElement(EEditorSubElementKind::Point, Index + static_cast<uint32>(Offset)));
			}
			return true;
		});
	}

	auto DeleteSelectedSplinePoints(FComponentElementSelection& Selection, DSplineComponent& Spline, bool bShouldTransact) -> bool
	{
		auto Indices = GetSelectedSplinePointIndices(Selection, Spline);
		if (Indices.empty() || Indices.size() == Spline.GetNumSplinePoints()) return false;
		return EditAndSelectPoint(Selection, Spline, bShouldTransact, "Delete Spline Points", [&]() -> std::optional<uint32> {
			const uint32 First = std::ranges::min(Indices);
			if (!Spline.RemoveSplinePoints(Indices)) return {};
			return First > 0 ? First - 1 : 0;
		});
	}

	auto GetKeySpan(const DSplineComponent& Spline, uint32 SegmentIndex) -> double
	{
		const auto Evaluation = Spline.GetEvaluationData();
		if (SegmentIndex >= Evaluation->GetNumSegments()) return 1.0;
		const auto& Segment = Evaluation->GetSegments()[SegmentIndex];
		return Segment.EndKey - Segment.StartKey;
	}

	auto SetSelectedSplineTangentMode(ILevelEditor& Editor, DSplineComponent& Spline,
		bool bShouldTransact, ESplineTangentMode Mode) -> bool
	{
		const auto* BeforeCancel = Editor.GetElementSelection();
		if (!BeforeCancel) return false;
		const auto Indices = GetSelectedSplinePointIndices(*BeforeCancel, Spline);
		if (std::ranges::none_of(Indices, [&](uint32 Index) {
			const auto* Point = Spline.GetSplinePoint(Index);
			return Point && NeedsTangentModeEdit(*Point, Mode);
		})) return false;
		Editor.EndModeTransform(/*bCancel=*/true);
		if (GUndo) return false;
		const auto* Selection = Editor.GetSelectionSet();
		auto* Elements = Editor.GetMutableElementSelection();
		if (!Selection || Selection->GetSelectedComponent() != &Spline || !Elements) return false;
		if (Elements->GetElements().empty())
		{
			for (uint32 Index : Indices)
				Elements->Toggle(&Spline, SplineElement(EEditorSubElementKind::Point, Index));
		}
		return EditSplinePoints(Indices, Spline, bShouldTransact, "Set Spline Tangent Mode",
			[&Spline, Mode](uint32 Index, FSplinePoint& Point) { return SetTangentMode(Spline, Index, Point, Mode); });
	}

	auto InsertSplinePointOnSegment(FComponentElementSelection& Selection, DSplineComponent& Spline, uint32 SegmentIndex,
		double T, bool bShouldTransact) -> bool
	{
		return EditAndSelectPoint(Selection, Spline, bShouldTransact, "Insert Spline Point", [&]() -> std::optional<uint32> {
			if (!SplitSplineSegment(Spline, SegmentIndex, T)) return {};
			return SegmentIndex + 1;
		});
	}

	auto CalculateSplineAppendPosition(const DSplineComponent& Spline) -> FVector3
	{
		constexpr double DefaultAppendDistance = 10.0;
		const uint32 PointCount = Spline.GetNumSplinePoints();
		if (PointCount == 0) return FVector3(0.0);
		const FVector3 LastPosition = Spline.GetSplinePoint(PointCount - 1)->Position;
		if (PointCount == 1) return LastPosition + FVectorConstants::Forward * DefaultAppendDistance;

		const FVector3 LastChord = LastPosition - Spline.GetSplinePoint(PointCount - 2)->Position;
		const double LastChordLength = Math::Length(LastChord);
		if (LastChordLength <= SmallNumber) return LastPosition + FVectorConstants::Forward * DefaultAppendDistance;
		return LastPosition + LastChord / LastChordLength * std::min(LastChordLength, DefaultAppendDistance);
	}

	auto SplitSplineSegment(DSplineComponent& Spline, uint32 SegmentIndex, double T, std::optional<FVector3> Position) -> bool
	{
		if (SegmentIndex >= Spline.GetNumSplineSegments() || !(T > 0.0 && T < 1.0)) return false;
		const uint32 StartIndex = SegmentIndex;
		const uint32 EndIndex = (SegmentIndex + 1) % Spline.GetNumSplinePoints();
		const FSplinePoint* StartPtr = Spline.GetSplinePoint(StartIndex);
		const FSplinePoint* EndPtr = Spline.GetSplinePoint(EndIndex);
		if (!StartPtr || !EndPtr) return false;
		FSplinePoint Start = *StartPtr;
		FSplinePoint End = *EndPtr;
		const auto Evaluation = Spline.GetEvaluationData();
		const auto& Segment = Evaluation->GetSegments()[SegmentIndex];
		const FSplineSample Sample = Evaluation->Evaluate({SegmentIndex, T});
		FSplinePoint Inserted(Position.value_or(Sample.Position));
		Inserted.InputKey = std::lerp(Segment.StartKey, Segment.EndKey, T);
		if (Inserted.InputKey <= Segment.StartKey || Inserted.InputKey >= Segment.EndKey) return false;
		Inserted.Rotation = Sample.Rotation;
		Inserted.Scale = Sample.Scale;
		Inserted.OutgoingInterpolation = Start.OutgoingInterpolation;
		if (Start.OutgoingInterpolation == ESplineSegmentInterpolation::Cubic)
		{
			// Restrict the original Hermite polynomial in key space.
			if (Start.TangentMode != ESplineTangentMode::ManualBroken)
				SetTangentMode(Spline, StartIndex, Start, ESplineTangentMode::ManualBroken);
			if (End.TangentMode != ESplineTangentMode::ManualBroken)
				SetTangentMode(Spline, EndIndex, End, ESplineTangentMode::ManualBroken);
			Inserted.ArriveTangent = Inserted.LeaveTangent = Sample.FirstDerivative / (Segment.EndKey - Segment.StartKey);
			Inserted.TangentMode = ESplineTangentMode::ManualBroken;
		}
		return Spline.InsertSplinePointWithNeighbors(SegmentIndex + 1, std::move(Inserted), Start, End,
			EndIndex == 0 ? std::optional(Segment.EndKey) : std::nullopt);
	}
} // namespace Durin::LevelEditor
