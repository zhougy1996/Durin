#include "Application/GenericApplication.h"
#include "Framework/Application/SlateApplication.h"
#include "Framework/MultiBox/MultiBoxBuilder.h"
#include "ApplicationCoreGlobals.h"
#include "CoreGlobals.h"
#include "Docking/MDockingArea.h"
#include "Docking/GlobalTabManager.h"
#include "Docking/TabManager.h"
#include "EditorIcons.h"
#include "EditorStyle.h"
#include "MonaTestRenderer.h"
#include "NativeTestSupport.h"
#include "Rendering/MonaNullRenderer.h"
#include "Rendering/MonaSurfaceSubmission.h"
#include "Widgets/MButton.h"
#include "Widgets/MEditableText.h"
#include "Widgets/MLabel.h"
#include "Widgets/SMenuAnchor.h"
#include "Widgets/MWindow.h"
#include "Workspace/DockSettings.h"
#include "Workspace/BrowserDock.h"
#include "ContentBrowser/ContentBrowserTool.h"
#include "Widgets/MWidgetDrawer.h"
#include "Workspace/LevelDockProfile.h"

#include <gtest/gtest.h>

namespace Durin
{
	class FEditorShellDesktopTests : public testing::Test
	{
	protected:
		std::shared_ptr<FGenericApplication> Previous;
		bool Exit = false;
		bool Initialized = false;
		auto SetUp() -> void override
		{
			ASSERT_FALSE(Mona::FSlateApplication::IsInitialized());
			if (!InitializeApplicationCore()) GTEST_SKIP() << "Desktop required";
			Initialized = true;
			Previous = GApp;
			Exit = GIsRequestingExit;
			Mona::FSlateApplication::Create();
		}
		auto TearDown() -> void override
		{
			if (!Initialized) return;
			Mona::FSlateApplication::Shutdown();
			GApp = std::move(Previous);
			GIsRequestingExit = Exit;
			ShutdownApplicationCore();
		}
	};

#if defined(_WIN32) || defined(__APPLE__)
	TEST_F(FEditorShellDesktopTests, CompactCommandPopupRoutesArrowsScrollAcceptAndEscape)
	{
		auto& App = Mona::FSlateApplication::Get();
		auto Window = MNew<MWindow>({});
		Window->SetTitle("Durin command menu test");
		Window->ReshapeWindow({100, 100}, {360, 190});
		std::vector<size_t> Calls;
		FMenuEntries Entries;
		for (size_t I = 0; I < 24; ++I)
			Entries.push_back({std::format("Action {}", I), {
				.Execute = [&, I] { Calls.push_back(I); }, .CanExecute = [I] { return I != 1; },
				.IsChecked = [I] { return I == 2; }}, {}, "F5"});
		auto Menu = MNew<SMenuAnchor>({.Caption = "Commands", .Entries = std::move(Entries)});
		auto Box = MNew<MVerticalBox>({});
		Box->AddSlot({.Content = Menu});
		ASSERT_TRUE(Window->SetContent(Box));
		Mona::FMonaSurfaceSubmission Last{};
		App.InitializeRenderer(std::make_unique<Durin::Tests::FMonaTestRenderer>([&](Mona::FMonaSurfaceSubmission Packet) { Last = std::move(Packet); }));
		ASSERT_TRUE(App.AddNativeWindow(Window, false));
		FEditorStyle Theme;
		ASSERT_TRUE(Theme.Publish({}));
		ASSERT_TRUE(App.SetSurfaceStyleSource(Window, Theme.GetSource()));
		App.SetSurfaceDefaultFocus(Window, Menu);
		Window->ShowWindow();
		auto* Input = App.GetMessageHandler();
		const auto Native = Window->GetNativeWindow();
		Input->OnWindowFocus(Native, true);
		App.PrepareSurfaces();
		const auto Geometry = Window->GetWindowGeometryInScreen();
		const auto Arranged = Menu->GetArrangedGeometry();
		EXPECT_EQ(Arranged.SurfaceToPixels(Geometry.GetLogicalSize()), Window->GetViewportSize());
		const auto Center = (Arranged.Bounds.Min + Arranged.Bounds.Max) * .5f * Geometry.Scale;
		const auto Hit = App.FindPointerWindow(Geometry.ClientToDesktop(FVector2d(Center)));
		EXPECT_EQ(Hit, Window);
		Menu->RequestFocus();
		auto Key = [&](EKey Code) {
			Input->OnKeyDown(Native, Code, EKeyModFlags::None, false);
			Input->OnKeyUp(Native, Code, EKeyModFlags::None);
			App.PrepareSurfaces();
			App.SubmitSurfaces();
		};
		Key(EKey::Enter);
		ASSERT_TRUE(Menu->IsOpen());
		ASSERT_FALSE(Last.BatchData.Batches.empty());
		auto Highlight = [&]() -> std::optional<FMonaRect> {
			auto Quad = std::ranges::find(Last.BatchData.GetQuads(), FEditorTheme{}.Selection, &Mona::FMonaQuadInstance::Color);
			if (Quad == Last.BatchData.GetQuads().end()) return {};
			return Quad->Position;
		};
		const auto First = Highlight();
		ASSERT_TRUE(First);
		Key(EKey::Down);
		const auto Third = Highlight();
		ASSERT_TRUE(Third);
		EXPECT_GT(Third->Min.y, First->Min.y);
		EXPECT_LE(Third->Max.y, 1.001f);
		EXPECT_TRUE(std::ranges::any_of(Last.Resources, [](const auto& Resource) { return bool(Resource.Artwork); }));
		Key(EKey::Enter);
		EXPECT_EQ(Calls, std::vector<size_t>{2});
		EXPECT_TRUE(Menu->HasFocus());
		Key(EKey::Enter);
		Key(EKey::Up);
		const auto End = Highlight();
		ASSERT_TRUE(End);
		// The inline list scrolls to its own bottom, which can be above the client edge.
		const float Height = Geometry.GetLogicalSize().y;
		const float Bottom = std::min(Height, Arranged.Bounds.Max.y + .8f * Height);
		EXPECT_NEAR(End->Max.y, 2.f * Bottom / Height - 1.f, .01f);
		Key(EKey::Enter);
		EXPECT_EQ(Calls, (std::vector<size_t>{2, 23}));
		Key(EKey::Enter);
		Key(EKey::Escape);
		EXPECT_FALSE(Menu->IsOpen());
		EXPECT_TRUE(Menu->HasFocus());
		EXPECT_EQ(Calls.size(), 2u);
		App.RequestDestroyWindow(Window);
	}

