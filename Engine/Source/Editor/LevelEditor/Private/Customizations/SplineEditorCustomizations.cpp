#include "LevelDetailCustomization.h"
#include "PropertyEditor/DetailCustomizationRegistry.h"
#include "Customizations/SplineEditorCustomizations.h"
#include "Customizations/SplineEditorSelection.h"
#include "ILevelEditor.h"
#include "ThirdParty/ImGui/imgui_internal.h"

#include "Components/SplineComponent.h"
#include "Components/SplineMeshComponent.h"
#include "Actors/SplineMeshActor.h"
#include "DObject/Class.h"
#include "DObject/ObjectLifecycle.h"
#include "DObject/Package.h"
#include "Transactions/Transactor.h"
#include "Engine/Actor.h"
#include "Math/Operations.h"
#include "MonaImGui.h"
#include "SceneViewProjection.h"
#include "Viewport/LevelEditorViewportClient.h"
#include "Viewport/TransformGizmo.h"
#include "LevelEditorSelectionSet.h"

namespace Durin::LevelEditor
{
	namespace
	{
		constexpr double HandleScale = 1.0 / 3.0;

		auto ToColor(MonaImGui::EUIThemeColor ThemeColor) -> FVector4f
		{
			const ImVec4& Color = MonaImGui::GetThemeColor(ThemeColor);
			return {Color.x, Color.y, Color.z, Color.w};
		}

		auto LocalToWorld(const DSplineComponent& Spline, const FVector3& Position) -> FVector3
		{
			return FVector3(Spline.GetComponentToWorldMatrix() * FVector4(Position, 1.0));
		}

		auto WorldToLocal(const DSplineComponent& Spline, const FVector3& Position) -> FVector3
		{
			return FVector3(Math::Inverse(Spline.GetComponentToWorldMatrix()) * FVector4(Position, 1.0));
		}

		auto IsSelected(std::span<const FEditorSubElementSelection> Selection, const FEditorSubElementSelection& Element) -> bool
		{
			return std::ranges::contains(Selection, Element);
		}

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

		auto SplineElement(EEditorSubElementKind Kind, uint32 Index) -> FEditorSubElementSelection
		{
			return {Kind, static_cast<int32>(Index)};
		}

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
			const auto Selected = SplineEditorSelection::GetSelectedPointIndices(Selection, Spline);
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
			auto Indices = SplineEditorSelection::GetSelectedPointIndices(Selection, Spline);
			if (Indices.empty() || Indices.size() == Spline.GetNumSplinePoints()) return false;
			return EditAndSelectPoint(Selection, Spline, bShouldTransact, "Delete Spline Points", [&]() -> std::optional<uint32> {
				const uint32 First = std::ranges::min(Indices);
				if (!Spline.RemoveSplinePoints(Indices)) return {};
				return First > 0 ? First - 1 : 0;
			});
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

		template<typename F>
		auto EditSelectedPoints(FComponentElementSelection& Selection, DSplineComponent& Spline, bool bShouldTransact,
			std::string Description, F&& Edit) -> bool
		{
			return EditSplinePoints(SplineEditorSelection::GetSelectedPointIndices(Selection, Spline), Spline, bShouldTransact,
				std::move(Description), std::forward<F>(Edit));
		}

		auto GetKeySpan(const DSplineComponent& Spline, uint32 SegmentIndex) -> double
		{
			const auto Evaluation = Spline.GetEvaluationData();
			if (SegmentIndex >= Evaluation->GetNumSegments()) return 1.0;
			const auto& Segment = Evaluation->GetSegments()[SegmentIndex];
			return Segment.EndKey - Segment.StartKey;
		}

