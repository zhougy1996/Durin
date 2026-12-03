#include "Customizations/SplineEditorOperations.h"
#include "LevelEditorModeTestHost.h"
#include "ViewportTestSupport.h"
#include "Viewport/SelectEdMode.h"
#include "Viewport/TransformProxy.h"
#include "IRendererModule.h"
#include "DObject/Package.h"
#include "FileHelpers.h"
#include "NativePackageUnloadTestSupport.h"
#include "Viewport/TransformGizmoStateTarget.h"
#include "Editor/EditorTransactionTestSupport.h"
#include "DObject/Class.h"
#include "Math/Operations.h"
#include "Actors/SplineMeshActor.h"
#include "Components/SplineMeshComponent.h"
#include "Engine/ComponentInstanceDataCache.h"
#include "StaticMesh/StaticMesh.h"

namespace
{
	auto RegisterSplineVisualizer() -> FCustomizationGuard
	{
		using namespace Durin::LevelEditor;
		return {FLevelEditorCustomizationRegistry::Get().RegisterComponentVisualizer(
			Durin::DSplineComponent::StaticClass(), CreateSplineComponentVisualizer())};
	}
}

TEST(FSplineComponentVisualizerTests, PublishesStableTypedSplineElements)
{
	InitializeDObjectSystem();
	auto* Actor = Durin::NewObject<Durin::AActor>();
	auto* Spline = Durin::Cast<Durin::DSplineComponent>(Actor->AddInstanceComponent(Durin::DSplineComponent::StaticClass(), "Spline"));
	ASSERT_NE(Spline, nullptr);
	Durin::FSplinePoint First = *Spline->GetSplinePoint(0);
	First.TangentMode = Durin::ESplineTangentMode::ManualBroken;
	ASSERT_TRUE(Spline->SetSplinePoint(0, First));
	Durin::FSceneView View;
	Durin::LevelEditor::FEditorVisualizationCollector Collector;
	Durin::LevelEditor::CreateSplineComponentVisualizer()->DrawVisualization(Spline, {View, nullptr, true, true, true, {}}, Collector);
	for (uint32 Index = 0; Index < Spline->GetNumSplinePoints(); ++Index)
		EXPECT_TRUE(std::ranges::any_of(Collector.GetBoxes(), [&](const auto& Box) {
			return Box.Actor.Get() == Actor && Box.Component.Get() == Spline
				&& Box.Element.Kind == Durin::LevelEditor::EEditorSubElementKind::Point && Box.Element.Index == static_cast<int32>(Index);
		}));
	EXPECT_TRUE(std::ranges::any_of(Collector.GetBoxes(), [](const Durin::LevelEditor::FEditorVisualizationBox& Box) {
		return Box.Element.Kind == Durin::LevelEditor::EEditorSubElementKind::LeaveTangent && Box.Element.Index == 0;
	}));
	EXPECT_TRUE(std::ranges::any_of(Collector.GetLines(), [Actor, Spline](const auto& Line) {
		return Line.Actor.Get() == Actor && Line.Component.Get() == Spline && Line.bHitTest && Line.Element.Kind == Durin::LevelEditor::EEditorSubElementKind::Segment && Line.Element.Index == 0;
	}));
	Durin::MarkObjectHierarchyAsGarbage(Actor);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FSplineComponentVisualizerTests, PreviewsRuntimeAttributeCurvesAcrossTheClosedSeam)
{
	using namespace Durin;
	using namespace Durin::LevelEditor;
	InitializeDObjectSystem();
	auto* Actor = NewObject<AActor>();
	auto* Spline = Cast<DSplineComponent>(Actor->AddInstanceComponent(DSplineComponent::StaticClass(), "Spline"));
	ASSERT_NE(Spline, nullptr);

	FSplinePoint First({0.0, 0.0, 0.0});
	FSplinePoint Middle({5.0, 0.0, 0.0});
	FSplinePoint Last({10.0, 5.0, 0.0});
	First.InputKey = 2.0;
	Middle.InputKey = 4.0;
	Last.InputKey = 7.0;
	Middle.Rotation = Math::MakeQuaternionFromAxisAngleDegrees(40.0, FVectorConstants::Forward);
	Last.Rotation = Math::MakeQuaternionFromAxisAngleDegrees(100.0, FVectorConstants::Forward);
	Last.Scale = {1.0, 3.0, 2.0};
	Spline->SetSplinePoints({First, Middle, Last});
	ASSERT_TRUE(Spline->SetClosedLoopAtPosition(11.0));

	const std::array Selection{FEditorSubElementSelection{EEditorSubElementKind::Point, 0}};
	FSceneView View;
	FEditorVisualizationCollector Collector;
	CreateSplineComponentVisualizer()->DrawVisualization(Spline, {
		.View = View, .bSelected = true, .bComponentSelected = true, .SelectedSubElements = Selection}, Collector);
	const auto& Lines = Collector.GetLines();
	EXPECT_EQ(std::ranges::count_if(Lines, [](const auto& Line) { return !Line.bHitTest; }), 12);

	const FTransform Frame = Spline->GetTransformAtSplineInputKey(9.0, ESplineCoordinateSpace::World, true);
	const FVector3 Right = Frame.Rotation * (FVectorConstants::Right * Frame.Scale3D.y * 0.4);
	const FVector3 Up = Frame.Rotation * (FVectorConstants::Up * Frame.Scale3D.z * 0.4);
	auto HasPreviewLine = [&Lines](const FVector3& Start, const FVector3& End) {
		return std::ranges::any_of(Lines, [&](const auto& Line) {
			return !Line.bHitTest && Math::Length(Line.Start - Start) < 1.e-8 && Math::Length(Line.End - End) < 1.e-8;
		});
	};
	EXPECT_TRUE(HasPreviewLine(Frame.Translation - Right, Frame.Translation + Right));
	EXPECT_TRUE(HasPreviewLine(Frame.Translation, Frame.Translation + Up));

	MarkObjectHierarchyAsGarbage(Actor);
	CollectGarbage(EObjectFlags::Standalone);
}

TEST(FSplineDetailsCustomizationTests, PreservesComponentPropertiesAndHidesRawCurve)
{
	InitializeDObjectSystem();
	auto* Actor = Durin::NewObject<Durin::AActor>();
	auto* Spline = Durin::Cast<Durin::DSplineComponent>(Actor->AddInstanceComponent(Durin::DSplineComponent::StaticClass(), "Spline"));
	ASSERT_NE(Spline, nullptr);
	Durin::FProperty* SplineCurve = Spline->GetClass()->FindPropertyByName("SplineCurve");
	ASSERT_NE(SplineCurve, nullptr);

	Durin::LevelEditor::FLevelEditorContext Context;
	Durin::Tests::FLevelEditorModeTestHost Editor(Context);
	Context.GetMutableSelectionSet().SelectActor(Actor);
	Context.GetMutableSelectionSet().SelectComponent(Spline);
	Durin::LevelEditor::FLevelDetailLayoutBuilder Builder(Editor);
	Builder.ApplyCustomization(Spline, *Durin::LevelEditor::CreateSplineDetailsCustomization());

	EXPECT_FALSE(Builder.IsReplacingDefaultProperties());
	EXPECT_TRUE(Builder.IsPropertyHidden(*SplineCurve));
	EXPECT_EQ(Builder.GetVisibleRowCount(), 1u);

	Durin::MarkObjectHierarchyAsGarbage(Actor);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FSplineDetailsCustomizationTests, EmitsVisiblePropertyTableRows)
{
	InitializeDObjectSystem();
	auto* World = Durin::NewObject<Durin::DWorld>();
	World->SetWorldType(Durin::EWorldType::Editor);
	ASSERT_NO_THROW(World->InitializeSubsystems());
	auto* Level = Durin::NewObject<Durin::DLevel>(World, "SplineDetailsRowsLevel");
	ASSERT_TRUE(World->SetCurrentLevel(Level));
	auto* Actor = Level->SpawnActor<Durin::AActor>("SplineDetailsRowsActor");
	ASSERT_NE(Actor, nullptr);
	auto* Spline = Durin::Cast<Durin::DSplineComponent>(Actor->AddInstanceComponent(Durin::DSplineComponent::StaticClass(), "Spline"));
	ASSERT_NE(Spline, nullptr);
	Durin::LevelEditor::FLevelEditorContext Context;
	Durin::Tests::FLevelEditorModeTestHost Editor(Context);
	Durin::LevelEditor::FActiveLevelState LevelState(Context);
	LevelState.Synchronize(World);
	Context.GetMutableSelectionSet().SelectActor(Actor);
	Context.GetMutableSelectionSet().SelectComponent(Spline);
	ASSERT_TRUE(Spline->SetClosedLoopAtPosition(3.0));
	Context.ElementSelection.Select(Spline, {Durin::LevelEditor::EEditorSubElementKind::Point, 0});
	ASSERT_EQ(Context.ElementSelection.GetElements().size(), 1u);
	Durin::LevelEditor::FLevelDetailLayoutBuilder Builder(Editor);
	Builder.ApplyCustomization(Spline, *Durin::LevelEditor::CreateSplineDetailsCustomization());

	ImGuiContext* ImContext = ImGui::CreateContext();
	ASSERT_NE(ImContext, nullptr);
	ImGuiIO& IO = ImGui::GetIO();
	IO.DisplaySize = {800.0f, 600.0f};
	IO.DeltaTime = 1.0f / 60.0f;
	IO.IniFilename = nullptr;
	IO.Fonts->AddFontDefault();
	IO.Fonts->Build();
	ImGui::NewFrame();
	ImGui::SetNextWindowSize({600.0f, 400.0f}, ImGuiCond_Always);
	ImGui::Begin("Spline Details Test");
	const bool bTableOpen = Durin::MonaImGui::PropertyEdit::BeginTable("SplineDetailsRows");
	if (bTableOpen)
	{
		Durin::FPropertyView PropertyView;
		const Durin::FDetailLayoutBuilderResult Result = Builder.DrawRows(PropertyView, {});
		EXPECT_EQ(Result.VisibleRowCount, 1u);
		EXPECT_GE(ImGui::TableGetRowIndex(), 11);
		Durin::MonaImGui::PropertyEdit::EndTable();
	}
	ImGui::End();
	ImGui::Render();
	ImGui::DestroyContext(ImContext);
	EXPECT_TRUE(bTableOpen);

	Durin::MarkObjectHierarchyAsGarbage(World);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FSplineViewportAuthoringTests, CubicSplitPreservesShapeAtInsertedIndex)
{
	InitializeDObjectSystem();
	auto* Actor = Durin::NewObject<Durin::AActor>();
	auto* Spline = Durin::Cast<Durin::DSplineComponent>(Actor->AddInstanceComponent(Durin::DSplineComponent::StaticClass(), "Spline"));
	ASSERT_NE(Spline, nullptr);
	Durin::FSplinePoint Start = *Spline->GetSplinePoint(0);
	Durin::FSplinePoint End = *Spline->GetSplinePoint(1);
	Start.Position = {0.0, 0.0, 0.0}; Start.LeaveTangent = {80.0, 120.0, 0.0}; Start.TangentMode = Durin::ESplineTangentMode::ManualBroken;
	End.InputKey = 4.0;
	End.Rotation = Durin::Math::MakeQuaternionFromAxisAngleDegrees(80.0, Durin::FVectorConstants::Forward);
	End.Scale = {1.0, 3.0, 1.5};
	End.Position = {200.0, 40.0, 0.0}; End.ArriveTangent = {120.0, -80.0, 0.0}; End.TangentMode = Durin::ESplineTangentMode::ManualBroken;
	ASSERT_TRUE(Spline->SetSplinePoint(0, Start));
	ASSERT_TRUE(Spline->SetSplinePoint(1, End));
	std::vector<Durin::FVector3> Before;
	for (uint32 Step = 0; Step <= 100; ++Step) Before.push_back(Spline->GetSampleAtParameter({0, Step / 100.0}).Position);
	constexpr double SplitT = 0.37;
	const auto AttributesAtSplit = Spline->GetSampleAtSplineInputKey(4.0 * SplitT);
	ASSERT_TRUE(Durin::LevelEditor::SplitSplineSegment(*Spline, 0, SplitT));
	ASSERT_EQ(Spline->GetNumSplinePoints(), 3u);
	EXPECT_DOUBLE_EQ(Spline->GetSplinePoint(1)->InputKey, 4.0 * SplitT);
	EXPECT_TRUE(Durin::Math::AreRotationsEquivalent(Spline->GetSplinePoint(1)->Rotation, AttributesAtSplit.Rotation));
	EXPECT_EQ(Spline->GetSplinePoint(1)->Scale, AttributesAtSplit.Scale);
	for (uint32 Step = 0; Step <= 100; ++Step)
	{
		const double U = Step / 100.0;
		const Durin::FSplineParameter Parameter = U <= SplitT
			? Durin::FSplineParameter{0, U / SplitT} : Durin::FSplineParameter{1, (U - SplitT) / (1.0 - SplitT)};
		EXPECT_LT(Durin::Math::Length(Spline->GetSampleAtParameter(Parameter).Position - Before[Step]), 1e-4);
		EXPECT_LT(Durin::Math::Length(Spline->GetLocationAtSplineInputKey(4.0 * U) - Before[Step]), 1e-4);
	}
	Durin::MarkObjectHierarchyAsGarbage(Actor);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FSplineViewportAuthoringTests, CubicSplitRestoresNeighborsAndClosedLoopKey)
{
	using namespace Durin;
	InitializeDObjectSystem();
	for (const bool bClosed : {false, true})
	{
		size_t SmallUndoSize = 0, SmallRedoSize = 0;
		for (const size_t Count : {size_t{8}, size_t{128}})
		{
			SCOPED_TRACE(std::format("closed {}, curve points {}", bClosed, Count));
			TStrongObjectPtr<DSplineComponent> Spline(NewObject<DSplineComponent>(Durin::GetTransientPackage(), NAME_None, EObjectFlags::Transactional));
			std::vector<FSplinePoint> Points;
			Points.reserve(Count);
			for (size_t Index = 0; Index < Count; ++Index)
				Points.emplace_back(FVector3(static_cast<double>(Index), 0, 0));
			ASSERT_TRUE(Spline->SetSplinePoints(std::move(Points)));
			Spline->SetClosedLoop(bClosed);
			const auto Before = Spline->GetSplinePoints();
			const auto* LoopProperty = FSplineCurve::StaticStruct()->FindPropertyByName("LoopKeyOverride");
			ASSERT_NE(LoopProperty, nullptr);
			const auto GetOverride = [&] {
				return *static_cast<const double*>(LoopProperty->GetValuePtr(&Spline->GetSplineCurve()));
			};
			const auto LoopKey = Spline->GetSplineCurve().GetLoopKey();
			Tests::FTestEditorTransactorOwner History;
			{
				FScopedTransaction Scope("Insert Spline Point");
				ASSERT_TRUE(Spline->Modify(false));
				const uint32 Segment = bClosed ? Spline->GetNumSplineSegments() - 1 : 2;
				ASSERT_TRUE(LevelEditor::SplitSplineSegment(*Spline.Get(), Segment, 0.5));
			}
			const auto After = Spline->GetSplinePoints();
			ASSERT_EQ(After.size(), Before.size() + 1);
			if (bClosed) EXPECT_EQ(GetOverride(), LoopKey);
			ASSERT_EQ(History->GetQueueLength(), 1u);
			const auto* Entry = History->GetTransaction(0);
			ASSERT_NE(Entry, nullptr);
			EXPECT_EQ(Entry->GetRecordCount(), 1u);
			EXPECT_TRUE(Entry->ContainsObject(Spline.Get()));
			const auto UndoSize = History->GetUndoSize();
			ASSERT_TRUE(History->Undo());
			EXPECT_EQ(Spline->GetSplinePoints(), Before);
			EXPECT_EQ(GetOverride(), FSplinePoint::AutoInputKey);
			EXPECT_FALSE(History->CanUndo());
			const auto RedoSize = History->GetUndoSize();
			ASSERT_TRUE(History->Redo());
			EXPECT_EQ(Spline->GetSplinePoints(), After);
			if (bClosed) EXPECT_EQ(GetOverride(), LoopKey);
			if (Count == 8)
			{
				SmallUndoSize = UndoSize;
				SmallRedoSize = RedoSize;
			}
			else
			{
				EXPECT_GT(UndoSize, SmallUndoSize);
				EXPECT_GT(RedoSize, SmallRedoSize);
			}
		}
	}
}

