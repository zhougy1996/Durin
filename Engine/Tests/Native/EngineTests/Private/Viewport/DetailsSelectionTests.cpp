#include "Panels/DetailsPanelTargeting.h"
#include "Editor/EditorActorSubsystemTestSupport.h"
#include "Panels/WorldOutlinerRangeSelection.h"
#include "DObject/Package.h"

#include "Components/ActorComponent.h"
#include "Components/SceneComponent.h"
#include "DObject/ObjectLifecycle.h"
#include "Engine/Actor.h"
#include "Engine/Level.h"
#include "Engine/World.h"
#include "Workspace/LevelEditorContext.h"
#include "EngineTestSupport.h"

#include <gtest/gtest.h>

TEST(FDetailsPanelTargetingTests, DefaultsToActorAndPreservesRootlessActorState)
{
	InitializeDObjectSystem();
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
	InitializeDObjectSystem();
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
	InitializeDObjectSystem();
	auto* World = Durin::NewObject<Durin::DWorld>(Durin::GetTransientPackage(), "SharedSelectionWorld");
	EXPECT_NO_THROW(World->InitializeSubsystems());
	auto* Level = Durin::NewObject<Durin::DLevel>(World, "SharedSelectionLevel");
	ASSERT_TRUE(World->SetCurrentLevel(Level));
	auto* Actor = Level->SpawnActor<Durin::AActor>("SelectedActor");
	ASSERT_NE(Actor, nullptr);
	auto* RootComponent = Durin::Cast<Durin::DSceneComponent>(
		Actor->AddInstanceComponent(Durin::DSceneComponent::StaticClass(), "Root"));
	ASSERT_NE(RootComponent, nullptr);
	Durin::LevelEditor::FLevelEditorContext Context;
	Durin::LevelEditor::FActiveLevelState LevelState(Context);
	LevelState.Synchronize(World);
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
	InitializeDObjectSystem();
	auto* World = Durin::NewObject<Durin::DWorld>(Durin::GetTransientPackage(), "SharedSelectionWorld");
	EXPECT_NO_THROW(World->InitializeSubsystems());
	auto* Level = Durin::NewObject<Durin::DLevel>(World, "SharedSelectionLevel");
	ASSERT_TRUE(World->SetCurrentLevel(Level));
	auto* Actor = Level->SpawnActor<Durin::AActor>("SelectedActor");
	ASSERT_NE(Actor, nullptr);
	auto* Component = Actor->AddInstanceComponent(Durin::DActorComponent::StaticClass(), "SelectedComponent");
	ASSERT_NE(Component, nullptr);
	Durin::LevelEditor::FLevelEditorContext Context;
	Durin::LevelEditor::FActiveLevelState LevelState(Context);
	LevelState.Synchronize(World);
	Context.GetMutableSelectionSet().SelectActor(Actor);
	const Durin::LevelEditor::FEditorSubElementSelection Element{Durin::LevelEditor::EEditorSubElementKind::Point, 3};
	Context.ElementSelection.Select(Component, Element);
	EXPECT_EQ(Context.GetSelectedComponent(), Component);
	EXPECT_EQ(Context.ElementSelection.GetPrimary(), Element);
	ASSERT_TRUE(Actor->DestroyInstanceComponent(Component));
	LevelState.Synchronize(World);
	EXPECT_EQ(Context.GetSelectedComponent(), nullptr);
	EXPECT_FALSE(Context.ElementSelection.GetPrimary().IsValid());
}

TEST(FWorldOutlinerRangeSelectionTests, RangeUsesLastToggledActorEvenAfterDeselection)
{
	InitializeDObjectSystem();
	auto* World = Durin::NewObject<Durin::DWorld>(Durin::GetTransientPackage(), "RangeSelectionWorld");
	World->InitializeSubsystems();
	auto* Level = Durin::NewObject<Durin::DLevel>(World, "RangeSelectionLevel");
	ASSERT_TRUE(World->SetCurrentLevel(Level));
	auto* A = Level->SpawnActor<Durin::AActor>("A");
	auto* B = Level->SpawnActor<Durin::AActor>("B");
	auto* C = Level->SpawnActor<Durin::AActor>("C");
	ASSERT_TRUE(A && B && C);
	Durin::LevelEditor::FLevelEditorContext Context;
	Durin::LevelEditor::FActiveLevelState LevelState(Context);
	Durin::LevelEditor::FWorldOutlinerRangeSelection Outliner(Context.GetMutableSelectionSet());
	const auto& Selection = Context.GetSelectionSet();
	LevelState.Synchronize(World);
	Context.GetMutableSelectionSet().SelectActor(A);
	Context.GetMutableSelectionSet().ToggleActorSelection(B);
	Context.GetMutableSelectionSet().ToggleActorSelection(B);
	ASSERT_EQ(Selection.GetPrimarySelectedActor(), A);
	Outliner.SelectRange(C, {A, B, C});
	ASSERT_EQ(Selection.GetSelectedActors().size(), 2u);
	EXPECT_EQ(Selection.GetSelectedActors()[0].Get(), B);
	EXPECT_EQ(Selection.GetSelectedActors()[1].Get(), C);
	EXPECT_EQ(Selection.GetPrimarySelectedActor(), C);
	LevelState.Synchronize(nullptr);
	EXPECT_TRUE(Selection.GetSelectedActors().empty());
	EXPECT_EQ(Selection.GetPrimarySelectedActor(), nullptr);
}

TEST(FActiveLevelStateTests, PlaySwitchesDisplayedWorldAndClearsSelectionInBothDirections)
{
	using namespace Durin;
	using namespace Durin::LevelEditor;
	Tests::FActorEditorFixture Editor;
	FLevelEditorContext Context;
	Context.EditorHost = Editor.GetEditor();
	FActiveLevelState LevelState(Context);
	auto* Level = Editor.GetWorld()->InitializePersistentLevel();
	ASSERT_NE(Level, nullptr);
	ASSERT_TRUE(Editor.GetWorld()->SetCurrentLevel(Level));
	LevelState.SynchronizeActiveWorld();
	ASSERT_EQ(Context.GetLevel(), Level);
	EXPECT_FALSE(Context.IsReadOnly());
	auto* Actor = Level->SpawnActor<AActor>("DocumentSelectionActor");
	ASSERT_NE(Actor, nullptr);
	Context.GetMutableSelectionSet().SelectActor(Actor);
	std::string Error;
	ASSERT_TRUE(Context.EditorHost->StartPlaySession(Level, &Error)) << Error;
	LevelState.SynchronizeActiveWorld();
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
	Context.EditorHost->StopPlaySession();
	LevelState.SynchronizeActiveWorld();
	EXPECT_EQ(Context.GetWorld(), Editor.GetWorld());
	EXPECT_EQ(Context.GetLevel(), Level);
	EXPECT_FALSE(Context.IsReadOnly());
	EXPECT_TRUE(Context.GetSelectedActors().empty());
}
