#include "Customizations/SplineEditorCustomizations.h"
#include "Containers/ArrayView.h"
#include "Customizations/SplineEditorOperations.h"
#include "ComponentElementSelection.h"
#include "ILevelEditor.h"
#include "DObject/Class.h"
#include "Engine/Actor.h"
#include "Math/Operations.h"
#include "EditorStyle.h"
#include "SceneViewProjection.h"
#include "Viewport/LevelEditorViewportInput.h"
#include "Viewport/TransformGizmo.h"
#include "Viewport/TransformGizmoFrameMapping.h"
#include "LevelEditorSelectionSet.h"

namespace Durin::LevelEditor
{
	namespace
	{
		constexpr double HandleScale = 1.0 / 3.0;

		auto LocalToWorld(const DSplineComponent& Spline, const FVector3& Position) -> FVector3
		{
			return FVector3(Spline.GetComponentToWorldMatrix() * FVector4(Position, 1.0));
		}

		auto WorldToLocal(const DSplineComponent& Spline, const FVector3& Position) -> FVector3
		{
			return FVector3(Math::Inverse(Spline.GetComponentToWorldMatrix()) * FVector4(Position, 1.0));
		}

		auto IsSelected(TConstArrayView<FEditorSubElementSelection> Selection, const FEditorSubElementSelection& Element) -> bool
		{
			return std::ranges::contains(Selection, Element);
		}

		auto GetHandleScale(const DSplineComponent& Spline, uint32 PointIndex, bool bArrive) -> double
		{
			if (bArrive && PointIndex == 0 && !Spline.IsClosedLoop()) return HandleScale;
			const uint32 Segment = bArrive
				? (PointIndex == 0 ? Spline.GetNumSplineSegments() - 1 : PointIndex - 1) : PointIndex;
			return HandleScale * GetKeySpan(Spline, Segment);
		}

		class FSplineElementTransform
		{
		public:
			FSplineElementTransform(DSplineComponent& InSpline, FEditorSubElementSelection InElement)
				: Spline(InSpline), Element(InElement) {}
			auto GetLocalTransform() const -> FTransform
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
			auto GetTransform() const -> FTransform
			{
				FTransform Result;
				const FSplinePoint* Point = ResolvePoint();
				if (!Point) return Result;
				const uint32 Index = static_cast<uint32>(Element.Index);
				FVector3 LocalPosition = Point->Position;
				if (Element.Kind == EEditorSubElementKind::ArriveTangent) LocalPosition -= Point->ArriveTangent * GetHandleScale(Spline, Index, true);
				if (Element.Kind == EEditorSubElementKind::LeaveTangent) LocalPosition += Point->LeaveTangent * GetHandleScale(Spline, Index, false);
				Result.Translation = LocalToWorld(Spline, LocalPosition);
				if (Element.Kind == EEditorSubElementKind::Point)
				{
					Result.Rotation = Spline.GetWorldRotation() * Point->Rotation;
					Result.Scale3D = Point->Scale;
				}
				return Result;
			}

			struct FPointEdit
			{
				uint32 Index;
				FSplinePoint Point;
			};

			auto MakePointEdit(const FTransform& Transform, bool bLocal = false,
				const std::optional<FVector3>& OriginalOppositeTangent = {}) const -> std::optional<FPointEdit>
			{
				const FSplinePoint* Existing = ResolvePoint();
				if (!Existing) return std::nullopt;
				const uint32 Index = static_cast<uint32>(Element.Index);
				FSplinePoint Point = *Existing;
				if (Element.Kind == EEditorSubElementKind::Point)
				{
					if (bLocal)
					{
						Point.Position = Transform.Translation;
						Point.Rotation = Transform.Rotation;
						Point.Scale = Transform.Scale3D;
					}
					else
					{
						Point.Position = WorldToLocal(Spline, Transform.Translation);
						Point.Rotation = glm::inverse(Spline.GetWorldRotation()) * Transform.Rotation;
						Point.Scale = Transform.Scale3D;
					}
				}
				else
				{
					const bool bArrive = Element.Kind == EEditorSubElementKind::ArriveTangent;
					auto& Tangent = bArrive ? Point.ArriveTangent : Point.LeaveTangent;
					auto& Opposite = bArrive ? Point.LeaveTangent : Point.ArriveTangent;
					if (bLocal)
						Tangent = Transform.Translation;
					else
					{
						const FVector3 LocalPosition = WorldToLocal(Spline, Transform.Translation);
						Tangent = (bArrive ? Point.Position - LocalPosition : LocalPosition - Point.Position)
							/ GetHandleScale(Spline, Index, bArrive);
					}
					if (Point.TangentMode == ESplineTangentMode::ManualAligned)
						Opposite = bLocal ? OriginalOppositeTangent.value_or(Tangent) : Tangent;
				}
				return FPointEdit{Index, std::move(Point)};
			}
		private:
			auto ResolvePoint() const -> const FSplinePoint*
			{
				return Spline.GetSplinePoint(static_cast<uint32>(Element.Index));
			}
			DSplineComponent& Spline;
			FEditorSubElementSelection Element;
		};

