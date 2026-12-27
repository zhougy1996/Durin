#include "Notifications/Notification.h"
#include "Widgets/MWidgetDrawer.h"
#include "Widgets/StatusBar.h"
#include "Misc/SlowTask.h"
#include "Widgets/MControls.h"
#include "Widgets/MonaWidgetRoot.h"

#include <gtest/gtest.h>

namespace
{
	const Durin::FNotification* FindNotification(const Durin::FNotificationManager& Manager, Durin::FNotificationId Id)
	{
		const auto& Notifications = Manager.GetNotifications();
		const auto Iterator = std::ranges::find(Notifications, Id, &Durin::FNotification::Id);
		return Iterator == Notifications.end() ? nullptr : &*Iterator;
	}
}

TEST(FNotificationManagerTests, AppliesDefaultLifetimeAndPausesWhileHovered)
{
	Durin::FNotificationManager Manager;
	const Durin::FNotificationId Id = Manager.Post({
		.Type = Durin::ENotificationType::Success,
		.Message = "Saved",
		.Details = "Package '/Game/Example'",
	});
	Manager.Tick(0.0f);
	ASSERT_NE(FindNotification(Manager, Id), nullptr);

	Manager.SetHovered(Id, true);
	Manager.Tick(10.0f);
	ASSERT_NE(FindNotification(Manager, Id), nullptr);

	Manager.Tick(5.1f);
	EXPECT_EQ(FindNotification(Manager, Id), nullptr);
	ASSERT_EQ(Manager.GetHistory().size(), 1);
	EXPECT_EQ(Manager.GetHistory().front().Message, "Saved");
	EXPECT_EQ(Manager.GetHistory().front().Details, "Package '/Game/Example'");
}

TEST(FNotificationManagerTests, UpdatesCompletesAndFailsProgressNotifications)
{
	Durin::FNotificationManager Manager;
	const Durin::FNotificationId CompletedId = Manager.BeginProgress({.Message = "Importing"});
	const Durin::FNotificationId FailedId = Manager.BeginProgress({.Message = "Cooking", .Progress = 0.25f});
	Manager.UpdateProgress(CompletedId, 1.5f, "Finalizing");
	Manager.CompleteProgress(CompletedId, "Imported");
	Manager.FailProgress(FailedId, "Cook failed");
	Manager.Tick(0.0f);

	const Durin::FNotification* Completed = FindNotification(Manager, CompletedId);
	ASSERT_NE(Completed, nullptr);
	EXPECT_EQ(Completed->Type, Durin::ENotificationType::Success);
	EXPECT_EQ(Completed->Message, "Imported");
	EXPECT_FALSE(Completed->Progress.has_value());
	EXPECT_TRUE(Completed->RemainingSeconds.has_value());

	const Durin::FNotification* Failed = FindNotification(Manager, FailedId);
	ASSERT_NE(Failed, nullptr);
	EXPECT_EQ(Failed->Type, Durin::ENotificationType::Error);
	EXPECT_EQ(Failed->Message, "Cook failed");
	EXPECT_FALSE(Failed->RemainingSeconds.has_value());
}

TEST(FNotificationManagerTests, RequestsCancellationOnlyOnce)
{
	Durin::FNotificationManager Manager;
	int CancelCount = 0;
	const Durin::FNotificationId Id = Manager.BeginProgress({
		.Message = "Loading",
		.Cancel = [&CancelCount] { ++CancelCount; },
	});
	Manager.Tick(0.0f);

	EXPECT_TRUE(Manager.RequestCancel(Id));
	EXPECT_FALSE(Manager.RequestCancel(Id));
	EXPECT_EQ(CancelCount, 1);
	const Durin::FNotification* Notification = FindNotification(Manager, Id);
	ASSERT_NE(Notification, nullptr);
	EXPECT_TRUE(Notification->bCancelRequested);
}

