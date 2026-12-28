#include "../MonaTestDrag.h"
#include "Panels/DetailsPanelTargeting.h"
#include "Math/Operations.h"
#include "Application/MonaDecoratedDragDropOp.h"
#include "Panels/MonaDetails.h"
#include "Workspace/LevelEditorCommands.h"
#include "Widgets/MControls.h"
#include "EditorStyle.h"
#include "Viewport/TransformGizmoStateTarget.h"
#include "Viewport/TransformProxy.h"
#include "PropertyEditor/DetailLayoutBuilder.h"
#include "PropertyEditor/MonaDetailsView.h"
#include "PropertyEditor/RetainedPropertyLayout.h"
#include "PropertyEditor/NumericPropertyEdit.h"
#include "PropertyEditor/PropertyHandle.h"
#include "PropertyEditor/MObjectReference.h"
#include "Actors/CameraActor.h"
#include "Actors/PostProcessVolume.h"
#include "Actors/SceneOutlinerDragDrop.h"
#include "Editor/EditorHistoryCommands.h"
#include "Editor/EditorTransactionTestSupport.h"
#include "LevelEditorModeTestHost.h"
#include "Components/CameraComponent.h"
#include "Components/DirectionalLightComponent.h"
#include "Components/SkyLightComponent.h"
#include "Texture/TextureCube.h"
#include "Components/VolumetricCloudComponent.h"
#include "Widgets/MonaWidgetRoot.h"
#include "Widgets/MTreeExpander.h"
#include "Widgets/MTableView.h"
#include "Widgets/MWindow.h"
#include "Editor/EditorActorSubsystemTestSupport.h"
#include "Editor/PlayWorldCommands.h"
#include "Panels/WorldOutlinerRangeSelection.h"
#include "Panels/WorldOutlinerRowSelection.h"
#include "Panels/WorldOutlinerTreeSelection.h"
#include "Panels/WorldOutlinerTreeDragDrop.h"
#include "Actors/SceneOutlinerDropTarget.h"
#include "Workspace/ActorHierarchyDropTarget.h"
#include "DObject/Package.h"
#include "DObject/PropertyChange.h"

#include "Components/ActorComponent.h"
#include "Components/SceneComponent.h"
#include "Components/PointLightComponent.h"
#include "DObject/Property.h"
#include "DObject/ObjectDelegates.h"
#include "DObject/ObjectLifecycle.h"
#include "Engine/Actor.h"
#include "Engine/Level.h"
#include "Engine/World.h"
#include "Application/MonaUICommandList.h"
#include "Workspace/LevelEditorContext.h"
#include "DObject/DObjectGlobals.h"

#include <gtest/gtest.h>

namespace
{
	using namespace Durin;

	auto MakeDetailsHistoryCommands(DTransactor& History) -> FEditorHistoryCommands
	{
		return FEditorHistoryCommands({[&] { EXPECT_TRUE(History.Undo()); }, [&] { return History.CanUndo(); }},
			{[&] { EXPECT_TRUE(History.Redo()); }, [&] { return History.CanRedo(); }});
	}

	auto BuildComponentPropertyRows(DSceneComponent& Component) -> std::vector<PropertyEditor::FRetainedPropertyRow>
	{
		const auto Layout = CreateDetailLayoutBuilder();
		Layout->ApplyRegisteredCustomizations(&Component);
		Layout->AddDefaultProperties(&Component, false);
		return PropertyEditor::BuildVisiblePropertyRows(*Layout);
	}

	auto TabToField(FMonaWidgetRoot& Root) -> bool
	{
		const auto Start = Root.GetFocus();
		do
		{
			if (!Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Tab})) return false;
			const auto Focus = Root.GetFocus();
			if (!Focus || (Focus->GetName() != FName("DetailsGroup") && Focus->GetName() != FName("ReferenceActions")
				&& Focus->GetName() != FName("ResetToDefault"))) return true;
		} while (Root.GetFocus() != Start);
		return false;
	}

	auto FocusComponentTree(FMonaWidgetRoot& Root) -> std::shared_ptr<MTreeView>
	{
		Root.SetFocus(nullptr);
		for (int Step = 0; Step < 5; ++Step)
		{
			if (!Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Tab})) break;
			if (auto Tree = std::dynamic_pointer_cast<MTreeView>(Root.GetFocus())) return Tree;
		}
		return {};
	}

	auto ClickDetailsButton(FMonaWidgetRoot& Root, FName Name) -> bool
	{
		// Locate header and filter actions by their accessible names.
		for (float Y = 4; Y < 90; Y += 8)
			for (float X = 8; X < 460; X += 24)
				for (auto Hit = Root.Pick({X, Y}); Hit; Hit = Hit->GetParent())
					if (Hit->GetName() == Name)
						return Root.Dispatch({EMonaInput::Down, {X, Y}}) && Root.Dispatch({EMonaInput::Up, {X, Y}});
		return false;
	}

	auto PickNumber(FMonaWidgetRoot& Root, FVector2f Position) -> std::shared_ptr<MNumericDrag>
	{
		for (auto Hit = Root.Pick(Position); Hit; Hit = Hit->GetParent())
			if (auto Number = std::dynamic_pointer_cast<MNumericDrag>(Hit)) return Number;
		return {};
	}
}

TEST(FDetailsPanelTargetingTests, ActorReferenceSearchRejectsRetiredRowsAndKeepsSelectionIndependent)
{
	using namespace Durin;
	using namespace Durin::PropertyEditor;
	auto* World = NewObject<DWorld>(GetTransientPackage(), "ActorReferenceWorld");
	ASSERT_TRUE(World->InitWorld());
	auto* Level = World->GetPersistentLevel();
	auto* Owner = Level->SpawnActor<AActor>("CameraSearchOwner");
	auto* Target = Level->SpawnActor<ACameraActor>("CameraSearchTarget");
	ASSERT_TRUE(Owner && Target);
	LevelEditor::FLevelEditorContext Context;
	Context.SynchronizeWorld(World);
	Context.GetMutableSelectionSet().SelectActor(Owner);
	FWeakObjectPtr Assigned;
	std::string Error;
	AActor* Selected = nullptr;
	AActor* Focused = nullptr;
	std::string ClipboardText;
	auto Row = MObjectReference::Create("Camera", ACameraActor::StaticClass(), {FWeakObjectPtr{}, "Null"},
		[&](FReferenceValue Next) { Assigned = std::get<FWeakObjectPtr>(Next); return true; }, {},
		[&](std::string Message) { Error = std::move(Message); }, TObjectKey<AActor>(Owner), {}, {
			.SelectedActor = [&] { return Selected; },
			.FocusActor = [&](AActor* Actor) { Focused = Actor; },
			.Copy = [&](const std::string& Text) { ClipboardText = Text; return true; },
			.Paste = [&] { return std::optional{ClipboardText}; }});
	Durin::Tests::FMonaTestDrag Gesture;
	auto& Root = Gesture.Destination;
	ASSERT_TRUE(Root.SetSurface({500, 300}, 1));
	ASSERT_TRUE(Root.SetContent(Row));
	auto Key = [&](EKey Code) { return Root.Dispatch({EMonaInput::KeyDown, {}, Code}); };
	auto Refresh = [&] { Row->Refresh(); Root.Update(); };
	Refresh();
	ASSERT_TRUE(Key(EKey::Tab) && Key(EKey::Enter));
	const auto Value = Root.GetFocus();
	Refresh();
	ASSERT_TRUE(Key(EKey::Escape));
	Refresh();
	EXPECT_EQ(Root.GetFocus(), Value);
	ASSERT_TRUE(Assigned.GetKey().IsNull());
	ASSERT_TRUE(Key(EKey::Enter));
	Refresh();
	ASSERT_TRUE(Key(EKey::Tab));
	for (char Ch : std::string_view("camerasearch"))
		ASSERT_TRUE(Root.Dispatch({.Type = EMonaInput::Character, .Codepoint = uint32(Ch)}));
	Refresh();
	ASSERT_TRUE(Key(EKey::Tab) && Key(EKey::Enter));
	ASSERT_TRUE(Level->DestroyActor(Target));
	ASSERT_TRUE(Key(EKey::Enter));
	EXPECT_FALSE(Error.empty());
	EXPECT_TRUE(Assigned.GetKey().IsNull());
	auto* Replacement = Level->SpawnActor<ACameraActor>("CameraSearchReplacement");
	ASSERT_TRUE(Replacement);
	Refresh();
	ASSERT_TRUE(Key(EKey::Enter) && Key(EKey::Enter));
	Refresh();
	EXPECT_EQ(Assigned.Get(), Replacement);
	EXPECT_EQ(Root.GetFocus(), Value);
	Row->Display({Assigned, "Replacement"});
	ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::C, 0, EKeyModFlags::Control}));
	EXPECT_EQ(ClipboardText, Replacement->GetObjectPath());
	ASSERT_TRUE(Key(EKey::Tab) && Key(EKey::Enter) && Key(EKey::Down) && Key(EKey::Enter));
	EXPECT_EQ(Focused, Replacement);
	Selected = Level->SpawnActor<ACameraActor>("AnotherCamera");
	ASSERT_TRUE(Selected);
	ASSERT_TRUE(Key(EKey::Enter) && Key(EKey::Enter));
	EXPECT_EQ(Assigned.Get(), Selected);
	ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::V, 0, EKeyModFlags::Control}));
	EXPECT_EQ(Assigned.Get(), Replacement);
	auto Drop = [&](AActor* Actor) {
		ASSERT_TRUE(Gesture.Start(std::make_shared<FActorDragDropOp>(TObjectKey(Level),
			std::vector{TObjectKey<AActor>(Actor)}, "Actor")));
		ASSERT_TRUE(Root.Dispatch({EMonaInput::Move, {10, 10}}));
		EXPECT_EQ(Assigned.Get(), Replacement);
		ASSERT_TRUE(Root.Dispatch({EMonaInput::Up, {10, 10}}));
	};
	ASSERT_NO_FATAL_FAILURE(Drop(Owner));
	EXPECT_EQ(Assigned.Get(), Replacement);
	ASSERT_NO_FATAL_FAILURE(Drop(Selected));
	EXPECT_EQ(Assigned.Get(), Selected);
	EXPECT_EQ(Context.GetPrimarySelectedActor(), Owner);
}

TEST(FDetailsPanelTargetingTests, RetainedComponentRequiresSingleExplicitEditableSelection)
{
	using namespace Durin;
	using namespace LevelEditor::DetailsPanelTargeting;
	auto* World = NewObject<DWorld>(GetTransientPackage(), "ComponentRowSelection");
	ASSERT_TRUE(World->InitWorld());
	auto* Level = World->GetPersistentLevel();
	auto* Actor = Level->SpawnActor<AActor>("Owner");
	auto* Other = Level->SpawnActor<AActor>("Other");
	ASSERT_TRUE(Actor && Other);
	auto* Scene = Cast<DSceneComponent>(Actor->AddInstanceComponent(DSceneComponent::StaticClass(), "Scene"));
	ASSERT_TRUE(Scene);
	LevelEditor::FLevelEditorContext Context;
	Context.SynchronizeWorld(World);
	auto& Selection = Context.GetMutableSelectionSet();
	EXPECT_FALSE(ResolveTarget(nullptr, false).SceneComponent());
	Selection.SelectActor(Actor);
	EXPECT_EQ(ResolveTarget(&Selection, false).Actor.ResolveObjectPtr(), Actor);
	EXPECT_FALSE(ResolveTarget(&Selection, false).SceneComponent());
	Selection.SelectComponent(Scene);
	EXPECT_EQ(ResolveTarget(&Selection, false).SceneComponent(), Scene);
	EXPECT_FALSE(ResolveTarget(&Selection, false).bReadOnly);
	EXPECT_TRUE(ResolveTarget(&Selection, true).bReadOnly);
	Scene->SetCreationMethod(EComponentCreationMethod::Generated);
	EXPECT_TRUE(ResolveTarget(&Selection, false).bReadOnly);
	Scene->SetCreationMethod(EComponentCreationMethod::Instance);
	Selection.SetSelectedActors({Actor, Other}, Actor);
	EXPECT_TRUE(ResolveTarget(&Selection, false).bMultiple);
}

TEST(FDetailsPanelTargetingTests, ComponentTreeRetainsBranchesAndScrollByActor)
{
	using namespace Durin;
	using namespace LevelEditor;
	Tests::FActorEditorFixture Editor;
	FLevelEditorContext Context;
	Context.EditorHost = Editor.GetEditor();
	Context.SynchronizeActiveWorld();
	auto* Actor = Context.GetLevel()->SpawnActor<AActor>("Owner");
	ASSERT_TRUE(Actor);
	auto* Base = Cast<DSceneComponent>(Actor->AddInstanceComponent(DSceneComponent::StaticClass(), "Base"));
	auto* Child = Cast<DSceneComponent>(Actor->AddInstanceComponent(DSceneComponent::StaticClass(), "Child"));
	ASSERT_TRUE(Base && Child);
	Actor->SetRootComponent(Base);
	ASSERT_TRUE(Child->SetupAttachment(Base));
	auto* Leaf = Cast<DSceneComponent>(Actor->AddInstanceComponent(DSceneComponent::StaticClass(), "Leaf"));
	ASSERT_TRUE(Leaf && Leaf->SetupAttachment(Child));
	std::vector<DActorComponent*> Siblings;
	for (int I = 0; I < 10; ++I)
		Siblings.push_back(Actor->AddInstanceComponent(DSceneComponent::StaticClass(), std::format("Part{}", I)));
	auto* Other = Context.GetLevel()->SpawnActor<AActor>("Other");
	ASSERT_TRUE(Other);
	auto& Selection = Context.GetMutableSelectionSet();
	Selection.SelectActor(Actor);
	Tests::FLevelEditorModeTestHost Host(Context);
	auto& History = *Editor.GetTransactions();
	auto Commands = MakeDetailsHistoryCommands(History);
	auto Details = std::make_shared<FMonaDetails>(Host, Context, PropertyEditor::BuildVisibleDetailRows,
		[] { return true; }, Commands, PropertyEditor::FReferenceActions{}, std::make_shared<FLevelEditorCommands>(Context, nullptr));
	std::vector<float> SavedShares;
	Details->SetComponentLayout(0, [&](float Share) { SavedShares.push_back(Share); });
	FMonaWidgetRoot Root;
	ASSERT_TRUE(Root.SetSurface({460, 780}, 1));
	ASSERT_TRUE(Root.SetContent(Details->Content(History)));
	FEditorStyle Theme;
	ASSERT_TRUE(Theme.Publish({}));
	Root.SetStyleSource(Theme.GetSource());
	auto Refresh = [&] { Root.TickWidgets(); Root.Update(); return FocusComponentTree(Root); };
	Selection.SelectComponent(Leaf);
	auto Tree = Refresh();
	ASSERT_TRUE(Tree);
	ASSERT_TRUE(Tree->SetItemExpansion({3}, false));
	EXPECT_TRUE(Tree->GetSelectedItems().empty());
	ASSERT_TRUE(Tree->SetItemExpansion({3}, true));
	EXPECT_EQ(Tree->GetSelectedItems().size(), 1u);
	ASSERT_TRUE(Tree->SetItemExpansion({3}, false));
	const float Offset = 4.5f * Tree->GetLineHeight();
	ASSERT_TRUE(Tree->SetScrollOffset(Offset));
	Root.Update();
	Selection.SelectComponent(Siblings[4]);
	Tree = Refresh();
	ASSERT_TRUE(Tree);
	EXPECT_FALSE(Tree->IsItemExpanded({3}));
	EXPECT_FLOAT_EQ(Tree->GetOffset(), Offset);
	ASSERT_TRUE(ClickDetailsButton(Root, "Search Components"));
	auto Search = std::dynamic_pointer_cast<MEditableText>(Root.GetFocus());
	ASSERT_TRUE(Search);
	auto Filter = [&](std::string Text) {
		Search->SetText(std::move(Text));
		Root.TickWidgets();
		Root.Update();
	};
	Filter("lEaF");
	auto LeafRow = Tree->GetVisibleRow(FMonaListItemId{4});
	ASSERT_TRUE(LeafRow);
	Filter("eaf");
	EXPECT_EQ(Tree->GetVisibleRow(FMonaListItemId{4}), LeafRow);
	EXPECT_EQ(Tree->GetItemsSource()->GetItems().size(), 4u);
	EXPECT_TRUE(Tree->IsItemExpanded({3}));
	EXPECT_TRUE(Tree->GetSelectedItems().empty());
	EXPECT_EQ(Selection.GetSelectedComponent(), Siblings[4]);
	ASSERT_TRUE(Root.SetFocus(Tree));
	Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Delete});
	EXPECT_TRUE(Actor->OwnsComponent(Siblings[4]));
	EXPECT_FALSE(History.CanUndo());
	Filter("missing");
	EXPECT_TRUE(Tree->GetItemsSource()->GetItems().empty());
	Filter("Scene Component");
	EXPECT_EQ(Tree->GetItemsSource()->GetItems().size(), 14u);
	Filter("");
	EXPECT_FALSE(Tree->IsItemExpanded({3}));
	EXPECT_FLOAT_EQ(Tree->GetOffset(), Offset);
	EXPECT_EQ(Tree->GetSelectedItems().size(), 1u);
	Selection.SelectActor(Other);
	ASSERT_TRUE(Refresh());
	Selection.SelectActor(Actor);
	Tree = Refresh();
	ASSERT_TRUE(Tree);
	EXPECT_FALSE(Tree->IsItemExpanded({3}));
	EXPECT_FLOAT_EQ(Tree->GetOffset(), Offset);
	// Hide a row above the viewport. The same component must remain half visible at the top.
	ASSERT_TRUE(Cast<DSceneComponent>(Siblings.front())->SetupAttachment(Child));
	Tree = Refresh();
	ASSERT_TRUE(Tree);
	EXPECT_FLOAT_EQ(Tree->GetOffset(), Offset - Tree->GetLineHeight());
	Selection.SelectComponent(Leaf);
	Tree = Refresh();
	ASSERT_TRUE(Tree);
	EXPECT_TRUE(Tree->IsItemExpanded({3}));
	EXPECT_TRUE(Tree->GetVisibleRow(FMonaListItemId{4}));
	auto Table = std::dynamic_pointer_cast<MTableView>(Tree->GetParent());
	ASSERT_TRUE(Table);
	const auto Track = Table->GetScrollBar()->GetArrangedGeometry().Bounds;
	ASSERT_GT(Track.Max.x, Track.Min.x);
	const FVector2f Page{(Track.Min.x + Track.Max.x) / 2, Track.Max.y - 2};
	const float Before = Tree->GetOffset();
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Down, Page}));
	Root.Dispatch({EMonaInput::Up, Page});
	Root.Update();
	EXPECT_GT(Tree->GetOffset(), Before);
	const auto Initial = Tree->GetScrollMetrics().Viewport;
	const FVector2f Handle{100, Track.Max.y + 4};
	auto Hit = Root.Pick(Handle);
	ASSERT_TRUE(Hit);
	ASSERT_EQ(Hit->GetName(), FName("ComponentTreeHeight"));
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Down, Handle}));
	auto End = Handle + FVector2f{0, 46};
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Move, End}));
	Root.Update();
	EXPECT_FLOAT_EQ(Tree->GetScrollMetrics().Viewport, Initial + 46);
	EXPECT_TRUE(SavedShares.empty());
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Up, End}));
	ASSERT_EQ(SavedShares.size(), 1u);
	EXPECT_GT(SavedShares.front(), 0.f);
	ASSERT_TRUE(Root.SetSurface({460, 600}, 1));
	Root.Update();
	EXPECT_LT(Tree->GetScrollMetrics().Viewport, Initial + 46);
	ASSERT_TRUE(Root.SetSurface({460, 780}, 1));
	Root.Update();
	EXPECT_FLOAT_EQ(Tree->GetScrollMetrics().Viewport, Initial + 46);
	Selection.SelectComponent(Base);
	Tree = Refresh();
	ASSERT_TRUE(Tree);
	EXPECT_FLOAT_EQ(Tree->GetScrollMetrics().Viewport, Initial + 46);
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Down, End}));
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Move, Handle}));
	Root.Update();
	ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Escape}));
	Root.Update();
	EXPECT_FLOAT_EQ(Tree->GetScrollMetrics().Viewport, Initial + 46);
	EXPECT_EQ(Root.GetFocus(), Tree);
	ASSERT_EQ(SavedShares.size(), 1u);
	for (double Time : {1., 1.1})
	{
		ASSERT_TRUE(Root.Dispatch({EMonaInput::Down, End}, Time));
		Root.Dispatch({EMonaInput::Up, End}, Time);
		Root.Update();
	}
	ASSERT_EQ(SavedShares.size(), 2u);
	EXPECT_EQ(SavedShares.back(), 0.f);
	EXPECT_FLOAT_EQ(Tree->GetScrollMetrics().Viewport, Initial);
	EXPECT_FALSE(History.CanUndo());
}