TEST(FSplineViewportAuthoringTests, AppendContinuesTheTailWithoutAFullLengthJump)
{
	InitializeDObjectSystem();
	auto* Actor = Durin::NewObject<Durin::AActor>();
	auto* Spline = Durin::Cast<Durin::DSplineComponent>(Actor->AddInstanceComponent(Durin::DSplineComponent::StaticClass(), "Spline"));
	ASSERT_NE(Spline, nullptr);
	Durin::FSplinePoint Start = *Spline->GetSplinePoint(0);
	Durin::FSplinePoint End = *Spline->GetSplinePoint(1);
	Start.Position = {10.0, 20.0, 0.0};
	End.Position = {310.0, 420.0, 0.0};
	ASSERT_TRUE(Spline->SetSplinePoint(0, Start));
	ASSERT_TRUE(Spline->SetSplinePoint(1, End));
	const Durin::FVector3 Position = Durin::LevelEditor::CalculateSplineAppendPosition(*Spline);
	EXPECT_NEAR(Durin::Math::Length(Position - End.Position), 10.0, 1.e-6);
	EXPECT_LT(Durin::Math::Length(Durin::Math::Normalize(Position - End.Position)
		- Durin::Math::Normalize(End.Position - Start.Position)), 1.e-9);

	Durin::MarkObjectHierarchyAsGarbage(Actor);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FSplineViewportAuthoringTests, OpeningLoopDropsClosingSegmentButKeepsLastPointAndTangent)
{
	using namespace Durin;
	using namespace Durin::LevelEditor;
	InitializeDObjectSystem();
	auto* World = NewObject<DWorld>();
	World->SetWorldType(EWorldType::Editor);
	World->InitializeSubsystems();
	auto* Level = NewObject<DLevel>(World, "SplineTopologyLevel");
	auto Guard = RegisterSplineVisualizer();
	ASSERT_TRUE(Guard.Handle);
	ASSERT_TRUE(World->SetCurrentLevel(Level));
	auto* Actor = Level->SpawnActor<AActor>("SplineActor");
	ASSERT_NE(Actor, nullptr);
	auto* Spline = Cast<DSplineComponent>(Actor->AddInstanceComponent(DSplineComponent::StaticClass(), "Spline"));
	ASSERT_NE(Spline, nullptr);
	Spline->SetClosedLoop(true);
	ASSERT_GE(Spline->GetNumSplinePoints(), 2u);
	const auto Last = static_cast<int32>(Spline->GetNumSplinePoints() - 1);
	const FEditorSubElementSelection Point{EEditorSubElementKind::Point, Last};
	const FEditorSubElementSelection Segment{EEditorSubElementKind::Segment, Last};
	const FEditorSubElementSelection Tangent{EEditorSubElementKind::LeaveTangent, Last};
	FLevelEditorContext Context;
	Durin::LevelEditor::FActiveLevelState LevelState(Context);
	LevelState.Synchronize(World);
	Context.GetMutableSelectionSet().SelectActor(Actor);
	auto& Selection = Context.ElementSelection;
	Selection.Select(Spline, Point);
	Selection.Toggle(Spline, Segment);
	Selection.Toggle(Spline, Tangent);
	ASSERT_EQ(Selection.GetElements(), (std::vector{Point, Segment, Tangent}));
	Spline->SetClosedLoop(false);
	LevelState.Synchronize(World);
	EXPECT_EQ(Selection.GetElements(), (std::vector{Point, Tangent}));
	Selection.Select(Spline, Segment);
	EXPECT_EQ(Selection.GetPrimary(), Tangent);
	EXPECT_EQ(Selection.GetElements(), (std::vector{Point, Tangent}));
}

TEST(FSplineViewportAuthoringTests, SwitchingComponentsRecordsOrderedElementSelectionForUndo)
{
	using namespace Durin;
	using namespace Durin::LevelEditor;
	InitializeDObjectSystem();
	auto* World = NewObject<DWorld>();
	World->SetWorldType(EWorldType::Editor);
	World->InitializeSubsystems();
	auto* Level = NewObject<DLevel>(World, "ComponentSwitchLevel");
	auto Guard = RegisterSplineVisualizer();
	ASSERT_TRUE(Guard.Handle);
	ASSERT_TRUE(World->SetCurrentLevel(Level));
	auto* Actor = Level->SpawnActor<AActor>("SplineActor");
	ASSERT_NE(Actor, nullptr);
	auto* Spline = Cast<DSplineComponent>(Actor->AddInstanceComponent(DSplineComponent::StaticClass(), "Spline"));
	auto* Other = Actor->AddInstanceComponent(DSplineComponent::StaticClass(), "Other");
	ASSERT_TRUE(Spline && Other);
	FLevelEditorContext Context;
	FActiveLevelState LevelState(Context);
	LevelState.Synchronize(World);
	auto& Selection = Context.GetMutableSelectionSet();
	Selection.SelectActor(Actor);
	const FEditorSubElementSelection Point{EEditorSubElementKind::Point, 1};
	const FEditorSubElementSelection Segment{EEditorSubElementKind::Segment, 0};
	Context.ElementSelection.Select(Spline, Point);
	Context.ElementSelection.Toggle(Spline, Segment);
	Tests::FTestEditorTransactorOwner History;
	{
		FScopedTransaction Transaction("Switch selected spline component");
		Selection.SelectComponent(Other);
		EXPECT_TRUE(Context.ElementSelection.GetElements().empty());
	}
	Selection.SelectComponent(Spline);
	EXPECT_TRUE(Context.ElementSelection.GetElements().empty());
	ASSERT_TRUE(History->Undo());
	EXPECT_EQ(Context.ElementSelection.GetElements(), (std::vector{Point, Segment}));
	EXPECT_EQ(Context.ElementSelection.GetPrimary(), Segment);
	ASSERT_TRUE(History->Redo());
	EXPECT_TRUE(Context.ElementSelection.GetElements().empty());
}