	TEST_F(FEditorShellDesktopTests, PointMenusReplaceInlineAndNativeBranchesAtTheClientEdge)
	{
		struct FPopupRenderer final : Mona::FMonaNullRenderer
		{
			auto SupportsNativePopups() const -> bool override { return true; }
			auto CreateSurfaceViewport(const std::shared_ptr<MWindow>& Window) -> bool override
			{
				// Allow the root popup but reject its submenu.
				const auto Parent = Window->GetParentWindow();
				return !Parent || !Parent->IsPopupWindow();
			}
		};
		auto& App = Mona::FSlateApplication::Get();
		App.InitializeRenderer(std::make_unique<FPopupRenderer>());
		auto Window = MNew<MWindow>({});
		Window->SetTitle("Durin point menu test");
		Window->ReshapeWindow({100, 100}, {360, 190});
		auto Owner = MNew<MButton>({.Caption = "Invoker"});
		ASSERT_TRUE(Window->SetContent(Owner));
		ASSERT_TRUE(App.AddNativeWindow(Window, false));
		Window->ShowWindow();
		auto* Input = App.GetMessageHandler();
		const auto Native = Window->GetNativeWindow();
		Input->OnWindowFocus(Native, true);
		App.PrepareSurfaces();
		Owner->RequestFocus();
		const auto Geometry = Window->GetWindowGeometryInScreen();
		const auto Point = Geometry.ClientToDesktop(FVector2d(Geometry.ClientSize) - FVector2d{3, 3});
		int Calls = 0;
		FMenuBuilder Builder(true, {});
		Builder.AddMenuEntry("Run", {}, {}, {[&] { ++Calls; }});
		std::shared_ptr<IMenu> Previous;
		for (auto Method : {EPopupMethod::UseCurrentWindow, EPopupMethod::CreateNewWindow, EPopupMethod::UseCurrentWindow})
		{
			auto Content = Builder.MakeWidget();
			auto Menu = App.PushMenu(Owner, {}, Content, Point, FPopupTransitionEffect::ContextMenu, true, {}, Method);
			ASSERT_TRUE(Menu);
			App.PrepareSurfaces();
			if (Previous) Previous->Dismiss();
			EXPECT_TRUE(Content->HasFocus());
			EXPECT_EQ(Menu->GetParentWindow(), Window);
#if defined(_WIN32)
			const bool External = Method == EPopupMethod::CreateNewWindow;
#else
			// Cocoa currently falls back to the owner client for menu presentation.
			const bool External = false;
#endif
			if (External)
			{
				EXPECT_EQ(Menu->GetPopupMethod(), EPopupMethod::CreateNewWindow);
				auto Child = Menu->GetOwnedWindow();
				ASSERT_TRUE(Child && Child->GetNativeWindow());
				EXPECT_EQ(Child->GetParentWindow(), Window);
				EXPECT_TRUE(Child->GetNativeWindow()->IsVisible());

				auto Submenu = Builder.MakeWidget();
				ASSERT_TRUE(App.PushMenu(Menu, Submenu, Point, FPopupTransitionEffect::SubMenu));
				ASSERT_TRUE(Submenu->HasFocus());
				App.PrepareSurfaces();
				EXPECT_FALSE(Submenu->IsMounted());
				EXPECT_TRUE(Content->HasFocus());
				EXPECT_EQ(Menu->GetOwnedWindow(), Child);
				EXPECT_EQ(Menu->GetPopupMethod(), EPopupMethod::CreateNewWindow);
			}
			else
			{
				EXPECT_EQ(Menu->GetPopupMethod(), EPopupMethod::UseCurrentWindow);
				EXPECT_FALSE(Menu->GetOwnedWindow());
				const auto Bounds = Content->GetArrangedGeometry().Bounds;
				EXPECT_LE(Bounds.Max.x, Geometry.GetLogicalSize().x);
				EXPECT_LE(Bounds.Max.y, Geometry.GetLogicalSize().y);
				EXPECT_LT(Bounds.Min.y, Bounds.Max.y);
			}
			Previous = Menu;
		}
		Input->OnKeyDown(Native, EKey::Enter, EKeyModFlags::None, false);
		Input->OnKeyUp(Native, EKey::Enter, EKeyModFlags::None);
		App.PrepareSurfaces();
		EXPECT_EQ(Calls, 1);
		EXPECT_TRUE(Owner->HasFocus());
		auto Menu = App.PushMenu(Owner, {}, Builder.MakeWidget(), Point, FPopupTransitionEffect::ContextMenu);
		ASSERT_TRUE(Menu);
		App.PrepareSurfaces();
		Input->OnWindowFocus(Native, false);
		App.PrepareSurfaces();
		EXPECT_FALSE(Menu->GetContent()->IsMounted());
		EXPECT_EQ(Calls, 1);
		App.RequestDestroyWindow(Window);
	}