		auto DrawSplineAttributeSamples(DSplineComponent& Spline, const FSplineEvaluationSegment& Segment,
			AActor* Actor, const FEditorVisualStyle& Style, FEditorVisualizationCollector& Collector) -> void
		{
			constexpr double AxisLength = 0.4;
			for (double T : {0.25, 0.5, 0.75})
			{
				const double Key = std::lerp(Segment.StartKey, Segment.EndKey, T);
				const FTransform Frame = Spline.GetTransformAtSplineInputKey(Key, ESplineCoordinateSpace::World, true);
				const FVector3 Right = Frame.Rotation * FVector3(0.0, Frame.Scale3D.y * AxisLength, 0.0);
				const FVector3 Up = Frame.Rotation * FVector3(0.0, 0.0, Frame.Scale3D.z * AxisLength);
				Collector.AddLine({.Start = Frame.Translation - Right, .End = Frame.Translation + Right,
					.Color = Style.AxisY, .Actor = Actor, .Component = &Spline, .bHitTest = false});
				Collector.AddLine({.Start = Frame.Translation, .End = Frame.Translation + Up,
					.Color = Style.AxisZ, .Actor = Actor, .Component = &Spline, .bHitTest = false});
			}
		}

		template<typename F>
		auto FindSegmentT(const DSplineComponent& Spline, uint32 SegmentIndex, F&& DistanceSquared) -> double
		{
			double BestT = 0.5;
			double BestDistance = std::numeric_limits<double>::max();
			for (uint32 Step = 0; Step <= 64; ++Step)
			{
				const double T = static_cast<double>(Step) / 64.0;
				const double Distance = DistanceSquared(Spline.GetSampleAtParameter({SegmentIndex, T}, ESplineCoordinateSpace::World).Position);
				if (Distance < BestDistance) { BestDistance = Distance; BestT = T; }
			}
			return std::clamp(BestT, 1.0 / 64.0, 63.0 / 64.0);
		}

		// A segment outside the open curve means extend that end.
		auto AltDragSegment(const DSplineComponent& Spline, int32 Index, const FVector3& Direction) -> int32
		{
			const int32 Count = static_cast<int32>(Spline.GetNumSplinePoints());
			if (Count == 1) return 0;
			const auto Position = LocalToWorld(Spline, Spline.GetSplinePoint(Index)->Position);
			constexpr double Cos60 = 0.5;
			const auto Alignment = [&](int32 Neighbor) {
				const auto Chord = LocalToWorld(Spline, Spline.GetSplinePoint(Neighbor)->Position) - Position;
				const double Length = Math::Length(Chord);
				return Length > SmallNumber ? Math::Dot(Direction, Chord) / Length : Cos60;
			};
			if (!Spline.IsClosedLoop() && Index == 0) return Alignment(1) > Cos60 ? 0 : -1;
			if (!Spline.IsClosedLoop() && Index == Count - 1) return Alignment(Index - 1) > Cos60 ? Index - 1 : Index;
			const int32 Previous = (Index + Count - 1) % Count;
			return Alignment(Previous) > Alignment((Index + 1) % Count) ? Previous : Index;
		}

		class FSplineDrag final : public IComponentVisualizerDrag
		{
		public:
			FSplineDrag(FComponentElementSelection& InSelection, const FTransform& Frame, bool bAlt)
				: Selection(InSelection), Component(Cast<DSplineComponent>(Selection.GetSelectedComponent())), bInsert(bAlt)
			{
				Capture(Frame);
			}

