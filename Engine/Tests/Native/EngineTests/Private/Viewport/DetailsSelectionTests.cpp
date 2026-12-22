#include "Panels/DetailsPanelTargeting.h"
#include "Panels/MonaDetails.h"
#include "PropertyEditor/PropertyHandle.h"
#include "Editor/EditorTransactionTestSupport.h"
#include "LevelEditorModeTestHost.h"
#include "Components/CameraComponent.h"
#include "Widgets/MonaWidgetRoot.h"
#include "Widgets/MWindow.h"
#include "Editor/EditorActorSubsystemTestSupport.h"
#include "Editor/PlayWorldCommands.h"
#include "Panels/WorldOutlinerRangeSelection.h"
#include "Panels/WorldOutlinerRowSelection.h"
#include "DObject/Package.h"

#include "Components/ActorComponent.h"
#include "Components/SceneComponent.h"
#include "DObject/ObjectLifecycle.h"
#include "Engine/Actor.h"
#include "Engine/Level.h"
#include "Engine/World.h"
#include "MonaImGui.h"
#include "Workspace/LevelEditorContext.h"
#include "DObject/DObjectGlobals.h"

#include <gtest/gtest.h>

TEST(FDetailsPanelTargetingTests, RetainedRowsFollowSelectionHistoryAndWindowLifetime)
{
	using namespace Durin;
	Tests::FTestEditorTransactorOwner History;
	auto* World = NewObject<DWorld>(GetTransientPackage(), "RetainedDetailsWorld");
	ASSERT_TRUE(World->InitWorld());
	auto* Actor = World->GetPersistentLevel()->SpawnActor<AActor>("CameraOwner");
	ASSERT_TRUE(Actor);
	auto* Camera = Cast<DCameraComponent>(Actor->AddInstanceComponent(DCameraComponent::StaticClass(), "PreviewCamera"));
	ASSERT_TRUE(Camera);
	auto* Replacement = Cast<DSceneComponent>(Actor->AddInstanceComponent(DSceneComponent::StaticClass(), "Replacement"));
	ASSERT_TRUE(Replacement);
	LevelEditor::FLevelEditorContext Context;
	Context.SynchronizeWorld(World);
	Tests::FLevelEditorModeTestHost Host(Context);
	auto& Selection = Context.GetMutableSelectionSet();
	Selection.SelectActor(Actor);
	Selection.SelectComponent(Camera);
	int Prepared = 0;
	auto Details = std::make_shared<LevelEditor::FMonaDetails>(Host, [&] { return ++Prepared > 1; }, [](bool) {});
	auto Window = std::make_shared<MWindow>();
	FMonaWidgetRoot Root;
	ASSERT_TRUE(Root.SetSurface({380, 600}, 1));
	ASSERT_TRUE(Root.SetContent(Window));
	Details->Attach(Window, *History.Get());
	auto Initial = Root.Update();
	Details->Refresh();
	EXPECT_EQ(Root.Update(), Initial);
	auto Tab = [&] { return Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Tab}); };
	ASSERT_TRUE(Tab());
	auto X = std::dynamic_pointer_cast<MNumericDrag>(Root.GetFocus());
	ASSERT_TRUE(X);
	// A refused handoff must leave both controls and history untouched.
	ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Right}));
	EXPECT_EQ(X->GetNumber(), 0);
	EXPECT_EQ(History.Get()->GetQueueLength(), 0u);
	ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Right}));
	EXPECT_DOUBLE_EQ(Camera->GetRelativeLocation().x, 0.1);
	EXPECT_EQ(Prepared, 2);
	ASSERT_TRUE(History.Get()->Undo());
	Details->Refresh();
	EXPECT_EQ(X->GetNumber(), 0);
	ASSERT_TRUE(History.Get()->Redo());
	Details->Refresh();
	EXPECT_DOUBLE_EQ(X->GetNumber(), 0.1);
	auto OtherView = PropertyEditor::MakePropertyHandle(*Camera, "RelativeLocation");
	for (double Value : {-2.125, 0.1})
	{
		ASSERT_EQ(OtherView->SetValue(FVector3(Value, 0, 0), PropertyEditor::EPropertyValueSetFlags::NotTransactable),
			PropertyEditor::FPropertyAccess::Success);
		Details->Refresh();
		EXPECT_DOUBLE_EQ(X->GetNumber(), Value);
	}
	EXPECT_EQ(History.Get()->GetQueueLength(), 1u);
	ASSERT_TRUE(Tab() && Tab() && Tab());
	const float Original = Camera->GetFieldOfViewDegrees();
	ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Right}));
	EXPECT_FLOAT_EQ(Camera->GetFieldOfViewDegrees(), Original + 0.1f);

	auto StartDrag = [&] {
		for (int Y = 0; Y < 600; ++Y)
		{
			if (Root.Pick({10, float(Y)}) != X) continue;
			Root.Dispatch({EMonaInput::Down, {10, float(Y)}});
			Root.Dispatch({EMonaInput::Move, {50, float(Y)}});
			return Root.GetCapture() == X;
		}
		return false;
	};
	ASSERT_TRUE(StartDrag());
	EXPECT_DOUBLE_EQ(Camera->GetRelativeLocation().x, 1.1);
	// Change the target between the last preview and release, before the next UI tick.
	Selection.SelectComponent(Replacement);
	Root.Dispatch({EMonaInput::Up, {90, 20}});
	EXPECT_EQ(Replacement->GetRelativeLocation(), FVector3(0));
	Details->Refresh();
	EXPECT_FALSE(Root.GetCapture());
	EXPECT_DOUBLE_EQ(Camera->GetRelativeLocation().x, 0.1);
	Root.Dispatch({EMonaInput::Up, {80, 20}});
	EXPECT_EQ(History.Get()->GetQueueLength(), 2u);
	Selection.SelectComponent(Camera);
	Details->Refresh();
	ASSERT_TRUE(Tab());
	X = std::dynamic_pointer_cast<MNumericDrag>(Root.GetFocus());
	ASSERT_TRUE(X && StartDrag());
	Window->RequestCloseWindow();
	EXPECT_FALSE(Root.GetCapture());
	EXPECT_DOUBLE_EQ(Camera->GetRelativeLocation().x, 0.1);
	EXPECT_EQ(History.Get()->GetQueueLength(), 2u);
	Details->Attach(Window, *History.Get());
	ASSERT_TRUE(Tab());
	X = std::dynamic_pointer_cast<MNumericDrag>(Root.GetFocus());
	ASSERT_TRUE(X && StartDrag());
	ASSERT_TRUE(Details->Settle(true));
	Details->Refresh();
	EXPECT_FALSE(Root.GetCapture());
	EXPECT_DOUBLE_EQ(Camera->GetRelativeLocation().x, 1.1);
	EXPECT_EQ(History.Get()->GetQueueLength(), 3u);
	ASSERT_TRUE(Tab());
	X = std::dynamic_pointer_cast<MNumericDrag>(Root.GetFocus());
	ASSERT_TRUE(X && StartDrag());
	ASSERT_TRUE(Details->Settle(false));
	ASSERT_TRUE(Actor->DestroyInstanceComponent(Camera));
	Selection.SelectComponent(nullptr);
	Details->Refresh();
	EXPECT_FALSE(Root.GetCapture());
	EXPECT_FALSE(Tab());
	Root.Dispatch({EMonaInput::Up, {90, 20}});
	EXPECT_EQ(History.Get()->GetQueueLength(), 3u);
	Details->Close();
}