	TEST_F(FEditorShellDesktopTests, NativeWindowReselectsArtworkAndGlyphsOnMonitorTransfer)
	{
		auto& App = Mona::FSlateApplication::Get();
		const auto Displays = EnumerateMonitors();
		const auto Other = std::ranges::find_if(Displays, [&](const auto& Display) {
			return Display.DpiScale != Displays.front().DpiScale;
		});
		if (Other == Displays.end()) GTEST_SKIP() << "Two displays at different scales required";
		const auto Brush = EditorIcon(EEditorIcon::Search);
		auto Icon = MNew<MImage>({.Brush = Brush});
		auto Label = MNew<MLabel>({.Text = "Search 搜索"});
		auto Content = MNew<MHorizontalBox>({});
		Content->AddSlot({.Content = Icon, .Layout = {.Vertical = EMonaAlign::Center}});
		Content->AddSlot({.Content = Label});
		auto Window = MNew<MWindow>({});
		Window->SetTitle("Durin icon scale test");
		Window->ReshapeWindow({100, 100}, {320, 160});
		ASSERT_TRUE(Window->SetContent(Content));
		Mona::FMonaSurfaceSubmission Last{};
		App.InitializeRenderer(std::make_unique<Durin::Tests::FMonaTestRenderer>([&](Mona::FMonaSurfaceSubmission Packet) { Last = std::move(Packet); }));
		ASSERT_TRUE(App.AddNativeWindow(Window, false));
		FEditorStyle Theme;
		ASSERT_TRUE(Theme.Publish({}));
		ASSERT_TRUE(App.SetSurfaceStyleSource(Window, Theme.GetSource()));
		Window->ShowWindow();
		for (const auto* Display : {&Displays.front(), &*Other, &Displays.front(), &*Other, &Displays.front()})
		{
			const float Scale = Display->DpiScale;
			SCOPED_TRACE(Scale);
			const auto Pos = Display->WorkPosition;
			Window->ReshapeWindow({float(Pos.x + 80), float(Pos.y + 100)}, FVector2f{240, 90} * Scale);
			App.PollEvents();
			Last = {};
			App.PrepareSurfaces();
			App.SubmitSurfaces();
			EXPECT_FLOAT_EQ(Icon->GetArrangedGeometry().PixelScale, Scale);
			EXPECT_EQ(Icon->GetCachedDesiredSize(), FVector2f(16.f));
			ASSERT_EQ(Last.BatchData.Batches.size(), 1u);
			EXPECT_EQ(Last.ResourceFor(Last.BatchData.Batches.front().Image).Artwork, Brush.IconSource->Resolve(Scale));
			const auto Mask = Last.ResourceFor(Last.BatchData.Batches.back().Mask).Text;
			ASSERT_TRUE(Mask);
			const auto Revision = Mask->Revision;
			App.PrepareSurfaces();
			App.SubmitSurfaces();
			ASSERT_EQ(Last.BatchData.Batches.size(), 1u);
			EXPECT_EQ(Last.ResourceFor(Last.BatchData.Batches.back().Mask).Text, Mask);
			EXPECT_EQ(Mask->Revision, Revision);
		}
		App.RequestDestroyWindow(Window);
	}
#endif

	class FDockProfileTests : public FEditorShellDesktopTests
	{
	protected:
		FFilePath Directory = Testing::CreateTestFixtureDirectory("DockSettings");
		static auto Center(const std::shared_ptr<MLabel>& Caption, const std::shared_ptr<MWindow>& Window) -> FVector2d
		{
			const auto Bounds = Caption->GetArrangedGeometry().Bounds;
			return FVector2d((Bounds.Min + Bounds.Max) * .5f * Window->GetWindowGeometryInScreen().Scale);
		}

		auto TearDown() -> void override
		{
			FEditorShellDesktopTests::TearDown();
			Testing::RemoveTestWorkDirectory(Directory);
		}
	};

	TEST_F(FDockProfileTests, ChildFloatsFollowTheirMajorAndRetireOnClose)
	{
		using namespace Dock;
		auto& App = Mona::FSlateApplication::Get();
		App.InitializeRenderer(std::make_unique<Mona::FMonaNullRenderer>());
		auto Parent = MNew<MWindow>({});
		Parent->ReshapeWindow({40, 80}, {720, 480});
		ASSERT_TRUE(App.AddNativeWindow(Parent));
		const auto Env = GetEnvironment(*Parent);
		if (Env.Displays.empty()) GTEST_SKIP() << "No display available";
		const FKey Main{"Host", "Main"}, Owner{"Host", "Owner"}, A{"Local", "A"}, B{"Local", "B"};
		FProfile Host{"Host", 1, {{.Id = "Main", .Role = ETabRole::Major}, {.Id = "Owner", .Role = ETabRole::Major}}, Stack(Main)};
		Host.GlobalScope = Host.Scope;
		Host.MainTab = Main;
		Host.DefaultRoot.Tabs.push_back(Owner);
		Host.DefaultRoot.Selected = Owner;
		auto Root = std::make_shared<FTabManager>(Host, Env);
		auto Session = FGlobalTabManager::Create(Root, Parent);
		FProfile Local{"Local", 1, {{"A"}, {"B"}}, Stack(A)};
		auto Child = std::make_shared<FTabManager>(Local, Env);
		ASSERT_TRUE(Session->BindChild(Owner, Child));
		auto Factory = [](const FKey&) { return MNew<MSizeBox>({}); };
		auto MainToken = Root->RegisterSpawner(Host.Panels[0], Factory);
		auto OwnerToken = Root->RegisterSpawner(Host.Panels[1], [&](const FKey&) { return Child->GetPrimaryArea(); });
		auto First = Child->RegisterSpawner(Local.Panels[0], Factory);
		auto Second = Child->RegisterSpawner(Local.Panels[1], Factory);
		ASSERT_TRUE(Child->Mount({}));
		ASSERT_TRUE(Root->Mount({}));
		ASSERT_TRUE(Parent->SetContent(Root->GetPrimaryArea()));
		ASSERT_TRUE(Child->FloatTab(B));
		auto Floating = Child->WindowFor(B);
		ASSERT_TRUE(Floating);
		EXPECT_EQ(Floating->GetParentWindow(), Parent);
		ASSERT_TRUE(Root->FloatTab(Owner));
		auto MajorWindow = Root->WindowFor(Owner);
		EXPECT_NE(MajorWindow, Parent);
		EXPECT_EQ(Child->WindowFor(A), MajorWindow);
		EXPECT_EQ(Floating->GetParentWindow(), MajorWindow);
		ASSERT_TRUE(Child->InvokeTab(B));
		ASSERT_TRUE(Root->MoveTab(Owner, Main));
		App.FlushPendingWindowDestroys();
		EXPECT_EQ(Floating->GetParentWindow(), Parent);
		ASSERT_TRUE(Root->CloseTab(Owner));
		App.FlushPendingWindowDestroys();
		EXPECT_FALSE(Child->GetPrimaryArea());
		EXPECT_FALSE(Floating->GetParentWindow());
	}

