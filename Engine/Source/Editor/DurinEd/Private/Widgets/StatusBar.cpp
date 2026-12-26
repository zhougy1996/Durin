#include "Widgets/StatusBar.h"
#include "EditorToolbar.h"
#include "Misc/FeedbackContext.h"

namespace Durin
{
	auto FStatusBarAction::Execute(FNotificationManager& Notifications, FFeedbackContext& Feedback) const -> bool
	{
		const auto Task = Feedback.GetVisibleTask();
		if (Task) return Kind == EKind::CancelSlowTask && Task->Id == Id && Task->bCanCancel
			&& !Task->bCancelRequested && Feedback.RequestCancel(Id);
		const auto* Status = Notifications.GetStatusNotification();
		if (!Status || Status->Id != Id) return false;
		if (Kind == EKind::CancelProgress) return Notifications.RequestCancel(Id);
		return Kind == EKind::Invoke && !Status->CanCancel() && Notifications.InvokeAction(Id);
	}

	auto FStatusBarState::Update(const FNotificationManager& Notifications, const FFeedbackContext& Feedback, uint32 UnreadCount) -> void
	{
		using EKind = FStatusBarAction::EKind;
		Unread = UnreadCount;
		Target = {};
		Action.clear();
		bEnabled = false;
		auto Progress = [&](std::optional<double> Fraction, const std::string& Text) {
			Message = (Fraction ? std::format("{:.0f}%", *Fraction * 100.) : "Working") + "   " + Text;
		};
		if (const auto Task = Feedback.GetVisibleTask())
		{
			Progress(Task->Fraction, Task->Message.empty() ? Task->Title : Task->Message);
			if (Task->bCanCancel)
			{
				Target = {EKind::CancelSlowTask, Task->Id};
				Action = Task->bCancelRequested ? "Canceling..." : "Cancel";
				bEnabled = !Task->bCancelRequested;
			}
			return;
		}
		const auto* Status = Notifications.GetStatusNotification();
		if (!Status)
		{
			Message = "Ready";
			return;
		}
		if (Status->Type == ENotificationType::Progress) Progress(Status->Progress, Status->Message);
		else Message = Status->Message;
		if (const auto* Label = Status->ActionLabel()) Action = Label;
		else return;
		if (Status->CanCancel())
		{
			Target = {EKind::CancelProgress, Status->Id};
			bEnabled = !Status->bCancelRequested;
		}
		else
		{
			Target = {EKind::Invoke, Status->Id};
			// An extension query can retire its own notification.
			const auto Enabled = Status->Action->IsEnabled;
			bEnabled = !Enabled || Enabled();
		}
	}

	auto FStatusBar::Create(std::weak_ptr<const FStatusBarState> Source, std::weak_ptr<FMonaUICommandList> Actions,
		std::shared_ptr<MWidget> Document) -> std::shared_ptr<FStatusBar>
	{
		auto Bar = std::make_shared<FStatusBar>();
		Bar->Source = std::move(Source);
		Bar->Actions = std::move(Actions);
		Bar->Initialize(std::move(Document));
		return Bar;
	}

	auto FStatusBar::Execute(FMonaUICommand Command) const -> void
	{
		if (auto List = Actions.lock(); List && !Source.expired() && Strip->IsMounted())
			List->TryExecuteAction(Command);
	}