TEST(FDetailsPanelTargetingTests, DefaultsToActorAndPreservesRootlessActorState)
{
	auto* RootlessActor = Durin::NewObject<Durin::AActor>();
	ASSERT_NE(RootlessActor, nullptr);
	auto* LogicComponent = RootlessActor->AddInstanceComponent(Durin::DActorComponent::StaticClass(), "Logic");
	ASSERT_NE(LogicComponent, nullptr);
	ASSERT_EQ(RootlessActor->GetRootComponent(), nullptr);
	const size_t RootlessComponentCount = RootlessActor->GetComponents().size();

	EXPECT_EQ(Durin::LevelEditor::DetailsPanelTargeting::ResolveDefaultComponent(RootlessActor), nullptr);
	EXPECT_EQ(RootlessActor->GetRootComponent(), nullptr);
	EXPECT_EQ(RootlessActor->GetComponents().size(), RootlessComponentCount);

	auto* RootComponent = Durin::Cast<Durin::DSceneComponent>(
		RootlessActor->AddInstanceComponent(Durin::DSceneComponent::StaticClass(), "Root"));
	ASSERT_NE(RootComponent, nullptr);
	EXPECT_EQ(RootlessActor->GetRootComponent(), RootComponent);
	EXPECT_EQ(Durin::LevelEditor::DetailsPanelTargeting::ResolveDefaultComponent(RootlessActor), nullptr);
	ASSERT_TRUE(RootlessActor->DestroyInstanceComponent(RootComponent));
	EXPECT_EQ(RootlessActor->GetRootComponent(), nullptr);
	EXPECT_FALSE(RootlessActor->OwnsComponent(RootComponent));
	EXPECT_EQ(Durin::LevelEditor::DetailsPanelTargeting::ResolveSelectedComponent(RootlessActor, RootComponent), nullptr);

	Durin::MarkObjectHierarchyAsGarbage(RootlessActor);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FDetailsPanelTargetingTests, PreservesExplicitActorSelectionAndRecoversInvalidComponents)
{
	auto* RootedActor = Durin::NewObject<Durin::AActor>();
	auto* RootComponent = Durin::Cast<Durin::DSceneComponent>(
		RootedActor->AddInstanceComponent(Durin::DSceneComponent::StaticClass(), "Root"));
	ASSERT_NE(RootComponent, nullptr);
	auto* OwnedComponent = RootedActor->AddInstanceComponent(Durin::DActorComponent::StaticClass(), "Owned");
	ASSERT_NE(OwnedComponent, nullptr);

	auto* OtherActor = Durin::NewObject<Durin::AActor>();
	auto* ForeignComponent = OtherActor->AddInstanceComponent(Durin::DActorComponent::StaticClass(), "Foreign");
	ASSERT_NE(ForeignComponent, nullptr);

	EXPECT_EQ(Durin::LevelEditor::DetailsPanelTargeting::ResolveSelectedComponent(RootedActor, nullptr), nullptr);
	EXPECT_EQ(Durin::LevelEditor::DetailsPanelTargeting::ResolveSelectedComponent(RootedActor, OwnedComponent), OwnedComponent);
	EXPECT_EQ(Durin::LevelEditor::DetailsPanelTargeting::ResolveSelectedComponent(RootedActor, ForeignComponent), nullptr);
	EXPECT_EQ(Durin::LevelEditor::DetailsPanelTargeting::ResolveSelectedComponent(OtherActor, RootComponent), nullptr);

	Durin::MarkObjectHierarchyAsGarbage(RootedActor);
	Durin::MarkObjectHierarchyAsGarbage(OtherActor);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FLevelEditorContextSelectionTests, ActorSelectionDefaultsToActorAndClearsExplicitComponentTarget)
{
	auto* World = Durin::NewObject<Durin::DWorld>(Durin::GetTransientPackage(), "SharedSelectionWorld");
	EXPECT_TRUE(World->InitWorld());
	auto* Level = World->GetPersistentLevel();
	auto* Actor = Level->SpawnActor<Durin::AActor>("SelectedActor");
	ASSERT_NE(Actor, nullptr);
	auto* RootComponent = Durin::Cast<Durin::DSceneComponent>(
		Actor->AddInstanceComponent(Durin::DSceneComponent::StaticClass(), "Root"));
	ASSERT_NE(RootComponent, nullptr);
	Durin::LevelEditor::FLevelEditorContext Context;
	Context.SynchronizeWorld(World);
	Context.GetMutableSelectionSet().SelectActor(Actor);
	EXPECT_EQ(Context.GetSelectedComponent(), nullptr);
	Context.GetMutableSelectionSet().SelectComponent(RootComponent);
	Context.GetMutableSelectionSet().SetSelectedActors({Actor}, Actor);
	EXPECT_EQ(Context.GetSelectedComponent(), nullptr);
	Context.GetMutableSelectionSet().SelectComponent(RootComponent);
	Context.GetMutableSelectionSet().ToggleActorSelection(Actor);
	EXPECT_EQ(Context.GetSelectedComponent(), nullptr);
	Context.GetMutableSelectionSet().ToggleActorSelection(Actor);
	EXPECT_EQ(Context.GetSelectedComponent(), nullptr);
	Context.GetMutableSelectionSet().SelectComponent(RootComponent);
	EXPECT_EQ(Context.GetSelectedComponent(), RootComponent);
	Context.GetMutableSelectionSet().SelectActor(Actor);
	EXPECT_EQ(Context.GetSelectedComponent(), nullptr);
	Context.GetMutableSelectionSet().SelectActor(Actor);
	EXPECT_EQ(Context.GetSelectedComponent(), nullptr);

	auto* RootlessActor = Level->SpawnActor<Durin::AActor>("RootlessSelectedActor");
	ASSERT_NE(RootlessActor, nullptr);
	Context.GetMutableSelectionSet().SelectActor(RootlessActor);
	EXPECT_EQ(Context.GetSelectedComponent(), nullptr);
}

