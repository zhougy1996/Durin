#include "Workspace/DockSettings.h"
#include "Workspace/LevelDockProfile.h"
#include "Framework/DockSpawners.h"
#include "Misc/FileHelper.h"
#include "NativeTestSupport.h"
#include "Application/MonaApplication.h"
#include "Rendering/MonaNullRenderer.h"
#include "Application/MonaInputBindingManager.h"
#include "Application/MonaUICommandList.h"
#include "Application/GenericApplication.h"
#include "ApplicationCoreGlobals.h"
#include "CoreGlobals.h"
#include "Docking/MDockingArea.h"
#include "Docking/TabManager.h"
#include "EditorStyle.h"
#include "Rendering/MonaSurfaceSubmission.h"
#include "Widgets/MWindow.h"
#include "Widgets/MControls.h"
#include "Widgets/MonaWidgetRoot.h"
#include "Widgets/MWidget.h"
#include "gtest/gtest.h"

namespace Durin::MainFrame
{
	namespace
	{
		using namespace Dock;
		const FEnvironment Env{1600, 900, {{"Main", 1600, 900}, {"Side", 2400, 1200}}};
		const FKey Details{"LevelEditor", "Details"};
		const FKey Outliner{"LevelEditor", "Outliner"};
		const FKey Viewport{"LevelEditor", "Viewport"};

		class FDockProfileTests : public ::testing::Test
		{
		protected:
			FFilePath Directory = Testing::CreateTestFixtureDirectory("DockSettings");
			FFilePath File = Directory / "Level.dock";
			FProfile Level = LevelEditor::MakeDockProfile();

			auto TearDown() -> void override { Testing::RemoveTestWorkDirectory(Directory); }
			auto Read() -> std::string { return FFileHelper::LoadFileToString(File).value(); }
			auto Write(const std::string& Text) -> void
			{
				ASSERT_TRUE(FFileHelper::SaveArrayToFile(std::as_bytes(std::span(Text)), File));
			}
		};

		TEST_F(FDockProfileTests, ForegroundChangesPreserveOtherPanelsAndRollBackFailedPublication)
		{
			FMonaWidgetRoot Root;
			auto Scene = std::make_shared<MSizeBox>();
			auto Tree = std::make_shared<MSizeBox>();
			auto Form = std::make_shared<MSizeBox>();
			int SceneOpens = 0;
			auto View = std::make_shared<MDockingArea>(Level, [&](const FKey& Key) {
				if (Key == Viewport) ++SceneOpens;
				return Key == Viewport ? Scene : Key == Outliner ? Tree : Form;
			}, MDockingArea::FRequest{});
			ASSERT_TRUE(Root.SetContent(View));
			auto Node = Split(EKind::Horizontal, .7, Stack(Viewport), Stack(Outliner));
			auto& Inspector = Node.Children[1];
			Inspector.Tabs.push_back(Details);
			ASSERT_TRUE(View->SetLayout(Node));
			EXPECT_TRUE(Scene->IsMounted() && Tree->IsMounted());
			EXPECT_FALSE(Form->IsMounted());

			Inspector.Selected = Details;
			EXPECT_FALSE(View->SetLayout(Node, [] { return false; }));
			EXPECT_TRUE(Tree->IsMounted() && View->IsVisible(Outliner));
			EXPECT_FALSE(Form->IsMounted());
			ASSERT_TRUE(View->SetLayout(Node));
			EXPECT_TRUE(Form->IsMounted() && View->IsVisible(Details));
			EXPECT_FALSE(Tree->IsMounted());
			Inspector.Tabs.erase(Inspector.Tabs.begin());
			Node.First = .5;
			ASSERT_TRUE(View->SetLayout(Node));
			EXPECT_TRUE(Scene->IsMounted() && Form->IsMounted());

			ASSERT_TRUE(View->SetLayout(Stack(Viewport)));
			EXPECT_TRUE(Scene->IsMounted());
			EXPECT_FALSE(Form->IsMounted());
			EXPECT_EQ(SceneOpens, 1);
		}