	TEST_F(FDockProfileTests, ForeignFloatAndNestedDropsRequireLiveOwnership)
	{
		using namespace Dock;
		auto& App = Mona::FSlateApplication::Get();
		App.InitializeRenderer(std::make_unique<Mona::FMonaNullRenderer>());
		auto Parent = MNew<MWindow>({});
		Parent->ReshapeWindow({40, 80}, {720, 480});
		ASSERT_TRUE(App.AddNativeWindow(Parent));
		const auto Env = GetEnvironment(*Parent);
		if (Env.Displays.empty()) GTEST_SKIP() << "No display available";
		const FKey Main{"Host", "Main"}, Tool{"Host", "Tool"}, A{"Local", "A"};
		FProfile Host{"Host", 1, {{.Id = "Main", .Role = ETabRole::Major}, {.Id = "Tool", .Role = ETabRole::Nomad}}, Stack(Main)};
		Host.GlobalScope = Host.Scope;
		Host.MainTab = Main;
		FProfile Local{"Local", 1, {{"A"}, Host.Panels.back()}, Stack(A)};
		Local.GlobalScope = Host.Scope;
		auto Root = std::make_shared<FTabManager>(Host, Env);
		auto Session = FGlobalTabManager::Create(Root, Parent);
		auto Child = std::make_shared<FTabManager>(Local, Env);
		ASSERT_TRUE(Session->BindChild(Main, Child));
		auto Body = MNew<MSizeBox>({});
		auto Owner = Root->RegisterSpawner(Host.Panels[0], [&](const FKey&) { return Child->GetPrimaryArea(); });
		auto Provider = Root->RegisterSpawner(Host.Panels[1], [&](const FKey&) { return Body; });
		auto Panel = Child->RegisterSpawner(Local.Panels.front(), [](const FKey&) { return MNew<MSizeBox>({}); });
		bool Allow = true;
		std::shared_ptr<MLabel> MainCaption, PanelCaption, ToolCaption;
		auto Caption = [&](const FKey& Key) {
			auto& Label = Key == Tool ? ToolCaption : Key == Main ? MainCaption : PanelCaption;
			return Label = MNew<MLabel>({.Text = Key.Panel});
		};
		ASSERT_TRUE(Child->Mount({.MakeTabContent = Caption,
			.BeginEdit = [&](bool) -> FTabManager::FGuard { return [&] { return Allow; }; }}));
		ASSERT_TRUE(Root->Mount({.MakeTabContent = Caption}));
		ASSERT_TRUE(Parent->SetContent(Root->GetPrimaryArea()));
		ASSERT_TRUE(Child->OpenTab(Tool));
		Allow = false;
		EXPECT_FALSE(Root->FloatTab(Tool));
		App.FlushPendingWindowDestroys();
		EXPECT_TRUE(Parent->GetChildWindows().empty());
		EXPECT_TRUE(Parent->ContainsWidget(Body));
		Allow = true;
		ASSERT_TRUE(Root->FloatTab(Tool));
		auto Window = Root->WindowFor(Tool);
		ASSERT_TRUE(Window && Window != Parent);
		EXPECT_TRUE(Window->ContainsWidget(Body));
		EXPECT_FALSE(Child->FindArea(Tool));
		ASSERT_TRUE(Child->MoveTab(Tool, A));
		App.FlushPendingWindowDestroys();
		EXPECT_TRUE(Parent->ContainsWidget(Body));
		EXPECT_TRUE(Parent->GetChildWindows().empty());
		EXPECT_FALSE(Root->FindArea(Tool));

		// Nested wells must reject a local panel without bubbling or tearing it off.
		auto* Input = App.GetMessageHandler();
		const auto Native = Parent->GetNativeWindow();
		Input->OnWindowFocus(Native, true);
		auto DragToMain = [&](const std::shared_ptr<MLabel>& Source) {
			App.PrepareSurfaces();
			const auto Point = Center(MainCaption, Parent);
			Input->OnMouseDown(Native, EMouseButton::Left, Center(Source, Parent));
			Input->OnMouseMove(Native, Point);
			ASSERT_TRUE(App.IsDragDropping());
			Input->OnMouseUp(Native, EMouseButton::Left, Point);
		};
		const auto Before = Child->PersistLayout();
		DragToMain(PanelCaption);
		App.ProcessDeferredEvents();
		EXPECT_EQ(Child->PersistLayout(), Before);
		EXPECT_TRUE(Parent->GetChildWindows().empty());
		DragToMain(ToolCaption);
		EXPECT_TRUE(Child->FindArea(Tool));
		App.ProcessDeferredEvents();
		ASSERT_TRUE(Root->FindArea(Tool));
		EXPECT_FALSE(Child->FindArea(Tool));
		EXPECT_TRUE(Parent->ContainsWidget(Body));

		ASSERT_TRUE(Root->ActivateTab(Main));
		ASSERT_TRUE(Child->MoveTab(Tool, A));
		DragToMain(ToolCaption);
		Provider.reset();
		Provider = Root->RegisterSpawner(Host.Panels[1], [&](const FKey&) { return Body; });
		ASSERT_TRUE(Provider);
		App.ProcessDeferredEvents();
		EXPECT_TRUE(Child->FindArea(Tool));
		EXPECT_FALSE(Root->FindArea(Tool));
	}