TEST(FLevelEditorContextSelectionTests, SharesComponentAndRepairsTypedSubElementSelection)
{
	auto* World = Durin::NewObject<Durin::DWorld>(Durin::GetTransientPackage(), "SharedSelectionWorld");
	EXPECT_TRUE(World->InitWorld());
	auto* Level = World->GetPersistentLevel();
	auto* Actor = Level->SpawnActor<Durin::AActor>("SelectedActor");
	ASSERT_NE(Actor, nullptr);
	auto* Component = Actor->AddInstanceComponent(Durin::DActorComponent::StaticClass(), "SelectedComponent");
	ASSERT_NE(Component, nullptr);
	Durin::LevelEditor::FLevelEditorContext Context;
	Context.SynchronizeWorld(World);
	Context.GetMutableSelectionSet().SelectActor(Actor);
	const Durin::LevelEditor::FEditorSubElementSelection Element{Durin::LevelEditor::EEditorSubElementKind::Point, 3};
	Context.ElementSelection.Select(Component, Element);
	Context.SynchronizeWorld(World);
	EXPECT_EQ(Context.GetSelectedComponent(), Component);
	EXPECT_EQ(Context.ElementSelection.GetPrimary(), Element);
	ASSERT_TRUE(Actor->DestroyInstanceComponent(Component));
	Context.SynchronizeWorld(World);
	EXPECT_EQ(Context.GetSelectedComponent(), nullptr);
	EXPECT_FALSE(Context.ElementSelection.GetPrimary().IsValid());
}

