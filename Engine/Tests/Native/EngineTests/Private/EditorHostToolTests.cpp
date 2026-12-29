#include "Editor/EditorHostFixture.h"
#include "Modules/ModuleManager.h"
#include "Notifications/Notification.h"
#include "Panels/MActivityHistory.h"
#include "Tools/EditorToolSubsystem.h"
#include <gtest/gtest.h>

#include "Framework/Application/SlateApplication.h"
#include "ApplicationCoreGlobals.h"
#include "CoreGlobals.h"
#include "MainFrameExit.h"
#include "AssetCompatibilityWindow.h"
#include "ExportWindow.h"
#include "Editor/EditorEngine.h"
#include "DObject/StrongObjectPtr.h"
#include "Widgets/MonaWidgetRoot.h"
#include "Widgets/MControls.h"
#include "Window/GenericWindow.h"
#include "Settings/EditorSettings.h"
#include "Widgets/MWindow.h"

namespace Durin::MainFrame
{
	namespace
	{
		auto FindButton(FMonaWidgetRoot& Root, std::string_view Caption) -> std::shared_ptr<MButton>
		{
			for (float Y = 6; Y < 540; Y += 12)
				for (float X = 6; X < 960; X += 24)
					for (const auto& Entry : Root.GetBubblePath({X, Y}))
						if (auto Button = std::dynamic_pointer_cast<MButton>(Entry.Widget); Button &&
							(Button->GetCaption() == Caption || Button->GetName() == FName(Caption)))
							return Button;
			return {};
		}
	}

	TEST(FMainFrameWindowTests, ExportTracksSavePermissionAndRetiresClosedControls)
	{
		TStrongObjectPtr<DEditorEngine> Editor(NewObject<DEditorEngine>());
		bool Allowed = true;
		FExportWindow Window(*Editor, [&] { return Allowed; }, [] { return false; });
		FMonaWidgetRoot Root;
		ASSERT_TRUE(Root.SetSurface({960, 540}, 1));
		ASSERT_TRUE(Root.SetContent(Window.Open()));
		Root.Update();
		auto Export = FindButton(Root, "Export...");
		ASSERT_TRUE(Export);
		EXPECT_TRUE(Export->IsEnabled());
		Allowed = false;
		Root.Update();
		EXPECT_FALSE(Export->IsEnabled());
		Window.Close();
		Allowed = true;
		Root.Update();
		EXPECT_FALSE(Export->IsEnabled());
		ASSERT_TRUE(Root.SetContent(Window.Open()));
		Root.Update();
		auto Reopened = FindButton(Root, "Export...");
		ASSERT_TRUE(Reopened);
		EXPECT_NE(Export, Reopened);
		EXPECT_TRUE(Reopened->IsEnabled());
	}

	TEST(FMainFrameWindowTests, CompatibilityStartsOnResultsWithoutApplicationQueue)
	{
		TStrongObjectPtr<DEditorEngine> Editor(NewObject<DEditorEngine>());
		FAssetCompatibilityWindow Window(*Editor, [] { return true; });
		FMonaWidgetRoot Root;
		ASSERT_TRUE(Root.SetSurface({960, 540}, 1));
		ASSERT_TRUE(Root.SetContent(Window.Open({}, {})));
		Root.Update();
		EXPECT_TRUE(FindButton(Root, "Check Project Assets"));
		EXPECT_FALSE(FindButton(Root, "Cancel Check"));
		EXPECT_FALSE(FindButton(Root, "Apply"));
		Window.Close();
	}