TEST(FDetailsPanelTargetingTests, ComponentMenusAndDropsUseCapturedTargetsAndHistory)
{
	using namespace Durin;
	using namespace LevelEditor;
	Tests::FActorEditorFixture Editor;
	FLevelEditorContext Context;
	Context.EditorHost = Editor.GetEditor();
	Context.SynchronizeActiveWorld();
	auto* Actor = Context.GetLevel()->SpawnActor<AActor>("Owner");
	ASSERT_TRUE(Actor);
	auto* Base = Cast<DSceneComponent>(Actor->AddInstanceComponent(DSceneComponent::StaticClass(), "Base"));
	auto* Child = Cast<DSceneComponent>(Actor->AddInstanceComponent(DSceneComponent::StaticClass(), "Child"));
	ASSERT_TRUE(Base && Child);
	Actor->SetRootComponent(Base);
	ASSERT_TRUE(Child->SetupAttachment(Base));
	Child->SetRelativeLocation({4, 0, 0});
	auto& Selection = Context.GetMutableSelectionSet();
	Selection.SelectActor(Actor);
	Tests::FLevelEditorModeTestHost Host(Context);
	auto& History = *Editor.GetTransactions();
	auto Commands = MakeDetailsHistoryCommands(History);
	bool Allow = true;
	auto Details = std::make_shared<FMonaDetails>(Host, Context, PropertyEditor::BuildVisibleDetailRows,
		[&] { return Allow; }, Commands, PropertyEditor::FReferenceActions{}, std::make_shared<FLevelEditorCommands>(Context, nullptr));
	FMonaWidgetRoot Root;
	ASSERT_TRUE(Root.SetSurface({460, 780}, 1));
	struct FDragObserver final : MVerticalBox
	{
		std::shared_ptr<FMonaDecoratedDragDropOp> Drag;
		auto OnDragEnter(const FMonaDragDropEvent& Event) -> void override
		{
			Drag = Event.GetOperationAs<FMonaDecoratedDragDropOp>();
		}
	};
	auto Observer = std::make_shared<FDragObserver>();
	Observer->AddChild(Details->Content(History), FMonaBoxSize::Fill());
	ASSERT_TRUE(Root.SetContent(Observer));
	FEditorStyle Theme;
	ASSERT_TRUE(Theme.Publish({}));
	Root.SetStyleSource(Theme.GetSource());
	auto Refresh = [&] { Root.TickWidgets(); Root.Update(); };
	auto Key = [&](EKey Code) { return Root.Dispatch({EMonaInput::KeyDown, {}, Code}); };
	Refresh();
	const auto BeforeAdd = History.GetQueueLength();
	auto AddCamera = [&] {
		ASSERT_TRUE(ClickDetailsButton(Root, "AddComponent"));
		Refresh();
		ASSERT_TRUE(std::dynamic_pointer_cast<MEditableText>(Root.GetFocus()));
		for (char C : std::string_view("camera"))
			ASSERT_TRUE(Root.Dispatch({.Type = EMonaInput::Character, .Codepoint = uint32(C)}));
		Refresh();
		ASSERT_TRUE(Key(EKey::Tab));
		auto Choice = std::dynamic_pointer_cast<MButton>(Root.GetFocus());
		ASSERT_TRUE(Choice);
		ASSERT_NE(Choice->GetCaption().find("Camera"), std::string::npos);
		ASSERT_TRUE(Key(EKey::Enter));
		Refresh();
		// Realize the row before the panel can focus its name.
		Refresh();
		ASSERT_TRUE(std::dynamic_pointer_cast<MTextEntry>(Root.GetFocus()));
	};
	ASSERT_NO_FATAL_FAILURE(AddCamera());
	auto* CancelledCamera = Selection.GetSelectedComponent();
	ASSERT_TRUE(CancelledCamera);
	const auto DefaultName = CancelledCamera->GetName();
	ASSERT_TRUE(Root.Dispatch({.Type = EMonaInput::Character, .Codepoint = 'X'}));
	ASSERT_TRUE(Key(EKey::Escape));
	Refresh();
	EXPECT_EQ(CancelledCamera->GetName(), DefaultName);
	EXPECT_TRUE(Actor->OwnsComponent(CancelledCamera));
	ASSERT_TRUE(std::dynamic_pointer_cast<MTreeView>(Root.GetFocus()));
	ASSERT_TRUE(History.Undo());
	Refresh();
	EXPECT_FALSE(Actor->OwnsComponent(CancelledCamera));
	ASSERT_NO_FATAL_FAILURE(AddCamera());
	auto* Camera = Cast<DCameraComponent>(Selection.GetSelectedComponent());
	ASSERT_TRUE(Camera);
	EXPECT_EQ(Camera->GetAttachParent(), Base);
	auto Field = std::dynamic_pointer_cast<MTextEntry>(Root.GetFocus());
	ASSERT_TRUE(Field);
	EXPECT_EQ(Field->GetDraft(), Camera->GetName());
	EXPECT_FALSE(History.IsActive());
	for (char C : std::string_view("KeyCamera"))
		ASSERT_TRUE(Root.Dispatch({.Type = EMonaInput::Character, .Codepoint = uint32(C)}));
	ASSERT_TRUE(Key(EKey::Enter));
	Refresh();
	EXPECT_EQ(Camera->GetName(), "KeyCamera");
	ASSERT_TRUE(std::dynamic_pointer_cast<MTreeView>(Root.GetFocus()));
	ASSERT_EQ(History.GetQueueLength(), BeforeAdd + 1);
	ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Z, 0, EKeyModFlags::Control}));
	Refresh();
	EXPECT_FALSE(Actor->OwnsComponent(Camera));
	ASSERT_TRUE(std::dynamic_pointer_cast<MTreeView>(Root.GetFocus()));
	ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Y, 0, EKeyModFlags::Control}));
	Refresh();
	EXPECT_EQ(Camera->GetAttachParent(), Base);
	EXPECT_EQ(Camera->GetName(), "KeyCamera");
	EXPECT_EQ(Selection.GetSelectedComponent(), Camera);
	ASSERT_TRUE(std::dynamic_pointer_cast<MTreeView>(Root.GetFocus()));
	auto Position = [&](uint64 Id) {
		auto Tree = FocusComponentTree(Root);
		auto Row = Tree ? Tree->GetVisibleRow(FMonaListItemId{Id}) : nullptr;
		if (!Row) return FVector2f{};
		const auto Clip = Row->GetArrangedGeometry().Clip;
		return (Clip.Min + Clip.Max) * 0.5f;
	};
	auto Drop = [&](uint64 From, uint64 To, std::string_view Hint) {
		const auto Origin = Position(From), End = Position(To);
		ASSERT_TRUE(Root.Dispatch({EMonaInput::Down, Origin}));
		Refresh();
		ASSERT_TRUE(Root.Dispatch({EMonaInput::Move, End}));
		ASSERT_TRUE(Root.IsDragDropping());
		ASSERT_TRUE(Observer->Drag);
		EXPECT_EQ(Observer->Drag->GetToolTip(), Hint);
		Root.Dispatch({EMonaInput::Up, End});
		Refresh();
	};
	const auto World = Camera->GetWorldLocation();
	const auto Count = History.GetQueueLength();
	Allow = false;
	ASSERT_NO_FATAL_FAILURE(Drop(4, 3, "Attach to Child (Keep World)"));
	EXPECT_EQ(Camera->GetAttachParent(), Base);
	Allow = true;
	ASSERT_NO_FATAL_FAILURE(Drop(4, 3, "Attach to Child (Keep World)"));
	ASSERT_EQ(Camera->GetAttachParent(), Child);
	EXPECT_EQ(Camera->GetWorldLocation(), World);
	ASSERT_NO_FATAL_FAILURE(Drop(3, 4, "Cannot attach to a descendant"));
	EXPECT_EQ(Child->GetAttachParent(), Base);
	EXPECT_EQ(History.GetQueueLength(), Count + 1);
	ASSERT_TRUE(History.Undo());
	Refresh();
	EXPECT_EQ(Camera->GetAttachParent(), Base);
	ASSERT_TRUE(History.Redo());
	Refresh();
	ASSERT_NO_FATAL_FAILURE(Drop(4, 1, "Detach (Keep World)"));
	EXPECT_FALSE(Camera->GetAttachParent());
	auto Action = [&](uint64 Id, std::string_view Caption) {
		ASSERT_TRUE(Root.Dispatch({EMonaInput::ContextMenu, Position(Id)}));
		Refresh();
		for (int I = 0; I < 10; ++I)
		{
			auto Button = std::dynamic_pointer_cast<MButton>(Root.GetFocus());
			ASSERT_TRUE(Button);
			if (Button->GetCaption() == Caption)
			{
				ASSERT_TRUE(Key(EKey::Enter));
				Refresh();
				return;
			}
			ASSERT_TRUE(Key(EKey::Down));
		}
		FAIL() << Caption;
	};
	ASSERT_NO_FATAL_FAILURE(Action(4, "Duplicate"));
	auto* Copy = Selection.GetSelectedComponent();
	ASSERT_TRUE(Copy && Copy != Camera);
	ASSERT_NO_FATAL_FAILURE(Action(5, "Delete"));
	EXPECT_FALSE(Actor->OwnsComponent(Copy));
	ASSERT_TRUE(History.Undo());
	Refresh();
	EXPECT_TRUE(Actor->OwnsComponent(Copy));
	ASSERT_NO_FATAL_FAILURE(Action(4, "Copy"));
	ASSERT_NO_FATAL_FAILURE(Action(3, "Paste"));
	auto* Pasted = Cast<DCameraComponent>(Selection.GetSelectedComponent());
	ASSERT_TRUE(Pasted && Pasted != Camera);
	EXPECT_EQ(Pasted->GetAttachParent(), Child);
	ASSERT_TRUE(History.Undo());
	Refresh();
	ASSERT_NO_FATAL_FAILURE(Drop(4, 2, "Attach to Root or Make Root"));
	auto First = std::dynamic_pointer_cast<MButton>(Root.GetFocus());
	ASSERT_TRUE(First);
	EXPECT_EQ(First->GetCaption(), "Attach to Root");
	ASSERT_TRUE(Key(EKey::Down) && Key(EKey::Enter));
	Refresh();
	EXPECT_EQ(Actor->GetRootComponent(), Camera);
	EXPECT_EQ(Base->GetAttachParent(), Camera);
	ASSERT_TRUE(History.Undo());
	Refresh();
	EXPECT_EQ(Actor->GetRootComponent(), Base);
	ASSERT_NO_FATAL_FAILURE(Action(3, "Make Root"));
	EXPECT_EQ(Actor->GetRootComponent(), Child);
	ASSERT_TRUE(FocusComponentTree(Root));
	ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::C, 0, EKeyModFlags::Control}));
	ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::V, 0, EKeyModFlags::Control}));
	Refresh();
	auto* NewChild = Cast<DSceneComponent>(Selection.GetSelectedComponent());
	ASSERT_TRUE(NewChild && NewChild != Child);
	EXPECT_EQ(NewChild->GetClass(), Child->GetClass());
	EXPECT_EQ(NewChild->GetAttachParent(), Child);

	auto Pick = [&](uint64 Id, EKeyModFlags Mods, size_t Expected) {
		auto Point = Position(Id);
		ASSERT_TRUE(Root.Dispatch({.Type = EMonaInput::Down, .Position = Point, .Mods = Mods}));
		// The native window forwards modifiers only on mouse-down.
		ASSERT_TRUE(Root.Dispatch({EMonaInput::Up, Point}));
		Refresh();
		auto Tree = FocusComponentTree(Root);
		ASSERT_TRUE(Tree);
		EXPECT_EQ(Tree->GetSelectedItems().size(), Expected);
	};
	ASSERT_EQ(FocusComponentTree(Root)->GetSelectedItems().size(), 2u);
	ASSERT_TRUE(History.Undo());
	Refresh();
	ASSERT_NO_FATAL_FAILURE(Pick(4, EKeyModFlags::None, 1));
	ASSERT_NO_FATAL_FAILURE(Pick(5, EKeyModFlags::Control, 2));
	auto CheckFocusedPair = [&] {
		auto Tree = std::dynamic_pointer_cast<MTreeView>(Root.GetFocus());
		ASSERT_TRUE(Tree);
		EXPECT_EQ(Tree->GetSelectedItems().size(), 2u);
	};
	ASSERT_NO_FATAL_FAILURE(Drop(4, 3, "Attach 2 to Child (Keep World)"));
	EXPECT_EQ(Camera->GetAttachParent(), Child);
	EXPECT_EQ(Cast<DSceneComponent>(Copy)->GetAttachParent(), Child);
	ASSERT_NO_FATAL_FAILURE(CheckFocusedPair());
	ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::D, 0, EKeyModFlags::Control}));
	Refresh();
	ASSERT_NO_FATAL_FAILURE(CheckFocusedPair());
	ASSERT_EQ(Actor->GetComponents().size(), 6u);
	auto* Duplicate = Selection.GetSelectedComponent();
	ASSERT_TRUE(History.Undo());
	Refresh();
	ASSERT_NO_FATAL_FAILURE(CheckFocusedPair());
	EXPECT_EQ(Selection.GetSelectedComponent(), Copy);
	ASSERT_TRUE(History.Redo());
	Refresh();
	ASSERT_NO_FATAL_FAILURE(CheckFocusedPair());
	EXPECT_EQ(Selection.GetSelectedComponent(), Duplicate);
	ASSERT_TRUE(History.Undo());
	Refresh();
	ASSERT_NO_FATAL_FAILURE(Pick(4, EKeyModFlags::None, 1));
	ASSERT_NO_FATAL_FAILURE(Pick(5, EKeyModFlags::Control, 2));
	ASSERT_NO_FATAL_FAILURE(Action(4, "Duplicate 2 selected"));
	ASSERT_NO_FATAL_FAILURE(CheckFocusedPair());
	EXPECT_EQ(Actor->GetComponents().size(), 6u);
	ASSERT_TRUE(Key(EKey::Delete));
	Refresh();
	EXPECT_EQ(Actor->GetComponents().size(), 4u);
	EXPECT_FALSE(Selection.GetSelectedComponent());
	ASSERT_TRUE(History.Undo());
	Refresh();
	ASSERT_NO_FATAL_FAILURE(CheckFocusedPair());
	ASSERT_TRUE(History.Redo());
	Refresh();
	EXPECT_FALSE(Selection.GetSelectedComponent());
	for (int I = 0; I < 3; ++I) ASSERT_TRUE(History.Undo());
	Refresh();
	EXPECT_FALSE(Camera->GetAttachParent());
	EXPECT_FALSE(Cast<DSceneComponent>(Copy)->GetAttachParent());
	ASSERT_NO_FATAL_FAILURE(Pick(3, EKeyModFlags::None, 1));
	ASSERT_NO_FATAL_FAILURE(Pick(4, EKeyModFlags::Control, 2));
	ASSERT_NO_FATAL_FAILURE(Pick(4, EKeyModFlags::Control, 1));
	ASSERT_NO_FATAL_FAILURE(Pick(3, EKeyModFlags::Shift, 3));
	ASSERT_NO_FATAL_FAILURE(Pick(3, EKeyModFlags::None, 1));
	// The promoted root precedes Base in display order despite its larger stable id.
	ASSERT_NO_FATAL_FAILURE(Pick(4, EKeyModFlags::Shift, 3));
	ASSERT_NO_FATAL_FAILURE(Action(2, "Copy 3 selected"));
	ASSERT_NO_FATAL_FAILURE(Action(1, "Paste"));
	ASSERT_EQ(FocusComponentTree(Root)->GetSelectedItems().size(), 3u);
	ASSERT_TRUE(History.Undo());
	Refresh();
	// Shift still extends from Child (3), even though Camera (4) was primary at paste.
	ASSERT_NO_FATAL_FAILURE(Pick(5, EKeyModFlags::Shift, 4));
	ASSERT_NO_FATAL_FAILURE(Pick(3, EKeyModFlags::None, 1));
	ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::C, 0, EKeyModFlags::Control}));

	auto* Empty = Context.GetLevel()->SpawnActor<AActor>("Empty");
	ASSERT_TRUE(Empty);
	Selection.SelectActor(Empty);
	Refresh();
	ASSERT_NO_FATAL_FAILURE(Action(1, "Paste"));
	ASSERT_TRUE(Empty->GetRootComponent());
	EXPECT_EQ(Empty->GetRootComponent(), Selection.GetSelectedComponent());
	ASSERT_TRUE(History.Undo());
	Refresh();
	EXPECT_FALSE(Empty->GetRootComponent());
}

TEST(FDetailsPanelTargetingTests, LockedHeaderEditsCapturedActorAndTracksSceneAttachments)
{
	using namespace Durin;
	using namespace LevelEditor;
	Tests::FActorEditorFixture Editor;
	FLevelEditorContext Context;
	Context.EditorHost = Editor.GetEditor();
	Context.SynchronizeActiveWorld();
	auto* Actor = Context.GetLevel()->SpawnActor<AActor>("Owner");
	auto* Other = Context.GetLevel()->SpawnActor<AActor>("Other");
	ASSERT_TRUE(Actor && Other);
	auto* Base = Cast<DSceneComponent>(Actor->AddInstanceComponent(DSceneComponent::StaticClass(), "Base"));
	auto* Child = Cast<DSceneComponent>(Actor->AddInstanceComponent(DSceneComponent::StaticClass(), "Child"));
	ASSERT_TRUE(Base && Child);
	ASSERT_TRUE(Child->SetupAttachment(Base));
	auto& Selection = Context.GetMutableSelectionSet();
	Selection.SelectActor(Actor);
	Tests::FLevelEditorModeTestHost Host(Context);
	auto History = MakeDetailsHistoryCommands(*Editor.GetTransactions());
	auto Workspace = std::make_shared<FLevelEditorCommands>(Context, nullptr);
	auto Details = std::make_shared<FMonaDetails>(Host, Context, PropertyEditor::BuildVisibleDetailRows,
		[] { return true; }, History, PropertyEditor::FReferenceActions{}, Workspace);
	FMonaWidgetRoot Root;
	ASSERT_TRUE(Root.SetSurface({460, 640}, 1));
	ASSERT_TRUE(Root.SetContent(Details->Content(*Editor.GetTransactions())));
	auto Refresh = [&] { Root.TickWidgets(); Root.Update(); };
	auto Key = [&](EKey Code) { return Root.Dispatch({EMonaInput::KeyDown, {}, Code}); };
	Refresh();
	ASSERT_TRUE(ClickDetailsButton(Root, "LockDetails"));
	Refresh();
	Selection.SelectActor(Other);
	Refresh();
	ASSERT_TRUE(Root.SetFocus(nullptr) && Key(EKey::Tab));
	ASSERT_EQ(Root.GetFocus()->GetName(), FName("ActorLabel"));
	ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::A, 0, EKeyModFlags::Control}));
	for (char C : std::string_view("Sun"))
		ASSERT_TRUE(Root.Dispatch({.Type = EMonaInput::Character, .Codepoint = uint32(C)}));
	ASSERT_TRUE(Key(EKey::Enter));
	Refresh();
	EXPECT_EQ(Actor->GetActorLabel(), "Sun");
	EXPECT_EQ(Other->GetActorLabel(), "Other");
	ASSERT_TRUE(Editor.GetTransactions()->Undo());
	Refresh();
	EXPECT_EQ(Actor->GetActorLabel(), "Owner");
	auto Tree = FocusComponentTree(Root);
	ASSERT_TRUE(Tree);
	ASSERT_TRUE(Tree->GetRowInfo({3}));
	EXPECT_EQ(Tree->GetRowInfo({3})->Depth, 2);
	Child->DetachFromComponent();
	Refresh();
	Tree = FocusComponentTree(Root);
	ASSERT_TRUE(Tree && Tree->GetRowInfo({3}));
	EXPECT_EQ(Tree->GetRowInfo({3})->Depth, 1);
	ASSERT_TRUE(Key(EKey::Down));
	Refresh();
	EXPECT_EQ(Selection.GetPrimarySelectedActor(), Other);
	EXPECT_FALSE(Selection.GetSelectedComponent());
	ASSERT_TRUE(Key(EKey::Down));
	Refresh();
	ASSERT_TRUE(Key(EKey::Delete));
	Refresh();
	EXPECT_FALSE(Actor->OwnsComponent(Child));
	ASSERT_TRUE(Editor.GetTransactions()->Undo());
	Refresh();
	Tree = FocusComponentTree(Root);
	ASSERT_TRUE(Tree);
	EXPECT_EQ(Tree->GetSelectedItems(), (std::vector<FMonaListItemId>{{3}}));
	EXPECT_EQ(Selection.GetPrimarySelectedActor(), Other);
	EXPECT_FALSE(Selection.GetSelectedComponent());
	ASSERT_TRUE(ClickDetailsButton(Root, "UnlockDetails"));
	Refresh();
	ASSERT_TRUE(Root.SetFocus(nullptr) && Key(EKey::Tab));
	auto Name = std::dynamic_pointer_cast<MEditableText>(Root.GetFocus());
	ASSERT_TRUE(Name);
	EXPECT_EQ(Name->GetText(), "Other");
	ASSERT_TRUE(Editor.GetTransactions()->Redo());
	ASSERT_TRUE(Editor.GetTransactions()->Undo());
	Refresh();
	EXPECT_EQ(Selection.GetPrimarySelectedActor(), Other);
	EXPECT_FALSE(Selection.GetSelectedComponent());
}

TEST(FDetailsPanelTargetingTests, ComponentRenameUsesTheCapturedTargetAndWorkspaceHistory)
{
	using namespace Durin;
	using namespace LevelEditor;
	Tests::FActorEditorFixture Editor;
	FLevelEditorContext Context;
	Context.EditorHost = Editor.GetEditor();
	Context.SynchronizeActiveWorld();
	auto* Actor = Context.GetLevel()->SpawnActor<AActor>("Owner");
	ASSERT_TRUE(Actor);
	auto* Part = Actor->AddInstanceComponent(DActorComponent::StaticClass(), "Original");
	ASSERT_TRUE(Part);
	auto& Selection = Context.GetMutableSelectionSet();
	Selection.SelectActor(Actor);
	Selection.SelectComponent(Part);
	Tests::FLevelEditorModeTestHost Host(Context);
	auto History = MakeDetailsHistoryCommands(*Editor.GetTransactions());
	bool Allow = true;
	auto Commands = std::make_shared<FLevelEditorCommands>(Context, nullptr, [&] { return Allow; });
	auto Details = std::make_shared<FMonaDetails>(Host, Context, PropertyEditor::BuildVisibleDetailRows,
		[] { return true; }, History, PropertyEditor::FReferenceActions{}, Commands);
	FMonaWidgetRoot Root;
	ASSERT_TRUE(Root.SetSurface({520, 480}, 1));
	ASSERT_TRUE(Root.SetContent(Details->Content(*Editor.GetTransactions())));
	auto Refresh = [&] { Root.TickWidgets(); Root.Update(); };
	auto Key = [&](EKey Code, EKeyModFlags Mods = EKeyModFlags::None) {
		Root.Dispatch({EMonaInput::KeyDown, {}, Code, 0, Mods});
		Root.Dispatch({EMonaInput::KeyUp, {}, Code});
		Refresh();
	};
	auto Type = [&](std::string_view Name) {
		for (char C : Name)
			ASSERT_TRUE(Root.Dispatch({.Type = EMonaInput::Character, .Codepoint = uint32(C)}));
	};
	auto Entry = [&] { return std::dynamic_pointer_cast<MTextEntry>(Root.GetFocus()); };
	Refresh();
	auto Picker = FocusComponentTree(Root);
	ASSERT_TRUE(Picker);
	Key(EKey::F2);
	ASSERT_TRUE(Entry());
	EXPECT_EQ(Entry()->GetDraft(), "Original");
	EXPECT_FALSE(Context.RenameDialog);
	Type("Z");
	Key(EKey::Z, EKeyModFlags::Control);
	ASSERT_TRUE(Entry());
	EXPECT_EQ(Entry()->GetDraft(), "Original");
	Type("Cancelled");
	Key(EKey::D, EKeyModFlags::Control);
	EXPECT_EQ(Actor->GetComponents().size(), 1u);
	Key(EKey::Escape);
	EXPECT_EQ(Root.GetFocus(), Picker);
	EXPECT_EQ(Part->GetName(), "Original");

	ASSERT_TRUE(Commands->Bindings.SetActiveChord(Commands->ComponentRename, {EKey::F3}));
	Key(EKey::F2);
	EXPECT_EQ(Root.GetFocus(), Picker);
	Key(EKey::F3);
	ASSERT_TRUE(Entry());
	Key(EKey::Backspace);
	Key(EKey::Enter);
	ASSERT_TRUE(Entry());
	EXPECT_TRUE(Entry()->HasValidationError());
	Allow = false;
	Type("Blocked");
	Key(EKey::Enter);
	ASSERT_TRUE(Entry());
	EXPECT_EQ(Part->GetName(), "Original");
	Allow = true;
	Key(EKey::A, EKeyModFlags::Control);
	Type("Updated");
	Key(EKey::Enter);
	ASSERT_TRUE(std::dynamic_pointer_cast<MTreeView>(Root.GetFocus()));
	EXPECT_EQ(Part->GetName(), "Updated");
	Key(EKey::Z, EKeyModFlags::Control);
	EXPECT_EQ(Part->GetName(), "Original");
	ASSERT_TRUE(std::dynamic_pointer_cast<MTreeView>(Root.GetFocus()));
	Key(EKey::Y, EKeyModFlags::Control);
	ASSERT_TRUE(std::dynamic_pointer_cast<MTreeView>(Root.GetFocus()));
	EXPECT_EQ(Part->GetName(), "Updated");
	Refresh();

	auto Tree = FocusComponentTree(Root);
	ASSERT_TRUE(Tree);
	auto Row = Tree->GetVisibleRow(FMonaListItemId{2});
	ASSERT_TRUE(Row);
	auto Clip = Row->GetArrangedGeometry().Clip;
	ASSERT_TRUE(Root.Dispatch({EMonaInput::ContextMenu, (Clip.Min + Clip.Max) * .5f}));
	Refresh();
	Key(EKey::Down);
	auto Button = std::dynamic_pointer_cast<MButton>(Root.GetFocus());
	ASSERT_TRUE(Button);
	ASSERT_EQ(Button->GetCaption(), "Rename");
	Key(EKey::Enter);
	ASSERT_TRUE(Entry());
	Type("Stale");
	ASSERT_TRUE(Actor->DestroyInstanceComponent(Part));
	auto* Replacement = Actor->AddInstanceComponent(DActorComponent::StaticClass(), "Replacement");
	ASSERT_TRUE(Replacement);
	Key(EKey::Enter);
	EXPECT_FALSE(Entry());
	EXPECT_EQ(Replacement->GetName(), "Replacement");
	EXPECT_EQ(Actor->GetActorLabel(), "Owner");
}

TEST(FDetailsPanelTargetingTests, ComponentTreeRevalidatesOwnershipAndHandoffWithoutImmediateDetails)
{
	using namespace Durin;
	using namespace LevelEditor;
	Tests::FTestEditorTransactorOwner History;
	auto* World = NewObject<DWorld>(GetTransientPackage(), "DetailsPickerWorld");
	ASSERT_TRUE(World->InitWorld());
	auto* Level = World->GetPersistentLevel();
	auto* Actor = Level->SpawnActor<AActor>("Owner");
	auto* Other = Level->SpawnActor<AActor>("Other");
	ASSERT_TRUE(Actor && Other);
	FLevelEditorContext Context;
	Context.SynchronizeWorld(World);
	Tests::FLevelEditorModeTestHost Host(Context);
	auto& Selection = Context.GetMutableSelectionSet();
	Selection.SelectActor(Actor);
	auto Commands = MakeDetailsHistoryCommands(*History.Get());
	bool Allow = false;
	auto Details = std::make_shared<FMonaDetails>(Host, Context, PropertyEditor::BuildVisibleDetailRows,
		[&] { return Allow; }, Commands);
	FMonaWidgetRoot Root;
	ASSERT_TRUE(Root.SetSurface({380, 480}, 1));
	ASSERT_TRUE(Root.SetContent(Details->Content(*History.Get())));
	Root.TickWidgets();
	auto Key = [&](EKey Code) { return Root.Dispatch({EMonaInput::KeyDown, {}, Code}); };
	auto Inspect = [&] { return DetailsPanelTargeting::ResolveTarget(&Selection, false).InspectedObject(); };
	auto Refresh = [&] { Root.TickWidgets(); Root.Update(); };
	Refresh();
	EXPECT_EQ(Inspect(), Actor);
	ASSERT_TRUE(Key(EKey::Tab));
	ASSERT_EQ(Root.GetFocus()->GetName(), FName("LockDetails"));
	ASSERT_TRUE(Key(EKey::Tab));
	EXPECT_TRUE(std::dynamic_pointer_cast<MEditableText>(Root.GetFocus()));
	auto* Logic = Actor->AddInstanceComponent(DActorComponent::StaticClass(), "Logic");
	auto* Camera = Actor->AddInstanceComponent(DCameraComponent::StaticClass(), "Camera");
	ASSERT_TRUE(Logic && Camera);
	Refresh();
	auto FocusTree = [&] {
		return FocusComponentTree(Root) != nullptr;
	};
	ASSERT_TRUE(FocusTree());
	ASSERT_TRUE(Key(EKey::Down));
	EXPECT_EQ(Inspect(), Actor);
	Allow = true;
	ASSERT_TRUE(Key(EKey::Down));
	EXPECT_EQ(Inspect(), Logic);
	Refresh();
	ASSERT_TRUE(std::dynamic_pointer_cast<MTreeView>(Root.GetFocus()));
	// A stale tree must not select the component now occupying the same slot.
	ASSERT_TRUE(Actor->DestroyInstanceComponent(Camera));
	auto* Replacement = Actor->AddInstanceComponent(DCameraComponent::StaticClass(), "Replacement");
	ASSERT_TRUE(Replacement);
	ASSERT_TRUE(Key(EKey::Down));
	EXPECT_EQ(Inspect(), Logic);
	Refresh();
	ASSERT_TRUE(FocusTree() && Key(EKey::Down));
	EXPECT_EQ(Inspect(), Replacement);
	Replacement->SetCreationMethod(EComponentCreationMethod::Generated);
	Refresh();
	ASSERT_TRUE(FocusTree());
	auto Tree = Root.GetFocus();
	ASSERT_TRUE(Key(EKey::Tab));
	ASSERT_TRUE(std::dynamic_pointer_cast<MEditableText>(Root.GetFocus()));
	ASSERT_TRUE(Root.SetFocus(Tree));
	for (int Y = 0; Y < 480; ++Y) EXPECT_FALSE(PickNumber(Root, {30, float(Y)}));
	ASSERT_TRUE(Key(EKey::Home));
	EXPECT_EQ(Inspect(), Actor);
	Replacement->SetCreationMethod(EComponentCreationMethod::Instance);
	Selection.SetSelectedActors({Actor, Other}, Actor);
	Refresh();
	ASSERT_TRUE(Key(EKey::Tab) && Key(EKey::Tab));
	EXPECT_TRUE(std::dynamic_pointer_cast<MEditableText>(Root.GetFocus()));
	Selection.SelectActor(Actor);
	Refresh();
	ASSERT_TRUE(FocusTree());
	Selection.SelectActor(Other);
	ASSERT_TRUE(Key(EKey::Down));
	EXPECT_EQ(Inspect(), Other);
	ASSERT_TRUE(Level->RemoveActor(Other));
	EXPECT_FALSE(Inspect());
	Refresh();
	EXPECT_FALSE(Key(EKey::Tab));
	EXPECT_EQ(History->GetQueueLength(), 0u);
}

TEST(FDetailsPanelTargetingTests, IdleScalarSkipsReadsUntilDirectChangeNotificationOrReplay)
{
	using namespace Durin;
	using namespace Durin::PropertyEditor;
	struct FObservedNumber final : FNumericPropertyEdit
	{
		explicit FObservedNumber(std::shared_ptr<IPropertyHandle> Axis)
		{
			Handle = std::move(Axis);
			MemberProperty = Handle->GetMemberProperty();
			Leaf = Handle->GetProperty();
		}
		mutable int Reads = 0;
		auto Read() const -> std::optional<FNumericValue> override
		{
			++Reads;
			return FNumericPropertyEdit::Read();
		}
	};
	TStrongObjectPtr<DCameraComponent> Camera(NewObject<DCameraComponent>());
	auto Axis = MakePropertyHandle(*Camera.Get(), "RelativeLocation")->GetChildHandle("x");
	ASSERT_TRUE(Axis);
	auto Binding = std::make_shared<FObservedNumber>(Axis);
	FRetainedPropertyRefresh Rows;
	double Display = 0;
	int Published = 0;
	Rows.Add(*Camera.Get(), Binding, Binding->Read(), [&](FNumericValue Value) {
		Display = Value.AsDouble();
		++Published;
	});
	ASSERT_TRUE(Rows.RefreshVisibleOwners());
	const auto Warm = Binding->Reads;
	for (int I = 0; I < 10; ++I) ASSERT_TRUE(Rows.RefreshVisibleOwners());
	EXPECT_EQ(Binding->Reads, Warm);
	Camera->SetRelativeLocation({17, 0, 0});
	ASSERT_TRUE(Rows.RefreshVisibleOwners());
	EXPECT_EQ(Display, 17);
	EXPECT_EQ(Published, 1);
	const auto* Member = Axis->GetMemberProperty();
	const FPropertyPathSegment Path[] = {{Member}};
	Rows.Invalidate(*Camera.Get(), {Member, Member, Path});
	ASSERT_TRUE(Rows.RefreshVisibleOwners());
	EXPECT_EQ(Published, 2);
	Rows.InvalidateAll();
	ASSERT_TRUE(Rows.RefreshVisibleOwners());
	EXPECT_EQ(Published, 3);
	EXPECT_EQ(Binding->Reads, Warm + 3);
}

