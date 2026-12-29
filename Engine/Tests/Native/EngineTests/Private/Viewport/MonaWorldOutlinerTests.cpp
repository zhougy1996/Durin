#include "Panels/MonaWorldOutliner.h"
#include "MonaPublicationChecks.h"
#include "Panels/WorldOutlinerPresentation.h"
#include "Actors/CameraActor.h"
#include "Components/SceneComponent.h"
#include "Workspace/LevelEditorCommands.h"

#include "Application/MonaApplication.h"
#include "Rendering/MonaNullRenderer.h"
#include "ApplicationCoreGlobals.h"
#include "CoreGlobals.h"
#include "DObject/Package.h"
#include "DObject/DObjectGlobals.h"
#include "DObject/StrongObjectPtr.h"
#include "Misc/MountPathTestSupport.h"
#include "NativeTestSupport.h"
#include "Actors/EditorActorSubsystem.h"
#include "Editor/EditorEngine.h"
#include "Editor/EditorHistoryCommands.h"
#include "Rendering/MonaSurfaceSubmission.h"
#include "Editor/EditorActorSubsystemTestSupport.h"
#include "Engine/Actor.h"
#include "Engine/Level.h"
#include "Engine/World.h"
#include "Styling/MonaBrush.h"
#include "Widgets/MControls.h"
#include "Widgets/MonaWidgetRoot.h"
#include "Widgets/MTreeView.h"
#include "Widgets/MWindow.h"
#include "Workspace/LevelEditorContext.h"

#include <gtest/gtest.h>

namespace Durin::LevelEditor
{
	namespace
	{
		class FMonaWorldOutlinerTests : public testing::Test
		{
		protected:
			// Use the same persistent font backend and glyph atlas as native retained windows.
			std::shared_ptr<FGenericApplication> Previous = GApp;
			bool OwnsApplication = false;
			bool PreviousExit = GIsRequestingExit;
			Tests::FActorEditorFixture Editor;
			FLevelEditorContext Context;
			FMonaWidgetRoot Root;
			const AActor* Focused = nullptr;
			bool Allow = true;
			std::string LevelRename;
			std::shared_ptr<FLevelEditorCommands> Commands = std::make_shared<FLevelEditorCommands>(Context,
				[this](const AActor* Actor) { Focused = Actor; }, [this] { return Allow; },
				[this](std::string_view Name) {
					LevelRename = Name;
					return Name == "Blocked" ? std::string("Level is busy.") : std::string{};
				});
			std::shared_ptr<FMonaWorldOutliner> Panel = std::make_shared<FMonaWorldOutliner>(Context,
				[this] { return Allow; }, Commands);

			auto SetUp() -> void override
			{
				ASSERT_FALSE(Mona::FMonaApplication::IsInitialized());
				Mona::FMonaApplication::Create();
				OwnsApplication = true;
				Context.EditorHost = Editor.GetEditor();
				Context.SynchronizeActiveWorld();
				ASSERT_TRUE(Root.SetSurface({480, 360}, 1));
			}

			auto TearDown() -> void override
			{
				Root.SetContent(nullptr);
				Panel->Close();
				if (!OwnsApplication) return;
				Mona::FMonaApplication::Shutdown();
				GApp = std::move(Previous);
				GIsRequestingExit = PreviousExit;
			}

			auto MountOutliner() -> void
			{
				ASSERT_TRUE(Root.SetContent(Panel->Content()));
				ASSERT_TRUE(Panel->GetTree());
				Panel->GetTree()->RequestFocus();
			}

			auto Tick() -> void
			{
				Root.TickWidgets();
				Root.Update();
				Root.TickWidgets();
				Root.Update();
			}

			auto FindLabel(std::string_view Text) -> std::optional<FVector2f>
			{
				for (float Y = 6; Y < 360; Y += 8)
					for (float X = 6; X < 480; X += 16)
						if (auto Label = std::dynamic_pointer_cast<MLabel>(Root.Pick({X, Y})); Label && Label->GetText() == Text)
							return FVector2f{X, Y};
				return {};
			}

			auto FindClearFilter() -> std::optional<FVector2f>
			{
				const auto Bounds = Panel->GetSearch()->GetArrangedGeometry().Bounds;
				for (float X = Bounds.Max.x; X < Bounds.Max.x + 36; X += 2)
				{
					const FVector2f Point{X, (Bounds.Min.y + Bounds.Max.y) / 2};
					for (auto Hit = Root.Pick(Point); Hit; Hit = Hit->GetParent())
						if (Hit->GetName() == FName("Clear filter")) return Point;
				}
				return {};
			}

			auto Click(FVector2f Point) -> void
			{
				ASSERT_TRUE(Root.Dispatch({EMonaInput::Down, Point}));
				Root.Dispatch({EMonaInput::Up, Point});
			}

			auto StartDrag(std::string_view From, std::string_view To, FVector2f& End, bool Accepted = true) -> void
			{
				auto Start = FindLabel(From);
				auto Target = FindLabel(To);
				ASSERT_TRUE(Start) << From;
				ASSERT_TRUE(Target) << To;
				auto Widget = Root.Pick(*Target);
				while (Widget && !std::dynamic_pointer_cast<MTableRowBase>(Widget)) Widget = Widget->GetParent();
				auto Row = std::dynamic_pointer_cast<MTableRowBase>(Widget);
				ASSERT_TRUE(Row);
				End = *Target;
				End.y = Row->GetArrangedGeometry().Clip.Min.y + 2.f; // Sorted rows accept the top edge too.
				ASSERT_TRUE(Root.Dispatch({EMonaInput::Down, *Start}));
				ASSERT_TRUE(Root.Dispatch({EMonaInput::Move, End}));
				ASSERT_TRUE(Root.IsDragDropping());
				EXPECT_EQ(Row->GetItemDropZone().has_value(), Accepted);
			}

			auto Drop(std::string_view From, std::string_view To, bool Accepted = true) -> void
			{
				FVector2f End;
				ASSERT_NO_FATAL_FAILURE(StartDrag(From, To, End, Accepted));
				Root.Dispatch({EMonaInput::Up, End});
				EXPECT_FALSE(Root.IsDragDropping());
				Tick();
			}

			auto ChooseMenu(std::string_view Row, std::string_view Action) -> void
			{
				auto Point = FindLabel(Row);
				ASSERT_TRUE(Point) << Row;
				ASSERT_TRUE(Root.Dispatch({EMonaInput::ContextMenu, *Point}));
				Tick();
				auto Button = FindLabel(Action);
				ASSERT_TRUE(Button) << Action;
				Click(*Button);
				Tick();
			}

			auto PressKey(EKey Key, EKeyModFlags Mods = {}) -> void
			{
				Root.Dispatch({.Type = EMonaInput::KeyDown, .Key = Key, .Mods = Mods});
				Tick();
			}

			auto ChooseOption(int Index, int Rule = -1) -> void
			{
				const auto Options = FindLabel("Options");
				ASSERT_TRUE(Options);
				Click(*Options);
				for (int I = 0; I < Index; ++I) PressKey(EKey::Down);
				if (Rule >= 0)
				{
					PressKey(EKey::Right);
					for (int I = 0; I < Rule; ++I) PressKey(EKey::Down);
				}
				PressKey(EKey::Enter);
			}

			auto TypeName(std::u32string_view Name) -> void
			{
				for (auto C : Name)
					Root.Dispatch({.Type = EMonaInput::Character, .Codepoint = static_cast<uint32>(C)});
			}
		};

		TEST_F(FMonaWorldOutlinerTests, SameActorUpdatesHighlightsAcrossNameAndTypeQueries)
		{
			auto* Actor = Context.GetLevel()->SpawnActor<ACameraActor>("Beacon");
			ASSERT_TRUE(Actor && Actor->SetActorLabel("FooFOO"));
			ASSERT_NO_FATAL_FAILURE(MountOutliner());
			Tick();
			auto Search = Panel->GetSearch();
			auto Paint = [&](const char* Query) {
				Search->SetText(Query);
				Tick();
				EXPECT_TRUE(FindLabel("FooFOO"));
				return Root.Update()->size();
			};
			const auto Single = Paint("foofoo");
			EXPECT_EQ(Paint("foo"), Single + 1);
			EXPECT_EQ(Paint("CAMERA"), Single);
			EXPECT_EQ(Paint("FoO"), Single + 1);
			Search->SetText("");
			Tick();
			EXPECT_TRUE(FindLabel("FooFOO"));
		}

		TEST_F(FMonaWorldOutlinerTests, ShiftEndStartsAtTheLastToggledActorEvenAfterDeselection)
		{
			auto* Level = Context.GetLevel();
			auto* First = Level->SpawnActor<AActor>("Alpha");
			auto* Middle = Level->SpawnActor<AActor>("Bravo");
			auto* Last = Level->SpawnActor<AActor>("Charlie");
			ASSERT_TRUE(First && Middle && Last);
			ASSERT_NO_FATAL_FAILURE(MountOutliner());
			Tick();
			auto& Selection = Context.GetMutableSelectionSet();
			Selection.SelectActor(First);
			Selection.ToggleActorSelection(Middle);
			Selection.ToggleActorSelection(Middle);
			Tick();
			ASSERT_EQ(Selection.GetPrimarySelectedActor(), First);
			PressKey(EKey::End, EKeyModFlags::Shift);
			EXPECT_EQ(Selection.GetSelectedActors().size(), 2u);
			EXPECT_TRUE(Selection.IsActorSelected(Middle));
			EXPECT_EQ(Selection.GetPrimarySelectedActor(), Last);
		}

		TEST_F(FMonaWorldOutlinerTests, NestedRowsSupportRangeSelectionAfterFilteringAndExpansion)
		{
			auto* Level = Context.GetLevel();
			std::vector<AActor*> Actors;
			for (int I = 0; I < 64; ++I)
			{
				const auto Name = std::format("Actor {:05}", I);
				auto* Actor = I == 63 ? Level->SpawnActor<ACameraActor>(Name) : Level->SpawnActor<AActor>(Name);
				ASSERT_TRUE(Actor);
				ASSERT_TRUE(Actor->SetActorLabel(Name));
				if (!Actor->GetRootComponent()) ASSERT_TRUE(Actor->AddInstanceComponent(DSceneComponent::StaticClass(), "Root"));
				if (I) ASSERT_TRUE(Actor->AttachToActor(Actors[(I - 1) / 4]));
				Actors.push_back(Actor);
			}
			ASSERT_NO_FATAL_FAILURE(MountOutliner());
			Tick();
			auto Tree = Panel->GetTree();
			auto Rows = [&] { return Tree->GetItemsSource()->GetItems().size() - 1; };
			ChooseOption(0);
			ASSERT_EQ(Rows(), Actors.size());
			Panel->GetSearch()->SetText("camera");
			Tick();
			EXPECT_GT(Rows(), 0u);
			EXPECT_LT(Rows(), Actors.size());
			Panel->GetSearch()->SetText("");
			Tick();
			ChooseOption(1);
			ASSERT_EQ(Rows(), 0u);
			ChooseOption(0);
			ASSERT_EQ(Rows(), Actors.size());
			Tree->RequestFocus();
			Context.GetMutableSelectionSet().SelectActor(Actors.front());
			Tick();
			PressKey(EKey::End, EKeyModFlags::Shift);
			EXPECT_EQ(Context.GetSelectedActors().size(), Actors.size());
		}