	TEST_F(FDockProfileTests, TabDragKeepsCaptureAndPublishesOneWindowOnlyOnDesktopRelease)
	{
		using namespace Dock;
		struct FRenderer final : Mona::FMonaNullRenderer
		{
			bool Reject = false;
			auto SupportsNativePopups() const -> bool override { return true; }
			auto CreateSurfaceViewport(const std::shared_ptr<MWindow>& Window) -> bool override
			{
				return Window->IsPopupWindow() || !Reject;
			}
		};
		auto& App = Mona::FSlateApplication::Get();
		auto Renderer = std::make_unique<FRenderer>();
		auto* Output = Renderer.get();
		App.InitializeRenderer(std::move(Renderer));
		auto Parent = MNew<MWindow>({});
		Parent->ReshapeWindow({50, 100}, {460, 360});
		ASSERT_TRUE(App.AddNativeWindow(Parent));
		const auto Env = GetEnvironment(*Parent);
		if (Env.Displays.empty()) GTEST_SKIP() << "No display available";
		const auto& Display = Env.Displays.front();
		const FVector2d Desktop{Display.OriginX + Display.Width * Display.Scale - 32,
			Display.OriginY + Display.Height * Display.Scale - 32};
		if (App.FindPointerWindow(Desktop)) GTEST_SKIP() << "No desktop margin";
		const FKey A{"Local", "Alpha"}, B{"Local", "Beta"};
		FProfile Profile{"Local", 1, {{"Alpha"}, {.Id = "Beta", .FloatingSize = {260, 180}}}, Stack(A)};
		auto Tabs = std::make_shared<FTabManager>(Profile, Env);
		auto Body = MNew<MSizeBox>({});
		std::shared_ptr<MLabel> First, Second;
		ASSERT_TRUE(Tabs->Mount({
			.Resolve = [&](const FKey& Key) { return Key == B ? Body : MNew<MSizeBox>({}); },
			.MakeTabContent = [&](const FKey& Key) { return (Key == A ? First : Second) = MNew<MLabel>({.Text = Key.Panel}); },
			.ParentWindow = Parent}));
		ASSERT_TRUE(Parent->SetContent(Tabs->GetPrimaryArea()));
		ASSERT_TRUE(Tabs->OpenTab(B));
		auto* Input = App.GetMessageHandler();
		auto Native = Parent->GetNativeWindow();
		Input->OnWindowFocus(Native, true);
		App.PrepareSurfaces();
		const auto Screen = Parent->GetWindowGeometryInScreen();
		const auto Outside = Screen.DesktopToClient(Desktop);
		auto Begin = [&](const auto& Window, FVector2d Point) {
			const auto Handle = Window->GetNativeWindow();
			Input->OnWindowFocus(Handle, true);
			Input->OnMouseDown(Handle, EMouseButton::Left, Center(Second, Window));
			Input->OnMouseMove(Handle, Point);
			EXPECT_TRUE(App.IsDragDropping());
			EXPECT_EQ(App.GetPointerCaptureWindow(), Handle);
		};
		auto Release = [&](const auto& Window, FVector2d Point) {
			Input->OnMouseUp(Window->GetNativeWindow(), EMouseButton::Left, Point);
			EXPECT_FALSE(App.IsDragDropping());
			App.ProcessDeferredEvents();
			App.PrepareSurfaces();
		};
		const auto Original = Tabs->PersistLayout();
		Begin(Parent, Outside);
		App.PrepareSurfaces();
		auto Preview = std::ranges::find_if(Parent->GetChildWindows(), [](const auto& W) { return W->IsInputTransparent(); });
		ASSERT_NE(Preview, Parent->GetChildWindows().end());
		auto Hint = *Preview;
		EXPECT_TRUE(Hint->GetNativeWindow()->IsVisible());
		EXPECT_FALSE(App.FindPointerWindow(Hint->GetWindowGeometryInScreen().Origin + FVector2d{1, 1}));
		EXPECT_EQ(App.GetFocusedWindow(), Native);
		EXPECT_TRUE(Parent->ContainsWidget(Body));
		EXPECT_EQ(Parent->GetWindowGeometryInScreen().Origin, Screen.Origin);
		Input->OnKeyDown(Native, EKey::Escape, EKeyModFlags::None, false);
		EXPECT_FALSE(Hint->GetNativeWindow()->IsVisible());
		Release(Parent, Outside);
		Begin(Parent, Outside);
		Input->OnMouseCaptureLost(Native);
		Release(Parent, Outside);
		Begin(Parent, Outside);
		Input->OnMouseUp(Native, EMouseButton::Left, Outside);
		Parent->MoveWindowTo(FVector2f(Screen.Origin) + FVector2f{12, 0});
		App.ProcessDeferredEvents();
		Parent->MoveWindowTo(FVector2f(Screen.Origin));
		EXPECT_EQ(Tabs->PersistLayout(), Original);
		Output->Reject = true;
		Begin(Parent, Outside);
		Release(Parent, Outside);
		EXPECT_EQ(Tabs->PersistLayout(), Original);
		Output->Reject = false;
		const auto Before = Center(First, Parent);
		Begin(Parent, Before);
		Release(Parent, Before);
		EXPECT_EQ(Tabs->PersistLayout().Areas.front().Root.Tabs, (std::vector{B, A}));
		const FVector2d Edge{Screen.ClientSize.x - 10, Screen.ClientSize.y / 2};
		Begin(Parent, Edge);
		Release(Parent, Edge);
		EXPECT_EQ(Tabs->PersistLayout().Areas.front().Root.Kind, EKind::Horizontal);
		const FVector2d StackPoint{Screen.ClientSize.x / 4, Screen.ClientSize.y / 2};
		Begin(Parent, StackPoint);
		Release(Parent, StackPoint);
		EXPECT_EQ(Tabs->PersistLayout(), Original);
		Begin(Parent, Outside);
		Release(Parent, Outside);
		auto Float = Tabs->WindowFor(B);
		ASSERT_TRUE(Float && Float != Parent);
		ASSERT_EQ(Tabs->PersistLayout().Areas.size(), 2u);
		EXPECT_TRUE(Float->ContainsWidget(Body));
		EXPECT_EQ(Float->GetParentWindow(), Parent);
		const auto Back = Float->GetWindowGeometryInScreen().DesktopToClient(Screen.ClientToDesktop(Center(First, Parent)));
		Begin(Float, Back);
		Release(Float, Back);
		EXPECT_EQ(Tabs->WindowFor(B), Parent);
		EXPECT_TRUE(Parent->ContainsWidget(Body));
		EXPECT_EQ(Tabs->PersistLayout().Areas.size(), 1u);
	}