TEST(FDetailsPanelTargetingTests, RetainedRefreshScopesPendingChangesAndFallsBackForStructure)
{
	using namespace Durin;
	using namespace Durin::PropertyEditor;
	TStrongObjectPtr<DCameraComponent> Camera(NewObject<DCameraComponent>());
	TStrongObjectPtr<DCameraComponent> Other(NewObject<DCameraComponent>());
	FRetainedPropertyRefresh Rows;
	std::weak_ptr<FNumericPropertyEdit> LastBinding;
	double X = 0, Y = 0, Z = 0, OtherX = 0;
	int Published = 0;
	auto Add = [&](DCameraComponent& Owner, FName Field, double& Output) {
		auto Binding = FNumericPropertyEdit::BindScalar(MakePropertyHandle(Owner, "RelativeLocation")->GetChildHandle(Field));
		ASSERT_TRUE(Binding);
		LastBinding = Binding;
		Rows.Add(Owner, Binding, Output, [&](FNumericValue Value) { Output = Value.AsDouble(); ++Published; });
	};
	Add(*Camera.Get(), "x", X);
	Add(*Camera.Get(), "y", Y);
	Add(*Camera.Get(), "z", Z);
	Add(*Other.Get(), "x", OtherX);
	// Silent changes make any unintended sibling or cross-object refresh observable.
	Camera->SetRelativeLocation({1, 2, 3});
	Other->SetRelativeLocation({4, 0, 0});
	auto Location = MakePropertyHandle(*Camera.Get(), "RelativeLocation");
	auto Member = Location->GetProperty();
	auto Mark = [&](FName Field, EPropertyChangeType::Type Type = EPropertyChangeType::Interactive) {
		auto* Leaf = Location->GetChildHandle(Field)->GetProperty();
		const FPropertyPathSegment Path[] = {{Member}, {Leaf}};
		Rows.Invalidate(*Camera.Get(), {Member, Leaf, Path, Type});
	};
	Mark("x");
	Mark("x");
	Mark("z");
	ASSERT_TRUE(Rows.Refresh());
	EXPECT_EQ(Published, 2);
	EXPECT_EQ(X, 1);
	EXPECT_EQ(Y, 0);
	EXPECT_EQ(Z, 3);
	EXPECT_EQ(OtherX, 0);
	Camera->SetRelativeLocation({5, 6, 7});
	ASSERT_TRUE(Rows.Refresh());
	EXPECT_EQ(X, 1);
	const FPropertyPathSegment Path[] = {{Member}};
	Rows.Invalidate(*Camera.Get(), {Member, Member, Path});
	ASSERT_TRUE(Rows.Refresh());
	EXPECT_EQ(X, 5);
	EXPECT_EQ(Y, 6);
	EXPECT_EQ(Z, 7);
	EXPECT_EQ(OtherX, 0);
	Mark("x");
	Mark("x", EPropertyChangeType::ArrayRemove);
	ASSERT_TRUE(Rows.Refresh());
	EXPECT_EQ(OtherX, 4);
	Other->SetRelativeLocation({8, 0, 0});
	Rows.Invalidate(*Camera.Get(), {});
	Mark("x");
	ASSERT_TRUE(Rows.Refresh());
	EXPECT_EQ(OtherX, 8);
	const int Before = Published;
	ASSERT_TRUE(Rows.Refresh(Camera.Get()));
	EXPECT_EQ(Published, Before);
	Camera->SetRelativeLocation({5, 9, 7});
	Mark("x");
	ASSERT_TRUE(Rows.Refresh(Camera.Get()));
	EXPECT_EQ(Published, Before + 2);
	EXPECT_EQ(Y, 9);
	Mark("x");
	EXPECT_FALSE(LastBinding.expired());
	Rows.Clear();
	EXPECT_TRUE(LastBinding.expired());
	ASSERT_TRUE(Rows.Refresh());
	EXPECT_EQ(Published, Before + 2);
}

TEST(FDetailsPanelTargetingTests, RetainedScalarRefreshSamplesOnlyTheLiveOwner)
{
	using namespace Durin;
	using namespace Durin::PropertyEditor;
	TStrongObjectPtr<DCameraComponent> Camera(NewObject<DCameraComponent>());
	TStrongObjectPtr<DVolumetricCloudComponent> Cloud(NewObject<DVolumetricCloudComponent>());
	auto Weight = FNumericPropertyEdit::BindScalar(MakePropertyHandle(*Camera.Get(), "PostProcessBlendWeight"));
	auto Priority = FNumericPropertyEdit::BindScalar(MakePropertyHandle(*Cloud.Get(), "Priority"));
	ASSERT_TRUE(Weight && Priority);
	FRetainedPropertyRefresh Rows;
	std::vector<double> Values;
	auto Publish = [&](FNumericValue Value) { Values.push_back(Value.AsDouble()); };
	Rows.Add(*Camera.Get(), Weight, 1, Publish);
	Rows.Add(*Cloud.Get(), Priority, 0, Publish);
	Camera->PostProcessBlendWeight = 0.25f;
	Cloud->SetPriority(3);
	ASSERT_TRUE(Rows.Refresh(Camera.Get()));
	EXPECT_EQ(Values, std::vector<double>{0.25});
	const auto* Field = Priority->GetMemberProperty();
	const FPropertyPathSegment Path[] = {{Field}};
	Rows.Invalidate(*Cloud.Get(), {Field, Field, Path});
	ASSERT_TRUE(Rows.Refresh(Cloud.Get()));
	EXPECT_EQ(Values, (std::vector<double>{0.25, 3}));
	ASSERT_TRUE(Rows.Refresh(Cloud.Get()));
	EXPECT_EQ(Values.size(), 2u);

	// Report steady single-row reads separately from the four-row interaction fixture.
	if (const auto* PathName = std::getenv("DURIN_MONA_ROWS"))
	{
		std::ofstream Out(std::string(PathName) + ".scalars.csv", std::ios::out | std::ios::noreplace);
		ASSERT_TRUE(Out);
		Out << "frame,float_us,int32_us\n";
		using Clock = std::chrono::steady_clock;
		using Microseconds = std::chrono::duration<double, std::micro>;
		auto Sample = [&](DObject* Owner) {
			const auto Start = Clock::now();
			const bool Valid = Rows.Refresh(Owner);
			const auto Time = Microseconds(Clock::now() - Start).count();
			EXPECT_TRUE(Valid);
			return Time;
		};
		for (int Frame = 0; Frame < 780; ++Frame)
		{
			const auto Float = Sample(Camera.Get());
			const auto Int = Sample(Cloud.Get());
			Out << Frame << ',' << Float << ',' << Int << '\n';
		}
		Out.close();
		ASSERT_TRUE(Out);
		EXPECT_EQ(Values.size(), 2u);
	}
}

TEST(FDetailsPanelTargetingTests, ReflectedLayoutRefreshIsPassiveAndRecoversUnavailableValues)
{
	using namespace Durin;
	using namespace Durin::PropertyEditor;
	TStrongObjectPtr<DCameraComponent> Camera(NewObject<DCameraComponent>());
	TStrongObjectPtr<DVolumetricCloudComponent> Cloud(NewObject<DVolumetricCloudComponent>());
	const auto* Path = std::getenv("DURIN_MONA_ROWS");
	std::ofstream Out;
	if (Path)
	{
		Out.open(std::string(Path) + ".layout.csv", std::ios::out | std::ios::noreplace);
		ASSERT_TRUE(Out);
		Out << "owner,frame,rows,build_us,refresh_us\n";
	}
	auto Measure = [&](DSceneComponent& Owner, const char* Name) {
		using Clock = std::chrono::steady_clock;
		using Us = std::chrono::duration<double, std::micro>;
		const auto Fields = BuildComponentPropertyRows(Owner);
		FRetainedPropertyRefresh Rows;
		int Published = 0;
		for (const auto& Row : Fields)
			std::visit([&](const auto& Binding) {
				Rows.Add(Owner, Binding, Binding->Read(), [&](auto) { ++Published; });
			}, Row.Binding);
		for (int Frame = 0; Frame < (Path ? 780 : 3); ++Frame)
		{
			const auto Start = Clock::now();
			const bool Valid = Rows.Refresh(&Owner);
			const auto End = Clock::now();
			ASSERT_TRUE(Valid);
			if (!Path) continue;
			const auto BeginBuild = Clock::now();
			const auto Fresh = BuildComponentPropertyRows(Owner);
			const auto EndBuild = Clock::now();
			ASSERT_EQ(Fresh.size(), Fields.size());
			Out << Name << ',' << Frame << ',' << Fields.size() << ',' << Us(EndBuild - BeginBuild).count()
				<< ',' << Us(End - Start).count() << '\n';
		}
		EXPECT_EQ(Published, 0);
	};
	Measure(*Camera.Get(), "camera");
	Measure(*Cloud.Get(), "cloud");
	TStrongObjectPtr<DSkyLightComponent> Sky(NewObject<DSkyLightComponent>());
	Measure(*Sky.Get(), "sky");
	if (Path)
	{
		Out.close();
		ASSERT_TRUE(Out);
	}
	Camera->PostProcessBlendWeight = std::numeric_limits<float>::quiet_NaN();
	auto Weight = FNumericPropertyEdit::BindScalar(MakePropertyHandle(*Camera.Get(), "PostProcessBlendWeight"));
	ASSERT_TRUE(Weight);
	ASSERT_FALSE(Weight->Read());
	FRetainedPropertyRefresh Rows;
	Rows.Add(*Camera.Get(), Weight, {}, [](FNumericValue) { ADD_FAILURE(); });
	EXPECT_TRUE(Rows.Refresh(Camera.Get()));
	Camera->PostProcessBlendWeight = 1;
	EXPECT_FALSE(Rows.Refresh(Camera.Get()));
}

TEST(FDetailsPanelTargetingTests, PassiveRotationTracksSilentSetterAcrossAllChannels)
{
	using namespace Durin;
	using namespace Durin::PropertyEditor;
	TStrongObjectPtr<DCameraComponent> Camera(NewObject<DCameraComponent>());
	const auto Rotation = MakePropertyHandle(*Camera.Get(), "RelativeRotation");
	FRetainedPropertyRefresh Rows;
	std::array<double, 3> Angles{};
	int Published = 0;
	const std::array Channels{"Roll", "Pitch", "Yaw"};
	for (size_t I = 0; I < Channels.size(); ++I)
	{
		const auto Binding = FNumericPropertyEdit::BindScalar(Rotation->GetChildHandle(Channels[I]));
		ASSERT_TRUE(Binding);
		Rows.Add(*Camera.Get(), Binding, Binding->Read(), [&, I](FNumericValue Value) {
			Angles[I] = Value.AsDouble();
			++Published;
		});
	}
	ASSERT_TRUE(Rows.RefreshVisibleOwners());
	EXPECT_EQ(Published, 0);
	const auto Unit = Math::MakeQuaternionFromEulerDegrees({13., 17., -32.});
	Camera->SetRelativeRotation(Unit);
	ASSERT_TRUE(Rows.RefreshVisibleOwners());
	EXPECT_EQ(Published, 3);
	EXPECT_NEAR(Angles[0], 13., 1.e-8);
	EXPECT_NEAR(Angles[1], 17., 1.e-8);
	EXPECT_NEAR(Angles[2], -32., 1.e-8);
	Camera->SetRelativeRotation(-Unit);
	ASSERT_TRUE(Rows.RefreshVisibleOwners());
	EXPECT_EQ(Published, 3);
}

TEST(FDetailsPanelTargetingTests, ReferenceDisplaysShortNameAndCopiesCurrentPathAfterOuterChanges)
{
	using namespace Durin;
	using namespace Durin::PropertyEditor;
	TStrongObjectPtr<DSkyLightComponent> Sky(NewObject<DSkyLightComponent>());
	TStrongObjectPtr<DTextureCube> Outer(NewObject<DTextureCube>(GetTransientPackage(), "BeforeOuter"));
	TStrongObjectPtr<DTextureCube> Texture(NewObject<DTextureCube>(Outer.Get(), "BeforeTexture"));
	Tests::FTestEditorTransactorOwner History;
	const auto Handle = MakePropertyHandle(*Sky.Get(), "TextureCube");
	ASSERT_EQ(Handle->SetValue(FObjectKey(Texture.Get())), FPropertyAccess::Success);
	auto Binding = std::make_shared<FObjectPropertyEdit>(Handle, *Handle->GetProperty());
	FRetainedPropertyRefresh Rows;
	int Published = 0;
	auto Initial = Binding->Read();
	ASSERT_TRUE(Initial);
	EXPECT_EQ(Initial->Label, "BeforeTexture");
	std::string Copied;
	auto Control = MObjectReference::Create("Texture", DTextureCube::StaticClass(), *Initial,
		[](FReferenceValue) { return false; }, {}, [](std::string Message) { ADD_FAILURE() << Message; }, {}, {},
		{.Copy = [&](const std::string& Text) { Copied = Text; return true; }});
	FMonaWidgetRoot Root;
	ASSERT_TRUE(Root.SetSurface({500, 300}, 1));
	ASSERT_TRUE(Root.SetContent(Control));
	Root.Update();
	ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Tab}));
	Rows.Add(*Sky.Get(), Binding, Initial, [&](const FReferenceDisplay& Value) {
		Control->Display(Value);
		EXPECT_EQ(Value.Label, Texture->GetName());
		++Published;
	});
	auto CheckCopy = [&] {
		ASSERT_TRUE(Rows.RefreshVisibleOwners());
		Copied.clear();
		ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::C, 0, EKeyModFlags::Control}));
		EXPECT_EQ(Copied, Texture->GetObjectPath());
	};
	CheckCopy();
	EXPECT_EQ(Published, 0);
	ASSERT_TRUE(Texture->Rename("AfterTexture"));
	CheckCopy();
	ASSERT_TRUE(Texture->Rename("aftertexture"));
	CheckCopy();
	EXPECT_EQ(Published, 2);
	ASSERT_TRUE(Outer->Rename("AfterOuter"));
	CheckCopy();
	ASSERT_TRUE(Texture->Rename(Texture->GetFName(), GetTransientPackage()));
	CheckCopy();
	EXPECT_EQ(Published, 2);
}

TEST(FDetailsPanelTargetingTests, ObjectReferenceUsesTypedHandleAndClearRespectsHistory)
{
	using namespace Durin;
	using namespace Durin::PropertyEditor;
	Tests::FTestEditorTransactorOwner History;
	auto* World = NewObject<DWorld>(GetTransientPackage(), "ReferenceDetailsWorld");
	ASSERT_TRUE(World->InitWorld());
	auto* Actor = World->GetPersistentLevel()->SpawnActor<AActor>("Owner");
	ASSERT_TRUE(Actor);
	auto* Sky = Cast<DSkyLightComponent>(Actor->AddInstanceComponent(DSkyLightComponent::StaticClass(), "Sky"));
	ASSERT_TRUE(Sky);
	TStrongObjectPtr<DTextureCube> First(NewObject<DTextureCube>());
	TStrongObjectPtr<DTextureCube> Second(NewObject<DTextureCube>());
	auto Fields = BuildComponentPropertyRows(*Sky);
	const auto It = std::ranges::find(Fields, Sky->GetClass()->FindPropertyByName("TextureCube"), &FRetainedPropertyRow::GetMemberProperty);
	ASSERT_NE(It, Fields.end());
	auto Binding = std::get<std::shared_ptr<FObjectPropertyEdit>>(It->Binding);
	ASSERT_TRUE(std::get<FObjectKey>(Binding->Read()->Value).IsNull());
	std::string Error;
	EXPECT_FALSE(Binding->Submit(FObjectKey(Actor), Error));
	EXPECT_FALSE(Error.empty());
	auto* Retired = NewObject<DTextureCube>();
	const FObjectKey Stale(Retired);
	MarkObjectHierarchyAsGarbage(Retired);
	ASSERT_FALSE(Stale.ResolveObjectPtr());
	EXPECT_FALSE(Binding->Submit(Stale, Error));
	EXPECT_FALSE(History->CanUndo());
	ASSERT_TRUE(Binding->Submit(FObjectKey(First.Get()), Error)) << Error;
	ASSERT_TRUE(Binding->Submit(FObjectKey(Second.Get()), Error)) << Error;
	EXPECT_EQ(Sky->GetTextureCube(), Second.Get());
	ASSERT_TRUE(History->Undo());
	EXPECT_EQ(std::get<FObjectKey>(Binding->Read()->Value), FObjectKey(First.Get()));
	ASSERT_TRUE(History->Redo());
	EXPECT_EQ(History->GetQueueLength(), 2u);

	LevelEditor::FLevelEditorContext Context;
	Context.SynchronizeWorld(World);
	Context.GetMutableSelectionSet().SelectActor(Actor);
	Context.GetMutableSelectionSet().SelectComponent(Sky);
	Tests::FLevelEditorModeTestHost Host(Context);
	auto Commands = MakeDetailsHistoryCommands(*History.Get());
	auto Details = std::make_shared<LevelEditor::FMonaDetails>(Host, Context, BuildVisibleDetailRows, [] { return true; }, Commands);
	FMonaWidgetRoot Root;
	ASSERT_TRUE(Root.SetSurface({420, 560}, 1));
	ASSERT_TRUE(Root.SetContent(Details->Content(*History.Get())));
	Root.TickWidgets();
	auto Refresh = [&] { Root.TickWidgets(); Root.Update(); };
	auto Key = [&](EKey Code) { return Root.Dispatch({EMonaInput::KeyDown, {}, Code}); };
	Refresh();
	Details->RequestFocus();
	Root.TickWidgets();
	for (char Ch : std::string_view("TextureCube"))
		ASSERT_TRUE(Root.Dispatch({.Type = EMonaInput::Character, .Codepoint = uint32(Ch)}));
	Refresh();
	ASSERT_TRUE(Key(EKey::Tab));
	ASSERT_TRUE(Key(EKey::Enter));
	Refresh();
	EXPECT_EQ(History->GetQueueLength(), 2u);
	ASSERT_TRUE(Key(EKey::Enter));
	Refresh();
	ASSERT_TRUE(Key(EKey::Tab));
	auto Clear = Root.GetFocus();
	ASSERT_TRUE(Key(EKey::Enter));
	Refresh();
	EXPECT_FALSE(Sky->GetTextureCube());
	EXPECT_FALSE(Clear->IsEnabled());
	ASSERT_EQ(History->GetQueueLength(), 3u);
	ASSERT_TRUE(History->Undo());
	Refresh();
	EXPECT_TRUE(Clear->IsEnabled());
	EXPECT_EQ(Sky->GetTextureCube(), Second.Get());
	ASSERT_TRUE(Root.SetFocus(Clear));
	ASSERT_TRUE(Key(EKey::Tab));
	ASSERT_EQ(Root.GetFocus()->GetName(), FName("ReferenceActions"));
	ASSERT_TRUE(Key(EKey::Enter) && Key(EKey::Up) && Key(EKey::Enter));
	Refresh();
	auto* Other = World->GetPersistentLevel()->SpawnActor<AActor>("Other");
	ASSERT_TRUE(Other);
	Context.GetMutableSelectionSet().SelectActor(Other);
	Refresh();
	ASSERT_TRUE(Root.SetFocus(nullptr));
	ASSERT_TRUE(Key(EKey::Tab));
	ASSERT_EQ(Root.GetFocus()->GetName(), FName("UnlockDetails"));
	auto Unlock = Root.GetFocus();
	ASSERT_TRUE(Key(EKey::Enter));
	Refresh();
	EXPECT_FALSE(Root.SetFocus(Unlock));
	EXPECT_EQ(Context.GetPrimarySelectedActor(), Other);
	EXPECT_EQ(Sky->GetTextureCube(), Second.Get());
	EXPECT_EQ(History->GetQueueLength(), 3u);
	ASSERT_TRUE(It->GetHandle()->CanResetToDefault());
	ASSERT_TRUE(It->GetHandle()->ResetToDefault().value_or(false));
	EXPECT_FALSE(Sky->GetTextureCube());
	ASSERT_TRUE(History->Undo());
	EXPECT_EQ(Sky->GetTextureCube(), Second.Get());
}

TEST(FDetailsPanelTargetingTests, ConditionsGateWritesAndResetAtSubmission)
{
	using namespace Durin;
	using namespace Durin::PropertyEditor;
	Tests::FTestEditorTransactorOwner History;
	TStrongObjectPtr<DDirectionalLightComponent> Light(NewObject<DDirectionalLightComponent>());
	auto Index = MakePropertyHandle(*Light.Get(), "AtmosphereSunLightIndex");
	auto Strength = MakePropertyHandle(*Light.Get(), "CloudShadowStrength");
	EXPECT_EQ(Strength->GetEditState(), EPropertyEditState::Hidden);
	auto Binding = FNumericPropertyEdit::BindScalar(Strength);
	ASSERT_TRUE(Binding);
	FRetainedPropertyRefresh Rows;
	Rows.Add(*Light.Get(), Binding, {}, [](FNumericValue) { ADD_FAILURE() << "Hidden field published a value"; });
	EXPECT_TRUE(Rows.RefreshVisibleOwners());
	EXPECT_EQ(Strength->SetValue(0.5f), FPropertyAccess::Fail);
	Light->SetCastCloudShadows(true);
	EXPECT_FALSE(Rows.RefreshVisibleOwners());
	ASSERT_EQ(Strength->GetEditState(), EPropertyEditState::Editable);
	EXPECT_FALSE(Strength->CanResetToDefault());
	ASSERT_EQ(Strength->SetValue(0.5f), FPropertyAccess::Success);
	ASSERT_TRUE(Strength->CanResetToDefault());
	Rows.Clear();
	Rows.Add(*Light.Get(), Binding, Binding->Read(), [](FNumericValue) {});
	Light->SetCastCloudShadows(false);
	EXPECT_FALSE(Rows.RefreshVisibleOwners());
	EXPECT_FALSE(Strength->CanResetToDefault());
	EXPECT_FALSE(Strength->ResetToDefault().has_value());
	Light->SetAtmosphereSunLight(false, 0);
	EXPECT_EQ(Index->GetEditState(), EPropertyEditState::ConditionDisabled);
	EXPECT_FALSE(Index->IsEditable());
	EXPECT_EQ(Index->SetValue(1), FPropertyAccess::Fail);
	Light->SetCastCloudShadows(true);
	ASSERT_TRUE(Strength->ResetToDefault().value_or(false));
	EXPECT_FALSE(Strength->ResetToDefault().value_or(true));
	EXPECT_EQ(History->GetQueueLength(), 2u);
	ASSERT_TRUE(History->Undo());
	float Value = 0;
	ASSERT_EQ(Strength->GetValue(Value), FPropertyAccess::Success);
	EXPECT_EQ(Value, 0.5f);
	ASSERT_TRUE(History->Redo());
	ASSERT_EQ(Strength->GetValue(Value), FPropertyAccess::Success);
	EXPECT_EQ(Value, 1.f);
	auto Toggle = MakePropertyHandle(*Light.Get(), "bCastCloudShadows");
	ASSERT_TRUE(Toggle->ResetToDefault().value_or(false));
	EXPECT_EQ(Strength->GetEditState(), EPropertyEditState::Hidden);
	ASSERT_TRUE(History->Undo());
	EXPECT_EQ(Strength->GetEditState(), EPropertyEditState::Editable);
}

TEST(FDetailsPanelTargetingTests, OneVectorResetAndAxisContextActionRespectWriteGuards)
{
	using namespace Durin;
	using namespace Durin::PropertyEditor;
	Tests::FTestEditorTransactorOwner History;
	auto* World = NewObject<DWorld>(GetTransientPackage(), "ResetAxisWorld");
	ASSERT_TRUE(World->InitWorld());
	auto* Actor = World->GetPersistentLevel()->SpawnActor<ACameraActor>("Camera");
	ASSERT_TRUE(Actor);
	auto* Camera = Actor->GetCameraComponent();
	ASSERT_TRUE(Camera);
	const auto Initial = Camera->GetRelativeLocation();
	Camera->SetRelativeLocation({42, 17, 3});
	LevelEditor::FLevelEditorContext Context;
	Context.SynchronizeWorld(World);
	Tests::FLevelEditorModeTestHost Host(Context);
	Context.GetMutableSelectionSet().SelectActor(Actor);
	Context.GetMutableSelectionSet().SelectComponent(Camera);
	auto Commands = MakeDetailsHistoryCommands(*History.Get());
	bool Allow = false;
	auto Details = std::make_shared<LevelEditor::FMonaDetails>(Host, Context, BuildVisibleDetailRows, [&] { return Allow; }, Commands);
	FMonaWidgetRoot Root;
	ASSERT_TRUE(Root.SetSurface({420, 560}, 1));
	ASSERT_TRUE(Root.SetContent(Details->Content(*History.Get())));
	Root.TickWidgets();
	Root.Update();
	auto Key = [&](EKey Code) { return Root.Dispatch({EMonaInput::KeyDown, {}, Code}); };
	Details->RequestFocus();
	Root.TickWidgets();
	ASSERT_TRUE(TabToField(Root));
	auto X = std::dynamic_pointer_cast<MNumericDrag>(Root.GetFocus());
	ASSERT_TRUE(X);
	ASSERT_DOUBLE_EQ(X->GetNumber(), 42);
	Root.Update();
	const auto FieldWidth = X->GetArrangedGeometry().GetLocalSize().x;
	for (double Value : {17., 3.})
	{
		ASSERT_TRUE(Key(EKey::Tab));
		auto Axis = std::dynamic_pointer_cast<MNumericDrag>(Root.GetFocus());
		ASSERT_TRUE(Axis);
		EXPECT_DOUBLE_EQ(Axis->GetNumber(), Value);
	}
	ASSERT_TRUE(Key(EKey::Tab));
	ASSERT_EQ(Root.GetFocus()->GetName(), FName("ResetToDefault"));
	ASSERT_TRUE(Key(EKey::Enter));
	EXPECT_EQ(History->GetQueueLength(), 0u);
	Allow = true;
	ASSERT_TRUE(Key(EKey::Enter));
	Root.TickWidgets();
	Root.Update();
	EXPECT_EQ(X->GetArrangedGeometry().GetLocalSize().x, FieldWidth);
	EXPECT_EQ(Camera->GetRelativeLocation(), Initial);
	ASSERT_EQ(History->GetQueueLength(), 1u);
	ASSERT_TRUE(History->Undo());
	Root.TickWidgets();
	EXPECT_EQ(Camera->GetRelativeLocation(), FVector3(42, 17, 3));
	ASSERT_TRUE(History->Redo());
	Root.TickWidgets();
	EXPECT_EQ(Camera->GetRelativeLocation(), Initial);
	ASSERT_TRUE(History->Undo());
	Root.TickWidgets();
	Root.Update();
	const auto Bounds = X->GetArrangedGeometry().Bounds;
	ASSERT_TRUE(Root.Dispatch({EMonaInput::ContextMenu, (Bounds.Min + Bounds.Max) * 0.5f}));
	Root.Update();
	const auto Action = std::dynamic_pointer_cast<MButton>(Root.GetFocus());
	ASSERT_TRUE(Action);
	EXPECT_EQ(Action->GetCaption(), "Reset X to Default");
	ASSERT_TRUE(Key(EKey::Enter));
	Root.TickWidgets();
	Root.Update();
	EXPECT_EQ(Root.GetFocus(), X);
	EXPECT_EQ(Camera->GetRelativeLocation(), FVector3(Initial.x, 17, 3));
	ASSERT_TRUE(History->Undo());
	EXPECT_EQ(Camera->GetRelativeLocation(), FVector3(42, 17, 3));
	ASSERT_TRUE(Root.SetContent(nullptr));
	Details->Close();
}