		TEST_F(FMonaWorldOutlinerTests, DoubleClickFocusesTheCurrentActorOnce)
		{
			auto* Actor = Context.GetLevel()->SpawnActor<AActor>("Alpha");
			ASSERT_TRUE(Actor);
			ASSERT_NO_FATAL_FAILURE(MountOutliner());
			Tick();
			const auto Point = FindLabel("Alpha");
			ASSERT_TRUE(Point);
			auto ClickAt = [&](double Time) {
				ASSERT_TRUE(Root.Dispatch({EMonaInput::Down, *Point}, Time));
				Root.Dispatch({EMonaInput::Up, *Point}, Time);
				Tick();
			};
			ClickAt(1);
			EXPECT_EQ(Context.GetPrimarySelectedActor(), Actor);
			EXPECT_FALSE(Focused);
			ClickAt(1.1);
			EXPECT_EQ(Focused, Actor);
			Focused = nullptr;
			ClickAt(1.2);
			EXPECT_FALSE(Focused);
		}

		TEST_F(FMonaWorldOutlinerTests, FolderDoubleClickTogglesExpansionWithoutFocusingAnActor)
		{
			auto* Level = Context.GetLevel();
			auto* Actor = Level->SpawnActor<AActor>("Alpha");
			ASSERT_TRUE(Actor);
			auto* Actors = Context.GetActorEditor();
			const auto Folder = Actors->CreateActorFolder(*Level, {}, {&Actor, 1}, {false});
			ASSERT_TRUE(Actors->RenameActorFolder(*Level, Folder, "Props", {false}));
			ASSERT_NO_FATAL_FAILURE(MountOutliner());
			Tick();
			const bool Visible = FindLabel("Alpha").has_value();
			auto Point = FindLabel("Props");
			ASSERT_TRUE(Point);
			for (double Time : {1., 1.1})
			{
				ASSERT_TRUE(Root.Dispatch({EMonaInput::Down, *Point}, Time));
				Root.Dispatch({EMonaInput::Up, *Point}, Time);
				Tick();
			}
			EXPECT_NE(FindLabel("Alpha").has_value(), Visible);
			EXPECT_FALSE(Focused);
		}

		TEST_F(FMonaWorldOutlinerTests, LiveBindingsDriveMountedTree)
		{
			auto* First = Context.GetLevel()->SpawnActor<AActor>("Alpha");
			auto* Last = Context.GetLevel()->SpawnActor<AActor>("Bravo");
			ASSERT_TRUE(First && Last);
			Context.GetMutableSelectionSet().SelectActor(First);
			ASSERT_NO_FATAL_FAILURE(MountOutliner());
			Tick();
			ASSERT_TRUE(Panel->GetTree()->HasFocus());
			auto& Registry = Commands->Bindings;
			ASSERT_TRUE(Registry.SetActiveChord(Commands->FocusSelection, {EKey::G, EKeyModFlags::Control}));
			Root.Dispatch({.Type = EMonaInput::KeyDown, .Key = EKey::F});
			EXPECT_FALSE(Focused);
			EXPECT_TRUE(Root.Dispatch({.Type = EMonaInput::KeyDown, .Key = EKey::G, .Mods = EKeyModFlags::Control}));
			EXPECT_EQ(Focused, First);
			ASSERT_TRUE(Registry.SetActiveChord(Commands->SelectAll, {EKey::J, EKeyModFlags::Control}));
			Root.Dispatch({.Type = EMonaInput::KeyDown, .Key = EKey::A, .Mods = EKeyModFlags::Control});
			EXPECT_FALSE(Context.IsActorSelected(Last));
			EXPECT_TRUE(Root.Dispatch({.Type = EMonaInput::KeyDown, .Key = EKey::J, .Mods = EKeyModFlags::Control}));
			EXPECT_TRUE(Context.IsActorSelected(Last));

			ASSERT_TRUE(Registry.SetActiveChord(Commands->FocusSelection, {}));
			Focused = nullptr;
			PressKey(EKey::G, EKeyModFlags::Control);
			EXPECT_FALSE(Focused);
		}

		TEST_F(FMonaWorldOutlinerTests, VisibilityAndUndoIncludeFilteredRows)
		{
			Testing::FScopedMountRegistryFixture Mounts;
			Testing::RegisterMountPointForTests("/OutlinerVisibility/", Testing::GetTestWorkDirectory().generic_string() + "/");
			FPackagePath Path;
			ASSERT_TRUE(FPackagePath::TryCreate("/OutlinerVisibility/Level", Path));
			TStrongObjectPtr<DPackage> Package(CreatePackage(Path));
			ASSERT_TRUE(Package);
			ASSERT_TRUE(Editor.OpenMap(NewObject<DWorld>(Package.Get(), "Level")));
			Context.SynchronizeActiveWorld();
			auto* Level = Context.GetLevel();
			auto* A = Level->SpawnActor<AActor>("Alpha");
			auto* B = Level->SpawnActor<AActor>("Bravo");
			auto* C = Level->SpawnActor<AActor>("Charlie");
			ASSERT_TRUE(A && B && C);
			B->SetActorHiddenInGame(true);
			C->SetActorHiddenInGame(true);
			Context.GetMutableSelectionSet().SetSelectedActors({A, B}, A);
			auto Body = Panel->Content();
			ASSERT_TRUE(Root.SetContent(Body));
			Tick();
			auto Tree = Panel->GetTree();
			Panel->GetSearch()->SetText("Alpha");
			Tick();
			ASSERT_TRUE(Root.SetContent(nullptr));
			Tick();
			EXPECT_EQ(Body, Panel->Content());
			ASSERT_TRUE(Root.SetContent(Body));
			Tick();
			EXPECT_EQ(Tree, Panel->GetTree());
			EXPECT_EQ(Panel->GetSearch()->GetText(), "Alpha");
			Package->ClearDirty();
			ASSERT_TRUE(FindLabel("Hide selected"));
			Click(*FindLabel("Hide selected"));
			Tick();
			EXPECT_TRUE(Panel->GetTree()->HasFocus());
			EXPECT_TRUE(A->IsHidden() && B->IsHidden() && C->IsHidden());
			EXPECT_TRUE(Package->IsDirty());
			EXPECT_TRUE(FindLabel("Show selected"));
			auto* History = Editor.GetTransactions();
			ASSERT_TRUE(History->Undo());
			EXPECT_FALSE(A->IsHidden());
			EXPECT_FALSE(Package->IsDirty());
			EXPECT_TRUE(B->IsHidden() && C->IsHidden());
			EXPECT_FALSE(History->CanUndo());
			ASSERT_TRUE(History->Redo());
			Tick();
			ASSERT_TRUE(Tree->HasFocus());
			PressKey(EKey::H);
			EXPECT_FALSE(A->IsHidden() || B->IsHidden());
			EXPECT_TRUE(C->IsHidden());
			Tick();
			ASSERT_TRUE(FindLabel("Alpha"));
			EXPECT_TRUE(Root.Pick(*FindLabel("Alpha"))->IsEnabled());
			ASSERT_TRUE(History->Undo());
			Tick();
			EXPECT_TRUE(A->IsHidden() && B->IsHidden());
			ASSERT_NO_FATAL_FAILURE(ChooseOption(2));
			Tick();
			EXPECT_FALSE(A->IsHidden() || B->IsHidden() || C->IsHidden());
			EXPECT_EQ(Context.GetSelectedActors().size(), 2u);
			EXPECT_EQ(Context.GetPrimarySelectedActor(), A);
			EXPECT_EQ(Panel->GetSearch()->GetText(), "Alpha");
			ASSERT_TRUE(History->Undo());
			EXPECT_TRUE(A->IsHidden() && B->IsHidden() && C->IsHidden());
			ASSERT_TRUE(History->Redo());
			Panel->GetSearch()->SetText("");
			Tick();
			ASSERT_TRUE(FindLabel("Charlie"));
			EXPECT_TRUE(Root.Pick(*FindLabel("Charlie"))->IsEnabled());
		}

		TEST_F(FMonaWorldOutlinerTests, RowEyesRespectSelectionDirectionAndLongLabels)
		{
			const std::string LongName = "Charlie_" + std::string(80, 'W');
			auto* A = Context.GetLevel()->SpawnActor<AActor>("Alpha");
			auto* B = Context.GetLevel()->SpawnActor<AActor>("Bravo");
			auto* C = Context.GetLevel()->SpawnActor<AActor>("Charlie");
			ASSERT_TRUE(A && B && C);
			ASSERT_TRUE(C->SetActorLabel(LongName));
			B->SetActorHiddenInGame(true);
			Context.GetMutableSelectionSet().SetSelectedActors({A, B}, A);
			ASSERT_NO_FATAL_FAILURE(MountOutliner());
			Tick();
			auto Eye = [&](std::string_view Name) {
				auto Label = FindLabel(Name);
				ASSERT_TRUE(Label);
				for (float X = 1; X < Label->x; X += 2)
				{
					auto Image = std::dynamic_pointer_cast<MImage>(Root.Pick({X, Label->y + 6}));
					if (!Image || (Image->GetAccessibleText() != "Hidden" && Image->GetAccessibleText() != "Visible")) continue;
					Click({X, Label->y + 6});
					Tick();
					return;
				}
				FAIL() << Name;
			};
			Eye(LongName);
			EXPECT_TRUE(C->IsHidden());
			EXPECT_FALSE(A->IsHidden());
			EXPECT_TRUE(B->IsHidden());
			EXPECT_EQ(Context.GetPrimarySelectedActor(), A);
			EXPECT_EQ(Context.GetSelectedActors().size(), 2u);
			Eye("Bravo");
			EXPECT_FALSE(A->IsHidden() || B->IsHidden());
			ASSERT_TRUE(Editor.GetTransactions()->Undo());
			EXPECT_TRUE(B->IsHidden());
			ASSERT_TRUE(Editor.GetTransactions()->Undo());
			EXPECT_FALSE(C->IsHidden());
			Allow = false;
			Tick();
			Eye("Alpha");
			EXPECT_FALSE(A->IsHidden());
			Allow = true;
			for (int Index = 0; Index < 40; ++Index)
				ASSERT_TRUE(Context.GetLevel()->SpawnActor<AActor>(std::format("Row{:02}", Index)));
			auto* Last = Context.GetLevel()->SpawnActor<AActor>("Zulu");
			ASSERT_TRUE(Last);
			Tick();
			auto Tree = Panel->GetTree();
			Tree->RequestRevealItem(Tree->GetItemsSource()->GetItems().back());
			Tick();
			Eye("Zulu");
			EXPECT_TRUE(Last->IsHidden());
			EXPECT_FALSE(A->IsHidden() || C->IsHidden());
			EXPECT_EQ(Context.GetPrimarySelectedActor(), A);
		}