		TEST_F(FDockProfileTests, ResizePersistsOnlyTheMatchingSplit)
		{
			auto Settings = LoadDockLayout(File, Level, Env);
			FEdit Edit{EAction::Resize, Outliner, Details, false, EKind::Horizontal, .55};
			EXPECT_FALSE(Settings.Apply(Env, Edit));
			Edit.Axis = EKind::Vertical;
			ASSERT_TRUE(Settings.Apply(Env, Edit));
			ASSERT_TRUE(Settings.SavePersistentLayout());
			auto Again = LoadDockLayout(File, Level, Env);
			const auto& Root = Again.GetLayout().Areas.front().Root;
			EXPECT_DOUBLE_EQ(Root.First, .76);
			EXPECT_DOUBLE_EQ(Root.Children[1].First, .55);
		}

		TEST_F(FDockProfileTests, FloatingRestoreSelectsViewportAndReturnsWholeAreaOnClose)
		{
			const FEnvironment Dual{1600, 900, {{"Main", 1600, 900}, {"Side", 1280, 800, -1920, 40, 1.5}}};
			const auto Bounds = Placement(Dual, {-1770, 190}, {1200, 900});
			ASSERT_TRUE(Bounds);
			EXPECT_EQ(*Bounds, (FBounds{"Side", 100, 100, 800, 600}));
			EXPECT_FALSE(Placement(Dual, {3000, 0}, {100, 100}));
			auto Settings = LoadDockLayout(File, Level, Dual);
			ASSERT_TRUE(Settings.Apply(Dual, {.Action = EAction::Float, .Key = Viewport, .Bounds = *Bounds}));
			ASSERT_TRUE(Settings.Apply(Dual, {EAction::Move, Details, Viewport}));
			ASSERT_TRUE(Settings.SavePersistentLayout());
			const auto Saved = Read();
			auto Again = LoadDockLayout(File, Level, Dual);
			ASSERT_EQ(Again.GetLayout().Areas.size(), 2u);
			EXPECT_EQ(Again.GetLayout().Areas.back().Root.Selected, Details);
			ASSERT_TRUE(Again.SelectForStartup(Viewport));
			EXPECT_EQ(Again.GetLayout().Areas.back().Root.Selected, Viewport);
			EXPECT_EQ(Read(), Saved);
			const FEnvironment Removed{1600, 900, {{"Main", 720, 480}}};
			auto Recovered = LoadDockLayout(File, Level, Removed);
			EXPECT_EQ(Recovered.GetLayout().Areas.back().Bounds, (FBounds{"Main", 0, 0, 720, 480}));
			EXPECT_FALSE(Again.Apply(Dual, {EAction::Redock, Outliner}));
			ASSERT_TRUE(Again.Apply(Dual, {EAction::Redock, Viewport}));
			ASSERT_EQ(Again.GetLayout().Areas.size(), 1u);
			EXPECT_TRUE(Contains(Again.GetLayout().Areas.front().Root, Details));
			EXPECT_EQ(Again.GetLayout().Areas.front().Root.Selected, Viewport);
		}

		TEST_F(FDockProfileTests, FloatingAreaIdentityFollowsTheDestinationWhenTheSourceCloses)
		{
			auto Settings = LoadDockLayout(File, Level, Env);
			const FBounds Bounds{"Main", 100, 100, 640, 480};
			ASSERT_TRUE(Settings.Apply(Env, {.Action = EAction::Float, .Key = Outliner, .Bounds = Bounds}));
			ASSERT_TRUE(Settings.Apply(Env, {.Action = EAction::Float, .Key = Details, .Bounds = Bounds}));
			const auto& Areas = Settings.GetLayout().Areas;
			ASSERT_EQ(Areas.size(), 3u);
			const auto Destination = Areas.back().Id;
			const auto Source = Areas[1].Id;
			EXPECT_NE(Source, Destination);

			ASSERT_TRUE(Settings.Apply(Env, {EAction::Move, Outliner, Details}));
			ASSERT_EQ(Areas.size(), 2u);
			EXPECT_EQ(Areas.back().Id, Destination);
			EXPECT_EQ(Areas.back().Root.Selected, Outliner);
			const FBounds Moved{"Main", 200, 150, 600, 400};
			EXPECT_FALSE(Settings.UpdateAreaPlacement(Env, Source, Moved));
			ASSERT_TRUE(Settings.UpdateAreaPlacement(Env, Destination, Moved));
			EXPECT_EQ(Areas.back().Bounds, Moved);
			ASSERT_TRUE(Settings.Apply(Env, {EAction::Hide, Details}));
			ASSERT_TRUE(Settings.Apply(Env, {.Action = EAction::Float, .Key = Outliner, .Bounds = Bounds}));
			EXPECT_NE(Areas.back().Id, Destination);
		}