TEST(FDetailsPanelTargetingTests, CombinedTransformResetUsesEachDefaultAndOneUndoPerGroup)
{
	using namespace Durin;
	using namespace Durin::PropertyEditor;
	Tests::FTestEditorTransactorOwner History;
	TStrongObjectPtr<DSceneComponent> A(NewObject<DSceneComponent>());
	TStrongObjectPtr<DSceneComponent> B(NewObject<DSceneComponent>());
	A->SetFlags(EObjectFlags::Transactional);
	B->SetFlags(EObjectFlags::Transactional);
	const auto ScaleA = A->GetRelativeScale3D();
	const auto ScaleB = B->GetRelativeScale3D();
	const auto RotationA = A->GetRelativeRotation();
	const auto RotationB = B->GetRelativeRotation();
	A->SetRelativeScale3D({-2, 3, 4});
	B->SetRelativeScale3D({7, 5, 1});
	A->SetRelativeRotation(Math::MakeQuaternionFromEulerDegrees({13., -11., 23.}));
	const auto Rotated = A->GetRelativeRotation();
	DObject* Objects[]{A.Get(), B.Get()};
	auto Scale = MakePropertyHandle(Objects, "RelativeScale3D");
	auto Rotation = MakePropertyHandle(Objects, "RelativeRotation");
	ASSERT_TRUE(Scale && Rotation);
	ASSERT_TRUE(Scale->CanResetToDefault());
	ASSERT_TRUE(Scale->ResetToDefault().value_or(false));
	EXPECT_EQ(A->GetRelativeScale3D(), ScaleA);
	EXPECT_EQ(B->GetRelativeScale3D(), ScaleB);
	EXPECT_EQ(A->GetRelativeRotation(), Rotated);
	EXPECT_FALSE(Scale->CanResetToDefault());
	EXPECT_FALSE(Scale->ResetToDefault().value_or(true));
	ASSERT_TRUE(Rotation->ResetToDefault().value_or(false));
	EXPECT_EQ(A->GetRelativeRotation(), RotationA);
	EXPECT_EQ(B->GetRelativeRotation(), RotationB);
	ASSERT_EQ(History->GetQueueLength(), 2u);
	ASSERT_TRUE(History->Undo());
	EXPECT_EQ(A->GetRelativeRotation(), Rotated);
	EXPECT_EQ(A->GetRelativeScale3D(), ScaleA);
	ASSERT_TRUE(History->Undo());
	EXPECT_EQ(A->GetRelativeScale3D(), FVector3(-2, 3, 4));
	EXPECT_EQ(B->GetRelativeScale3D(), FVector3(7, 5, 1));
}

TEST(FDetailsPanelTargetingTests, SkyRefreshConditionRechecksTheLiveOwnerBeforePublishing)
{
	using namespace Durin;
	using namespace Durin::PropertyEditor;
	Tests::FTestEditorTransactorOwner History;
	TStrongObjectPtr<DSkyLightComponent> Sky(NewObject<DSkyLightComponent>());
	TStrongObjectPtr<DSkyLightComponent> Other(NewObject<DSkyLightComponent>());
	auto Interval = MakePropertyHandle(*Sky.Get(), "RefreshInterval");
	auto OtherInterval = MakePropertyHandle(*Other.Get(), "RefreshInterval");
	EXPECT_EQ(Interval->GetEditState(), EPropertyEditState::ConditionDisabled);
	Sky->SetSource(ESkyLightSourceMode::CapturedSky, nullptr);
	ASSERT_TRUE(Interval->IsEditable());
	EXPECT_FALSE(OtherInterval->IsEditable());
	ASSERT_EQ(Interval->SetValue(2.f), FPropertyAccess::Success);
	ASSERT_TRUE(Interval->CanResetToDefault());
	auto Automatic = MakePropertyHandle(*Sky.Get(), "bAutomaticRefresh");
	ASSERT_EQ(Automatic->SetValue(false), FPropertyAccess::Success);
	EXPECT_EQ(Interval->GetEditState(), EPropertyEditState::ConditionDisabled);
	EXPECT_EQ(Interval->SetValue(3.f), FPropertyAccess::Fail);
	EXPECT_FALSE(Interval->ResetToDefault().has_value());
	EXPECT_EQ(History->GetQueueLength(), 2u);
	auto Check = [&](float Expected, bool Enabled) {
		float Value = 0;
		ASSERT_EQ(Interval->GetValue(Value), FPropertyAccess::Success);
		EXPECT_EQ(Value, Expected);
		EXPECT_EQ(Interval->IsEditable(), Enabled);
	};
	Check(2.f, false);
	ASSERT_TRUE(History->Undo());
	Check(2.f, true);
	ASSERT_TRUE(History->Undo());
	Check(1.f, true);
	ASSERT_TRUE(History->Redo());
	Check(2.f, true);
	ASSERT_TRUE(History->Redo());
	Check(2.f, false);
}

TEST(FDetailsPanelTargetingTests, CommonRowsEditMixedValuesAndRejectStaleSelection)
{
	using namespace Durin;
	using namespace Durin::PropertyEditor;
	Tests::FTestEditorTransactorOwner History;
	auto* World = NewObject<DWorld>();
	ASSERT_TRUE(World->InitWorld());
	auto* A = World->SpawnActor<APostProcessVolume>();
	auto* B = World->SpawnActor<APostProcessVolume>();
	auto* C = World->SpawnActor<AActor>();
	ASSERT_TRUE(A && B && C);
	A->BlendWeight = 0.f;
	B->bEnabled = false;
	B->SetUnbound(true);
	DObject* Objects[]{A, B};
	auto Radius = MakePropertyHandle(Objects, "BlendRadius");
	ASSERT_TRUE(Radius);
	EXPECT_FALSE(Radius->IsEditable());
	EXPECT_EQ(Radius->SetValue(12.), FPropertyAccess::Fail);
	EXPECT_EQ(A->BlendRadius, 100.);
	EXPECT_EQ(History->GetQueueLength(), 0u);
	LevelEditor::FLevelEditorContext Context;
	Context.SynchronizeWorld(World);
	Tests::FLevelEditorModeTestHost Host(Context);
	auto& Selection = Context.GetMutableSelectionSet();
	Selection.SetSelectedActors({A, B}, A);
	auto Commands = MakeDetailsHistoryCommands(*History.Get());
	bool Switch = false;
	auto Details = std::make_shared<LevelEditor::FMonaDetails>(Host, Context, BuildVisibleDetailRows, [&] {
		if (Switch) Selection.SetSelectedActors({A, C}, A);
		return true;
	}, Commands);
	FMonaWidgetRoot Root;
	ASSERT_TRUE(Root.SetSurface({420, 480}, 1));
	ASSERT_TRUE(Root.SetContent(Details->Content(*History.Get())));
	Root.TickWidgets();
	auto Key = [&](EKey Code) { return Root.Dispatch({EMonaInput::KeyDown, {}, Code}); };
	auto Type = [&](std::string_view Text) {
		for (char Ch : Text) ASSERT_TRUE(Root.Dispatch({.Type = EMonaInput::Character, .Codepoint = uint32(Ch)}));
	};
	Details->RequestFocus();
	Root.TickWidgets();
	ASSERT_TRUE(std::dynamic_pointer_cast<MEditableText>(Root.GetFocus()));
	Type("Blend Weight");
	Root.TickWidgets();
	ASSERT_TRUE(TabToField(Root));
	ASSERT_TRUE(std::dynamic_pointer_cast<MNumericDrag>(Root.GetFocus()));
	ASSERT_TRUE(Key(EKey::Enter));
	Type("0");
	ASSERT_TRUE(Key(EKey::Enter));
	EXPECT_EQ(A->BlendWeight, 0.f);
	EXPECT_EQ(B->BlendWeight, 0.f);
	ASSERT_EQ(History->GetQueueLength(), 1u);
	ASSERT_TRUE(History->Undo());
	Root.TickWidgets();
	EXPECT_EQ(B->BlendWeight, 1.f);
	ASSERT_TRUE(Root.SetContent(nullptr));
	Details->Close();
	ASSERT_TRUE(Root.SetContent(Details->Content(*History.Get())));
	Details->RequestFocus();
	Root.TickWidgets();
	Type("Enabled");
	Root.TickWidgets();
	ASSERT_TRUE(TabToField(Root));
	auto MixedCheck = std::dynamic_pointer_cast<MCheckBox>(Root.GetFocus());
	ASSERT_TRUE(MixedCheck);
	EXPECT_TRUE(MixedCheck->IsUndetermined());
	ASSERT_TRUE(Key(EKey::Space));
	EXPECT_FALSE(A->bEnabled);
	EXPECT_FALSE(B->bEnabled);
	ASSERT_TRUE(History->Undo());
	EXPECT_TRUE(A->bEnabled);
	EXPECT_FALSE(B->bEnabled);
	Root.TickWidgets();
	Switch = true;
	ASSERT_TRUE(Key(EKey::Space));
	EXPECT_FALSE(B->bEnabled);
	Root.TickWidgets();
	EXPECT_TRUE(History->CanRedo());
	ASSERT_TRUE(Root.SetContent(nullptr));
	Details->Close();
}

TEST(FDetailsPanelTargetingTests, PropertyMenuRechecksClipboardAndWriteAccessAndSearchClearPreservesFocus)
{
	using namespace Durin;
	using namespace Durin::PropertyEditor;
	Tests::FTestEditorTransactorOwner History;
	TStrongObjectPtr<DDirectionalLightComponent> Light(NewObject<DDirectionalLightComponent>());
	Light->SetFlags(EObjectFlags::Transactional);
	auto Index = FNumericPropertyEdit::BindScalar(MakePropertyHandle(*Light.Get(), "AtmosphereSunLightIndex"));
	ASSERT_TRUE(Index);
	bool Allow = true, ReadOnly = false;
	std::string ClipboardText = "1";
	FDetailsViewArgs Args;
	Args.IsReadOnly = [&] { return ReadOnly; };
	Args.PrepareWrite = [&] { return Allow; };
	Args.BuildHeader = [&](const auto&) {
		FDetailsViewHeader Header;
		Header.ReferenceActions.Copy = [&](const std::string& Text) { ClipboardText = Text; return true; };
		Header.ReferenceActions.Paste = [&] { return std::optional{ClipboardText}; };
		return Header;
	};
	auto View = CreateDetailView(std::move(Args));
	View->SetObject(Light.Get());
	FMonaWidgetRoot Root;
	ASSERT_TRUE(Root.SetSurface({460, 600}, 1));
	ASSERT_TRUE(Root.SetContent(View->AsWidget()));
	FEditorStyle Theme;
	ASSERT_TRUE(Theme.Publish({}));
	Root.SetStyleSource(Theme.GetSource());
	auto Refresh = [&] { View->Tick(); Root.Update(); };
	auto Key = [&](EKey Code) { return Root.Dispatch({EMonaInput::KeyDown, {}, Code}); };
	auto Caption = [&] {
		auto Button = std::dynamic_pointer_cast<MButton>(Root.GetFocus());
		return Button ? Button->GetCaption() : std::string{};
	};
	auto FindIndex = [&]() -> std::optional<FVector2f> {
		for (float Y = 5; Y < 1800; Y += 5)
			for (auto Hit = Root.Pick({16, Y}); Hit; Hit = Hit->GetParent())
				if (auto Label = std::dynamic_pointer_cast<MLabel>(Hit); Label && Label->GetText() == "Sun Light Index")
					return FVector2f{16, Y};
		return {};
	};
	auto Open = [&] {
		auto Point = FindIndex();
		if (!Point || !Root.Dispatch({EMonaInput::ContextMenu, *Point})) return false;
		Root.Update();
		return Caption() == "Copy";
	};
	Refresh();
	View->FocusSearch();
	for (char C : std::string_view("Atmosphere Sun Light Index"))
		ASSERT_TRUE(Root.Dispatch({.Type = EMonaInput::Character, .Codepoint = uint32(C)}));
	Refresh();
	ASSERT_TRUE(Open() && Key(EKey::Tab));
	ASSERT_EQ(Caption(), "Paste");
	ClipboardText = "1invalid";
	ASSERT_TRUE(Key(EKey::Enter));
	Refresh();
	EXPECT_FALSE(History->CanUndo());
	ASSERT_TRUE(Open() && Key(EKey::Tab));
	EXPECT_EQ(Caption(), "Copy Display Name");
	ASSERT_TRUE(Key(EKey::Tab) && Key(EKey::Enter));
	EXPECT_EQ(ClipboardText, "AtmosphereSunLightIndex");
	ClipboardText = "1";
	for (bool Accept : {false, true})
	{
		Refresh();
		ASSERT_TRUE(Open() && Key(EKey::Tab));
		ASSERT_EQ(Caption(), "Paste");
		Allow = Accept;
		ASSERT_TRUE(Key(EKey::Enter));
		Refresh();
		EXPECT_EQ(Index->Read(), FNumericValue(int(Accept)));
	}
	ASSERT_EQ(History->GetQueueLength(), 1u);
	ASSERT_TRUE(History->Undo());
	Refresh();
	EXPECT_EQ(Index->Read(), FNumericValue(0));
	View->FocusSearch();
	const auto Search = std::dynamic_pointer_cast<MEditableText>(Root.GetFocus());
	ASSERT_TRUE(Search);
	ASSERT_EQ(Search->GetDraft(), "Atmosphere Sun Light Index");
	const auto Bounds = Search->GetArrangedGeometry().Bounds;
	const FVector2f Clear{Bounds.Max.x + 12, (Bounds.Min.y + Bounds.Max.y) * 0.5f};
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Down, Clear}));
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Up, Clear}));
	Refresh();
	EXPECT_EQ(Root.GetFocus(), Search);
	EXPECT_TRUE(Search->GetDraft().empty());
	ASSERT_TRUE(Root.SetSurface({460, 1800}, 1));
	Root.Update();
	ASSERT_FALSE(FindIndex());
	ASSERT_TRUE(ClickDetailsButton(Root, "Advanced"));
	Refresh();
	ASSERT_TRUE(FindIndex());
	View->FocusSearch();
	ASSERT_TRUE(Key(EKey::Tab));
	auto Category = Root.GetFocus();
	ASSERT_TRUE(Category);
	ASSERT_EQ(Category->GetName(), FName("DetailsGroup"));
	const auto Header = Category->GetArrangedGeometry().Bounds;
	const auto Point = (Header.Min + Header.Max) * 0.5f;
	for (bool Collapse : {true, false})
	{
		ASSERT_TRUE(Root.Dispatch({EMonaInput::ContextMenu, Point}));
		Root.Update();
		ASSERT_EQ(Caption(), "Expand All Categories");
		if (Collapse)
		{
			ASSERT_TRUE(Key(EKey::Down));
			ASSERT_EQ(Caption(), "Collapse All Categories");
		}
		ASSERT_TRUE(Key(EKey::Enter));
		Refresh();
		EXPECT_EQ(Root.GetFocus(), Category);
		EXPECT_EQ(FindIndex().has_value(), !Collapse);
	}
	ReadOnly = true;
	Refresh();
	View->FocusSearch();
	for (char C : std::string_view("Atmosphere"))
		ASSERT_TRUE(Root.Dispatch({.Type = EMonaInput::Character, .Codepoint = uint32(C)}));
	Refresh();
	ASSERT_TRUE(Open() && Key(EKey::Tab));
	EXPECT_EQ(Caption(), "Copy Display Name");
	ASSERT_TRUE(Key(EKey::Escape));
	EXPECT_TRUE(History->CanRedo());
	View->Close();
}

TEST(FDetailsPanelTargetingTests, SharedColumnsPreserveFullNamesAndSurviveSelectionChanges)
{
	using namespace Durin;
	Tests::FTestEditorTransactorOwner History;
	TStrongObjectPtr<DDirectionalLightComponent> A(NewObject<DDirectionalLightComponent>());
	TStrongObjectPtr<DDirectionalLightComponent> B(NewObject<DDirectionalLightComponent>());
	const auto View = CreateDetailView({});
	View->SetObject(A.Get());
	FMonaWidgetRoot Root;
	ASSERT_TRUE(Root.SetSurface({460, 1800}, 1));
	ASSERT_TRUE(Root.SetContent(View->AsWidget()));
	FEditorStyle Theme;
	ASSERT_TRUE(Theme.Publish({}));
	Root.SetStyleSource(Theme.GetSource());
	View->Tick();
	Root.Update();
	auto FindLabel = [&](std::string_view Text) -> std::shared_ptr<MLabel> {
		for (float Y = 5; Y < 1800; Y += 5)
			for (auto Hit = Root.Pick({12, Y}); Hit; Hit = Hit->GetParent())
				if (auto Label = std::dynamic_pointer_cast<MLabel>(Hit); Label && Label->GetText() == Text) return Label;
		return {};
	};
	ASSERT_FALSE(FindLabel("Sun Light Index"));
	ASSERT_TRUE(ClickDetailsButton(Root, "Advanced"));
	View->Tick();
	Root.Update();
	const auto Sun = FindLabel("Sun Light");
	const auto Index = FindLabel("Sun Light Index");
	ASSERT_TRUE(Sun && Index);
	ASSERT_TRUE(Index->GetToolTip());
	EXPECT_TRUE(Index->GetToolTip()->Text.starts_with("Atmosphere Sun Light Index"));
	const auto Bounds = Sun->GetArrangedGeometry().Bounds;
	const FVector2f Start{Bounds.Max.x + 5, (Bounds.Min.y + Bounds.Max.y) / 2};
	const FVector2f End{Start.x + 36, Start.y};
	auto Drag = [&] {
		EXPECT_TRUE(Root.Dispatch({EMonaInput::Down, Start}));
		EXPECT_TRUE(Root.Dispatch({EMonaInput::Move, End}));
		Root.Update();
		EXPECT_NEAR(Sun->GetArrangedGeometry().Bounds.Max.x, Bounds.Max.x + 36, 1);
		EXPECT_EQ(Sun->GetArrangedGeometry().Bounds.Max.x, Index->GetArrangedGeometry().Bounds.Max.x);
	};
	Drag();
	Root.LoseCapture();
	Root.Update();
	EXPECT_EQ(Sun->GetArrangedGeometry().Bounds.Max.x, Bounds.Max.x);
	Drag();
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Up, End}));
	for (float Width : {279.f, 280.f, 281.f, 460.f})
	{
		ASSERT_TRUE(Root.SetSurface({Width, 1800}, 1));
		Root.Update();
		const auto Edge = Sun->GetArrangedGeometry().Bounds.Max.x;
		if (Width < 280) EXPECT_GT(Edge, Width - 10);
		else EXPECT_LE(Edge, Width - 156);
	}
	auto ScrollParent = [](std::shared_ptr<MWidget> Widget) -> std::shared_ptr<MScrollBox> {
		for (; Widget; Widget = Widget->GetParent())
			if (auto Scroll = std::dynamic_pointer_cast<MScrollBox>(Widget)) return Scroll;
		return {};
	};
	ASSERT_TRUE(Root.SetSurface({460, 240}, 1));
	Root.Update();
	const auto FirstScroll = ScrollParent(Sun);
	ASSERT_TRUE(FirstScroll);
	FirstScroll->ScrollBy(120);
	Root.Update();
	ASSERT_GT(FirstScroll->GetOffset(), 0);
	View->SetObject(B.Get());
	View->Tick();
	Root.Update();
	const auto NextScroll = ScrollParent(Root.Pick({12, 100}));
	ASSERT_TRUE(NextScroll);
	EXPECT_EQ(NextScroll->GetOffset(), 0);
	ASSERT_TRUE(Root.SetSurface({460, 1800}, 1));
	Root.Update();
	View->FocusSearch();
	for (char Ch : std::string_view("Atmosphere Sun Light Index"))
		ASSERT_TRUE(Root.Dispatch({.Type = EMonaInput::Character, .Codepoint = uint32(Ch)}));
	View->Tick();
	Root.Update();
	EXPECT_FALSE(FindLabel("Sun Light"));
	const auto Second = FindLabel("Sun Light Index");
	ASSERT_TRUE(Second);
	EXPECT_NEAR(Second->GetArrangedGeometry().Bounds.Max.x, Bounds.Max.x + 36, 1);
	ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Escape}));
	View->Tick();
	Root.Update();
	EXPECT_TRUE(FindLabel("Sun Light"));
	EXPECT_EQ(History->GetQueueLength(), 0u);
	View->Close();
}

TEST(FDetailsPanelTargetingTests, FiltersComposeAndRecheckDefaultChangesAcrossSelection)
{
	using namespace Durin;
	using namespace Durin::PropertyEditor;
	Tests::FTestEditorTransactorOwner History;
	TStrongObjectPtr<DDirectionalLightComponent> A(NewObject<DDirectionalLightComponent>());
	TStrongObjectPtr<DDirectionalLightComponent> B(NewObject<DDirectionalLightComponent>());
	A->SetFlags(EObjectFlags::Transactional);
	B->SetFlags(EObjectFlags::Transactional);
	auto View = CreateDetailView({});
	View->SetObject(A.Get());
	FMonaWidgetRoot Root;
	ASSERT_TRUE(Root.SetSurface({460, 1800}, 1));
	ASSERT_TRUE(Root.SetContent(View->AsWidget()));
	FEditorStyle Theme;
	ASSERT_TRUE(Theme.Publish({}));
	Root.SetStyleSource(Theme.GetSource());
	auto Tick = [&] { View->Tick(); Root.Update(); };
	auto Find = [&](std::string_view Name) -> std::optional<FVector2f> {
		for (float Y = 70; Y < 1800; Y += 6)
			for (auto Hit = Root.Pick({18, Y}); Hit; Hit = Hit->GetParent())
				if (auto Label = std::dynamic_pointer_cast<MLabel>(Hit); Label && Label->GetText() == Name)
					return FVector2f{18, Y};
		return {};
	};
	auto Toggle = [&](FName Name) {
		EXPECT_TRUE(ClickDetailsButton(Root, Name));
		Tick();
	};
	auto Favorite = [&](std::string_view Label, std::string_view Action) {
		auto Point = Find(Label);
		if (!Point || !Root.Dispatch({EMonaInput::ContextMenu, *Point})) return false;
		Root.Update();
		for (int I = 0; I < 8; ++I)
		{
			auto Button = std::dynamic_pointer_cast<MButton>(Root.GetFocus());
			if (!Button) return false;
			if (Button->GetCaption() == Action)
			{
				if (!Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Enter})) return false;
				Tick();
				return true;
			}
			if (!Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Down})) return false;
		}
		return false;
	};
	Tick();
	ASSERT_TRUE(ClickDetailsButton(Root, "DetailsViewOptions"));
	Root.Update();
	auto First = std::dynamic_pointer_cast<MButton>(Root.GetFocus());
	ASSERT_TRUE(First);
	EXPECT_TRUE(First->GetCaption().ends_with("Show Only Favorites"));
	for (int Step = 0; Step < 2; ++Step)
		ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Down}));
	ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Enter}));
	Tick();
	EXPECT_TRUE(Find("Sun Light Index"));
	Toggle("Advanced");
	Tick();
	EXPECT_FALSE(Find("Sun Light Index"));
	Toggle("Advanced");
	ASSERT_TRUE(Favorite("Sun Light Index", "Add to Favorites"));
	Toggle("Advanced");
	Toggle("Favorites");
	ASSERT_TRUE(Find("★ Sun Light Index"));
	EXPECT_FALSE(Find("Sun Light"));
	Toggle("Modified");
	EXPECT_FALSE(Find("★ Sun Light Index"));
	A->SetAtmosphereSunLight(true, 1);
	Tick();
	EXPECT_TRUE(Find("★ Sun Light Index"));
	A->SetAtmosphereSunLight(true, 0);
	Tick();
	EXPECT_FALSE(Find("★ Sun Light Index"));
	B->SetAtmosphereSunLight(true, 1);
	DObject* Objects[]{A.Get(), B.Get()};
	View->SetObjects(Objects);
	Tick();
	ASSERT_TRUE(Find("★ Sun Light Index"));
	ASSERT_FALSE(History->CanUndo());
	auto Index = MakePropertyHandle(Objects, "AtmosphereSunLightIndex");
	ASSERT_TRUE(Index->ResetToDefault().value_or(false));
	Tick();
	EXPECT_FALSE(Find("★ Sun Light Index"));
	ASSERT_TRUE(History->Undo());
	Tick();
	ASSERT_TRUE(Favorite("★ Sun Light Index", "Remove from Favorites"));
	EXPECT_FALSE(Find("★ Sun Light Index"));
	Toggle("Favorites");
	EXPECT_TRUE(Find("Sun Light Index"));
	EXPECT_TRUE(History->CanRedo());
	View->Close();
}