			bool IsValid() const override
			{
				return Component.IsValid() && Selection.GetSelectedComponent() == Component.Get()
					&& Selection.GetRevision() == SelectionRevision;
			}

			void Apply(const FTransform& Proposed) override
			{
				auto& Spline = *Component.Get();
				if (bInsert)
				{
					const auto Delta = Proposed.Translation - Reference.Translation;
					const double Length = Math::Length(Delta);
					if (Length <= SmallNumber) return;
					InsertPoint(Spline, Proposed, Delta / Length);
					bInsert = false;
					Capture(Proposed);
					return;
				}
				const FFrameMapping Mapping(Proposed, Reference);
				// At zero delta use authored coordinates to avoid a world-space round trip.
				const bool bAtOrigin = SameTransform(Proposed, Reference);
				std::vector<FSplineElementTransform::FPointEdit> Edits;
				for (const auto& Point : Points)
				{
					FTransform World;
					if (!Mapping.ToWorld(Point.Relative, World))
						throw std::runtime_error("Unable to represent the spline point transform.");
					const FSplineElementTransform Target(Spline, Point.Element);
					if (!bAtOrigin && SameTransform(World, Target.GetTransform())) continue;
					auto Edit = Target.MakePointEdit(bAtOrigin ? Point.Local : World, bAtOrigin, OppositeTangent);
					if (Edit && Edit->Point != *Spline.GetSplinePoint(Edit->Index)) Edits.push_back(std::move(*Edit));
				}
				if (Edits.empty()) return;
				if (GUndo && !Spline.IsTemplateObject()) Spline.SetFlags(EObjectFlags::Transactional);
				const bool bRecorded = Spline.Modify();
				if ((GUndo && !bRecorded) || !IsValid())
					throw std::runtime_error("The spline drag changed while recording its edit.");
				for (auto& [Index, Point] : Edits)
					if (!Spline.SetSplinePoint(Index, std::move(Point), /*bUpdateSpline=*/false))
						throw std::runtime_error("Unable to apply the spline point edit.");
				Spline.UpdateSpline(ESplineChangeFlags::Geometry | ESplineChangeFlags::Build);
			}

		private:
			struct FPoint
			{
				FEditorSubElementSelection Element;
				FTransform Relative;
				FTransform Local;
			};
			std::optional<FVector3> OppositeTangent;
			void Capture(const FTransform& Frame)
			{
				Reference = Frame;
				auto Basis = Frame;
				Basis.Scale3D = FVector3(1.0);
				const auto& Elements = Selection.GetElements();
				SelectionRevision = Selection.GetRevision();
				Points.clear();
				OppositeTangent.reset();
				if (!Component.IsValid() || Elements.empty()) throw std::runtime_error("Missing spline selection.");
				const auto& Primary = Elements.back();
				for (const auto& Element : Elements)
				{
					if (Primary.Kind == EEditorSubElementKind::Point ? Element.Kind != Primary.Kind : Element != Primary) continue;
					const FSplineElementTransform Target(*Component.Get(), Element);
					Points.push_back({Element, FTransform::MakeRelative(Target.GetTransform(), Basis), Target.GetLocalTransform()});
					if (Element.Kind != EEditorSubElementKind::Point) OppositeTangent = Target.CaptureOppositeTangent();
				}
			}
			void InsertPoint(DSplineComponent& Spline, const FTransform& Proposed, const FVector3& Direction)
			{
				const int32 Index = Selection.GetPrimary().Index;
				const int32 Segment = AltDragSegment(Spline, Index, Direction);
				const uint32 InsertIndex = static_cast<uint32>(Segment + 1);
				const auto Position = WorldToLocal(Spline, Proposed.Translation);
				if (!Spline.IsTemplateObject()) Spline.SetFlags(EObjectFlags::Transactional);
				if (!Spline.Modify(false)) throw std::runtime_error("Unable to record the spline before insertion.");
				Selection.Modify();
				if (Segment >= 0 && Segment < static_cast<int32>(Spline.GetNumSplineSegments()))
				{
					const double T = FindSegmentT(Spline, Segment, [&](const FVector3& Sample) {
						return Math::LengthSquared(Sample - Proposed.Translation);
					});
					if (!SplitSplineSegment(Spline, Segment, T, Position)) throw std::runtime_error("Unable to split the spline segment.");
				}
				else
				{
					FSplinePoint Point = *Spline.GetSplinePoint(Index);
					Point.Position = Position;
					Point.InputKey = FSplinePoint::AutoInputKey;
					if (!Spline.InsertSplinePoint(InsertIndex, Point)) throw std::runtime_error("Unable to extend the spline.");
				}
				Selection.Select(&Spline, SplineElement(EEditorSubElementKind::Point, InsertIndex));
			}