	auto FStatusBar::Initialize(std::shared_ptr<MWidget> Document) -> void
	{
		auto Row = std::make_shared<MEditorStrip>(&FMonaStyles::MenuBar);
		Strip = Row;
		Row->SetName("StatusBar");
		const auto Weak = weak_from_this();
		const auto Add = [&](const char* Name, auto Callback) {
			auto Button = MButton::Create(Name, std::move(Callback));
			Button->SetName(FName(Name));
			Button->SetStyleRole(&FMonaStyles::Tool);
			Row->AddChild(Button, {}, {.Padding = {3, 3, 3, 3}, .Vertical = EMonaAlign::Center});
			return Button;
		};
		auto Run = [Weak](auto Member) {
			if (auto Self = Weak.lock())
				if (auto State = Self->Source.lock()) Self->Execute((*State).*Member);
		};
		Content = Add("Content Drawer", [Run] { Run(&FStatusBarState::ContentDrawer); });
		Console = Add("Console", [Run] { Run(&FStatusBarState::Console); });
		if (!Document) Document = Message = std::make_shared<MEllipsisLabel>("Ready", &FMonaStyles::Status);
		Row->AddChild(Document, FMonaBoxSize::Fill(), {.Padding = {8, 3, 8, 3}, .Vertical = EMonaAlign::Center});
		if (Message)
			Task = Add("StatusAction", [Weak] {
				auto Self = Weak.lock();
				if (!Self || !Self->Strip->IsMounted()) return;
				auto State = Self->Source.lock();
				auto List = Self->Actions.lock();
				if (!State || !List || !State->Invoke || Self->Displayed != State->Target || !State->bEnabled) return;
				const auto Current = List->CaptureTarget();
				if (!Current || Current()) State->Invoke(Self->Displayed);
			});
		Activity = Add("Activity", [Run] { Run(&FStatusBarState::Activity); });
		Badge = std::make_shared<MLabel>("", &FMonaStyles::Status);
		Row->AddChild(Badge, {}, {.Vertical = EMonaAlign::Center});
		Overflow = MMenuAnchor::CreateMenu("More", 2, [Weak](size_t Index) {
			auto Self = Weak.lock();
			if (!Self) return FMonaMenuEntry{"Unavailable", {}, false};
			auto State = Self->Source.lock();
			auto List = Self->Actions.lock();
			if (!State || !List) return FMonaMenuEntry{"Unavailable", {}, false};
			auto Command = Index ? State->Activity : State->Console;
			return FMonaMenuEntry{!Index && State->Unread ? std::format("Console ({})", State->Unread) :
				Index ? "Activity History" : "Console", {}, List->CanExecuteAction(Command), List->IsActionChecked(Command)};
		}, [Run](size_t Index) { Run(Index ? &FStatusBarState::Activity : &FStatusBarState::Console); },
		[Commands = Actions] {
			auto List = Commands.lock();
			return List ? List->CaptureTarget() : FMonaUICommandList::FGuard{};
		});
		Row->AddChild(Overflow, {}, {.Padding = {3, 3, 3, 3}, .Vertical = EMonaAlign::Center});
		Refresh(0);
	}

	auto FStatusBar::IsChoosingDrawer() const -> bool
	{
		return Content->HasCapture() || Console->HasCapture() || Overflow->HasCapture() || Overflow->IsOpen();
	}

	auto FStatusBar::Refresh(float Width) -> void
	{
		const auto State = Source.lock();
		const auto List = Actions.lock();
		const bool Bound = State && List;
		const bool Compact = Width < 500;
		Content->SetCollapsed(!Bound);
		Console->SetCollapsed(!Bound || Compact);
		Activity->SetCollapsed(!Bound || Compact);
		Badge->SetCollapsed(!Bound || !Compact || !State->Unread);
		Overflow->SetCollapsed(!Bound || !Compact);
		if (Task) Task->SetCollapsed(!Bound || State->Action.empty());
		if (!Bound)
		{
			if (Message) Message->SetText("");
			return;
		}
		auto Update = [&](const auto& Button, const auto& Command) {
			Button->SetEnabled(List->CanExecuteAction(Command));
			Button->SetStyleRole(List->IsActionChecked(Command) ? &FMonaStyles::CheckedTool : &FMonaStyles::Tool);
		};
		Update(Content, State->ContentDrawer);
		Update(Console, State->Console);
		Update(Activity, State->Activity);
		Content->SetText(Width < 390 ? "Content" : "Content Drawer");
		Console->SetText(State->Unread ? std::format("Console ({})", State->Unread) : "Console");
		if (Compact && State->Unread) Badge->SetText(std::format("({})", State->Unread));
		Overflow->RefreshMenu();
		if (!Message) return;
		Message->SetText(State->Message);
		// A press must never transfer to a replacement task before release.
		if (Task->HasCapture() && Displayed != State->Target) return;
		Displayed = State->Target;
		Task->SetText(State->Action);
		Task->SetEnabled(State->bEnabled);
	}
}