TEST(FSplineViewportAuthoringTests, SelectModeRoutesPointClicksDragsAndDeleteToVisualizer)
{
	using namespace Durin;
	using namespace Durin::LevelEditor;
	InitializeDObjectSystem();
	auto* World = NewObject<DWorld>();
	World->SetWorldType(EWorldType::Editor);
	ASSERT_NO_THROW(World->InitializeSubsystems());
	auto* Level = NewObject<DLevel>(World, "DirectSplineEditing");
	ASSERT_TRUE(World->SetCurrentLevel(Level));
	auto* Actor = Level->SpawnActor<AActor>("SplineOwner");
	auto* Spline = Cast<DSplineComponent>(Actor->AddInstanceComponent(DSplineComponent::StaticClass(), "Spline"));
	ASSERT_NE(Spline, nullptr);
	auto Guard = RegisterSplineVisualizer();
	ASSERT_TRUE(Guard.Handle);
	FLevelEditorContext Context;
	Tests::FLevelEditorModeTestHost Host(Context, NewObject<DAssetEditorSubsystem>());
	FActiveLevelState LevelState(Context);
	LevelState.Synchronize(World);
	Host.GetAssetEditorSubsystem()->RegisterEditorModes();
	FEditorModeTools Modes;
	ASSERT_TRUE(Modes.Activate("Select", Host));
	auto* Select = Cast<DSelectEdMode>(Modes.GetActiveMode());
	ASSERT_NE(Select, nullptr);
	FLevelEditorViewportClient Client;
	Client.InitializeForLevel(Level);
	FSceneView View;
	ASSERT_TRUE(Client.BuildViewMatrices(800, 600, View));
	const auto& Camera = Client.GetCameraTransform();
	const auto Start = Camera.GetLocation() + Camera.GetForwardVector() * 5.0;
	ASSERT_TRUE(Spline->SetSplinePoints({FSplinePoint(Start), FSplinePoint(Start + FVectorConstants::Right)}));
	const auto Before = Spline->GetSplinePoints();

	// Select a rendered control-point box through the normal viewport pick path.
	class FPointPicker final : public IViewportPickingBackend
	{
	public:
		size_t Point = 0;
		auto GetHitProxyMap(FSceneInterface*, FHitProxyRenderRequest Request) -> std::shared_ptr<const FHitProxyMap> override
		{
			EXPECT_LT(Point, Request.Overlays.size());
			return MakeHitProxyTestMap(Request.View, Point < Request.Overlays.size() ? Request.Overlays[Point].Id.Value : 0);
		}
	};
	auto Backend = std::make_unique<FPointPicker>();
	auto& Picker = *Backend;
	Client.SetPickingBackendForTesting(std::move(Backend));
	Tests::FTestEditorTransactorOwner History;
	Context.EditorHost = GEditor;
	Context.ReportError = [](std::string Message) { ADD_FAILURE() << Message; };
	// Exercise the same mode dispatch as the viewport panel.
	auto Tick = [&](FLevelEditorViewportInput& Input) {
		return Modes.Tick(Host, Client, View, Input, History.Get());
	};
	auto Click = [&](size_t Index, bool bCtrl, bool bDoubleClick = false) {
		Picker.Point = Index;
		FLevelEditorViewportInput Input;
		Input.bRequestSelection = Input.bLeftMousePressed = Input.bLeftMouseDown = Input.bHovered = true;
		Input.bCtrl = bCtrl;
		Input.bLeftMouseDoubleClicked = bDoubleClick;
		Input.MousePosition = {400, 300};
		ASSERT_TRUE(Tick(Input));
	};
	// The two point boxes precede the hit-testable segment overlays.
	Click(2, false);
	ASSERT_EQ(Context.ElementSelection.GetPrimary().Kind, EEditorSubElementKind::Segment);
	History->Reset();
	Click(2, false, true);
	ASSERT_EQ(Spline->GetNumSplinePoints(), 3u);
	EXPECT_EQ(Context.ElementSelection.GetPrimary(), (FEditorSubElementSelection{EEditorSubElementKind::Point, 1}));
	ASSERT_EQ(History->GetQueueLength(), 1u);
	ASSERT_TRUE(History->Undo());
	EXPECT_EQ(Spline->GetSplinePoints(), Before);
	EXPECT_EQ(Context.ElementSelection.GetPrimary().Kind, EEditorSubElementKind::Segment);
	ASSERT_TRUE(History->Redo());
	EXPECT_EQ(Spline->GetNumSplinePoints(), 3u);
	ASSERT_TRUE(History->Undo());
	FLevelEditorViewportInput Duplicate;
	Duplicate.bCtrl = true;
	Duplicate.PressedKeys = {Durin::EKey::D};
	ASSERT_TRUE(Tick(Duplicate));
	EXPECT_TRUE(Duplicate.PressedKeys.empty());
	EXPECT_EQ(History->GetQueueLength(), 1u);
	EXPECT_TRUE(History->CanRedo());

	Context.ElementSelection.Clear();
	FLevelEditorViewportInput Append;
	Append.PressedKeys = {Durin::EKey::Insert};
	ASSERT_TRUE(Tick(Append));
	EXPECT_EQ(Spline->GetNumSplinePoints(), 3u);
	EXPECT_EQ(Context.ElementSelection.GetPrimary(), (FEditorSubElementSelection{EEditorSubElementKind::Point, 2}));
	ASSERT_TRUE(History->Undo());
	EXPECT_EQ(Spline->GetSplinePoints(), Before);
	EXPECT_TRUE(Context.ElementSelection.GetElements().empty());
	Click(0, false);
	EXPECT_EQ(Modes.GetActiveModeId(), "Select");
	ASSERT_EQ(Context.GetSelectedComponent(), Spline);
	Click(1, true);
	const auto Selected = Context.ElementSelection.GetElements();
	ASSERT_EQ(Selected.size(), 2u);
	ASSERT_TRUE(History->Undo());
	EXPECT_EQ(Context.ElementSelection.GetElements().size(), 1u);
	ASSERT_TRUE(History->Redo());
	EXPECT_EQ(Context.ElementSelection.GetElements(), Selected);
	History->Reset();

	FLevelEditorViewportInput Input;
	Input.PressedKeys = {Durin::EKey::Delete};
	ASSERT_TRUE(Tick(Input));
	EXPECT_TRUE(Input.PressedKeys.empty());
	EXPECT_TRUE(Level->ContainsActor(Actor));
	EXPECT_EQ(Spline->GetSplinePoints(), Before);
	EXPECT_EQ(History->GetQueueLength(), 0u);

	Input = {};
	Tick(Input);
	FSceneView Overlay = View;
	Client.GetTransformGizmo().AppendOverlayPrimitives(Overlay);
	ASSERT_FALSE(Overlay.OverlayPrimitives.empty());
	const auto Axis = FVector3(Overlay.OverlayPrimitives.front().LocalToWorld * FVector4(0.65, 0, 0, 1));
	FVector2f Center, Handle;
	ASSERT_TRUE(SceneViewProjection::ProjectWorldToViewport(View, Start + FVectorConstants::Right * 0.5, Center));
	ASSERT_TRUE(SceneViewProjection::ProjectWorldToViewport(View, Axis, Handle));
	Input.MousePosition = Handle;
	Input.bRequestSelection = Input.bLeftMouseDown = Input.bLeftMousePressed = Input.bHovered = true;
	Tick(Input);
	ASSERT_TRUE(Client.GetTransformGizmo().IsDragging());
	Input.bRequestSelection = Input.bLeftMousePressed = false;
	Input.MousePosition += Math::Normalize(Handle - Center) * 30.0f;
	Tick(Input);
	Input.bLeftMouseDown = false;
	Tick(Input);
	const auto Moved = Spline->GetSplinePoints();
	EXPECT_NE(Moved[0].Position, Before[0].Position);
	EXPECT_NE(Moved[1].Position, Before[1].Position);
	ASSERT_EQ(History->GetQueueLength(), 1u);
	ASSERT_TRUE(History->Undo());
	EXPECT_EQ(Spline->GetSplinePoints(), Before);
	ASSERT_TRUE(History->Redo());
	EXPECT_EQ(Spline->GetSplinePoints(), Moved);

	Click(1, true);
	Input = {};
	Input.PressedKeys = {Durin::EKey::Delete};
	ASSERT_TRUE(Tick(Input));
	ASSERT_EQ(Spline->GetNumSplinePoints(), 1u);
	EXPECT_TRUE(Level->ContainsActor(Actor));
	ASSERT_TRUE(History->Undo());
	EXPECT_EQ(Spline->GetSplinePoints(), Moved);
	Modes.DeactivateAllModes(&Host);
	History->Reset();
	MarkObjectHierarchyAsGarbage(World);
	CollectGarbage(EObjectFlags::Standalone);
}

TEST(FSplineViewportAuthoringTests, AltTranslationDragsOneNewPointInTheSameTransaction)
{
	using namespace Durin;
	using namespace Durin::LevelEditor;
	InitializeDObjectSystem();
	auto* World = NewObject<DWorld>();
	World->SetWorldType(EWorldType::Editor);
	World->InitializeSubsystems();
	auto* Level = NewObject<DLevel>(World, "AltDragLevel");
	ASSERT_TRUE(World->SetCurrentLevel(Level));
	auto* Actor = Level->SpawnActor<AActor>("SplineOwner");
	auto* Spline = Cast<DSplineComponent>(Actor->AddInstanceComponent(DSplineComponent::StaticClass(), "Spline"));
	ASSERT_NE(Spline, nullptr);
	auto Guard = RegisterSplineVisualizer();
	ASSERT_TRUE(Guard.Handle);
	FLevelEditorContext Context;
	Tests::FLevelEditorModeTestHost Host(Context, NewObject<DAssetEditorSubsystem>());
	FActiveLevelState LevelState(Context);
	LevelState.Synchronize(World);
	Context.GetMutableSelectionSet().SelectActor(Actor);
	Host.GetAssetEditorSubsystem()->RegisterEditorModes();
	FEditorModeTools Modes;
	ASSERT_TRUE(Modes.Activate("Select", Host));
	FLevelEditorViewportClient Client;
	Client.InitializeForLevel(Level);
	FSceneView View;
	ASSERT_TRUE(Client.BuildViewMatrices(800, 600, View));
	const auto& Camera = Client.GetCameraTransform();
	const auto Center = Camera.GetLocation() + Camera.GetForwardVector() * 5.0;
	Tests::FTestEditorTransactorOwner History;
	Context.EditorHost = GEditor;
	Context.ReportError = [](std::string Message) { ADD_FAILURE() << Message; };
	struct FCase { int32 Source, Inserted; float Direction; bool bClosed; double Angle = 0.0; };
	for (const FCase Case : {FCase{0, 0, -1, false}, {0, 1, 1, false}, {2, 2, -1, false},
		{2, 3, 1, false}, {1, 1, -1, false}, {1, 2, 1, false}, {0, 3, -1, true}, {0, 1, 1, false, 59.0}, {0, 0, 1, false, 61.0}})
	{
		SCOPED_TRACE(std::format("source {}, insert {}, closed {}", Case.Source, Case.Inserted, Case.bClosed));
		Spline->SetClosedLoop(false);
		const FVector3 Axis = FVectorConstants::Forward;
		const double Angle = Math::DegreesToRadians(Case.Angle);
		const auto Chord = Axis * std::cos(Angle) + FVectorConstants::Right * std::sin(Angle);
		const auto First = Center - Chord * static_cast<double>(Case.Source);
		// In the loop case the closing neighbor lies to the left of point zero.
		ASSERT_TRUE(Spline->SetSplinePoints({FSplinePoint(First), FSplinePoint(First + Chord),
			FSplinePoint(First + (Case.bClosed ? -1.0 : 2.0) * Chord)}));
		Spline->SetClosedLoop(Case.bClosed);
		const FEditorSubElementSelection Source{EEditorSubElementKind::Point, Case.Source};
		const FEditorSubElementSelection Inserted{EEditorSubElementKind::Point, Case.Inserted};
		Context.ElementSelection.Select(Spline, Source);
		History->Reset();
		const auto Before = Spline->GetSplinePoints();
		for (bool bCancel : {true, false})
		{
			FLevelEditorViewportInput Input;
			auto Tick = [&] { return Modes.Tick(Host, Client, View, Input, History.Get()); };
			Tick();
			auto Overlay = View;
			Client.GetTransformGizmo().AppendOverlayPrimitives(Overlay);
			ASSERT_FALSE(Overlay.OverlayPrimitives.empty());
			const auto OnHandle = FVector3(Overlay.OverlayPrimitives.front().LocalToWorld * FVector4(0.7, 0, 0, 1));
			ExpectVectorNear(Client.GetTransformGizmo().GetActiveTarget()->GetTransform().Translation, Center);
			ASSERT_TRUE(SceneViewProjection::ProjectWorldToViewport(View, OnHandle, Input.MousePosition));
			const auto Step = Axis * (static_cast<double>(Case.Direction) * 0.25);
			Input.bAlt = Input.bHovered = Input.bLeftMouseDown = Input.bLeftMousePressed = true;
			ASSERT_TRUE(Tick());
			ASSERT_TRUE(Client.GetTransformGizmo().IsDragging());
			const auto CameraLocation = Camera.GetLocation();
			Input.bFocused = true;
			Input.MouseDelta = {10.0f, 5.0f};
			Client.Update(Level, Actor, Input);
			ExpectVectorNear(Camera.GetLocation(), CameraLocation);
			Input.bLeftMousePressed = false;
			Tick();
			EXPECT_EQ(Spline->GetSplinePoints(), Before);
			ASSERT_TRUE(SceneViewProjection::ProjectWorldToViewport(View, OnHandle + Step, Input.MousePosition));
			ASSERT_TRUE(Tick());
			ASSERT_EQ(Spline->GetNumSplinePoints(), 4u);
			ASSERT_EQ(Context.ElementSelection.GetPrimary(), Inserted);
			const auto Position = Spline->GetSplinePoint(Case.Inserted)->Position;
			ExpectVectorNear(Position, Center + Step, 1.e-5);
			ASSERT_TRUE(Tick());
			ExpectVectorNear(Spline->GetSplinePoint(Case.Inserted)->Position, Position);
			Input.bAlt = false;
			ASSERT_TRUE(SceneViewProjection::ProjectWorldToViewport(View, OnHandle + 2.0 * Step, Input.MousePosition));
			ASSERT_TRUE(Tick());
			ASSERT_EQ(Spline->GetNumSplinePoints(), 4u);
			ExpectVectorNear(Spline->GetSplinePoint(Case.Inserted)->Position - Position, Step, 1.e-5);
			const auto After = Spline->GetSplinePoints();
			Input.bCancel = bCancel;
			Input.bLeftMouseDown = false;
			Tick();
			ASSERT_FALSE(Client.GetTransformGizmo().IsDragging());
			if (!bCancel)
			{
				ASSERT_EQ(History->GetQueueLength(), 1u);
				ASSERT_TRUE(History->Undo());
			}
			else EXPECT_EQ(History->GetQueueLength(), 0u);
			EXPECT_EQ(Spline->GetSplinePoints(), Before);
			EXPECT_EQ(Context.ElementSelection.GetPrimary(), Source);
			if (!bCancel)
			{
				ASSERT_TRUE(History->Redo());
				EXPECT_EQ(Spline->GetSplinePoints(), After);
				EXPECT_EQ(Context.ElementSelection.GetPrimary(), Inserted);
			}
		}
	}
	FLevelEditorViewportInput Orbit;
	Orbit.bAlt = Orbit.bFocused = Orbit.bHovered = Orbit.bLeftMousePressed = Orbit.bLeftMouseDown = true;
	Orbit.MousePosition = {4.0f, 4.0f};
	Orbit.MouseDelta = {20.0f, 10.0f};
	Modes.Tick(Host, Client, View, Orbit, History.Get());
	ASSERT_FALSE(Client.GetTransformGizmo().IsDragging());
	const auto BeforeOrbit = Camera.GetLocation();
	Client.Update(Level, Actor, Orbit);
	EXPECT_NE(Camera.GetLocation(), BeforeOrbit);
	Modes.DeactivateAllModes(&Host);
	History->Reset();
	MarkObjectHierarchyAsGarbage(World);
	CollectGarbage(EObjectFlags::Standalone);
}