		TEST_F(FMonaWorldOutlinerTests, SortedInsertionKeepsFirstPartialRow)
		{
			auto* Level = Context.GetLevel();
			for (int I = 0; I < 24; ++I) ASSERT_TRUE(Level->SpawnActor<AActor>(std::format("Item{:02}", I)));
			ASSERT_TRUE(Root.SetSurface({458, 253}, 1));
			ASSERT_NO_FATAL_FAILURE(MountOutliner());
			Tick();
			auto Tree = Panel->GetTree();
			ASSERT_TRUE(Tree->SetScrollOffset(5.5f * Tree->GetLineHeight()));
			Tick();
			const auto Before = Tree->CaptureScrollAnchor();
			ASSERT_TRUE(Level->SpawnActor<AActor>("Alpha"));
			Tick();
			EXPECT_EQ(Tree->CaptureScrollAnchor().Item, Before.Item);
			EXPECT_FLOAT_EQ(Tree->GetOffset(), Before.Offset + Tree->GetLineHeight());
		}

		TEST_F(FMonaWorldOutlinerTests, SettlingDetailsCannotRetargetVisibility)
		{
			auto* A = Context.GetLevel()->SpawnActor<AActor>("First");
			auto* B = Context.GetLevel()->SpawnActor<AActor>("Second");
			ASSERT_TRUE(A && B);
			Context.GetMutableSelectionSet().SelectActor(A);
			FLevelEditorCommands SwitchSelection(Context, nullptr, [&] {
				Context.GetMutableSelectionSet().SelectActor(B);
				return true;
			});
			SwitchSelection.Outliner.TryExecuteAction(SwitchSelection.ToggleVisibility);
			EXPECT_EQ(Context.GetPrimarySelectedActor(), B);
			EXPECT_FALSE(A->IsHidden() || B->IsHidden());
			B->SetActorHiddenInGame(true);
			FLevelEditorCommands CloseLevel(Context, nullptr, [&] {
				Context.SynchronizeWorld(nullptr);
				return true;
			});
			CloseLevel.Outliner.TryExecuteAction(CloseLevel.ShowAll);
			EXPECT_FALSE(Context.GetLevel());
			EXPECT_TRUE(B->IsHidden());
			EXPECT_FALSE(Editor.GetTransactions()->CanUndo());
		}

		TEST_F(FMonaWorldOutlinerTests, VisibilityRespectsFocusBindingsAndPendingEdits)
		{
			auto* Actor = Context.GetLevel()->SpawnActor<AActor>("Target");
			ASSERT_TRUE(Actor);
			ASSERT_NO_FATAL_FAILURE(MountOutliner());
			Tick();
			auto Press = [&](EKey Key, EKeyModFlags Mods = {}) {
				Root.Dispatch({.Type = EMonaInput::KeyDown, .Key = Key, .Mods = Mods});
			};
			Press(EKey::H);
			Press(EKey::H, EKeyModFlags::Control);
			EXPECT_FALSE(Editor.GetTransactions()->CanUndo());
			Context.GetMutableSelectionSet().SelectActor(Actor);
			Tick();
			Allow = false;
			Press(EKey::H);
			EXPECT_FALSE(Actor->IsHidden());
			Allow = true;
			Press(EKey::F, EKeyModFlags::Control);
			Tick();
			ASSERT_TRUE(Panel->GetSearch()->HasFocus());
			Press(EKey::H);
			EXPECT_FALSE(Actor->IsHidden());
			EXPECT_FALSE(Editor.GetTransactions()->CanUndo());
			Press(EKey::Escape);
			Tick();
			ASSERT_TRUE(Commands->Bindings.SetActiveChord(Commands->ToggleVisibility, {EKey::J}));
			Press(EKey::H);
			EXPECT_FALSE(Actor->IsHidden());
			Press(EKey::J);
			EXPECT_TRUE(Actor->IsHidden());
			Press(EKey::H, EKeyModFlags::Control);
			EXPECT_FALSE(Actor->IsHidden());
		}

		TEST_F(FMonaWorldOutlinerTests, WorkspaceHistoryYieldsToTextAndIgnoresRepeat)
		{
			auto* Actor = Context.GetLevel()->SpawnActor<AActor>("Target");
			ASSERT_TRUE(Actor);
			Context.GetMutableSelectionSet().SelectActor(Actor);
			auto* History = Editor.GetTransactions();
			FEditorHistoryCommands Workspace({[&] { EXPECT_TRUE(History->Undo()); }, [&] { return History->CanUndo(); }},
				{[&] { EXPECT_TRUE(History->Redo()); }, [&] { return History->CanRedo(); }});
			Commands->WorkspaceCommands = Workspace.Actions;
			ASSERT_NO_FATAL_FAILURE(MountOutliner());
			Tick();
			constexpr auto Ctrl = EKeyModFlags::Control;
			PressKey(EKey::H);
			ASSERT_TRUE(Actor->IsHidden());
			PressKey(EKey::F, Ctrl);
			auto Search = Panel->GetSearch();
			ASSERT_TRUE(Search->HasFocus());
			Root.Dispatch({.Type = EMonaInput::Character, .Codepoint = 'x'});
			PressKey(EKey::Z, Ctrl);
			EXPECT_TRUE(Search->GetDraft().empty());
			PressKey(EKey::Z, Ctrl);
			EXPECT_TRUE(Actor->IsHidden());
			PressKey(EKey::Y, Ctrl);
			EXPECT_EQ(Search->GetDraft(), "x");
			PressKey(EKey::Escape);
			ASSERT_TRUE(Panel->GetTree()->HasFocus());
			Root.Dispatch({.Type = EMonaInput::KeyDown, .Key = EKey::Z, .Mods = Ctrl, .bRepeat = true});
			EXPECT_TRUE(Actor->IsHidden());
			PressKey(EKey::Z, Ctrl);
			EXPECT_FALSE(Actor->IsHidden());
			EXPECT_TRUE(History->CanRedo());
			PressKey(EKey::Y, Ctrl);
			EXPECT_TRUE(Actor->IsHidden());
			EXPECT_FALSE(History->CanRedo());
		}

		TEST_F(FMonaWorldOutlinerTests, SuccessiveRenamesShareActorHistory)
		{
			auto* Actor = Context.GetLevel()->SpawnActor<AActor>("Original");
			ASSERT_TRUE(Actor);
			Context.GetMutableSelectionSet().SelectActor(Actor);
			ASSERT_NO_FATAL_FAILURE(MountOutliner());
			Tick();
			PressKey(EKey::F2);
			TypeName(U"Updated");
			PressKey(EKey::Enter);
			EXPECT_EQ(Actor->GetActorLabel(), "Updated");
			EXPECT_TRUE(FindLabel("Updated"));
			PressKey(EKey::F2);
			TypeName(U"Final");
			PressKey(EKey::Enter);
			EXPECT_EQ(Actor->GetActorLabel(), "Final");
			ASSERT_TRUE(Editor.GetTransactions()->Undo());
			EXPECT_EQ(Actor->GetActorLabel(), "Updated");
			ASSERT_TRUE(Editor.GetTransactions()->Undo());
			EXPECT_EQ(Actor->GetActorLabel(), "Original");
		}

		TEST_F(FMonaWorldOutlinerTests, RenameTargetsPrimaryActorAndReprojectsFilterAndHistory)
		{
			auto* Level = Context.GetLevel();
			auto* A = Level->SpawnActor<AActor>("Alpha");
			auto* B = Level->SpawnActor<AActor>("Bravo");
			ASSERT_TRUE(A && B);
			Context.GetMutableSelectionSet().SetSelectedActors({A, B}, B);
			ASSERT_NO_FATAL_FAILURE(MountOutliner());
			Panel->GetSearch()->SetText("Bravo");
			Tick();
			PressKey(EKey::F2);
			ASSERT_TRUE(FindLabel("Rename Actor"));
			auto Field = std::dynamic_pointer_cast<MTextEntry>(Root.GetFocus());
			ASSERT_TRUE(Field);
			EXPECT_EQ(Field->GetDraft(), "Bravo");
			PressKey(EKey::Enter);
			EXPECT_FALSE(Editor.GetTransactions()->CanUndo());
			ASSERT_TRUE(Panel->GetTree()->HasFocus());
			PressKey(EKey::F2);
			PressKey(EKey::Backspace);
			PressKey(EKey::Enter);
			ASSERT_TRUE(FindLabel("Name cannot be empty."));
			TypeName(U"灯光 Light");
			Allow = false;
			PressKey(EKey::Enter);
			EXPECT_EQ(B->GetActorLabel(), "Bravo");
			EXPECT_EQ(Field->GetDraft(), "灯光 Light");
			Allow = true;
			PressKey(EKey::Enter);
			EXPECT_EQ(B->GetActorLabel(), "灯光 Light");
			EXPECT_EQ(A->GetActorLabel(), "Alpha");
			EXPECT_EQ(Context.GetPrimarySelectedActor(), B);
			EXPECT_EQ(Context.GetSelectedActors().size(), 2u);
			EXPECT_TRUE(FindLabel("No matching actors or folders."));
			ASSERT_TRUE(Editor.GetTransactions()->Undo());
			Tick();
			EXPECT_TRUE(FindLabel("Bravo"));
			EXPECT_FALSE(Editor.GetTransactions()->CanUndo());
			ASSERT_TRUE(Editor.GetTransactions()->Redo());
			Tick();
			EXPECT_EQ(B->GetActorLabel(), "灯光 Light");
			EXPECT_TRUE(FindLabel("No matching actors or folders."));
		}

		TEST_F(FMonaWorldOutlinerTests, RenameCannotOverwriteAnExternalLabelChangeBeforeRefresh)
		{
			auto* Actor = Context.GetLevel()->SpawnActor<AActor>("Original");
			ASSERT_TRUE(Actor);
			Context.GetMutableSelectionSet().SelectActor(Actor);
			ASSERT_NO_FATAL_FAILURE(MountOutliner());
			Tick();
			PressKey(EKey::F2);
			ASSERT_TRUE(FindLabel("Rename Actor"));
			TypeName(U"Draft");
			ASSERT_TRUE(Context.GetActorEditor()->SetActorLabel(*Context.GetLevel(), Actor, "External", {false}));
			PressKey(EKey::Enter);
			EXPECT_EQ(Actor->GetActorLabel(), "External");
			EXPECT_FALSE(FindLabel("Rename Actor"));
			EXPECT_TRUE(Panel->GetTree()->HasFocus());
			ASSERT_TRUE(Editor.GetTransactions()->Undo());
			EXPECT_EQ(Actor->GetActorLabel(), "Original");
		}