TEST(FNotificationManagerTests, DistinguishesCanceledProgressAndOmitsAggregateHistory)
{
	Durin::FNotificationManager Manager;
	const Durin::FNotificationId OperationId = Manager.BeginProgress({
		.Message = "Importing texture",
		.Presentation = Durin::ENotificationPresentation::HistoryOnly});
	const Durin::FNotificationId AggregateId = Manager.BeginProgress({
		.Message = "Importing texture",
		.Presentation = Durin::ENotificationPresentation::StatusBar,
		.bRecordInHistory = false});
	Manager.CancelProgress(OperationId, "Texture import canceled");
	Manager.Tick(0.0f);

	ASSERT_TRUE(Manager.GetStatusNotification());
	EXPECT_EQ(Manager.GetStatusNotification()->Id, AggregateId);
	ASSERT_EQ(Manager.GetHistory().size(), 1u);
	EXPECT_EQ(Manager.GetHistory().front().Id, OperationId);
	EXPECT_EQ(Manager.GetHistory().front().Type,
		Durin::ENotificationType::Info);
	EXPECT_EQ(Manager.GetHistory().front().Message, "Texture import canceled");
	EXPECT_FALSE(Manager.GetHistory().front().Cancel);
}

TEST(FNotificationManagerTests, AcceptsCommandsFromAnotherThread)
{
	Durin::FNotificationManager Manager;
	Durin::FNotificationId Id = 0;
	std::thread Producer([&] {
		Id = Manager.BeginProgress({.Message = "Background"});
		Manager.UpdateProgress(Id, 0.5f, "Halfway");
	});
	Producer.join();
	Manager.Tick(0.0f);

	const Durin::FNotification* Notification = FindNotification(Manager, Id);
	ASSERT_NE(Notification, nullptr);
	ASSERT_TRUE(Notification->Progress.has_value());
	EXPECT_FLOAT_EQ(*Notification->Progress, 0.5f);
	EXPECT_EQ(Notification->Message, "Halfway");
	ASSERT_EQ(Manager.GetHistory().size(), 1);
	EXPECT_EQ(Manager.GetHistory().front().Message, "Halfway");
}

TEST(FNotificationManagerTests, DismissalPreservesHistoryUntilExplicitlyCleared)
{
	Durin::FNotificationManager Manager;
	const Durin::FNotificationId Id = Manager.Post({.Message = "Moved Actor"});
	Manager.Tick(0.0f);
	Manager.Dismiss(Id);
	Manager.Tick(0.0f);

	EXPECT_EQ(FindNotification(Manager, Id), nullptr);
	ASSERT_EQ(Manager.GetHistory().size(), 1);
	EXPECT_EQ(Manager.GetHistory().front().Id, Id);

	Manager.ClearHistory();
	EXPECT_TRUE(Manager.GetHistory().empty());
}

TEST(FNotificationManagerTests, RoutesStatusAndHistoryOnlyPresentationsWithoutCreatingToasts)
{
	Durin::FNotificationManager Manager;
	const Durin::FNotificationId StatusId = Manager.Post({
		.Type = Durin::ENotificationType::Success,
		.Message = "Changed Intensity",
		.Presentation = Durin::ENotificationPresentation::StatusBar,
	});
	Manager.Post({
		.Message = "Recorded only",
		.Presentation = Durin::ENotificationPresentation::HistoryOnly,
	});
	Manager.Tick(0.0f);

	EXPECT_TRUE(Manager.GetNotifications().empty());
	ASSERT_TRUE(Manager.GetStatusNotification());
	EXPECT_EQ(Manager.GetStatusNotification()->Id, StatusId);
	EXPECT_EQ(Manager.GetStatusNotification()->Message, "Changed Intensity");
	ASSERT_EQ(Manager.GetHistory().size(), 2);
	EXPECT_EQ(Manager.GetHistory().back().Message, "Recorded only");

	Manager.Tick(5.1f);
	EXPECT_FALSE(Manager.GetStatusNotification());
	EXPECT_EQ(Manager.GetHistory().size(), 2);
}

TEST(FNotificationManagerTests, ReplacesStatusFeedbackAndRetainsEachHistoryEntry)
{
	Durin::FNotificationManager Manager;
	Manager.Post({.Message = "Moved Actor", .Presentation = Durin::ENotificationPresentation::StatusBar});
	const Durin::FNotificationId LatestId = Manager.Post({
		.Message = "Changed Rotation",
		.Presentation = Durin::ENotificationPresentation::StatusBar,
	});
	Manager.Tick(0.0f);

	ASSERT_TRUE(Manager.GetStatusNotification());
	EXPECT_EQ(Manager.GetStatusNotification()->Id, LatestId);
	EXPECT_EQ(Manager.GetStatusNotification()->Message, "Changed Rotation");
	EXPECT_EQ(Manager.GetHistory().size(), 2);
}