TEST(FWorldOutlinerRangeSelectionTests, RangeUsesLastToggledActorEvenAfterDeselection)
{
	auto* World = Durin::NewObject<Durin::DWorld>(Durin::GetTransientPackage(), "RangeSelectionWorld");
	World->InitWorld();
	auto* Level = World->GetPersistentLevel();
	auto* A = Level->SpawnActor<Durin::AActor>("A");
	auto* B = Level->SpawnActor<Durin::AActor>("B");
	auto* C = Level->SpawnActor<Durin::AActor>("C");
	ASSERT_TRUE(A && B && C);
	Durin::LevelEditor::FLevelEditorContext Context;
	Durin::LevelEditor::FWorldOutlinerRangeSelection Outliner(Context.GetMutableSelectionSet());
	const auto& Selection = Context.GetSelectionSet();
	Context.SynchronizeWorld(World);
	Context.GetMutableSelectionSet().SelectActor(A);
	Context.GetMutableSelectionSet().ToggleActorSelection(B);
	Context.GetMutableSelectionSet().ToggleActorSelection(B);
	ASSERT_EQ(Selection.GetPrimarySelectedActor(), A);
	Outliner.RequestRange(C);
	Outliner.ApplyPendingRange({A, B, C});
	ASSERT_EQ(Selection.GetSelectedActors().size(), 2u);
	EXPECT_EQ(Selection.GetSelectedActors()[0].Get(), B);
	EXPECT_EQ(Selection.GetSelectedActors()[1].Get(), C);
	EXPECT_EQ(Selection.GetPrimarySelectedActor(), C);

	Outliner.RequestRange(A);
	Context.GetMutableSelectionSet().SelectActor(B);
	Outliner.ApplyPendingRange({A, B, C});
	EXPECT_EQ(Selection.GetSelectedActors().size(), 1u);
	EXPECT_EQ(Selection.GetPrimarySelectedActor(), B);

	Context.SynchronizeWorld(nullptr);
	EXPECT_TRUE(Selection.GetSelectedActors().empty());
	EXPECT_EQ(Selection.GetPrimarySelectedActor(), nullptr);
}