		TEST_F(FMonaWorldOutlinerTests, FolderRenameKeepsRejectedDraftAndUsesFolderHistory)
		{
			auto* Level = Context.GetLevel();
			auto* Actors = Context.GetActorEditor();
			const auto First = Actors->CreateActorFolder(*Level, {}, {}, {false});
			const auto Second = Actors->CreateActorFolder(*Level, {}, {}, {false});
			ASSERT_TRUE(Actors->RenameActorFolder(*Level, First, "Props", {false}));
			ASSERT_TRUE(Actors->RenameActorFolder(*Level, Second, "Lights", {false}));
			ASSERT_NO_FATAL_FAILURE(MountOutliner());
			Tick();
			ASSERT_TRUE(FindLabel("Lights"));
			Click(*FindLabel("Lights"));
			Tick();
			ASSERT_NO_FATAL_FAILURE(ChooseMenu("Lights", "Rename"));
			Tick();
			ASSERT_TRUE(FindLabel("Rename Folder"));
			auto Field = std::dynamic_pointer_cast<MTextEntry>(Root.GetFocus());
			ASSERT_TRUE(Field);
			for (auto Bad : {U"Props", U"Bad/Name"})
			{
				PressKey(EKey::A, EKeyModFlags::Control);
				TypeName(Bad);
				PressKey(EKey::Enter);
				EXPECT_TRUE(Field->HasValidationError());
				EXPECT_TRUE(Field->HasFocus());
				EXPECT_FALSE(FindLabel("Lights"));
			}
			PressKey(EKey::A, EKeyModFlags::Control);
			TypeName(U"Spotlights");
			PressKey(EKey::Enter);
			EXPECT_TRUE(FindLabel("Spotlights"));
			EXPECT_TRUE(LevelRename.empty());
			ASSERT_TRUE(Editor.GetTransactions()->Undo());
			Tick();
			EXPECT_TRUE(FindLabel("Lights"));
			ASSERT_TRUE(Editor.GetTransactions()->Redo());
			Tick();
			EXPECT_TRUE(FindLabel("Spotlights"));
		}

		TEST_F(FMonaWorldOutlinerTests, FolderCreationAndDeletionShareHistory)
		{
			auto* Level = Context.GetLevel();
			ASSERT_NO_FATAL_FAILURE(MountOutliner());
			Tick();
			Allow = false;
			Tick();
			const auto LevelRow = FindLabel(LevelDisplayName(Level));
			ASSERT_TRUE(LevelRow);
			Root.Dispatch({EMonaInput::ContextMenu, *LevelRow});
			Tick();
			EXPECT_FALSE(FindLabel("New Folder"));
			EXPECT_TRUE(Level->GetActorFolders().empty());
			EXPECT_FALSE(Editor.GetTransactions()->CanUndo());
			Allow = true;
			Tick();
			ASSERT_NO_FATAL_FAILURE(ChooseMenu(LevelDisplayName(Level), "New Folder"));
			PressKey(EKey::Escape);
			ASSERT_EQ(Level->GetActorFolders().size(), 1u);
			const auto Id = Level->GetActorFolders().front().Id;
			ASSERT_TRUE(FindLabel("New Folder"));
			Click(*FindLabel("New Folder"));
			Tick();
			Allow = false;
			PressKey(EKey::Delete);
			EXPECT_EQ(Level->GetActorFolders().size(), 1u);
			Allow = true;
			PressKey(EKey::Delete);
			ASSERT_TRUE(Level->GetActorFolders().empty());
			ASSERT_TRUE(Editor.GetTransactions()->Undo());
			Tick();
			ASSERT_EQ(Level->GetActorFolders().size(), 1u);
			EXPECT_EQ(Level->GetActorFolders().front().Id, Id);
			ASSERT_TRUE(Editor.GetTransactions()->Undo());
			Tick();
			EXPECT_FALSE(FindLabel("New Folder"));
			EXPECT_FALSE(Editor.GetTransactions()->CanUndo());
		}

		TEST_F(FMonaWorldOutlinerTests, NewFolderSelectsAndStartsRenameForRootAndNestedRows)
		{
			auto* Level = Context.GetLevel();
			ASSERT_NO_FATAL_FAILURE(MountOutliner());
			Tick();
			ASSERT_NO_FATAL_FAILURE(ChooseMenu(LevelDisplayName(Level), "New Folder"));
			ASSERT_TRUE(FindLabel("Rename Folder"));
			ASSERT_EQ(Level->GetActorFolders().size(), 1u);
			const auto Parent = Level->GetActorFolders().front().Id;
			EXPECT_FALSE(Level->GetActorFolders().front().ParentId.IsValid());
			TypeName(U"Props");
			PressKey(EKey::Enter);
			ASSERT_TRUE(FindLabel("Props"));
			ASSERT_NO_FATAL_FAILURE(ChooseMenu("Props", "New Folder"));
			ASSERT_EQ(Level->GetActorFolders().size(), 2u);
			EXPECT_EQ(Level->GetActorFolders().back().ParentId, Parent);
			PressKey(EKey::Escape);
			ASSERT_TRUE(FindLabel("New Folder"));
			ASSERT_NO_FATAL_FAILURE(ChooseMenu("Props", "New Folder"));
			PressKey(EKey::Escape);
			ASSERT_TRUE(FindLabel("New Folder 1"));
			PressKey(EKey::Delete);
			ASSERT_EQ(Level->GetActorFolders().size(), 2u);
			EXPECT_FALSE(FindLabel("New Folder 1"));
			EXPECT_TRUE(FindLabel("New Folder"));
			ASSERT_TRUE(Editor.GetTransactions()->Undo());
			Tick();
			EXPECT_TRUE(FindLabel("New Folder 1"));
			ASSERT_NO_FATAL_FAILURE(ChooseMenu("New Folder 1", "Rename"));
			TypeName(U"Lights");
			PressKey(EKey::Enter);
			EXPECT_TRUE(FindLabel("Lights"));
		}

		TEST_F(FMonaWorldOutlinerTests, FolderFromSelectionUsesClickedParentAndMovesSubtreesInOneStep)
		{
			auto* Level = Context.GetLevel();
			auto* A = Level->SpawnActor<AActor>("Alpha");
			auto* Child = Level->SpawnActor<AActor>("Child");
			auto* B = Level->SpawnActor<AActor>("Bravo");
			ASSERT_TRUE(A && B && Child);
			for (auto* Actor : {A, Child})
				ASSERT_TRUE(Actor->AddInstanceComponent(DSceneComponent::StaticClass(), "Root"));
			ASSERT_TRUE(Child->AttachToActor(A));
			auto* Actors = Context.GetActorEditor();
			const auto Parent = Actors->CreateActorFolder(*Level, {}, {&A, 1}, {false});
			ASSERT_TRUE(Actors->RenameActorFolder(*Level, Parent, "Source", {false}));
			Context.GetMutableSelectionSet().SetSelectedActors({A, Child, B}, B);
			ASSERT_NO_FATAL_FAILURE(MountOutliner());
			Tick();
			Panel->GetSearch()->SetText("Alpha");
			Tick();
			ASSERT_NO_FATAL_FAILURE(ChooseMenu("Alpha", "Create Folder from Selection"));
			ASSERT_TRUE(FindLabel("Rename Folder"));
			PressKey(EKey::Escape);
			ASSERT_EQ(Level->GetActorFolders().size(), 2u);
			const auto Created = Level->GetActorFolders().back();
			EXPECT_EQ(Created.ParentId, Parent);
			EXPECT_TRUE(Context.GetSelectedActors().empty());
			EXPECT_EQ(A->GetFolderId(), Created.Id);
			EXPECT_EQ(B->GetFolderId(), Created.Id);
			EXPECT_EQ(Child->GetFolderId(), Created.Id);
			EXPECT_EQ(Child->GetAttachParentActor(), A);
			ASSERT_TRUE(Editor.GetTransactions()->Undo());
			Tick();
			EXPECT_EQ(A->GetFolderId(), Parent);
			EXPECT_EQ(Child->GetFolderId(), Parent);
			EXPECT_FALSE(B->GetFolderId().IsValid());
			EXPECT_TRUE(FindLabel("Alpha"));
			ASSERT_TRUE(Editor.GetTransactions()->Redo());
			Tick();
			EXPECT_EQ(B->GetFolderId(), Created.Id);
			EXPECT_EQ(Child->GetAttachParentActor(), A);
		}

		TEST_F(FMonaWorldOutlinerTests, DeleteFolderPromotesContentsAndResolvesSiblingConflict)
		{
			auto* Level = Context.GetLevel();
			auto* Actors = Context.GetActorEditor();
			auto* A = Level->SpawnActor<AActor>("Alpha");
			ASSERT_TRUE(A);
			const auto Parent = Actors->CreateActorFolder(*Level, {}, {&A, 1}, {false});
			ASSERT_TRUE(Actors->RenameActorFolder(*Level, Parent, "Source", {false}));
			ASSERT_TRUE(Actors->CreateActorFolder(*Level, {}, {}, {false}).IsValid());
			const auto Child = Actors->CreateActorFolder(*Level, Parent, {}, {false});
			ASSERT_TRUE(Child.IsValid());
			ASSERT_NO_FATAL_FAILURE(MountOutliner());
			Tick();
			ASSERT_NO_FATAL_FAILURE(ChooseMenu("Source", "Delete Folder"));
			ASSERT_EQ(Level->GetActorFolders().size(), 2u);
			EXPECT_TRUE(FindLabel("New Folder 1"));
			EXPECT_TRUE(Level->ContainsActor(A));
			EXPECT_FALSE(A->GetFolderId().IsValid());
			ASSERT_TRUE(Editor.GetTransactions()->Undo());
			Tick();
			EXPECT_EQ(A->GetFolderId(), Parent);
			ASSERT_EQ(Level->GetActorFolders().size(), 3u);
			EXPECT_EQ(Level->GetActorFolders().back().ParentId, Parent);
			ASSERT_TRUE(Editor.GetTransactions()->Redo());
			Tick();
			EXPECT_TRUE(FindLabel("New Folder 1"));
			EXPECT_FALSE(A->GetFolderId().IsValid());
		}

		TEST_F(FMonaWorldOutlinerTests, StaleFolderMenuCannotDeleteActorsOrCreateAtRoot)
		{
			auto* Level = Context.GetLevel();
			auto* Actor = Level->SpawnActor<AActor>("Alpha");
			ASSERT_TRUE(Actor);
			auto* Actors = Context.GetActorEditor();
			const auto Folder = Actors->CreateActorFolder(*Level, {}, {}, {false});
			ASSERT_TRUE(Actors->RenameActorFolder(*Level, Folder, "Props", {false}));
			ASSERT_NO_FATAL_FAILURE(MountOutliner());
			Tick();
			ASSERT_TRUE(FindLabel("Props"));
			ASSERT_TRUE(Root.Dispatch({EMonaInput::ContextMenu, *FindLabel("Props")}));
			Tick();
			ASSERT_TRUE(FindLabel("Delete Folder"));
			Context.GetMutableSelectionSet().SelectActor(Actor);
			Click(*FindLabel("Delete Folder"));
			Tick();
			EXPECT_EQ(Context.GetPrimarySelectedActor(), Actor);
			EXPECT_EQ(Level->GetActors().size(), 1u);
			EXPECT_EQ(Level->GetActorFolders().size(), 1u);
			ASSERT_TRUE(FindLabel("Props"));
			ASSERT_TRUE(Root.Dispatch({EMonaInput::ContextMenu, *FindLabel("Props")}));
			Tick();
			ASSERT_TRUE(FindLabel("New Folder"));
			ASSERT_TRUE(Actors->DeleteActorFolder(*Level, Folder, {false}));
			Click(*FindLabel("New Folder"));
			Tick();
			EXPECT_TRUE(Level->GetActorFolders().empty());
			EXPECT_FALSE(FindLabel("Rename Folder"));
		}