TEST(FNotificationManagerTests, InvokesStatusActionAndDismissesStatusFeedback)
{
	Durin::FNotificationManager Manager;
	int InvokeCount = 0;
	const Durin::FNotificationId Id = Manager.Post({
		.Message = "Changed Material",
		.Action = Durin::FNotificationAction{
			.Label = "Undo",
			.Invoke = [&InvokeCount] { ++InvokeCount; },
		},
		.Presentation = Durin::ENotificationPresentation::StatusBar,
	});
	Manager.Tick(0.0f);

	EXPECT_TRUE(Manager.InvokeAction(Id));
	EXPECT_EQ(InvokeCount, 1);
	Manager.Dismiss(Id);
	Manager.Tick(0.0f);
	EXPECT_FALSE(Manager.GetStatusNotification());
	ASSERT_EQ(Manager.GetHistory().size(), 1);
	EXPECT_EQ(Manager.GetHistory().front().Id, Id);
}

TEST(FNotificationManagerTests, RetirementDiscardsPendingWorkAndInvalidatesRetainedCallbacks)
{
	using namespace Durin;
	FNotificationManager Manager;
	int Actions = 0;
	const auto Id = Manager.BeginProgress({.Message = "Import", .Action = FNotificationAction{
		.Label = "Open", .Invoke = [&] { ++Actions; }}, .Cancel = [&] { ++Actions; }});
	Manager.Tick(0.0f);
	ASSERT_EQ(Manager.GetNotifications().size(), 1u);
	auto Action = Manager.GetNotifications().front().Action;
	auto Cancel = Manager.GetNotifications().front().Cancel;
	Manager.Post({.Message = "Queued"});
	Manager.Retire(); Manager.Retire();
	Action->Invoke(); Cancel();
	EXPECT_FALSE(Action->IsEnabled());
	EXPECT_EQ(Actions, 0);
	EXPECT_FALSE(Manager.InvokeAction(Id));
	EXPECT_FALSE(Manager.RequestCancel(Id));
	EXPECT_EQ(Manager.Post({.Message = "Too late"}), 0u);
	Manager.Tick(0.0f);
	EXPECT_TRUE(Manager.GetNotifications().empty());
	EXPECT_TRUE(Manager.GetHistory().empty());
}

TEST(FNotificationManagerTests, EnablementMayRetireEntriesWithoutInvokingTheirAction)
{
	using namespace Durin;
	FNotificationManager Manager;
	int Invocations = 0;
	const auto Id = Manager.Post({.Message = "Retire", .Action = FNotificationAction{
		.Label = "Retire", .IsEnabled = [&] { Manager.Retire(); return true; },
		.Invoke = [&] { ++Invocations; }}});
	Manager.Tick(0.0f);
	EXPECT_FALSE(Manager.InvokeAction(Id));
	EXPECT_EQ(Invocations, 0);
	EXPECT_TRUE(Manager.GetNotifications().empty());
}