		auto GetHandleScale(const DSplineComponent& Spline, uint32 PointIndex, bool bArrive) -> double
		{
			if (bArrive && PointIndex == 0 && !Spline.IsClosedLoop()) return HandleScale;
			const uint32 Segment = bArrive
				? (PointIndex == 0 ? Spline.GetNumSplineSegments() - 1 : PointIndex - 1) : PointIndex;
			return HandleScale * GetKeySpan(Spline, Segment);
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

		class FSplineElementTransformTarget
		{
		public:
			FSplineElementTransformTarget(DSplineComponent* InSpline, FEditorSubElementSelection InElement, bool bInAlignedTangent)
				: Spline(InSpline), Element(InElement), bAlignedTangent(bInAlignedTangent) {}
			auto GetRestoreTransform() const -> FTransform
			{
				FTransform Result;
				const auto* Point = ResolvePoint();
				if (!Point) return Result;
				if (Element.Kind == EEditorSubElementKind::Point)
				{
					Result.Translation = Point->Position;
					Result.Rotation = Point->Rotation;
					Result.Scale3D = Point->Scale;
				}
				else
				{
					// A tangent's authored offset is independent of the component transform and handle scale.
					const bool bArrive = Element.Kind == EEditorSubElementKind::ArriveTangent;
					Result.Translation = bArrive ? Point->ArriveTangent : Point->LeaveTangent;
				}
				return Result;
			}
			auto CaptureOppositeTangent() const -> std::optional<FVector3>
			{
				const auto* Point = ResolvePoint();
				if (!Point || Point->ArriveTangent == Point->LeaveTangent) return std::nullopt;
				return Element.Kind == EEditorSubElementKind::ArriveTangent ? Point->LeaveTangent : Point->ArriveTangent;
			}
			auto IsValid() const -> bool { return ResolvePoint() != nullptr; }
			auto GetIdentity() const -> FTransformGizmoTargetIdentity
			{
				return {Spline.Get(), Element.Index, static_cast<uint8>(Element.Kind), static_cast<uint8>(bAlignedTangent)};
			}
			auto GetTransform() const -> FTransform
			{
				FTransform Result;
				const FSplinePoint* Point = ResolvePoint();
				DSplineComponent* Resolved = Spline.Get();
				if (!Point || !Resolved) return Result;
				const uint32 Index = static_cast<uint32>(Element.Index);
				FVector3 LocalPosition = Point->Position;
				if (Element.Kind == EEditorSubElementKind::ArriveTangent) LocalPosition -= Point->ArriveTangent * GetHandleScale(*Resolved, Index, true);
				if (Element.Kind == EEditorSubElementKind::LeaveTangent) LocalPosition += Point->LeaveTangent * GetHandleScale(*Resolved, Index, false);
				Result.Translation = LocalToWorld(*Resolved, LocalPosition);
				if (Element.Kind == EEditorSubElementKind::Point)
				{
					Result.Rotation = Resolved->GetWorldRotation() * Point->Rotation;
					Result.Scale3D = Point->Scale;
				}
				return Result;
			}
			void SetTransform(const FTransform& Transform, FTransformGizmoWriteContext Context,
				const std::optional<FVector3>& OriginalOppositeTangent = {}) const
			{
				const auto Edit = MakePointEdit(Transform, Context, OriginalOppositeTangent);
				if (Edit && Edit->Point != *Edit->Owner->GetSplinePoint(Edit->Index))
					Edit->Owner->SetSplinePoint(Edit->Index, Edit->Point);
			}

			static void SetPointTransforms(std::span<const FTransformGizmoWrite> Writes)
			{
				std::vector<FPointEdit> Edits;
				Edits.reserve(Writes.size());
				for (const auto& Write : Writes)
				{
					auto* Owner = Cast<DSplineComponent>(Write.Target.GetDataOwner());
					if (!Owner || !Write.Target.IsValid(Write.Context.ReplayHistoryId)) return;
					const auto Identity = Write.Target.GetIdentity();
					if (Identity.ElementKind != static_cast<uint8>(EEditorSubElementKind::Point)) return;
					FSplineElementTransformTarget Target(Owner,
						{EEditorSubElementKind::Point, Identity.ElementIndex}, false);
					auto Edit = Target.MakePointEdit(Write.Transform, Write.Context, {});
					if (!Edit || !Owner->GetSplineCurve().IsValidPointKey(Edit->Index, Edit->Point.InputKey)) return;
					if (Edit->Point == *Owner->GetSplinePoint(Edit->Index)) continue;
					Edits.push_back(std::move(*Edit));
				}
				std::unordered_set<DSplineComponent*> Changed;
				std::vector<DSplineComponent*> ChangedSplines;
				for (auto& [Owner, Index, Point] : Edits)
					if (Owner->SetSplinePoint(Index, std::move(Point), /*bUpdateSpline=*/false) && Changed.insert(Owner).second)
						ChangedSplines.push_back(Owner);
				for (auto* Owner : ChangedSplines)
					Owner->UpdateSpline(ESplineChangeFlags::Geometry | ESplineChangeFlags::Build);
			}

			auto GetLabel() const -> std::string { return Element.Kind == EEditorSubElementKind::Point ? "Spline Point" : "Spline Tangent"; }
			auto GetCapabilities() const -> ETransformGizmoCapability { return Element.Kind == EEditorSubElementKind::Point
				? ETransformGizmoCapability::All
				: ETransformGizmoCapability::Translate; }
		private:
			struct FPointEdit
			{
				DSplineComponent* Owner;
				uint32 Index;
				FSplinePoint Point;
			};

			auto MakePointEdit(const FTransform& Transform, FTransformGizmoWriteContext Context,
				const std::optional<FVector3>& OriginalOppositeTangent) const -> std::optional<FPointEdit>
			{
				DSplineComponent* Resolved = Spline.Get();
				const FSplinePoint* Existing = ResolvePoint();
				if (!Resolved || !Existing) return std::nullopt;
				const uint32 Index = static_cast<uint32>(Element.Index);
				FSplinePoint Point = *Existing;
				if (Element.Kind == EEditorSubElementKind::Point)
				{
					if (Context.bRestore)
					{
						Point.Position = Transform.Translation;
						Point.Rotation = Transform.Rotation;
						Point.Scale = Transform.Scale3D;
					}
					else
					{
						Point.Position = WorldToLocal(*Resolved, Transform.Translation);
						Point.Rotation = glm::inverse(Resolved->GetWorldRotation()) * Transform.Rotation;
						Point.Scale = Transform.Scale3D;
					}
				}
				else
				{
					const bool bArrive = Element.Kind == EEditorSubElementKind::ArriveTangent;
					auto& Tangent = bArrive ? Point.ArriveTangent : Point.LeaveTangent;
					auto& Opposite = bArrive ? Point.LeaveTangent : Point.ArriveTangent;
					// A mode change supersedes an older tangent binding, including its restore writes.
					if (bAlignedTangent != (Point.TangentMode == ESplineTangentMode::ManualAligned))
						return FPointEdit{Resolved, Index, std::move(Point)};
					if (Context.bRestore)
						Tangent = Transform.Translation;
					else
					{
						const FVector3 LocalPosition = WorldToLocal(*Resolved, Transform.Translation);
						Tangent = (bArrive ? Point.Position - LocalPosition : LocalPosition - Point.Position)
							/ GetHandleScale(*Resolved, Index, bArrive);
					}
					if (bAlignedTangent) Opposite = Context.bRestore ? OriginalOppositeTangent.value_or(Tangent) : Tangent;
				}
				return FPointEdit{Resolved, Index, std::move(Point)};
			}
			auto ResolvePoint() const -> const FSplinePoint*
			{
				DSplineComponent* Resolved = Spline.Get();
				if (!Resolved) return nullptr;
				return Resolved->GetSplinePoint(static_cast<uint32>(Element.Index));
			}
			TWeakObjectPtr<DSplineComponent> Spline;
			FEditorSubElementSelection Element;
			bool bAlignedTangent;
		};

		auto DrawSplineAttributeSamples(DSplineComponent& Spline, const FSplineEvaluationSegment& Segment,
			AActor* Actor, FEditorVisualizationCollector& Collector) -> void
		{
			const FVector4f RightColor = ToColor(MonaImGui::EUIThemeColor::AxisY);
			const FVector4f UpColor = ToColor(MonaImGui::EUIThemeColor::AxisZ);
			constexpr double AxisLength = 0.4;
			for (double T : {0.25, 0.5, 0.75})
			{
				const double Key = std::lerp(Segment.StartKey, Segment.EndKey, T);
				const FTransform Frame = Spline.GetTransformAtSplineInputKey(Key, ESplineCoordinateSpace::World, true);
				const FVector3 Right = Frame.Rotation * FVector3(0.0, Frame.Scale3D.y * AxisLength, 0.0);
				const FVector3 Up = Frame.Rotation * FVector3(0.0, 0.0, Frame.Scale3D.z * AxisLength);
				Collector.AddLine({.Start = Frame.Translation - Right, .End = Frame.Translation + Right,
					.Color = RightColor, .Actor = Actor, .Component = &Spline, .bHitTest = false});
				Collector.AddLine({.Start = Frame.Translation, .End = Frame.Translation + Up,
					.Color = UpColor, .Actor = Actor, .Component = &Spline, .bHitTest = false});
			}
		}

		class FSplineComponentVisualizer final : public IComponentEditorVisualizer
		{
		public:
			auto DrawVisualization(DActorComponent* Component, const FEditorVisualizationContext& Context,
				FEditorVisualizationCollector& Collector) const -> void override
			{
				auto* Spline = Cast<DSplineComponent>(Component);
				AActor* Actor = Spline ? Spline->GetOwner() : nullptr;
				if (!Spline || !Actor) return;
				const FVector4f CurveColor = ToColor(Context.bSelected ? MonaImGui::EUIThemeColor::SelectionPrimary : MonaImGui::EUIThemeColor::ViewportText);
				const FVector4f HoverColor = ToColor(MonaImGui::EUIThemeColor::Info);
				const auto Evaluation = Spline->GetEvaluationData();
				for (uint32 SegmentIndex = 0; SegmentIndex < Evaluation->GetNumSegments(); ++SegmentIndex)
				{
					const FSplinePoint* StartPoint = Spline->GetSplinePoint(SegmentIndex);
					if (!StartPoint) continue;
					const auto Element = SplineElement(EEditorSubElementKind::Segment, SegmentIndex);
					FVector3 Previous = Spline->GetSampleAtParameter({SegmentIndex, 0.0}, ESplineCoordinateSpace::World).Position;
					const auto& Segment = Evaluation->GetSegments()[SegmentIndex];
					const auto& Samples = Segment.DistanceSamples;
					std::vector<double> SampleParameters;
					for (const FSplineDistanceSample& Sample : Samples) SampleParameters.push_back(Sample.T);
					for (uint32 Step = 0; Step <= 16; ++Step) SampleParameters.push_back(static_cast<double>(Step) / 16.0);
					std::ranges::sort(SampleParameters);
					const auto UniqueEnd = std::unique(SampleParameters.begin(), SampleParameters.end(), [](double A, double B) { return std::abs(A - B) < 1e-9; });
					SampleParameters.erase(UniqueEnd, SampleParameters.end());
					for (size_t SampleIndex = 1; SampleIndex < SampleParameters.size(); ++SampleIndex)
					{
						const FVector3 Current = Spline->GetSampleAtParameter({SegmentIndex, SampleParameters[SampleIndex]}, ESplineCoordinateSpace::World).Position;
						FEditorVisualizationLine Line{Previous, Current, CurveColor, Context.bSelected ? 3.0f : 2.0f, 7.0f, 20, Actor, Spline,
							StartPoint->OutgoingInterpolation == ESplineSegmentInterpolation::Constant
								? ESimpleElementLinePattern::Dashed : ESimpleElementLinePattern::Solid, 12.0f, HoverColor};
						Line.Element = Element;
						Collector.AddLine(Line);
						Previous = Current;
					}
					const uint32 EndIndex = (SegmentIndex + 1) % Spline->GetNumSplinePoints();
					if (Context.bComponentSelected
						&& (IsSelected(Context.SelectedSubElements, SplineElement(EEditorSubElementKind::Point, SegmentIndex))
							|| IsSelected(Context.SelectedSubElements, SplineElement(EEditorSubElementKind::Point, EndIndex))))
						DrawSplineAttributeSamples(*Spline, Segment, Actor, Collector);
				}
				if (!Context.bSelected) return;
				for (uint32 PointIndex = 0; PointIndex < Spline->GetNumSplinePoints(); ++PointIndex)
				{
					const FSplinePoint* Point = Spline->GetSplinePoint(PointIndex);
					if (!Point) continue;
					const auto PointElement = SplineElement(EEditorSubElementKind::Point, PointIndex);
					const FVector4f PointColor = ToColor(IsSelected(Context.SelectedSubElements, PointElement)
						? MonaImGui::EUIThemeColor::SelectionPrimary : MonaImGui::EUIThemeColor::Success);
					const FVector3 WorldPoint = LocalToWorld(*Spline, Point->Position);
					FEditorVisualizationBox PointBox{WorldPoint, PointColor, 12.0f, 5.0f, 80, Actor, Spline, true, HoverColor};
					PointBox.Element = PointElement;
					Collector.AddBox(PointBox);
					if (Point->TangentMode != ESplineTangentMode::ManualAligned && Point->TangentMode != ESplineTangentMode::ManualBroken) continue;
					const FVector3 Arrive = LocalToWorld(*Spline, Point->Position - Point->ArriveTangent * GetHandleScale(*Spline, PointIndex, true));
					const FVector3 Leave = LocalToWorld(*Spline, Point->Position + Point->LeaveTangent * GetHandleScale(*Spline, PointIndex, false));
					for (const auto& [Handle, Kind] : {std::pair{Arrive, EEditorSubElementKind::ArriveTangent}, std::pair{Leave, EEditorSubElementKind::LeaveTangent}})
					{
						FEditorVisualizationLine Stem{WorldPoint, Handle, ToColor(MonaImGui::EUIThemeColor::Info), 1.5f, 6.0f, 40, Actor, Spline};
						Stem.Element = SplineElement(Kind, PointIndex);
						Collector.AddLine(Stem);
						FEditorVisualizationBox HandleBox{Handle, Stem.Color, 9.0f, 4.0f, 90, Actor, Spline, true,
							ToColor(MonaImGui::EUIThemeColor::SelectionPrimary)};
						HandleBox.Element = Stem.Element;
						Collector.AddBox(HandleBox);
					}
				}
			}
		};

		auto FindSegmentT(const DSplineComponent& Spline, uint32 SegmentIndex, const FSceneView& View, const FVector2f& Mouse) -> double
		{
			double BestT = 0.5;
			float BestDistance = std::numeric_limits<float>::max();
			for (uint32 Step = 0; Step <= 64; ++Step)
			{
				const double T = static_cast<double>(Step) / 64.0;
				FVector2f Screen;
				if (!SceneViewProjection::ProjectWorldToViewport(View, Spline.GetSampleAtParameter({SegmentIndex, T}, ESplineCoordinateSpace::World).Position, Screen)) continue;
				const float Distance = Math::Length(Screen - Mouse);
				if (Distance < BestDistance) { BestDistance = Distance; BestT = T; }
			}
			return std::clamp(BestT, 1.0 / 64.0, 63.0 / 64.0);
		}

		class FSplineViewportEditMode final : public ILevelViewportEditMode
		{
		public:
			auto Enter(ILevelEditor& Editor) -> void override
			{
				bExitRequested = false;
				auto* Selection = Editor.GetMutableElementSelection();
				auto* Spline = Cast<DSplineComponent>(Selection ? Selection->GetSelectedComponent() : nullptr);
				LastSpline = Spline;
				if (Spline && Selection->GetElements().empty() && Spline->GetNumSplinePoints() > 0)
					Selection->Select(Spline, SplineElement(EEditorSubElementKind::Point, 0));
			}
			auto Exit(ILevelEditor& Editor, bool) -> void override
			{
				if (LastClient) LastClient->GetTransformGizmo().CancelUpdate();
				if (LastClient && LastClient->GetTransformGizmo().IsDragging())
					throw std::runtime_error("Unable to restore the transform gesture.");
				if (auto* Selection = Editor.GetMutableElementSelection(); Selection && Selection->GetSelectedComponent() == LastSpline.Get()) Selection->Clear();
				LastClient = nullptr;
				LastSpline = nullptr;
				bExitRequested = false;
			}
			auto Tick(ILevelEditor& Editor, FLevelEditorViewportClient& Client, const FSceneView& View,
				FLevelEditorViewportInput& Input, DTransactor* Transactions) -> bool override
			{
				auto* Selection = Editor.GetMutableElementSelection();
				constexpr auto bShouldTransact = true;
				LastClient = &Client;
				auto* Spline = Cast<DSplineComponent>(Selection ? Selection->GetSelectedComponent() : nullptr);
				if (!Spline) return false;
				LastSpline = Spline;
				const FTransformGizmoTargetSet Targets = GetGizmoTargets(Editor);
				auto& Gizmo = Client.GetTransformGizmo();
				const bool bWasDragging = Gizmo.IsDragging();
				const bool bUpdated = Gizmo.Update(Targets, View, Input, Transactions);
				if (!bUpdated)
					Editor.ReportEditError("Unable to apply or restore the transform gesture.");
				if (Input.bCancel)
				{
					if (bWasDragging) return true;
					if (!Selection->GetElements().empty())
					{
						FScopedTransaction Transaction("Clear Spline Selection");
						Selection->Clear();
					}
					else bExitRequested = true;
					return true;
				}
				if (Client.GetTransformGizmo().IsHovered() || Client.GetTransformGizmo().IsDragging()) return true;
				if (Input.bFocusSelection)
				{
					FVector3 Center(0.0); uint32 Count = 0;
					for (const auto& Target : Targets.Targets) if (Target && Target->IsValid()) { Center += Target->GetTransform().Translation; ++Count; }
					if (Count > 0) Client.FocusLocation(Center / static_cast<double>(Count)); else Client.FocusActor(Spline->GetOwner());
					return true;
				}
				if (Input.bDelete) return DeleteSelectedSplinePoints(*Selection, *Spline, bShouldTransact);
				if (Input.bDuplicate) return DuplicateSelected(*Selection, *Spline, bShouldTransact);
				if (Input.bAppend) return AppendPoint(*Selection, *Spline, bShouldTransact);
				if (!Input.bRequestSelection) return false;
				const FViewportPickResult Result = Client.PickViewport(
					Editor.GetLevel(), View, Input.MousePosition, EViewportPickLayer::EditorVisualization);
				const std::optional<FViewportPickHit> Hit = Result.Status == EViewportPickStatus::Completed
					? Result.Hit : std::nullopt;
				if (!Hit || Hit->Component.Get() != Spline || !Hit->Element.IsValid())
				{
					FScopedTransaction Transaction("Clear Spline Selection");
					Selection->Clear();
					return true;
				}
				if (Input.bLeftMouseDoubleClicked && Hit->Element.Kind == EEditorSubElementKind::Segment)
				{
					const uint32 Segment = static_cast<uint32>(Hit->Element.Index);
					if (Segment < Spline->GetNumSplineSegments())
						InsertSplinePointOnSegment(*Selection, *Spline, Segment, FindSegmentT(*Spline, Segment, View, Input.MousePosition), bShouldTransact);
					return true;
				}
				FScopedTransaction SelectionTransaction("Select Spline Element");
				if (Input.bCtrl && Hit->Element.Kind == EEditorSubElementKind::Point) Selection->Toggle(Spline, Hit->Element);
				else Selection->Select(Spline, Hit->Element);
				return true;
			}

			auto ShouldExit() const -> bool override { return bExitRequested; }

			auto GetGizmoTargets(const ILevelEditor& Editor) const -> FTransformGizmoTargetSet override
			{
				FTransformGizmoTargetSet Result;
				Result.CollectionLabel = "Spline Points";
				const auto* Selection = Editor.GetElementSelection();
				auto* Spline = Cast<DSplineComponent>(Selection ? Selection->GetSelectedComponent() : nullptr);
				if (!Spline) return Result;
				const auto& Elements = Selection->GetElements();
				const FEditorSubElementSelection& Primary = Selection->GetPrimary();
				const auto AddElement = [&](FEditorSubElementSelection Element)
				{
					const auto* Point = Spline->GetSplinePoint(static_cast<uint32>(Element.Index));
					const bool bAligned = Element.Kind != EEditorSubElementKind::Point && Point
						&& Point->TangentMode == ESplineTangentMode::ManualAligned;
					FSplineElementTransformTarget Target(Spline, Element, bAligned);
					FTransformComponentOptions Options;
					Options.Identity = Target.GetIdentity();
					Options.Label = Target.GetLabel();
					Options.Capabilities = Target.GetCapabilities();
					Options.Validate = [Target](uint64) { return Target.IsValid(); };
					Options.bRecordComponentState = true;
					FComponentTransformSetter Setter = [Target](const FTransform& Value, FTransformGizmoWriteContext Context) {
						Target.SetTransform(Value, Context);
					};
					Options.GetRestoreTransform = [Target] { return Target.GetRestoreTransform(); };
					if (bAligned)
					{
						// Both callbacks belong to the same tangent binding. Refresh the value for each gesture.
						const auto OriginalOppositeTangent = std::make_shared<std::optional<FVector3>>();
						Options.GetRestoreTransform = [Target, OriginalOppositeTangent] {
							*OriginalOppositeTangent = Target.CaptureOppositeTangent();
							return Target.GetRestoreTransform();
						};
						Options.MatchesRestoreTransform = [Target, OriginalOppositeTangent](const FTransform& Initial) {
							return Target.GetRestoreTransform().Translation == Initial.Translation
								&& Target.CaptureOppositeTangent() == *OriginalOppositeTangent;
						};
						Setter = [Target, OriginalOppositeTangent](const FTransform& Value, FTransformGizmoWriteContext Context) {
							Target.SetTransform(Value, Context, *OriginalOppositeTangent);
						};
					}
					Result.AddComponentCustom(Spline, [Target] { return Target.GetTransform(); }, std::move(Setter), std::move(Options));
				};
				if (Primary.Kind == EEditorSubElementKind::ArriveTangent || Primary.Kind == EEditorSubElementKind::LeaveTangent)
					AddElement(Primary);
				else
				{
					Result.SetTransforms = &FSplineElementTransformTarget::SetPointTransforms;
					for (const FEditorSubElementSelection& Element : Elements)
						if (Element.Kind == EEditorSubElementKind::Point) AddElement(Element);
				}
				return Result;
			}
		private:
			// Non-owning; the viewport panel keeps its client alive longer than its mode manager.
			FLevelEditorViewportClient* LastClient = nullptr;
			TWeakObjectPtr<DSplineComponent> LastSpline;
			bool bExitRequested = false;


		};

		auto DrawSplineVectorInput(const char* Label, const char* Id, FVector3& Value, bool bMixed, bool bReadOnly) -> bool
		{
			MonaImGui::PropertyEdit::BeginRow(Label, bReadOnly);
			double Components[] = {Value.x, Value.y, Value.z};
			ImGui::SetNextItemWidth(-FLT_MIN);
			if (bMixed) ImGui::PushItemFlag(ImGuiItemFlags_MixedValue, true);
			const bool bCommitted = ImGui::InputScalarN(Id, ImGuiDataType_Double, Components, 3, nullptr, nullptr,
				"%.4f", ImGuiInputTextFlags_EnterReturnsTrue);
			if (bMixed) ImGui::PopItemFlag();
			MonaImGui::PropertyEdit::EndRow(bReadOnly);
			Value = FVector3(Components[0], Components[1], Components[2]);
			return bCommitted && !bReadOnly && Math::IsFinite(Value);
		}

		class FSplineDetailsCustomization final : public IDetailCustomization
		{
		public:
			auto CustomizeDetails(IDetailLayoutBuilder& Builder) -> void override
			{
				DObject* Object = Builder.GetObject();
				auto& Editor = GetLevelDetailHostContext(Builder).Editor;
				auto* Spline = Cast<DSplineComponent>(Object);
				if (!Spline) return;
				if (FProperty* SplineCurve = Spline->GetClass()->FindPropertyByName("SplineCurve")) Builder.HideProperty(SplineCurve);
				Builder.EditCategory("Spline").AddCustomRow("Spline Edit Points Segments Length Position Rotation Scale Input Key Loop Key Tangents Interpolation Automatic Clamped Aligned Broken Add Duplicate Delete Loop Reorder",
					[&Editor, Spline](FPropertyView&, const FPropertyViewContext& ViewContext) {
					auto* Elements = Editor.GetMutableElementSelection();
					if (!Elements) return false;
					ImGui::PushID(Spline);
					bool Changed = false;
					{
						MonaImGui::PropertyEdit::BeginRow("Overview", true);
						ImGui::Text("%u points  |  %u segments", Spline->GetNumSplinePoints(), Spline->GetNumSplineSegments());
						ImGui::TextDisabled("%.1f units  |  %s", Spline->GetLocalSplineLength(), Spline->IsClosedLoop() ? "Closed loop" : "Open curve");
						MonaImGui::PropertyEdit::EndRow(true);

						MonaImGui::PropertyEdit::BeginRow("Viewport", ViewContext.bReadOnly);
						if (ImGui::Button("Edit in Viewport", ImVec2(-FLT_MIN, 0.0f)) && !ViewContext.bReadOnly)
							Editor.ActivateViewportEditMode("Spline");
						if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal))
							ImGui::SetTooltip("Enter Spline mode to select, move, and insert control points.");
						MonaImGui::PropertyEdit::EndRow(ViewContext.bReadOnly);

						MonaImGui::PropertyEdit::BeginRow("Closed Loop", ViewContext.bReadOnly);
						bool bClosedLoop = Spline->IsClosedLoop();
						if (ImGui::Checkbox("##ClosedLoop", &bClosedLoop) && !ViewContext.bReadOnly)
							Changed |= CommitSplineEdit(*Spline, ViewContext.bShouldTransact, "Toggle Spline Loop", [&] {
								Spline->SetClosedLoop(bClosedLoop);
								return true;
							});
						ImGui::SameLine();
						ImGui::TextDisabled(bClosedLoop ? "Last point connects to first" : "Endpoints remain separate");
						MonaImGui::PropertyEdit::EndRow(ViewContext.bReadOnly);

						if (Spline->IsClosedLoop() && Spline->GetNumSplineSegments() > 0)
						{
							MonaImGui::PropertyEdit::BeginRow("Loop Key", ViewContext.bReadOnly);
							double LoopKey = Spline->GetSplineCurve().GetLoopKey();
							ImGui::SetNextItemWidth(-FLT_MIN);
							if (ImGui::InputDouble("##LoopKey", &LoopKey, 0.0, 0.0, "%.9g", ImGuiInputTextFlags_EnterReturnsTrue)
								&& !ViewContext.bReadOnly && LoopKey != Spline->GetSplineCurve().GetLoopKey())
							{
								Changed |= CommitSplineEdit(*Spline, ViewContext.bShouldTransact, "Edit Spline Loop Key",
									[&] { return Spline->SetClosedLoopAtPosition(LoopKey); });
							}
							if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal))
								ImGui::SetTooltip("The loop key must be greater than the last point's input key.");
							MonaImGui::PropertyEdit::EndRow(ViewContext.bReadOnly);
						}

						MonaImGui::PropertyEdit::BeginRow("Curve Actions", ViewContext.bReadOnly);
						if (ImGui::Button("Add Point", ImVec2(-FLT_MIN, 0.0f)) && !ViewContext.bReadOnly)
							Changed |= AppendPoint(*Elements, *Spline, ViewContext.bShouldTransact);
						if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal)) ImGui::SetTooltip("Append a control point after the current endpoint.");
						MonaImGui::PropertyEdit::EndRow(ViewContext.bReadOnly);
					}