		TEST_F(FMonaWorldOutlinerTests, LevelRenameUsesToolkitAndCancellationNeverCommits)
		{
			ASSERT_NO_FATAL_FAILURE(MountOutliner());
			Tick();
			const auto Name = LevelDisplayName(Context.GetLevel());
			ASSERT_TRUE(FindLabel(Name));
			Click(*FindLabel(Name));
			Tick();
			PressKey(EKey::F2);
			ASSERT_TRUE(FindLabel("Rename Level"));
			TypeName(U"Cancelled");
			PressKey(EKey::Escape);
			EXPECT_TRUE(LevelRename.empty());
			PressKey(EKey::F2);
			TypeName(U"FocusLost");
			Panel->GetSearch()->RequestFocus();
			Tick();
			EXPECT_TRUE(LevelRename.empty());
			EXPECT_TRUE(Panel->GetSearch()->HasFocus());
			PressKey(EKey::F2);
			EXPECT_FALSE(FindLabel("Rename Level"));
			PressKey(EKey::Escape);
			PressKey(EKey::F2);
			TypeName(U"Blocked");
			PressKey(EKey::Enter);
			ASSERT_TRUE(FindLabel("Level is busy."));
			PressKey(EKey::A, EKeyModFlags::Control);
			TypeName(U"SavedLevel");
			PressKey(EKey::Enter);
			EXPECT_EQ(LevelRename, "SavedLevel");
			EXPECT_TRUE(Panel->GetTree()->HasFocus());
			EXPECT_FALSE(Editor.GetTransactions()->CanUndo());
		}

		TEST_F(FMonaWorldOutlinerTests, DeletedRenameTargetCannotFallBackToLevelOrReplacement)
		{
			auto* Level = Context.GetLevel();
			auto* Actor = Level->SpawnActor<AActor>("First");
			ASSERT_TRUE(Actor);
			Context.GetMutableSelectionSet().SelectActor(Actor);
			ASSERT_NO_FATAL_FAILURE(MountOutliner());
			Tick();
			PressKey(EKey::F2);
			ASSERT_TRUE(FindLabel("Rename Actor"));
			TypeName(U"Stale");
			ASSERT_TRUE(Editor.GetActorEditor()->DestroyActors(*Level, {&Actor, 1}, {false}));
			auto* Next = Level->SpawnActor<AActor>("Next");
			ASSERT_TRUE(Next);
			Context.GetMutableSelectionSet().SelectActor(Next);
			PressKey(EKey::Enter);
			EXPECT_TRUE(LevelRename.empty());
			EXPECT_EQ(Next->GetActorLabel(), "Next");
			EXPECT_FALSE(FindLabel("Rename Actor"));
			PressKey(EKey::F2);
			TypeName(U"Uncommitted");
			ASSERT_TRUE(Root.SetContent(nullptr));
			Panel->Close();
			EXPECT_EQ(Next->GetActorLabel(), "Next");
		}

		TEST_F(FMonaWorldOutlinerTests, LevelMenuFiltersAndCreatesOneUndoableActor)
		{
			auto* Level = Context.GetLevel();
			std::string Error;
			Context.ReportError = [&](std::string Message) { Error = std::move(Message); };
			ASSERT_NO_FATAL_FAILURE(MountOutliner());
			Tick();
			PressKey(EKey::V, EKeyModFlags::Control);
			EXPECT_FALSE(Error.empty());
			Error.clear();
			Commands->CreateActor(Context, TObjectKey<DLevel>(Level), {});
			EXPECT_FALSE(Error.empty());
			EXPECT_TRUE(Level->GetActors().empty());
			EXPECT_FALSE(Editor.GetTransactions()->CanUndo());

			auto Point = FindLabel(LevelDisplayName(Level));
			ASSERT_TRUE(Point);
			ASSERT_TRUE(Root.Dispatch({EMonaInput::ContextMenu, *Point}));
			Tick();
			ASSERT_TRUE(FindLabel("Add Actor"));
			TypeName(U"cAmErA");
			Tick();
			const auto Types = Commands->ActorTypes("camera");
			ASSERT_FALSE(Types.empty());
			ASSERT_TRUE(FindLabel(Types.front().Label));
			EXPECT_FALSE(FindLabel("Actor"));
			Click(*FindLabel(Types.front().Label));
			Tick();
			ASSERT_EQ(Level->GetActors().size(), 1u);
			ASSERT_EQ(Context.GetPrimarySelectedActor(), Level->GetActors().front().Get());
			EXPECT_TRUE(Panel->GetTree()->HasFocus());
			EXPECT_EQ(Panel->GetTree()->GetSelectedItems().size(), 1u);
			ASSERT_TRUE(Editor.GetTransactions()->Undo());
			Context.SynchronizeActiveWorld();
			Tick();
			EXPECT_TRUE(Level->GetActors().empty());
			ASSERT_TRUE(Editor.GetTransactions()->Redo());
			Tick();
			EXPECT_EQ(Panel->GetTree()->GetItemsSource()->GetItems().size(), 2u);
		}

		TEST_F(FMonaWorldOutlinerTests, ActorMenuPreservesGroupAndSharesClipboardAndHistory)
		{
			auto* Level = Context.GetLevel();
			auto* A = Level->SpawnActor<AActor>("Alpha");
			auto* B = Level->SpawnActor<AActor>("Bravo");
			ASSERT_TRUE(A && B);
			Context.GetMutableSelectionSet().SetSelectedActors({A, B}, B);
			ASSERT_NO_FATAL_FAILURE(MountOutliner());
			Tick();
			ASSERT_NO_FATAL_FAILURE(ChooseMenu("Alpha", "Rename"));
			auto Field = std::dynamic_pointer_cast<MTextEntry>(Root.GetFocus());
			ASSERT_TRUE(Field);
			EXPECT_EQ(Field->GetDraft(), "Alpha");
			PressKey(EKey::Escape);
			EXPECT_EQ(Context.GetPrimarySelectedActor(), B);
			EXPECT_EQ(Context.GetSelectedActors().size(), 2u);
			ASSERT_TRUE(FindLabel("Alpha"));
			ASSERT_TRUE(Root.Dispatch({EMonaInput::ContextMenu, *FindLabel("Alpha")}));
			Tick();
			EXPECT_EQ(Context.GetPrimarySelectedActor(), B);
			ASSERT_TRUE(FindLabel("Copy"));
			Click(*FindLabel("Copy"));
			Tick();
			auto* History = Editor.GetTransactions();
			EXPECT_FALSE(History->CanUndo());
			PressKey(EKey::V, EKeyModFlags::Control);
			ASSERT_EQ(Level->GetActors().size(), 4u);
			EXPECT_EQ(Context.GetSelectedActors().size(), 2u);
			EXPECT_FALSE(Context.IsActorSelected(A) || Context.IsActorSelected(B));
			PressKey(EKey::D, EKeyModFlags::Control);
			EXPECT_EQ(Level->GetActors().size(), 6u);
			ASSERT_TRUE(History->Undo());
			Context.SynchronizeActiveWorld();
			Tick();
			EXPECT_EQ(Level->GetActors().size(), 4u);
			ASSERT_TRUE(History->Undo());
			Context.SynchronizeActiveWorld();
			Tick();
			EXPECT_EQ(Level->GetActors().size(), 2u);
			ASSERT_TRUE(History->Redo());
			Tick();
			EXPECT_EQ(Level->GetActors().size(), 4u);
		}

		TEST_F(FMonaWorldOutlinerTests, DeleteRequiresLiveConfirmedSelection)
		{
			auto* Level = Context.GetLevel();
			auto* A = Level->SpawnActor<AActor>("Alpha");
			auto* B = Level->SpawnActor<AActor>("Bravo");
			ASSERT_TRUE(A && B);
			auto& Selection = Context.GetMutableSelectionSet();
			Selection.SelectActor(A);
			ASSERT_NO_FATAL_FAILURE(MountOutliner());
			Tick();
			ASSERT_TRUE(FindLabel("Bravo"));
			ASSERT_TRUE(Root.Dispatch({EMonaInput::ContextMenu, *FindLabel("Bravo")}));
			Tick();
			EXPECT_EQ(Context.GetPrimarySelectedActor(), B);
			ASSERT_TRUE(FindLabel("Delete..."));
			Click(*FindLabel("Delete..."));
			Tick();
			ASSERT_TRUE(FindLabel("Delete 1 actor(s)?"));
			PressKey(EKey::D, EKeyModFlags::Control);
			EXPECT_EQ(Level->GetActors().size(), 2u);
			PressKey(EKey::Escape);
			EXPECT_TRUE(Panel->GetTree()->HasFocus());
			PressKey(EKey::Delete);
			ASSERT_TRUE(FindLabel("Delete"));
			Selection.SelectActor(A);
			Click(*FindLabel("Delete"));
			Tick();
			EXPECT_EQ(Level->GetActors().size(), 2u);
			EXPECT_EQ(Context.GetPrimarySelectedActor(), A);
			auto Pending = FOutlinerActorTargets::Capture(Context);
			FLevelEditorCommands Switching(Context, {}, [&] {
				Selection.SelectActor(B);
				return true;
			});
			Switching.ConfirmDelete(Context, Pending);
			EXPECT_EQ(Context.GetPrimarySelectedActor(), B);
			EXPECT_EQ(Level->GetActors().size(), 2u);
			Selection.SetSelectedActors({A, B}, B);
			Tick();
			PressKey(EKey::Delete);
			ASSERT_TRUE(FindLabel("Cancel"));
			PressKey(EKey::Enter);
			EXPECT_FALSE(FindLabel("Delete"));
			PressKey(EKey::Delete);
			ASSERT_TRUE(FindLabel("Cancel"));
			Click(*FindLabel("Cancel"));
			Tick();
			EXPECT_FALSE(Editor.GetTransactions()->CanUndo());
			PressKey(EKey::Delete);
			ASSERT_TRUE(FindLabel("Delete"));
			Click(*FindLabel("Delete"));
			Tick();
			EXPECT_TRUE(Level->GetActors().empty());
			EXPECT_TRUE(Context.GetSelectedActors().empty());
			ASSERT_TRUE(Editor.GetTransactions()->Undo());
			Tick();
			EXPECT_EQ(Level->GetActors().size(), 2u);
			ASSERT_TRUE(Editor.GetTransactions()->Redo());
			Tick();
			EXPECT_TRUE(Level->GetActors().empty());
		}