			FComponentElementSelection& Selection;
			TWeakObjectPtr<DSplineComponent> Component;
			bool bInsert;
			FTransform Reference;
			uint64 SelectionRevision = 0;
			std::vector<FPoint> Points;
		};

		class FSplineComponentVisualizer final : public IComponentEditorVisualizer, public IComponentVisualizerInteraction
		{
		public:
			auto GetInteraction() const -> const IComponentVisualizerInteraction* override { return this; }

			auto IsElementValid(const DActorComponent& Component, const FEditorSubElementSelection& Element) const -> bool override
			{
				const auto* Spline = Cast<DSplineComponent>(&Component);
				return Spline && IsValidSplineElement(*Spline, Element);
			}

			void HandleElementClick(ILevelEditor& Editor, DActorComponent& Component,
				const FEditorSubElementSelection& Element, const FSceneView& View, const FLevelEditorViewportInput& Input) const override
			{
				auto* Spline = Cast<DSplineComponent>(&Component);
				auto* Elements = Editor.GetMutableElementSelection();
				auto* Selection = Editor.GetMutableSelectionSet();
				if (!Spline || !Elements || !Selection || Editor.IsReadOnly() || !IsValidSplineElement(*Spline, Element)) return;
				if (Input.bLeftMouseDoubleClicked && Element.Kind == EEditorSubElementKind::Segment)
				{
					const uint32 Segment = static_cast<uint32>(Element.Index);
					if (Selection->GetPrimarySelectedActor() != Spline->GetOwner()) Selection->SelectActor(Spline->GetOwner());
					const double T = FindSegmentT(*Spline, Segment, [&](const FVector3& Position) {
						FVector2f Screen;
						return SceneViewProjection::ProjectWorldToViewport(View, Position, Screen)
							? Math::LengthSquared(Screen - Input.MousePosition) : std::numeric_limits<float>::max();
					});
					InsertSplinePointOnSegment(*Elements, *Spline, Segment, T, true);
					return;
				}
				FScopedTransaction Transaction("Select Spline Element");
				if (Selection->GetPrimarySelectedActor() != Spline->GetOwner()) Selection->SelectActor(Spline->GetOwner());
				if (Input.bCtrl && Element.Kind == EEditorSubElementKind::Point) Elements->Toggle(Spline, Element);
				else Elements->Select(Spline, Element);
			}

			std::optional<FTransform> GetWidgetTransform(const ILevelEditor& Editor) const override
			{
				const auto* Selection = Editor.GetElementSelection();
				auto* Spline = Cast<DSplineComponent>(Selection ? Selection->GetSelectedComponent() : nullptr);
				if (!Spline) return {};
				const auto& Elements = Selection->GetElements();
				if (Elements.empty()) return {};
				const auto& Primary = Elements.back();
				if (Primary.Kind == EEditorSubElementKind::ArriveTangent || Primary.Kind == EEditorSubElementKind::LeaveTangent)
					return FSplineElementTransform(*Spline, Primary).GetTransform();
				if (Primary.Kind != EEditorSubElementKind::Point) return {};
				FTransform Frame;
				FVector3 Center(0.0);
				size_t Count = 0;
				const FSplinePoint* LastPoint = nullptr;
				for (const auto& Element : Elements)
				{
					if (Element.Kind != EEditorSubElementKind::Point) continue;
					const auto* Point = Spline->GetSplinePoint(static_cast<uint32>(Element.Index));
					if (!Point) return {};
					Center += Point->Position;
					LastPoint = Point;
					++Count;
				}
				if (!LastPoint) return {};
				Frame.Rotation = Spline->GetWorldRotation() * LastPoint->Rotation;
				Frame.Translation = LocalToWorld(*Spline, Center / static_cast<double>(Count));
				return Frame;
			}