TEST(FSplineViewportAuthoringTests, PointEditsRestoreOrderedSelectionOnUndoAndRedo)
{
	InitializeDObjectSystem();
	Durin::DWorld* World = Durin::NewObject<Durin::DWorld>();
	World->SetWorldType(Durin::EWorldType::Editor);
	EXPECT_NO_THROW(World->InitializeSubsystems());
	Durin::DLevel* Level = Durin::NewObject<Durin::DLevel>(World, "SplineEditingLevel");
	ASSERT_TRUE(World->SetCurrentLevel(Level));
	auto* Actor = Level->SpawnActor<Durin::AActor>("SplineActor");
	auto* Spline = Durin::Cast<Durin::DSplineComponent>(Actor->AddInstanceComponent(Durin::DSplineComponent::StaticClass(), "Spline"));
	ASSERT_NE(Spline, nullptr);
	Spline->AddSplinePoint(Durin::FSplinePoint({200.0, 0.0, 0.0}));
	Spline->AddSplinePoint(Durin::FSplinePoint({300.0, 0.0, 0.0}));
	auto PointElement = [](int32 Index) {
		return Durin::LevelEditor::FEditorSubElementSelection{
			Durin::LevelEditor::EEditorSubElementKind::Point, Index};
	};
	Durin::LevelEditor::FLevelEditorContext Context;
	Durin::Tests::FLevelEditorModeTestHost ModeHost(Context, Durin::NewObject<Durin::DAssetEditorSubsystem>());
	Durin::LevelEditor::FActiveLevelState LevelState(Context);
	LevelState.Synchronize(World);
	Context.GetMutableSelectionSet().SelectActor(Actor);
	Context.GetMutableSelectionSet().SelectComponent(Spline);
	Context.ElementSelection.Select(Spline, PointElement(0));
	Context.ElementSelection.Toggle(Spline, PointElement(1));
	ASSERT_EQ(Context.ElementSelection.GetElements().size(), 2u);
	auto Point = *Spline->GetSplinePoint(0);
	Point.Position.y = 6.0;
	ASSERT_TRUE(Spline->SetSplinePoint(0, Point));
	EXPECT_EQ(Context.ElementSelection.GetElements().size(), 2u);
	ASSERT_TRUE(Spline->MoveSplinePoint(0, 2));
	EXPECT_EQ(Context.ElementSelection.GetElements().size(), 2u);
	Context.ElementSelection.Select(Spline, PointElement(3));
	Context.ElementSelection.Toggle(Spline, PointElement(2));
	const auto BeforeSelection = Context.ElementSelection.GetElements();
	const auto OrderedPoints = Spline->GetSplinePoints();
	Durin::Tests::FTestEditorTransactorOwner Transactions;

	Durin::LevelEditor::FEditorModeTools Manager;
	auto Guard = RegisterSplineVisualizer();
	ASSERT_TRUE(Guard.Handle);
	ModeHost.GetAssetEditorSubsystem()->RegisterEditorModes();
	ASSERT_TRUE(Manager.Activate("Select", ModeHost));
	const Durin::LevelEditor::FTransformGizmoTargetSet Targets = Manager.GetActiveMode()->GetGizmoTargets(ModeHost);
	ASSERT_EQ(Targets.Targets.size(), 2u);
	EXPECT_EQ(Targets.Targets[0]->GetCapabilities(), Durin::LevelEditor::ETransformGizmoCapability::All);

	Durin::LevelEditor::FLevelEditorViewportClient Client;
	Durin::FSceneView View;
	ASSERT_TRUE(Client.CalcSceneView(800, 600, View));
	Durin::LevelEditor::FLevelEditorViewportInput Input;
	Input.PressedKeys = {Durin::EKey::Delete};
	ASSERT_TRUE(Manager.Tick(ModeHost, Client, View, Input, Transactions.Get()));
	EXPECT_EQ(Spline->GetNumSplinePoints(), 2u);
	ASSERT_EQ(Transactions->GetQueueLength(), 1u);
	const auto* Delete = Transactions->GetTransaction(0);
	ASSERT_NE(Delete, nullptr);
	EXPECT_EQ(Delete->GetRecordCount(), 2u);
	EXPECT_TRUE(Delete->ContainsObject(Spline));
	EXPECT_EQ(Context.ElementSelection.GetElements(), std::vector{PointElement(1)});
	const auto DeletedPoints = Spline->GetSplinePoints();
	Context.ElementSelection.Toggle(Spline, PointElement(0));
	Input.PressedKeys = {Durin::EKey::Delete};
	Manager.Tick(ModeHost, Client, View, Input, Transactions.Get());
	EXPECT_EQ(Spline->GetSplinePoints(), DeletedPoints);
	EXPECT_EQ(Transactions->GetQueueLength(), 1u);
	Context.ElementSelection.Toggle(Spline, PointElement(0));
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_EQ(Spline->GetNumSplinePoints(), 4u);
	EXPECT_EQ(Spline->GetSplinePoints(), OrderedPoints);
	EXPECT_EQ(Context.ElementSelection.GetElements(), BeforeSelection);
	EXPECT_EQ(Context.ElementSelection.GetPrimary(), BeforeSelection.back());
	ASSERT_TRUE(Transactions->Redo());
	EXPECT_EQ(Spline->GetSplinePoints(), DeletedPoints);
	EXPECT_EQ(Context.ElementSelection.GetElements(), std::vector{PointElement(1)});
	ASSERT_TRUE(Transactions->Undo());

	ASSERT_TRUE(Durin::LevelEditor::InsertSplinePointOnSegment(Context.ElementSelection, *Spline, 0, 0.5, true));
	EXPECT_EQ(Context.ElementSelection.GetElements(), std::vector{PointElement(1)});
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_EQ(Spline->GetSplinePoints(), OrderedPoints);
	EXPECT_EQ(Context.ElementSelection.GetElements(), BeforeSelection);
	ASSERT_TRUE(Transactions->Redo());
	EXPECT_EQ(Context.ElementSelection.GetElements(), std::vector{PointElement(1)});
	ASSERT_TRUE(Transactions->Undo());

	Input = {};
	Input.PressedKeys = {Durin::EKey::Insert};
	ASSERT_TRUE(Manager.Tick(ModeHost, Client, View, Input, Transactions.Get()));
	EXPECT_EQ(Context.ElementSelection.GetElements(), std::vector{PointElement(4)});
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_EQ(Context.ElementSelection.GetElements(), BeforeSelection);
	ASSERT_TRUE(Transactions->Redo());
	EXPECT_EQ(Context.ElementSelection.GetElements(), std::vector{PointElement(4)});

	ASSERT_TRUE(Transactions->Undo());
	Input = {};
	Input.bCtrl = true;
	Input.PressedKeys = {Durin::EKey::D};
	ASSERT_TRUE(Manager.Tick(ModeHost, Client, View, Input, Transactions.Get()));
	const std::vector Duplicates{PointElement(5), PointElement(3)};
	EXPECT_EQ(Context.ElementSelection.GetElements(), Duplicates);
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_EQ(Context.ElementSelection.GetElements(), BeforeSelection);
	ASSERT_TRUE(Transactions->Redo());
	EXPECT_EQ(Context.ElementSelection.GetElements(), Duplicates);

	Context.ElementSelection.Select(Spline, PointElement(0));
	Input = {};
	Input.bCancel = true;
	ASSERT_TRUE(Manager.Tick(ModeHost, Client, View, Input, Transactions.Get()));
	EXPECT_TRUE(Context.ElementSelection.GetElements().empty());
	EXPECT_EQ(Manager.GetActiveModeId(), "Select");
	EXPECT_EQ(Context.GetSelectedComponent(), Spline);
	Manager.DeactivateAllModes(&ModeHost);
	Durin::MarkObjectHierarchyAsGarbage(World);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FSplineViewportAuthoringTests, PointDragRestoresBothComponentsAcrossReorders)
{
	using namespace Durin;
	using namespace Durin::LevelEditor;
	InitializeDObjectSystem();
	auto* World = NewObject<DWorld>();
	World->SetWorldType(EWorldType::Editor);
	ASSERT_NO_THROW(World->InitializeSubsystems());
	auto* Level = NewObject<DLevel>(World, "SplineUndoLevel");
	ASSERT_TRUE(World->SetCurrentLevel(Level));
	auto* Actor = Level->SpawnActor<AActor>("SplineUndoActor");
	auto* Spline = Cast<DSplineComponent>(Actor->AddInstanceComponent(DSplineComponent::StaticClass(), "Spline"));
	ASSERT_NE(Spline, nullptr);
	Spline->SetFlags(EObjectFlags::Transactional);
	auto* Second = Cast<DSplineComponent>(Actor->AddInstanceComponent(DSplineComponent::StaticClass(), "SecondSpline"));
	ASSERT_NE(Second, nullptr);

	FLevelEditorViewportClient Client;
	FSceneView View;
	ASSERT_TRUE(Client.BuildViewMatrices(800, 600, View));
	const auto& Camera = Client.GetCameraTransform();
	const FVector3 Start = Camera.GetLocation() + Camera.GetForwardVector() * 5.0;
	ASSERT_TRUE(Spline->SetSplinePoints({FSplinePoint(Start), FSplinePoint(Start + FVectorConstants::Right)}));
	const FVector3 SecondStart = Start + FVectorConstants::Right * 0.5;
	ASSERT_TRUE(Second->SetSplinePoints({FSplinePoint(SecondStart), FSplinePoint(SecondStart + FVectorConstants::Right)}));
	FLevelEditorContext Context;
	Durin::Tests::FLevelEditorModeTestHost ModeHost(Context, Durin::NewObject<Durin::DAssetEditorSubsystem>());
	Durin::LevelEditor::FActiveLevelState LevelState(Context);
	LevelState.Synchronize(World);
	Context.GetMutableSelectionSet().SelectActor(Actor);
	Context.ElementSelection.Select(Spline, {EEditorSubElementKind::Point, 0});
	FEditorModeTools Manager;
	auto Guard = RegisterSplineVisualizer();
	ASSERT_TRUE(Guard.Handle);
	ModeHost.GetAssetEditorSubsystem()->RegisterEditorModes();
	ASSERT_TRUE(Manager.Activate("Select", ModeHost));
	auto InitialPoint = *Spline->GetSplinePoint(0);
	InitialPoint.TangentMode = ESplineTangentMode::ManualAligned;
	InitialPoint.ArriveTangent = FVectorConstants::Right;
	InitialPoint.LeaveTangent = FVectorConstants::Right * 2.0;
	ASSERT_TRUE(Spline->SetSplinePoint(0, InitialPoint));
	EXPECT_EQ(Spline->GetSplinePoint(0)->ArriveTangent, InitialPoint.ArriveTangent);
	Context.ElementSelection.Select(Spline, {EEditorSubElementKind::LeaveTangent, 0});
	const auto Handles = Manager.GetActiveMode()->GetGizmoTargets(ModeHost);
	ASSERT_EQ(Handles.Targets.size(), 1u);
	const auto InitialHandle = Handles.Targets.front()->GetTransform();
	auto MovedHandle = InitialHandle;
	MovedHandle.Translation += FVectorConstants::Right;
	const auto RestoreHandle = Handles.Targets.front()->Options.GetRestoreTransform();
	Handles.Targets.front()->SetTransform(MovedHandle);
	Handles.Targets.front()->SetTransform(RestoreHandle, {.bRestore = true});
	EXPECT_EQ(*Spline->GetSplinePoint(0), InitialPoint);
	auto EqualTangents = InitialPoint;
	EqualTangents.ArriveTangent = EqualTangents.LeaveTangent;
	ASSERT_TRUE(Spline->SetSplinePoint(0, EqualTangents));
	// The displayed leave tangent still matches, but its coupled arrive tangent changed.
	ASSERT_TRUE(Handles.Targets.front()->Options.MatchesRestoreTransform);
	EXPECT_FALSE(Handles.Targets.front()->Options.MatchesRestoreTransform(RestoreHandle));
	const auto RestoreAlignedHandle = Handles.Targets.front()->Options.GetRestoreTransform();
	EXPECT_TRUE(Handles.Targets.front()->Options.MatchesRestoreTransform(RestoreAlignedHandle));
	Handles.Targets.front()->SetTransform(MovedHandle);
	Handles.Targets.front()->SetTransform(RestoreAlignedHandle, {.bRestore = true});
	EXPECT_EQ(*Spline->GetSplinePoint(0), EqualTangents);
	ASSERT_TRUE(Spline->SetSplinePoint(0, InitialPoint));

	// Drive the same tangent through two separately recorded gestures.
	{
		Tests::FTestEditorTransactorOwner History;
		Spline->ClearFlags(EObjectFlags::Transactional);
		ASSERT_TRUE(Client.GetTransformGizmo().Update(Handles, View, {}, History.Get()));
		TStrongObjectPtr<DTransformProxy> Proxy(Client.GetTransformGizmo().GetActiveTarget());
		ASSERT_NE(Proxy.Get(), nullptr);
		const auto DragTangent = [&](const FVector3& Offset) {
			TStrongObjectPtr<DTransformGizmoStateTarget> State(NewObject<DTransformGizmoStateTarget>());
			State->Initialize(Proxy.Get(), FTransformGizmoTransactionProvider(History.Get()), "Move spline tangent");
			ASSERT_TRUE(State->BeginUpdate());
			auto Frame = Proxy->GetTransform();
			Frame.Translation += Offset;
			Proxy->SetTransform(Frame);
			ASSERT_TRUE(State->EndUpdate());
		};
		DragTangent(FVectorConstants::Right);
		const auto First = *Spline->GetSplinePoint(0);
		DragTangent(FVectorConstants::Up);
		const auto SecondDrag = *Spline->GetSplinePoint(0);
		ASSERT_NE(First.LeaveTangent, InitialPoint.LeaveTangent);
		ASSERT_NE(SecondDrag.LeaveTangent, First.LeaveTangent);
		ASSERT_EQ(History->GetQueueLength(), 2u);
		EXPECT_EQ(History->GetTransaction(0)->GetRecordCount(), 1u);
		EXPECT_TRUE(History->GetTransaction(0)->ContainsObject(Spline));
		ASSERT_TRUE(History->Undo());
		EXPECT_EQ(*Spline->GetSplinePoint(0), First);
		ASSERT_TRUE(History->Undo());
		EXPECT_EQ(*Spline->GetSplinePoint(0), InitialPoint);
		ASSERT_TRUE(History->Redo());
		EXPECT_EQ(*Spline->GetSplinePoint(0), First);
		ASSERT_TRUE(History->Redo());
		EXPECT_EQ(*Spline->GetSplinePoint(0), SecondDrag);
		Spline->SetFlags(EObjectFlags::Transactional);
	}

	Context.ElementSelection.Select(Spline, {EEditorSubElementKind::Point, 0});
	auto Targets = Manager.GetActiveMode()->GetGizmoTargets(ModeHost);
	Context.ElementSelection.Select(Second, {EEditorSubElementKind::Point, 0});
	const auto SecondTargets = Manager.GetActiveMode()->GetGizmoTargets(ModeHost);
	ASSERT_EQ(SecondTargets.Targets.size(), 1u);
	Targets.Targets.push_back(SecondTargets.Targets.front());
	ASSERT_EQ(Targets.Targets.size(), 2u);

	auto& Gizmo = Client.GetTransformGizmo();
	FLevelEditorViewportInput Input;
	Input.ViewportSize = {800.0f, 600.0f};
	ASSERT_TRUE(Gizmo.Update(Targets, View, Input, nullptr));
	FSceneView Overlay = View;
	Gizmo.AppendOverlayPrimitives(Overlay);
	ASSERT_FALSE(Overlay.OverlayPrimitives.empty());
	const FVector3 HandlePoint(Overlay.OverlayPrimitives.front().LocalToWorld * FVector4(0.65, 0.0, 0.0, 1.0));
	FVector2f CenterScreen, HandleScreen;
	ASSERT_TRUE(SceneViewProjection::ProjectWorldToViewport(View, Math::Lerp(Start, SecondStart, 0.5), CenterScreen));
	ASSERT_TRUE(SceneViewProjection::ProjectWorldToViewport(View, HandlePoint, HandleScreen));

	Tests::FTestEditorTransactorOwner Transactions;
	Input.bFocused = Input.bHovered = Input.bLeftMousePressed = Input.bLeftMouseDown = true;
	Input.MousePosition = HandleScreen;
	ASSERT_TRUE(Gizmo.Update(Targets, View, Input, Transactions.Get()));
	ASSERT_TRUE(Gizmo.IsDragging());
	Input.bLeftMousePressed = false;
	Input.MousePosition += Math::Normalize(HandleScreen - CenterScreen) * 30.0f;
	const auto CheckFrame = [&] {
		EXPECT_NE(Spline->GetSplinePoint(0)->Position, Start);
		EXPECT_NE(Second->GetSplinePoint(0)->Position, SecondStart);
	};
	uint32 Notifications = 0;
	const auto FirstListener = Spline->AddSplineMutationListener([&](ESplineChangeFlags, auto) { ++Notifications; CheckFrame(); });
	const auto SecondListener = Second->AddSplineMutationListener([&](ESplineChangeFlags, auto) { ++Notifications; CheckFrame(); });
	const bool bMoved = Gizmo.Update(Targets, View, Input, Transactions.Get());
	Spline->RemoveSplineMutationListener(FirstListener);
	Second->RemoveSplineMutationListener(SecondListener);
	ASSERT_TRUE(bMoved);
	EXPECT_EQ(Notifications, 2u);
	Input.bLeftMouseDown = false;
	ASSERT_TRUE(Gizmo.Update(Targets, View, Input, Transactions.Get()));
	ASSERT_NE(Transactions->GetTransaction(0), nullptr);
	EXPECT_EQ(Transactions->GetTransaction(0)->GetRecordCount(), 2u);
	EXPECT_TRUE(Transactions->GetTransaction(0)->ContainsObject(Spline));
	EXPECT_TRUE(Transactions->GetTransaction(0)->ContainsObject(Second));
	ASSERT_EQ(Transactions->GetQueueLength(), 1u);
	EXPECT_TRUE(Transactions->GetTransaction(0)->ContainsObject(Spline));
	EXPECT_TRUE(Transactions->GetTransaction(0)->ContainsObject(Second));
	const FVector3 Dragged = Spline->GetSplinePoint(0)->Position;
	ASSERT_GT(Math::Length(Dragged - Start), 1.e-3);
	const FVector3 SecondDragged = Second->GetSplinePoint(0)->Position;
	ASSERT_GT(Math::Length(SecondDragged - SecondStart), 1.e-3);

	{
		Durin::FScopedTransaction Scope("Reorder spline points");
		ASSERT_TRUE(Spline->Modify(false));
		ASSERT_TRUE(Spline->MoveSplinePoint(0, 1));
	}
	ASSERT_TRUE(Transactions->Undo());
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_EQ(Spline->GetSplinePoint(0)->Position, Start);
	EXPECT_EQ(Second->GetSplinePoint(0)->Position, SecondStart);
	ASSERT_TRUE(Transactions->Redo());
	EXPECT_EQ(Spline->GetSplinePoint(0)->Position, Dragged);
	EXPECT_EQ(Second->GetSplinePoint(0)->Position, SecondDragged);

	auto Other = *Spline->GetSplinePoint(1);
	Other.Position = Dragged;
	Other.Scale = Spline->GetSplinePoint(0)->Scale;
	Other.Rotation = Spline->GetSplinePoint(0)->Rotation;
	Other.LeaveTangent.y = 2.0;
	ASSERT_TRUE(Spline->SetSplinePoint(1, Other));
	ASSERT_TRUE(Spline->MoveSplinePoint(0, 1));
	const auto ExternallyReordered = Spline->GetSplinePoints();
	EXPECT_TRUE(Transactions->CanUndo());
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_EQ(Spline->GetSplinePoint(0)->Position, Start);
	EXPECT_EQ(Second->GetSplinePoint(0)->Position, SecondStart);
	ASSERT_TRUE(Transactions->Redo());
	EXPECT_EQ(Spline->GetSplinePoints(), ExternallyReordered);
	EXPECT_EQ(Second->GetSplinePoint(0)->Position, SecondDragged);

	Manager.DeactivateAllModes(&ModeHost);
	MarkObjectHierarchyAsGarbage(World);
	CollectGarbage(EObjectFlags::Standalone);
}