TEST(FDetailsPanelTargetingTests, MixedControlsUseProductionLayoutAndTypedHistory)
{
	using namespace Durin;
	using namespace Durin::PropertyEditor;
	Tests::FTestEditorTransactorOwner History;
	auto* World = NewObject<DWorld>(GetTransientPackage(), "MixedRowsWorld");
	ASSERT_TRUE(World->InitWorld());
	auto* Actor = World->GetPersistentLevel()->SpawnActor<AActor>("Owner");
	ASSERT_TRUE(Actor);
	auto* Sky = Cast<DSkyLightComponent>(Actor->AddInstanceComponent(DSkyLightComponent::StaticClass(), "Sky"));
	auto* Cloud = Cast<DVolumetricCloudComponent>(Actor->AddInstanceComponent(DVolumetricCloudComponent::StaticClass(), "Cloud"));
	ASSERT_TRUE(Sky && Cloud);
	LevelEditor::FLevelEditorContext Context;
	Context.SynchronizeWorld(World);
	Tests::FLevelEditorModeTestHost Host(Context);
	auto& Selection = Context.GetMutableSelectionSet();
	Selection.SelectActor(Actor);
	Selection.SelectComponent(Sky);
	bool AllowEdit = true;
	auto Commands = MakeDetailsHistoryCommands(*History.Get());
	auto Details = std::make_shared<LevelEditor::FMonaDetails>(Host, Context, BuildVisibleDetailRows, [&] { return AllowEdit; }, Commands);
	FMonaWidgetRoot Root;
	ASSERT_TRUE(Root.SetSurface({380, 240}, 1));
	FEditorStyle ThemePublisher;
	ASSERT_TRUE(ThemePublisher.Publish({}));
	Root.SetStyleSource(ThemePublisher.GetSource());
	auto Body = Details->Content(*History.Get());
	ASSERT_TRUE(Root.SetContent(Body));
	Root.TickWidgets();
	ASSERT_TRUE(Root.SetContent(nullptr));
	Root.TickWidgets();
	EXPECT_EQ(Body, Details->Content(*History.Get()));
	ASSERT_TRUE(Root.SetContent(Body));
	Root.TickWidgets();
	auto Key = [&](EKey Code) { return Root.Dispatch({EMonaInput::KeyDown, {}, Code}); };
	const auto Fields = BuildComponentPropertyRows(*Sky);
	auto Enable = MakePropertyHandle(*Sky, "bEnabled");
	EXPECT_EQ(std::ranges::count_if(Fields, [](const auto& Row) {
		return std::holds_alternative<std::shared_ptr<FBoolPropertyEdit>>(Row.Binding);
	}), 2);
	for (const auto& Row : Fields)
	{
		EXPECT_NE(Row.Label, "bMeasureGPUTime");
	}
	Details->RequestFocus();
	Root.TickWidgets();
	std::shared_ptr<MCheckBox> Check;
	std::shared_ptr<MComboBox> Combo;
	for (const auto& Row : Fields)
	{
		ASSERT_TRUE(TabToField(Root));
		if (!Check && std::holds_alternative<std::shared_ptr<FBoolPropertyEdit>>(Row.Binding))
		{
			Check = std::dynamic_pointer_cast<MCheckBox>(Root.GetFocus());
			ASSERT_TRUE(Check);
			EXPECT_TRUE(Check->IsChecked());
			ASSERT_TRUE(Key(EKey::Space));
			Root.TickWidgets();
			bool Enabled = true;
			ASSERT_EQ(Enable->GetValue(Enabled), FPropertyAccess::Success);
			EXPECT_FALSE(Enabled);
			EXPECT_FALSE(Check->IsChecked());
			ASSERT_TRUE(History->Undo());
			Root.TickWidgets();
			EXPECT_TRUE(Check->IsChecked());
			ASSERT_TRUE(History->Redo());
			Root.TickWidgets();
			EXPECT_FALSE(Check->IsChecked());
		}
		Combo = std::dynamic_pointer_cast<MComboBox>(Root.GetFocus());
		if (Combo) break;
	}
	ASSERT_TRUE(Check && Combo);
	auto ResizeWithFocus = [&](DObject& Owner) {
		const auto Focused = Root.GetFocus();
		const auto Count = History->GetQueueLength();
		int Changes = 0;
		auto Listener = OnObjectPropertyChanged().AddLambda([&](DObject& Changed, const FPropertyChangedEvent&) {
			if (&Changed == &Owner) ++Changes;
		});
		for (float Width : {200.f, 279.f, 280.f, 281.f, 720.f, 380.f})
		{
			auto Theme = ThemePublisher.GetSource()->Current->Values;
			if (Width < 380) Theme.Caption.Padding += 2;
			Root.SetStyleSet(FMonaStyleSet::Create(std::move(Theme)));
			Root.SetSurface({Width, 240}, 1);
			Root.Update();
			EXPECT_EQ(Root.GetFocus(), Focused);
			const auto Geometry = Focused->GetArrangedGeometry();
			EXPECT_TRUE(Geometry.IsArranged());
			EXPECT_EQ(Geometry.Bounds, Geometry.Clip);
			EXPECT_EQ(History->GetQueueLength(), Count);
			if (&Owner == Sky) EXPECT_TRUE(Combo->IsOpen());
		}
		OnObjectPropertyChanged().Remove(Listener);
		EXPECT_EQ(Changes, 0);
	};
	ASSERT_TRUE(Key(EKey::Enter) && Key(EKey::Down));
	ResizeWithFocus(*Sky);
	EXPECT_EQ(Sky->GetSourceMode(), ESkyLightSourceMode::SpecifiedCube);
	ASSERT_TRUE(Key(EKey::Escape));
	ASSERT_EQ(History->GetQueueLength(), 1u);
	ASSERT_TRUE(Key(EKey::Enter) && Key(EKey::Down));
	AllowEdit = false;
	ASSERT_TRUE(Key(EKey::Enter));
	EXPECT_FALSE(Combo->IsOpen());
	EXPECT_EQ(Sky->GetSourceMode(), ESkyLightSourceMode::SpecifiedCube);
	EXPECT_EQ(Combo->GetSelection(), 0u);
	EXPECT_EQ(History->GetQueueLength(), 1u);
	AllowEdit = true;
	ASSERT_TRUE(Key(EKey::Enter) && Key(EKey::Down) && Key(EKey::Enter));
	// Each source mode transition changes the interval's permission and rebuilds the form.
	auto RefreshMode = [&](bool IntervalEditable) -> bool {
		Root.TickWidgets();
		Root.Update();
		Details->RequestFocus();
		Root.TickWidgets();
		Check.reset();
		Combo.reset();
		for (size_t I = 0; I < Fields.size(); ++I)
		{
			if (!TabToField(Root)) return false;
			if (!Check) Check = std::dynamic_pointer_cast<MCheckBox>(Root.GetFocus());
			Combo = std::dynamic_pointer_cast<MComboBox>(Root.GetFocus());
			if (Combo) break;
		}
		return Check && Combo && MakePropertyHandle(*Sky, "RefreshInterval")->IsEditable() == IntervalEditable;
	};
	ASSERT_TRUE(RefreshMode(true));
	EXPECT_EQ(Sky->GetSourceMode(), ESkyLightSourceMode::CapturedSky);
	EXPECT_EQ(Combo->GetSelection(), 1u);
	ASSERT_EQ(History->GetQueueLength(), 2u);
	ASSERT_TRUE(History->Undo());
	ASSERT_TRUE(RefreshMode(false));
	EXPECT_EQ(Combo->GetSelection(), 0u);
	ASSERT_TRUE(History->Redo());
	ASSERT_TRUE(RefreshMode(true));
	EXPECT_EQ(Combo->GetSelection(), 1u);
	Sky->SetEnabled(true);
	Root.TickWidgets();
	EXPECT_TRUE(Check->IsChecked());
	ASSERT_TRUE(Key(EKey::Enter) && Key(EKey::Up));
	Selection.SelectComponent(Cloud);
	Root.TickWidgets();
	EXPECT_FALSE(Combo->IsOpen());
	EXPECT_EQ(Sky->GetSourceMode(), ESkyLightSourceMode::CapturedSky);
	const auto Distance = FNumericPropertyEdit::BindScalar(MakePropertyHandle(*Cloud, "MaximumDistance"));
	ASSERT_TRUE(Distance);
	std::shared_ptr<MNumericDrag> Drag;
	Details->RequestFocus();
	Root.TickWidgets();
	for (const auto& Row : BuildComponentPropertyRows(*Cloud))
	{
		ASSERT_TRUE(TabToField(Root));
		if (Row.GetMemberProperty() != Distance->GetLeaf()) continue;
		Drag = std::dynamic_pointer_cast<MNumericDrag>(Root.GetFocus());
		break;
	}
	ASSERT_TRUE(Drag);
	const double Before = Cloud->GetMaximumDistance();
	const auto BeforeSearch = History->GetQueueLength();
	int Writes = 0;
	auto Listener = OnObjectPropertyChanged().AddLambda([&](DObject& Changed, const FPropertyChangedEvent&) {
		if (&Changed == Cloud) ++Writes;
	});
	EXPECT_TRUE(Key(EKey::Tab));
	Root.Update();
	EXPECT_TRUE(Root.Navigate(EMonaNavigation::Previous));
	Root.Update();
	EXPECT_EQ(Root.GetFocus(), Drag);
	EXPECT_TRUE(Key(EKey::Enter));
	EXPECT_TRUE(Root.Dispatch({.Type = EMonaInput::Character, .Codepoint = '9'}));
	EXPECT_TRUE(Key(EKey::Escape));
	EXPECT_TRUE(Key(EKey::Enter));
	EXPECT_TRUE(Root.Dispatch({.Type = EMonaInput::Character, .Codepoint = '-'}));
	EXPECT_TRUE(Key(EKey::Tab));
	EXPECT_FALSE(Drag->IsEditingText());
	EXPECT_NE(Root.GetFocus(), Drag);
	EXPECT_TRUE(Root.SetFocus(Drag));
	OnObjectPropertyChanged().Remove(Listener);
	EXPECT_EQ(Writes, 0);
	EXPECT_EQ(History->GetQueueLength(), BeforeSearch);
	EXPECT_EQ(Cloud->GetMaximumDistance(), Before);
	ASSERT_TRUE(Key(EKey::Right));
	EXPECT_GT(Cloud->GetMaximumDistance(), Before);
	EXPECT_EQ(Drag->GetNumber(), Cloud->GetMaximumDistance());
	ASSERT_TRUE(History->Undo());
	Root.TickWidgets();
	EXPECT_EQ(Drag->GetNumber(), Before);
	ASSERT_TRUE(Key(EKey::Enter));
	for (char Ch : std::string_view("12345.000000123"))
		ASSERT_TRUE(Root.Dispatch({.Type = EMonaInput::Character, .Codepoint = uint32(Ch)}));
	ResizeWithFocus(*Cloud);
	EXPECT_TRUE(Drag->IsEditingText());
	EXPECT_EQ(Cloud->GetMaximumDistance(), Before);
	ASSERT_TRUE(Key(EKey::Tab));
	EXPECT_NE(Root.GetFocus(), Drag);
	Root.TickWidgets();
	EXPECT_EQ(Drag->GetNumber(), Cloud->GetMaximumDistance());
	EXPECT_NE(Drag->GetNumber(), Before);
	ASSERT_EQ(History->GetQueueLength(), 3u);
	ASSERT_TRUE(History->Undo());
	Root.TickWidgets();
	EXPECT_EQ(Drag->GetNumber(), Before);
	ASSERT_TRUE(History->Redo());
	Root.TickWidgets();
	const auto Accepted = Cloud->GetMaximumDistance();
	ASSERT_TRUE(Root.SetFocus(Drag));
	ASSERT_TRUE(Key(EKey::Enter));
	ASSERT_TRUE(Root.Dispatch({.Type = EMonaInput::Character, .Codepoint = '9'}));
	Selection.SelectComponent(Sky);
	Root.TickWidgets();
	EXPECT_FALSE(Drag->IsEditingText());
	EXPECT_EQ(Cloud->GetMaximumDistance(), Accepted);
	EXPECT_EQ(History->GetQueueLength(), 3u);
	ASSERT_TRUE(Root.SetContent(nullptr));
	Details->Close();
}

TEST(FDetailsPanelTargetingTests, RetainedScalarsUseTheSameHostForUnrelatedComponents)
{
	using namespace Durin;
	using namespace Durin::PropertyEditor;
	Tests::FTestEditorTransactorOwner History;
	auto* World = NewObject<DWorld>(GetTransientPackage(), "ScalarRowsWorld");
	ASSERT_TRUE(World->InitWorld());
	auto* Actor = World->GetPersistentLevel()->SpawnActor<AActor>("Owner");
	ASSERT_TRUE(Actor);
	auto* Camera = Cast<DCameraComponent>(Actor->AddInstanceComponent(DCameraComponent::StaticClass(), "Camera"));
	auto* Cloud = Cast<DVolumetricCloudComponent>(Actor->AddInstanceComponent(DVolumetricCloudComponent::StaticClass(), "Cloud"));
	ASSERT_TRUE(Camera && Cloud);
	LevelEditor::FLevelEditorContext Context;
	Context.SynchronizeWorld(World);
	Tests::FLevelEditorModeTestHost Host(Context);
	auto& Selection = Context.GetMutableSelectionSet();
	Selection.SelectActor(Actor);
	Selection.SelectComponent(Camera);
	auto Commands = MakeDetailsHistoryCommands(*History.Get());
	auto Details = std::make_shared<LevelEditor::FMonaDetails>(Host, Context, BuildVisibleDetailRows, [] { return true; }, Commands);
	FMonaWidgetRoot Root;
	ASSERT_TRUE(Root.SetSurface({380, 160}, 1));
	FEditorStyle ThemePublisher;
	ASSERT_TRUE(ThemePublisher.Publish({}));
	Root.SetStyleSource(ThemePublisher.GetSource());
	ASSERT_TRUE(Root.SetContent(Details->Content(*History.Get())));
	Root.TickWidgets();
	auto Focus = [&](DSceneComponent& Owner, FName Name, std::string_view Group) -> std::shared_ptr<MNumericDrag> {
		Root.Update();
		Details->RequestFocus();
		Root.TickWidgets();
		const auto Field = FNumericPropertyEdit::BindScalar(MakePropertyHandle(Owner, Name));
		for (const auto& Row : BuildComponentPropertyRows(Owner))
		{
			if (!std::visit([](const auto& Binding) { return Binding->IsEditable() && Binding->Read().has_value(); }, Row.Binding)) continue;
			EXPECT_TRUE(TabToField(Root));
			Root.Update();
			if (Field && Row.GetMemberProperty() == Field->GetLeaf())
			{
				EXPECT_EQ(Row.GroupPath(), Group);
				return std::dynamic_pointer_cast<MNumericDrag>(Root.GetFocus());
			}
		}
		return {};
	};
	FVector2f DragEnd;
	auto Drag = [&](const std::shared_ptr<MNumericDrag>& Control, float Delta) {
		Root.Update();
		const auto Clip = Control->GetArrangedGeometry().Clip;
		const auto Start = (Clip.Min + Clip.Max) * 0.5f;
		if (PickNumber(Root, Start) != Control) return false;
		Root.Dispatch({EMonaInput::Down, Start});
		DragEnd = {Start.x + Delta, Start.y};
		Root.Dispatch({EMonaInput::Move, DragEnd});
		return Root.GetCapture() == Control;
	};
	Root.SetSurface({200, 160}, 1);
	auto Weight = Focus(*Camera, "PostProcessBlendWeight", "Post Process");
	ASSERT_TRUE(Weight);
	bool Visible = false;
	for (int Y = 0; Y < 160; ++Y)
		if (PickNumber(Root, {40, float(Y)}) == Weight) Visible = true;
	EXPECT_TRUE(Visible);
	Root.SetSurface({720, 160}, 1);
	Root.Update();
	EXPECT_EQ(Root.GetFocus(), Weight);
	EXPECT_EQ(History->GetQueueLength(), 0u);
	Root.SetSurface({380, 160}, 1);
	ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Left}));
	EXPECT_FLOAT_EQ(Camera->PostProcessBlendWeight, 0.95f);
	ASSERT_TRUE(History->Undo());
	Root.TickWidgets();
	EXPECT_EQ(Weight->GetNumber(), 1);
	ASSERT_TRUE(Drag(Weight, -20));
	EXPECT_FLOAT_EQ(Camera->PostProcessBlendWeight, 0.75f);
	auto Palette = ThemePublisher.GetSource()->Current->Values;
	Palette.Numeric.Field.Frame.Pressed = FMonaBrush::Solid(0xff456789);
	const auto HistorySize = History->GetQueueLength();
	int Changes = 0;
	auto Listener = OnObjectPropertyChanged().AddLambda([&](DObject& Owner, const FPropertyChangedEvent&) {
		if (&Owner == Camera) ++Changes;
	});
	Root.SetStyleSet(FMonaStyleSet::Create(std::move(Palette)));
	Root.Update();
	OnObjectPropertyChanged().Remove(Listener);
	EXPECT_EQ(Changes, 0);
	EXPECT_EQ(History->GetQueueLength(), HistorySize);
	EXPECT_EQ(Root.GetCapture(), Weight);
	EXPECT_FLOAT_EQ(Camera->PostProcessBlendWeight, 0.75f);
	Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Escape});
	EXPECT_EQ(Camera->PostProcessBlendWeight, 1.f);
	Camera->PostProcessBlendWeight = 0.5f;
	Root.TickWidgets();
	EXPECT_EQ(Weight->GetNumber(), 0.5);
	ASSERT_TRUE(Drag(Weight, -20));
	Selection.SelectComponent(Cloud);
	Root.TickWidgets();
	EXPECT_EQ(Camera->PostProcessBlendWeight, 0.5f);
	EXPECT_FALSE(Root.GetCapture());
	auto Priority = Focus(*Cloud, "Priority", "Activation");
	ASSERT_TRUE(Priority);
	ASSERT_TRUE(Drag(Priority, -20));
	Root.Dispatch({EMonaInput::Up, DragEnd});
	EXPECT_EQ(Cloud->GetPriority(), -5);
	EXPECT_EQ(History->GetQueueLength(), 1u);
	ASSERT_TRUE(History->Undo());
	Root.TickWidgets();
	EXPECT_EQ(Priority->GetNumber(), 0);
	ASSERT_TRUE(History->Redo());
	Root.TickWidgets();
	EXPECT_EQ(Priority->GetNumber(), -5);
	Cloud->SetPriority(999);
	Root.TickWidgets();
	ASSERT_TRUE(Drag(Priority, 20));
	EXPECT_EQ(Priority->GetNumber(), 1000);
	Root.CancelInteraction();
	EXPECT_EQ(Cloud->GetPriority(), 999);
	ASSERT_TRUE(Drag(Priority, -20));
	ASSERT_TRUE(Root.SetContent(nullptr));
	Details->Close();
	EXPECT_EQ(Cloud->GetPriority(), 999);
	EXPECT_FALSE(Root.GetCapture());
	EXPECT_EQ(History->GetQueueLength(), 1u);
	ASSERT_TRUE(Actor->DestroyInstanceComponent(Cloud));
	Selection.SelectComponent(Camera);
	// A readable, locked row is passive. Focus moves from search to history.
	struct FLockedNumber final : FNumericPropertyEdit
	{
		auto Read() const -> std::optional<FNumericValue> override { return 42.; }
	};
	auto LockedLayout = [](const IDetailLayoutBuilder& Layout) {
		FRetainedPropertyRow Row("Group", "Locked", std::make_shared<FLockedNumber>());
		Row.Owner = Layout.GetObject();
		return std::vector<FRetainedDetailRow>{std::move(Row)};
	};
	Details = std::make_shared<LevelEditor::FMonaDetails>(Host, Context, LockedLayout, [] { return true; }, Commands);
	ASSERT_TRUE(Root.SetContent(Details->Content(*History.Get())));
	Root.TickWidgets();
	Root.Update();
	Details->RequestFocus();
	Root.TickWidgets();
	ASSERT_TRUE(TabToField(Root));
	auto Button = std::dynamic_pointer_cast<MButton>(Root.GetFocus());
	ASSERT_TRUE(Button);
	Root.TickWidgets();
	Root.Update();
	EXPECT_EQ(Root.GetFocus(), Button);
	for (int Y = 0; Y < 160; ++Y)
		EXPECT_FALSE(PickNumber(Root, {40, float(Y)}));
	ASSERT_TRUE(Root.SetContent(nullptr));
	Details->Close();
}

TEST(FDetailsPanelTargetingTests, RetainedLocationFollowsViewportGizmoAndHistory)
{
	using namespace Durin;
	Tests::FTestEditorTransactorOwner History;
	auto* World = NewObject<DWorld>(GetTransientPackage(), "GizmoDetailsWorld");
	ASSERT_TRUE(World->InitWorld());
	auto* Actor = World->GetPersistentLevel()->SpawnActor<AActor>("Owner");
	ASSERT_TRUE(Actor);
	auto* Parent = Cast<DSceneComponent>(Actor->AddInstanceComponent(DSceneComponent::StaticClass(), "Parent"));
	ASSERT_TRUE(Parent);
	auto* Component = Cast<DCameraComponent>(Actor->AddInstanceComponent(DCameraComponent::StaticClass(), "Target"));
	ASSERT_TRUE(Component);
	ASSERT_EQ(Component->GetAttachParent(), Parent);
	const FVector3 InitialParent{100, 10, -5};
	Parent->SetRelativeLocation(InitialParent);
	LevelEditor::FLevelEditorContext Context;
	Context.SynchronizeWorld(World);
	Tests::FLevelEditorModeTestHost Host(Context);
	Context.GetMutableSelectionSet().SelectActor(Actor);
	Context.GetMutableSelectionSet().SelectComponent(Component);
	auto Commands = MakeDetailsHistoryCommands(*History.Get());
	auto Details = std::make_shared<LevelEditor::FMonaDetails>(Host, Context, PropertyEditor::BuildVisibleDetailRows,
		[] { return true; }, Commands);
	FMonaWidgetRoot Root;
	ASSERT_TRUE(Root.SetSurface({380, 600}, 1));
	FEditorStyle ThemePublisher;
	ASSERT_TRUE(ThemePublisher.Publish({}));
	Root.SetStyleSource(ThemePublisher.GetSource());
	ASSERT_TRUE(Root.SetContent(Details->Content(*History.Get())));
	Root.TickWidgets();
	Root.Update();
	Details->RequestFocus();
	Root.TickWidgets();
	std::array<std::shared_ptr<MNumericDrag>, 3> Axes;
	for (auto& Axis : Axes)
	{
		ASSERT_TRUE(TabToField(Root));
		Axis = std::dynamic_pointer_cast<MNumericDrag>(Root.GetFocus());
		ASSERT_TRUE(Axis);
	}
	for (float Width : {640.f, 200.f, 380.f})
	{
		ASSERT_TRUE(Root.SetSurface({Width, 600}, 1));
		Root.Update();
		ASSERT_EQ(Root.GetFocus(), Axes.back());
		for (size_t I = 0; I < Axes.size(); ++I)
		{
			const auto Geometry = Axes[I]->GetArrangedGeometry();
			EXPECT_EQ(Geometry.Clip, Geometry.Bounds);
			EXPECT_GT(Geometry.GetLocalSize().x, 80);
			EXPECT_EQ(PickNumber(Root, (Geometry.Bounds.Min + Geometry.Bounds.Max) * 0.5f), Axes[I]);
			if (!I) continue;
			const auto Previous = Axes[I - 1]->GetArrangedGeometry().Bounds;
			if (Width == 200) EXPECT_GE(Geometry.Bounds.Min.y, Previous.Max.y);
			else
			{
				EXPECT_EQ(Geometry.Bounds.Min.y, Previous.Min.y);
				EXPECT_GE(Geometry.Bounds.Min.x, Previous.Max.x);
			}
		}
	}
	// A field can be fully hit-testable while its value is ellipsized between the caption and units.
	for (int Axis = 0; Axis < 3; ++Axis)
	{
		ASSERT_TRUE(TabToField(Root));
		auto Rotation = std::dynamic_pointer_cast<MNumericDrag>(Root.GetFocus());
		ASSERT_TRUE(Rotation);
		EXPECT_GE(Rotation->GetArrangedGeometry().GetLocalSize().x, Rotation->GetCachedDesiredSize().x);
	}
	auto CheckLocation = [&](FVector3 Expected) {
		Root.TickWidgets();
		EXPECT_EQ(Component->GetRelativeLocation(), Expected);
		for (int Axis = 0; Axis < 3; ++Axis)
			EXPECT_DOUBLE_EQ(Axes[Axis]->GetNumber(), Expected[Axis]);
	};
	TStrongObjectPtr<DTransformProxy> Proxy(NewObject<DTransformProxy>());
	TStrongObjectPtr<DTransformGizmoStateTarget> State(NewObject<DTransformGizmoStateTarget>());
	Proxy->AddComponent(Component);
	auto BeginMove = [&] {
		State->Initialize(Proxy.Get(), FTransformGizmoTransactionProvider(History.Get()), "Move component");
		return State->BeginUpdate();
	};
	ASSERT_TRUE(BeginMove());
	auto Frame = Proxy->GetTransform();
	const FVector3 Offset{4, -2, 1};
	Frame.Translation += Offset;
	Proxy->SetTransform(Frame);
	CheckLocation(Offset);
	State->CancelUpdate();
	CheckLocation(FVector3(0));
	EXPECT_EQ(History->GetQueueLength(), 0u);

	ASSERT_TRUE(BeginMove());
	Proxy->SetTransform(Frame);
	// Release before the panel has seen the final motion.
	ASSERT_TRUE(State->EndUpdate());
	CheckLocation(Offset);
	ASSERT_EQ(History->GetQueueLength(), 1u);
	ASSERT_TRUE(History->Undo());
	CheckLocation(FVector3(0));
	ASSERT_TRUE(History->Redo());
	CheckLocation(Offset);
	Parent->SetRelativeLocation({200, 30, 0});
	CheckLocation(Offset);

	// A continuous Details gesture after a gizmo edit adds just one entry to the same history.
	const auto Bounds = Axes[0]->GetArrangedGeometry().Clip;
	const auto Start = (Bounds.Min + Bounds.Max) * 0.5f;
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Down, Start}));
	ASSERT_EQ(Root.GetCapture(), Axes[0]);
	auto Replay = [&](EKey Key) {
		Root.Dispatch({EMonaInput::KeyDown, {}, Key, 0, EKeyModFlags::Control});
		Root.TickWidgets();
		Root.Update();
	};
	Replay(EKey::Z);
	CheckLocation(Offset);
	for (float Delta : {4.f, 8.f, 12.f})
	{
		ASSERT_TRUE(Root.Dispatch({EMonaInput::Move, Start + FVector2f(Delta, 0)}));
		Root.TickWidgets();
		EXPECT_DOUBLE_EQ(Axes[0]->GetNumber(), Component->GetRelativeLocation().x);
	}
	Replay(EKey::Z);
	EXPECT_EQ(Root.GetCapture(), Axes[0]);
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Up, Start + FVector2f(12, 0)}));
	const auto Edited = Component->GetRelativeLocation();
	EXPECT_DOUBLE_EQ(Edited.x, Offset.x + 0.3);
	ASSERT_EQ(History->GetQueueLength(), 2u);
	Replay(EKey::Z);
	CheckLocation(Offset);
	// Gizmo history replays world transforms against the parent's current location.
	Replay(EKey::Z);
	EXPECT_EQ(Component->GetWorldLocation(), InitialParent);
	CheckLocation(InitialParent - Parent->GetWorldLocation());
	Replay(EKey::Y);
	EXPECT_EQ(Component->GetWorldLocation(), InitialParent + Offset);
	CheckLocation(InitialParent + Offset - Parent->GetWorldLocation());
	Replay(EKey::Y);
	CheckLocation(Edited);
	ASSERT_TRUE(Root.SetContent(nullptr));
	Details->Close();
}