		TEST_F(FDockProfileTests, DragAcrossDpiRootsAndPublishOneDisplayOrRollBack)
		{
			FMonaDragDropSession Session;
			FMonaWidgetRoot A(Session), B(Session);
			ASSERT_TRUE(A.SetSurface({800, 600}, 1) && B.SetSurface({640, 400}, 1.5f));
			auto Image = std::make_shared<MSizeBox>(), Tree = std::make_shared<MSizeBox>();
			std::optional<FEdit> Edit;
			auto MakeArea = [&] {
				return std::make_shared<MDockingArea>(Level,
					[&](const FKey& Key) { return Key == Viewport ? Image : Tree; }, MDockingArea::FRequest{},
					[&](FEdit Request, FVector2d) { Edit = Request; });
			};
			auto Left = MakeArea(), Right = MakeArea();
			ASSERT_TRUE(A.SetContent(Left) && B.SetContent(Right));
			FEditorStyle Publisher;
			FEditorTheme Theme;
			ASSERT_TRUE(Publisher.Publish(Theme));
			A.SetStyleSource(Publisher.GetSource());
			B.SetStyleSource(Publisher.GetSource());
			ASSERT_TRUE(Left->SetLayout(Stack(Viewport)) && Right->SetLayout(Stack(Outliner)));
			A.Update();
			B.Update();
			auto Begin = [&] {
				ASSERT_TRUE(A.Dispatch({EMonaInput::Down, {14, 10}}));
				ASSERT_TRUE(A.Dispatch({EMonaInput::Move, {70, 30}}));
				ASSERT_TRUE(A.IsDragDropping());
			};
			Begin();
			A.Dispatch({.Type = EMonaInput::Move, .Position = {200, 160}, .DesktopPosition = FVector2d{200, 160}});
			EXPECT_EQ(A.Update()->back().Shape.OutlineColor, Theme.Error);
			A.CancelDragDrop();
			EXPECT_NE(A.Update()->back().Shape.OutlineColor, Theme.Error);
			EXPECT_FALSE(Edit);
			Begin();
			A.Dispatch({.Type = EMonaInput::Up, .Position = {500, 120}, .DesktopPosition = FVector2d{500, 120}});
			EXPECT_FALSE(Edit);
			Begin();
			A.Dispatch({.Type = EMonaInput::Up, .Position = {900, 120}, .DesktopPosition = FVector2d{900, 120}, .bPointerOccluded = true});
			ASSERT_TRUE(Edit);
			EXPECT_EQ(Edit->Action, EAction::Float);
			Edit.reset();
			Begin();
			ASSERT_TRUE(A.TransferDragTo(B, {EMonaInput::Move}));
			B.Dispatch({.Type = EMonaInput::Move, .Position = {18, 15}, .DesktopPosition = FVector2d{1018, 15}});
			EXPECT_EQ(B.Update()->back().Color, Theme.Focus);
			EXPECT_FLOAT_EQ(B.Update()->back().Bounds.Max.x - B.Update()->back().Bounds.Min.x, 3);
			B.Dispatch({.Type = EMonaInput::Move, .Position = {948, 300}, .DesktopPosition = FVector2d{1948, 300}});
			EXPECT_EQ(B.Update()->back().Shape.OutlineColor, Theme.Focus);
			EXPECT_FLOAT_EQ(B.Update()->back().Bounds.Min.x, 320);
			B.Dispatch({.Type = EMonaInput::Up, .Position = {948, 300}, .DesktopPosition = FVector2d{1948, 300}});
			ASSERT_TRUE(Edit);
			EXPECT_EQ(Edit->Action, EAction::Split);
			EXPECT_EQ(Edit->Axis, EKind::Horizontal);
			EXPECT_EQ(Edit->Target, Outliner);
			EXPECT_FALSE(Edit->bBefore);
			const auto NewLeft = Stack(Outliner), NewRight = Stack(Viewport);
			const MDockingArea::FTransfer Changes[] = {
				{Left.get(), &NewLeft}, {Right.get(), &NewRight}};
			EXPECT_FALSE(MDockingArea::Transfer(Changes, [] { return false; }));
			EXPECT_TRUE(Left->ContainsWidget(Image) && Right->ContainsWidget(Tree));
			ASSERT_TRUE(MDockingArea::Transfer(Changes, [] { return true; }));
			B.Update();
			EXPECT_FALSE(Left->ContainsWidget(Image));
			EXPECT_TRUE(Right->ContainsWidget(Image));
			EXPECT_FLOAT_EQ(Image->GetArrangedGeometry().PixelScale, 1.5f);
		}