TEST(FSplineViewportAuthoringTests, TangentEditMakesSavedMapEligibleForSave)
{
	using namespace Durin;
	using namespace Durin::LevelEditor;
	InitializeDObjectSystem();
	Testing::FScopedMountRegistryFixture MountFixture;
	const auto Root = Testing::CreateTestFixtureDirectory("SplineTangentSave");
	Testing::RegisterMountPointForTests("/SplineTangentSave/", Root.generic_string() + "/");
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/SplineTangentSave/Level", Path));
	DWorld* World = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, World));
	World->SetWorldType(EWorldType::Editor);
	World->InitializeSubsystems();
	auto* Level = NewObject<DLevel>(World, "PersistentLevel");
	ASSERT_TRUE(World->SetCurrentLevel(Level));
	auto* Actor = Level->SpawnActor<AActor>("SplineActor");
	auto* Spline = Cast<DSplineComponent>(Actor->AddInstanceComponent(DSplineComponent::StaticClass(), "Spline"));
	ASSERT_NE(Spline, nullptr);
	auto* Package = Level->GetPackage();
	ASSERT_TRUE(SavePackage(Package));
	Tests::FTestEditorTransactorOwner History;
	FLevelEditorContext Context;
	Durin::Tests::FLevelEditorModeTestHost Editor(Context);
	Durin::LevelEditor::FActiveLevelState LevelState(Context);
	LevelState.Synchronize(World);
	Context.GetMutableSelectionSet().SelectActor(Actor);
	Context.ElementSelection.Select(Spline, {EEditorSubElementKind::Point, 0});
	auto IsPendingSave = [&] { return std::ranges::contains(FEditorFileUtils::GetDirtyPackages(true, false), Package); };
	EXPECT_FALSE(IsPendingSave());
	ASSERT_TRUE(SetSelectedSplineTangentMode(Editor, *Spline, true, ESplineTangentMode::ManualBroken));
	EXPECT_TRUE(IsPendingSave());
	ASSERT_TRUE(History->Undo());
	EXPECT_FALSE(IsPendingSave());
	ASSERT_TRUE(History->Redo());
	EXPECT_TRUE(IsPendingSave());
	History->Reset();
	EXPECT_TRUE(UnloadPackage(Package, EAssetPackageUnloadPolicy::DiscardUnsaved));
}

