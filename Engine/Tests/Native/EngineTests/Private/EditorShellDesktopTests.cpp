#include "Application/GenericApplication.h"
#include "Application/MonaApplication.h"
#include "ApplicationCoreGlobals.h"
#include "CoreGlobals.h"
#include "Docking/MDockingArea.h"
#include "Docking/TabManager.h"
#include "EditorIcons.h"
#include "EditorStyle.h"
#include "MonaTestRenderer.h"
#include "NativeTestSupport.h"
#include "Rendering/MonaNullRenderer.h"
#include "Rendering/MonaSurfaceSubmission.h"
#include "Widgets/MControls.h"
#include "Widgets/MWindow.h"
#include "Workspace/DockSettings.h"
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
			ASSERT_FALSE(Mona::FMonaApplication::IsInitialized());
			if (!InitializeApplicationCore()) GTEST_SKIP() << "Desktop required";
			Initialized = true;
			Previous = GApp;
			Exit = GIsRequestingExit;
			Mona::FMonaApplication::Create();
		}
		auto TearDown() -> void override
		{
			if (!Initialized) return;
			Mona::FMonaApplication::Shutdown();
			GApp = std::move(Previous);
			GIsRequestingExit = Exit;
			ShutdownApplicationCore();
		}
	};

#if defined(_WIN32) || defined(__APPLE__)
	TEST_F(FEditorShellDesktopTests, CompactCommandPopupRoutesArrowsScrollAcceptAndEscape)
	{
		auto& App = Mona::FMonaApplication::Get();
		auto Window = std::make_shared<MWindow>();
		Window->SetTitle("Durin command menu test");
		Window->ReshapeWindow({100, 100}, {360, 190});
		std::vector<size_t> Calls;
		FMonaMenu Entries;
		for (size_t I = 0; I < 24; ++I)
			Entries.push_back({std::format("Action {}", I), {
				.Execute = [&, I] { Calls.push_back(I); }, .CanExecute = [I] { return I != 1; },
				.IsChecked = [I] { return I == 2; }}, {}, "F5"});
		auto Menu = MMenuAnchor::CreateMenu("Commands", std::move(Entries));
		auto Box = std::make_shared<MVerticalBox>();
		Box->AddChild(Menu);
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
		EXPECT_NEAR(End->Max.y, 1.f, .01f);
		Key(EKey::Enter);
		EXPECT_EQ(Calls, (std::vector<size_t>{2, 23}));
		Key(EKey::Enter);
		Key(EKey::Escape);
		EXPECT_FALSE(Menu->IsOpen());
		EXPECT_TRUE(Menu->HasFocus());
		EXPECT_EQ(Calls.size(), 2u);
		App.RequestDestroyWindow(Window);
	}

	TEST_F(FEditorShellDesktopTests, NativeWindowReselectsArtworkAndGlyphsOnMonitorTransfer)
	{
		auto& App = Mona::FMonaApplication::Get();
		const auto Displays = EnumerateMonitors();
		const auto Other = std::ranges::find_if(Displays, [&](const auto& Display) {
			return Display.DpiScale != Displays.front().DpiScale;
		});
		if (Other == Displays.end()) GTEST_SKIP() << "Two displays at different scales required";
		const auto Brush = EditorIcon(EEditorIcon::Search);
		auto Icon = std::make_shared<MImage>(Brush);
		auto Label = std::make_shared<MLabel>("Search 搜索");
		auto Content = std::make_shared<MHorizontalBox>();
		Content->AddChild(Icon, {}, {.Vertical = EMonaAlign::Center});
		Content->AddChild(Label);
		auto Window = std::make_shared<MWindow>();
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
		auto TearDown() -> void override
		{
			FEditorShellDesktopTests::TearDown();
			Testing::RemoveTestWorkDirectory(Directory);
		}
	};

	TEST_F(FDockProfileTests, NativeFloatRestoreAndRedockShareWindowOwnership)
	{
		using namespace Dock;
		using MainFrame::LoadDockLayout;
		const auto File = Directory / "Level.dock";
		const auto Level = LevelEditor::MakeDockProfile();
		const FKey Viewport{LevelEditor::LevelRootKey, "Viewport"};
		const FKey Details{LevelEditor::LevelRootKey, "Details"};
		auto& App = Mona::FMonaApplication::Get();
		App.InitializeRenderer(std::make_unique<Mona::FMonaNullRenderer>());
		auto Parent = std::make_shared<MWindow>();
		Parent->ReshapeWindow({40, 80}, {720, 480});
		ASSERT_TRUE(App.AddNativeWindow(Parent));
		const auto Desktop = Dock::GetEnvironment(*Parent);
		if (Desktop.Displays.empty()) GTEST_SKIP() << "No display available";
		auto Tabs = LoadDockLayout(File, Level, Desktop);
		auto Scene = std::make_shared<MSizeBox>();
		auto Form = std::make_shared<MSizeBox>();
		bool AllowDetach = true;
		FTabManager::FMountArgs Args{
			.Resolve = [&](const FKey& Key) {
				return Key == Viewport ? Scene : Key == Details ? Form : std::make_shared<MSizeBox>();
			},
			.ParentWindow = Parent,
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
		Tabs = LoadDockLayout(File, Level, Desktop);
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