	TEST_F(FDockProfileTests, FloatingWellMovesTheWindowAndRedocksItsTreeAtomically)
	{
		using namespace Dock;
		auto& App = Mona::FSlateApplication::Get();
		App.InitializeRenderer(std::make_unique<Mona::FMonaNullRenderer>());
		auto Parent = MNew<MWindow>({});
		Parent->ReshapeWindow({40, 80}, {480, 380});
		ASSERT_TRUE(App.AddNativeWindow(Parent));
		const auto Env = GetEnvironment(*Parent);
		if (Env.Displays.empty()) GTEST_SKIP() << "No display available";
		const FKey A{"Local", "Alpha"}, B{"Local", "Beta"}, C{"Local", "Gamma"};
		FProfile Profile{"Local", 1, {{"Alpha"}, {.Id = "Beta", .FloatingSize = {320, 260}}, {"Gamma"}}, Stack(A)};
		auto Tabs = std::make_shared<FTabManager>(Profile, Env);
		auto Beta = MNew<MSizeBox>({});
		auto Gamma = MNew<MSizeBox>({});
		bool Allow = true;
		ASSERT_TRUE(Tabs->Mount({
			.Resolve = [&](const FKey& Key) { return Key == B ? Beta : Key == C ? Gamma : MNew<MSizeBox>({}); },
			.ParentWindow = Parent,
			.BeginEdit = [&](bool) -> FTabManager::FGuard { return [&] { return Allow; }; }}));
		ASSERT_TRUE(Parent->SetContent(Tabs->GetPrimaryArea()));
		ASSERT_TRUE(Tabs->FloatTab(B));
		auto Float = Tabs->WindowFor(B);
		ASSERT_TRUE(Float && Float != Parent);
		const auto Screen = Parent->GetWindowGeometryInScreen();
		const auto Margin = Screen.ClientToDesktop({Screen.ClientSize.x + 36, 32});
		if (!Placement(Env, Margin, {1, 1})) GTEST_SKIP() << "Need desktop beside the primary";
		Float->MoveWindowTo(FVector2f(Margin));
		auto* Input = App.GetMessageHandler();
		auto Drag = [&](FVector2d Desktop, bool SwitchBeforeCommit = false) {
			auto Handle = Float->GetNativeWindow();
			Input->OnWindowFocus(Handle, true);
			App.PrepareSurfaces();
			const auto Geometry = Float->GetWindowGeometryInScreen();
			const auto End = Geometry.DesktopToClient(Desktop);
			Input->OnMouseDown(Handle, EMouseButton::Left, {Geometry.ClientSize.x - 24, 10 * Geometry.Scale});
			Input->OnMouseMove(Handle, End);
			ASSERT_TRUE(App.IsDragDropping());
			Input->OnMouseUp(Handle, EMouseButton::Left, End);
			if (SwitchBeforeCommit) ASSERT_TRUE(Tabs->ActivateTab(B));
			App.ProcessDeferredEvents();
			App.PrepareSurfaces();
			EXPECT_FALSE(App.IsDragDropping());
		};
		const auto Origin = Float->GetWindowGeometryInScreen().Origin;
		Drag(Margin + FVector2d{8, -18});
		ASSERT_EQ(Tabs->WindowFor(B), Float);
		EXPECT_NE(Float->GetWindowGeometryInScreen().Origin, Origin);
		Float->MoveWindowTo(FVector2f(Margin));
		ASSERT_TRUE(Tabs->PlaceNode(C, B, EDockDirection::Below));
		const auto Before = Tabs->PersistLayout();
		ASSERT_EQ(Before.Areas.size(), 2u);
		const auto Edge = Screen.ClientToDesktop({Screen.ClientSize.x - 10, Screen.ClientSize.y / 2});
		Allow = false;
		Drag(Edge);
		EXPECT_EQ(Tabs->PersistLayout(), Before);
		EXPECT_TRUE(Float->ContainsWidget(Beta) && Float->ContainsWidget(Gamma));
		Allow = true;
		Drag(Edge);
		const auto After = Tabs->PersistLayout();
		ASSERT_EQ(After.Areas.size(), 1u);
		EXPECT_EQ(After.Areas.front().Root, Split(EKind::Horizontal, .5, Stack(A), Before.Areas.back().Root));
		EXPECT_TRUE(Parent->ContainsWidget(Beta) && Parent->ContainsWidget(Gamma));
		ASSERT_TRUE(Tabs->FloatTab(B));
		Float = Tabs->WindowFor(B);
		ASSERT_TRUE(Float && Float != Parent);
		Float->MoveWindowTo(FVector2f(Margin));
		ASSERT_TRUE(Tabs->MoveTab(C, B));
		Drag(Screen.ClientToDesktop({Screen.ClientSize.x * .75, Screen.ClientSize.y * .5}), true);
		ASSERT_EQ(Tabs->WindowFor(B), Float);
		ASSERT_EQ(Tabs->WindowFor(C), Float);
		ASSERT_TRUE(Tabs->ActivateTab(C));
		Drag(Screen.ClientToDesktop({Screen.ClientSize.x * .75, 10 * Screen.Scale}));
		const auto Joined = Tabs->PersistLayout();
		ASSERT_EQ(Joined.Areas.size(), 1u);
		EXPECT_EQ(Joined.Areas.front().Root.Tabs, (std::vector{A, B, C}));
		EXPECT_EQ(Joined.Areas.front().Root.Selected, C);
	}