TEST(FNotificationManagerTests, TerminalProgressUpdatesSharePolicyAcrossPresentations)
{
	using namespace Durin;
	for (const auto Presentation : {ENotificationPresentation::Toast, ENotificationPresentation::StatusBar, ENotificationPresentation::HistoryOnly})
		for (const auto Outcome : {ENotificationType::Success, ENotificationType::Error, ENotificationType::Info})
			for (const bool bEmptyMessage : {false, true})
			{
				SCOPED_TRACE(std::format("presentation={} outcome={} empty={}", static_cast<int>(Presentation), static_cast<int>(Outcome), bEmptyMessage));
				FNotificationManager Manager;
				const auto Id = Manager.BeginProgress({.Message = "Working", .Progress = 0.5f, .Cancel = [] {}, .Presentation = Presentation});
				Manager.Tick(0);
				ASSERT_TRUE(Manager.RequestCancel(Id));
				const std::string Message = bEmptyMessage ? "" : "Finished";
				if (Outcome == ENotificationType::Success) Manager.CompleteProgress(Id, Message);
				else if (Outcome == ENotificationType::Error) Manager.FailProgress(Id, Message);
				else Manager.CancelProgress(Id, Message);
				Manager.UpdateProgress(Id, 0.75f, "Late update");
				Manager.CompleteProgress(Id, "Late completion");
				Manager.Tick(0);
				const auto Check = [&](const FNotification& Item) {
					EXPECT_EQ(Item.Type, Outcome);
					EXPECT_EQ(Item.Message, bEmptyMessage && Outcome != ENotificationType::Error ? "Working" : Message);
					EXPECT_FALSE(Item.Progress);
					EXPECT_FALSE(Item.Cancel);
					EXPECT_TRUE(Item.bCancelRequested);
					EXPECT_EQ(Item.RemainingSeconds.has_value(), Outcome != ENotificationType::Error);
				};
				ASSERT_EQ(Manager.GetHistory().size(), 1u);
				Check(Manager.GetHistory().front());
				if (Presentation == ENotificationPresentation::Toast)
				{
					ASSERT_NE(FindNotification(Manager, Id), nullptr);
					Check(*FindNotification(Manager, Id));
				}
				else if (Presentation == ENotificationPresentation::StatusBar)
				{
					ASSERT_TRUE(Manager.GetStatusNotification());
					Check(*Manager.GetStatusNotification());
				}
			}
}

TEST(FNotificationManagerTests, NonFiniteProgressUsesTheUnknownRepresentation)
{
	using namespace Durin;
	for (const auto Invalid : {std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity(), -std::numeric_limits<float>::infinity()})
	{
		FNotificationManager Manager;
		const auto Id = Manager.BeginProgress({.Message = "Loading", .Progress = Invalid});
		Manager.Tick(0);
		ASSERT_NE(FindNotification(Manager, Id), nullptr);
		EXPECT_FALSE(FindNotification(Manager, Id)->Progress);
		EXPECT_FALSE(Manager.GetHistory().front().Progress);
		Manager.UpdateProgress(Id, 2);
		Manager.Tick(0);
		EXPECT_FLOAT_EQ(*FindNotification(Manager, Id)->Progress, 1);
		Manager.UpdateProgress(Id, Invalid);
		Manager.Tick(0);
		EXPECT_FALSE(FindNotification(Manager, Id)->Progress);
		EXPECT_FALSE(Manager.GetHistory().front().Progress);
	}
}

TEST(FNotificationManagerTests, StatusTasksSurviveFeedbackAndResumeByIdentityWithoutHistory)
{
	using namespace Durin;
	FNotificationManager Manager;
	int Cancels = 0;
	const auto First = Manager.BeginProgress({.Message = "Import", .Cancel = [&] { ++Cancels; },
		.Presentation = ENotificationPresentation::StatusBar, .bRecordInHistory = false});
	const auto Second = Manager.BeginProgress({.Message = "Build",
		.Presentation = ENotificationPresentation::StatusBar, .bRecordInHistory = false});
	Manager.Post({.Message = "Changed selection", .Presentation = ENotificationPresentation::StatusBar});
	Manager.UpdateProgress(First, 0.75f);
	Manager.Tick(0);
	ASSERT_TRUE(Manager.GetStatusNotification());
	EXPECT_EQ(Manager.GetStatusNotification()->Id, Second);
	Manager.CompleteProgress(Second);
	Manager.Tick(0);
	ASSERT_TRUE(Manager.GetStatusNotification());
	EXPECT_EQ(Manager.GetStatusNotification()->Id, First);
	EXPECT_EQ(Manager.GetStatusNotification()->Progress, 0.75f);
	EXPECT_TRUE(Manager.RequestCancel(First));
	EXPECT_FALSE(Manager.RequestCancel(First));
	EXPECT_EQ(Cancels, 1);
	Manager.CancelProgress(First);
	Manager.Tick(0);
	ASSERT_TRUE(Manager.GetStatusNotification());
	EXPECT_EQ(Manager.GetStatusNotification()->Type, ENotificationType::Info);
	EXPECT_TRUE(Manager.GetNotifications().empty());
	EXPECT_EQ(Manager.GetHistory().size(), 1u);
}