	TEST(FMainFrameExitTests, PrimaryCloseCanBeCancelledThenApprovedWithIndependentWindows)
	{
		ASSERT_FALSE(Mona::FSlateApplication::IsInitialized());
		struct FRestore
		{
			std::shared_ptr<FGenericApplication> Previous = GApp;
			bool bExit = GIsRequestingExit;
			~FRestore()
			{
				Mona::FSlateApplication::Shutdown();
				GApp = std::move(Previous);
				GIsRequestingExit = bExit;
			}
		} Restore;
		GIsRequestingExit = false;
		Mona::FSlateApplication::Create();
		auto& App = Mona::FSlateApplication::Get();
		FMainFrameExit Exit;
		auto Primary = std::make_shared<MWindow>();
		auto Asset = std::make_shared<MWindow>();
		Primary->SetNativeWindow(std::make_shared<FGenericWindow>());
		Asset->SetNativeWindow(std::make_shared<FGenericWindow>());
		ASSERT_TRUE(App.AddWindow(Primary, false));
		ASSERT_TRUE(App.AddWindow(Asset, false));
		Primary->SetCloseRequestHandler([&] { Exit.Request(); });
		App.OnWindowCloseRequested(Primary->GetNativeWindow());
		ASSERT_TRUE(Exit.IsPending());
		Exit.Cancel();
		Exit.Approve();
		EXPECT_FALSE(IsEngineExitRequested());
		EXPECT_FALSE(Exit.IsApproved());

		App.OnWindowCloseRequested(Primary->GetNativeWindow());
		EXPECT_FALSE(IsEngineExitRequested());
		Exit.Approve();
		EXPECT_TRUE(Exit.IsApproved());
		EXPECT_TRUE(IsEngineExitRequested());
		App.FlushPendingWindowDestroys();
		EXPECT_EQ(App.GetWindows().size(), 2u);
	}

	TEST(FEditorSettingsTests, ScopedRegistrationRejectsDuplicatesAndTransfersOwnership)
	{
		auto& Registry = FEditorSettingsRegistry::Get();
		const auto HasPage = [&](std::string_view Id) {
			return std::ranges::any_of(Registry.GetPages(), [&](const auto& Page) { return Page.Id == Id; });
		};
		{
			FEditorSettingsPageRegistration First({.Id = "test.settings.first", .Label = "First", .Describe = [](ISettingsForm&) {}});
			ASSERT_TRUE(First.IsValid());
			FEditorSettingsPageRegistration Duplicate({.Id = "test.settings.first", .Label = "Duplicate", .Describe = [](ISettingsForm&) {}});
			EXPECT_FALSE(Duplicate.IsValid());
			FEditorSettingsPageRegistration Moved(std::move(First));
			EXPECT_FALSE(First.IsValid());
			EXPECT_TRUE(HasPage("test.settings.first"));
			FEditorSettingsPageRegistration Second({.Id = "test.settings.second", .Label = "Second", .Describe = [](ISettingsForm&) {}});
			Second = std::move(Moved);
			EXPECT_FALSE(HasPage("test.settings.second"));
			EXPECT_TRUE(HasPage("test.settings.first"));
		}
		EXPECT_FALSE(HasPage("test.settings.first"));
	}

	using FActivityToastTests = Testing::FEditorHostFixture;

	TEST_F(FActivityToastTests, CompletingProgressDuringCancelPressCannotInvokeReplacementAction)
	{
		int Calls = 0;
		auto& Manager = Host->GetNotificationManager();
		const auto Id = Manager.BeginProgress({.Message = "Building",
			.Action = FNotificationAction{"Open", {}, [&] { ++Calls; }}, .Cancel = [&] { ++Calls; }});
		Host->Tick(0.f, false);
		auto Toasts = MActivityToasts::Create(*Host);
		FMonaWidgetRoot Root;
		ASSERT_TRUE(Root.SetSurface({420, 240}, 1) && Root.SetContent(Toasts));
		Root.Update();
		ASSERT_TRUE(Root.Navigate(EMonaNavigation::Next));
		ASSERT_TRUE(Root.GetFocus());
		ASSERT_EQ(FName("ActivityAction"), Root.GetFocus()->GetName());
		const auto Bounds = Root.GetFocus()->GetArrangedGeometry().Bounds;
		const auto Point = (Bounds.Min + Bounds.Max) * .5f;
		ASSERT_TRUE(Root.Dispatch({EMonaInput::Down, Point}));
		ASSERT_TRUE(Root.GetCapture());
		Manager.CompleteProgress(Id);
		Host->Tick(0.f, false);
		Root.Update();
		Root.Dispatch({EMonaInput::Up, Point});
		EXPECT_FALSE(Root.GetCapture());
		EXPECT_EQ(0, Calls);
		EXPECT_TRUE(Manager.InvokeAction(Id));
		EXPECT_EQ(1, Calls);
	}