TEST(FDetailsPanelTargetingTests, SearchTemporarilyExpandsNestedGroups)
{
	using namespace Durin;
	Tests::FTestEditorTransactorOwner History;
	auto* World = NewObject<DWorld>(GetTransientPackage(), "GroupDetailsWorld");
	ASSERT_TRUE(World->InitWorld());
	auto* Actor = World->GetPersistentLevel()->SpawnActor<AActor>("Owner");
	ASSERT_TRUE(Actor);
	auto* Scene = Cast<DSceneComponent>(Actor->AddInstanceComponent(DSceneComponent::StaticClass(), "Scene"));
	ASSERT_TRUE(Scene);
	LevelEditor::FLevelEditorContext Context;
	Context.SynchronizeWorld(World);
	Context.GetMutableSelectionSet().SelectActor(Actor);
	Context.GetMutableSelectionSet().SelectComponent(Scene);
	Tests::FLevelEditorModeTestHost Host(Context);
	auto Commands = MakeDetailsHistoryCommands(*History.Get());
	auto Details = std::make_shared<LevelEditor::FMonaDetails>(Host, Context, PropertyEditor::BuildVisibleDetailRows, [] { return true; }, Commands);
	FMonaWidgetRoot Root;
	ASSERT_TRUE(Root.SetSurface({420, 560}, 1));
	ASSERT_TRUE(Root.SetContent(Details->Content(*History.Get())));
	Root.TickWidgets();
	auto Refresh = [&] { Root.TickWidgets(); Root.Update(); };
	auto Key = [&](EKey Code) { return Root.Dispatch({EMonaInput::KeyDown, {}, Code}); };
	Refresh();
	Details->RequestFocus();
	Root.TickWidgets();
	auto Search = Root.GetFocus();
	ASSERT_TRUE(Key(EKey::Tab));
	auto Parent = Root.GetFocus();
	ASSERT_EQ(Parent->GetName(), FName("DetailsGroup"));
	ASSERT_TRUE(Key(EKey::Tab));
	auto Child = Root.GetFocus();
	ASSERT_EQ(Child->GetName(), FName("DetailsGroup"));
	ASSERT_TRUE(Key(EKey::Enter));
	Parent->RequestFocus();
	ASSERT_TRUE(Key(EKey::Enter));
	Refresh();
	ASSERT_TRUE(Key(EKey::Tab));
	EXPECT_NE(Root.GetFocus(), Child);
	Search->RequestFocus();
	for (char Ch : std::string_view("RelativeLocation"))
		ASSERT_TRUE(Root.Dispatch({.Type = EMonaInput::Character, .Codepoint = uint32(Ch)}));
	Refresh();
	bool FoundAxis = false;
	for (int Y = 0; Y < 560 && !FoundAxis; ++Y)
		FoundAxis = bool(PickNumber(Root, {145, float(Y)}));
	ASSERT_TRUE(FoundAxis);
	ASSERT_TRUE(Key(EKey::Escape));
	Refresh();
	ASSERT_TRUE(Key(EKey::Tab) && Key(EKey::Enter));
	ASSERT_TRUE(Key(EKey::Tab));
	ASSERT_EQ(Root.GetFocus()->GetName(), FName("DetailsGroup"));
	ASSERT_TRUE(Key(EKey::Enter) && Key(EKey::Tab));
	EXPECT_TRUE(std::dynamic_pointer_cast<MNumericDrag>(Root.GetFocus()));
	EXPECT_FALSE(History->CanUndo());
}

TEST(FDetailsPanelTargetingTests, RetainedProjectionHonorsLayoutTransientPolicy)
{
	using namespace Durin;
	TStrongObjectPtr<DSkyLightComponent> Light(NewObject<DSkyLightComponent>());
	const auto* Field = Light->GetClass()->FindPropertyByName("bMeasureGPUTime");
	ASSERT_NE(Field, nullptr);
	auto HasDiagnostic = [&](bool IncludeTransient) {
		auto Layout = CreateDetailLayoutBuilder();
		Layout->AddDefaultProperties(Light.Get(), IncludeTransient);
		return std::ranges::any_of(PropertyEditor::BuildVisiblePropertyRows(*Layout),
			[Field](const auto& Row) { return Row.GetMemberProperty() == Field; });
	};
	EXPECT_TRUE(HasDiagnostic(true));
	EXPECT_FALSE(HasDiagnostic(false));
}

TEST(FDetailsPanelTargetingTests, StandaloneDetailsEditsColorAndInvokesCommonFunctions)
{
	using namespace Durin;
	Tests::FTestEditorTransactorOwner History;
	TStrongObjectPtr<DPointLightComponent> A(NewObject<DPointLightComponent>());
	TStrongObjectPtr<DPointLightComponent> B(NewObject<DPointLightComponent>());
	A->SetFlags(EObjectFlags::Transactional);
	B->SetFlags(EObjectFlags::Transactional);
	auto* Color = A->GetClass()->FindPropertyByName("Color")->ContainerPtrToValuePtr<FLinearColor>(A.Get());
	Color->A = 0.375f;
	const auto View = CreateDetailView({});
	View->SetObject(A.Get());
	FMonaWidgetRoot Root;
	ASSERT_TRUE(Root.SetSurface({600, 1200}, 1));
	ASSERT_TRUE(Root.SetContent(View->AsWidget()));
	FEditorStyle Theme;
	ASSERT_TRUE(Theme.Publish({}));
	Root.SetStyleSource(Theme.GetSource());
	auto Activate = [&](FName Name) {
		for (int Index = 0; Index < 150; ++Index)
		{
			if (!Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Tab})) return false;
			if (const auto Focus = Root.GetFocus(); Focus && Focus->GetName() == Name)
			{
				const bool Handled = Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Enter});
				Root.Dispatch({EMonaInput::KeyUp, {}, EKey::Enter});
				return Handled;
			}
		}
		return false;
	};
	View->Tick();
	Root.Update();
	ASSERT_TRUE(Activate("DetailsColor"));
	Root.Update();
	ASSERT_TRUE(Activate("#FF0000"));
	EXPECT_EQ(*Color, FLinearColor(1, 0, 0, 0.375f));
	ASSERT_TRUE(History->Undo());
	EXPECT_EQ(*Color, FLinearColor(1, 1, 1, 0.375f));
	auto* Intensity = A->GetClass()->FindPropertyByName("Intensity");
	auto& First = *Intensity->ContainerPtrToValuePtr<float>(A.Get());
	auto& Second = *Intensity->ContainerPtrToValuePtr<float>(B.Get());
	First = -2;
	Second = -4;
	DObject* Objects[]{A.Get(), B.Get(), A.Get()};
	View->SetObjects(Objects);
	View->Tick();
	Root.Update();
	ASSERT_TRUE(Activate("NormalizeSettings"));
	EXPECT_EQ(First, 0);
	EXPECT_EQ(Second, 0);
	ASSERT_TRUE(History->Undo());
	EXPECT_EQ(First, -2);
	EXPECT_EQ(Second, -4);
	View->Close();
}

TEST(FDetailsPanelTargetingTests, DeferredActionsPrecedeViewValidationAndStopAtClose)
{
	using namespace Durin;
	Tests::FTestEditorTransactorOwner History;
	auto Commands = MakeDetailsHistoryCommands(*History.Get());
	TStrongObjectPtr<DSceneComponent> Component(NewObject<DSceneComponent>());
	int Builds = 0;
	bool ReadOnly = false;
	const auto View = CreateDetailView({
		.bIncludeTransient = false,
		.IsReadOnly = [&] { return ReadOnly; },
		.ReportError = [](std::string Error) { ADD_FAILURE() << Error; },
		.BuildHeader = [&](const auto&) { ++Builds; return FDetailsViewHeader{}; },
		.History = History.Get(),
		.Commands = &Commands
	});
	View->SetObject(Component.Get());
	FMonaWidgetRoot Root;
	ASSERT_TRUE(Root.SetSurface({380, 600}, 1));
	ASSERT_TRUE(Root.SetContent(View->AsWidget()));
	FEditorStyle Theme;
	ASSERT_TRUE(Theme.Publish({}));
	Root.SetStyleSource(Theme.GetSource());
	View->Tick();
	ASSERT_EQ(Builds, 1);
	Root.Update();
	std::shared_ptr<MNumericDrag> Number;
	for (int Index = 0; Index < 12 && !Number; ++Index)
	{
		ASSERT_TRUE(TabToField(Root));
		Number = std::dynamic_pointer_cast<MNumericDrag>(Root.GetFocus());
	}
	ASSERT_TRUE(Number);
	Root.Update();
	const auto Bounds = Number->GetArrangedGeometry().Clip;
	auto Point = (Bounds.Min + Bounds.Max) * 0.5f;
	ASSERT_EQ(PickNumber(Root, Point), Number);
	Root.Dispatch({EMonaInput::Down, Point});
	Point.x += 40;
	Root.Dispatch({EMonaInput::Move, Point});
	ASSERT_EQ(Root.GetCapture(), Number);
	ASSERT_NE(Component->GetRelativeLocation(), FVector3(0));
	int Actions = 0;
	View->EnqueueDeferredAction([&] {
		++Actions;
		View->ForceRefresh();
		View->Tick();
		View->EnqueueDeferredAction([&] {
			EXPECT_EQ(Builds, 1);
			++Actions;
			ReadOnly = true;
		});
	});
	View->Tick();
	EXPECT_EQ(Actions, 2);
	EXPECT_EQ(Builds, 2);
	EXPECT_FALSE(Root.GetCapture());
	EXPECT_EQ(Component->GetRelativeLocation(), FVector3(0));
	Root.Dispatch({EMonaInput::Up, Point});
	EXPECT_EQ(History->GetQueueLength(), 0u);
	View->Tick();
	EXPECT_EQ(Builds, 2);
	View->EnqueueDeferredAction([&] { View->Close(); });
	View->EnqueueDeferredAction([&] { ++Actions; });
	View->Tick();
	View->Close();
	EXPECT_EQ(Actions, 2);
}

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
	auto Commands = MakeDetailsHistoryCommands(*History.Get());
	auto Details = std::make_shared<LevelEditor::FMonaDetails>(Host, Context, PropertyEditor::BuildVisibleDetailRows,
		[&] { return ++Prepared > 1; }, Commands);
	FMonaWidgetRoot Root;
	ASSERT_TRUE(Root.SetSurface({380, 600}, 1));
	FEditorStyle ThemePublisher;
	ASSERT_TRUE(ThemePublisher.Publish({}));
	Root.SetStyleSource(ThemePublisher.GetSource());
	ASSERT_TRUE(Root.SetContent(Details->Content(*History.Get())));
	Root.TickWidgets();
	auto Initial = Root.Update();
	Root.TickWidgets();
	EXPECT_EQ(Root.Update(), Initial);
	auto Tab = [&] { return TabToField(Root); };
	Details->RequestFocus();
	Root.TickWidgets();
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
	ASSERT_TRUE(Tab());
	auto Y = std::dynamic_pointer_cast<MNumericDrag>(Root.GetFocus());
	ASSERT_TRUE(Y);
	Y->SetNumber(42);
	Root.TickWidgets();
	EXPECT_EQ(Y->GetNumber(), 42);
	ASSERT_TRUE(History.Get()->Undo());
	Root.TickWidgets();
	EXPECT_EQ(X->GetNumber(), 0);
	EXPECT_EQ(Y->GetNumber(), 0);
	Y->SetNumber(42);
	ASSERT_TRUE(History.Get()->Redo());
	Root.TickWidgets();
	EXPECT_EQ(Y->GetNumber(), 0);
	EXPECT_DOUBLE_EQ(X->GetNumber(), 0.1);
	// A preview from a second editor must reach X through the notification alone.
	auto External = PropertyEditor::FNumericPropertyEdit::BindScalar(
		PropertyEditor::MakePropertyHandle(*Camera, "RelativeLocation")->GetChildHandle("x"));
	ASSERT_TRUE(External);
	std::string Error;
	ASSERT_TRUE(External->Begin(Error)) << Error;
	Y->SetNumber(42);
	ASSERT_TRUE(External->Preview(3.25, Error)) << Error;
	Root.TickWidgets();
	EXPECT_DOUBLE_EQ(X->GetNumber(), 3.25);
	EXPECT_EQ(Y->GetNumber(), 42);
	ASSERT_TRUE(External->Finish(false, Error)) << Error;
	Root.TickWidgets();
	EXPECT_DOUBLE_EQ(X->GetNumber(), 0.1);
	auto OtherView = PropertyEditor::MakePropertyHandle(*Camera, "RelativeLocation");
	for (double Value : {-2.125, 0.1})
	{
		ASSERT_EQ(OtherView->SetValue(FVector3(Value, 0, 0), PropertyEditor::EPropertyValueSetFlags::NotTransactable),
			PropertyEditor::FPropertyAccess::Success);
		Root.TickWidgets();
		EXPECT_DOUBLE_EQ(X->GetNumber(), Value);
		EXPECT_EQ(Y->GetNumber(), 0);
	}
	EXPECT_EQ(History.Get()->GetQueueLength(), 1u);
	// Shared category ordering can put other editable properties between location and projection.
	const auto Fields = BuildComponentPropertyRows(*Camera);
	auto Projection = PropertyEditor::MakePropertyHandle(*Camera, "ProjectionSettings")->GetChildHandle("FieldOfViewDegrees");
	ASSERT_TRUE(Projection);
	const auto Field = std::ranges::find_if(Fields, [&](const auto& Row) { return Row.GetHandle()->GetProperty() == Projection->GetProperty(); });
	ASSERT_NE(Field, Fields.end());
	ASSERT_GE(Fields.size(), 4u);
	for (auto It = Fields.begin() + 2; It <= Field; ++It)
		if (std::visit([](const auto& Edit) { return Edit->IsEditable() && Edit->Read().has_value(); }, It->Binding))
			ASSERT_TRUE(Tab());
	const float Original = Camera->GetFieldOfViewDegrees();
	auto Fov = std::dynamic_pointer_cast<MNumericDrag>(Root.GetFocus());
	ASSERT_TRUE(Fov);
	Camera->SetFieldOfViewDegrees(Original - 5.f);
	Root.TickWidgets();
	EXPECT_DOUBLE_EQ(Fov->GetNumber(), Original - 5.f);
	Camera->SetFieldOfViewDegrees(Original);
	Root.TickWidgets();
	EXPECT_DOUBLE_EQ(Fov->GetNumber(), Original);
	EXPECT_EQ(History.Get()->GetQueueLength(), 1u);
	ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Right}));
	EXPECT_FLOAT_EQ(Camera->GetFieldOfViewDegrees(), Original + 0.1f);
	ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Enter}));
	ASSERT_TRUE(Fov->IsEditingText());
	ASSERT_TRUE(Root.Dispatch({.Type = EMonaInput::Character, .Codepoint = '7'}));
	constexpr auto Ctrl = EKeyModFlags::Control;
	for (auto Key : {EKey::Z, EKey::Z, EKey::Y})
		ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, Key, 0, Ctrl}));
	EXPECT_FALSE(History->CanRedo());
	EXPECT_FLOAT_EQ(Camera->GetFieldOfViewDegrees(), Original + 0.1f);
	ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Escape}));
	ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Z, 0, Ctrl}));
	Root.TickWidgets();
	EXPECT_DOUBLE_EQ(Fov->GetNumber(), Original);
	ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Y, 0, Ctrl}));
	Root.TickWidgets();
	EXPECT_FLOAT_EQ(Fov->GetNumber(), Original + 0.1f);

	auto StartDrag = [&] {
		X->RequestFocus();
		Root.Update();
		const auto Bounds = X->GetArrangedGeometry().Clip;
		auto Point = (Bounds.Min + Bounds.Max) * 0.5f;
		if (PickNumber(Root, Point) != X) return false;
		Root.Dispatch({EMonaInput::Down, Point});
		Point.x += 40;
		Root.Dispatch({EMonaInput::Move, Point});
		return Root.GetCapture() == X;
	};
	for (bool Escape : {true, false})
	{
		ASSERT_TRUE(StartDrag());
		if (Escape) Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Escape});
		else Root.CancelInteraction();
		Root.Dispatch({EMonaInput::Up, {50, 20}});
		Root.TickWidgets();
		EXPECT_FALSE(Root.GetCapture());
		EXPECT_DOUBLE_EQ(Camera->GetRelativeLocation().x, 0.1);
		EXPECT_DOUBLE_EQ(X->GetNumber(), 0.1);
		EXPECT_EQ(History.Get()->GetQueueLength(), 2u);
	}
	ASSERT_TRUE(StartDrag());
	EXPECT_DOUBLE_EQ(Camera->GetRelativeLocation().x, 1.1);
	// Change the target between the last preview and release, before the next UI tick.
	Selection.SelectComponent(Replacement);
	Root.Dispatch({EMonaInput::Up, {90, 20}});
	EXPECT_EQ(Replacement->GetRelativeLocation(), FVector3(0));
	Root.TickWidgets();
	EXPECT_FALSE(Root.GetCapture());
	EXPECT_DOUBLE_EQ(Camera->GetRelativeLocation().x, 0.1);
	Root.Dispatch({EMonaInput::Up, {80, 20}});
	EXPECT_EQ(History.Get()->GetQueueLength(), 2u);
	Selection.SelectComponent(Camera);
	Details->RequestFocus();
	Root.TickWidgets();
	ASSERT_TRUE(Tab());
	X = std::dynamic_pointer_cast<MNumericDrag>(Root.GetFocus());
	ASSERT_TRUE(X && StartDrag());
	ASSERT_TRUE(Details->Settle(false));
	ASSERT_TRUE(Root.SetContent(nullptr));
	Details->Close();
	EXPECT_FALSE(Root.GetCapture());
	EXPECT_DOUBLE_EQ(Camera->GetRelativeLocation().x, 0.1);
	EXPECT_EQ(History.Get()->GetQueueLength(), 2u);
	ASSERT_TRUE(Root.SetContent(Details->Content(*History.Get())));
	Details->RequestFocus();
	Root.TickWidgets();
	ASSERT_TRUE(Tab());
	X = std::dynamic_pointer_cast<MNumericDrag>(Root.GetFocus());
	ASSERT_TRUE(X && StartDrag());
	ASSERT_TRUE(Details->Settle(true));
	Root.TickWidgets();
	EXPECT_FALSE(Root.GetCapture());
	EXPECT_DOUBLE_EQ(Camera->GetRelativeLocation().x, 1.1);
	EXPECT_EQ(History.Get()->GetQueueLength(), 3u);
	Details->RequestFocus();
	Root.TickWidgets();
	ASSERT_TRUE(Tab());
	X = std::dynamic_pointer_cast<MNumericDrag>(Root.GetFocus());
	ASSERT_TRUE(X && StartDrag());
	// The document can detach while a drag still owns capture.
	Context.SynchronizeWorld(nullptr);
	Root.TickWidgets();
	EXPECT_FALSE(Root.GetCapture());
	EXPECT_FALSE(Tab());
	EXPECT_DOUBLE_EQ(Camera->GetRelativeLocation().x, 1.1);
	Root.Dispatch({EMonaInput::Up, {90, 20}});
	EXPECT_EQ(History.Get()->GetQueueLength(), 3u);
	Context.SynchronizeWorld(World);
	Selection.SelectActor(Actor);
	Selection.SelectComponent(Camera);
	Details->RequestFocus();
	Root.TickWidgets();
	ASSERT_TRUE(Tab());
	X = std::dynamic_pointer_cast<MNumericDrag>(Root.GetFocus());
	ASSERT_TRUE(X && StartDrag());
	ASSERT_TRUE(Details->Settle(false));
	ASSERT_TRUE(Actor->DestroyInstanceComponent(Camera));
	Selection.SelectComponent(nullptr);
	Root.TickWidgets();
	EXPECT_FALSE(Root.GetCapture());
	ASSERT_TRUE(Tab() && Tab());
	ASSERT_EQ(Root.GetFocus()->GetName(), FName("Search Components"));
	ASSERT_TRUE(Tab());
	EXPECT_TRUE(std::dynamic_pointer_cast<MTreeView>(Root.GetFocus()));
	Root.Dispatch({EMonaInput::Up, {90, 20}});
	EXPECT_EQ(History.Get()->GetQueueLength(), 3u);
	ASSERT_TRUE(Root.SetContent(nullptr));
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

	EXPECT_EQ(Durin::LevelEditor::DetailsPanelTargeting::ResolveSelectedComponent(RootlessActor, nullptr), nullptr);
	EXPECT_EQ(RootlessActor->GetRootComponent(), nullptr);
	EXPECT_EQ(RootlessActor->GetComponents().size(), RootlessComponentCount);

	auto* RootComponent = Durin::Cast<Durin::DSceneComponent>(
		RootlessActor->AddInstanceComponent(Durin::DSceneComponent::StaticClass(), "Root"));
	ASSERT_NE(RootComponent, nullptr);
	EXPECT_EQ(RootlessActor->GetRootComponent(), RootComponent);
	EXPECT_EQ(Durin::LevelEditor::DetailsPanelTargeting::ResolveSelectedComponent(RootlessActor, nullptr), nullptr);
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

TEST(FWorldOutlinerHierarchyTests, CoalescesMembershipAndRejectsRetiredIds)
{
	using namespace Durin;
	using namespace Durin::LevelEditor;
	using ERefresh = FWorldOutlinerHierarchy::ERefresh;
	auto* World = NewObject<DWorld>(GetTransientPackage(), "OutlinerChangeWorld");
	World->InitWorld();
	auto* Level = World->GetPersistentLevel();
	FWorldOutlinerHierarchy Source;
	ASSERT_EQ(Source.Refresh(Level), ERefresh::Full);
	EXPECT_EQ(Source.Refresh(Level), ERefresh::None);
	auto* A = Level->SpawnActor<AActor>("First");
	auto* B = Level->SpawnActor<AActor>("Second");
	ASSERT_TRUE(A && B);
	ASSERT_EQ(Source.Refresh(Level), ERefresh::Incremental);
	const auto Id = Source.FindId(A);
	ASSERT_NE(Id, 0u);
	Source.SetExpanded(Id, true);
	Source.SetFilter("final");
	ASSERT_TRUE(A->SetActorLabel("Temporary"));
	ASSERT_TRUE(A->SetActorLabel("Final"));
	ASSERT_TRUE(Level->RemoveActor(B));
	EXPECT_EQ(Source.Refresh(Level), ERefresh::Incremental);
	EXPECT_EQ(Source.Refresh(Level), ERefresh::None);
	EXPECT_EQ(Source.Resolve(Id), A);
	EXPECT_EQ(Source.FindId(B), 0u);
	EXPECT_TRUE(Source.GetModel().IsExpanded(Id));
	EXPECT_EQ(Source.GetModel().GetFilter(), "final");
	ASSERT_EQ(Source.GetModel().GetNodes().size(), 1u);
	EXPECT_EQ(Source.GetModel().GetNodes().front().Name, "Final");
	EXPECT_TRUE(Source.GetModel().IsNodeVisible(0));
	FEditorSupportDelegates::ActorHierarchyChanged.Broadcast(*Level, FActorHierarchyChange{});
	ASSERT_EQ(Source.Refresh(Level), ERefresh::Full);
	EXPECT_EQ(Source.FindId(A), Id);
	Source.SetFilter({});
	EXPECT_TRUE(Source.GetModel().IsExpanded(Id));
	ASSERT_TRUE(Level->RemoveActor(A));
	ASSERT_EQ(Source.Refresh(Level), ERefresh::Incremental);
	EXPECT_EQ(Source.Resolve(Id), nullptr);
	ASSERT_TRUE(Level->AddActor(A));
	ASSERT_EQ(Source.Refresh(Level), ERefresh::Incremental);
	const auto Readded = Source.FindId(A);
	ASSERT_NE(Readded, 0u);
	EXPECT_NE(Readded, Id);
	EXPECT_EQ(Source.Resolve(Id), nullptr);
	EXPECT_FALSE(Source.GetModel().IsExpanded(Readded));
	ASSERT_TRUE(A->SetActorLabel("Pending"));
	EXPECT_EQ(Source.Refresh(nullptr), ERefresh::Full);
	EXPECT_TRUE(Source.GetModel().GetNodes().empty());
	EXPECT_EQ(Source.Refresh(nullptr), ERefresh::None);
}

TEST(FWorldOutlinerHierarchyTests, ReplacementBeforeDrainCannotInheritRetiredRow)
{
	using namespace Durin;
	using namespace Durin::LevelEditor;
	TStrongObjectPtr<DWorld> World(NewObject<DWorld>(GetTransientPackage(), "OutlinerReplacementWorld"));
	World->InitWorld();
	auto* Level = World->GetPersistentLevel();
	auto* Actor = Level->SpawnActor<AActor>("Original");
	ASSERT_TRUE(Actor);
	ASSERT_TRUE(Actor->SetActorLabel("Twin"));
	const TObjectKey<AActor> Original(Actor);
	FWorldOutlinerHierarchy Source;
	Source.Refresh(Level);
	const auto OldId = Source.FindId(Actor);
	ASSERT_NE(OldId, 0u);
	Source.SetExpanded(OldId, true);
	auto Snapshot = Source.GetTreeSource();
	ASSERT_TRUE(Level->RemoveActor(Actor));
	MarkObjectHierarchyAsGarbage(Actor);
	CollectGarbage(EObjectFlags::Standalone);
	ASSERT_EQ(Original.ResolveObjectPtr(), nullptr);
	auto* Replacement = Level->SpawnActor<AActor>("Replacement");
	ASSERT_TRUE(Replacement);
	ASSERT_TRUE(Replacement->SetActorLabel("Twin"));
	EXPECT_EQ(Source.Resolve(OldId), nullptr);
	Source.Refresh(Level);
	const auto NewId = Source.FindId(Replacement);
	ASSERT_NE(NewId, 0u);
	EXPECT_NE(NewId, OldId);
	EXPECT_FALSE(Snapshot->IsCurrent());
	EXPECT_EQ(Source.Resolve(OldId), nullptr);
	EXPECT_EQ(Source.Resolve(NewId), Replacement);
	EXPECT_FALSE(Source.GetModel().IsExpanded(NewId));
	EXPECT_EQ(Source.GetModel().GetNodes().size(), 1u);
}

TEST(FWorldOutlinerHierarchyTests, EmptySearchAndLevelReplacementPublishOnce)
{
	using namespace Durin;
	using namespace Durin::LevelEditor;
	Tests::FActorEditorFixture Editor;
	auto* Level = Editor.GetWorld()->GetPersistentLevel();
	auto* Other = NewObject<DWorld>(GetTransientPackage(), "OtherOutlinerWorld");
	Other->InitWorld();
	auto* Next = Other->GetPersistentLevel();
	auto* A = Level->SpawnActor<AActor>("Twin");
	auto* B = Next->SpawnActor<AActor>("Twin");
	ASSERT_TRUE(A && B);
	FWorldOutlinerHierarchy Source;
	auto Tree = std::make_shared<MTreeView>(20.f, nullptr, [](FMonaListItemId, std::shared_ptr<MWidget>) {
		return std::make_shared<MTableRowBase>();
	});
	FMonaWidgetRoot Root;
	Root.SetSurface({120, 100}, 1);
	Root.SetContent(Tree);
	const auto Publish = [&](DLevel* Current, std::string_view Filter, size_t ExpectedRows) {
		Source.Refresh(Current);
		Source.SetFilter(Filter);
		ASSERT_TRUE(Source.RequestTreeRefresh(*Tree));
		Root.Update();
		ASSERT_EQ(Tree->GetItemsSource()->GetItems().size(), ExpectedRows);
		EXPECT_EQ(Source.Refresh(Current), FWorldOutlinerHierarchy::ERefresh::None);
		Source.SetFilter(Filter);
		EXPECT_TRUE(Source.RequestTreeRefresh(*Tree));
		EXPECT_FALSE(Tree->IsTreeRefreshPending());
	};
	Publish(Level, {}, 2);
	const FMonaListItemId Old{Source.FindId(A)};
	EXPECT_EQ(Tree->GetItemsSource()->FindIndex(Old), 1);
	Publish(Level, "no matching actor", 1);
	EXPECT_FALSE(Tree->GetItemsSource()->FindIndex(Old));
	Publish(Level, {}, 2);
	EXPECT_EQ(Tree->GetItemsSource()->FindIndex(Old), 1);
	auto Snapshot = Source.GetTreeSource();
	Publish(Next, {}, 2);
	EXPECT_FALSE(Snapshot->IsCurrent());
	EXPECT_EQ(Source.Resolve(Old.Value), nullptr);
	EXPECT_FALSE(Tree->GetItemsSource()->FindIndex(Old));
	EXPECT_EQ(Tree->GetItemsSource()->FindIndex({Source.FindId(B)}), 1);
	Publish(nullptr, {}, 0);
	EXPECT_TRUE(Tree->GetTreeItemsSource()->GetRoots().empty());
}

