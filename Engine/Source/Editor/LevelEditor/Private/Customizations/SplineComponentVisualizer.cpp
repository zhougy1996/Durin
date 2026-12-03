#include "Customizations/SplineEditorCustomizations.h"
#include "Customizations/SplineEditorOperations.h"
#include "Customizations/SplineEditorSelection.h"
#include "ILevelEditor.h"
#include "DObject/Class.h"
#include "Engine/Actor.h"
#include "Math/Operations.h"
#include "MonaImGui.h"
#include "SceneViewProjection.h"
#include "Viewport/LevelEditorViewportInput.h"
#include "Viewport/TransformGizmoTypes.h"
#include "Viewport/TransformGizmoFrameMapping.h"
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

		auto GetHandleScale(const DSplineComponent& Spline, uint32 PointIndex, bool bArrive) -> double
		{
			if (bArrive && PointIndex == 0 && !Spline.IsClosedLoop()) return HandleScale;
			const uint32 Segment = bArrive
				? (PointIndex == 0 ? Spline.GetNumSplineSegments() - 1 : PointIndex - 1) : PointIndex;
			return HandleScale * GetKeySpan(Spline, Segment);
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

		auto MakeSplineGizmoTargets(const FComponentElementSelection* Selection) -> FTransformGizmoTargetSet
		{
			FTransformGizmoTargetSet Result;
			Result.CollectionLabel = "Spline Points";
			auto* Spline = Cast<DSplineComponent>(Selection ? Selection->GetSelectedComponent() : nullptr);
			if (!Spline) return Result;
			const auto& Elements = Selection->GetElements();
			const FEditorSubElementSelection& Primary = Selection->GetPrimary();
			Result.bSupportsAltTranslation = Elements.size() == 1 && Primary.Kind == EEditorSubElementKind::Point;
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

		class FSplineDrag
		{
		public:
			FSplineDrag(FComponentElementSelection& InSelection, const FTransformGizmoTargetSet& Targets,
				const FTransform& Frame, bool bAlt)
				: Selection(InSelection), Component(Cast<DSplineComponent>(Selection.GetSelectedComponent())), bInsert(bAlt)
			{
				CurrentFrame = Frame;
				Capture(Targets, Frame);
			}

			bool MatchesSelection(const FTransformGizmoTargetSet& Targets) const
			{
				if (!Component.IsValid() || Selection.GetSelectedComponent() != Component.Get()
					|| Selection.GetPrimary() != Primary || Selection.GetElements() != Elements
					|| Targets.Targets.size() != Points.size()) return false;
				return std::ranges::equal(Points, Targets.Targets, [](const auto& Point, const auto& Binding) {
					return Binding && Binding->IsValid() && Binding->GetIdentity() == Point.Binding->GetIdentity();
				});
			}

			void Apply(const FViewportTransformDelta& Step)
			{
				CurrentFrame = Step.ApplyTo(CurrentFrame);
				const auto& Proposed = CurrentFrame;
				auto& Spline = *Component.Get();
				if (bInsert)
				{
					const auto Delta = Proposed.Translation - Reference.Translation;
					const double Length = Math::Length(Delta);
					if (Length <= SmallNumber) return;
					InsertPoint(Spline, Proposed, Delta / Length);
					bInsert = false;
					Capture(MakeSplineGizmoTargets(&Selection), Proposed);
					return;
				}
				const FFrameMapping Mapping(Proposed, Reference, false);
				const bool bRestore = SameTransform(Proposed, Reference);
				std::vector<FTransformGizmoWrite> Writes;
				for (auto& Point : Points)
				{
					FTransform World;
					if (!Mapping.ToWorld(Point.Relative, World))
						throw std::runtime_error("Unable to represent the spline point transform.");
					if (SameTransform(World, Point.Binding->GetTransform())) continue;
					Writes.push_back({*Point.Binding, bRestore ? Point.Local : World, {0, bRestore}});
					Point.bWritten = true;
				}
				if (Writes.empty()) return;
				if (GUndo && !Spline.IsTemplateObject()) Spline.SetFlags(EObjectFlags::Transactional);
				auto* Recording = GUndo;
				const auto Operation = Recording ? Recording->GetContext().OperationId : 0;
				const bool bRecorded = Spline.Modify();
				if (Recording != GUndo || (Recording && (!bRecorded || Recording->GetContext().OperationId != Operation))
					|| Component.Get() != &Spline || Selection.GetElements() != Elements)
					throw std::runtime_error("The spline drag changed while recording its edit.");
				Write(Writes);
			}

			void RestoreWithoutTransaction()
			{
				if (auto* Spline = Component.Get(); Spline && BeforeInsert)
				{
					if (!Spline->SetSplinePoints(*BeforeInsert, LoopKey)) throw std::runtime_error("Unable to restore the spline.");
					Selection.Select(Spline, OriginalPoint);
					return;
				}
				std::vector<FTransformGizmoWrite> Writes;
				for (const auto& Point : Points)
					if (Point.bWritten && Point.Binding->IsValid())
						Writes.push_back({*Point.Binding, Point.Local, {0, true}});
				Write(Writes);
			}

		private:
			struct FPoint
			{
				std::shared_ptr<const FTransformComponentBinding> Binding;
				FTransform Relative;
				FTransform Local;
				bool bWritten = false;
			};
			void Capture(const FTransformGizmoTargetSet& Targets, const FTransform& Frame)
			{
				Reference = Frame;
				auto Basis = Frame;
				Basis.Scale3D = FVector3(1.0);
				Primary = Selection.GetPrimary();
				Elements = Selection.GetElements();
				SetTransforms = Targets.SetTransforms;
				Points.clear();
				for (const auto& Binding : Targets.Targets)
					Points.push_back({Binding, FTransform::MakeRelative(Binding->GetTransform(), Basis), Binding->Options.GetRestoreTransform()});
			}
			void Write(std::span<const FTransformGizmoWrite> Writes) const
			{
				if (SetTransforms) SetTransforms(Writes);
				else if (!Writes.empty()) Writes.front().Target.SetTransform(Writes.front().Transform, Writes.front().Context);
			}
			void InsertPoint(DSplineComponent& Spline, const FTransform& Proposed, const FVector3& Direction)
			{
				OriginalPoint = Primary;
				BeforeInsert = Spline.GetSplinePoints();
				if (Spline.IsClosedLoop()) LoopKey = Spline.GetSplineCurve().GetLoopKey();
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
			FTransform CurrentFrame;
			FEditorSubElementSelection Primary;
			std::vector<FEditorSubElementSelection> Elements;
			std::vector<FPoint> Points;
			FComponentTransformBatchSetter SetTransforms = nullptr;
			std::optional<std::vector<FSplinePoint>> BeforeInsert;
			std::optional<double> LoopKey;
			FEditorSubElementSelection OriginalPoint;
		};

		class FSplineComponentVisualizer final : public IComponentEditorVisualizer, public IComponentVisualizerInteraction
		{
			mutable std::unordered_map<const FViewportClient*, FSplineDrag> Drags;

		public:
			auto GetInteraction() const -> const IComponentVisualizerInteraction* override { return this; }

			auto IsElementValid(const DActorComponent& Component, const FEditorSubElementSelection& Element) const -> bool override
			{
				const auto* Spline = Cast<DSplineComponent>(&Component);
				return Spline && SplineEditorSelection::IsValidIndex(*Spline, Element);
			}

			void HandleElementClick(ILevelEditor& Editor, DActorComponent& Component,
				const FEditorSubElementSelection& Element, const FSceneView& View, const FLevelEditorViewportInput& Input) const override
			{
				auto* Spline = Cast<DSplineComponent>(&Component);
				auto* Elements = Editor.GetMutableElementSelection();
				auto* Selection = Editor.GetMutableSelectionSet();
				if (!Spline || !Elements || !Selection || Editor.IsReadOnly() || !SplineEditorSelection::IsValidIndex(*Spline, Element)) return;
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

			auto GetGizmoTargets(const ILevelEditor& Editor) const -> FTransformGizmoTargetSet override
			{
				return MakeSplineGizmoTargets(Editor.GetElementSelection());
			}

			bool TrackingStarted(ILevelEditor& Editor, const FViewportClient& Viewport, const FTransformGizmoTargetSet& Targets,
				const FTransform& Frame, bool bAlt) const override
			{
				if (!Drags.try_emplace(&Viewport, *Editor.GetMutableElementSelection(), Targets, Frame, bAlt).second)
					throw std::logic_error("The viewport is already tracking a spline.");
				return true;
			}

			bool MatchesTrackingSelection(const FViewportClient& Viewport, const FTransformGizmoTargetSet& Targets) const override
			{
				return Drags.at(&Viewport).MatchesSelection(Targets);
			}

			bool HandleInputDelta(const FViewportClient& Viewport, FViewportTransformDelta& Delta) const override
			{
				Drags.at(&Viewport).Apply(Delta);
				return true;
			}

			void TrackingStopped(const FViewportClient& Viewport, EVisualizerTrackingEnd End) const override
			{
				if (End == EVisualizerTrackingEnd::CanceledWithoutReplay) Drags.at(&Viewport).RestoreWithoutTransaction();
				Drags.erase(&Viewport);
			}

			auto HandleInputKey(ILevelEditor& Editor, EKey Key, EKeyModFlags Mods) const -> bool override
			{
				const bool bDuplicate = Key == EKey::D && EnumHasAnyFlags(Mods, EKeyModFlags::Control);
				if (Key != EKey::Insert && Key != EKey::Delete && !bDuplicate) return false;
				auto* Selection = Editor.GetMutableElementSelection();
				auto* Spline = Cast<DSplineComponent>(Selection ? Selection->GetSelectedComponent() : nullptr);
				if (!Spline || (Key != EKey::Insert && Selection->GetElements().empty())) return false;
				if (Key == EKey::Insert) AppendPoint(*Selection, *Spline, true);
				else if (bDuplicate) DuplicateSelected(*Selection, *Spline, true);
				else DeleteSelectedSplinePoints(*Selection, *Spline, true);
				return true;
			}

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
					if (!Context.bSelected || (Point->TangentMode != ESplineTangentMode::ManualAligned && Point->TangentMode != ESplineTangentMode::ManualBroken)) continue;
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
	} // namespace

	auto CreateSplineComponentVisualizer() -> std::shared_ptr<IComponentEditorVisualizer> { return std::make_shared<FSplineComponentVisualizer>(); }
} // namespace Durin::LevelEditor
