#include "Workspace/DockSettings.h"
#include "Workspace/WorkspaceTransition.h"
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
#include "Docking/DockProjection.h"
#include "EditorStyle.h"
#include "Rendering/MonaSurfaceSubmission.h"
#include "Widgets/MWindow.h"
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

		TEST_F(FDockProfileTests, ProjectionMountsOnlyForegroundBodiesAndRollsBackFailedPublication)
		{
			FDockSettings Settings(File, Level, Env);
			FMonaWidgetRoot Root;
			ASSERT_TRUE(Root.SetSurface({1600, 900}, 1));
			auto Host = std::make_shared<MSizeBox>();
			ASSERT_TRUE(Root.SetContent(Host));
			auto Scene = std::make_shared<MSizeBox>();
			struct FPulse final : MWidget
			{
				FPulse() { SetVolatilePaint(true); }
				int Samples = 0;
				auto UpdateVolatilePaint(double) -> bool override { ++Samples; return true; }
			};
			auto Pulse = std::make_shared<FPulse>();
			auto Tree = std::make_shared<MSizeBox>();
			ASSERT_TRUE(Tree->SetContent(Pulse));
			auto Form = std::make_shared<MSizeBox>();
			std::optional<FEdit> Edit;
			auto Project = [&](const FNode& Node) {
				return FDockProjection::Create(Level, Node, [&](const FKey& Key) {
					return Key == Viewport ? Scene : Key == Outliner ? Tree : Form;
				}, [&](FEdit Request) { Edit = std::move(Request); });
			};
			auto View = Project(Settings.GetLayout().Areas.front().Root);
			ASSERT_TRUE(View && View->Mount(*Host));
			EXPECT_FALSE(View->Mount(*Host));
			Root.Update();
			EXPECT_EQ(Pulse->Samples, 1);
			EXPECT_NEAR(Tree->GetArrangedGeometry().Bounds.Min.x, 1600 * .76, 10);
			EXPECT_NEAR(Form->GetArrangedGeometry().Bounds.Min.y - Tree->GetArrangedGeometry().Bounds.Min.y, 900 * .35, 10);
			ASSERT_TRUE(View->Focus(Outliner));
			ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Enter}));
			Root.Dispatch({EMonaInput::KeyUp, {}, EKey::Enter});
			ASSERT_TRUE(Edit);
			EXPECT_EQ(Edit->Action, EAction::Focus);
			EXPECT_EQ(Edit->Key, Outliner);

			auto Hidden = Propose(Level, Env, Settings.GetLayout(), {EAction::Hide, Outliner});
			ASSERT_TRUE(Hidden);
			auto Next = Project(Hidden->Areas.front().Root);
			ASSERT_TRUE(Next);
			EXPECT_FALSE(Next->Mount(*Host, View.get(), [] { return false; }));
			EXPECT_TRUE(Tree->IsMounted() && View->IsVisible(Outliner));
			Root.Update();
			const auto VisibleSamples = Pulse->Samples;
			EXPECT_GT(VisibleSamples, 1);
			ASSERT_TRUE(Next->Mount(*Host, View.get()));
			EXPECT_FALSE(Tree->IsMounted());
			EXPECT_FALSE(View->Focus(Outliner));
			EXPECT_TRUE(Form->IsMounted());
			auto Tabs = Project(FDockSettings(File, Level, {20, 10}).GetLayout().Areas.front().Root);
			ASSERT_TRUE(Tabs && Tabs->Mount(*Host, Next.get()));
			EXPECT_TRUE(Scene->IsMounted());
			EXPECT_FALSE(Tree->IsMounted() || Form->IsMounted());
			Root.Update();
			EXPECT_EQ(Pulse->Samples, VisibleSamples);
		}

		TEST_F(FDockProfileTests, ResizePersistsOnlyTheMatchingSplit)
		{
			FDockSettings Settings(File, Level, Env);
			FEdit Edit{EAction::Resize, Outliner, Details, false, EKind::Horizontal, .55};
			EXPECT_FALSE(Settings.Commit(Env, Edit));
			Edit.Axis = EKind::Vertical;
			ASSERT_TRUE(Settings.Commit(Env, Edit));
			FDockSettings Again(File, Level, Env);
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
			FDockSettings Settings(File, Level, Dual);
			ASSERT_TRUE(Settings.Commit(Dual, {.Action = EAction::Float, .Key = Viewport, .Bounds = *Bounds}));
			ASSERT_TRUE(Settings.Commit(Dual, {EAction::Move, Details, Viewport}));
			const auto Saved = Read();
			FDockSettings Again(File, Level, Dual);
			ASSERT_EQ(Again.GetLayout().Areas.size(), 2u);
			EXPECT_EQ(Again.GetLayout().Areas.back().Root.Selected, Details);
			ASSERT_TRUE(Again.SelectForStartup(Dual, Viewport));
			EXPECT_EQ(Again.GetLayout().Areas.back().Root.Selected, Viewport);
			EXPECT_EQ(Read(), Saved);
			const FEnvironment Removed{1600, 900, {{"Main", 720, 480}}};
			FDockSettings Recovered(File, Level, Removed);
			EXPECT_EQ(Recovered.GetLayout().Areas.back().Bounds, (FBounds{"Main", 0, 0, 720, 480}));
			EXPECT_FALSE(Again.Commit(Dual, {EAction::Redock, Outliner}));
			ASSERT_TRUE(Again.Commit(Dual, {EAction::Redock, Viewport}));
			ASSERT_EQ(Again.GetLayout().Areas.size(), 1u);
			EXPECT_TRUE(Contains(Again.GetLayout().Areas.front().Root, Details));
			EXPECT_EQ(Again.GetLayout().Areas.front().Root.Selected, Viewport);
		}

		TEST_F(FDockProfileTests, DragAcrossDpiRootsAndPublishOneDisplayOrRollBack)
		{
			FMonaDragDropSession Session;
			FMonaWidgetRoot A(Session), B(Session);
			auto Left = std::make_shared<MSizeBox>(), Right = std::make_shared<MSizeBox>();
			ASSERT_TRUE(A.SetSurface({800, 600}, 1) && B.SetSurface({640, 400}, 1.5f));
			ASSERT_TRUE(A.SetContent(Left) && B.SetContent(Right));
			auto Image = std::make_shared<MSizeBox>(), Tree = std::make_shared<MSizeBox>();
			std::optional<FEdit> Edit;
			auto Project = [&](const FNode& Node) {
				return FDockProjection::Create(Level, Node,
					[&](const FKey& Key) { return Key == Viewport ? Image : Tree; }, {},
					[&](FEdit Request, FVector2d) { Edit = Request; });
			};
			auto Source = Project(Stack(Viewport)), Destination = Project(Stack(Outliner));
			FEditorStyle Publisher;
			FEditorTheme Theme;
			ASSERT_TRUE(Publisher.Publish(Theme));
			A.SetStyleSource(Publisher.GetSource());
			B.SetStyleSource(Publisher.GetSource());
			ASSERT_TRUE(Source->Mount(*Left) && Destination->Mount(*Right));
			A.Update();
			B.Update();
			auto Begin = [&] {
				ASSERT_TRUE(A.Dispatch({EMonaInput::Down, {14, 10}}));
				ASSERT_TRUE(A.Dispatch({EMonaInput::Move, {70, 30}}));
				ASSERT_TRUE(A.IsDragDropping());
			};
			Begin();
			A.Dispatch({.Type = EMonaInput::Move, .Position = {200, 160}, .DesktopPosition = FVector2d{200, 160}});
			EXPECT_EQ(A.Update()->back().Shape.OutlineColor, Theme.Warning);
			A.CancelDragDrop();
			EXPECT_NE(A.Update()->back().Shape.OutlineColor, Theme.Warning);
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
			auto NewLeft = Project(Stack(Outliner)), NewRight = Project(Stack(Viewport));
			const FDockProjection::FTransfer Changes[] = {
				{Left.get(), Source.get(), NewLeft.get()}, {Right.get(), Destination.get(), NewRight.get()}};
			EXPECT_FALSE(FDockProjection::Transfer(Changes, [] { return false; }));
			EXPECT_TRUE(Left->ContainsWidget(Image) && Right->ContainsWidget(Tree));
			ASSERT_TRUE(FDockProjection::Transfer(Changes, [] { return true; }));
			B.Update();
			EXPECT_FALSE(Left->ContainsWidget(Image));
			EXPECT_TRUE(Right->ContainsWidget(Image));
			EXPECT_FLOAT_EQ(Image->GetArrangedGeometry().PixelScale, 1.5f);
		}

		TEST(WorkspaceTransition, RetainedWindowRoutesOneDrawerRequestToTheApplication)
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

		TEST(WorkspaceTransition, OnlyCurrentPresentationCanCommitEitherDirection)
		{
			using enum FWorkspaceTransition::EResult;
			using enum EScenePresentationState;
			FWorkspaceTransition Switch;
			const auto Start = std::chrono::steady_clock::now();
			for (bool Source : {true, false})
			{
				Switch.Begin(8, Start);
				EXPECT_EQ(Switch.Resolve(true, 8, Pending, Start), Wait);
				EXPECT_EQ(Switch.Resolve(true, 8, Pending, Start + std::chrono::seconds(4)), Restore);
				EXPECT_EQ(Switch.Resolve(true, 8, Presented), Wait);
				Switch.Begin(8);
				EXPECT_EQ(Switch.Resolve(true, 8, Failed), Restore);
				Switch.Begin(8);
				EXPECT_EQ(Switch.Resolve(false, 8, Presented), Restore);
				Switch.Begin(8);
				EXPECT_EQ(Switch.Resolve(true, 9, Presented), Restore);
				EXPECT_EQ(Switch.IsRetained(), Source);
				Switch.Begin(8);
				EXPECT_EQ(Switch.Resolve(true, 8, Presented), Commit);
				EXPECT_NE(Switch.IsRetained(), Source);
				EXPECT_FALSE(Switch.IsPending());
			}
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
				auto View = FDockProjection::Create(Level, Stack(Key),
					[&](const FKey& Id) { return Id == Viewport ? Body : std::make_shared<MSizeBox>(); }, {},
					[&](FEdit Edit, FVector2d) { Drop = Edit; });
				auto Slot = std::make_shared<MSizeBox>();
				const FVector2f Position(float(Monitor.WorkPosition.x + Offset), float(Monitor.WorkPosition.y + 80));
				Window->ReshapeWindow(Position, {280, 220});
				Window->SetTitle("Durin docking test - " + Key.Panel);
				if (!View || !View->Mount(*Slot) || !Window->SetContent(Slot)
					|| !App.AddNativeWindow(Window, nullptr, false)) return std::shared_ptr<FDockProjection>{};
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
			FDockSettings Settings(File, Level, Env);
			const FKey Diagnostics{LevelEditor::LevelRootKey, LevelEditor::DiagnosticsPanel};
			ASSERT_FALSE(Contains(Settings.GetLayout().Areas.front().Root, Diagnostics));
			const auto Edit = LevelEditor::OpenDockPanel(Settings.GetLayout(), {1600, 900}, Diagnostics.Panel);
			EXPECT_EQ(Edit.Target, Details);
			ASSERT_TRUE(Settings.Commit(Env, Edit));
			FDockSettings Restart(File, Level, Env);
			const auto& Root = Restart.GetLayout().Areas.front().Root;
			ASSERT_EQ(Root.Children.size(), 2u);
			EXPECT_EQ(Root.Children.front().Selected, Viewport);
			EXPECT_TRUE(Contains(Root.Children.back(), Diagnostics));
			ASSERT_TRUE(Restart.Commit(Env, {EAction::Close, Diagnostics}));
			EXPECT_FALSE(Contains(Restart.GetLayout().Areas.front().Root, Diagnostics));
			ASSERT_TRUE(Restart.Commit(Env, {EAction::Move, Details, Viewport}));
			EXPECT_EQ(LevelEditor::OpenDockPanel(Restart.GetLayout(), {1600, 900}, Diagnostics.Panel).Target, Outliner);
		}

		TEST_F(FDockProfileTests, DiagnosticsFloatWhenThePresentedStacksCollapse)
		{
			FDockSettings Settings(File, Level, Env);
			const FKey Diagnostics{LevelEditor::LevelRootKey, LevelEditor::DiagnosticsPanel};
			auto Edit = LevelEditor::OpenDockPanel(Settings.GetLayout(), {1540, 700}, Diagnostics.Panel);
			ASSERT_EQ(Edit.Action, EAction::Float);
			Edit.Bounds = {"Main", 40, 60, 480, 640};
			ASSERT_TRUE(Settings.Commit(Env, Edit));
			auto Again = LevelEditor::OpenDockPanel(Settings.GetLayout(), {1540, 700}, Diagnostics.Panel);
			EXPECT_EQ(Again.Action, EAction::Open);
			ASSERT_TRUE(Settings.Commit(Env, Again));
			ASSERT_EQ(Settings.GetLayout().Areas.size(), 2u);
			EXPECT_EQ(Settings.GetLayout().Areas.back().Root.Selected, Diagnostics);
			EXPECT_EQ(Settings.GetLayout().Areas.front().Root, Level.DefaultRoot);
		}

		TEST_F(FDockProfileTests, DefaultAndTinyWindows)
		{
			FDockSettings Settings(File, Level, Env);
			EXPECT_FALSE(Settings.IsProtected());
			const auto& Root = Settings.GetLayout().Areas[0].Root;
			EXPECT_EQ(Root.Kind, EKind::Horizontal);
			EXPECT_DOUBLE_EQ(Root.First, .76);
			EXPECT_EQ(Root.Children[0], Stack(Viewport));
			EXPECT_EQ(Root.Children[1], Split(EKind::Vertical, .35, Stack(Outliner), Stack(Details)));
			const auto Compact = LevelEditor::ArrangeDockRoot(Root, {800, 360}, Outliner);
			EXPECT_EQ(Compact.Tabs, (std::vector<FKey>{Viewport, Outliner, Details}));
			EXPECT_EQ(Compact.Selected, Outliner);
			EXPECT_EQ(LevelEditor::ArrangeDockRoot(Root, {1600, 820}, Outliner), Root);
			FDockSettings Tiny(File, Level, {20, 10});
			EXPECT_EQ(Tiny.GetLayout().Areas[0].Root.Tabs, (std::vector<FKey>{Viewport, Outliner, Details}));
			EXPECT_EQ(Tiny.GetLayout().Areas[0].Root.Selected, Viewport);
		}

		TEST_F(FDockProfileTests, RoundTripAndMonitorRemoval)
		{
			FDockSettings Settings(File, Level, Env);
			ASSERT_TRUE(Settings.Commit(Env, {EAction::Hide, Outliner}));
			ASSERT_TRUE(Settings.Commit(Env, {.Action = EAction::Float, .Key = Details,
				.Bounds = {"Side", 1600, 850, 800, 350}}));
			const auto Bytes = Read();
			FDockSettings Again(File, Level, Env);
			EXPECT_EQ(Settings.GetLayout(), Again.GetLayout());
			ASSERT_TRUE(Again.Commit(Env, {EAction::Open, Details}));
			EXPECT_EQ(Read(), Bytes);
			FDockSettings Removed(File, Level, {800, 600, {{"Main", 640, 480}}});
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
				FDockSettings Settings(File, Level, Env);
				EXPECT_TRUE(Settings.IsProtected());
				EXPECT_EQ(Settings.GetLayout().Areas[0].Root, Level.DefaultRoot);
				EXPECT_FALSE(Settings.Commit(Env, {EAction::Hide, Details}));
				EXPECT_EQ(Read(), Bad);
				ASSERT_TRUE(Settings.Commit(Env, {EAction::Reset}));
				EXPECT_EQ(FFileHelper::LoadFileToString(Directory / "Level.dock.rejected").value(), Bad);
				EXPECT_FALSE(FDockSettings(File, Level, Env).IsProtected());
			}
		}

		TEST_F(FDockProfileTests, MissingOptionalProviderIsPrunedWithoutRewritingSource)
		{
			FDockSettings Settings(File, Level, Env);
			ASSERT_TRUE(Settings.Commit(Env, {EAction::Move, Details, Outliner}));
			const auto Saved = Read();
			std::erase_if(Level.Panels, [](const FPanel& Panel) { return Panel.Id == Details.Panel; });
			Level.DefaultRoot.Children[1] = Stack(Outliner);
			FDockSettings Partial(File, Level, Env);
			EXPECT_FALSE(Partial.IsProtected());
			EXPECT_EQ(Partial.GetLayout().Areas[0].Root, Level.DefaultRoot);
			EXPECT_EQ(Read(), Saved);
		}

		TEST_F(FDockProfileTests, BrowserDefaultsToMonaAndKeepsExplicitFallbackIsolated)
		{
			auto Check = [&](const char* Override, bool Retained) {
				const FHostDockPolicy Policy(Override);
				EXPECT_EQ(Policy.UsesRetainedBrowser(), Retained);
				EXPECT_STREQ(Policy.FileName(), Retained ? "HostBrowser.dock" : "Host.dock");
				const auto Profile = Policy.MakeProfile();
				FDockSettings Host(Directory / Policy.FileName(), Profile, Env);
				const FEdit Show{EAction::Split, {"Host", "Content Browser"}, Profile.DefaultRoot.Selected, false, EKind::Vertical, .4};
				EXPECT_EQ(Host.Preview(Env, Show).has_value(), Retained);
			};
			Check(nullptr, true);
			Check("1", true);
			Check("0", false);
			Check("", false);
			Check("invalid", false);
		}

		TEST_F(FDockProfileTests, BrowserSplitPublishesOnceAndRestoresIndependently)
		{
			const auto Profile = FHostDockPolicy{}.MakeProfile();
			const FKey Browser{"Host", "Content Browser"};
			const FEdit DockBrowser{EAction::Split, Browser, Profile.DefaultRoot.Selected, false, EKind::Vertical, .4};
			FDockSettings Host(File, Profile, Env);
			const auto Preview = Host.Preview(Env, DockBrowser);
			ASSERT_TRUE(Preview);
			EXPECT_EQ(Host.GetLayout().Areas.front().Root, Profile.DefaultRoot);
			EXPECT_FALSE(std::filesystem::exists(File));
			ASSERT_TRUE(Host.Commit(Env, DockBrowser));
			FDockSettings Restart(File, Profile, Env);
			EXPECT_EQ(Restart.GetLayout(), *Preview);
			ASSERT_EQ(Restart.GetLayout().Areas.front().Root.Kind, EKind::Vertical);
			EXPECT_TRUE(Restart.Commit(Env, {EAction::Hide, Browser}));
			EXPECT_EQ(Restart.GetLayout().Areas.front().Root, Profile.DefaultRoot);
			EXPECT_TRUE(Restart.Commit(Env, DockBrowser));
			EXPECT_EQ(Restart.GetLayout(), *Preview);
			FDockSettings Legacy(Directory / "Legacy.dock", FHostDockPolicy{"0"}.MakeProfile(), Env);
			EXPECT_FALSE(Legacy.Commit(Env, DockBrowser));
		}

		TEST_F(FDockProfileTests, BrowserProfileRecoveryRequiresResetAndPreservesLegacyLayout)
		{
			const auto LegacyFile = Directory / "Host.dock";
			FDockSettings Legacy(LegacyFile, FHostDockPolicy{"0"}.MakeProfile(), Env);
			ASSERT_TRUE(Legacy.Commit(Env, {EAction::Reset}));
			const auto Original = FFileHelper::LoadFileToString(LegacyFile).value();
			const auto Profile = FHostDockPolicy{}.MakeProfile();
			File = Directory / "HostBrowser.dock";
			const FKey Browser{"Host", "Content Browser"};
			const FEdit Show{EAction::Split, Browser, Profile.DefaultRoot.Selected, false, EKind::Vertical, .4};
			const std::string Broken = "MonaDock 1 Host 1\n0\n1\nVertical 0.6\n";
			Write(Broken);
			FDockSettings Safe(File, Profile, Env);
			ASSERT_TRUE(Safe.IsProtected());
			EXPECT_EQ(Safe.GetLayout().Areas.front().Root, Profile.DefaultRoot);
			EXPECT_FALSE(Safe.Preview(Env, Show));
			EXPECT_FALSE(Safe.Commit(Env, Show));
			EXPECT_EQ(Read(), Broken);
			ASSERT_TRUE(Safe.Commit(Env, {EAction::Reset}));
			EXPECT_FALSE(Safe.IsProtected());
			EXPECT_EQ(FFileHelper::LoadFileToString(Directory / "HostBrowser.dock.rejected").value(), Broken);
			ASSERT_TRUE(Safe.Commit(Env, Show));
			FDockSettings Restart(File, Profile, Env);
			EXPECT_FALSE(Restart.IsProtected());
			EXPECT_EQ(Restart.GetLayout(), Safe.GetLayout());
			EXPECT_EQ(FFileHelper::LoadFileToString(LegacyFile).value(), Original);
		}

		TEST_F(FDockProfileTests, IndependentResetAndInterruptedPublication)
		{
			auto Host = FHostDockPolicy{"0"}.MakeProfile();
			Host.Panels.push_back({"Optional"});
			const auto HostFile = Directory / "Host.dock";
			FDockSettings Root(HostFile, Host, Env);
			FDockSettings Settings(File, Level, Env);
			ASSERT_TRUE(Root.Commit(Env, {EAction::Open, {"Host", "Optional"}}));
			ASSERT_TRUE(Settings.Commit(Env, {EAction::Hide, Details}));
			const auto Saved = Read();
#if defined(_WIN32)
			{
				// The CRT opens without FILE_SHARE_DELETE, so the final rename must fail.
				std::ifstream Held(File);
				ASSERT_TRUE(Held);
				const auto Previous = Settings.GetLayout();
				EXPECT_FALSE(Settings.Commit(Env, {EAction::Reset}));
				EXPECT_EQ(Settings.GetLayout(), Previous);
			}
			EXPECT_EQ(Read(), Saved);
#endif
			ASSERT_TRUE(Root.Commit(Env, {EAction::Reset}));
			EXPECT_EQ(Read(), Saved);
			ASSERT_TRUE(FFileHelper::SaveArrayToFile({}, Directory / "Level.dock.tmp"));
			EXPECT_EQ(FDockSettings(File, Level, Env).GetLayout(), Settings.GetLayout());
			const auto HostBytes = FFileHelper::LoadFileToString(HostFile).value();
			ASSERT_TRUE(Settings.Commit(Env, {EAction::Reset}));
			EXPECT_EQ(FFileHelper::LoadFileToString(HostFile).value(), HostBytes);

			// A directory at the publication path prevents replacing the target.
			const auto Blocked = Directory / "Blocked.dock";
			FDockSettings Failed(Blocked, Level, Env);
			ASSERT_TRUE(std::filesystem::create_directory(Blocked));
			const auto Before = Failed.GetLayout();
			EXPECT_FALSE(Failed.Commit(Env, {EAction::Hide, Details}));
			EXPECT_EQ(Failed.GetLayout(), Before);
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
