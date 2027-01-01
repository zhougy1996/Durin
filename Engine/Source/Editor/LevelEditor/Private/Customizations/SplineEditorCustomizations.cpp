#include "Customizations/SplineEditorCustomizations.h"
#include "Customizations/SplineEditorOperations.h"
#include "ComponentElementSelection.h"
#include "LevelDetailCustomization.h"
#include "PropertyEditor/DetailCustomizationRegistry.h"
#include "ILevelEditor.h"
#include "Components/SplineMeshComponent.h"
#include "Actors/SplineMeshActor.h"
#include "DObject/Class.h"
#include "Math/Operations.h"
#include "Math/NumericValue.h"
#include "Widgets/MButton.h"
#include "Widgets/MCheckBox.h"
#include "Widgets/MComboBox.h"
#include "Widgets/MLabel.h"
#include "Widgets/MNumericDrag.h"
#include "LevelEditorSelectionSet.h"

namespace Durin::LevelEditor
{
	namespace
	{
		template<typename F>
		auto EditSelectedPoints(FComponentElementSelection& Selection, DSplineComponent& Spline, bool bShouldTransact,
			std::string Description, F&& Edit) -> bool
		{
			return EditSplinePoints(GetSelectedSplinePointIndices(Selection, Spline), Spline, bShouldTransact,
				std::move(Description), std::forward<F>(Edit));
		}

		auto SetRotation(FQuat Rotation)
		{
			return [Rotation](uint32, FSplinePoint& Point) {
				if (Math::AreRotationsEquivalent(Point.Rotation, Rotation)) return false;
				Point.Rotation = glm::dot(Point.Rotation, Rotation) < 0.0 ? -Rotation : Rotation;
				return true;
			};
		}

		auto SetTangent(bool Arrive, FVector3 Value)
		{
			return [Arrive, Value](uint32, FSplinePoint& Point) {
				if (Arrive) Point.ArriveTangent = Value; else Point.LeaveTangent = Value;
				if (Point.TangentMode == ESplineTangentMode::ManualAligned) Point.ArriveTangent = Point.LeaveTangent = Value;
				return true;
			};
		}