TEST(FWorldOutlinerRowSelectionTests, ReplacesLocalRowsAndClearsThemWhenSharedSelectionChanges)
{
	using namespace Durin;
	using namespace Durin::LevelEditor;
	Tests::FActorEditorFixture Editor;
	FLevelEditorContext Context;
	Context.SynchronizeWorld(Editor.GetWorld());
	auto* Actor = Context.GetLevel()->SpawnActor<AActor>("OutlinerSelectionActor");
	ASSERT_NE(Actor, nullptr);
	auto& Actors = Context.GetMutableSelectionSet();
	FWorldOutlinerRowSelection Rows(Actors);
	const FGuid Folder{1, 0, 0, 0};

	Rows.Select(Folder);
	EXPECT_EQ(Rows.GetSelectedFolder(), Folder);
	EXPECT_FALSE(Rows.IsLevelSelected());
	Rows.Select(FWorldOutlinerRowSelection::FLevelRoot{});
	EXPECT_TRUE(Rows.IsLevelSelected());
	EXPECT_FALSE(Rows.GetSelectedFolder().IsValid());

	Actors.SelectActor(Actor);
	EXPECT_FALSE(Rows.IsLevelSelected());
	EXPECT_FALSE(Rows.GetSelectedFolder().IsValid());
	EXPECT_EQ(Actors.GetPrimarySelectedActor(), Actor);

	Rows.Select(Folder);
	EXPECT_EQ(Rows.GetSelectedFolder(), Folder);
	EXPECT_TRUE(Actors.GetSelectedActors().empty());
	Actors.ToggleActorSelection(Actor);
	EXPECT_FALSE(Rows.GetSelectedFolder().IsValid());
	EXPECT_EQ(Actors.GetPrimarySelectedActor(), Actor);

	Rows.Select(Folder);
	Actors.SetSelectedActors({Actor});
	EXPECT_FALSE(Rows.GetSelectedFolder().IsValid());
	EXPECT_EQ(Actors.GetPrimarySelectedActor(), Actor);

	Rows.Select(FWorldOutlinerRowSelection::FLevelRoot{});
	Context.SynchronizeWorld(nullptr);
	EXPECT_FALSE(Rows.IsLevelSelected());
	EXPECT_TRUE(Actors.GetSelectedActors().empty());
}

TEST(FLevelEditorContextTests, PlaySwitchesDisplayedWorldAndClearsSelectionInBothDirections)
{
	using namespace Durin;
	using namespace Durin::LevelEditor;
	Tests::FActorEditorFixture Editor;
	FLevelEditorContext Context;
	Context.EditorHost = Editor.GetEditor();
	auto* Level = Editor.GetWorld()->GetPersistentLevel();
	ASSERT_NE(Level, nullptr);
	Context.SynchronizeActiveWorld();
	ASSERT_EQ(Context.GetLevel(), Level);
	EXPECT_FALSE(Context.IsReadOnly());
	auto* Actor = Level->SpawnActor<AActor>("DocumentSelectionActor");
	ASSERT_NE(Actor, nullptr);
	Context.GetMutableSelectionSet().SelectActor(Actor);
	std::string Error;
	ASSERT_TRUE(Context.EditorHost->StartPlaySession(Level, &Error)) << Error;
	Context.SynchronizeActiveWorld();
	auto* PlayWorld = Context.EditorHost->GetPlayWorld();
	ASSERT_NE(PlayWorld, nullptr);
	EXPECT_EQ(Context.GetWorld(), PlayWorld);
	EXPECT_EQ(Context.GetLevel(), PlayWorld->GetCurrentLevel());
	EXPECT_TRUE(Context.IsReadOnly());
	EXPECT_TRUE(Context.GetSelectedActors().empty());
	auto* PlayActor = PlayWorld->FindActorByName(Actor->GetFName());
	ASSERT_NE(PlayActor, nullptr);
	Context.GetMutableSelectionSet().SelectActor(PlayActor);
	ASSERT_EQ(Context.GetPrimarySelectedActor(), PlayActor);
	Context.EditorHost->RequestStopPlaySession();
	Context.EditorHost->Tick(0.0f, false);
	Context.SynchronizeActiveWorld();
	EXPECT_EQ(Context.GetWorld(), Editor.GetWorld());
	EXPECT_EQ(Context.GetLevel(), Level);
	EXPECT_FALSE(Context.IsReadOnly());
	EXPECT_TRUE(Context.GetSelectedActors().empty());
}