TEST(FWorldOutlinerHierarchyTests, FolderHistoryReplacesOnlyRetiredRowIdentities)
{
	using namespace Durin;
	using namespace Durin::LevelEditor;
	Tests::FActorEditorFixture Editor;
	auto* Level = Editor.GetWorld()->GetPersistentLevel();
	auto* Actor = Level->SpawnActor<AActor>("FolderMember");
	ASSERT_NE(Actor, nullptr);
	FWorldOutlinerHierarchy Source;
	Source.Refresh(Level);
	const FMonaListItemId ActorId{Source.FindId(Actor)};
	const auto LevelId = Source.GetTreeSource()->GetRoots().front();
	const std::array Members{Actor};
	const auto Folder = Editor.GetActorEditor()->CreateActorFolder(*Level, {}, Members, {false});
	ASSERT_TRUE(Folder.IsValid());
	EXPECT_EQ(Source.Refresh(Level), FWorldOutlinerHierarchy::ERefresh::Incremental);
	auto Tree = Source.GetTreeSource();
	ASSERT_TRUE(Tree->GetInfo(ActorId));
	const auto FolderId = Tree->GetInfo(ActorId)->Parent;
	ASSERT_NE(FolderId, LevelId);
	ASSERT_TRUE(Tree->GetInfo(FolderId));
	EXPECT_EQ(Tree->GetInfo(FolderId)->Parent, LevelId);
	ASSERT_TRUE(Editor.GetTransactions()->Undo());
	EXPECT_EQ(Source.Refresh(Level), FWorldOutlinerHierarchy::ERefresh::Incremental);
	Tree = Source.GetTreeSource();
	ASSERT_TRUE(Tree->GetInfo(ActorId));
	EXPECT_EQ(Tree->GetInfo(ActorId)->Parent, LevelId);
	EXPECT_FALSE(Tree->GetInfo(FolderId));
	ASSERT_TRUE(Editor.GetTransactions()->Redo());
	EXPECT_EQ(Source.Refresh(Level), FWorldOutlinerHierarchy::ERefresh::Incremental);
	Tree = Source.GetTreeSource();
	ASSERT_TRUE(Tree->GetInfo(ActorId));
	EXPECT_NE(Tree->GetInfo(ActorId)->Parent, FolderId);
	EXPECT_NE(Tree->GetInfo(ActorId)->Parent, LevelId);
}

TEST(FWorldOutlinerHierarchyTests, FolderBatchPromotesChildrenAndKeepsSurvivingRows)
{
	using namespace Durin;
	using namespace Durin::LevelEditor;
	using ERefresh = FWorldOutlinerHierarchy::ERefresh;
	Tests::FActorEditorFixture Editor;
	auto* Level = Editor.GetWorld()->GetPersistentLevel();
	auto* Commands = Editor.GetActorEditor();
	auto* Actor = Level->SpawnActor<AActor>("Member");
	ASSERT_NE(Actor, nullptr);
	FWorldOutlinerHierarchy Source;
	Source.Refresh(Level);
	const FMonaListItemId ActorId{Source.FindId(Actor)};
	const auto LevelId = Source.GetTreeSource()->GetRoots().front();
	const auto Outer = Commands->CreateActorFolder(*Level, {}, {}, {false});
	const std::array Members{Actor};
	const auto Inner = Commands->CreateActorFolder(*Level, Outer, Members, {false});
	const auto Child = Commands->CreateActorFolder(*Level, Inner, {}, {false});
	ASSERT_TRUE(Outer.IsValid() && Inner.IsValid() && Child.IsValid());
	ASSERT_EQ(Source.Refresh(Level), ERefresh::Incremental);
	const FMonaListItemId OuterId{Source.FindFolderId(Outer)}, InnerId{Source.FindFolderId(Inner)}, ChildId{Source.FindFolderId(Child)};
	Source.SetExpanded(Child, false);
	auto Tree = Source.GetTreeSource();
	ASSERT_TRUE(Commands->RenameActorFolder(*Level, Child, "First", {false}));
	ASSERT_TRUE(Commands->RenameActorFolder(*Level, Child, "Match", {false}));
	EXPECT_FALSE(Source.IsCurrent(Tree));
	EXPECT_EQ(Source.Refresh(Level), ERefresh::Presentation);
	EXPECT_TRUE(Source.IsCurrent(Tree));
	EXPECT_EQ(Source.GetModel().GetNodes()[Source.GetModel().FindIndex(Child)].Name, "Match");
	ASSERT_TRUE(Commands->DeleteActorFolder(*Level, Inner, {false}));
	ASSERT_EQ(Source.Refresh(Level), ERefresh::Incremental);
	Tree = Source.GetTreeSource();
	EXPECT_FALSE(Tree->GetInfo(InnerId));
	ASSERT_TRUE(Tree->GetInfo(ChildId) && Tree->GetInfo(ActorId));
	EXPECT_EQ(Tree->GetInfo(ChildId)->Parent, OuterId);
	EXPECT_EQ(Tree->GetInfo(ActorId)->Parent, OuterId);
	EXPECT_FALSE(Source.GetModel().IsExpanded(Child));
	ASSERT_TRUE(Editor.GetTransactions()->Undo());
	ASSERT_EQ(Source.Refresh(Level), ERefresh::Incremental);
	Tree = Source.GetTreeSource();
	const FMonaListItemId Restored{Source.FindFolderId(Inner)};
	EXPECT_NE(Restored, InnerId);
	ASSERT_TRUE(Tree->GetInfo(ChildId) && Tree->GetInfo(ActorId));
	EXPECT_EQ(Tree->GetInfo(ChildId)->Parent, Restored);
	EXPECT_EQ(Tree->GetInfo(ActorId)->Parent, Restored);
	Source.SetFilter("Match");
	ASSERT_TRUE(Commands->MoveActorFolder(*Level, Child, {}, {false}));
	ASSERT_EQ(Source.Refresh(Level), ERefresh::Incremental);
	Tree = Source.GetTreeSource();
	ASSERT_TRUE(Tree->GetInfo(ChildId));
	EXPECT_EQ(Tree->GetInfo(ChildId)->Parent, LevelId);
	EXPECT_FALSE(Tree->GetInfo(OuterId));
	Source.SetFilter({});
	ASSERT_TRUE(Commands->DeleteActorFolder(*Level, Outer, {false}));
	ASSERT_TRUE(Commands->DeleteActorFolder(*Level, Inner, {false}));
	ASSERT_EQ(Source.Refresh(Level), ERefresh::Incremental);
	Tree = Source.GetTreeSource();
	ASSERT_TRUE(Tree->GetInfo(ActorId));
	EXPECT_EQ(Tree->GetInfo(ActorId)->Parent, LevelId);
	EXPECT_FALSE(Tree->GetInfo(OuterId));
	EXPECT_FALSE(Tree->GetInfo(Restored));
	const auto Temporary = Commands->CreateActorFolder(*Level, {}, {}, {false});
	ASSERT_TRUE(Commands->DeleteActorFolder(*Level, Temporary, {false}));
	EXPECT_EQ(Source.Refresh(Level), ERefresh::None);
	EXPECT_TRUE(Source.IsCurrent(Tree));
	EXPECT_EQ(Source.FindFolderId(Temporary), 0u);
}

TEST(FWorldOutlinerHierarchyTests, BoundSourceExpiresOnLevelReplacementAndViewDestruction)
{
	using namespace Durin;
	using namespace Durin::LevelEditor;
	Tests::FActorEditorFixture Editor;
	auto* Level = Editor.GetWorld()->GetPersistentLevel();
	auto* Actor = Level->SpawnActor<AActor>("Lifetime");
	ASSERT_TRUE(Actor);
	MTreeView::FTreeSource Retained;
	{
		FWorldOutlinerHierarchy Source;
		Source.Refresh(Level);
		auto Before = Source.GetTreeSource();
		const FMonaListItemId Id{Source.FindId(Actor)};
		ASSERT_TRUE(Before->GetInfo(Id));
		Source.Refresh(nullptr);
		EXPECT_FALSE(Before->IsCurrent());
		EXPECT_FALSE(Before->GetInfo(Id));
		Source.Refresh(Level);
		Retained = Source.GetTreeSource();
		EXPECT_TRUE(Retained->IsCurrent());
		EXPECT_FALSE(Retained->GetInfo(Id));
	}
	EXPECT_FALSE(Retained->IsCurrent());
	EXPECT_TRUE(Retained->GetRoots().empty());
}

TEST(FWorldOutlinerHierarchyTests, PublishesSearchExpansionAndReusesUnchangedSiblingOrder)
{
	using namespace Durin;
	using namespace Durin::LevelEditor;
	using ERefresh = FWorldOutlinerHierarchy::ERefresh;
	Tests::FActorEditorFixture Editor;
	auto* Level = Editor.GetWorld()->GetPersistentLevel();
	auto* A = Level->SpawnActor<AActor>("Parent");
	auto* B = Level->SpawnActor<AActor>("Child");
	auto* C = Level->SpawnActor<AActor>("Other");
	ASSERT_TRUE(A && B && C);
	ASSERT_TRUE(A->AddInstanceComponent(DSceneComponent::StaticClass(), "RootA"));
	ASSERT_TRUE(B->AddInstanceComponent(DSceneComponent::StaticClass(), "RootB"));
	ASSERT_TRUE(B->AttachToActor(A));
	ASSERT_TRUE(A->SetActorLabel("Alpha"));
	ASSERT_TRUE(B->SetActorLabel("Target"));
	ASSERT_TRUE(C->SetActorLabel("Bravo"));
	FWorldOutlinerHierarchy Source;
	Source.Refresh(Level);
	const FMonaListItemId Parent{Source.FindId(A)}, Child{Source.FindId(B)};
	auto Tree = std::make_shared<MTreeView>(20.f, nullptr, [](FMonaListItemId, std::shared_ptr<MWidget>) {
		return std::make_shared<MTableRowBase>();
	});
	FMonaWidgetRoot Root;
	Root.SetSurface({120, 100}, 1);
	Root.SetContent(Tree);
	Tree->SetOnExpansionChanged([&Source, View = Tree.get()](FMonaListItemId Id, bool Expanded) {
		Source.RecordExpansion(*View, Id.Value, Expanded);
	});
	ASSERT_TRUE(Source.RequestTreeRefresh(*Tree));
	Root.Update();
	auto First = Tree->GetTreeItemsSource();
	EXPECT_FALSE(Tree->IsItemExpanded(Parent));
	EXPECT_FALSE(Tree->GetItemsSource()->FindIndex(Child));
	ASSERT_TRUE(A->SetActorLabel("Alpha 2"));
	EXPECT_FALSE(Source.RequestTreeRefresh(*Tree));
	EXPECT_EQ(Source.Refresh(Level), ERefresh::Presentation);
	EXPECT_EQ(Source.GetTreeSource(), First);
	ASSERT_TRUE(Source.RequestTreeRefresh(*Tree));
	EXPECT_FALSE(Tree->IsTreeRefreshPending());
	ASSERT_TRUE(A->SetActorLabel("Zulu"));
	EXPECT_EQ(Source.Refresh(Level), ERefresh::Incremental);
	EXPECT_NE(Source.GetTreeSource(), First);
	EXPECT_FALSE(First->IsCurrent());
	EXPECT_FALSE(First->GetInfo(Parent));
	EXPECT_FALSE(Tree->RequestRevealItem(Child));
	ASSERT_TRUE(Source.RequestTreeRefresh(*Tree));
	Root.Update();
	EXPECT_EQ(Tree->GetItemsSource()->FindIndex(Parent), 2);
	Source.SetFilter("target");
	ASSERT_TRUE(Source.RequestTreeRefresh(*Tree));
	Root.Update();
	EXPECT_TRUE(Tree->IsItemExpanded(Parent));
	EXPECT_TRUE(Tree->GetItemsSource()->FindIndex(Child));
	Source.SetFilter({});
	ASSERT_TRUE(Source.RequestTreeRefresh(*Tree));
	Root.Update();
	EXPECT_FALSE(Tree->IsItemExpanded(Parent));
	EXPECT_FALSE(Tree->GetItemsSource()->FindIndex(Child));
	ASSERT_TRUE(Tree->SetItemExpansion(Parent, true));
	Source.SetFilter("target");
	ASSERT_TRUE(Source.RequestTreeRefresh(*Tree));
	Root.Update();
	ASSERT_TRUE(Tree->SetItemExpansion(Parent, false));
	Source.SetFilter({});
	ASSERT_TRUE(Source.RequestTreeRefresh(*Tree));
	Root.Update();
	EXPECT_TRUE(Tree->IsItemExpanded(Parent));
	EXPECT_TRUE(Tree->GetItemsSource()->FindIndex(Child));
}

TEST(FWorldOutlinerHierarchyTests, ExpandAllPreservesIntentWhenALeafGainsChildren)
{
	using namespace Durin;
	using namespace Durin::LevelEditor;
	Tests::FActorEditorFixture Editor;
	auto* Level = Editor.GetWorld()->GetPersistentLevel();
	auto* A = Level->SpawnActor<AActor>("Parent");
	auto* B = Level->SpawnActor<AActor>("Child");
	ASSERT_TRUE(A && B);
	ASSERT_TRUE(A->AddInstanceComponent(DSceneComponent::StaticClass(), "RootA"));
	ASSERT_TRUE(B->AddInstanceComponent(DSceneComponent::StaticClass(), "RootB"));
	FWorldOutlinerHierarchy Source;
	Source.Refresh(Level);
	const FMonaListItemId Parent{Source.FindId(A)}, Child{Source.FindId(B)};
	auto Tree = std::make_shared<MTreeView>(20.f, nullptr, [](FMonaListItemId, std::shared_ptr<MWidget>) {
		return std::make_shared<MTableRowBase>();
	});
	FMonaWidgetRoot Root;
	Root.SetSurface({120, 100}, 1);
	Root.SetContent(Tree);
	Source.SetAllExpanded(true);
	ASSERT_TRUE(Source.RequestTreeRefresh(*Tree));
	Root.Update();
	EXPECT_FALSE(Tree->IsItemExpanded(Parent));
	ASSERT_TRUE(B->AttachToActor(A));
	Source.Refresh(Level);
	ASSERT_TRUE(Source.RequestTreeRefresh(*Tree));
	Root.Update();
	EXPECT_TRUE(Tree->IsItemExpanded(Parent));
	EXPECT_TRUE(Tree->GetItemsSource()->FindIndex(Child));
	Source.SetExpanded(Parent.Value, false);
	ASSERT_TRUE(Source.RequestTreeRefresh(*Tree));
	Root.Update();
	EXPECT_FALSE(Tree->GetItemsSource()->FindIndex(Child));
}

TEST(FSceneOutlinerDropTargetTests, ParseAndRevalidateWithoutATreeOrCachedApproval)
{
	using namespace Durin;
	using EResult = ESceneOutlinerDropCompatibility;
	struct FTarget final : ISceneOutlinerDropTarget
	{
		bool Allowed = true;
		mutable int Checks = 0, Commands = 0;
		auto ValidateDrop(const FPayload& Payload) const -> FValidation override
		{
			++Checks;
			EXPECT_TRUE(std::holds_alternative<std::vector<AActor*>>(Payload.Items));
			return {Allowed ? EResult::Compatible : EResult::ReadOnly};
		}
		auto OnDrop(const FPayload&, const FValidation&) const -> std::expected<void, std::string> override
		{
			++Commands;
			return std::unexpected("Edit interrupted");
		}
	} Target;
	Tests::FActorEditorFixture Editor;
	auto* Level = Editor.GetWorld()->GetCurrentLevel();
	ASSERT_TRUE(Level);
	auto* Actor = Level->SpawnActor<AActor>("Dragged");
	ASSERT_TRUE(Actor);
	const TObjectKey<DLevel> Key(Level);
	bool Current = true;
	FActorDragDropOp Operation(Key, {TObjectKey<AActor>(Actor)}, "Dragged", [&] { return Current; });
	EXPECT_EQ(Target.Drop(FMonaDragDropOperation{}).Result, EResult::Unsupported);
	EXPECT_EQ(Target.Drop(FActorDragDropOp(Key, {}, "")).Result, EResult::StaleSource);
	EXPECT_EQ(Target.Drop(FActorFolderDragDropOp(Key, {}, "")).Result, EResult::StaleSource);
	EXPECT_EQ(Target.Checks, 0);
	EXPECT_TRUE(Target.Preview(Operation).IsValid());
	EXPECT_EQ(Target.Commands, 0);
	Target.Allowed = false;
	const auto Denied = Target.Drop(Operation);
	EXPECT_EQ(Denied.Result, EResult::ReadOnly);
	EXPECT_EQ(Target.Checks, 2);
	EXPECT_EQ(Target.Commands, 0);
	Denied.UpdateDecorator(Operation);
	Operation.OnDragged({}, false);
	EXPECT_EQ(Operation.GetToolTip(), "The level is read-only");
	Denied.UpdateDecorator(Operation);
	Operation.SetToolTip("Accepted by parent");
	Operation.OnDragged({}, true);
	EXPECT_EQ(Operation.GetToolTip(), "Accepted by parent");
	Operation.OnDragged({}, false);
	EXPECT_EQ(Operation.GetToolTip(), "Dragged");
	Target.Allowed = true;
	const auto Failed = Target.Drop(Operation);
	EXPECT_EQ(Failed.Result, EResult::CommandFailed);
	EXPECT_EQ(Failed.GetText(), "Edit interrupted");
	Current = false;
	EXPECT_EQ(Target.Drop(Operation).Result, EResult::StaleSource);
	EXPECT_EQ(Target.Checks, 3);
	EXPECT_EQ(Target.Commands, 1);
}

TEST(FSceneOutlinerDropTargetTests, DeliveryRechecksAfterDetailsAndRejectsAnotherWorld)
{
	using namespace Durin;
	using namespace Durin::LevelEditor;
	Tests::FActorEditorFixture Editor;
	FLevelEditorContext Context;
	Context.EditorHost = Editor.GetEditor();
	Context.SynchronizeActiveWorld();
	auto* Level = Context.GetLevel();
	auto* A = Level->SpawnActor<AActor>("Child");
	auto* B = Level->SpawnActor<AActor>("Parent");
	ASSERT_TRUE(A && B);
	for (auto* Actor : {A, B}) ASSERT_TRUE(Actor->AddInstanceComponent(DSceneComponent::StaticClass(), "Root"));
	FWorldOutlinerHierarchy Hierarchy;
	Hierarchy.Refresh(Level);
	FActorHierarchyDropTarget Target(Context, TObjectKey<AActor>(B));
	auto& Selection = Context.GetMutableSelectionSet();
	Selection.SelectActor(A);
	FActorDragDropOp Drag(TObjectKey<DLevel>(Level), {TObjectKey<AActor>(A)}, "Child");
	ASSERT_TRUE(Target.Preview(Drag).IsValid());
	EXPECT_FALSE(Target.Deliver(Drag, Hierarchy, [&] {
		Selection.SelectActor(B);
		return true;
	}));
	EXPECT_FALSE(A->GetAttachParentActor());
	auto* Other = NewObject<DWorld>(GetTransientPackage(), "ForeignDragWorld");
	Other->InitWorld();
	auto* Foreign = Other->GetPersistentLevel()->SpawnActor<AActor>("Child");
	ASSERT_TRUE(Foreign);
	FActorDragDropOp WrongWorld(TObjectKey<DLevel>(Other->GetPersistentLevel()), {TObjectKey<AActor>(Foreign)}, "Child");
	EXPECT_EQ(Target.Preview(WrongWorld).Result, ESceneOutlinerDropCompatibility::WrongLevel);
	EXPECT_FALSE(Target.Deliver(WrongWorld, Hierarchy, {}));
	EXPECT_FALSE(Editor.GetTransactions()->CanUndo());
	Selection.SelectActor(A);
	ASSERT_TRUE(Target.Deliver(Drag, Hierarchy, {}));
	EXPECT_EQ(A->GetAttachParentActor(), B);
	EXPECT_TRUE(Hierarchy.GetModel().IsExpanded(Hierarchy.FindId(B)));
	ASSERT_TRUE(Editor.GetTransactions()->Undo());
	EXPECT_FALSE(A->GetAttachParentActor());
}

TEST(FSceneOutlinerDropTargetTests, HierarchyRejectsChangedSelectionAndRetiredLevel)
{
	using namespace Durin;
	using namespace Durin::LevelEditor;
	using EResult = ESceneOutlinerDropCompatibility;
	Tests::FActorEditorFixture Editor;
	FLevelEditorContext Context;
	Context.EditorHost = Editor.GetEditor();
	Context.SynchronizeActiveWorld();
	auto* Level = Context.GetLevel();
	ASSERT_TRUE(Level);
	auto* Child = Level->SpawnActor<AActor>("Child");
	auto* Parent = Level->SpawnActor<AActor>("Parent");
	ASSERT_TRUE(Child && Parent);
	ASSERT_TRUE(Child->AddInstanceComponent(DSceneComponent::StaticClass(), "ChildRoot"));
	ASSERT_TRUE(Parent->AddInstanceComponent(DSceneComponent::StaticClass(), "ParentRoot"));
	FActorDragDropOp Drag(TObjectKey<DLevel>(Level), {TObjectKey<AActor>(Child)}, "Child");
	FActorHierarchyDropTarget Target(Context, TObjectKey<AActor>(Parent));
	Context.GetMutableSelectionSet().SelectActor(Child);
	EXPECT_EQ(Target.Preview(Drag).Result, EResult::Attach);
	EXPECT_FALSE(Child->GetAttachParentActor());
	Context.GetMutableSelectionSet().SelectActor(Parent);
	EXPECT_EQ(Target.Drop(Drag).Result, EResult::SelectionChanged);
	Context.SynchronizeWorld(nullptr);
	EXPECT_EQ(Target.Drop(Drag).Result, EResult::WrongLevel);
	EXPECT_FALSE(Child->GetAttachParentActor());
}

TEST(FWorldOutlinerTreeDragDropTests, IndependentViewsResolveTypedPayloadsAndOwnTheirDropPolicy)
{
	using namespace Durin;
	using namespace Durin::LevelEditor;
	using FBinding = FWorldOutlinerTreeDragDrop;
	struct FInspectRow final : MTableRowBase
	{
		std::shared_ptr<FMonaDragDropOperation> Received;
		auto OnDragEnter(const FMonaDragDropEvent& Event) -> void override { Received = Event.Operation; }
	};
	Tests::FActorEditorFixture Editor;
	FLevelEditorContext Context;
	Context.EditorHost = Editor.GetEditor();
	Context.SynchronizeActiveWorld();
	auto* Level = Context.GetLevel();
	ASSERT_TRUE(Level);
	auto* Child = Level->SpawnActor<AActor>("Child");
	auto* Parent = Level->SpawnActor<AActor>("Parent");
	ASSERT_TRUE(Child && Parent);
	ASSERT_TRUE(Child->AddInstanceComponent(DSceneComponent::StaticClass(), "ChildRoot"));
	ASSERT_TRUE(Parent->AddInstanceComponent(DSceneComponent::StaticClass(), "ParentRoot"));
	const auto Folder = Context.GetActorEditor()->CreateActorFolder(*Level, {}, {}, {false});
	ASSERT_TRUE(Folder.IsValid());

	FWorldOutlinerHierarchy From, To;
	From.Refresh(Level);
	To.Refresh(Level);
	auto MakeTree = [] {
		return std::make_shared<MTreeView>(20.f, nullptr, [](FMonaListItemId, std::shared_ptr<MWidget>) {
			return std::make_shared<FInspectRow>();
		});
	};
	auto Source = MakeTree(), Target = MakeTree();
	auto Input = FWorldOutlinerTreeSelection::Bind(*Source, Context, From);
	auto Origin = FBinding::Bind(*Source, Context, From, FBinding::EAccess::SourceOnly);
	auto Receiver = FBinding::Bind(*Target, Context, To, FBinding::EAccess::SourceOnly);
	FMonaDragDropSession Session;
	FMonaWidgetRoot Left(Session), Right(Session);
	Left.SetSurface({180, 160}, 1);
	Right.SetSurface({180, 160}, 1);
	Left.SetContent(Source);
	Right.SetContent(Target);
	ASSERT_TRUE(From.RequestTreeRefresh(*Source));
	ASSERT_TRUE(To.RequestTreeRefresh(*Target));
	Left.Update();
	Right.Update();
	ASSERT_NE(Source->GetTreeItemsSource(), Target->GetTreeItemsSource());
	auto Position = [](const MTreeView& Tree, uint64 Item) {
		return FVector2f{10.f, 10.f + 20.f * Tree.GetItemsSource()->FindIndex({Item}).value()};
	};
	const auto Destination = Position(*Target, To.FindId(Parent));
	auto Row = std::dynamic_pointer_cast<FInspectRow>(Target->GetVisibleRow(FMonaListItemId{To.FindId(Parent)}));
	ASSERT_TRUE(Row);
	auto Send = [&](uint64 Id) {
		Row->Received.reset();
		ASSERT_TRUE(Left.Dispatch({EMonaInput::Down, Position(*Source, Id)}));
		ASSERT_TRUE(Left.Dispatch({EMonaInput::Move, {190, 10}}));
		ASSERT_TRUE(Left.TransferDragTo(Right, {EMonaInput::Move, {190, 10}}));
		ASSERT_TRUE(Right.Dispatch({EMonaInput::Move, Destination}));
		ASSERT_TRUE(Row->Received);
	};
	Send(From.FindFolderId(Folder));
	auto FolderOp = std::dynamic_pointer_cast<FActorFolderDragDropOp>(Row->Received);
	ASSERT_TRUE(FolderOp);
	EXPECT_EQ(FolderOp->Folder, Folder);
	EXPECT_EQ(FolderOp->Level, From.GetLevelKey());
	EXPECT_FALSE(Row->GetItemDropZone());
	Right.CancelDragDrop();

	Send(From.FindId(Child));
	auto ActorOp = std::dynamic_pointer_cast<FActorDragDropOp>(Row->Received);
	ASSERT_TRUE(ActorOp);
	ASSERT_EQ(ActorOp->Actors.size(), 1u);
	EXPECT_EQ(ActorOp->Actors.front().ResolveObjectPtr(), Child);
	EXPECT_EQ(ActorOp->GetToolTip(), Child->GetActorLabel());
	EXPECT_FALSE(Row->GetItemDropZone());
	Right.Dispatch({EMonaInput::Up, Destination});
	EXPECT_FALSE(Child->GetAttachParentActor());

	Receiver = FBinding::Bind(*Target, Context, To);
	Send(From.FindId(Child));
	EXPECT_EQ(Row->GetItemDropZone(), EMonaItemDropZone::OntoItem);
	auto Preview = std::dynamic_pointer_cast<FActorDragDropOp>(Row->Received);
	ASSERT_TRUE(Preview);
	EXPECT_EQ(Preview->GetToolTip(), "Attach to Parent · Keep World");
	Receiver->AttachmentRule = EAttachmentTransformRule::KeepRelative;
	Right.Dispatch({EMonaInput::Move, {190, 10}});
	EXPECT_EQ(Preview->GetToolTip(), Child->GetActorLabel());
	Right.Dispatch({EMonaInput::Move, Destination});
	EXPECT_EQ(Preview->GetToolTip(), "Attach to Parent · Keep Relative");
	Origin.reset();
	Right.Dispatch({EMonaInput::Up, Destination});
	EXPECT_FALSE(Child->GetAttachParentActor());
	Origin = FBinding::Bind(*Source, Context, From, FBinding::EAccess::SourceOnly);
	Send(From.FindId(Child));
	Right.Dispatch({EMonaInput::Up, Destination});
	EXPECT_EQ(Child->GetAttachParentActor(), Parent);
	ASSERT_TRUE(Editor.GetTransactions()->Undo());
	EXPECT_FALSE(Child->GetAttachParentActor());
}