					const std::vector<uint32> Selected = SplineEditorSelection::GetSelectedPointIndices(*Elements, *Spline);
					const std::string SelectionLabel = Selected.empty() ? "Selected Point"
						: Selected.size() == 1 ? std::format("Selected Point ({}/{})", Selected.front() + 1, Spline->GetNumSplinePoints())
						: std::format("Selected Points ({})", Selected.size());
					if (MonaImGui::PropertyEdit::BeginGroup("##SplineSelection", SelectionLabel.c_str()))
					{
						if (Selected.empty())
						{
							MonaImGui::PropertyEdit::BeginRow("Selection", true);
							ImGui::TextDisabled("Choose a control point in the viewport.");
							MonaImGui::PropertyEdit::EndRow(true);
							MonaImGui::PropertyEdit::EndGroup();
							ImGui::PopID();
							return Changed;
						}

						const auto Primary = Elements->GetPrimary();
						const auto PrimaryIndex = Primary.Kind == EEditorSubElementKind::Point
							? std::optional(static_cast<uint32>(Primary.Index)) : std::nullopt;

						const FVector3 Position = Spline->GetSplinePoint(Selected.front())->Position;
						const bool bMixedPosition = std::ranges::any_of(Selected, [Spline, Position](uint32 Index) {
							return Math::Length(Spline->GetSplinePoint(Index)->Position - Position) > 1e-9;
						});
						double PositionValue[3] = {Position.x, Position.y, Position.z};
						MonaImGui::PropertyEdit::BeginRow(bMixedPosition ? "Position (Multiple Values)" : "Position", ViewContext.bReadOnly);
						ImGui::SetNextItemWidth(-FLT_MIN);
						if (bMixedPosition) ImGui::PushItemFlag(ImGuiItemFlags_MixedValue, true);
						const bool bPositionCommitted = ImGui::InputScalarN("##SplinePointPosition", ImGuiDataType_Double,
							PositionValue, 3, nullptr, nullptr, "%.3f", ImGuiInputTextFlags_EnterReturnsTrue);
						if (bMixedPosition) ImGui::PopItemFlag();
						MonaImGui::PropertyEdit::EndRow(ViewContext.bReadOnly);
						if (bPositionCommitted && !ViewContext.bReadOnly)
						{
							const FVector3 Delta = FVector3(PositionValue[0], PositionValue[1], PositionValue[2]) - Position;
							Changed |= EditSelectedPoints(*Elements, *Spline, ViewContext.bShouldTransact, "Edit Spline Point Position",
								[Delta](uint32, FSplinePoint& Point) { Point.Position += Delta; return Math::Length(Delta) > 1e-12; });
						}
						const auto* FirstPoint = Spline->GetSplinePoint(Selected.front());
						const FQuat FirstRotation = FirstPoint->Rotation;
						const FVector3 FirstScale = FirstPoint->Scale;
						FVector3 RotationDegrees = Math::QuaternionToEulerDegrees(FirstRotation);
						const bool bMixedRotation = std::ranges::any_of(Selected, [Spline, FirstRotation](uint32 Index) {
							return !Math::AreRotationsEquivalent(FirstRotation, Spline->GetSplinePoint(Index)->Rotation);
						});
						if (DrawSplineVectorInput("Rotation (Degrees)", "##SplinePointRotation", RotationDegrees, bMixedRotation, ViewContext.bReadOnly))
						{
							const FQuat Rotation = Math::MakeQuaternionFromEulerDegrees(RotationDegrees);
							Changed |= EditSelectedPoints(*Elements, *Spline, ViewContext.bShouldTransact, "Edit Spline Point Rotation",
								[Rotation](uint32, FSplinePoint& Point) {
									if (Math::AreRotationsEquivalent(Point.Rotation, Rotation)) return false;
									Point.Rotation = glm::dot(Point.Rotation, Rotation) < 0.0 ? -Rotation : Rotation;
									return true;
								});
						}

						FVector3 Scale = FirstScale;
						const bool bMixedScale = std::ranges::any_of(Selected, [Spline, FirstScale](uint32 Index) {
							return Spline->GetSplinePoint(Index)->Scale != FirstScale;
						});
						if (DrawSplineVectorInput("Scale", "##SplinePointScale", Scale, bMixedScale, ViewContext.bReadOnly))
						{
							Changed |= EditSelectedPoints(*Elements, *Spline, ViewContext.bShouldTransact, "Edit Spline Point Scale",
								[Scale](uint32, FSplinePoint& Point) { Point.Scale = Scale; return true; });
						}

						if (Selected.size() == 1)
						{
							const FSplinePoint* SelectedPoint = Spline->GetSplinePoint(Selected.front());
							double Key = SelectedPoint->InputKey;
							MonaImGui::PropertyEdit::BeginRow("Input Key", ViewContext.bReadOnly);
							ImGui::SetNextItemWidth(-FLT_MIN);
							const bool bKeyCommitted = ImGui::InputDouble("##SplinePointKey", &Key, 0.0, 0.0, "%.9g", ImGuiInputTextFlags_EnterReturnsTrue);
							if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal))
								ImGui::SetTooltip("Point keys must be strictly increasing and stay before the loop key override.");
							MonaImGui::PropertyEdit::EndRow(ViewContext.bReadOnly);
							if (bKeyCommitted && !ViewContext.bReadOnly && Key != SelectedPoint->InputKey
								&& Spline->GetSplineCurve().IsValidPointKey(Selected.front(), Key))
							{
								Changed |= EditSelectedPoints(*Elements, *Spline, ViewContext.bShouldTransact, "Edit Spline Point Key",
									[Key](uint32, FSplinePoint& Point) { Point.InputKey = Key; return true; });
								SelectedPoint = Spline->GetSplinePoint(Selected.front());
							}