	TEST_F(FDockProfileTests, BrowserFollowsLiveOwnerAndRestoresDrawerFocusOnVeto)
	{
		using namespace Dock;
		using namespace MainFrame;
		struct FView final : ContentBrowser::IRetainedBrowser
		{
			bool Pending = false;
			std::shared_ptr<MEditableText> Search = MNew<MEditableText>({.Text = "", .OnCommit = MEditableText::FCommit{}});
			auto Content() const -> std::shared_ptr<MWidget> override { return Search; }
			auto CanYield() const -> bool override { return !Pending; }
			auto FocusSearch() -> void override { Search->RequestFocus(); }
		};
		auto& App = Mona::FSlateApplication::Get();
		App.InitializeRenderer(std::make_unique<Mona::FMonaNullRenderer>());
		auto Window = MNew<MWindow>({});
		Window->ReshapeWindow({40, 80}, {720, 480});
		ASSERT_TRUE(App.AddNativeWindow(Window));
		const auto Env = GetEnvironment(*Window);
		if (Env.Displays.empty()) GTEST_SKIP() << "No display available";
		auto Host = std::make_shared<FTabManager>(MakeHostDockProfile(), Env);
		auto Child = std::make_shared<FTabManager>(MakeLevelDockProfile(), Env);
		auto Session = FGlobalTabManager::Create(Host, Window);
		ASSERT_TRUE(Session->BindChild(LevelKey, Child));
		auto Overlay = MNew<MOverlay>({});
		auto Drawers = MNew<MDrawerArea>({Overlay, MNew<MSizeBox>({})});
		auto View = std::make_shared<FView>();
		auto Browser = FBrowserDock::Create(Session, Drawers, View);
		ASSERT_TRUE(Browser);
		std::vector<std::shared_ptr<FDockSpawners::FRegistration>> Tokens;
		for (const auto& Panel : Host->GetProfile().Panels)
			Tokens.push_back(Host->RegisterSpawner(Panel, [&](const FKey& Key) {
				return Key == BrowserKey ? Browser->Content() : Child->GetPrimaryArea();
			}));
		for (const auto& Panel : Child->GetProfile().Panels)
			if (Panel.Role != ETabRole::Nomad)
				Tokens.push_back(Child->RegisterSpawner(Panel, [](const FKey&) { return MNew<MSizeBox>({}); }));
		ASSERT_TRUE(LoadDockWorkspace(Directory, *Session, Env));
		bool Allow = true;
		FTabManager::FMountArgs Args{
			.BeginEdit = [&](bool) -> FTabManager::FGuard { return [&] { return Allow && Browser->CanYield(); }; },
			.OnTabForegrounded = [&](const FKey& Key) { if (Key == BrowserKey) Browser->Focus(); }
		};
		ASSERT_TRUE(Child->Mount(Args));
		ASSERT_TRUE(Host->Mount(Args));
		Overlay->AddSlot({.Content = Host->GetPrimaryArea()});
		ASSERT_TRUE(Window->SetContent(Drawers));
		auto* Input = App.GetMessageHandler();
		Input->OnWindowFocus(Window->GetNativeWindow(), true);
		App.PrepareSurfaces();
		Browser->Reveal();
		App.PrepareSurfaces();
		ASSERT_TRUE(Browser->IsOpen());
		EXPECT_TRUE(View->Search->HasFocus());
		View->Search->ResetText("stone");
		View->Pending = true;
		Browser->ToggleDock();
		EXPECT_TRUE(Browser->IsOpen());
		View->Pending = false;
		Allow = false;
		Browser->ToggleDock();
		App.PrepareSurfaces();
		EXPECT_TRUE(Browser->IsOpen());
		EXPECT_TRUE(View->Search->HasFocus());
		Allow = true;
		Browser->ToggleDock();
		App.PrepareSurfaces();
		ASSERT_EQ(Session->FindLiveTool(BrowserKey), Child);
		EXPECT_FALSE(Browser->IsOpen());
		EXPECT_TRUE(View->Search->HasFocus());
		ASSERT_TRUE(Child->FloatTab(BrowserKey));
		auto Float = Child->WindowFor(BrowserKey);
		ASSERT_TRUE(Float && Float != Window);
		Input->OnWindowFocus(Float->GetNativeWindow(), true);
		App.PrepareSurfaces();
		Browser->Reveal();
		EXPECT_TRUE(Float->ContainsWidget(View->Search));
		EXPECT_TRUE(View->Search->HasFocus());
		View->Pending = true;
		EXPECT_FALSE(Host->MoveTab(BrowserKey, LevelKey));
		EXPECT_EQ(Child->WindowFor(BrowserKey), Float);
		View->Pending = false;
		ASSERT_TRUE(Host->MoveTab(BrowserKey, LevelKey));
		Input->OnWindowFocus(Window->GetNativeWindow(), true);
		App.PrepareSurfaces();
		ASSERT_TRUE(Host->ActivateTab(LevelKey));
		EXPECT_TRUE(Browser->IsDocked());
		EXPECT_FALSE(View->Search->IsMounted());
		Browser->Reveal();
		App.PrepareSurfaces();
		EXPECT_TRUE(View->Search->HasFocus());
		ASSERT_TRUE(Host->ActivateTab(LevelKey));
		Browser->ToggleDock();
		EXPECT_FALSE(Browser->IsDocked());
		Browser->Reveal();
		App.PrepareSurfaces();
		EXPECT_TRUE(Browser->IsOpen());
		EXPECT_TRUE(View->Search->HasFocus());
		EXPECT_EQ(View->Search->GetCurrentText(), "stone");

		// Exit with native windows owned by both halves of the workspace.
		const FKey Details{LevelEditor::LevelRootKey, "Details"};
		Browser->ToggleDock();
		ASSERT_EQ(Session->FindLiveTool(BrowserKey), Child);
		ASSERT_TRUE(Host->FloatTab(BrowserKey));
		ASSERT_TRUE(Child->FloatTab(Details));
		std::weak_ptr<MWindow> ToolWindow = Host->WindowFor(BrowserKey);
		std::weak_ptr<MWindow> PanelWindow = Child->WindowFor(Details);
		ASSERT_FALSE(ToolWindow.expired());
		ASSERT_FALSE(PanelWindow.expired());
		const auto GlobalLayout = Host->PersistLayout();
		const auto LocalLayout = Child->PersistLayout();
		Session.reset();
		App.FlushPendingWindowDestroys();
		EXPECT_TRUE(ToolWindow.expired());
		EXPECT_TRUE(PanelWindow.expired());

		Session = FGlobalTabManager::Create(Host, Window);
		ASSERT_TRUE(Session);
		ASSERT_TRUE(Session->BindChild(LevelKey, Child));
		ASSERT_TRUE(LoadDockWorkspace(Directory, *Session, Env));
		EXPECT_EQ(Host->PersistLayout(), GlobalLayout);
		EXPECT_EQ(Child->PersistLayout(), LocalLayout);
	}

