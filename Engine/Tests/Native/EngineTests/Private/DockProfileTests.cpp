#include "Workspace/DockSettings.h"
#include "Workspace/LevelDockProfile.h"
#include "Docking/DockSpawners.h"
#include "Docking/GlobalTabManager.h"
#include "Misc/FileHelper.h"
#include "NativeTestSupport.h"
#include "Application/MonaInputBindingManager.h"
#include "Application/MonaUICommandList.h"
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

		const FKey Main{"Host", LevelEditor::LevelRootKey}, Browser{"Host", "Content Browser"};
		const std::string OldSplit = R"(MonaDock 1 Host 1 0 1 Vertical 0.6 Stack 1 "LevelEditor" "" "LevelEditor" "" Stack 1 "Content Browser" "" "Content Browser" "")";

		struct FWorkspace
		{
			std::shared_ptr<MWindow> Window = std::make_shared<MWindow>();
			std::shared_ptr<MSizeBox> Body = std::make_shared<MSizeBox>();
			std::shared_ptr<FTabManager> Host, Child;
			std::vector<std::shared_ptr<FDockSpawners::FRegistration>> Tokens;
			std::shared_ptr<FGlobalTabManager> Session;

			auto Load(const FFilePath& Directory, const FEnvironment& Desktop = Env, const FProfile* Override = nullptr) -> bool
			{
				auto Root = MakeHostDockProfile();
				auto Local = Override ? *Override : MakeLevelDockProfile();
				Host = std::make_shared<FTabManager>(Root, Desktop);
				Child = std::make_shared<FTabManager>(Local, Desktop);
				Session = FGlobalTabManager::Create(Host, Window);
				if (!Session || !Session->BindChild(Main, Child)) return false;
				Tokens.push_back(Host->RegisterSpawner(Root.Panels.front(), [this](const FKey&) { return Child->GetPrimaryArea(); }));
				Tokens.push_back(Host->RegisterSpawner(Root.Panels.back(), [this](const FKey&) { return Body; }));
				for (const auto& Panel : Local.Panels)
					if (Panel.Role != ETabRole::Nomad)
						Tokens.push_back(Child->RegisterSpawner(Panel, [](const FKey&) { return std::make_shared<MSizeBox>(); }));
				return LoadDockWorkspace(Directory, *Session, Desktop);
			}

			auto Mount(FTabManager::FMountArgs Root = {}, FTabManager::FMountArgs Local = {}) -> bool
			{
				return Child->Mount(std::move(Local)) && Host->Mount(std::move(Root));
			}
		};

		class FDockProfileTests : public ::testing::Test
		{
		protected:
			FFilePath Directory = Testing::CreateTestFixtureDirectory("DockSettings");
			FFilePath File = Directory / "Workspace.dock";
			FProfile Level = MakeLevelDockProfile();

			std::vector<std::unique_ptr<FWorkspace>> Sessions;
			auto LoadLevel(const FEnvironment& Desktop = Env) -> std::shared_ptr<FTabManager>
			{
				auto& State = Sessions.emplace_back(std::make_unique<FWorkspace>());
				EXPECT_TRUE(State->Load(Directory, Desktop, &Level));
				return State->Child;
			}
			auto TearDown() -> void override
			{
				Sessions.clear();
				Testing::RemoveTestWorkDirectory(Directory);
			}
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
			auto Tabs = LoadLevel();
			ASSERT_TRUE(Tabs->Mount({}));
			Tabs->Unmount();
			EXPECT_FALSE(std::filesystem::exists(File));

			ASSERT_TRUE(Tabs->Mount({}));
			ASSERT_TRUE(Tabs->MoveTab(Details, Outliner));
			ASSERT_TRUE(Tabs->ActivateTab(Outliner));
			const auto Expected = Tabs->PersistLayout();
			Tabs->Unmount();
			ASSERT_TRUE(std::filesystem::exists(File));
			EXPECT_EQ(LoadLevel()->PersistLayout(), Expected);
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

		TEST_F(FDockProfileTests, ExplicitDiagnosticsDockingSurvivesRestore)
		{
			auto Settings = LoadLevel();
			ASSERT_TRUE(Settings->Mount({}));
			const FKey Diagnostics{LevelEditor::LevelRootKey, LevelEditor::DiagnosticsPanel};
			ASSERT_FALSE(Contains(Settings->PersistLayout().Areas.front().Root, Diagnostics));
			ASSERT_TRUE(Settings->OpenTab(Diagnostics, Details));
			ASSERT_TRUE(Settings->SavePersistentLayout());
			auto Restart = LoadLevel();
			ASSERT_TRUE(Restart->Mount({}));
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
			auto Manager = LoadLevel({20, 10});
			ASSERT_TRUE(Manager->Mount({}));
			ASSERT_TRUE(Manager->CloseTab(Details));
			ASSERT_TRUE(Manager->SavePersistentLayout());
			auto Restored = LoadLevel({20, 10});
			EXPECT_EQ(Restored->PersistLayout().Areas.front().Root.Kind, EKind::Horizontal);
			EXPECT_EQ(Restored->PersistLayout(), Manager->PersistLayout());
		}

		TEST_F(FDockProfileTests, RoundTripAndMonitorRemoval)
		{
			auto Settings = LoadLevel();
			auto Floating = Split(EKind::Horizontal, .2, Stack(Outliner), Stack(Details));
			ASSERT_TRUE(Settings->RestoreFrom(Env, {.Areas = {{Stack(Viewport)}, {Floating, {"Side", 1600, 850, 800, 350}}}}));
			Settings->RequestSavePersistentLayout();
			ASSERT_TRUE(Settings->SavePersistentLayout());
			const auto Bytes = Read();
			auto Again = LoadLevel();
			EXPECT_EQ(Settings->PersistLayout(), Again->PersistLayout());
			EXPECT_EQ(Read(), Bytes);
			auto Removed = LoadLevel({800, 600, {{"Main", 400, 480}}});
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
				File = Directory / "Level.dock";
				std::filesystem::remove(Directory / "Workspace.dock");
				Write(Bad);
				auto Settings = LoadLevel();
				ASSERT_TRUE(Settings->Mount({}));
				ASSERT_TRUE(Settings->CloseTab(Details));
				EXPECT_FALSE(Settings->SavePersistentLayout());
				EXPECT_EQ(Read(), Bad);
				ASSERT_TRUE(Settings->ResetLayout());
				ASSERT_TRUE(Settings->SavePersistentLayout());
				EXPECT_EQ(FFileHelper::LoadFileToString(Directory / "Level.dock.rejected").value(), Bad);
				EXPECT_EQ(Read(), Bad);
				EXPECT_TRUE(std::filesystem::exists(Directory / "Workspace.dock"));
			}
		}

		TEST_F(FDockProfileTests, MissingOptionalProviderIsPrunedWithoutRewritingSource)
		{
			auto Settings = LoadLevel();
			ASSERT_TRUE(Settings->Mount({}));
			ASSERT_TRUE(Settings->MoveTab(Details, Outliner));
			ASSERT_TRUE(Settings->SavePersistentLayout());
			const auto Saved = Read();
			std::erase_if(Level.Panels, [](const FPanel& Panel) { return Panel.Id == Details.Panel; });
			Level.DefaultRoot.Children[1] = Stack(Outliner);
			auto Partial = LoadLevel();
			EXPECT_EQ(Partial->PersistLayout().Areas[0].Root, Level.DefaultRoot);
			EXPECT_EQ(Read(), Saved);
		}

		TEST_F(FDockProfileTests, BrowserSplitRestoresIndependently)
		{
			File = Directory / "HostBrowser.dock";
			Write(OldSplit);
			FWorkspace State;
			ASSERT_TRUE(State.Load(Directory));
			ASSERT_TRUE(State.Mount());
			EXPECT_TRUE(State.Host->CanDragTab(Browser));
			EXPECT_FALSE(State.Host->CanDragTab(Main));
			EXPECT_FALSE(State.Host->PlaceNode(Browser, Main, EDockDirection::Below));
			ASSERT_TRUE(State.Host->ResetLayout());
			EXPECT_EQ(State.Session->FindLiveTool(Browser), State.Child);
			ASSERT_TRUE(State.Child->SavePersistentLayout());
			FWorkspace Restart;
			ASSERT_TRUE(Restart.Load(Directory));
			ASSERT_TRUE(Restart.Mount());
			EXPECT_EQ(Restart.Child->PersistLayout(), State.Child->PersistLayout());
			ASSERT_TRUE(Restart.Child->ResetLayout());
			EXPECT_FALSE(Restart.Session->FindLiveTool(Browser));
			EXPECT_EQ(Read(), OldSplit);
		}

		TEST_F(FDockProfileTests, DrawerPlacementUsesSurvivingSlotsAndFallsBackAtCompactSize)
		{
			FWorkspace State;
			ASSERT_TRUE(State.Load(Directory));
			ASSERT_TRUE(State.Mount());
			FMonaWidgetRoot Surface;
			ASSERT_TRUE(Surface.SetSurface({1200, 800}, 1) && Surface.SetContent(State.Host->GetPrimaryArea()));
			auto Dock = [&] {
				Surface.Update();
				return State.Child->DockTool(Browser, EDockDirection::Below, .4);
			};
			ASSERT_TRUE(Dock());
			EXPECT_EQ(State.Child->PersistLayout().Areas.front().Root, Split(EKind::Vertical, .6, Level.DefaultRoot, Stack(Browser)));
			ASSERT_TRUE(State.Child->MoveTab(Browser, Details, true));
			const auto Stacked = State.Child->PersistLayout();
			ASSERT_TRUE(State.Child->CloseTab(Browser));
			ASSERT_TRUE(Dock());
			EXPECT_EQ(State.Child->PersistLayout(), Stacked);
			ASSERT_TRUE(State.Child->PlaceNode(Browser, Details, EDockDirection::Left, .3));
			const auto Side = State.Child->PersistLayout();
			ASSERT_TRUE(State.Child->CloseTab(Browser));
			ASSERT_TRUE(Dock());
			EXPECT_EQ(State.Child->PersistLayout(), Side);
			ASSERT_TRUE(State.Child->ResetLayout());
			ASSERT_TRUE(Surface.SetSurface({500, 120}, 1));
			ASSERT_TRUE(Dock());
			auto Compact = Level.DefaultRoot;
			Compact.Children.front().Tabs.push_back(Browser);
			Compact.Children.front().Selected = Browser;
			EXPECT_EQ(State.Child->PersistLayout().Areas.front().Root, Compact);
		}

		TEST_F(FDockProfileTests, FailedSavePreservesTheLiveLayoutAndCanRetry)
		{
			auto Manager = LoadLevel();
			ASSERT_TRUE(Manager->Mount({}));
			ASSERT_TRUE(std::filesystem::create_directory(File));
			ASSERT_TRUE(Manager->CloseTab(Details));
			EXPECT_FALSE(Manager->SavePersistentLayout());
			EXPECT_FALSE(Contains(Manager->PersistLayout().Areas.front().Root, Details));
			ASSERT_TRUE(std::filesystem::remove(File));
			ASSERT_TRUE(Manager->SavePersistentLayout());
			EXPECT_EQ(LoadLevel()->PersistLayout(), Manager->PersistLayout());
		}

		TEST_F(FDockProfileTests, WorkspaceMovesOneToolAndRestartsFromOneGeneration)
		{
			File = Directory / "HostBrowser.dock";
			Write(OldSplit);
			FWorkspace First;
			ASSERT_TRUE(First.Load(Directory));
			ASSERT_TRUE(First.Mount());
			const auto Migrated = First.Child->PersistLayout();
			EXPECT_EQ(Migrated.Areas.front().Root, Split(EKind::Vertical, .6, Level.DefaultRoot, Stack(Browser)));
			EXPECT_TRUE(First.Host->CanDock(Browser, Main, EPlacement::TabWell));
			EXPECT_FALSE(First.Host->MoveTab(Details, Main));
			ASSERT_TRUE(First.Host->MoveTab(Browser, Main));
			EXPECT_FALSE(First.Child->FindArea(Browser));
			EXPECT_TRUE(First.Host->GetPrimaryArea()->ContainsWidget(First.Body));
			ASSERT_TRUE(First.Child->SavePersistentLayout());
			EXPECT_EQ(Read(), OldSplit);
			Write("stale");
			FWorkspace Second;
			ASSERT_TRUE(Second.Load(Directory));
			ASSERT_TRUE(Second.Mount());
			EXPECT_TRUE(Second.Host->FindArea(Browser));
			EXPECT_FALSE(Second.Child->FindArea(Browser));
			ASSERT_TRUE(Second.Child->PlaceNode(Browser, Details, EDockDirection::Below));
			EXPECT_FALSE(Second.Host->FindArea(Browser));
			EXPECT_TRUE(Second.Child->GetPrimaryArea()->ContainsWidget(Second.Body));
			const auto Changed = Second.Child->PersistLayout();
			ASSERT_TRUE(Second.Host->ResetLayout());
			EXPECT_EQ(Second.Child->PersistLayout(), Changed);
			Second.Session.reset();
			FWorkspace Third;
			ASSERT_TRUE(Third.Load(Directory));
			EXPECT_EQ(Third.Child->PersistLayout(), Changed);
			EXPECT_EQ(Third.Host->PersistLayout().Areas.front().Root, Stack(Main));
		}

		TEST_F(FDockProfileTests, TransferRevalidatesBothHostsAndRestoresSlotsOnLateVeto)
		{
			FWorkspace State;
			ASSERT_TRUE(State.Load(Directory));
			bool RejectSource = false, RejectDestination = false, SawAttachment = false;
			std::shared_ptr<MWidget> OldParent;
			int Notifications = 0;
			ASSERT_TRUE(State.Mount({
				.BeginEdit = [&](bool) -> FTabManager::FGuard {
					return [&] {
						SawAttachment = State.Body->GetParent() != OldParent;
						return !RejectDestination || !SawAttachment;
					};
				},
				.OnTabForegrounded = [&](const FKey&) { ++Notifications; }
			}, {.BeginEdit = [&](bool) -> FTabManager::FGuard {
				return [&] { return !RejectSource; };
			}}));
			ASSERT_TRUE(State.Child->OpenTab(Browser));
			FMonaWidgetRoot Surface;
			ASSERT_TRUE(Surface.SetSurface({1200, 800}, 1) && Surface.SetContent(State.Host->GetPrimaryArea()));
			auto Button = MNew<MButton>({});
			ASSERT_TRUE(State.Body->SetContent(Button));
			Surface.Update();
			ASSERT_TRUE(Surface.SetFocus(Button));
			OldParent = State.Body->GetParent();
			auto Root = State.Host->PersistLayout();
			auto Local = State.Child->PersistLayout();
			RejectSource = true;
			EXPECT_FALSE(State.Host->MoveTab(Browser, Main));
			RejectSource = false;
			RejectDestination = true;
			EXPECT_FALSE(State.Host->MoveTab(Browser, Main));
			EXPECT_TRUE(SawAttachment);
			EXPECT_EQ(Surface.GetFocus(), Button);
			EXPECT_EQ(State.Body->GetParent(), OldParent);
			EXPECT_EQ(State.Host->PersistLayout(), Root);
			EXPECT_EQ(State.Child->PersistLayout(), Local);
			EXPECT_EQ(Notifications, 0);
			RejectDestination = false;
			ASSERT_TRUE(State.Host->MoveTab(Browser, Main));
			EXPECT_EQ(Notifications, 1);
		}

		TEST_F(FDockProfileTests, FailedAttachmentAndOwnerLossKeepTheSource)
		{
			FWorkspace State;
			ASSERT_TRUE(State.Load(Directory));
			bool DestroyTarget = false;
			ASSERT_TRUE(State.Mount({}, {.BeginEdit = [&](bool) -> FTabManager::FGuard {
				if (DestroyTarget) State.Child->Unmount();
				return [] { return true; };
			}}));
			ASSERT_TRUE(State.Host->OpenTab(Browser));
			ASSERT_TRUE(State.Host->ActivateTab(Main));
			const auto Before = State.Host->PersistLayout();
			auto Foreign = std::make_shared<MSizeBox>();
			ASSERT_TRUE(Foreign->SetContent(State.Body));
			EXPECT_FALSE(State.Child->MoveTab(Browser, Viewport));
			EXPECT_EQ(State.Body->GetParent(), Foreign);
			EXPECT_EQ(State.Host->PersistLayout(), Before);
			ASSERT_TRUE(Foreign->SetContent(nullptr));
			DestroyTarget = true;
			EXPECT_FALSE(State.Child->MoveTab(Browser, Viewport));
			EXPECT_EQ(State.Host->PersistLayout(), Before);
			EXPECT_FALSE(State.Child->GetPrimaryArea());
		}

		TEST_F(FDockProfileTests, WorkspaceRetryWritesBothHalvesAndRejectsDuplicateClaims)
		{
			File = Directory / "Workspace.dock";
			FWorkspace Live;
			ASSERT_TRUE(Live.Load(Directory));
			ASSERT_TRUE(Live.Mount());
			ASSERT_TRUE(Live.Child->OpenTab(Browser));
			ASSERT_TRUE(Live.Host->SavePersistentLayout());
			const auto Previous = Read();
			ASSERT_TRUE(Live.Host->MoveTab(Browser, Main));
			// Block the atomic destination and preserve the previous generation.
			const auto Old = Directory / "previous";
			std::filesystem::rename(File, Old);
			ASSERT_TRUE(std::filesystem::create_directory(File));
			EXPECT_FALSE(Live.Child->SavePersistentLayout());
			ASSERT_TRUE(std::filesystem::remove(File));
			std::filesystem::rename(Old, File);
			FWorkspace Restart;
			ASSERT_TRUE(Restart.Load(Directory));
			EXPECT_TRUE(Contains(Restart.Child->PersistLayout().Areas.front().Root, Browser));
			EXPECT_EQ(Read(), Previous);
			ASSERT_TRUE(Live.Host->SavePersistentLayout());
			FWorkspace Saved;
			ASSERT_TRUE(Saved.Load(Directory));
			EXPECT_EQ(Saved.Host->PersistLayout(), Live.Host->PersistLayout());
			EXPECT_EQ(Saved.Child->PersistLayout(), Live.Child->PersistLayout());

			auto Bad = Read();
			const auto At = Bad.find("MonaDock 2 LevelEditor 1\n0\n");
			ASSERT_NE(At, std::string::npos);
			Bad.replace(Bad.find("\n0\n", At), 3, "\n1 \"Host\" \"Content Browser\" \"\"\n");
			Write(Bad);
			FWorkspace Rejected;
			ASSERT_TRUE(Rejected.Load(Directory));
			EXPECT_EQ(Rejected.Host->PersistLayout().Areas.front().Root, Stack(Main));
			ASSERT_TRUE(Rejected.Child->ResetLayout());
			EXPECT_FALSE(Rejected.Child->SavePersistentLayout());
			EXPECT_EQ(Read(), Bad);
			ASSERT_TRUE(Rejected.Host->ResetLayout());
			ASSERT_TRUE(Rejected.Host->SavePersistentLayout());
			EXPECT_EQ(FFileHelper::LoadFileToString(Directory / "Workspace.dock.rejected").value(), Bad);
		}

		TEST_F(FDockProfileTests, LegacyImportKeepsFloatingTreesOnMonitorRemoval)
		{
			File = Directory / "Level.dock";
			Write(R"(MonaDock 1 LevelEditor 1 0 2 Stack 1 "Viewport" "" "Viewport" "" "Side" 1600 850 800 350 Horizontal 0.2 Stack 1 "Outliner" "" "Outliner" "" Stack 1 "Details" "" "Details" "")");
			File = Directory / "HostBrowser.dock";
			Write(R"(MonaDock 2 Host 1 0 1 Stack 1 "LevelEditor" "" "LevelEditor" "")");
			FWorkspace State;
			ASSERT_TRUE(State.Load(Directory, {800, 600, {{"Main", 400, 480}}}));
			const auto Layout = State.Child->PersistLayout();
			ASSERT_EQ(Layout.Areas.size(), 2u);
			EXPECT_EQ(Layout.Areas[1].Root, Split(EKind::Horizontal, .2, Stack(Outliner), Stack(Details)));
			EXPECT_EQ(Layout.Areas[1].Bounds, (FBounds{"Main", 0, 130, 400, 350}));
			ASSERT_TRUE(State.Child->ResetLayout());
			EXPECT_FALSE(State.Host->SavePersistentLayout());
			EXPECT_FALSE(std::filesystem::exists(Directory / "Workspace.dock"));
		}

		TEST_F(FDockProfileTests, LegacyCompactBackgroundAndHiddenIntentRemainDistinct)
		{
			File = Directory / "HostBrowser.dock";
			Write(OldSplit);
			{
				FWorkspace Compact;
				ASSERT_TRUE(Compact.Load(Directory, {20, 10}));
				auto Expected = Level.DefaultRoot;
				Expected.Children.front().Tabs.push_back(Browser);
				EXPECT_EQ(Compact.Child->PersistLayout().Areas.front().Root, Expected);
			}
			const auto Snapshot = Directory / "Workspace.dock";
			std::filesystem::remove(Snapshot);
			Write(R"(MonaDock 1 Host 1 0 1 Stack 2 "LevelEditor" "" "LevelEditor" "" "Content Browser" "")");
			{
				FWorkspace Background;
				ASSERT_TRUE(Background.Load(Directory));
				ASSERT_TRUE(Background.Mount());
				EXPECT_FALSE(Background.Host->FindArea(Browser)->IsVisible(Browser));
				ASSERT_TRUE(Background.Child->InvokeTab(Browser));
				EXPECT_TRUE(Background.Host->FindArea(Browser)->IsVisible(Browser));
			}
			std::filesystem::remove(Snapshot);
			Write(R"(MonaDock 1 Host 1 1 "Content Browser" "" 1 Stack 1 "LevelEditor" "" "LevelEditor" "")");
			FWorkspace Hidden;
			ASSERT_TRUE(Hidden.Load(Directory));
			ASSERT_TRUE(Hidden.Mount());
			EXPECT_FALSE(Hidden.Host->FindArea(Browser));
			ASSERT_TRUE(Hidden.Child->OpenTab(Browser));
			EXPECT_TRUE(Hidden.Host->PersistLayout().Hidden.empty());
			EXPECT_TRUE(Hidden.Host->SavePersistentLayout());
		}

		TEST_F(FDockProfileTests, CorruptLegacyNeedsMatchingResetAndSuccessfulBackup)
		{
			File = Directory / "Level.dock";
			Write(R"(MonaDock 1 LevelEditor 1 0 1 Stack 1 "Viewport" "" "Viewport" "")");
			File = Directory / "HostBrowser.dock";
			const std::string Bad = R"(MonaDock 1 Host 1 0 1 Stack 1 "LevelEditor" "")";
			Write(Bad);
			FWorkspace State;
			ASSERT_TRUE(State.Load(Directory));
			ASSERT_TRUE(State.Mount());
			EXPECT_EQ(State.Child->PersistLayout().Areas.front().Root, Stack(Viewport));
			ASSERT_TRUE(State.Child->OpenTab(Details));
			EXPECT_FALSE(State.Child->SavePersistentLayout());
			const auto Backup = Directory / "HostBrowser.dock.rejected";
			ASSERT_TRUE(std::filesystem::create_directory(Backup));
			ASSERT_TRUE(State.Host->ResetLayout());
			EXPECT_FALSE(State.Host->SavePersistentLayout());
			EXPECT_FALSE(std::filesystem::exists(Directory / "Workspace.dock"));
			ASSERT_TRUE(std::filesystem::remove(Backup));
			ASSERT_TRUE(State.Host->SavePersistentLayout());
			EXPECT_EQ(FFileHelper::LoadFileToString(Backup).value(), Bad);
			EXPECT_EQ(Read(), Bad);
		}

		TEST_F(FDockProfileTests, MajorOwnersIsolatePanelsAndShareOneBackgroundTool)
		{
			const FKey A{"Host", "A"}, B{"Host", "B"}, Tool{"Host", "Tool"}, Local{"Editor", "Panel"};
			FProfile Host{"Host", 1, {{.Id = "A", .Role = ETabRole::Major}, {.Id = "B", .Role = ETabRole::Major},
				{.Id = "Tool", .Role = ETabRole::Nomad}}, Stack(A)};
			Host.GlobalScope = Host.Scope;
			Host.MainTab = A;
			Host.DefaultRoot.Tabs.push_back(B);
			FProfile Editor{"Editor", 1, {{"Panel"}, Host.Panels.back()}, Stack(Local)};
			Editor.GlobalScope = Host.Scope;
			auto Root = std::make_shared<FTabManager>(Host, Env);
			auto Window = std::make_shared<MWindow>();
			auto Session = FGlobalTabManager::Create(Root, Window);
			ASSERT_TRUE(Session);
			auto Left = std::make_shared<FTabManager>(Editor, Env);
			auto Right = std::make_shared<FTabManager>(Editor, Env);
			ASSERT_TRUE(Session->BindChild(A, Left));
			ASSERT_TRUE(Session->BindChild(B, Right));
			EXPECT_FALSE(Session->BindChild(A, Right));
			auto First = std::make_shared<MSizeBox>();
			auto Second = std::make_shared<MSizeBox>();
			auto L = Left->RegisterSpawner(Editor.Panels.front(), [&](const FKey&) { return First; });
			auto R = Right->RegisterSpawner(Editor.Panels.front(), [&](const FKey&) { return Second; });
			auto MajorA = Root->RegisterSpawner(Host.Panels[0], [&](const FKey&) { return Left->GetPrimaryArea(); });
			auto MajorB = Root->RegisterSpawner(Host.Panels[1], [&](const FKey&) { return Right->GetPrimaryArea(); });
			auto Body = std::make_shared<MSizeBox>();
			auto Provider = Root->RegisterSpawner(Host.Panels[2], [&](const FKey&) {
				EXPECT_FALSE(Left->InvokeTab(Tool));
				return Body;
			});
			ASSERT_TRUE(Left->Mount({}));
			ASSERT_TRUE(Right->Mount({}));
			ASSERT_TRUE(Root->Mount({}));
			EXPECT_EQ(Session->GetActiveChild(), Left);
			EXPECT_TRUE(Left->GetPrimaryArea()->ContainsWidget(First));
			EXPECT_TRUE(Right->GetPrimaryArea()->ContainsWidget(Second));
			ASSERT_TRUE(Root->InvokeTab(Tool));
			EXPECT_TRUE(Left->GetPrimaryArea()->ContainsWidget(Body));
			Right->Unmount();
			auto Duplicate = Stack(Local);
			Duplicate.Tabs.push_back(Tool);
			ASSERT_TRUE(Right->RestoreFrom(Env, {.Areas = {{Duplicate}}}));
			EXPECT_FALSE(Right->Mount({}));
			ASSERT_TRUE(Right->ResetLayout());
			ASSERT_TRUE(Right->Mount({}));
			ASSERT_TRUE(Left->InvokeTab(Local));
			ASSERT_TRUE(Right->InvokeTab(Local));
			EXPECT_EQ(Session->GetActiveChild(), Right);
			EXPECT_FALSE(Right->OpenTab(Tool));
			ASSERT_TRUE(Right->InvokeTab(Tool));
			EXPECT_EQ(Session->GetActiveChild(), Left);
			EXPECT_TRUE(Root->GetPrimaryArea()->ContainsWidget(Body));
			EXPECT_FALSE(Right->FindArea(Tool));
			EXPECT_EQ(Left->WindowFor(Tool), Window);
			auto Stale = Left->CaptureProvider(Tool);
			ASSERT_TRUE(Stale);
			Provider.reset();
			EXPECT_FALSE(Left->InvokeTab(Tool));
			Provider = Root->RegisterSpawner(Host.Panels[2], [](const FKey&) { return std::make_shared<MSizeBox>(); });
			ASSERT_TRUE(Provider);
			EXPECT_FALSE(Stale());
			EXPECT_FALSE(Left->InvokeTab(Tool));
			ASSERT_TRUE(Left->CloseTab(Tool));
			ASSERT_TRUE(Left->InvokeTab(Tool));
			EXPECT_FALSE(Left->GetPrimaryArea()->ContainsWidget(Body));
			ASSERT_TRUE(Root->CloseTab(B));
			EXPECT_FALSE(Right->GetPrimaryArea());
			EXPECT_FALSE(Session->FindChild(B));
			Root->Unmount();
			EXPECT_FALSE(Left->GetPrimaryArea());
		}

		TEST_F(FDockProfileTests, RevokingAProviderDuringEditRejectsPublication)
		{
			auto Manager = std::make_shared<FTabManager>(Level, Env);
			const auto Factory = [](const FKey&) { return std::make_shared<MSizeBox>(); };
			std::vector<std::shared_ptr<FDockSpawners::FRegistration>> Tokens;
			for (const auto& Panel : Level.Panels) Tokens.push_back(Manager->RegisterSpawner(Panel, Factory));
			auto Window = std::make_shared<MWindow>();
			auto Session = FGlobalTabManager::Create(Manager, Window);
			ASSERT_TRUE(Session);
			ASSERT_TRUE(Manager->Mount({.BeginEdit = [&](bool) -> FTabManager::FGuard {
				Tokens.clear();
				return [] { return true; };
			}}));
			auto Before = Manager->PersistLayout();
			EXPECT_FALSE(Manager->MoveTab(Details, Outliner));
			EXPECT_EQ(Manager->PersistLayout(), Before);
			EXPECT_TRUE(Manager->FindArea(Details)->IsVisible(Details));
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