TEST(FSplineViewportAuthoringTests, AligningTangentsRecordsTheModeAndBothOriginalTangents)
{
	using namespace Durin;
	using namespace Durin::LevelEditor;
	InitializeDObjectSystem();
	auto* World = NewObject<DWorld>();
	World->SetWorldType(EWorldType::Editor);
	ASSERT_NO_THROW(World->InitializeSubsystems());
	auto* Level = NewObject<DLevel>(World, "SplineTangentModeLevel");
	ASSERT_TRUE(World->SetCurrentLevel(Level));
	auto* Actor = Level->SpawnActor<AActor>("SplineTangentModeActor");
	auto* Spline = Cast<DSplineComponent>(Actor->AddInstanceComponent(DSplineComponent::StaticClass(), "Spline"));
	ASSERT_NE(Spline, nullptr);
	FSplinePoint First(FVector3(0.0));
	First.TangentMode = ESplineTangentMode::ManualBroken;
	First.ArriveTangent = FVector3(1.0, 2.0, 3.0);
	First.LeaveTangent = FVector3(0.0);
	FSplinePoint Second(FVector3(4.0, 0.0, 0.0));
	Second.TangentMode = ESplineTangentMode::ManualBroken;
	Second.ArriveTangent = FVector3(-1.0, 0.0, 0.0);
	Second.LeaveTangent = FVector3(0.0, 2.0, 0.0);
	ASSERT_TRUE(Spline->SetSplinePoints({First, Second}));
	const auto Before = Spline->GetSplinePoints();

	FLevelEditorContext Context;
	Durin::Tests::FLevelEditorModeTestHost ModeHost(Context, Durin::NewObject<Durin::DAssetEditorSubsystem>());
	Durin::LevelEditor::FActiveLevelState LevelState(Context);
	LevelState.Synchronize(World);
	Context.GetMutableSelectionSet().SelectActor(Actor);
	Context.ElementSelection.Select(Spline, {EEditorSubElementKind::Point, 0});
	Context.ElementSelection.Toggle(Spline, {EEditorSubElementKind::Point, 1});
	Tests::FTestEditorTransactorOwner History;
	FLevelEditorViewportClient Client;
	FSceneView View;
	ASSERT_TRUE(Client.BuildViewMatrices(800, 600, View));
	FEditorModeTools Manager;
	auto Guard = RegisterSplineVisualizer();
	ASSERT_TRUE(Guard.Handle);
	ModeHost.GetAssetEditorSubsystem()->RegisterEditorModes();
	ASSERT_TRUE(Manager.Activate("Select", ModeHost));
	const auto Targets = Manager.GetActiveMode()->GetGizmoTargets(ModeHost);
	ASSERT_TRUE(Client.GetTransformGizmo().Update(Targets, View, {}, History.Get()));
	auto* Proxy = Client.GetTransformGizmo().GetActiveTarget();
	ASSERT_NE(Proxy, nullptr);
	TStrongObjectPtr<DTransformGizmoStateTarget> State(NewObject<DTransformGizmoStateTarget>());
	State->Initialize(Proxy, FTransformGizmoTransactionProvider(History.Get()), "Move spline points");
	ASSERT_TRUE(State->BeginUpdate());
	auto Frame = Proxy->GetTransform();
	Frame.Translation.y += 1.0;
	Proxy->SetTransform(Frame);
	ASSERT_NE(Spline->GetSplinePoints(), Before);
	Durin::LevelEditor::FLevelViewportActions ViewportActions;
	Context.Viewport = &ViewportActions;
	ViewportActions.CancelTransform = [&] {
		State->CancelUpdate();
		return !State->IsCancelPending();
	};
	EXPECT_FALSE(SetSelectedSplineTangentMode(ModeHost, *Spline, true, ESplineTangentMode::ManualBroken));
	ASSERT_TRUE(History->IsActive());
	ASSERT_TRUE(SetSelectedSplineTangentMode(ModeHost, *Spline, true, ESplineTangentMode::ManualAligned));
	EXPECT_FALSE(State->IsCancelPending());
	const auto Aligned = Spline->GetSplinePoints();
	for (size_t Index = 0; Index < Before.size(); ++Index)
	{
		EXPECT_EQ(Aligned[Index].TangentMode, ESplineTangentMode::ManualAligned);
		EXPECT_EQ(Aligned[Index].ArriveTangent, Before[Index].LeaveTangent);
		EXPECT_EQ(Aligned[Index].LeaveTangent, Before[Index].LeaveTangent);
		EXPECT_EQ(Aligned[Index].Position, Before[Index].Position);
	}
	ASSERT_EQ(History->GetQueueLength(), 1u);
	EXPECT_EQ(History->GetTransaction(0)->GetRecordCount(), 1u);
	ASSERT_TRUE(History->Undo());
	EXPECT_EQ(Spline->GetSplinePoints(), Before);
	ASSERT_TRUE(History->Redo());
	EXPECT_EQ(Spline->GetSplinePoints(), Aligned);

	Context.Viewport = nullptr;
	auto LegacyAligned = *Spline->GetSplinePoint(1);
	LegacyAligned.ArriveTangent = FVector3(0.0, 3.0, 0.0);
	ASSERT_TRUE(Spline->SetSplinePoint(1, LegacyAligned));
	Context.ElementSelection.Select(Spline, {EEditorSubElementKind::Point, 1});
	ASSERT_TRUE(SetSelectedSplineTangentMode(ModeHost, *Spline, true, ESplineTangentMode::ManualAligned));
	EXPECT_EQ(Spline->GetSplinePoints(), Aligned);
	ASSERT_EQ(History->GetQueueLength(), 2u);
	ASSERT_TRUE(History->Undo());
	EXPECT_EQ(*Spline->GetSplinePoint(1), LegacyAligned);
	ASSERT_TRUE(History->Redo());
	EXPECT_EQ(Spline->GetSplinePoints(), Aligned);
	Manager.DeactivateAllModes(&ModeHost);
	MarkObjectHierarchyAsGarbage(World);
	CollectGarbage(EObjectFlags::Standalone);
}

TEST(FSplineViewportAuthoringTests, VisualizerRotatesAndScalesSelectedPointsAroundTheirSharedPivot)
{
	using namespace Durin;
	using namespace Durin::LevelEditor;
	InitializeDObjectSystem();
	auto* World = NewObject<DWorld>();
	World->SetWorldType(EWorldType::Editor);
	World->InitializeSubsystems();
	auto* Level = NewObject<DLevel>(World, "SplineGroupDragLevel");
	ASSERT_TRUE(World->SetCurrentLevel(Level));
	auto* Actor = Level->SpawnActor<AActor>("SplineActor");
	auto* Spline = Cast<DSplineComponent>(Actor->AddInstanceComponent(DSplineComponent::StaticClass(), "Spline"));
	ASSERT_NE(Spline, nullptr);
	ASSERT_TRUE(Spline->SetSplinePoints({FSplinePoint(FVector3(2, 1, 0)), FSplinePoint(FVector3(4, 1, 0)),
		FSplinePoint(FVector3(8, 1, 0))}));
	const auto Before = Spline->GetSplinePoints();
	FLevelEditorContext Context;
	Tests::FLevelEditorModeTestHost Host(Context, NewObject<DAssetEditorSubsystem>());
	FActiveLevelState LevelState(Context);
	LevelState.Synchronize(World);
	auto Guard = RegisterSplineVisualizer();
	Context.GetMutableSelectionSet().SelectActor(Actor);
	Context.ElementSelection.Select(Spline, {EEditorSubElementKind::Point, 0});
	Context.ElementSelection.Toggle(Spline, {EEditorSubElementKind::Point, 1});
	const auto Visualizer = FLevelEditorCustomizationRegistry::Get().FindComponentVisualizer(Spline->GetClass());
	ASSERT_TRUE(Visualizer);
	const auto* Interaction = Visualizer->GetInteraction();
	const auto Targets = Interaction->GetGizmoTargets(Host);
	ASSERT_EQ(Targets.Targets.size(), 2u);
	FTransform Start;
	Start.Translation = {3, 1, 0};
	FLevelEditorViewportClient Viewport;
	ASSERT_TRUE(Interaction->TrackingStarted(Host, Viewport, Targets, Start, false));
	FViewportTransformDelta Step;
	Step.Rotation = Math::MakeQuaternionFromAxisAngleRadians(Math::DegreesToRadians(90.0), FVector3(0, 0, 1));
	Step.Scale = FVector3(1.0);
	ASSERT_TRUE(Interaction->HandleInputDelta(Viewport, Step));
	ExpectVectorNear(Spline->GetSplinePoint(0)->Position, {3, -1, 0});
	ExpectVectorNear(Spline->GetSplinePoint(1)->Position, {3, 3, 0});
	for (uint32 Index : {0u, 1u})
	{
		ExpectVectorNear(Spline->GetSplinePoint(Index)->Scale, FVector3(2.0));
		ExpectVectorNear(Spline->GetSplinePoint(Index)->Rotation * FVector3(1, 0, 0), {0, 1, 0});
	}
	EXPECT_EQ(*Spline->GetSplinePoint(2), Before[2]);
	Interaction->TrackingStopped(Viewport, EVisualizerTrackingEnd::CanceledWithoutReplay);
	EXPECT_EQ(Spline->GetSplinePoints(), Before);
	MarkObjectHierarchyAsGarbage(World);
	CollectGarbage(EObjectFlags::Standalone);
}