TEST(FEditorStatusBarTests, RoutesCommandsOnlyWhileBoundAndKeepsTheBottomRowStable)
{
	using namespace Durin;
	FMonaInputBindingManager Bindings;
	Bindings.RegisterContext({"Host"});
	auto State = std::make_shared<FStatusBarState>();
	auto Commands = std::make_shared<FMonaUICommandList>();
	int Opens = 0, Consoles = 0, History = 0;
	auto Bind = [&](const char* Name, int& Count) {
		auto Command = Bindings.RegisterCommand("Host", Name, {}, Name);
		Commands->MapAction(Command, {[&Count] { ++Count; }});
		return Command;
	};
	State->ContentDrawer = Bind("Content", Opens);
	State->Console = Bind("Console", Consoles);
	State->Activity = Bind("Activity", History);
	FNotificationManager Notifications;
	const auto Id = Notifications.BeginProgress({.Message = "Import", .Progress = 0.5f, .Cancel = [] {},
		.Presentation = ENotificationPresentation::StatusBar});
	Notifications.Tick(0);
	FFeedbackContext Feedback;
	State->Update(Notifications, Feedback, 3);
	EXPECT_EQ(State->Unread, 3u);
	EXPECT_EQ(State->ActiveTasks, 1u);
	EXPECT_EQ(State->Message, "50%   Import");
	EXPECT_EQ(State->Action, "Cancel");
	State->Invoke = [&](FStatusBarAction Target) {
		EXPECT_EQ(Target.Id, Id);
		EXPECT_TRUE(Target.Execute(Notifications, Feedback));
	};
	auto Bar = FStatusBar::Create(State, Commands);
	auto Frame = std::make_shared<MVerticalBox>();
	auto Body = std::make_shared<MSizeBox>();
	Frame->AddChild(Body, FMonaBoxSize::Fill());
	Frame->AddChild(Bar->AsWidget());
	FMonaWidgetRoot Root;
	ASSERT_TRUE(Root.SetSurface({800, 360}, 1));
	ASSERT_TRUE(Root.SetContent(Frame));
	Bar->Refresh(800);
	auto Snapshot = Root.Update();
	Bar->Refresh(800);
	EXPECT_EQ(Snapshot, Root.Update());
	const auto Bounds = Bar->AsWidget()->GetArrangedGeometry().Bounds;
	EXPECT_EQ(Bounds.Max.y, 360);
	EXPECT_EQ(Bounds.Min.y, Body->GetArrangedGeometry().Bounds.Max.y);
	const auto Point = Bounds.Min + FVector2f(10, (Bounds.Max.y - Bounds.Min.y) / 2);
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Down, Point}));
	EXPECT_TRUE(Bar->IsChoosingDrawer());
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Up, Point}));
	EXPECT_FALSE(Bar->IsChoosingDrawer());
	EXPECT_EQ(Opens, 1);
	auto Next = [&] {
		EXPECT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Tab}));
		EXPECT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Enter}));
		Root.Dispatch({EMonaInput::KeyUp, {}, EKey::Enter});
	};
	Next();
	EXPECT_EQ(Consoles, 1);
	Next();
	ASSERT_TRUE(Notifications.GetStatusNotification());
	EXPECT_TRUE(Notifications.GetStatusNotification()->bCancelRequested);
	Next();
	EXPECT_EQ(History, 1);
	State->Update(Notifications, Feedback, 0);
	EXPECT_FALSE(State->bEnabled);
	ASSERT_TRUE(Root.SetSurface({320, 240}, 1));
	Bar->Refresh(320);
	Root.Update();
	EXPECT_EQ(Bar->AsWidget()->GetArrangedGeometry().Bounds.Max.y, 240);
	const auto CompactBounds = Bar->AsWidget()->GetArrangedGeometry().Bounds;
	const auto More = CompactBounds.Max - FVector2f(12, (CompactBounds.Max.y - CompactBounds.Min.y) / 2);
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Down, More}));
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Up, More}));
	EXPECT_TRUE(Bar->IsChoosingDrawer());
	Root.Update();
	ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Enter}));
	EXPECT_EQ(Consoles, 2);
	EXPECT_FALSE(Bar->IsChoosingDrawer());
	State.reset();
	Bar->Refresh(320);
	Root.Update();
	EXPECT_EQ(Opens, 1);
	EXPECT_EQ(History, 1);
}

