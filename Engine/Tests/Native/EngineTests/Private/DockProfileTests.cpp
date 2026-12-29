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
#include "Widgets/MWindow.h"
#include "Widgets/MControls.h"
#include "Widgets/MonaWidgetRoot.h"
#include "Widgets/MListView.h"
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

		auto Mount(const std::shared_ptr<FTabManager>& Manager) -> bool
		{
			return Manager->Mount({.Resolve = [](const FKey&) { return std::make_shared<MSizeBox>(); }});
		}

		TEST_F(FDockProfileTests, UnmountDisconnectsSurvivingAreas)
		{
			auto Tabs = std::make_shared<FTabManager>(Level, Env);
			ASSERT_TRUE(Mount(Tabs));
			auto Area = Tabs->GetPrimaryArea();
			EXPECT_EQ(Area->GetTabManager(), Tabs);
			Tabs->Unmount();
			EXPECT_FALSE(Area->GetTabManager());
			ASSERT_TRUE(Mount(Tabs));
			EXPECT_TRUE(Tabs->FindArea(Details));
		}

		TEST_F(FDockProfileTests, UnmountSavesOnlyChangedLayouts)
		{
			auto Tabs = LoadDockLayout(File, Level, Env);
			ASSERT_TRUE(Mount(Tabs));
			Tabs->Unmount();
			EXPECT_FALSE(std::filesystem::exists(File));

			ASSERT_TRUE(Mount(Tabs));
			ASSERT_TRUE(Tabs->MoveTab(Details, Outliner));
			ASSERT_TRUE(Tabs->ActivateTab(Outliner));
			const auto Expected = Tabs->PersistLayout();
			Tabs->Unmount();
			ASSERT_TRUE(std::filesystem::exists(File));
			EXPECT_EQ(LoadDockLayout(File, Level, Env)->PersistLayout(), Expected);
		}

		TEST_F(FDockProfileTests, PlacementUsesMonitorWorkOriginAndScale)
		{
			const FEnvironment Dual{1600, 900, {{"Main", 1600, 900}, {"Side", 1280, 800, -1920, 40, 1.5}}};
			const auto Bounds = Placement(Dual, {-1770, 190}, {1200, 900});
			ASSERT_TRUE(Bounds);
			EXPECT_EQ(*Bounds, (FBounds{"Side", 100, 100, 800, 600}));
			EXPECT_FALSE(Placement(Dual, {3000, 0}, {100, 100}));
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

		TEST_F(FDockProfileTests, NativeFloatRestoreAndRedockShareWindowOwnership)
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

		TEST_F(FDockProfileTests, ExplicitDiagnosticsDockingSurvivesRestore)
		{
			auto Settings = LoadDockLayout(File, Level, Env);
			ASSERT_TRUE(Mount(Settings));
			const FKey Diagnostics{LevelEditor::LevelRootKey, LevelEditor::DiagnosticsPanel};
			ASSERT_FALSE(Contains(Settings->PersistLayout().Areas.front().Root, Diagnostics));
			ASSERT_TRUE(Settings->OpenTab(Diagnostics, Details));
			ASSERT_TRUE(Settings->SavePersistentLayout());
			auto Restart = LoadDockLayout(File, Level, Env);
			ASSERT_TRUE(Mount(Restart));
			ASSERT_TRUE(Restart->OpenTab(Diagnostics));
			const auto Root = Restart->PersistLayout().Areas.front().Root;
			ASSERT_EQ(Root.Children.size(), 2u);
			EXPECT_EQ(Root.Children.front().Selected, Viewport);
			EXPECT_TRUE(Contains(Root.Children.back(), Diagnostics));
			ASSERT_TRUE(Restart->CloseTab(Diagnostics));
			EXPECT_FALSE(Contains(Restart->PersistLayout().Areas.front().Root, Diagnostics));
		}

		TEST_F(FDockProfileTests, SmallHostsKeepTheRestoredSplitTree)
		{
			auto Manager = LoadDockLayout(File, Level, {20, 10});
			ASSERT_TRUE(Mount(Manager));
			ASSERT_TRUE(Manager->CloseTab(Details));
			ASSERT_TRUE(Manager->SavePersistentLayout());
			auto Restored = LoadDockLayout(File, Level, {20, 10});
			EXPECT_EQ(Restored->PersistLayout().Areas.front().Root.Kind, EKind::Horizontal);
			EXPECT_EQ(Restored->PersistLayout(), Manager->PersistLayout());
		}

		TEST_F(FDockProfileTests, RoundTripAndMonitorRemoval)
		{
			auto Settings = LoadDockLayout(File, Level, Env);
			auto Floating = Split(EKind::Horizontal, .2, Stack(Outliner), Stack(Details));
			ASSERT_TRUE(Settings->RestoreFrom(Env, {.Areas = {{Stack(Viewport)}, {Floating, {"Side", 1600, 850, 800, 350}}}}));
			Settings->RequestSavePersistentLayout();
			ASSERT_TRUE(Settings->SavePersistentLayout());
			const auto Bytes = Read();
			auto Again = LoadDockLayout(File, Level, Env);
			EXPECT_EQ(Settings->PersistLayout(), Again->PersistLayout());
			EXPECT_EQ(Read(), Bytes);
			auto Removed = LoadDockLayout(File, Level, {800, 600, {{"Main", 400, 480}}});
			const auto Smaller = Removed->PersistLayout();
			ASSERT_EQ(Smaller.Areas.size(), 2u);
			EXPECT_EQ(Smaller.Areas[1].Bounds, (FBounds{"Main", 0, 130, 400, 350}));
			EXPECT_EQ(Smaller.Areas[1].Root, Again->PersistLayout().Areas[1].Root);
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
				ASSERT_TRUE(Mount(Settings));
				ASSERT_TRUE(Settings->CloseTab(Details));
				ASSERT_TRUE(Settings->SavePersistentLayout());
				EXPECT_EQ(Read(), Bad);
				ASSERT_TRUE(Settings->ResetLayout());
				ASSERT_TRUE(Settings->SavePersistentLayout());
				EXPECT_EQ(FFileHelper::LoadFileToString(Directory / "Level.dock.rejected").value(), Bad);
				EXPECT_NE(Read(), Bad);
			}
		}

		TEST_F(FDockProfileTests, MissingOptionalProviderIsPrunedWithoutRewritingSource)
		{
			auto Settings = LoadDockLayout(File, Level, Env);
			ASSERT_TRUE(Mount(Settings));
			ASSERT_TRUE(Settings->MoveTab(Details, Outliner));
			ASSERT_TRUE(Settings->SavePersistentLayout());
			const auto Saved = Read();
			std::erase_if(Level.Panels, [](const FPanel& Panel) { return Panel.Id == Details.Panel; });
			Level.DefaultRoot.Children[1] = Stack(Outliner);
			auto Partial = LoadDockLayout(File, Level, Env);
			EXPECT_EQ(Partial->PersistLayout().Areas[0].Root, Level.DefaultRoot);
			EXPECT_EQ(Read(), Saved);
		}

		TEST_F(FDockProfileTests, BrowserSplitRestoresIndependently)
		{
			const auto Profile = MakeHostDockProfile();
			const FKey Browser{"Host", "Content Browser"};
			const auto& Root = Profile.DefaultRoot.Selected;
			auto Host = LoadDockLayout(File, Profile, Env);
			ASSERT_TRUE(Mount(Host));
			ASSERT_TRUE(Host->PlaceNode(Browser, Root, EDockDirection::Below, .4));
			ASSERT_TRUE(Host->SavePersistentLayout());
			auto Restart = LoadDockLayout(File, Profile, Env);
			ASSERT_TRUE(Mount(Restart));
			EXPECT_EQ(Restart->PersistLayout(), Host->PersistLayout());
			ASSERT_EQ(Restart->PersistLayout().Areas.front().Root.Kind, EKind::Vertical);
			EXPECT_TRUE(Restart->CloseTab(Browser));
			EXPECT_EQ(Restart->PersistLayout().Areas.front().Root, Profile.DefaultRoot);
			EXPECT_TRUE(Restart->PlaceNode(Browser, Root, EDockDirection::Below, .4));
			EXPECT_EQ(Restart->PersistLayout(), Host->PersistLayout());
		}

		TEST_F(FDockProfileTests, FailedSavePreservesTheLiveLayoutAndCanRetry)
		{
			auto Manager = LoadDockLayout(File, Level, Env);
			ASSERT_TRUE(Mount(Manager));
			ASSERT_TRUE(std::filesystem::create_directory(File));
			ASSERT_TRUE(Manager->CloseTab(Details));
			EXPECT_FALSE(Manager->SavePersistentLayout());
			EXPECT_FALSE(Contains(Manager->PersistLayout().Areas.front().Root, Details));
			ASSERT_TRUE(std::filesystem::remove(File));
			ASSERT_TRUE(Manager->SavePersistentLayout());
			EXPECT_EQ(LoadDockLayout(File, Level, Env)->PersistLayout(), Manager->PersistLayout());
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