		TEST_F(FMonaWorldOutlinerTests, RetiredDeleteTargetCancelsTheWholeBatch)
		{
			auto* Level = Context.GetLevel();
			auto* A = Level->SpawnActor<AActor>("First");
			auto* B = Level->SpawnActor<AActor>("Second");
			ASSERT_TRUE(A && B);
			Context.GetMutableSelectionSet().SetSelectedActors({A, B}, B);
			ASSERT_NO_FATAL_FAILURE(MountOutliner());
			Tick();
			PressKey(EKey::Delete);
			ASSERT_TRUE(FindLabel("Delete 2 actor(s)?"));
			ASSERT_TRUE(Editor.GetActorEditor()->DestroyActors(*Level, {&B, 1}, {false}));
			Context.SynchronizeActiveWorld();
			Tick();
			EXPECT_FALSE(FindLabel("Delete"));
			EXPECT_TRUE(Panel->GetTree()->HasFocus());
			EXPECT_EQ(Context.GetPrimarySelectedActor(), A);
			EXPECT_EQ(Level->GetActors().size(), 1u);
			ASSERT_TRUE(Editor.GetTransactions()->Undo());
			EXPECT_EQ(Level->GetActors().size(), 2u);
			EXPECT_FALSE(Editor.GetTransactions()->CanUndo());
		}

		TEST_F(FMonaWorldOutlinerTests, SearchFocusSelectionAndReopen)
		{
			auto* Level = Context.GetLevel();
			auto* First = Level->SpawnActor<AActor>("Alpha");
			auto* Last = Level->SpawnActor<AActor>("Bravo");
			ASSERT_TRUE(First && Last);
			ASSERT_NO_FATAL_FAILURE(MountOutliner());
			Tick();
			auto Tree = Panel->GetTree();
			auto Search = Panel->GetSearch();
			ASSERT_NO_FATAL_FAILURE(ChooseOption(1));
			Tick();
			EXPECT_FALSE(FindLabel("Alpha"));
			EXPECT_FALSE(FindLabel("Bravo"));
			ASSERT_NO_FATAL_FAILURE(ChooseOption(0));
			Tick();
			ASSERT_TRUE(FindLabel("Alpha"));
			ASSERT_TRUE(FindLabel("Bravo"));
			ASSERT_TRUE(Root.Dispatch({.Type = EMonaInput::KeyDown, .Key = EKey::Tab}));
			for (int I = 0; I < 4 && Root.GetFocus() != Search; ++I)
				Root.Dispatch({.Type = EMonaInput::KeyDown, .Key = EKey::Tab});
			ASSERT_EQ(Root.GetFocus(), Search);
			Context.GetMutableSelectionSet().SelectActor(First);
			Root.Dispatch({.Type = EMonaInput::KeyDown, .Key = EKey::F});
			EXPECT_FALSE(Focused);
			for (char C : std::string_view("brav"))
				Root.Dispatch({.Type = EMonaInput::Character, .Codepoint = static_cast<uint32>(C)});
			Tick();
			EXPECT_FALSE(FindLabel("Alpha"));
			EXPECT_TRUE(FindLabel("Bravo"));
			EXPECT_FALSE(Tree->HasFocus());
			Root.Dispatch({.Type = EMonaInput::KeyDown, .Key = EKey::Escape});
			Tick();
			EXPECT_TRUE(FindLabel("Alpha"));
			EXPECT_TRUE(FindLabel("Bravo"));
			Search->SetText("NoSuchActor");
			Tick();
			EXPECT_FALSE(FindLabel("Alpha"));
			EXPECT_FALSE(FindLabel("Bravo"));
			EXPECT_TRUE(FindLabel("No matching actors or folders."));
			ASSERT_TRUE(FindClearFilter());
			Click(*FindClearFilter());
			Tick();
			Context.GetMutableSelectionSet().SelectActor(Last);
			Tick();
			auto LastLabel = FindLabel("Bravo");
			ASSERT_TRUE(LastLabel);
			auto Row = Root.Pick(*LastLabel);
			while (Row && !std::dynamic_pointer_cast<MTableRowBase>(Row)) Row = Row->GetParent();
			ASSERT_TRUE(Row);
			EXPECT_TRUE(std::static_pointer_cast<MTableRowBase>(Row)->IsItemSelected());
			auto FirstLabel = FindLabel("Alpha");
			ASSERT_TRUE(FirstLabel);
			const auto Point = *FirstLabel;
			Allow = false;
			Click(Point);
			EXPECT_EQ(Context.GetPrimarySelectedActor(), Last);
			Allow = true;
			Click(Point);
			EXPECT_EQ(Context.GetPrimarySelectedActor(), First);
			ASSERT_TRUE(Root.Dispatch({.Type = EMonaInput::KeyDown, .Key = EKey::F}));
			EXPECT_EQ(Focused, First);
			Focused = nullptr;
			ASSERT_TRUE(Root.Dispatch({.Type = EMonaInput::KeyDown, .Key = EKey::End}));
			EXPECT_EQ(Context.GetPrimarySelectedActor(), Last);
			ASSERT_TRUE(First->SetActorLabel("Alpha changed"));
			Tick();
			ASSERT_TRUE(FindLabel("Alpha changed"));
			auto EyeAt = [&](FVector2f Label) -> std::string_view {
				for (float X = 1; X < Label.x; X += 2)
				{
					auto Image = std::dynamic_pointer_cast<MImage>(Root.Pick({X, Label.y + 6}));
					if (!Image) continue;
					const auto Name = Image->GetAccessibleText();
					if (Name == "Hidden" || Name == "Visible") return Name;
				}
				return {};
			};
			First->SetActorHiddenInGame(true);
			Tick();
			auto HiddenLabel = FindLabel("Alpha changed");
			ASSERT_TRUE(HiddenLabel);
			EXPECT_FALSE(Root.Pick(*HiddenLabel)->IsEnabled());
			EXPECT_EQ(EyeAt(*HiddenLabel), "Hidden");
			First->SetActorHiddenInGame(false);
			Tick();
			auto VisibleLabel = FindLabel("Alpha changed");
			ASSERT_TRUE(VisibleLabel);
			EXPECT_TRUE(Root.Pick(*VisibleLabel)->IsEnabled());
			EXPECT_EQ(EyeAt(*VisibleLabel), "Visible");
			ASSERT_TRUE(Root.Dispatch({EMonaInput::Down, *VisibleLabel}));
			ASSERT_TRUE(Root.SetContent(nullptr));
			Panel->Close();
			Root.Update();
			EXPECT_FALSE(Panel->GetTree());
			EXPECT_FALSE(Root.GetFocus());
			EXPECT_FALSE(Tree->GetTreeItemsSource()->IsCurrent());
			ASSERT_NO_FATAL_FAILURE(MountOutliner());
			Tick();
			Search->SetText("stale");
			Tick();
			EXPECT_TRUE(FindLabel("Alpha changed"));
			EXPECT_TRUE(FindLabel("Bravo"));
			EXPECT_EQ(Context.GetPrimarySelectedActor(), First);
			Context.SynchronizeWorld(nullptr);
			Tick();
			EXPECT_FALSE(FindLabel("Alpha changed"));
			EXPECT_FALSE(FindLabel("Bravo"));
			EXPECT_TRUE(FindLabel("No level is open."));
			Context.SynchronizeActiveWorld();
			Tick();
			EXPECT_TRUE(FindLabel("Alpha changed"));
			EXPECT_TRUE(FindLabel("Bravo"));
		}

		TEST_F(FMonaWorldOutlinerTests, NativeActivationRoutesShortcutsToOneSurface)
		{
			struct FPlatformWindow final : FGenericWindow
			{
				auto IsVisible() const -> bool override { return true; }
				auto GetWindowSize() const -> FIntPoint override { return {480, 360}; }
				auto GetViewportSize() const -> FIntPoint override { return GetWindowSize(); }
			};
			auto* Actor = Context.GetLevel()->SpawnActor<AActor>("Target");
			ASSERT_TRUE(Actor);
			Context.GetMutableSelectionSet().SelectActor(Actor);
			auto& App = Mona::FMonaApplication::Get();
			App.InitializeRenderer(std::make_unique<Mona::FMonaNullRenderer>());
			auto* Input = App.GetMessageHandler();
			auto Native = std::make_shared<FPlatformWindow>();
			auto Other = std::make_shared<FPlatformWindow>();
			auto Companion = std::make_shared<MWindow>();
			auto Field = std::make_shared<MEditableText>("", MEditableText::FCommit{});
			Companion->SetNativeWindow(Other);
			ASSERT_TRUE(Companion->SetContent(Field));
			ASSERT_TRUE(App.AddNativeWindow(Companion, false));
			ASSERT_TRUE(App.SetSurfaceDefaultFocus(Companion, Field));
			auto Window = std::make_shared<MWindow>();
			Window->SetNativeWindow(Native);
			ASSERT_TRUE(App.AddNativeWindow(Window, false));
			Companion->AddChildWindow(Window);
			int Activations = 0;
			Window->SetActivationHandler([&] { return ++Activations != 2; });
			Input->OnWindowFocus(Native, true);
			EXPECT_EQ(App.GetFocusedWindow(), Native);
			EXPECT_EQ(App.GetActiveTopLevelWindow(), Companion);
			ASSERT_TRUE(Window->SetContent(Panel->Content()));
			auto Tree = Panel->GetTree();
			auto Search = Panel->GetSearch();
			ASSERT_TRUE(App.SetSurfaceDefaultFocus(Window, Tree));
			ASSERT_FALSE(App.SetSurfaceDefaultFocus(Window, Field));
			App.PrepareSurfaces();
			EXPECT_TRUE(Tree->HasFocus());
			EXPECT_EQ(Tree->GetSelectedItems().size(), 1u);
			auto Key = [&](EKey Code, EKeyModFlags Mods = EKeyModFlags::None, bool Repeat = false) {
				EXPECT_TRUE(Input->OnKeyDown(Native, Code, Mods, Repeat));
				EXPECT_TRUE(Input->OnKeyUp(Native, Code, Mods));
			};
			ASSERT_TRUE(Tree->GetVisibleRow(1));
			const auto Bounds = Tree->GetVisibleRow(1)->GetArrangedGeometry().Clip;
			const FVector2d Point((Bounds.Min + Bounds.Max) * 0.5f);
			ASSERT_TRUE(Input->OnMouseDown(Native, EMouseButton::Right, Point, {}));
			ASSERT_TRUE(Input->OnMouseUp(Native, EMouseButton::Right, Point));
			App.PrepareSurfaces();
			EXPECT_FALSE(Tree->IsEffectivelyEnabled());
			Key(EKey::Escape);
			App.PrepareSurfaces();
			ASSERT_TRUE(Tree->HasFocus());
			Key(EKey::F, EKeyModFlags::Control);
			ASSERT_TRUE(Search->HasFocus());
			Key(EKey::F);
			Input->OnKeyChar(Native, 'f');
			EXPECT_EQ(Search->GetDraft(), "f");
			EXPECT_FALSE(Focused);
			Key(EKey::Escape);
			App.PrepareSurfaces();
			ASSERT_TRUE(Tree->HasFocus());
			Key(EKey::F, EKeyModFlags::Control);
			Input->OnKeyChar(Native, 'T');
			Key(EKey::Enter);
			App.PrepareSurfaces();
			EXPECT_EQ(Search->GetText(), "T");
			ASSERT_TRUE(Tree->HasFocus());
			Key(EKey::F, EKeyModFlags::None, true);
			EXPECT_FALSE(Focused);

			// A gain may arrive before the previous window reports its loss.
			Input->OnWindowFocus(Other, true);
			ASSERT_TRUE(Field->HasFocus());
			EXPECT_FALSE(Tree->HasFocus());
			Key(EKey::F);
			Key(EKey::Tab);
			Input->OnKeyChar(Native, 'x');
			EXPECT_FALSE(Window->HasFocusWithin());
			EXPECT_FALSE(Focused);
			Input->OnWindowFocus(Native, false);
			EXPECT_EQ(App.GetFocusedWindow(), Other);
			EXPECT_EQ(App.GetActiveTopLevelWindow(), Companion);
			Input->OnKeyChar(Other, 'y');
			EXPECT_EQ(Field->GetDraft(), "y");
			Input->OnWindowFocus(Other, false);
			EXPECT_FALSE(App.GetActiveTopLevelWindow());
			Input->OnWindowFocus(Native, true);
			EXPECT_EQ(Activations, 2);
			EXPECT_NE(App.GetFocusedWindow(), Native);
			Key(EKey::F);
			EXPECT_FALSE(Focused);
			Input->OnWindowFocus(Native, true);
			EXPECT_EQ(Activations, 3);
			EXPECT_FALSE(Field->HasFocus());
			ASSERT_TRUE(Tree->HasFocus());
			Key(EKey::F);
			EXPECT_EQ(Focused, Actor);
			EXPECT_EQ(Search->GetText(), "T");
			EXPECT_FALSE(Editor.GetTransactions()->CanUndo());
			ASSERT_TRUE(Window->SetContent(nullptr));
			Panel->Close();
			Window->RequestDestroyWindow();
			App.FlushPendingWindowDestroys();
		}