		auto BuildSplineControls(DSplineComponent& Component, ILevelEditor& Editor, const FDetailWidgetContext& Context)
			-> std::shared_ptr<MWidget>
		{
			auto* Spline = &Component;
			const auto* Selection = Editor.GetElementSelection();
			const auto Selected = Selection ? GetSelectedSplinePointIndices(*Selection, Component) : std::vector<uint32>{};
			const auto Primary = Selection ? Selection->GetPrimary() : FEditorSubElementSelection{};
			auto Current = [Spline, &Editor, Selected, Primary, Valid = Context.IsCurrent, Evaluation = Component.GetEvaluationData()] {
				if (!Valid() || Evaluation != Spline->GetEvaluationData()) return false;
				const auto* Live = Editor.GetElementSelection();
				return Live ? Primary == Live->GetPrimary() && Selected == GetSelectedSplinePointIndices(*Live, *Spline) : Selected.empty();
			};
			auto Prepare = [Current, Write = Context.PrepareWrite, &Editor]() -> FComponentElementSelection* {
				return Current() && Write() && Current() ? Editor.GetMutableElementSelection() : nullptr;
			};
			auto Box = MNew<MVerticalBox>({});
			auto Text = [&](std::string Label) {
				Box->AddSlot({.Content = MNew<MWrappedLabel>({.Text = std::move(Label)})});
			};
			auto Button = [&](std::string Label, auto Action) {
				if (Context.bReadOnly) return;
				auto Control = MNew<MButton>({.Caption = Label, .OnClick = [Prepare, Action] { if (auto* Elements = Prepare()) Action(*Elements); }});
				Control->SetName(FName(Label));
				Box->AddSlot({.Content = Control});
			};
			auto Number = [&](std::string Label, double Initial, auto Commit) {
				if (Context.bReadOnly) return Text(std::format("{}  {}", Label, Initial));
				// Spline commands transact once on accepted input. The widget owns the draft until then.
				Box->AddSlot({.Content = MNew<MNumericDrag>({.Value = Initial, .Format = {.Precision = 4, .Caption = Label, .AllowSpin = false},
					.OnEdit = [Prepare, Commit, Current](EMonaEdit Phase, FNumericValue Next) -> std::optional<FNumericValue> {
						if (Phase == EMonaEdit::Begin && !Current()) return {};
						if (Phase == EMonaEdit::PreviewText)
						{
							auto* Elements = Prepare();
							if (!Elements || !Commit(*Elements, Next.AsDouble())) return {};
						}
						return Next;
					}})});
			};
			Text(std::format("{} points  |  {} segments  |  {:.1f} units  |  {}", Component.GetNumSplinePoints(),
				Component.GetNumSplineSegments(), Component.GetLocalSplineLength(), Component.IsClosedLoop() ? "Closed loop" : "Open curve"));
			if (!Context.bReadOnly)
				Box->AddSlot({.Content = MNew<MCheckBox>({.Caption = "Closed Loop", .IsChecked = Component.IsClosedLoop(), .OnChanged = [Prepare, Spline](bool Closed) {
					if (Prepare()) CommitSplineEdit(*Spline, true, "Toggle Spline Loop", [&] { Spline->SetClosedLoop(Closed); return true; });
				}})});
			if (Component.IsClosedLoop() && Component.GetNumSplineSegments())
				Number("Loop Key", Component.GetSplineCurve().GetLoopKey(), [Spline](auto&, double Key) {
					return CommitSplineEdit(*Spline, true, "Edit Spline Loop Key", [&] { return Spline->SetClosedLoopAtPosition(Key); });
				});
			Button("Add Point", [Spline](auto& Elements) { AppendPoint(Elements, *Spline, true); });
			if (Selected.empty())
			{
				Text("Choose a control point in the viewport.");
				return Box;
			}
			const auto& Point = *Component.GetSplinePoint(Selected.front());
			Text(std::format("Selected points ({})", Selected.size()));
			auto Mixed = [&](auto Get) {
				return std::ranges::any_of(Selected, [&](uint32 Index) { return Get(Point) != Get(*Component.GetSplinePoint(Index)); });
			};
			auto Vector = [&](std::string Label, FVector3 Value, bool Multiple, auto Edit) {
				if (Multiple) Label += " (Multiple Values)";
				for (int Axis = 0; Axis < 3; ++Axis)
					Number(Label + " " + "XYZ"[Axis], Value[Axis], [Spline, Value, Axis, Edit](auto& Elements, double Next) {
						auto Updated = Value;
						Updated[Axis] = Next;
						return EditSelectedPoints(Elements, *Spline, true, "Edit Spline Point", Edit(Updated));
					});
			};
			Vector("Position", Point.Position, Mixed([](const auto& P) { return P.Position; }), [Start = Point.Position](FVector3 Next) {
				return [Delta = Next - Start](uint32, FSplinePoint& P) { P.Position += Delta; return Math::Length(Delta) > 1e-12; };
			});
			Vector("Rotation (Degrees)", Math::QuaternionToEulerDegrees(Point.Rotation),
				std::ranges::any_of(Selected, [&](uint32 I) { return !Math::AreRotationsEquivalent(Point.Rotation, Component.GetSplinePoint(I)->Rotation); }),
				[](FVector3 Next) { return SetRotation(Math::MakeQuaternionFromEulerDegrees(Next)); });
			Vector("Scale", Point.Scale, Mixed([](const auto& P) { return P.Scale; }), [](FVector3 Next) {
				return [Next](uint32, FSplinePoint& P) { P.Scale = Next; return true; };
			});
			if (Selected.size() == 1)
			{
				Number("Input Key", Point.InputKey, [Spline, Index = Selected.front()](auto& Elements, double Key) {
					if (!Spline->GetSplineCurve().IsValidPointKey(Index, Key)) return false;
					return EditSelectedPoints(Elements, *Spline, true, "Edit Spline Point Key",
						[Key](uint32, FSplinePoint& P) { P.InputKey = Key; return true; });
				});
				if (Point.TangentMode == ESplineTangentMode::ManualAligned || Point.TangentMode == ESplineTangentMode::ManualBroken)
				{
					Vector("Arrive Tangent", Point.ArriveTangent, false, [](FVector3 V) { return SetTangent(true, V); });
					Vector("Leave Tangent", Point.LeaveTangent, false, [](FVector3 V) { return SetTangent(false, V); });
				}
			}
			auto Choice = [&](std::string Label, std::vector<std::string> Names, auto Get, auto Apply) {
				const size_t Index = static_cast<size_t>(Get(Point));
				const bool Multiple = Mixed(Get);
				if (Index >= Names.size()) return Text(Label + "  Unknown");
				if (Context.bReadOnly) return Text(Label + "  " + (Multiple ? "Multiple Values" : Names.at(Index)));
				auto Combo = MNew<MComboBox>(MComboBox::FArguments{}.Caption(Label).Options(std::move(Names))
					.Selection(Multiple ? std::nullopt : std::optional(Index)).FallbackText("Multiple Values")
					.OnSelect([Prepare, Apply](size_t Next) {
						if (auto* Elements = Prepare()) Apply(*Elements, Next);
					}));
				Box->AddSlot({.Content = Combo});
			};
			Choice("Interpolation", {"Linear", "Cubic", "Constant"}, [](const auto& P) { return P.OutgoingInterpolation; },
				[Spline](auto& Elements, size_t Index) {
					EditSelectedPoints(Elements, *Spline, true, "Set Spline Interpolation", [Index](uint32, FSplinePoint& P) {
						P.OutgoingInterpolation = static_cast<ESplineSegmentInterpolation>(Index);
						return true;
					});
				});
			Choice("Tangent Mode", {"Automatic", "Clamped", "Manual Aligned", "Manual Broken"}, [](const auto& P) { return P.TangentMode; },
				[Spline, &Editor](auto&, size_t Index) { SetSelectedSplineTangentMode(Editor, *Spline, true, static_cast<ESplineTangentMode>(Index)); });
			if (Primary.Kind == EEditorSubElementKind::Point && IsValidSplineElement(Component, Primary))
			{
				const auto Index = static_cast<uint32>(Primary.Index);
				auto Move = [Spline, Index](uint32 To) {
					return [Spline, Index, To](auto&) {
						CommitSplineEdit(*Spline, true, "Reorder Spline Point", [&] { return Spline->MoveSplinePoint(Index, To); });
					};
				};
				if (Index > 0) Button("Earlier", Move(Index - 1));
				if (Index + 1 < Component.GetNumSplinePoints()) Button("Later", Move(Index + 1));
				Button("Duplicate", [Spline](auto& Elements) { DuplicateSelected(Elements, *Spline, true); });
			}
			if (Selected.size() < Component.GetNumSplinePoints())
				Button("Delete", [Spline](auto& Elements) { DeleteSelectedSplinePoints(Elements, *Spline, true); });
			return Box;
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
				Builder.HideProperty(Builder.GetProperty("SplineCurve"));
				Builder.EditCategory("Spline").AddCustomRow("Spline Edit Points Segments Length Position Rotation Scale Input Key Loop Key Tangents Interpolation Automatic Clamped Aligned Broken Add Duplicate Delete Loop Reorder")
					.WholeRowContent([&Editor, Spline](const FDetailWidgetContext& Context) {
						using FInputs = std::pair<std::shared_ptr<const FSplineEvaluationData>, uint64>;
						struct MSplineHost final : MSizeBox
						{
							TMonaAttribute<FInputs, EMonaInvalidateWidgetReason::None> Inputs;
						};
						auto Host = std::make_shared<MSplineHost>();
						const TWeakObjectPtr<DSplineComponent> Weak(Spline);
						Host->Inputs.Assign(*Host, TAttribute<FInputs>::CreateLambda([Weak, &Editor] {
							const auto* Live = Weak.Get();
							const auto* Selection = Editor.GetElementSelection();
							return FInputs{Live ? Live->GetEvaluationData() : nullptr, Selection ? Selection->GetRevision() : 0};
						}), [Box = Host.get(), Weak, &Editor, Context](const FInputs&) {
							if (auto* Live = Weak.Get(); Live && Context.IsCurrent())
								Box->SetContent(BuildSplineControls(*Live, Editor, Context));
						});
						return Host;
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
				auto EditSpline = [Actor = TWeakObjectPtr<ASplineMeshActor>(Actor), &Editor] {
					auto* Resolved = Actor.Get();
					if (!Resolved) return;
					if (auto* Selection = Editor.GetMutableSelectionSet())
					{
						auto* Spline = Resolved->GetSplineComponent();
						Selection->SelectComponent(Spline);
						if (auto* Elements = Editor.GetMutableElementSelection(); Elements && Spline && Spline->GetNumSplinePoints() > 0)
							Elements->Select(Spline, SplineElement(EEditorSubElementKind::Point, 0));
					}
				};
				auto OutputText = [](DObject& Target) {
					auto& Path = static_cast<ASplineMeshActor&>(Target);
					return std::format("Path Output  {} generated segment(s) {}", Path.FindComponentsByClass<DSplineMeshComponent>().size(),
						Path.GetConstructionError());
				};
				Builder.EditCategory("Diagnostics").AddCustomRow("Spline Path Generated Segments Diagnostics Edit")
					.WholeRowContent([OutputText, EditSpline](const FDetailWidgetContext& Context) {
						auto Box = MNew<MVerticalBox>({});
						Box->AddSlot({.Content = Context.ObjectText(OutputText)});
						Box->AddSlot({.Content = Context.Button("Edit Spline", EditSpline)});
						return Box;
					}).MultiObjectContent("SplineMesh.Output", *Actor, [OutputText](const FDetailWidgetContext& Context) {
						return Context.ObjectText(OutputText);
					});
			}
		};
	} // namespace

	auto CreateSplineDetailsCustomization() -> std::shared_ptr<IDetailCustomization> { return std::make_shared<FSplineDetailsCustomization>(); }
	auto CreateSplineMeshActorDetailsCustomization() -> std::shared_ptr<IDetailCustomization> { return std::make_shared<FSplineMeshActorDetailsCustomization>(); }
} // namespace Durin::LevelEditor