TEST(FSplineViewportAuthoringTests, PointAndTangentDragsRecordOneComponentAndCancelPreservesRedo)
{
	using namespace Durin;
	using namespace Durin::LevelEditor;
	InitializeDObjectSystem();
	auto* World = NewObject<DWorld>();
	World->SetWorldType(EWorldType::Editor);
	ASSERT_NO_THROW(World->InitializeSubsystems());
	auto* Level = NewObject<DLevel>(World, "SplineRangeDragLevel");
	ASSERT_TRUE(World->SetCurrentLevel(Level));
	auto* Actor = Level->SpawnActor<AActor>("SplineRangeDragActor");
	auto* Spline = Cast<DSplineComponent>(Actor->AddInstanceComponent(DSplineComponent::StaticClass(), "Spline"));
	ASSERT_NE(Spline, nullptr);

	FLevelEditorContext Context;
	Durin::Tests::FLevelEditorModeTestHost ModeHost(Context, Durin::NewObject<Durin::DAssetEditorSubsystem>());
	Durin::LevelEditor::FActiveLevelState LevelState(Context);
	LevelState.Synchronize(World);
	Context.GetMutableSelectionSet().SelectActor(Actor);
	Context.GetMutableSelectionSet().SelectComponent(Spline);
	FLevelEditorViewportClient Client;
	FLevelViewportActions ViewportActions;
	Context.Viewport = &ViewportActions;
	ViewportActions.EndModeTransform = [&](const auto& Mode, bool bDeactivating) { Client.EndModeTransform(Mode, ModeHost, bDeactivating); };
	FEditorModeTools Manager;
	auto Guard = RegisterSplineVisualizer();
	ASSERT_TRUE(Guard.Handle);
	ModeHost.GetAssetEditorSubsystem()->RegisterEditorModes();
	ASSERT_TRUE(Manager.Activate("Select", ModeHost));
	struct FDragCase
	{
		EEditorSubElementKind Kind;
		uint32 EditedPoints;
	};
	constexpr std::array Cases{
		FDragCase{EEditorSubElementKind::Point, 1},
		FDragCase{EEditorSubElementKind::Point, 2},
		FDragCase{EEditorSubElementKind::Point, 4},
		FDragCase{EEditorSubElementKind::ArriveTangent, 1},
		FDragCase{EEditorSubElementKind::LeaveTangent, 1},
	};
	std::array<size_t, Cases.size()> SmallHistorySizes{};
	for (size_t CaseIndex = 0; CaseIndex < Cases.size(); ++CaseIndex)
	{
		for (const size_t Count : {size_t{8}, size_t{128}})
		{
			const auto [Kind, EditedPoints] = Cases[CaseIndex];
			SCOPED_TRACE(std::format("case {}, curve points {}", CaseIndex, Count));
			FSceneView View;
			ASSERT_TRUE(Client.BuildViewMatrices(800, 600, View));
			const auto& Camera = Client.GetCameraTransform();
			const FVector3 Start = Camera.GetLocation() + Camera.GetForwardVector() * 5.0;
			std::vector<FSplinePoint> Points;
			Points.reserve(Count);
			for (size_t Index = 0; Index < Count; ++Index)
				Points.emplace_back(Start + FVectorConstants::Right * (0.5 * static_cast<double>(Index)));
			const bool bTangent = Kind != EEditorSubElementKind::Point;
			const uint32 First = bTangent ? 1 : 0;
			if (bTangent)
			{
				auto& Point = Points[First];
				Point.TangentMode = ESplineTangentMode::ManualAligned;
				Point.ArriveTangent = FVectorConstants::Right;
				Point.LeaveTangent = Kind == EEditorSubElementKind::ArriveTangent
					? FVectorConstants::Right * 2.0 : Point.ArriveTangent;
			}
			ASSERT_TRUE(Spline->SetSplinePoints(std::move(Points)));
			const auto ReadEditedPoints = [&] {
				const auto Begin = Spline->GetSplinePoints().begin() + First;
				return std::vector<FSplinePoint>(Begin, Begin + EditedPoints);
			};
			const auto Before = ReadEditedPoints();
			const auto BeforeCurve = Spline->GetSplinePoints();
			const auto Unselected = *Spline->GetSplinePoint(static_cast<uint32>(Count - 1));
			auto& Gizmo = Client.GetTransformGizmo();
			Tests::FTestEditorTransactorOwner Transactions;
			FLevelEditorViewportInput Input;
			std::vector<std::vector<FSplinePoint>> ObservedPoints;
			bool bRecordingAtLastMutation = false;
			bool bReplayingAtLastMutation = false;
			struct FMutationSubscription
			{
				DSplineComponent& Spline;
				uint64 Id;
				~FMutationSubscription() { Spline.RemoveSplineMutationListener(Id); }
			} Subscription{*Spline, Spline->AddSplineMutationListener([&](ESplineChangeFlags Flags, auto Evaluation) {
				EXPECT_EQ(Evaluation, Spline->GetEvaluationData());
				EXPECT_TRUE(EnumHasAnyFlags(Flags, ESplineChangeFlags::Geometry));
				bRecordingAtLastMutation = GUndo && GUndo->GetContext().OperationId != 0;
				bReplayingAtLastMutation = GIsTransacting;
				ObservedPoints.push_back(ReadEditedPoints());
				for (const auto& Point : ObservedPoints.back())
					EXPECT_EQ(Spline->GetLocationAtSplineInputKey(Point.InputKey), Point.Position);
			})};
			auto Drag = [&] {
				Context.ElementSelection.Select(Spline, {Kind, static_cast<int32>(First)});
				for (uint32 Index = 1; Index < EditedPoints; ++Index)
					Context.ElementSelection.Toggle(Spline, {Kind, static_cast<int32>(First + Index)});
				const auto Targets = Manager.GetActiveMode()->GetGizmoTargets(ModeHost);
				ASSERT_EQ(Targets.Targets.size(), EditedPoints);
				const auto ActiveIndex = Transactions->GetQueueLength() - Transactions->GetUndoCount();
				ObservedPoints.clear();
				Input = {};
				Input.ViewportSize = {800.0f, 600.0f};
				ASSERT_TRUE(Gizmo.Update(Targets, View, Input, Transactions.Get()));
				FSceneView Overlay = View;
				Gizmo.AppendOverlayPrimitives(Overlay);
				ASSERT_FALSE(Overlay.OverlayPrimitives.empty());
				const FVector3 HandlePoint(Overlay.OverlayPrimitives.front().LocalToWorld * FVector4(0.65, 0.0, 0.0, 1.0));
				FVector2f CenterScreen, HandleScreen;
				FVector3 Center(0.0);
				for (const auto& Target : Targets.Targets) Center += Target->GetTransform().Translation;
				Center /= static_cast<double>(Targets.Targets.size());
				ASSERT_TRUE(SceneViewProjection::ProjectWorldToViewport(View, Center, CenterScreen));
				ASSERT_TRUE(SceneViewProjection::ProjectWorldToViewport(View, HandlePoint, HandleScreen));
				Input.bFocused = Input.bHovered = Input.bLeftMousePressed = Input.bLeftMouseDown = true;
				Input.MousePosition = HandleScreen;
				ASSERT_TRUE(Manager.GetActiveMode()->Tick(ModeHost, Client, View, Input, Transactions.Get()));
				ASSERT_TRUE(Gizmo.IsDragging());
				Input.bLeftMousePressed = false;
				const auto Direction = Math::Normalize(HandleScreen - CenterScreen);
				for (const float Distance : {20.0f, 35.0f, 60.0f})
				{
					const auto PreviousCount = ObservedPoints.size();
					const auto PreviousPoints = ReadEditedPoints();
					Input.MousePosition = HandleScreen + Direction * Distance;
					ASSERT_TRUE(Manager.GetActiveMode()->Tick(ModeHost, Client, View, Input, Transactions.Get()));
					ASSERT_TRUE(Gizmo.IsDragging());
					ASSERT_EQ(ObservedPoints.size(), PreviousCount + 1);
					EXPECT_EQ(ObservedPoints.back(), ReadEditedPoints());
					for (size_t Index = 0; Index < PreviousPoints.size(); ++Index)
						EXPECT_NE(ObservedPoints.back()[Index], PreviousPoints[Index]);
					EXPECT_TRUE(bRecordingAtLastMutation);
					EXPECT_EQ(Transactions->GetQueueLength(), ActiveIndex + 1);
					EXPECT_EQ(Transactions->GetTransaction(ActiveIndex), GUndo);
					ASSERT_TRUE(Manager.GetActiveMode()->Tick(ModeHost, Client, View, Input, Transactions.Get()));
					EXPECT_EQ(ObservedPoints.size(), PreviousCount + 1);
				}
			};

			Drag();
			ASSERT_TRUE(Gizmo.IsDragging());
			ASSERT_EQ(ObservedPoints.size(), 3u);
			const auto Released = ReadEditedPoints();
			const auto ReleasedCurve = Spline->GetSplinePoints();
			for (size_t Index = 0; Index < Released.size(); ++Index)
			{
				if (bTangent)
				{
					EXPECT_EQ(Released[Index].Position, Before[Index].Position);
					EXPECT_NE(Released[Index].ArriveTangent, Before[Index].ArriveTangent);
					EXPECT_NE(Released[Index].LeaveTangent, Before[Index].LeaveTangent);
					EXPECT_EQ(Released[Index].ArriveTangent, Released[Index].LeaveTangent);
				}
				else EXPECT_NE(Released[Index].Position, Before[Index].Position);
			}
			EXPECT_EQ(Transactions->GetQueueLength(), 1u);
			Input.bLeftMouseDown = false;
			ASSERT_TRUE(Gizmo.Update(Manager.GetActiveMode()->GetGizmoTargets(ModeHost), View, Input, Transactions.Get()));
			ASSERT_FALSE(Gizmo.IsDragging());
			EXPECT_EQ(ObservedPoints.size(), 3u);
			ASSERT_EQ(Transactions->GetQueueLength(), 1u);
			const auto* Entry = Transactions->GetTransaction(0);
			ASSERT_NE(Entry, nullptr);
			EXPECT_EQ(Entry->GetRecordCount(), 1u);
			EXPECT_TRUE(Entry->ContainsObject(Spline));
			const auto HistorySize = Transactions->GetUndoSize();
			auto& SmallHistorySize = SmallHistorySizes[CaseIndex];
			if (SmallHistorySize) EXPECT_GT(HistorySize, SmallHistorySize);
			else SmallHistorySize = HistorySize;
			const auto Id = Entry->GetId();

			ASSERT_TRUE(Transactions->Undo());
			EXPECT_EQ(Spline->GetSplinePoints(), BeforeCurve);
			EXPECT_EQ(ReadEditedPoints(), Before);
			EXPECT_FALSE(Transactions->CanUndo());
			Drag();
			ASSERT_TRUE(Gizmo.IsDragging());
			ASSERT_EQ(ObservedPoints.size(), 3u);
			ASSERT_NE(ReadEditedPoints(), Before);
			Input.bCancel = true;
			ASSERT_TRUE(Manager.GetActiveMode()->Tick(ModeHost, Client, View, Input, Transactions.Get()));
			EXPECT_FALSE(Gizmo.IsDragging());
			EXPECT_EQ(Context.ElementSelection.GetElements().size(), EditedPoints);
			EXPECT_EQ(Context.ElementSelection.GetPrimary().Kind, Kind);
			EXPECT_EQ(Context.ElementSelection.GetPrimary().Index, static_cast<int32>(First + EditedPoints - 1));
			ASSERT_EQ(ObservedPoints.size(), 4u);
			EXPECT_TRUE(bReplayingAtLastMutation);
			EXPECT_EQ(ObservedPoints.back(), Before);
			EXPECT_EQ(ReadEditedPoints(), Before);
			for (const auto& Point : Before)
				EXPECT_EQ(Spline->GetLocationAtSplineInputKey(Point.InputKey), Point.Position);
			EXPECT_EQ(Transactions->GetQueueLength(), 1u);
			EXPECT_EQ(Transactions->GetRedoContext().TransactionId, Id);
			EXPECT_EQ(Transactions->GetUndoSize(), HistorySize);
			if (Count == 8 && bTangent)
			{
				Drag();
				ASSERT_TRUE(Gizmo.IsDragging());
				const auto Preview = *Spline->GetSplinePoint(First);
				ASSERT_EQ(Preview.ArriveTangent, Preview.LeaveTangent);
				Transactions->Cancel();
				ASSERT_FALSE(Transactions->IsActive());
				Gizmo.CancelUpdate();
				EXPECT_FALSE(Gizmo.IsDragging());
				EXPECT_EQ(*Spline->GetSplinePoint(First), Before.front());
				EXPECT_FALSE(bReplayingAtLastMutation);
				EXPECT_EQ(Transactions->GetRedoContext().TransactionId, Id);
				EXPECT_EQ(Transactions->GetUndoSize(), HistorySize);
			}
			ASSERT_TRUE(Transactions->Redo());
			EXPECT_EQ(Spline->GetSplinePoints(), ReleasedCurve);
			EXPECT_EQ(ReadEditedPoints(), Released);
			EXPECT_EQ(*Spline->GetSplinePoint(static_cast<uint32>(Count - 1)), Unselected);
			if (Count == 8 && EditedPoints == 1)
			{
				const auto OriginalComponentLocation = Spline->GetRelativeLocation();
				const bool bMoveComponent = Kind == EEditorSubElementKind::Point;
				if (bMoveComponent) Spline->SetRelativeLocation(OriginalComponentLocation + FVector3(0.125, -0.25, 0.125));
				auto Expected = *Spline->GetSplinePoint(First);
				const bool bIndependentLeave = Kind == EEditorSubElementKind::LeaveTangent;
				if (bIndependentLeave)
				{
					Expected.TangentMode = ESplineTangentMode::ManualBroken;
					ASSERT_TRUE(Spline->SetSplinePoint(First, Expected));
				}
				else if (Kind == EEditorSubElementKind::ArriveTangent)
				{
					Expected.ArriveTangent = Expected.LeaveTangent + FVector3(0.0, 1.0, 1.0);
					ASSERT_TRUE(Spline->SetSplinePoint(First, Expected));
				}
				Drag();
				ASSERT_TRUE(Gizmo.IsDragging());
				ASSERT_NE(*Spline->GetSplinePoint(First), Expected);
				Transactions->Cancel();
				ASSERT_EQ(Transactions->Begin("ExternalSplineEdit", "Edit spline attributes"), 0);
				ASSERT_TRUE(Spline->Modify());
				if (bMoveComponent) Spline->SetRelativeLocation(OriginalComponentLocation + FVector3(-0.25, 0.125, 0.25));
				const auto ExternalComponentLocation = Spline->GetRelativeLocation();
				auto External = *Spline->GetSplinePoint(First);
				External.OutgoingInterpolation = Expected.OutgoingInterpolation = ESplineSegmentInterpolation::Linear;
				if (bIndependentLeave)
					External.ArriveTangent = Expected.ArriveTangent = FVector3(2.0, 3.0, 4.0);
				ASSERT_TRUE(Spline->SetSplinePoint(First, External));

				if (bMoveComponent)
				{
					ViewportActions.CancelTransform = [&] { Gizmo.CancelUpdate(); return !Gizmo.IsDragging(); };
					EXPECT_FALSE(SetSelectedSplineTangentMode(ModeHost, *Spline, true, ESplineTangentMode::ManualAligned));
					ViewportActions.CancelTransform = {};
				}
				Gizmo.CancelUpdate();
				EXPECT_TRUE(Gizmo.IsDragging());
				EXPECT_EQ(*Spline->GetSplinePoint(First), External);
				ASSERT_TRUE(Transactions->IsActive());
				EXPECT_EQ(static_cast<FTransaction*>(GUndo)->GetRecordCount(), 1u);
				Transactions->End();
				Gizmo.CancelUpdate();
				EXPECT_FALSE(Gizmo.IsDragging());
				EXPECT_EQ(*Spline->GetSplinePoint(First), Expected);
				EXPECT_EQ(Spline->GetRelativeLocation(), ExternalComponentLocation);
				EXPECT_FALSE(bReplayingAtLastMutation);
				ASSERT_EQ(Transactions->GetQueueLength(), 2u);
				EXPECT_EQ(Transactions->GetTransaction(1)->GetRecordCount(), 1u);
				if (bMoveComponent) Spline->SetRelativeLocation(OriginalComponentLocation);
			}
			if (CaseIndex == 0 && Count == 8)
			{
				const auto CurveBeforeDrag = Spline->GetSplinePoints();
				Drag();
				ASSERT_TRUE(Gizmo.IsDragging());
				const auto SelectionBeforeCancel = Context.ElementSelection.GetElements();
				auto ExternalCurve = Spline->GetSplinePoints();
				std::swap(ExternalCurve[0].Position, ExternalCurve[1].Position);
				ASSERT_TRUE(Spline->SetSplinePoints(ExternalCurve));
				Input.bCancel = true;
				ASSERT_TRUE(Manager.GetActiveMode()->Tick(ModeHost, Client, View, Input, Transactions.Get()));
				EXPECT_FALSE(Gizmo.IsDragging());
				EXPECT_EQ(Context.ElementSelection.GetElements(), SelectionBeforeCancel);
				EXPECT_EQ(Spline->GetSplinePoints(), CurveBeforeDrag);

				Drag();
				const auto CurveAtSwitch = Spline->GetSplinePoints();
				Client.EndModeTransform(*Manager.GetActiveMode(), ModeHost, false);
				EXPECT_FALSE(Gizmo.IsDragging());
				EXPECT_EQ(Spline->GetSplinePoints(), CurveAtSwitch);
				ASSERT_TRUE(Transactions->Undo());
				EXPECT_EQ(Spline->GetSplinePoints(), CurveBeforeDrag);
				const auto CommittedId = Transactions->GetRedoContext().TransactionId;

				Drag();
				Manager.DeactivateAllModes(&ModeHost);
				EXPECT_FALSE(Gizmo.IsDragging());
				EXPECT_EQ(Spline->GetSplinePoints(), CurveBeforeDrag);
				EXPECT_EQ(Transactions->GetRedoContext().TransactionId, CommittedId);
				ASSERT_TRUE(Manager.Activate("Select", ModeHost));
			}
		}
	}
	Manager.DeactivateAllModes(&ModeHost);
	MarkObjectHierarchyAsGarbage(World);
	CollectGarbage(EObjectFlags::Standalone);
}