	TEST_F(FActivityToastTests, ProgressAndRecentMessagesTakePriority)
	{
		auto& Manager = Host->GetNotificationManager();
		const auto Progress = Manager.BeginProgress({.Message = "Working"});
		for (int I = 0; I < 6; ++I) Manager.Post({.Message = std::to_string(I)});
		const auto Hidden = Manager.Post({.Message = "Hidden", .Presentation = ENotificationPresentation::HistoryOnly});
		Host->Tick(0.f, false);
		const auto Visible = MActivityToasts::VisibleToasts(Manager);
		ASSERT_FALSE(Visible.empty());
		EXPECT_EQ(Progress, Visible.front().Id);
		EXPECT_TRUE(std::ranges::none_of(Visible, [Hidden](const auto& Item) { return Item.Id == Hidden; }));
		EXPECT_TRUE(std::ranges::any_of(Visible, [](const auto& Item) { return Item.Message == "5"; }));
	}

	using FEditorNotificationHostTests = Testing::FEditorHostFixture;

	TEST_F(FEditorNotificationHostTests, NotificationSubsystemUsesFrameDeltaWithoutMainFrame)
	{
		auto& Notifications = Host->GetNotificationManager();
		const auto Id = Notifications.Post({.Message = "Headless notification", .DurationSeconds = 1.0f});
		Host->Tick(0.0f, false);
		const auto Find = [&] {
			return std::ranges::find(Notifications.GetNotifications(), Id, &FNotification::Id);
		};
		ASSERT_NE(Notifications.GetNotifications().end(), Find());
		Host->Tick(0.25f, false);
		ASSERT_NE(Notifications.GetNotifications().end(), Find());
		Host->Tick(0.8f, false);
		EXPECT_EQ(Notifications.GetNotifications().end(), Find());
	}

	using FMainFrameToolTests = Testing::FEditorHostFixture;

	TEST_F(FMainFrameToolTests, PublishesProfilingAndReadOnlyNamePoolDiagnostics)
	{
		ASSERT_TRUE(FModuleManager::Get().LoadModule("MainFrame"));
		auto* Tools = Host->GetEditorSubsystem<DEditorToolSubsystem>();
		ASSERT_TRUE(Tools);
		EXPECT_TRUE(Tools->DescribeTool({"editor.tracy", "status"}));
		const auto Stats = Tools->DescribeTool({"core.namepool", "stats"});
		ASSERT_TRUE(Stats);
		EXPECT_EQ(Stats->Effects, EToolEffect::ReadOnly);
		EXPECT_EQ(Stats->RetryPolicy, EToolRetryPolicy::Idempotent);
		const auto Result = Tools->CallNow({{"core.namepool", "stats"}, Stats->ContractVersion});
		ASSERT_EQ(Result.Status, EToolStatus::Succeeded);
		const auto& Fields = std::get<FToolValue::FObject>(Result.Data.Data);
		const auto Used = std::get<uint64>(Fields.at("used_bytes").Data);
		EXPECT_GT(std::get<uint64>(Fields.at("name_count").Data), 0u);
		EXPECT_GT(Used, 0u);
		EXPECT_LE(Used, std::get<uint64>(Fields.at("allocated_bytes").Data));
	}
}