TEST(FEditorStatusBarTests, VisibleSlowTaskTemporarilyOwnsCancellation)
{
	using namespace Durin;
	FNotificationManager Notifications;
	FFeedbackContext Feedback;
	FStatusBarState State;
	int Cancelled = 0;
	Notifications.BeginProgress({.Message = "Import", .Cancel = [&] { ++Cancelled; },
		.Presentation = ENotificationPresentation::StatusBar});
	Notifications.Tick(0);
	State.Update(Notifications, Feedback, 0);
	const auto Original = State.Target;
	{
		FSlowTask Task(1, "Loading", Feedback);
		Task.MakeDialog(true);
		Task.SetProgress(0.25);
		State.Update(Notifications, Feedback, 0);
		EXPECT_TRUE(State.Message.starts_with("25%"));
		EXPECT_EQ(State.ActiveTasks, 2u);
		EXPECT_FALSE(Original.Execute(Notifications, Feedback));
		EXPECT_TRUE(State.Target.Execute(Notifications, Feedback));
		EXPECT_EQ(Cancelled, 0);
	}
	EXPECT_FALSE(State.Target.Execute(Notifications, Feedback));
	State.Update(Notifications, Feedback, 0);
	EXPECT_EQ(State.Target, Original);
	EXPECT_EQ(State.ActiveTasks, 1u);
	EXPECT_TRUE(State.Target.Execute(Notifications, Feedback));
	EXPECT_EQ(Cancelled, 1);
}

TEST(FEditorStatusBarTests, DrawerLetsSearchAndPopupHandleEscapeBeforeRestoringLiveFocus)
{
	using namespace Durin;
	FMonaWidgetRoot Root;
	auto Frame = std::make_shared<MVerticalBox>();
	auto Host = std::make_shared<MSizeBox>();
	auto Previous = MButton::Create("Viewport", [] {});
	Host->SetContent(Previous);
	Frame->AddChild(Host);
	int Closes = 0;
	auto Drawer = std::make_shared<MWidgetDrawer>([&] { ++Closes; return true; });
	auto Search = std::make_shared<MEditableText>("", MEditableText::FCommit{});
	Search->SetBubbleUnchangedEscape(true);
	auto Popup = MMenuAnchor::CreateMenu("Options", 1, [](size_t) { return FMonaMenuEntry{"Option"}; }, [](size_t) {});
	Drawer->AddChild(Search);
	Drawer->AddChild(Popup);
	Frame->AddChild(Drawer);
	ASSERT_TRUE(Root.SetSurface({480, 240}, 1));
	ASSERT_TRUE(Root.SetContent(Frame));
	Root.Update();
	ASSERT_TRUE(Root.SetFocus(Previous));
	Drawer->RememberFocus(*Host);
	ASSERT_TRUE(Root.SetFocus(Popup));
	ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Enter}));
	Root.Update();
	ASSERT_TRUE(Popup->IsOpen());
	auto Escape = [&] { return Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Escape}); };
	EXPECT_TRUE(Escape());
	EXPECT_FALSE(Popup->IsOpen());
	ASSERT_TRUE(Root.SetFocus(Search));
	ASSERT_TRUE(Root.Dispatch({.Type = EMonaInput::Character, .Codepoint = 'a'}));
	ASSERT_EQ(Search->GetDraft(), "a");
	EXPECT_TRUE(Escape());
	EXPECT_EQ(Closes, 0);
	EXPECT_TRUE(Escape());
	EXPECT_EQ(Closes, 1);
	EXPECT_TRUE(Drawer->RestoreFocus(*Host));
	EXPECT_EQ(Root.GetFocus(), Previous);
	Drawer->RememberFocus(*Host);
	ASSERT_TRUE(Root.SetFocus(Search));
	ASSERT_TRUE(Escape());
	EXPECT_EQ(Closes, 2);
	ASSERT_TRUE(Host->SetContent(nullptr));
	EXPECT_FALSE(Drawer->RestoreFocus(*Host));
}