TEST(FSplineMeshActorViewportTests, PointTargetRecreatesGeneratedSegmentsAndCancelRestoresOutput)
{
	InitializeDObjectSystem();
	auto* World = Durin::NewObject<Durin::DWorld>();
	World->SetWorldType(Durin::EWorldType::Editor);
	EXPECT_NO_THROW(World->InitializeSubsystems());
	auto* Level = Durin::NewObject<Durin::DLevel>(World, "SplineMeshViewportLevel");
	ASSERT_TRUE(World->SetCurrentLevel(Level));
	auto* Actor = Level->SpawnActor<Durin::ASplineMeshActor>("SplineMeshActor");
	ASSERT_NE(Actor, nullptr);
	auto* Mesh = Durin::DStaticMesh::CreateDebugTriangle();
	Actor->SetPathMesh(Mesh);
	Actor->GetSplineComponent()->SetSplinePoints({
		Durin::FSplinePoint({0.0, 0.0, 0.0}), Durin::FSplinePoint({100.0, 0.0, 0.0}),
		Durin::FSplinePoint({200.0, 0.0, 0.0})});
	auto Segments = Actor->FindComponentsByClass<Durin::DSplineMeshComponent>();
	ASSERT_EQ(Segments.size(), 2u);
	Durin::DActorComponent* First = Segments[0];
	Durin::DActorComponent* Second = Segments[1];
	const Durin::FActorComponentInstanceSourceInfo FirstSource(First);
	const Durin::FActorComponentInstanceSourceInfo SecondSource(Second);
	Durin::DSplineComponent* Spline = Actor->GetSplineComponent();

	Durin::LevelEditor::FLevelEditorContext Context;
	Durin::Tests::FLevelEditorModeTestHost ModeHost(Context, Durin::NewObject<Durin::DAssetEditorSubsystem>());
	Durin::LevelEditor::FActiveLevelState LevelState(Context);
	LevelState.Synchronize(World);
	Context.GetMutableSelectionSet().SelectActor(Actor);
	Context.GetMutableSelectionSet().SelectComponent(Spline);
	Context.ElementSelection.Select(Spline,
		{Durin::LevelEditor::EEditorSubElementKind::Point, 1});
	Durin::LevelEditor::FEditorModeTools Manager;
	auto Guard = RegisterSplineVisualizer();
	ASSERT_TRUE(Guard.Handle);
	ModeHost.GetAssetEditorSubsystem()->RegisterEditorModes();
	ASSERT_TRUE(Manager.Activate("Select", ModeHost));
	auto Targets = Manager.GetActiveMode()->GetGizmoTargets(ModeHost);
	ASSERT_EQ(Targets.Targets.size(), 1u);
	const Durin::FTransform Before = Targets.Targets[0]->GetTransform();
	Durin::FTransform Dragged = Before;
	Dragged.Translation.y += 40.0;
	Targets.Targets[0]->SetTransform(Dragged);
	Segments = Actor->FindComponentsByClass<Durin::DSplineMeshComponent>();
	auto* DraggedFirst = Durin::Cast<Durin::DSplineMeshComponent>(FirstSource.Resolve());
	auto* DraggedSecond = Durin::Cast<Durin::DSplineMeshComponent>(SecondSource.Resolve());
	ASSERT_NE(DraggedFirst, nullptr);
	ASSERT_NE(DraggedSecond, nullptr);
	EXPECT_NE(DraggedFirst, First);
	EXPECT_NE(DraggedSecond, Second);
	EXPECT_NE(std::ranges::find(Segments, DraggedFirst), Segments.end());
	EXPECT_NE(std::ranges::find(Segments, DraggedSecond), Segments.end());
	EXPECT_NEAR(Spline->GetSplinePoint(1)->Position.y, 40.0, 1.e-8);
	EXPECT_EQ(DraggedFirst->GetSplineMeshParams().EndPosition,
		Spline->GetSplinePoint(1)->Position);
	Targets.Targets[0]->SetTransform(Before);
	EXPECT_NEAR(Spline->GetSplinePoint(1)->Position.y, 0.0, 1.e-8);
	Segments = Actor->FindComponentsByClass<Durin::DSplineMeshComponent>();
	auto* RestoredFirst = Durin::Cast<Durin::DSplineMeshComponent>(FirstSource.Resolve());
	auto* RestoredSecond = Durin::Cast<Durin::DSplineMeshComponent>(SecondSource.Resolve());
	ASSERT_NE(RestoredFirst, nullptr);
	ASSERT_NE(RestoredSecond, nullptr);
	EXPECT_NE(RestoredFirst, DraggedFirst);
	EXPECT_NE(RestoredSecond, DraggedSecond);
	ASSERT_EQ(Segments.size(), 2u);
	EXPECT_NE(std::ranges::find(Segments, RestoredFirst), Segments.end());
	EXPECT_NE(std::ranges::find(Segments, RestoredSecond), Segments.end());
	EXPECT_EQ(RestoredFirst->GetSplineMeshParams().EndPosition, Spline->GetSplinePoint(1)->Position);

	Manager.DeactivateAllModes(&ModeHost);
	Durin::MarkObjectHierarchyAsGarbage(World);
	Durin::MarkAsGarbage(Mesh);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}