TEST(FPlayWorldCommandsTests, SharesStartOptionsAndRoutesSessionControls)
{
	using namespace Durin;
	Tests::FActorEditorFixture Editor;
	auto& EditorHost = *Editor.GetEditor();
	auto* Level = Editor.GetWorld()->GetPersistentLevel();
	ASSERT_NE(Level, nullptr);

	bool bAllowStart = false;
	int PrepareCalls = 0;
	FPlayRequest LastRequest;
	FPlayWorldCommands Commands(EditorHost, [&](FPlayRequest& Request)
	{
		++PrepareCalls;
		LastRequest = Request;
		Request.SourceLevel = Level;
		Request.CameraLocation = {-5.0, -5.0, 3.0};
		Request.CameraTarget = {0.0, 0.0, 0.0};
		return bAllowStart;
	}, [](std::string Error) { ADD_FAILURE() << Error; });
	Commands.GetOptions().StartLocation = EPlayStartLocation::EditorCamera;
	Commands.GetOptions().bSimulatePhysics = false;

	const std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> ImContext(ImGui::CreateContext(), ImGui::DestroyContext);
	auto& IO = ImGui::GetIO();
	IO.DisplaySize = {640, 480};
	IO.DeltaTime = 1.f / 60;
	IO.IniFilename = nullptr;
	IO.Fonts->Build();
	auto Press = [&](ImGuiKey Key, bool bCtrl = false)
	{
		IO.AddKeyEvent(ImGuiMod_Ctrl, bCtrl);
		IO.AddKeyEvent(Key, true);
		ImGui::NewFrame();
		Commands.ProcessShortcuts();
		ImGui::EndFrame();
		IO.AddKeyEvent(Key, false);
		IO.AddKeyEvent(ImGuiMod_Ctrl, false);
		ImGui::NewFrame();
		ImGui::EndFrame();
	};

	EXPECT_FALSE(Commands.Start());
	Press(ImGuiKey_F5);
	EXPECT_EQ(PrepareCalls, 2);
	EXPECT_FALSE(EditorHost.IsPlaying());
	Press(ImGuiKey_F5, true);
	EXPECT_EQ(PrepareCalls, 3);
	EXPECT_EQ(LastRequest.StartLocation, EPlayStartLocation::LevelStart);
	EXPECT_EQ(LastRequest.Destination, EPlayDestination::NewWindow);
	EXPECT_FALSE(LastRequest.bSimulatePhysics);
	EXPECT_FALSE(EditorHost.IsPlaying());

	bAllowStart = true;
	ASSERT_TRUE(Commands.Start());
	EXPECT_EQ(LastRequest.StartLocation, EPlayStartLocation::EditorCamera);
	EXPECT_EQ(LastRequest.Destination, EPlayDestination::EmbeddedViewport);
	EXPECT_FALSE(Commands.IsRuntimePhysicsEnabled());
	Commands.Stop();
	EXPECT_TRUE(EditorHost.IsPlaying());
	EditorHost.Tick(0.0f, false);
	ASSERT_FALSE(EditorHost.IsPlaying());

	Press(ImGuiKey_F5);
	ASSERT_TRUE(EditorHost.IsPlaying());
	EXPECT_EQ(PrepareCalls, 5);
	EXPECT_EQ(LastRequest.StartLocation, EPlayStartLocation::EditorCamera);
	EXPECT_EQ(LastRequest.Destination, EPlayDestination::EmbeddedViewport);
	EXPECT_FALSE(Commands.IsRuntimePhysicsEnabled());

	auto* PlayWorld = EditorHost.GetPlayWorld();
	ASSERT_NE(PlayWorld, nullptr);
	int TimerCalls = 0;
	PlayWorld->GetTimerManager().SetTimer(0.1, [&] { ++TimerCalls; }, 0.1);
	const FWorldTickContext Tick{.DeltaSeconds = 0.11f};
	Press(ImGuiKey_F6);
	ASSERT_TRUE(EditorHost.IsPlaySessionPaused());
	PlayWorld->Tick(Tick);
	EXPECT_EQ(TimerCalls, 0);
	Press(ImGuiKey_F7);
	PlayWorld->Tick(Tick);
	EXPECT_EQ(TimerCalls, 1);
	PlayWorld->Tick(Tick);
	EXPECT_EQ(TimerCalls, 1);
	EXPECT_TRUE(EditorHost.IsPlaySessionPaused());
	Press(ImGuiKey_F6);
	EXPECT_FALSE(EditorHost.IsPlaySessionPaused());
	Press(ImGuiKey_F5);
	EXPECT_TRUE(EditorHost.IsPlaying());
	EditorHost.Tick(0.0f, false);
	EXPECT_FALSE(EditorHost.IsPlaying());
}