			bool CanUseWidgetMode(const ILevelEditor& Editor, ETransformGizmoMode Mode, bool bAlt) const override
			{
				const auto* Selection = Editor.GetElementSelection();
				if (!Selection) return false;
				const auto& Elements = Selection->GetElements();
				if (Elements.empty()) return false;
				const bool bPoint = Elements.back().Kind == EEditorSubElementKind::Point;
				if (bAlt) return bPoint && Mode == ETransformGizmoMode::Translate && Elements.size() == 1;
				return bPoint || Mode == ETransformGizmoMode::Translate;
			}

			std::unique_ptr<IComponentVisualizerDrag> BeginDrag(ILevelEditor& Editor, const FTransform& Frame, bool bAlt) const override
			{
				return std::make_unique<FSplineDrag>(*Editor.GetMutableElementSelection(), Frame, bAlt);
			}

			auto HandleCommand(ILevelEditor& Editor, EVisualizerCommand Command) const -> bool override
			{
				auto* Selection = Editor.GetMutableElementSelection();
				auto* Spline = Cast<DSplineComponent>(Selection ? Selection->GetSelectedComponent() : nullptr);
				if (!Spline || (Command != EVisualizerCommand::Insert && Selection->GetElements().empty())) return false;
				switch (Command)
				{
				case EVisualizerCommand::Insert: AppendPoint(*Selection, *Spline, true); break;
				case EVisualizerCommand::Duplicate: DuplicateSelected(*Selection, *Spline, true); break;
				case EVisualizerCommand::Delete: DeleteSelectedSplinePoints(*Selection, *Spline, true); break;
				}
				return true;
			}

			auto DrawVisualization(DActorComponent* Component, const FEditorVisualizationContext& Context,
				FEditorVisualizationCollector& Collector) const -> void override
			{
				auto* Spline = Cast<DSplineComponent>(Component);
				AActor* Actor = Spline ? Spline->GetOwner() : nullptr;
				if (!Spline || !Actor) return;
				const auto& Style = FEditorStyle::Get().GetVisuals();
				const FVector4f CurveColor = Context.bSelected ? Style.SelectionPrimary : Style.ViewportText;
				const FVector4f HoverColor = Style.Info;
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
						DrawSplineAttributeSamples(*Spline, Segment, Actor, Style, Collector);
				}
				for (uint32 PointIndex = 0; PointIndex < Spline->GetNumSplinePoints(); ++PointIndex)
				{
					const FSplinePoint* Point = Spline->GetSplinePoint(PointIndex);
					if (!Point) continue;
					const auto PointElement = SplineElement(EEditorSubElementKind::Point, PointIndex);
					const FVector4f PointColor = IsSelected(Context.SelectedSubElements, PointElement)
						? Style.SelectionPrimary : Style.Success;
					const FVector3 WorldPoint = LocalToWorld(*Spline, Point->Position);
					FEditorVisualizationBox PointBox{WorldPoint, PointColor, 12.0f, 5.0f, 80, Actor, Spline, true, HoverColor};
					PointBox.Element = PointElement;
					Collector.AddBox(PointBox);
					if (!Context.bSelected || (Point->TangentMode != ESplineTangentMode::ManualAligned && Point->TangentMode != ESplineTangentMode::ManualBroken)) continue;
					const FVector3 Arrive = LocalToWorld(*Spline, Point->Position - Point->ArriveTangent * GetHandleScale(*Spline, PointIndex, true));
					const FVector3 Leave = LocalToWorld(*Spline, Point->Position + Point->LeaveTangent * GetHandleScale(*Spline, PointIndex, false));
					for (const auto& [Handle, Kind] : {std::pair{Arrive, EEditorSubElementKind::ArriveTangent}, std::pair{Leave, EEditorSubElementKind::LeaveTangent}})
					{
						FEditorVisualizationLine Stem{WorldPoint, Handle, Style.Info, 1.5f, 6.0f, 40, Actor, Spline};
						Stem.Element = SplineElement(Kind, PointIndex);
						Collector.AddLine(Stem);
						FEditorVisualizationBox HandleBox{Handle, Stem.Color, 9.0f, 4.0f, 90, Actor, Spline, true,
							Style.SelectionPrimary};
						HandleBox.Element = Stem.Element;
						Collector.AddBox(HandleBox);
					}
				}
			}
		};
	} // namespace

	auto CreateSplineComponentVisualizer() -> std::shared_ptr<IComponentEditorVisualizer> { return std::make_shared<FSplineComponentVisualizer>(); }
} // namespace Durin::LevelEditor