		TEST_F(FMonaWorldOutlinerTests, ReconcilesSameSizeSelectionsAndHiddenRows)
		{
			auto* Level = Context.GetLevel();
			auto* A = Level->SpawnActor<AActor>("Alpha");
			auto* B = Level->SpawnActor<AActor>("Bravo");
			auto* C = Level->SpawnActor<AActor>("Charlie");
			ASSERT_TRUE(A && B && C);
			ASSERT_NO_FATAL_FAILURE(MountOutliner());
			Tick();
			auto Tree = Panel->GetTree();
			auto& Selection = Context.GetMutableSelectionSet();
			Selection.SetSelectedActors({A, B}, A);
			Tick();
			const auto& Items = Tree->GetItemsSource()->GetItems();
			ASSERT_EQ(Items.size(), 4u);
			const auto First = Items[1], Second = Items[2], Third = Items[3];
			EXPECT_EQ(Tree->GetSelection().GetSelectorItem(), First);
			Selection.SetSelectedActors({B, C}, C);
			Tick();
			EXPECT_FALSE(Tree->GetSelection().IsSelected(First));
			EXPECT_TRUE(Tree->GetSelection().IsSelected(Second));
			EXPECT_TRUE(Tree->GetSelection().IsSelected(Third));
			EXPECT_EQ(Tree->GetSelection().GetSelectorItem(), Third);
			Selection.SetSelectedActors({B, C}, B);
			Tick();
			EXPECT_EQ(Tree->GetSelection().GetSelectorItem(), Second);
			Panel->GetSearch()->SetText("Bravo");
			Tick();
			EXPECT_EQ(Tree->GetSelectedItems(), std::vector{Second});
			EXPECT_EQ(Selection.GetSelectedActors().size(), 2u);
			Panel->GetSearch()->SetText("");
			Tick();
			EXPECT_EQ(Tree->GetSelection().GetSelectedCount(), 2);
			EXPECT_TRUE(Tree->GetSelection().IsSelected(Third));
		}

		TEST_F(FMonaWorldOutlinerTests, PrunesExternalDeletionAndReprojectsUndoWithoutSelectingRestoredActors)
		{
			auto* Level = Context.GetLevel();
			auto* A = Level->SpawnActor<AActor>("First");
			auto* B = Level->SpawnActor<AActor>("Last");
			ASSERT_TRUE(A && B);
			auto& Selection = Context.GetMutableSelectionSet();
			Selection.SetSelectedActors({A, B}, B);
			ASSERT_NO_FATAL_FAILURE(MountOutliner());
			Root.TickWidgets();
			auto Tree = Panel->GetTree();
			Root.Update();
			ASSERT_EQ(Tree->GetSelectedItems().size(), 2u);
			auto First = Tree->GetSelectedItems().front();
			int Events = 0;
			auto Handle = Selection.OnActorSelectionApplied.AddLambda([&](AActor*) { ++Events; });
			ASSERT_TRUE(Editor.GetActorEditor()->DestroyActors(*Level, {&B, 1}, {false}));
			Context.SynchronizeActiveWorld();
			Root.TickWidgets();
			Root.Update();
			EXPECT_EQ(Context.GetPrimarySelectedActor(), A);
			EXPECT_EQ(Tree->GetSelection().GetSelectorItem(), First);
			EXPECT_EQ(Tree->GetSelectedItems(), std::vector{First});
			ASSERT_TRUE(Editor.GetTransactions()->Undo());
			Context.SynchronizeActiveWorld();
			Root.TickWidgets();
			Root.Update();
			EXPECT_EQ(Tree->GetItemsSource()->GetItems().size(), 3u);
			EXPECT_EQ(Tree->GetSelectedItems(), std::vector{First});
			EXPECT_EQ(Events, 0);
			Selection.OnActorSelectionApplied.Remove(Handle);
		}

		TEST_F(FMonaWorldOutlinerTests, DropRulesControlAttachmentAndLevelDetachment)
		{
			auto* Level = Context.GetLevel();
			auto* Parent = Level->SpawnActor<AActor>("Parent");
			auto* Child = Level->SpawnActor<AActor>("Child");
			ASSERT_TRUE(Parent && Child);
			for (auto* Actor : {Parent, Child})
			{
				ASSERT_TRUE(Actor->AddInstanceComponent(DSceneComponent::StaticClass(), "Root"));
				FTransform Transform;
				Transform.Translation.x = Actor == Parent ? 10.0 : 3.0;
				ASSERT_TRUE(Actor->SetActorTransform(Transform));
			}
			ASSERT_NO_FATAL_FAILURE(MountOutliner());
			Tick();
			const auto Name = LevelDisplayName(Level);
			auto* History = Editor.GetTransactions();
			ASSERT_NO_FATAL_FAILURE(Drop("Child", "Parent"));
			EXPECT_EQ(Child->GetAttachParentActor(), Parent);
			EXPECT_DOUBLE_EQ(Child->GetActorTransform().Translation.x, 3.0);
			EXPECT_DOUBLE_EQ(Child->GetRootComponent()->GetRelativeTransform().Translation.x, -7.0);
			ASSERT_NO_FATAL_FAILURE(Drop("Child", Name));
			EXPECT_FALSE(Child->GetAttachParentActor());
			EXPECT_DOUBLE_EQ(Child->GetActorTransform().Translation.x, 3.0);
			ASSERT_NO_FATAL_FAILURE(ChooseOption(3, 1));
			ASSERT_NO_FATAL_FAILURE(Drop("Child", "Parent"));
			EXPECT_DOUBLE_EQ(Child->GetActorTransform().Translation.x, 13.0);
			EXPECT_DOUBLE_EQ(Child->GetRootComponent()->GetRelativeTransform().Translation.x, 3.0);
			ASSERT_NO_FATAL_FAILURE(ChooseOption(4, 1));
			ASSERT_NO_FATAL_FAILURE(Drop("Child", Name));
			EXPECT_FALSE(Child->GetAttachParentActor());
			EXPECT_DOUBLE_EQ(Child->GetActorTransform().Translation.x, 3.0);
			ASSERT_NO_FATAL_FAILURE(ChooseOption(3, 2));
			ASSERT_NO_FATAL_FAILURE(Drop("Child", "Parent"));
			EXPECT_DOUBLE_EQ(Child->GetActorTransform().Translation.x, 10.0);
			EXPECT_DOUBLE_EQ(Child->GetRootComponent()->GetRelativeTransform().Translation.x, 0.0);
			ASSERT_TRUE(History->Undo());
			Tick();
			EXPECT_FALSE(Child->GetAttachParentActor());
			EXPECT_DOUBLE_EQ(Child->GetActorTransform().Translation.x, 3.0);
			ASSERT_TRUE(History->Redo());
			Tick();
			EXPECT_EQ(Child->GetAttachParentActor(), Parent);
			EXPECT_DOUBLE_EQ(Child->GetActorTransform().Translation.x, 10.0);
		}

		TEST_F(FMonaWorldOutlinerTests, FolderDropsPreserveSelectedBranchesAndRejectCycles)
		{
			auto* Level = Context.GetLevel();
			auto* Parent = Level->SpawnActor<AActor>("Parent");
			auto* Child = Level->SpawnActor<AActor>("Child");
			auto* Destination = Level->SpawnActor<AActor>("Destination");
			ASSERT_TRUE(Parent && Child && Destination);
			for (auto* Actor : {Parent, Child, Destination})
				ASSERT_TRUE(Actor->AddInstanceComponent(DSceneComponent::StaticClass(), "Root"));
			ASSERT_TRUE(Child->AttachToActor(Parent));
			auto* Actors = Context.GetActorEditor();
			const auto Outer = Actors->CreateActorFolder(*Level, {}, {}, {false});
			const auto Inner = Actors->CreateActorFolder(*Level, {}, {}, {false});
			ASSERT_TRUE(Actors->RenameActorFolder(*Level, Outer, "Outer", {false}));
			ASSERT_TRUE(Actors->RenameActorFolder(*Level, Inner, "Inner", {false}));
			ASSERT_NO_FATAL_FAILURE(MountOutliner());
			Tick();
			ASSERT_NO_FATAL_FAILURE(Drop("Inner", "Outer"));
			EXPECT_EQ(Level->GetActorFolders().back().ParentId, Outer);
			ASSERT_NO_FATAL_FAILURE(Drop("Outer", "Inner", false));
			ASSERT_NO_FATAL_FAILURE(Drop("Inner", LevelDisplayName(Level)));
			EXPECT_FALSE(Level->GetActorFolders().back().ParentId.IsValid());
			Context.GetMutableSelectionSet().SetSelectedActors({Parent, Child}, Parent);
			Tick();
			ASSERT_NO_FATAL_FAILURE(Drop("Parent", "Destination"));
			EXPECT_EQ(Parent->GetAttachParentActor(), Destination);
			EXPECT_EQ(Child->GetAttachParentActor(), Parent);
			ASSERT_NO_FATAL_FAILURE(Drop("Parent", "Outer"));
			EXPECT_FALSE(Parent->GetAttachParentActor());
			EXPECT_EQ(Child->GetAttachParentActor(), Parent);
			EXPECT_EQ(Parent->GetFolderId(), Outer);
			EXPECT_EQ(Child->GetFolderId(), Outer);
			ASSERT_TRUE(Editor.GetTransactions()->Undo());
			Tick();
			EXPECT_EQ(Parent->GetAttachParentActor(), Destination);
			EXPECT_EQ(Child->GetAttachParentActor(), Parent);
			EXPECT_FALSE(Child->GetFolderId().IsValid());
		}