							if (SelectedPoint->TangentMode == ESplineTangentMode::ManualAligned || SelectedPoint->TangentMode == ESplineTangentMode::ManualBroken)
							{
								for (const auto& [Label, bArrive] : {std::pair{"Arrive Tangent", true}, {"Leave Tangent", false}})
								{
									const FVector3 Value = bArrive ? SelectedPoint->ArriveTangent : SelectedPoint->LeaveTangent;
									double Components[3] = {Value.x, Value.y, Value.z};
									MonaImGui::PropertyEdit::BeginRow(Label, ViewContext.bReadOnly);
									ImGui::SetNextItemWidth(-FLT_MIN);
									const bool bTangentCommitted = ImGui::InputScalarN(bArrive ? "##ArriveTangent" : "##LeaveTangent", ImGuiDataType_Double,
										Components, 3, nullptr, nullptr, "%.3f", ImGuiInputTextFlags_EnterReturnsTrue);
									MonaImGui::PropertyEdit::EndRow(ViewContext.bReadOnly);
									if (bTangentCommitted && !ViewContext.bReadOnly)
									{
										const FVector3 NewValue(Components[0], Components[1], Components[2]);
										Changed |= EditSelectedPoints(*Elements, *Spline, ViewContext.bShouldTransact, "Edit Spline Tangent",
											[bArrive, NewValue](uint32, FSplinePoint& Point) {
												if (bArrive) Point.ArriveTangent = NewValue; else Point.LeaveTangent = NewValue;
												if (Point.TangentMode == ESplineTangentMode::ManualAligned) Point.ArriveTangent = Point.LeaveTangent = NewValue;
												return true;
											});
									}
								}
							}
						}

						const ESplineSegmentInterpolation Interpolation = Spline->GetSplinePoint(Selected.front())->OutgoingInterpolation;
						const bool bMixedInterpolation = std::ranges::any_of(Selected, [Spline, Interpolation](uint32 Index) {
							return Spline->GetSplinePoint(Index)->OutgoingInterpolation != Interpolation;
						});
						MonaImGui::PropertyEdit::BeginRow("Interpolation", ViewContext.bReadOnly);
						const char* InterpolationPreview = bMixedInterpolation ? "Multiple Values"
							: Interpolation == ESplineSegmentInterpolation::Linear ? "Linear"
							: Interpolation == ESplineSegmentInterpolation::Constant ? "Constant" : "Cubic";
						if (ImGui::BeginCombo("##Interpolation", InterpolationPreview))
						{
							for (const auto& [Label, Value] : {std::pair{"Linear", ESplineSegmentInterpolation::Linear}, std::pair{"Cubic", ESplineSegmentInterpolation::Cubic}, std::pair{"Constant", ESplineSegmentInterpolation::Constant}})
								if (ImGui::Selectable(Label, !bMixedInterpolation && Value == Interpolation) && !ViewContext.bReadOnly)
									Changed |= EditSelectedPoints(*Elements, *Spline, ViewContext.bShouldTransact, "Set Spline Interpolation",
										[Value](uint32, FSplinePoint& Point) { if (Point.OutgoingInterpolation == Value) return false; Point.OutgoingInterpolation = Value; return true; });
							ImGui::EndCombo();
						}
						MonaImGui::PropertyEdit::EndRow(ViewContext.bReadOnly);

						const ESplineTangentMode TangentMode = Spline->GetSplinePoint(Selected.front())->TangentMode;
						const bool bMixedTangentMode = std::ranges::any_of(Selected, [Spline, TangentMode](uint32 Index) {
							return Spline->GetSplinePoint(Index)->TangentMode != TangentMode;
						});
						MonaImGui::PropertyEdit::BeginRow("Tangent Mode", ViewContext.bReadOnly);
						const char* TangentPreview = bMixedTangentMode ? "Multiple Values"
							: TangentMode == ESplineTangentMode::Automatic ? "Automatic"
							: TangentMode == ESplineTangentMode::AutomaticClamped ? "Automatic Clamped"
							: TangentMode == ESplineTangentMode::ManualAligned ? "Manual Aligned" : "Manual Broken";
						if (ImGui::BeginCombo("##TangentMode", TangentPreview))
						{
							for (const auto& [Label, Mode] : {std::pair{"Automatic", ESplineTangentMode::Automatic}, {"Clamped", ESplineTangentMode::AutomaticClamped},
								{"Manual Aligned", ESplineTangentMode::ManualAligned}, {"Manual Broken", ESplineTangentMode::ManualBroken}})
							{
								if (ImGui::Selectable(Label, !bMixedTangentMode && Mode == TangentMode) && !ViewContext.bReadOnly)
									Changed |= SetSelectedSplineTangentMode(Editor, *Spline, ViewContext.bShouldTransact, Mode);
							}
							ImGui::EndCombo();
						}
						MonaImGui::PropertyEdit::EndRow(ViewContext.bReadOnly);

						MonaImGui::PropertyEdit::BeginRow("Order", ViewContext.bReadOnly);
						const bool bCanMoveUp = PrimaryIndex && *PrimaryIndex > 0;
						ImGui::BeginDisabled(!bCanMoveUp);
						if (ImGui::Button("Earlier") && !ViewContext.bReadOnly)
							Changed |= CommitSplineEdit(*Spline, ViewContext.bShouldTransact, "Reorder Spline Point", [&] { return Spline->MoveSplinePoint(*PrimaryIndex, *PrimaryIndex - 1); });
						ImGui::EndDisabled();
						ImGui::SameLine();
						const bool bCanMoveDown = PrimaryIndex && *PrimaryIndex + 1 < Spline->GetNumSplinePoints();
						ImGui::BeginDisabled(!bCanMoveDown);
						if (ImGui::Button("Later") && !ViewContext.bReadOnly)
							Changed |= CommitSplineEdit(*Spline, ViewContext.bShouldTransact, "Reorder Spline Point", [&] { return Spline->MoveSplinePoint(*PrimaryIndex, *PrimaryIndex + 1); });
						ImGui::EndDisabled();
						MonaImGui::PropertyEdit::EndRow(ViewContext.bReadOnly);

						MonaImGui::PropertyEdit::BeginRow("Point Actions", ViewContext.bReadOnly);
						if (ImGui::Button("Duplicate") && !ViewContext.bReadOnly && PrimaryIndex)
							Changed |= DuplicateSelected(*Elements, *Spline, ViewContext.bShouldTransact);
						ImGui::SameLine();
						ImGui::PushStyleColor(ImGuiCol_Text, MonaImGui::GetThemeColor(MonaImGui::EUIThemeColor::Error));
						ImGui::BeginDisabled(Selected.size() == Spline->GetNumSplinePoints());
						if (ImGui::Button("Delete") && !ViewContext.bReadOnly)
							Changed |= DeleteSelectedSplinePoints(*Elements, *Spline, ViewContext.bShouldTransact);
						ImGui::EndDisabled();
						ImGui::PopStyleColor();
						MonaImGui::PropertyEdit::EndRow(ViewContext.bReadOnly);
						MonaImGui::PropertyEdit::EndGroup();
					}
					ImGui::PopID();
					return Changed;
					});
			}
		};

		class FSplineMeshActorDetailsCustomization final : public IDetailCustomization
		{
		public:
			auto CustomizeDetails(IDetailLayoutBuilder& Builder) -> void override
			{
				DObject* Object = Builder.GetObject();
				auto& Editor = GetLevelDetailHostContext(Builder).Editor;
				auto* Actor = Cast<ASplineMeshActor>(Object);
				if (!Actor) return;
				Builder.EditCategory("Diagnostics").AddCustomRow("Spline Path Generated Segments Diagnostics Edit",
					[Actor = TWeakObjectPtr<ASplineMeshActor>(Actor), &Editor](
						FPropertyView&, const FPropertyViewContext& ViewContext) {
						auto* Resolved = Actor.Get();
						if (!Resolved) return false;
						MonaImGui::PropertyEdit::BeginRow("Path Output", ViewContext.bReadOnly);
						ImGui::Text("%zu generated segment(s)",
							Resolved->FindComponentsByClass<DSplineMeshComponent>().size());
						if (!Resolved->GetConstructionError().empty())
							ImGui::TextColored(MonaImGui::GetThemeColor(MonaImGui::EUIThemeColor::Error),
								"%s", Resolved->GetConstructionError().c_str());
						if (ImGui::Button("Edit Spline") && !ViewContext.bReadOnly)
						{
							if (auto* Selection = Editor.GetMutableSelectionSet())
							{
								Selection->SelectComponent(Resolved->GetSplineComponent());
								Editor.ActivateViewportEditMode("Spline");
							}
						}
						MonaImGui::PropertyEdit::EndRow(ViewContext.bReadOnly);
						return false;
					});
			}
		};
	} // namespace

	auto SetSelectedSplineTangentMode(ILevelEditor& Editor, DSplineComponent& Spline,
		bool bShouldTransact, ESplineTangentMode Mode) -> bool
	{
		const auto* BeforeCancel = Editor.GetElementSelection();
		if (!BeforeCancel) return false;
		const auto Indices = SplineEditorSelection::GetSelectedPointIndices(*BeforeCancel, Spline);
		if (std::ranges::none_of(Indices, [&](uint32 Index) {
			const auto* Point = Spline.GetSplinePoint(Index);
			return Point && NeedsTangentModeEdit(*Point, Mode);
		})) return false;
		if (!Editor.CancelViewportTransform() || GUndo) return false;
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

	auto SplitSplineSegment(DSplineComponent& Spline, uint32 SegmentIndex, double T) -> bool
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
		FSplinePoint Inserted(Sample.Position);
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

	auto CreateSplineComponentVisualizer() -> std::shared_ptr<IComponentEditorVisualizer> { return std::make_shared<FSplineComponentVisualizer>(); }
	auto CreateSplineDetailsCustomization() -> std::shared_ptr<IDetailCustomization> { return std::make_shared<FSplineDetailsCustomization>(); }
	auto CreateSplineMeshActorDetailsCustomization() -> std::shared_ptr<IDetailCustomization> { return std::make_shared<FSplineMeshActorDetailsCustomization>(); }
	auto RegisterSplineViewportEditMode(
		) -> FLevelViewportEditModeHandle
	{
		return FLevelViewportEditModeRegistry::Get().Register({
			.Id = "Spline", .DisplayName = "Spline", .Priority = 100,
			.CanActivate = [](const ILevelEditor& Editor) {
				const auto* Selection = Editor.GetElementSelection();
				return !Editor.IsReadOnly() && Selection && Cast<DSplineComponent>(Selection->GetSelectedComponent()) != nullptr;
			},
			.Factory = [] { return std::make_unique<FSplineViewportEditMode>(); },
		});
	}
} // namespace Durin::LevelEditor