	TEST_F(FDockProfileTests, NativeFloatRestoreAndRedockShareWindowOwnership)
	{
		using namespace Dock;
		using namespace MainFrame;
		const FKey Viewport{LevelEditor::LevelRootKey, "Viewport"};
		const FKey Details{LevelEditor::LevelRootKey, "Details"};
		auto& App = Mona::FSlateApplication::Get();
		App.InitializeRenderer(std::make_unique<Mona::FMonaNullRenderer>());
		auto Parent = MNew<MWindow>({});
		Parent->ReshapeWindow({40, 80}, {720, 480});
		ASSERT_TRUE(App.AddNativeWindow(Parent));
		const auto Desktop = Dock::GetEnvironment(*Parent);
		if (Desktop.Displays.empty()) GTEST_SKIP() << "No display available";
		auto Host = std::make_shared<FTabManager>(MakeHostDockProfile(), Desktop);
		auto Session = FGlobalTabManager::Create(Host, Parent);
		auto Tabs = std::make_shared<FTabManager>(MakeLevelDockProfile(), Desktop);
		auto Scene = MNew<MSizeBox>({});
		auto Form = MNew<MSizeBox>({});
		bool AllowDetach = true;
		ASSERT_TRUE(Session->BindChild(LevelKey, Tabs));
		std::vector<std::shared_ptr<FDockSpawners::FRegistration>> Tokens;
		for (const auto& Panel : Host->GetProfile().Panels)
			Tokens.push_back(Host->RegisterSpawner(Panel, [&](const FKey&) { return Tabs->GetPrimaryArea(); }));
		for (const auto& Panel : Tabs->GetProfile().Panels)
			if (Panel.Role != ETabRole::Nomad)
				Tokens.push_back(Tabs->RegisterSpawner(Panel, [&](const FKey& Key) {
					return Key == Viewport ? Scene : Key == Details ? Form : MNew<MSizeBox>({});
				}));
		ASSERT_TRUE(LoadDockWorkspace(Directory, *Session, Desktop));
		FTabManager::FMountArgs Args{
			.BeginEdit = [&](bool Detaching) -> FTabManager::FGuard {
				if (Detaching && !AllowDetach) return {};
				return [] { return true; };
			}
		};
		ASSERT_TRUE(Tabs->Mount(Args));
		ASSERT_TRUE(Parent->SetContent(Tabs->GetPrimaryArea()));
		const FKey Diagnostics{LevelEditor::LevelRootKey, LevelEditor::DiagnosticsPanel};
		const auto Original = Tabs->PersistLayout().Areas.front();
		ASSERT_TRUE(Tabs->OpenTab(Diagnostics));
		auto DiagnosticsWindow = Tabs->FindArea(Diagnostics)->GetManagedWindow();
		ASSERT_TRUE(DiagnosticsWindow);
		ASSERT_TRUE(Tabs->OpenTab(Diagnostics));
		EXPECT_EQ(Tabs->FindArea(Diagnostics)->GetManagedWindow(), DiagnosticsWindow);
		EXPECT_EQ(Tabs->PersistLayout().Areas.size(), 2u);
		EXPECT_EQ(Tabs->PersistLayout().Areas.front(), Original);
		DiagnosticsWindow->RequestCloseWindow();
		App.ProcessDeferredEvents();
		EXPECT_FALSE(Tabs->FindArea(Diagnostics));
		EXPECT_EQ(Tabs->PersistLayout().Areas.front(), Original);
		App.FlushPendingWindowDestroys();
		EXPECT_FALSE(Tabs->FloatTab(Details, "Unavailable display"));
		ASSERT_TRUE(Tabs->FloatTab(Details, Desktop.Displays.back().Id));
		auto Child = Tabs->FindArea(Details)->GetManagedWindow();
		ASSERT_TRUE(Child);
		EXPECT_EQ(Child->GetParentWindow(), Parent);
		AllowDetach = false;
		EXPECT_FALSE(Tabs->MoveTab(Viewport, Details));
		AllowDetach = true;
		EXPECT_TRUE(Parent->ContainsWidget(Scene) && Child->ContainsWidget(Form));
		ASSERT_TRUE(Tabs->MoveTab(Viewport, Details));
		Tabs->Unmount();
		Parent->SetContent(nullptr);
		Child.reset();
		App.FlushPendingWindowDestroys();
		ASSERT_TRUE(LoadDockWorkspace(Directory, *Session, Desktop));
		ASSERT_TRUE(Tabs->Mount(Args, Details));
		ASSERT_TRUE(Parent->SetContent(Tabs->GetPrimaryArea()));
		auto Restored = Tabs->FindArea(Details)->GetManagedWindow();
		ASSERT_TRUE(Restored);
		EXPECT_TRUE(Restored->ContainsWidget(Form));
		AllowDetach = false;
		Restored->RequestCloseWindow();
		App.ProcessDeferredEvents();
		ASSERT_EQ(Tabs->PersistLayout().Areas.size(), 2u);
		AllowDetach = true;
		Restored->RequestCloseWindow();
		ASSERT_EQ(Tabs->PersistLayout().Areas.size(), 2u);
		App.ProcessDeferredEvents();
		ASSERT_EQ(Tabs->PersistLayout().Areas.size(), 1u);
		EXPECT_TRUE(Parent->ContainsWidget(Form));
	}
}