		TEST(WorkspaceCommands, RetainedWindowRoutesOneDrawerRequestToTheApplication)
		{
			FMonaInputBindingManager Registry;
			Registry.RegisterContext({"MainFrame"});
			auto Drawer = Registry.RegisterCommand("MainFrame", "ContentDrawer", {EKey::Space, EKeyModFlags::Control});
			int Requests = 0;
			auto Application = std::make_shared<FMonaUICommandList>();
			ASSERT_TRUE(Application->MapAction(Drawer, {[&] { ++Requests; }}));
			auto Commands = std::make_shared<FMonaUICommandList>(Application);
			auto Window = std::make_shared<MWindow>();
			Window->SetCommandSource([Commands] { return Commands; });
			FMonaWidgetRoot Root;
			ASSERT_TRUE(Root.SetSurface({640, 360}, 2) && Root.SetContent(Window));
			Root.Update();
			ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Space, 0, EKeyModFlags::Control}));
			Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Space, 0, EKeyModFlags::Control, true});
			EXPECT_EQ(Requests, 1);
			auto List = std::make_shared<MListView>(24.f, FMonaListItemsSource::Create(std::array{FMonaListItemId{1}}),
				[](FMonaListItemId, std::shared_ptr<MWidget>) { return std::make_shared<MBox>(FVector2f{24, 24}, 0xffffffff); });
			ASSERT_TRUE(List->SetSelectionMode(EMonaSelectionMode::Multi));
			ASSERT_TRUE(Window->SetContent(List));
			Root.Update();
			ASSERT_TRUE(Root.SetFocus(List));
			ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Down}));
			ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Space, 0, EKeyModFlags::Control}));
			EXPECT_EQ(Requests, 1);
			List->SetControlSpaceSelectionEnabled(false);
			ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Space, 0, EKeyModFlags::Control}));
			EXPECT_EQ(Requests, 2);
		}

		TEST_F(FDockProfileTests, NativeTabDragCancelsOnEscapeAndTargetRetirement)
		{
			ASSERT_FALSE(Mona::FMonaApplication::IsInitialized());
			if (!InitializeApplicationCore()) GTEST_SKIP() << "Native docking requires a desktop";
			struct FRestore
			{
				std::shared_ptr<FGenericApplication> Previous = GApp;
				bool Exit = GIsRequestingExit;
				~FRestore()
				{
					Mona::FMonaApplication::Shutdown();
					GApp = std::move(Previous);
					GIsRequestingExit = Exit;
					ShutdownApplicationCore();
				}
			} Restore;
			Mona::FMonaApplication::Create();
			auto& App = Mona::FMonaApplication::Get();
			App.InitializeRenderer(std::make_unique<Mona::FMonaNullRenderer>());
			const auto Displays = EnumerateMonitors();
			if (Displays.empty()) GTEST_SKIP() << "No display available";
			auto Other = std::ranges::find_if(Displays, [&](const FMonitorInfo& Monitor) {
				return Monitor.DpiScale != Displays.front().DpiScale;
			});
			const auto& Second = Other == Displays.end() ? Displays.front() : *Other;
			auto Source = std::make_shared<MWindow>(), Target = std::make_shared<MWindow>();
			auto Body = std::make_shared<MSizeBox>();
			std::optional<FEdit> Drop;
			auto Mount = [&](const std::shared_ptr<MWindow>& Window, const FMonitorInfo& Monitor, const FKey& Key, int Offset) {
				auto View = std::make_shared<MDockingArea>(Level,
					[&](const FKey& Id) { return Id == Viewport ? Body : std::make_shared<MSizeBox>(); }, MDockingArea::FRequest{},
					[&](FEdit Edit, FVector2d) { Drop = Edit; });
				const FVector2f Position(float(Monitor.WorkPosition.x + Offset), float(Monitor.WorkPosition.y + 80));
				Window->ReshapeWindow(Position, {280, 220});
				Window->SetTitle("Durin docking test - " + Key.Panel);
				if (!View->SetLayout(Stack(Key)) || !Window->SetContent(View)
					|| !App.AddNativeWindow(Window, nullptr, false)) return std::shared_ptr<MDockingArea>{};
				Window->ReshapeWindow(Position, {350, 260});
				Window->ShowWindow();
				return View;
			};
			auto From = Mount(Source, Displays.front(), Viewport, 40);
			auto To = Mount(Target, Second, Details, 440);
			ASSERT_TRUE(From && To);
			App.PrepareSurfaces();
			const auto A = Source->GetWindowGeometryInScreen(), B = Target->GetWindowGeometryInScreen();
#if defined(_WIN32)
			if (Other != Displays.end()) EXPECT_NE(A.Scale, B.Scale);
#endif
			auto* Input = App.GetMessageHandler();
			const auto Native = Source->GetNativeWindow();
			Input->OnWindowFocus(Native, true);
			const auto Point = A.DesktopToClient(B.ClientToDesktop({140, 140}));
			for (int Round = 0; Round < 4; ++Round)
			{
				Drop.reset();
				Input->OnMouseDown(Native, EMouseButton::Left, {15 * A.Scale, 10 * A.Scale});
				Input->OnMouseMove(Native, Point);
				ASSERT_TRUE(App.IsDragDropping());
				ASSERT_EQ(App.GetPointerCaptureWindow(), Native);
				if (Round == 0) Input->OnKeyDown(Native, EKey::Escape, EKeyModFlags::None, false);
				if (Round == 2)
				{
					bool Closing = false;
					Target->SetCloseRequestHandler([&] {
						Closing = true;
						EXPECT_FALSE(App.IsDragDropping());
					});
					App.OnWindowCloseRequested(Target->GetNativeWindow());
					Target->SetCloseRequestHandler({});
					EXPECT_TRUE(Closing);
				}
				if (Round == 3) App.RequestDestroyWindow(Target);
				if (Round != 1) EXPECT_FALSE(App.IsDragDropping());
				Input->OnMouseUp(Native, EMouseButton::Left, Point);
				EXPECT_FALSE(App.IsDragDropping());
				EXPECT_FALSE(App.GetPointerCaptureWindow());
				EXPECT_EQ(App.GetFocusedWindow(), Native);
				EXPECT_TRUE(Source->ContainsWidget(Body));
				if (Round == 1)
				{
					ASSERT_TRUE(Drop);
					EXPECT_EQ(Drop->Action, EAction::Move);
					EXPECT_EQ(Drop->Key, Viewport);
					EXPECT_EQ(Drop->Target, Details);
				}
				else EXPECT_FALSE(Drop);
			}
		}

		TEST_F(FDockProfileTests, DiagnosticsLeaveViewportVisibleAndRestoreAsAnOptionalTab)
		{
			auto Settings = LoadDockLayout(File, Level, Env);
			const FKey Diagnostics{LevelEditor::LevelRootKey, LevelEditor::DiagnosticsPanel};
			ASSERT_FALSE(Contains(Settings.GetLayout().Areas.front().Root, Diagnostics));
			const auto Edit = LevelEditor::OpenDockPanel(Settings.GetLayout(), {1600, 900}, Diagnostics.Panel);
			EXPECT_EQ(Edit.Target, Details);
			ASSERT_TRUE(Settings.Apply(Env, Edit));
			ASSERT_TRUE(Settings.SavePersistentLayout());
			auto Restart = LoadDockLayout(File, Level, Env);
			const auto& Root = Restart.GetLayout().Areas.front().Root;
			ASSERT_EQ(Root.Children.size(), 2u);
			EXPECT_EQ(Root.Children.front().Selected, Viewport);
			EXPECT_TRUE(Contains(Root.Children.back(), Diagnostics));
			ASSERT_TRUE(Restart.Apply(Env, {EAction::Close, Diagnostics}));
			EXPECT_FALSE(Contains(Restart.GetLayout().Areas.front().Root, Diagnostics));
			ASSERT_TRUE(Restart.Apply(Env, {EAction::Move, Details, Viewport}));
			EXPECT_EQ(LevelEditor::OpenDockPanel(Restart.GetLayout(), {1600, 900}, Diagnostics.Panel).Target, Outliner);
		}

		TEST_F(FDockProfileTests, DiagnosticsFloatWhenThePresentedStacksCollapse)
		{
			auto Settings = LoadDockLayout(File, Level, Env);
			const FKey Diagnostics{LevelEditor::LevelRootKey, LevelEditor::DiagnosticsPanel};
			auto Edit = LevelEditor::OpenDockPanel(Settings.GetLayout(), {1540, 700}, Diagnostics.Panel);
			ASSERT_EQ(Edit.Action, EAction::Float);
			Edit.Bounds = {"Main", 40, 60, 480, 640};
			ASSERT_TRUE(Settings.Apply(Env, Edit));
			auto Again = LevelEditor::OpenDockPanel(Settings.GetLayout(), {1540, 700}, Diagnostics.Panel);
			EXPECT_EQ(Again.Action, EAction::Open);
			ASSERT_TRUE(Settings.Apply(Env, Again));
			ASSERT_EQ(Settings.GetLayout().Areas.size(), 2u);
			EXPECT_EQ(Settings.GetLayout().Areas.back().Root.Selected, Diagnostics);
			EXPECT_EQ(Settings.GetLayout().Areas.front().Root, Level.DefaultRoot);
		}

		TEST_F(FDockProfileTests, SmallHostsFitWithoutPersistingTheCollapsedTree)
		{
			auto Manager = LoadDockLayout(File, Level, {20, 10});
			const auto& Root = Manager.GetLayout().Areas.front().Root;
			EXPECT_EQ(LevelEditor::ArrangeDockRoot(Root, {800, 360}, Outliner).Selected, Outliner);
			ASSERT_TRUE(Manager.Apply(Env, {EAction::Hide, Details}));
			ASSERT_TRUE(Manager.SavePersistentLayout());
			auto Restored = LoadDockLayout(File, Level, {20, 10});
			EXPECT_EQ(Restored.GetLayout().Areas.front().Root.Kind, EKind::Horizontal);
			EXPECT_EQ(Restored.GetLayout(), Manager.GetLayout());
		}

		TEST_F(FDockProfileTests, RoundTripAndMonitorRemoval)
		{
			auto Settings = LoadDockLayout(File, Level, Env);
			ASSERT_TRUE(Settings.Apply(Env, {EAction::Hide, Outliner}));
			ASSERT_TRUE(Settings.Apply(Env, {.Action = EAction::Float, .Key = Details,
				.Bounds = {"Side", 1600, 850, 800, 350}}));
			ASSERT_TRUE(Settings.SavePersistentLayout());
			const auto Bytes = Read();
			auto Again = LoadDockLayout(File, Level, Env);
			EXPECT_EQ(Settings.GetLayout(), Again.GetLayout());
			ASSERT_TRUE(Again.Apply(Env, {EAction::Open, Details}));
			EXPECT_EQ(Read(), Bytes);
			auto Removed = LoadDockLayout(File, Level, {800, 600, {{"Main", 640, 480}}});
			ASSERT_EQ(Removed.GetLayout().Areas.size(), 2u);
			EXPECT_EQ(Removed.GetLayout().Areas[1].Bounds, (FBounds{"Main", 0, 130, 640, 350}));
			EXPECT_EQ(Read(), Bytes);
		}

		TEST_F(FDockProfileTests, InvalidAndFutureFilesAreProtectedUntilExplicitReset)
		{
			std::string Deep = "MonaDock 1 LevelEditor 1 0 1 ";
			for (size_t I = 0; I < MaxDepth; ++I) Deep += "Horizontal 0.5 ";
			for (const auto& Bad : std::vector<std::string>{"", "MonaDock 2 LevelEditor 1", "MonaDock 1 LevelEditor 2",
				Deep, "MonaDock 1 Host 1 0 1 Stack 1 Viewport \"\" Viewport \"\"",
				"MonaDock 1 LevelEditor 1 0 1 Stack 9999999", "MonaDock 1 LevelEditor 1 0 1 Stack 1 Details \"\" Details \"\"",
				"MonaDock 1 LevelEditor 1 0 1 Stack 2 Viewport \"\" Viewport \"\" Viewport \"\"", std::string(524289, 'x')})
			{
				Write(Bad);
				auto Settings = LoadDockLayout(File, Level, Env);
				EXPECT_EQ(Settings.GetLayout().Areas[0].Root, Level.DefaultRoot);
				ASSERT_TRUE(Settings.Apply(Env, {EAction::Hide, Details}));
				ASSERT_TRUE(Settings.SavePersistentLayout());
				EXPECT_EQ(Read(), Bad);
				ASSERT_TRUE(Settings.Apply(Env, {EAction::Reset}));
				ASSERT_TRUE(Settings.SavePersistentLayout());
				EXPECT_EQ(FFileHelper::LoadFileToString(Directory / "Level.dock.rejected").value(), Bad);
				EXPECT_NE(Read(), Bad);
			}
		}

		TEST_F(FDockProfileTests, MissingOptionalProviderIsPrunedWithoutRewritingSource)
		{
			auto Settings = LoadDockLayout(File, Level, Env);
			ASSERT_TRUE(Settings.Apply(Env, {EAction::Move, Details, Outliner}));
			ASSERT_TRUE(Settings.SavePersistentLayout());
			const auto Saved = Read();
			std::erase_if(Level.Panels, [](const FPanel& Panel) { return Panel.Id == Details.Panel; });
			Level.DefaultRoot.Children[1] = Stack(Outliner);
			auto Partial = LoadDockLayout(File, Level, Env);
			EXPECT_EQ(Partial.GetLayout().Areas[0].Root, Level.DefaultRoot);
			EXPECT_EQ(Read(), Saved);
		}

		TEST_F(FDockProfileTests, BrowserSplitPublishesOnceAndRestoresIndependently)
		{
			const auto Profile = MakeHostDockProfile();
			const FKey Browser{"Host", "Content Browser"};
			const FEdit DockBrowser{EAction::Split, Browser, Profile.DefaultRoot.Selected, false, EKind::Vertical, .4};
			auto Host = LoadDockLayout(File, Profile, Env);
			EXPECT_FALSE(Host.Apply(Env, DockBrowser, [](const FLayout&) { return false; }));
			EXPECT_EQ(Host.GetLayout().Areas.front().Root, Profile.DefaultRoot);
			EXPECT_FALSE(std::filesystem::exists(File));
			ASSERT_TRUE(Host.Apply(Env, DockBrowser));
			ASSERT_TRUE(Host.SavePersistentLayout());
			auto Restart = LoadDockLayout(File, Profile, Env);
			EXPECT_EQ(Restart.GetLayout(), Host.GetLayout());
			ASSERT_EQ(Restart.GetLayout().Areas.front().Root.Kind, EKind::Vertical);
			EXPECT_TRUE(Restart.Apply(Env, {EAction::Hide, Browser}));
			EXPECT_EQ(Restart.GetLayout().Areas.front().Root, Profile.DefaultRoot);
			EXPECT_TRUE(Restart.Apply(Env, DockBrowser));
			EXPECT_EQ(Restart.GetLayout(), Host.GetLayout());
		}

		TEST_F(FDockProfileTests, FailedSavePreservesTheLiveLayoutAndCanRetry)
		{
			auto Manager = LoadDockLayout(File, Level, Env);
			ASSERT_TRUE(std::filesystem::create_directory(File));
			ASSERT_TRUE(Manager.Apply(Env, {EAction::Hide, Details}));
			EXPECT_FALSE(Manager.SavePersistentLayout());
			EXPECT_FALSE(Contains(Manager.GetLayout().Areas.front().Root, Details));
			ASSERT_TRUE(std::filesystem::remove(File));
			ASSERT_TRUE(Manager.SavePersistentLayout());
			EXPECT_EQ(LoadDockLayout(File, Level, Env).GetLayout(), Manager.GetLayout());
		}

		TEST_F(FDockProfileTests, RegistrationsAndLiveContentDoNotOwnSavedIntent)
		{
			FDockSpawners Registry;
			auto Factory = [](const FKey&) { return std::make_shared<MWidget>(); };
			auto Token = Registry.Register(Details.Scope, {"Details"}, Factory);
			ASSERT_TRUE(Token);
			EXPECT_FALSE(Registry.Register(Details.Scope, {"Details"}, Factory));
			auto First = Registry.GetOrSpawn(Details);
			ASSERT_TRUE(First);
			EXPECT_EQ(First, Registry.GetOrSpawn(Details));
			Token.reset();
			EXPECT_FALSE(Registry.GetOrSpawn(Details));
			Token = Registry.Register(Details.Scope, {"Details"}, [&](const FKey&) {
				EXPECT_FALSE(Registry.GetOrSpawn(Details));
				Token.reset();
				Token = Registry.Register(Details.Scope, {"Details"}, Factory);
				return Factory(Details);
			});
			EXPECT_FALSE(Registry.GetOrSpawn(Details));
			ASSERT_TRUE(Token);
			auto Second = Registry.GetOrSpawn(Details);
			ASSERT_TRUE(Second);
			EXPECT_NE(First, Second);
		}
	}
}
