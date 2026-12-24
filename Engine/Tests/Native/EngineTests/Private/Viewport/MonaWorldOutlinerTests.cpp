#include "Panels/MonaWorldOutliner.h"
#include "Panels/WorldOutlinerPanel.h"
#include "Actors/CameraActor.h"
#include "Components/SceneComponent.h"
#include "ThirdParty/ImGui/imgui_internal.h"
#include "Workspace/LevelEditorCommands.h"

#include "Application/MonaApplication.h"
#include "MonaImGui.h"
#include "MonaImGuiCommands.h"
#include "ApplicationCoreGlobals.h"
#include "CoreGlobals.h"
#include "Actors/EditorActorSubsystem.h"
#include "Editor/EditorEngine.h"
#include "Rendering/MonaSurface.h"
#include "Editor/EditorActorSubsystemTestSupport.h"
#include "Engine/Actor.h"
#include "Engine/Level.h"
#include "Engine/World.h"
#include "Widgets/MControls.h"
#include "Widgets/MonaWidgetRoot.h"
#include "Widgets/MTreeView.h"
#include "Widgets/MWindow.h"
#include "Workspace/LevelEditorContext.h"

#include <gtest/gtest.h>

namespace Durin::LevelEditor
{
	// Drive the same state changes as the immediate controls without depending on theme-specific pixel positions.
	struct FOutlinerComparison
	{
		static auto Expand(FWorldOutlinerPanel& Panel, bool Open) -> void { Panel.Hierarchy.SetAllExpanded(Open); }
		static auto Filter(FWorldOutlinerPanel& Panel, std::string_view Text) -> void
		{
			std::ranges::copy(Text, Panel.SearchText.begin());
			Panel.SearchText[Text.size()] = 0;
		}
		static auto SelectRange(FWorldOutlinerPanel& Panel) -> void { Panel.RangeSelection.RequestRange(Panel.VisibleActors.back()); }
		static auto Count(const FWorldOutlinerPanel& Panel) -> size_t { return Panel.VisibleActors.size(); }
	};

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
			std::shared_ptr<MWindow> Window = std::make_shared<MWindow>();
			const AActor* Focused = nullptr;
			bool Allow = true;
			std::shared_ptr<FLevelEditorCommands> Commands = std::make_shared<FLevelEditorCommands>(Context,
				[this](const AActor* Actor) { Focused = Actor; });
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
				ASSERT_TRUE(Root.SetContent(Window));
			}

			auto TearDown() -> void override
			{
				Panel->Close();
				Root.SetContent(nullptr);
				if (!OwnsApplication) return;
				Mona::FMonaApplication::Shutdown();
				GApp = std::move(Previous);
				GIsRequestingExit = PreviousExit;
			}

			auto Tick() -> void
			{
				Panel->Refresh();
				Root.Update();
				Panel->Refresh();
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

			auto Click(FVector2f Point) -> void
			{
				ASSERT_TRUE(Root.Dispatch({EMonaInput::Down, Point}));
				Root.Dispatch({EMonaInput::Up, Point});
			}
		};

		class FOutlinerPanelComparison : public FMonaWorldOutlinerTests, public testing::WithParamInterface<std::pair<int, bool>> {};

		TEST_P(FOutlinerPanelComparison, Replay)
		{
			const auto [Count, Nested] = GetParam();
			const char* Prefix = std::getenv("DURIN_OUTLINER_COMPARE");
			if (!Prefix && Count > 64) GTEST_SKIP() << "Set DURIN_OUTLINER_COMPARE to a fresh absolute output prefix.";
			const bool Capture = Prefix && Count > 64;
			std::ofstream Out;
			if (Capture)
			{
				Out.open(std::format("{}-{}-{}.csv", Prefix, Count, Nested ? "nested" : "wide"), std::ios::out | std::ios::noreplace);
				ASSERT_TRUE(Out);
				Out << "pair,host,action,sample,cpu_us\n";
			}
			ASSERT_TRUE(Root.SetSurface({480, 720}, 1));
			auto* Level = Context.GetLevel();
			std::vector<AActor*> Actors;
			for (int I = 0; I < Count; ++I)
			{
				const auto Name = std::format("Actor {:05}", I);
				auto* Actor = I == Count - 1 ? Level->SpawnActor<ACameraActor>(Name) : Level->SpawnActor<AActor>(Name);
				ASSERT_TRUE(Actor);
				ASSERT_TRUE(Actor->SetActorLabel(Name));
				if (!Actor->GetRootComponent()) ASSERT_TRUE(Actor->AddInstanceComponent(DSceneComponent::StaticClass(), "Root"));
				if (Nested && I) ASSERT_TRUE(Actor->AttachToActor(Actors[(I - 1) / 4]));
				Actors.push_back(Actor);
			}

			const int Samples = Capture ? 35 : 7;
			for (int Pair = 1; Pair <= (Capture ? 3 : 1); ++Pair)
			for (bool Retained : {Pair == 2, Pair != 2})
			{
				SCOPED_TRACE(std::format("pair={} retained={}", Pair, Retained));
				Context.GetMutableSelectionSet().ClearSelection();
				std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> Gui(nullptr, ImGui::DestroyContext);
				std::unique_ptr<FWorldOutlinerPanel> Immediate;
				ImGuiWindow* Body = nullptr;
				if (Retained)
				{
					ASSERT_TRUE(Panel->Attach(Window));
					Tick();
				}
				else
				{
					Gui.reset(ImGui::CreateContext());
					auto& IO = ImGui::GetIO();
					IO.DisplaySize = {480, 720};
					IO.IniFilename = nullptr;
					IO.Fonts->Build();
					Immediate = std::make_unique<FWorldOutlinerPanel>(Context, nullptr, Commands, nullptr);
				}
				auto Tree = Panel->GetTree();
				const auto Frame = [&] {
					if (Retained)
					{
						Panel->Refresh();
						Root.Update();
					}
					else
					{
						ImGui::NewFrame();
						ImGui::SetNextWindowPos({0, 0});
						ImGui::SetNextWindowSize({480, 720});
						Immediate->Draw(Context);
						ImGui::Render();
					}
				};
				Frame();
				if (!Retained)
				{
					for (auto* Child : Gui->Windows)
						if (std::string_view(Child->Name).contains("OutlinerHierarchy")) Body = Child;
					ASSERT_TRUE(Body);
				}
				const auto Expand = Retained ? FindLabel("Expand all") : std::optional<FVector2f>{};
				const auto Collapse = Retained ? FindLabel("Collapse all") : std::optional<FVector2f>{};
				if (Retained) ASSERT_TRUE(Expand && Collapse);
				const auto SetOpen = [&](bool Open) {
					if (Retained) Click(Open ? *Expand : *Collapse);
					else FOutlinerComparison::Expand(*Immediate, Open);
				};
				const auto Rows = [&] {
					return Retained ? Tree->GetItemsSource()->GetItems().size() - 1 : FOutlinerComparison::Count(*Immediate);
				};
				const auto Measure = [&](const char* Action, int Sample, auto Apply) {
					const auto Start = std::chrono::steady_clock::now();
					Apply();
					Frame();
					const auto Elapsed = std::chrono::steady_clock::now() - Start;
					if (Capture) Out << Pair << ',' << (Retained ? "mona" : "imgui") << ',' << Action << ',' << Sample
						<< ',' << std::chrono::duration<double, std::micro>(Elapsed).count() << '\n';
				};
				SetOpen(true);
				for (int I = 0; I < (Capture ? 120 : 3); ++I) Frame();
				ASSERT_EQ(Rows(), Count);
				for (int I = 0; I < (Capture ? 600 : 1); ++I) Measure("idle", I, [] {});
				// Idle frames warm only the top rows. Repeat exactly the same route
				// so the steady pass has already visited every sampled viewport.
				for (const char* Action : {"scroll_first", "scroll_steady"})
				{
					for (int I = 0; I < Samples; ++I)
					{
						const float Position = 1.f - std::abs(2.f * I / (Samples - 1) - 1.f);
						Measure(Action, I, [&] {
							if (Retained) Tree->SetScrollOffset(Position * Tree->GetScrollMetrics().MaxOffset());
							else ImGui::SetScrollY(Body, Position * Body->ScrollMax.y);
						});
						if (I == Samples / 2) EXPECT_GT(Retained ? Tree->GetScrollMetrics().Offset : Body->Scroll.y, 0.f);
					}
					EXPECT_FLOAT_EQ(Retained ? Tree->GetScrollMetrics().Offset : Body->Scroll.y, 0.f);
				}
				for (int I = 0; I < Samples; ++I)
				{
					const auto Text = std::string_view("camera").substr(0, (I + 1) % 7);
					Measure("filter", I, [&] {
						if (Retained) Panel->GetSearch()->SetText(std::string(Text));
						else FOutlinerComparison::Filter(*Immediate, Text);
					});
					if (Text == "camera") ASSERT_TRUE(Rows() > 0 && Rows() < Count);
					if (Text.empty()) ASSERT_EQ(Rows(), Count);
				}
				for (int I = 0; I < Samples; ++I)
				{
					SetOpen(false);
					Frame();
					ASSERT_EQ(Rows(), 0u);
					Measure("expand", I, [&] { SetOpen(true); });
					ASSERT_EQ(Rows(), Count);
				}
				if (Tree) Tree->RequestFocus();
				for (int I = 0; I < Samples; ++I)
				{
					Context.GetMutableSelectionSet().SelectActor(Actors.front());
					Frame();
					Measure("range", I, [&] {
						if (Retained) Root.Dispatch({.Type = EMonaInput::KeyDown, .Key = EKey::End, .Mods = EKeyModFlags::Shift});
						else FOutlinerComparison::SelectRange(*Immediate);
					});
					ASSERT_EQ(Context.GetSelectedActors().size(), Count);
				}
				Context.GetMutableSelectionSet().ClearSelection();
				auto* Last = Actors.back();
				if (Nested) ASSERT_TRUE(Last->DetachFromActor());
				Frame();
				for (int I = 0; I < Samples; ++I)
				{
					ASSERT_TRUE(I % 2 ? Last->DetachFromActor() : Last->AttachToActor(Actors.front()));
					Measure("move", I, [] {});
					ASSERT_EQ(Rows(), Count);
				}
				ASSERT_TRUE(Last->DetachFromActor());
				if (Nested) ASSERT_TRUE(Last->AttachToActor(Actors[(Count - 2) / 4]));
				Panel->Close();
				Root.Update();
				if (Capture) ASSERT_TRUE(Out.flush());
			}
		}

		INSTANTIATE_TEST_SUITE_P(Outliner, FOutlinerPanelComparison,
			testing::Values(std::pair{64, true}, std::pair{1000, false}, std::pair{1000, true},
				std::pair{10000, false}, std::pair{10000, true}));

		TEST_F(FMonaWorldOutlinerTests, LiveBindingsDriveMountedTreeAndImmediateBackend)
		{
			auto* First = Context.GetLevel()->SpawnActor<AActor>("Alpha");
			auto* Last = Context.GetLevel()->SpawnActor<AActor>("Bravo");
			ASSERT_TRUE(First && Last);
			Context.GetMutableSelectionSet().SelectActor(First);
			ASSERT_TRUE(Panel->Attach(Window));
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

			const std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> ImContext(ImGui::CreateContext(), ImGui::DestroyContext);
			auto& IO = ImGui::GetIO();
			IO.DisplaySize = {640, 480};
			IO.IniFilename = nullptr;
			IO.Fonts->Build();
			IO.AddKeyEvent(ImGuiMod_Ctrl, true);
			IO.AddKeyEvent(ImGuiKey_G, true);
			ImGui::NewFrame();
			EXPECT_STREQ(MonaImGui::GetCommandShortcut(Commands->FocusSelection), "Ctrl+G");
			EXPECT_TRUE(MonaImGui::IsCommandPressed(Commands->FocusSelection));
			EXPECT_TRUE(Registry.SetActiveChord(Commands->FocusSelection, {}));
			EXPECT_FALSE(MonaImGui::GetCommandShortcut(Commands->FocusSelection));
			EXPECT_FALSE(MonaImGui::IsCommandPressed(Commands->FocusSelection));
			ImGui::EndFrame();
		}

		TEST_F(FMonaWorldOutlinerTests, SearchFocusSelectionAndReopen)
		{
			auto* Level = Context.GetLevel();
			auto* First = Level->SpawnActor<AActor>("Alpha");
			auto* Last = Level->SpawnActor<AActor>("Bravo");
			ASSERT_TRUE(First && Last);
			ASSERT_TRUE(Panel->Attach(Window));
			Tick();
			auto Tree = Panel->GetTree();
			auto Search = Panel->GetSearch();
			ASSERT_TRUE(FindLabel("Collapse all"));
			Click(*FindLabel("Collapse all"));
			Tick();
			ASSERT_EQ(Tree->GetRealizedRows().size(), 1u);
			ASSERT_TRUE(FindLabel("Expand all"));
			Click(*FindLabel("Expand all"));
			Tick();
			ASSERT_EQ(Tree->GetRealizedRows().size(), 3u);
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
			EXPECT_EQ(Tree->GetRealizedRows().size(), 2u);
			EXPECT_FALSE(Tree->HasFocus());
			Root.Dispatch({.Type = EMonaInput::KeyDown, .Key = EKey::Escape});
			Tick();
			ASSERT_EQ(Tree->GetRealizedRows().size(), 3u);
			Search->SetText("NoSuchActor");
			Tick();
			EXPECT_EQ(Tree->GetRealizedRows().size(), 1u);
			EXPECT_TRUE(FindLabel("No matching actors or folders."));
			ASSERT_TRUE(FindLabel("Clear"));
			Click(*FindLabel("Clear"));
			Tick();
			Context.GetMutableSelectionSet().SelectActor(Last);
			Tick();
			ASSERT_TRUE(Tree->GetVisibleRow(2));
			EXPECT_TRUE(std::static_pointer_cast<MTableRowBase>(Tree->GetVisibleRow(2))->IsItemSelected());
			FVector2f Point{};
			for (int Y = 0; Y < 360; ++Y)
				if (Tree->GetVisibleRow(1)->ContainsWidget(Root.Pick({86.f, float(Y)})))
				{
					Point = {86.f, float(Y) + 10};
					break;
				}
			ASSERT_GT(Point.y, 0);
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
			auto LabelPosition = FindLabel("Alpha changed");
			ASSERT_TRUE(LabelPosition);
			auto Label = Root.Pick(*LabelPosition);
			First->SetActorHiddenInGame(true);
			Tick();
			EXPECT_FALSE(Label->IsEnabled());
			First->SetActorHiddenInGame(false);
			Tick();
			ASSERT_TRUE(Root.Dispatch({EMonaInput::Down, Point}));
			Window->RequestCloseWindow();
			Root.Update();
			EXPECT_FALSE(Panel->IsOpen());
			EXPECT_FALSE(Root.GetFocus());
			EXPECT_FALSE(Tree->GetTreeItemsSource()->IsCurrent());
			ASSERT_TRUE(Panel->Attach(Window));
			Tick();
			EXPECT_NE(Panel->GetTree(), Tree);
			Search->SetText("stale");
			Tick();
			EXPECT_EQ(Panel->GetTree()->GetRealizedRows().size(), 3u);
			EXPECT_EQ(Context.GetPrimarySelectedActor(), First);
			Context.SynchronizeWorld(nullptr);
			Tick();
			EXPECT_TRUE(Panel->GetTree()->GetRealizedRows().empty());
			EXPECT_TRUE(FindLabel("No level is open."));
			Context.SynchronizeActiveWorld();
			Tick();
			EXPECT_EQ(Panel->GetTree()->GetRealizedRows().size(), 3u);
		}

		TEST_F(FMonaWorldOutlinerTests, NativeActivationRoutesShortcutsToOneSurface)
		{
			struct FPlatformWindow final : FGenericWindow
			{
				auto GetWindowSize() const -> FIntPoint override { return {480, 360}; }
				auto GetViewportSize() const -> FIntPoint override { return GetWindowSize(); }
			};
			auto* Actor = Context.GetLevel()->SpawnActor<AActor>("Target");
			ASSERT_TRUE(Actor);
			Context.GetMutableSelectionSet().SelectActor(Actor);
			auto& App = Mona::FMonaApplication::Get();
			auto* Input = App.GetMessageHandler();
			auto Native = std::make_shared<FPlatformWindow>();
			auto Other = std::make_shared<FPlatformWindow>();
			auto Companion = std::make_shared<MWindow>();
			auto Field = std::make_shared<MEditableText>("", MEditableText::FCommit{});
			Companion->SetNativeWindow(Other);
			ASSERT_TRUE(Companion->SetContent(Field));
			ASSERT_TRUE(App.AddSurfaceWindow(Companion, [](Mona::FSurfacePacket) {}));
			ASSERT_TRUE(App.SetSurfaceDefaultFocus(Companion, Field));
			ASSERT_TRUE(Root.SetContent(nullptr));
			Window->SetNativeWindow(Native);
			ASSERT_TRUE(App.AddSurfaceWindow(Window, [](Mona::FSurfacePacket) {}));
			Companion->AddChildWindow(Window);
			Input->OnWindowFocus(Native, true);
			EXPECT_EQ(App.GetFocusedWindow(), Native);
			EXPECT_EQ(App.GetActiveTopLevelWindow(), Companion);
			ASSERT_TRUE(Panel->Attach(Window));
			auto Tree = Panel->GetTree();
			auto Search = Panel->GetSearch();
			ASSERT_FALSE(App.SetSurfaceDefaultFocus(Window, Field));
			App.PrepareSurfaces();
			EXPECT_TRUE(Tree->HasFocus());
			EXPECT_EQ(Tree->GetSelectedItems().size(), 1u);
			auto Key = [&](EKey Code, EKeyModFlags Mods = EKeyModFlags::None, bool Repeat = false) {
				EXPECT_TRUE(Input->OnKeyDown(Native, Code, Mods, Repeat));
				EXPECT_TRUE(Input->OnKeyUp(Native, Code, Mods));
			};
			Key(EKey::F, EKeyModFlags::Control);
			ASSERT_TRUE(Search->HasFocus());
			Key(EKey::F);
			Input->OnKeyChar(Native, 'f');
			EXPECT_EQ(Search->GetDraft(), "f");
			EXPECT_FALSE(Focused);
			Key(EKey::Escape);
			Panel->Refresh();
			App.PrepareSurfaces();
			ASSERT_TRUE(Tree->HasFocus());
			Key(EKey::F, EKeyModFlags::Control);
			Input->OnKeyChar(Native, 'T');
			Key(EKey::Enter);
			Panel->Refresh();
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
			EXPECT_FALSE(Field->HasFocus());
			ASSERT_TRUE(Tree->HasFocus());
			Key(EKey::F);
			EXPECT_EQ(Focused, Actor);
			EXPECT_EQ(Search->GetText(), "T");
			EXPECT_FALSE(Editor.GetTransactions()->CanUndo());
			Panel->Close();
			App.FlushPendingWindowDestroys();
		}

		TEST_F(FMonaWorldOutlinerTests, ReconcilesSameSizeSelectionsAndHiddenRows)
		{
			auto* Level = Context.GetLevel();
			auto* A = Level->SpawnActor<AActor>("Alpha");
			auto* B = Level->SpawnActor<AActor>("Bravo");
			auto* C = Level->SpawnActor<AActor>("Charlie");
			ASSERT_TRUE(A && B && C);
			ASSERT_TRUE(Panel->Attach(Window));
			Tick();
			auto Tree = Panel->GetTree();
			auto& Selection = Context.GetMutableSelectionSet();
			Selection.SetSelectedActors({A, B}, A);
			Tick();
			const auto Items = Tree->GetItemsSource()->GetItems();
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
			ASSERT_TRUE(Panel->Attach(Window));
			auto Tree = Panel->GetTree();
			Root.Update();
			ASSERT_EQ(Tree->GetSelectedItems().size(), 2u);
			auto First = Tree->GetSelectedItems().front();
			int Events = 0;
			auto Handle = Selection.OnActorSelectionApplied.AddLambda([&](AActor*) { ++Events; });
			ASSERT_TRUE(Editor.GetActorEditor()->DestroyActors(*Level, {&B, 1}, {false}));
			Context.SynchronizeActiveWorld();
			Panel->Refresh();
			Root.Update();
			EXPECT_EQ(Context.GetPrimarySelectedActor(), A);
			EXPECT_EQ(Tree->GetSelection().GetSelectorItem(), First);
			EXPECT_EQ(Tree->GetSelectedItems(), std::vector{First});
			ASSERT_TRUE(Editor.GetTransactions()->Undo());
			Context.SynchronizeActiveWorld();
			Panel->Refresh();
			Root.Update();
			EXPECT_EQ(Tree->GetItemsSource()->GetItems().size(), 3u);
			EXPECT_EQ(Tree->GetSelectedItems(), std::vector{First});
			EXPECT_EQ(Events, 0);
			Selection.OnActorSelectionApplied.Remove(Handle);
		}

		TEST_F(FMonaWorldOutlinerTests, RejectsStaleKeysDuringPlayTransitions)
		{
			auto* Level = Context.GetLevel();
			auto* Actor = Level->SpawnActor<AActor>("PlayTarget");
			ASSERT_TRUE(Actor);
			Context.GetMutableSelectionSet().SelectActor(Actor);
			ASSERT_TRUE(Panel->Attach(Window));
			Tick();
			auto Tree = Panel->GetTree();
			auto Before = Tree->GetTreeItemsSource();
			std::string Error;
			ASSERT_TRUE(Context.EditorHost->StartPlaySession(Level, &Error)) << Error;
			auto Press = [&](EKey Key) { Root.Dispatch({.Type = EMonaInput::KeyDown, .Key = Key}); };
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
			ASSERT_TRUE(Panel->Attach(Window));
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