TEST(FWorldOutlinerTreeDragDropTests, CommitsCapturedActorsThroughEditorAndWaitsForPublication)
{
	using namespace Durin;
	using namespace Durin::LevelEditor;
	Tests::FActorEditorFixture Editor;
	FLevelEditorContext Context;
	Context.EditorHost = Editor.GetEditor();
	Context.SynchronizeActiveWorld();
	auto* Level = Context.GetLevel();
	ASSERT_TRUE(Level);
	auto* A = Level->SpawnActor<AActor>("Alpha");
	auto* B = Level->SpawnActor<AActor>("Bravo");
	auto* C = Level->SpawnActor<AActor>("Charlie");
	ASSERT_TRUE(A && B && C);
	ASSERT_TRUE(A->AddInstanceComponent(DSceneComponent::StaticClass(), "RootA"));
	ASSERT_TRUE(B->AddInstanceComponent(DSceneComponent::StaticClass(), "RootB"));
	ASSERT_TRUE(C->AddInstanceComponent(DSceneComponent::StaticClass(), "RootC"));
	const std::array Hidden{B};
	const auto Folder = Context.GetActorEditor()->CreateActorFolder(*Level, {}, Hidden, {false});
	ASSERT_TRUE(Folder.IsValid());
	FWorldOutlinerHierarchy Source;
	Source.Refresh(Level);
	Source.SetExpanded(Folder, false);
	auto Tree = std::make_shared<MTreeView>(20.f, nullptr, [](FMonaListItemId, std::shared_ptr<MWidget>) {
		return std::make_shared<MTableRowBase>();
	});
	auto Input = FWorldOutlinerTreeSelection::Bind(*Tree, Context, Source);
	ASSERT_TRUE(Input);
	auto Binding = FWorldOutlinerTreeDragDrop::Bind(*Tree, Context, Source);
	FMonaWidgetRoot Root;
	Root.SetSurface({120, 200}, 1);
	Root.SetContent(Tree);
	ASSERT_TRUE(Source.RequestTreeRefresh(*Tree));
	Root.Update();
	auto Before = Tree->GetTreeItemsSource();
	const FMonaListItemId First{Source.FindId(A)}, Target{Source.FindId(C)};
	const auto LevelId = Before->GetRoots().front();
	auto Position = [&](FMonaListItemId Id) {
		return FVector2f{10.f, 10.f + 20.f * Tree->GetItemsSource()->FindIndex(Id).value()};
	};
	auto Start = [&](FMonaListItemId From, FMonaListItemId To) {
		EXPECT_TRUE(Root.Dispatch({EMonaInput::Down, Position(From)}));
		EXPECT_TRUE(Root.Dispatch({EMonaInput::Move, Position(To)}));
		EXPECT_TRUE(Root.IsDragDropping());
	};
	auto& Selection = Context.GetMutableSelectionSet();
	const std::vector Actors{A, B};
	Selection.SetSelectedActors(Actors, A);
	Input->Synchronize(*Tree);
	ASSERT_EQ(Tree->GetSelectedItems().size(), 1u);
	Start(First, Target);
	EXPECT_EQ(Selection.GetSelectedActors().size(), 2u);
	EXPECT_FALSE(A->GetAttachParentActor());
	Selection.SelectActor(C);
	Root.Dispatch({EMonaInput::Up, Position(Target)});
	EXPECT_FALSE(A->GetAttachParentActor());
	Selection.SetSelectedActors(Actors, A);
	Input->Synchronize(*Tree);
	ASSERT_EQ(Tree->GetSelectedItems().size(), 1u);
	Start(First, Target);
	EXPECT_EQ(Selection.GetSelectedActors().size(), 2u);
	ASSERT_TRUE(A->SetActorLabel("Alpha changed"));
	Root.Dispatch({EMonaInput::Up, Position(Target)});
	EXPECT_FALSE(A->GetAttachParentActor());
	Source.Refresh(Level);
	ASSERT_TRUE(Source.RequestTreeRefresh(*Tree));
	Root.Update();
	Before = Tree->GetTreeItemsSource();
	Start(First, Target);
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Up, Position(Target)}));
	EXPECT_EQ(A->GetAttachParentActor(), C);
	EXPECT_EQ(B->GetAttachParentActor(), C);
	EXPECT_EQ(Tree->GetTreeItemsSource(), Before);
	EXPECT_EQ(Before->GetInfo(First)->Parent, LevelId);
	EXPECT_FALSE(Source.IsCurrent(Before));
	Source.Refresh(Level);
	ASSERT_TRUE(Source.RequestTreeRefresh(*Tree));
	Root.Update();
	EXPECT_EQ(Tree->GetTreeItemsSource()->GetInfo(First)->Parent, Target);
	ASSERT_TRUE(Editor.GetTransactions()->Undo());
	EXPECT_FALSE(A->GetAttachParentActor());
	EXPECT_FALSE(B->GetAttachParentActor());
	ASSERT_TRUE(Editor.GetTransactions()->Redo());
	EXPECT_EQ(A->GetAttachParentActor(), C);
	EXPECT_EQ(B->GetAttachParentActor(), C);
}

TEST(FWorldOutlinerTreeDragDropTests, FolderRowsDragWithoutActorSelectionAndRejectCycles)
{
	using namespace Durin;
	using namespace Durin::LevelEditor;
	Tests::FActorEditorFixture Editor;
	FLevelEditorContext Context;
	Context.EditorHost = Editor.GetEditor();
	Context.SynchronizeActiveWorld();
	auto* Level = Context.GetLevel();
	ASSERT_TRUE(Level);
	auto* Actor = Level->SpawnActor<AActor>("Member");
	ASSERT_TRUE(Actor);
	const std::array Members{Actor};
	auto* Commands = Context.GetActorEditor();
	const auto Outer = Commands->CreateActorFolder(*Level, {}, {}, {false});
	const auto Inner = Commands->CreateActorFolder(*Level, Outer, Members, {false});
	ASSERT_TRUE(Outer.IsValid() && Inner.IsValid());
	FWorldOutlinerHierarchy Source;
	Source.Refresh(Level);
	auto Tree = std::make_shared<MTreeView>(20.f, nullptr, [](FMonaListItemId, std::shared_ptr<MWidget>) {
		return std::make_shared<MTableRowBase>();
	});
	auto Input = FWorldOutlinerTreeSelection::Bind(*Tree, Context, Source);
	ASSERT_TRUE(Input);
	auto Binding = FWorldOutlinerTreeDragDrop::Bind(*Tree, Context, Source);
	FMonaWidgetRoot Root;
	Root.SetSurface({120, 200}, 1);
	Root.SetContent(Tree);
	ASSERT_TRUE(Source.RequestTreeRefresh(*Tree));
	Root.Update();
	auto Items = Tree->GetTreeItemsSource();
	const auto InnerId = Items->GetInfo({Source.FindId(Actor)})->Parent;
	const auto OuterId = Items->GetInfo(InnerId)->Parent;
	const auto LevelId = Items->GetRoots().front();
	auto Position = [&](FMonaListItemId Id) {
		return FVector2f{10.f, 10.f + 20.f * Tree->GetItemsSource()->FindIndex(Id).value()};
	};
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Down, Position(OuterId)}));
	Root.Dispatch({EMonaInput::Move, Position(InnerId)});
	ASSERT_TRUE(Root.IsDragDropping());
	Root.Dispatch({EMonaInput::Up, Position(InnerId)});
	EXPECT_TRUE(Source.IsCurrent(Items));
	auto Drop = [&](FMonaListItemId From, FMonaListItemId To, bool Allowed) {
		ASSERT_TRUE(Root.Dispatch({EMonaInput::Down, Position(From)}));
		Root.Dispatch({EMonaInput::Move, Position(To)});
		ASSERT_TRUE(Root.IsDragDropping());
		auto Row = std::dynamic_pointer_cast<MTableRowBase>(Tree->GetVisibleRow(To));
		ASSERT_TRUE(Row);
		EXPECT_EQ(Row->GetItemDropZone().has_value(), Allowed);
		Root.Dispatch({EMonaInput::Up, Position(To)});
	};
	// Both default names are unique in their own parent, but would collide at the root.
	Drop(InnerId, LevelId, false);
	ASSERT_TRUE(Source.IsCurrent(Items));
	ASSERT_TRUE(Commands->RenameActorFolder(*Level, Inner, "Nested", {false}));
	auto Publish = [&] {
		Source.Refresh(Level);
		ASSERT_TRUE(Source.RequestTreeRefresh(*Tree));
		Root.Update();
		Items = Tree->GetTreeItemsSource();
		Input->Synchronize(*Tree);
	};
	Publish();
	Drop(InnerId, LevelId, true);
	EXPECT_TRUE(Context.GetSelectedActors().empty());
	ASSERT_FALSE(Source.IsCurrent(Items));
	Publish();
	ASSERT_TRUE(Items->GetInfo(InnerId));
	EXPECT_EQ(Items->GetInfo(InnerId)->Parent, LevelId);
	ASSERT_TRUE(Editor.GetTransactions()->Undo());
	Publish();
	ASSERT_TRUE(Items->GetInfo(InnerId));
	EXPECT_EQ(Items->GetInfo(InnerId)->Parent, OuterId);

	Context.GetMutableSelectionSet().SelectActor(Actor);
	const FMonaListItemId MemberId{Source.FindId(Actor)};
	Drop(MemberId, OuterId, true);
	ASSERT_EQ(Actor->GetFolderId(), Outer);
	Publish();
	Drop(MemberId, LevelId, true);
	EXPECT_FALSE(Actor->GetFolderId().IsValid());
}

TEST(FWorldOutlinerTreeSelectionTests, RoutesPointerKeyboardAndExpansionWithoutSelectionFeedback)
{
	using namespace Durin;
	using namespace Durin::LevelEditor;
	using FId = FMonaListItemId;
	using EMod = EKeyModFlags;
	Tests::FActorEditorFixture Editor;
	FLevelEditorContext Context;
	Context.EditorHost = Editor.GetEditor();
	Context.SynchronizeActiveWorld();
	auto* Level = Context.GetLevel();
	ASSERT_TRUE(Level);
	auto* A = Level->SpawnActor<AActor>("Alpha");
	auto* B = Level->SpawnActor<AActor>("Bravo");
	auto* C = Level->SpawnActor<AActor>("Charlie");
	ASSERT_TRUE(A && B && C);
	const std::array Members{A};
	const auto Folder = Context.GetActorEditor()->CreateActorFolder(*Level, {}, Members, {false});
	ASSERT_TRUE(Folder.IsValid());
	FWorldOutlinerHierarchy Source;
	Source.Refresh(Level);
	auto Tree = std::make_shared<MTreeView>(20.f, nullptr, [](FId, std::shared_ptr<MWidget>) {
		auto Row = std::make_shared<MTableRowBase>();
		Row->SetContent(std::make_shared<MTreeExpander>());
		return Row;
	});
	FMonaWidgetRoot Root;
	Root.SetSurface({180, 200}, 1);
	Root.SetContent(Tree);
	auto Bridge = FWorldOutlinerTreeSelection::Bind(*Tree, Context, Source);
	ASSERT_TRUE(Bridge);
	auto Publish = [&] {
		ASSERT_TRUE(Source.RequestTreeRefresh(*Tree));
		Root.Update();
		Bridge->Synchronize(*Tree);
	};
	Publish();
	const FId LevelId = Source.GetTreeSource()->GetRoots().front();
	const FId FolderId{Source.FindFolderId(Folder)}, First{Source.FindId(A)}, Second{Source.FindId(B)}, Third{Source.FindId(C)};
	auto& Selection = Context.GetMutableSelectionSet();
	int Events = 0;
	auto Handle = Selection.OnActorSelectionApplied.AddLambda([&](AActor*) { ++Events; });
	auto Position = [&](FId Id, float X = 100.f) {
		return FVector2f{X, 10.f + 20.f * Tree->GetItemsSource()->FindIndex(Id).value()};
	};
	auto Click = [&](FVector2f At, EMod Mods = EMod::None) {
		ASSERT_TRUE(Root.Dispatch({.Type = EMonaInput::Down, .Position = At, .Mods = Mods}));
		Root.Dispatch({.Type = EMonaInput::Up, .Position = At, .Mods = Mods});
		Root.Update();
	};
	auto Highlighted = [&](FId Id) {
		auto Row = std::dynamic_pointer_cast<MTableRowBase>(Tree->GetVisibleRow(Id));
		return Row && Row->IsItemSelected();
	};
	Click(Position(First));
	EXPECT_EQ(Selection.GetPrimarySelectedActor(), A);
	EXPECT_EQ(Events, 1);
	Click(Position(FolderId, 24.f));
	EXPECT_FALSE(Tree->IsItemExpanded(FolderId));
	EXPECT_TRUE(Selection.IsActorSelected(A));
	EXPECT_TRUE(Tree->GetSelectedItems().empty());
	Click(Position(FolderId, 24.f));
	EXPECT_TRUE(Highlighted(First));
	EXPECT_EQ(Events, 1);
	Click(Position(Third), EMod::Control);
	Click(Position(Third), EMod::Control);
	EXPECT_FALSE(Selection.IsActorSelected(C));
	Click(Position(Second), EMod::Control | EMod::Shift);
	EXPECT_EQ(Events, 4);
	EXPECT_TRUE(Selection.IsActorSelected(A));
	EXPECT_TRUE(Selection.IsActorSelected(B));
	EXPECT_TRUE(Selection.IsActorSelected(C));
	EXPECT_EQ(Selection.GetPrimarySelectedActor(), B);

	ASSERT_TRUE(Root.Dispatch({EMonaInput::Down, Position(Second)}));
	EXPECT_EQ(Events, 4);
	Root.Dispatch({EMonaInput::Up, Position(Second)});
	EXPECT_EQ(Events, 5);
	EXPECT_EQ(Selection.GetSelectedActors().size(), 1u);
	ASSERT_TRUE(Root.Dispatch({.Type = EMonaInput::KeyDown, .Key = EKey::Down}));
	EXPECT_EQ(Selection.GetPrimarySelectedActor(), C);
	ASSERT_TRUE(Root.Dispatch({.Type = EMonaInput::KeyDown, .Key = EKey::A, .Mods = EMod::Control}));
	EXPECT_EQ(Selection.GetSelectedActors().size(), 3u);
	EXPECT_EQ(Events, 7);
	ASSERT_TRUE(Root.Dispatch({.Type = EMonaInput::KeyDown, .Key = EKey::Up, .Mods = EMod::Control}));
	EXPECT_EQ(Tree->GetSelection().GetSelectorItem(), Second);
	EXPECT_EQ(Selection.GetSelectedActors().size(), 3u);
	EXPECT_EQ(Events, 7);

	Click(Position(FolderId));
	EXPECT_TRUE(Highlighted(FolderId));
	EXPECT_TRUE(Tree->GetSelectedItems().empty());
	EXPECT_TRUE(Selection.GetSelectedActors().empty());
	Click(Position(LevelId));
	EXPECT_FALSE(Highlighted(FolderId));
	EXPECT_TRUE(Highlighted(LevelId));
	Click({100, 160});
	EXPECT_FALSE(Highlighted(LevelId));
	EXPECT_EQ(Events, 10);
	Click(Position(FolderId));
	Selection.SelectActor(C);
	Bridge->Synchronize(*Tree);
	EXPECT_FALSE(Highlighted(FolderId));
	EXPECT_TRUE(Highlighted(Third));
	EXPECT_EQ(Events, 12);

	Source.SetFilter("Alpha");
	Publish();
	Click(Position(FolderId, 24.f));
	EXPECT_TRUE(Tree->IsItemExpanded(FolderId));
	EXPECT_EQ(Events, 12);
	EXPECT_TRUE(Selection.IsActorSelected(C));
	Bridge.reset();
	Click(Position(First));
	EXPECT_EQ(Events, 12);
	Selection.OnActorSelectionApplied.Remove(Handle);
}

TEST(FWorldOutlinerTreeSelectionTests, ProjectsEditorSelectionWithoutFeedingRefreshBack)
{
	using namespace Durin;
	using namespace Durin::LevelEditor;
	using EGesture = FWorldOutlinerTreeSelection::EGesture;
	auto* World = NewObject<DWorld>(GetTransientPackage(), "OutlinerSelectionWorld");
	World->InitWorld();
	auto* Level = World->GetPersistentLevel();
	auto* A = Level->SpawnActor<AActor>("First");
	auto* B = Level->SpawnActor<AActor>("Second");
	auto* C = Level->SpawnActor<AActor>("Third");
	ASSERT_TRUE(A && B && C);
	FLevelEditorContext Context;
	Context.SynchronizeWorld(World);
	auto& Selection = Context.GetMutableSelectionSet();
	FWorldOutlinerHierarchy Source;
	Source.Refresh(Level);
	FWorldOutlinerTreeSelection Bridge(Selection, Source);
	const FMonaListItemId First{Source.FindId(A)}, Second{Source.FindId(B)}, Third{Source.FindId(C)};
	ASSERT_TRUE(A->AddInstanceComponent(DSceneComponent::StaticClass(), "RootA"));
	ASSERT_TRUE(B->AddInstanceComponent(DSceneComponent::StaticClass(), "RootB"));
	ASSERT_TRUE(B->AttachToActor(A));
	ASSERT_EQ(Source.Refresh(Level), FWorldOutlinerHierarchy::ERefresh::Incremental);
	const auto Snapshot = Source.GetTreeSource();
	ASSERT_TRUE(Snapshot);
	ASSERT_EQ(Snapshot->GetRoots().size(), 1u);
	ASSERT_TRUE(Snapshot->IsBound());
	ASSERT_TRUE(Snapshot->GetInfo(Second));
	EXPECT_EQ(Snapshot->GetInfo(Second)->Parent, First);
	auto Tree = std::make_shared<MTreeView>(20.f, Snapshot,
		[](FMonaListItemId, std::shared_ptr<MWidget> Row) { return Row; });
	Tree->SetSelectionMode(EMonaSelectionMode::Multi);
	int Events = 0;
	auto Handle = Selection.OnActorSelectionApplied.AddLambda([&](AActor*) { ++Events; });
	Tree->SetOnSelectionChanged([&](const auto&, EMonaSelectInfo Info) {
		if (Info == EMonaSelectInfo::Direct) EXPECT_FALSE(Bridge.Apply(*Tree, EGesture::Clear));
	});
	Selection.SelectActor(B);
	Bridge.Synchronize(*Tree);
	EXPECT_TRUE(Tree->IsItemExpanded(First));
	EXPECT_TRUE(Tree->GetSelection().IsSelected(Second));
	Tree->SetItemExpansion(First, false);
	Bridge.Synchronize(*Tree);
	EXPECT_FALSE(Tree->IsItemExpanded(First));
	EXPECT_EQ(Selection.GetPrimarySelectedActor(), B);
	EXPECT_EQ(Tree->GetSelection().GetSelectedCount(), 0);
	EXPECT_FALSE(Bridge.Apply(*Tree, EGesture::Replace, Second));
	Tree->SetItemExpansion(First, true);
	Bridge.Synchronize(*Tree);
	EXPECT_TRUE(Tree->GetSelection().IsSelected(Second));
	EXPECT_EQ(Events, 1);
	EXPECT_EQ(Source.Refresh(Level), FWorldOutlinerHierarchy::ERefresh::None);
	EXPECT_EQ(Source.GetTreeSource(), Snapshot);
	Source.SetFilter("Third");
	EXPECT_FALSE(Bridge.Apply(*Tree, EGesture::Clear));
	ASSERT_TRUE(Tree->RefreshTree(Source.GetTreeSource()));
	Bridge.Synchronize(*Tree);
	EXPECT_EQ(Selection.GetPrimarySelectedActor(), B);
	EXPECT_EQ(Tree->GetSelection().GetSelectedCount(), 0);
	Source.SetFilter({});
	ASSERT_TRUE(Tree->RefreshTree(Source.GetTreeSource()));
	Tree->SetItemExpansion(First, true);
	Bridge.Synchronize(*Tree);
	EXPECT_TRUE(Tree->GetSelection().IsSelected(Second));
	Bridge.Apply(*Tree, EGesture::Toggle, Second);
	Bridge.Apply(*Tree, EGesture::Range, Third);
	Bridge.Synchronize(*Tree);
	EXPECT_EQ(Events, 3);
	EXPECT_EQ(Selection.GetPrimarySelectedActor(), C);
	EXPECT_TRUE(Selection.IsActorSelected(B));
	EXPECT_FALSE(Selection.IsActorSelected(A));
	Tree->SetItemExpansion(First, false);
	Bridge.Apply(*Tree, EGesture::SelectAll);
	EXPECT_EQ(Selection.GetSelectedActors().size(), 2u);
	EXPECT_FALSE(Selection.IsActorSelected(B));
	Selection.SetSelectedActors({C, A, C, nullptr}, A);
	EXPECT_EQ(Selection.GetSelectedActors().size(), 2u);
	EXPECT_EQ(Selection.GetSelectedActors().front().Get(), C);
	ASSERT_TRUE(Level->RemoveActor(A));
	EXPECT_FALSE(Bridge.Apply(*Tree, EGesture::SelectAll));
	Context.SynchronizeWorld(World);
	Source.Refresh(Level);
	ASSERT_TRUE(Tree->RefreshTree(Source.GetTreeSource()));
	Bridge.Synchronize(*Tree);
	EXPECT_EQ(Tree->GetSelection().GetSelectedCount(), 1);
	EXPECT_TRUE(Tree->GetSelection().IsSelected(Third));
	EXPECT_FALSE(Bridge.Apply(*Tree, EGesture::Replace, First));
	EXPECT_EQ(Events, 5);
	Selection.OnActorSelectionApplied.Remove(Handle);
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
	FMonaInputBindingManager Registry;
	FPlayWorldBindings Play(Registry);
	FPlayWorldCommands Commands(EditorHost, Play, [&](FPlayRequest& Request)
	{
		++PrepareCalls;
		LastRequest = Request;
		Request.SourceLevel = Level;
		Request.CameraLocation = {-5.0, -5.0, 3.0};
		Request.CameraTarget = {0.0, 0.0, 0.0};
		return bAllowStart;
	}, [](std::string Error) { ADD_FAILURE() << Error; });
	const auto Workspace = std::make_shared<FMonaUICommandList>();
	Commands.Bind(Workspace);
	Commands.GetOptions().StartLocation = EPlayStartLocation::EditorCamera;
	Commands.GetOptions().bSimulatePhysics = false;

	auto Window = std::make_shared<MWindow>();
	Window->SetCommandSource([Workspace] { return Workspace; });
	auto Input = std::make_shared<MEditableText>("Camera", MEditableText::FCommit{});
	ASSERT_TRUE(Window->SetContent(Input));
	FMonaWidgetRoot Root;
	ASSERT_TRUE(Root.SetSurface({640, 480}, 1));
	ASSERT_TRUE(Root.SetContent(Window));
	Root.Update();
	auto Press = [&](EKey Key, EKeyModFlags Mods = {}) {
		Root.Dispatch({.Type = EMonaInput::KeyDown, .Key = Key, .Mods = Mods});
	};

	EXPECT_FALSE(Commands.Start());
	EXPECT_TRUE(Commands.CanInvoke(&FPlayWorldBindings::Toggle));
	EXPECT_FALSE(Commands.CanInvoke(&FPlayWorldBindings::Step));
	ASSERT_TRUE(Registry.SetActiveChord(Play.Toggle, {EKey::A, EKeyModFlags::Control}));
	ASSERT_TRUE(Root.SetFocus(Input));
	Press(EKey::A, EKeyModFlags::Control);
	EXPECT_EQ(PrepareCalls, 1);
	ASSERT_TRUE(Root.SetFocus(nullptr));
	ASSERT_TRUE(Registry.SetActiveChord(Play.Toggle, {EKey::F8}));
	Press(EKey::F5);
	EXPECT_EQ(PrepareCalls, 1);
	Press(EKey::F8);
	ASSERT_TRUE(Registry.SetActiveChord(Play.Toggle, Play.Toggle->DefaultChord));
	EXPECT_EQ(PrepareCalls, 2);
	EXPECT_FALSE(EditorHost.IsPlaying());
	Press(EKey::F5, EKeyModFlags::Control);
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

	Press(EKey::F5);
	ASSERT_TRUE(EditorHost.IsPlaying());
	EXPECT_EQ(PrepareCalls, 5);
	EXPECT_FALSE(Commands.Invoke(&FPlayWorldBindings::Step));
	EXPECT_TRUE(Commands.Invoke(&FPlayWorldBindings::Pause));
	EXPECT_TRUE(EditorHost.IsPlaySessionPaused());
	EXPECT_TRUE(Commands.CanInvoke(&FPlayWorldBindings::Step));
	EXPECT_TRUE(Commands.Invoke(&FPlayWorldBindings::Pause));
	EXPECT_FALSE(EditorHost.IsPlaySessionPaused());
	EXPECT_EQ(LastRequest.StartLocation, EPlayStartLocation::EditorCamera);
	EXPECT_EQ(LastRequest.Destination, EPlayDestination::EmbeddedViewport);
	EXPECT_FALSE(Commands.IsRuntimePhysicsEnabled());

	auto* PlayWorld = EditorHost.GetPlayWorld();
	ASSERT_NE(PlayWorld, nullptr);
	int TimerCalls = 0;
	PlayWorld->GetTimerManager().SetTimer(0.1, [&] { ++TimerCalls; }, 0.1);
	const FWorldTickContext Tick{.DeltaSeconds = 0.11f};
	Press(EKey::F6);
	ASSERT_TRUE(EditorHost.IsPlaySessionPaused());
	PlayWorld->Tick(Tick);
	EXPECT_EQ(TimerCalls, 0);
	Press(EKey::F7);
	PlayWorld->Tick(Tick);
	EXPECT_EQ(TimerCalls, 1);
	PlayWorld->Tick(Tick);
	EXPECT_EQ(TimerCalls, 1);
	EXPECT_TRUE(EditorHost.IsPlaySessionPaused());
	Press(EKey::F6);
	EXPECT_FALSE(EditorHost.IsPlaySessionPaused());
	Press(EKey::F5);
	EXPECT_TRUE(EditorHost.IsPlaying());
	EditorHost.Tick(0.0f, false);
	EXPECT_FALSE(EditorHost.IsPlaying());
}