		TEST_F(FMonaWorldOutlinerTests, HoverExpandsAndEdgeScrollRecyclesSourceBeforeDelivery)
		{
			auto* Level = Context.GetLevel();
			std::vector<AActor*> Actors;
			for (int I = 0; I < 24; ++I)
			{
				auto* Actor = Level->SpawnActor<AActor>(std::format("Item{:02}", I));
				ASSERT_TRUE(Actor);
				ASSERT_TRUE(Actor->AddInstanceComponent(DSceneComponent::StaticClass(), "Root"));
				Actors.push_back(Actor);
			}
			ASSERT_TRUE(Actors[2]->AttachToActor(Actors[1]));
			ASSERT_NO_FATAL_FAILURE(MountOutliner());
			Tick();
			auto Tree = Panel->GetTree();
			ASSERT_FALSE(FindLabel("Item02"));
			FVector2f End;
			ASSERT_NO_FATAL_FAILURE(StartDrag("Item00", "Item01", End));
			for (int I = 0; I < 6; ++I) Root.Update(0.1f);
			EXPECT_TRUE(FindLabel("Item02"));
			EXPECT_FALSE(Actors.front()->GetAttachParentActor());
			EXPECT_FALSE(Editor.GetTransactions()->CanUndo());
			End.y = Tree->GetArrangedGeometry().Clip.Max.y - 1.f;
			Root.Dispatch({EMonaInput::Move, End});
			for (int I = 0; I < 30; ++I) Root.Update(0.1f);
			ASSERT_TRUE(Root.IsDragDropping());
			EXPECT_FALSE(Tree->GetVisibleRow(1));
			ASSERT_TRUE(FindLabel("Item23"));
			Root.Dispatch({EMonaInput::Up, End});
			Tick();
			EXPECT_EQ(Actors.front()->GetAttachParentActor(), Actors.back());
			ASSERT_TRUE(Editor.GetTransactions()->Undo());
			EXPECT_FALSE(Actors.front()->GetAttachParentActor());
			EXPECT_FALSE(Editor.GetTransactions()->CanUndo());
		}

		TEST_F(FMonaWorldOutlinerTests, DragCancellationAndStaleSourcesLeaveNoHistory)
		{
			auto* Level = Context.GetLevel();
			auto* A = Level->SpawnActor<AActor>("Alpha");
			auto* B = Level->SpawnActor<AActor>("Bravo");
			ASSERT_TRUE(A && B);
			for (auto* Actor : {A, B}) ASSERT_TRUE(Actor->AddInstanceComponent(DSceneComponent::StaticClass(), "Root"));
			ASSERT_NO_FATAL_FAILURE(MountOutliner());
			Tick();
			FVector2f End;
			ASSERT_NO_FATAL_FAILURE(StartDrag("Alpha", "Bravo", End));
			PressKey(EKey::Escape);
			EXPECT_FALSE(Root.IsDragDropping());
			ASSERT_NO_FATAL_FAILURE(StartDrag("Alpha", "Bravo", End));
			Root.CancelInteraction();
			EXPECT_FALSE(Root.IsDragDropping());
			ASSERT_NO_FATAL_FAILURE(StartDrag("Alpha", "Bravo", End));
			Allow = false;
			Root.Dispatch({EMonaInput::Up, End});
			Allow = true;
			EXPECT_FALSE(A->GetAttachParentActor());
			ASSERT_NO_FATAL_FAILURE(StartDrag("Alpha", "Bravo", End));
			ASSERT_TRUE(Root.SetContent(nullptr));
			Panel->Close();
			Tick();
			EXPECT_FALSE(Root.IsDragDropping());
			ASSERT_NO_FATAL_FAILURE(MountOutliner());
			Tick();
			ASSERT_NO_FATAL_FAILURE(StartDrag("Alpha", "Bravo", End));
			std::string Error;
			ASSERT_TRUE(Context.EditorHost->StartPlaySession(Level, &Error)) << Error;
			Context.SynchronizeActiveWorld();
			Tick();
			EXPECT_FALSE(Root.IsDragDropping());
			Root.Dispatch({EMonaInput::Up, End});
			EXPECT_FALSE(A->GetAttachParentActor());
			Context.EditorHost->RequestStopPlaySession();
			Context.EditorHost->Tick(0.0f, false);
			Context.SynchronizeActiveWorld();
			EXPECT_FALSE(Editor.GetTransactions()->CanUndo());
		}

		TEST_F(FMonaWorldOutlinerTests, RejectsStaleKeysDuringPlayTransitions)
		{
			auto* Level = Context.GetLevel();
			auto* Actor = Level->SpawnActor<AActor>("PlayTarget");
			ASSERT_TRUE(Actor);
			Context.GetMutableSelectionSet().SelectActor(Actor);
			ASSERT_NO_FATAL_FAILURE(MountOutliner());
			Tick();
			auto Tree = Panel->GetTree();
			auto Before = Tree->GetTreeItemsSource();
			PressKey(EKey::F2);
			ASSERT_TRUE(FindLabel("Rename Actor"));
			TypeName(U"MustNotCommit");
			std::string Error;
			ASSERT_TRUE(Context.EditorHost->StartPlaySession(Level, &Error)) << Error;
			PressKey(EKey::Enter);
			EXPECT_EQ(Actor->GetActorLabel(), "PlayTarget");
			EXPECT_FALSE(FindLabel("Rename Actor"));
			auto Press = [&](EKey Key) { Root.Dispatch({.Type = EMonaInput::KeyDown, .Key = Key}); };
			Press(EKey::H);
			EXPECT_FALSE(Actor->IsHidden());
			Press(EKey::F);
			EXPECT_FALSE(Focused);
			Context.SynchronizeActiveWorld();
			Tick();
			EXPECT_FALSE(Before->IsCurrent());
			ASSERT_TRUE(Context.IsReadOnly());
			EXPECT_TRUE(Tree->GetSelectedItems().empty());
			auto* Copy = Context.GetWorld()->FindActorByName(Actor->GetFName());
			ASSERT_TRUE(Copy);
			Context.GetMutableSelectionSet().SelectActor(Copy);
			Tick();
			PressKey(EKey::F2);
			EXPECT_FALSE(FindLabel("Rename Actor"));
			Press(EKey::H);
			EXPECT_FALSE(Copy->IsHidden());
			EXPECT_FALSE(Commands->Outliner.CanExecuteAction(Commands->ShowAll));
			Press(EKey::F);
			EXPECT_EQ(Focused, Copy);
			Focused = nullptr;
			auto PlaySource = Tree->GetTreeItemsSource();
			Context.EditorHost->RequestStopPlaySession();
			Context.EditorHost->Tick(0.0f, false);
			Press(EKey::F);
			EXPECT_FALSE(Focused);
			Context.SynchronizeActiveWorld();
			Tick();
			EXPECT_FALSE(Context.IsReadOnly());
			EXPECT_FALSE(PlaySource->IsCurrent());
			EXPECT_TRUE(Tree->GetSelectedItems().empty());
			Press(EKey::Home);
			EXPECT_EQ(Context.GetPrimarySelectedActor(), Actor);
			EXPECT_FALSE(Editor.GetTransactions()->CanUndo());
		}

		TEST_F(FMonaWorldOutlinerTests, BoundedRowsAcrossScrollFilterResizeAndReveal)
		{
			auto* Level = Context.GetLevel();
			ASSERT_NO_FATAL_FAILURE(MountOutliner());
			auto Tree = Panel->GetTree();
			int32 Created = 0;
			for (int32 Count : {1000, 10000})
			{
				AActor* Last = nullptr;
				while (Created < Count)
				{
					Last = Level->SpawnActor<AActor>(std::format("Item{:05}", ++Created));
					ASSERT_TRUE(Last);
				}
				Tick();
				auto Check = [&] {
					const auto Metrics = Tree->GetScrollMetrics();
					EXPECT_GT(Metrics.Viewport, 0);
					EXPECT_GT(Tree->GetRealizedRows().size(), 0u);
					EXPECT_LE(Tree->GetRealizedRows().size(), size_t(std::ceil(Metrics.Viewport / Tree->GetLineHeight())) + 1);
				};
				ASSERT_EQ(Tree->GetItemsSource()->GetItems().size(), Count + 1);
				Check();
				const auto Source = Tree->GetTreeItemsSource();
				const auto LevelId = Source->GetRoots().front();
				ASSERT_TRUE(Tree->SetItemExpansion(LevelId, false));
				Tick();
				ASSERT_EQ(Tree->GetRealizedRows().size(), 1u);
				using Clock = std::chrono::steady_clock;
				const auto Begin = Clock::now();
				const bool Expanded = Tree->SetItemExpansion(LevelId, true);
				const auto Projected = Clock::now();
				Root.Update();
				const auto Mounted = Clock::now();
				ASSERT_TRUE(Expanded);
				std::printf("Outliner count=%d mounted=%zu projection_us=%lld layout_us=%lld\n", Count,
					Tree->GetRealizedRows().size(), static_cast<long long>(std::chrono::duration_cast<std::chrono::microseconds>(Projected - Begin).count()),
					static_cast<long long>(std::chrono::duration_cast<std::chrono::microseconds>(Mounted - Projected).count()));
				Check();
				Context.GetMutableSelectionSet().SelectActor(Last);
				Tick();
				Check();
				EXPECT_TRUE(Tree->GetVisibleRow(Count));
				EXPECT_TRUE(FindLabel(Last->GetActorLabel()));
				EXPECT_EQ(Tree->GetTreeItemsSource(), Source);
				if (Count == 10000)
				{
					Durin::Tests::CheckMonaUpdates(Root, [&](int I) {
						Last->SetHidden(I % 2 == 0);
						return FVector2f{480, 360};
					}, [&](int I) {
						auto Point = FindLabel(Last->GetActorLabel());
						ASSERT_TRUE(Point);
						EXPECT_EQ(Root.Pick(*Point)->IsEnabled(), I % 2 != 0);
						EXPECT_EQ(Context.GetPrimarySelectedActor(), Last);
					});
				}
				Tree->SetScrollOffset(0);
				Tick();
				EXPECT_TRUE(Tree->GetVisibleRow(0));
				EXPECT_FALSE(Tree->GetVisibleRow(Count));
				Tree->SetScrollOffset(Tree->GetScrollMetrics().MaxOffset());
				Tick();
				EXPECT_TRUE(Tree->GetVisibleRow(Count));
				ASSERT_TRUE(Root.SetSurface({480, 720}, 1));
				Tick();
				Check();
				Panel->GetSearch()->SetText(Last->GetActorLabel());
				Tick();
				EXPECT_EQ(Tree->GetRealizedRows().size(), 2u);
				Panel->GetSearch()->SetText("");
				Tick();
				Check();
				EXPECT_EQ(Tree->GetItemsSource()->GetItems().size(), Count + 1);
				Context.GetMutableSelectionSet().ClearSelection();
				ASSERT_TRUE(Root.SetSurface({480, 360}, 1));
				Tree->SetScrollOffset(0);
				Tick();
			}
		}
	}
}
