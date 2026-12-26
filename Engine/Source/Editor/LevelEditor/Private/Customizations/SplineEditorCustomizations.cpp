#include "Customizations/SplineEditorCustomizations.h"
#include "Customizations/SplineEditorOperations.h"
#include "ComponentElementSelection.h"
#include "LevelDetailCustomization.h"
#include "PropertyEditor/DetailCustomizationRegistry.h"
#include "ILevelEditor.h"
#include "ThirdParty/ImGui/imgui_internal.h"
#include "Components/SplineMeshComponent.h"
#include "Actors/SplineMeshActor.h"
#include "DObject/Class.h"
#include "Math/Operations.h"
#include "MonaImGui.h"
#include "Widgets/MControls.h"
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
			-> FDetailWidgetContent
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
			auto Box = std::make_shared<MVerticalBox>();
			auto Text = [&](std::string Label) { Box->AddChild(std::make_shared<MLabel>(std::move(Label))); };
			auto Button = [&](std::string Label, auto Action) {
				if (Context.bReadOnly) return;
				auto Control = MButton::Create(Label, [Prepare, Action] { if (auto* Elements = Prepare()) Action(*Elements); });
				Control->SetName(FName(Label));
				Box->AddChild(Control);
			};
			auto Number = [&](std::string Label, double Initial, auto Commit) {
				if (Context.bReadOnly) return Text(std::format("{}  {}", Label, Initial));
				// Spline commands transact once on accepted input. The widget owns the draft until then.
				Box->AddChild(MNumericDrag::Create(Initial, {.Precision = 4, .Caption = Label, .AllowSpin = false},
					[Prepare, Commit, Current](EMonaEdit Phase, FNumericValue Next) -> std::optional<FNumericValue> {
						if (Phase == EMonaEdit::Begin && !Current()) return {};
						if (Phase == EMonaEdit::PreviewText)
						{
							auto* Elements = Prepare();
							if (!Elements || !Commit(*Elements, Next.AsDouble())) return {};
						}
						return Next;
					}));
			};
			Text(std::format("{} points  |  {} segments  |  {:.1f} units  |  {}", Component.GetNumSplinePoints(),
				Component.GetNumSplineSegments(), Component.GetLocalSplineLength(), Component.IsClosedLoop() ? "Closed loop" : "Open curve"));
			if (!Context.bReadOnly)
				Box->AddChild(MCheckBox::Create("Closed Loop", Component.IsClosedLoop(), [Prepare, Spline](bool Closed) {
					if (Prepare()) CommitSplineEdit(*Spline, true, "Toggle Spline Loop", [&] { Spline->SetClosedLoop(Closed); return true; });
				}));
			if (Component.IsClosedLoop() && Component.GetNumSplineSegments())
				Number("Loop Key", Component.GetSplineCurve().GetLoopKey(), [Spline](auto&, double Key) {
					return CommitSplineEdit(*Spline, true, "Edit Spline Loop Key", [&] { return Spline->SetClosedLoopAtPosition(Key); });
				});
			Button("Add Point", [Spline](auto& Elements) { AppendPoint(Elements, *Spline, true); });
			if (Selected.empty())
			{
				Text("Choose a control point in the viewport.");
				return {Box, Current};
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
				auto Combo = MComboBox::Create(Label, std::move(Names), [Prepare, Apply](size_t Next) {
					if (auto* Elements = Prepare()) Apply(*Elements, Next);
				});
				Combo->SetSelection(Multiple ? std::nullopt : std::optional(Index), "Multiple Values");
				Box->AddChild(Combo);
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
			return {Box, Current};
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

					const std::vector<uint32> Selected = GetSelectedSplinePointIndices(*Elements, *Spline);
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
								SetRotation(Rotation));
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
											SetTangent(bArrive, NewValue));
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
					}).WholeRowContent([&Editor, Spline](const FDetailWidgetContext& Context) {
						return BuildSplineControls(*Spline, Editor, Context);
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
				Builder.EditCategory("Diagnostics").AddCustomRow("Spline Path Generated Segments Diagnostics Edit",
					[Actor = TWeakObjectPtr<ASplineMeshActor>(Actor), EditSpline](
						FPropertyView&, const FPropertyViewContext& ViewContext) {
						auto* Resolved = Actor.Get();
						if (!Resolved) return false;
						MonaImGui::PropertyEdit::BeginRow("Path Output", ViewContext.bReadOnly);
						ImGui::Text("%zu generated segment(s)",
							Resolved->FindComponentsByClass<DSplineMeshComponent>().size());
						if (!Resolved->GetConstructionError().empty())
							ImGui::TextColored(MonaImGui::GetThemeColor(MonaImGui::EUIThemeColor::Error),
								"%s", Resolved->GetConstructionError().c_str());
						if (ImGui::Button("Edit Spline") && !ViewContext.bReadOnly) EditSpline();
						MonaImGui::PropertyEdit::EndRow(ViewContext.bReadOnly);
						return false;
					}).WholeRowContent([OutputText, EditSpline](const FDetailWidgetContext& Context) {
						auto Output = FDetailWidgetContent::ObjectText(Context, OutputText);
						auto Box = std::make_shared<MVerticalBox>();
						Box->AddChild(Output.Widget);
						Box->AddChild(FDetailWidgetContent::Button(Context, "Edit Spline", EditSpline).Widget);
						Output.Widget = Box;
						return Output;
					}).MultiObjectContent("SplineMesh.Output", *Actor, [OutputText](const FDetailWidgetContext& Context) {
						return FDetailWidgetContent::ObjectText(Context, OutputText);
					});
			}
		};
	} // namespace

	auto CreateSplineDetailsCustomization() -> std::shared_ptr<IDetailCustomization> { return std::make_shared<FSplineDetailsCustomization>(); }
	auto CreateSplineMeshActorDetailsCustomization() -> std::shared_ptr<IDetailCustomization> { return std::make_shared<FSplineMeshActorDetailsCustomization>(); }
} // namespace Durin::LevelEditor
