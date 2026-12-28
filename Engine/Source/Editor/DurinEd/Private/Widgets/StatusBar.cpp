#include "Widgets/StatusBar.h"
#include "EditorToolbar.h"
#include "Misc/FeedbackContext.h"
#include "Styling/MonaBrush.h"
#include "Styling/MonaStyle.h"

namespace Durin
{
	class MStatusIndicator final : public TMonaStyled<MImage, &FMonaStyles::SuccessMark>
	{
	public:
		MStatusIndicator() { InitializeStyle({}); }

	private:
		auto ApplyStyle(const FMonaBrush& Style) -> void override
		{
			auto Dot = FMonaBrush::Rounded(Style.Tint, 3);
			Dot.Size = {6, 6};
			SetBrush(Dot);
		}
	};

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
		ActiveTasks = Notifications.GetActiveProgressCount();
		StatusType.reset();
		Target = {};
		Action.clear();
		bEnabled = false;
		auto Progress = [&](std::optional<double> Fraction, const std::string& Text) {
			Message = (Fraction ? std::format("{:.0f}%", *Fraction * 100.) : "Working") + "   " + Text;
		};
		if (const auto Task = Feedback.GetVisibleTask())
		{
			++ActiveTasks;
			StatusType = ENotificationType::Progress;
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
			if (ActiveTasks) StatusType = ENotificationType::Progress;
			Message = ActiveTasks ? "Working" : "Ready";
			return;
		}
		StatusType = Status->Type;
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
		auto Stack = std::make_shared<MVerticalBox>();
		Strip = Stack;
		Stack->SetName("StatusBar");
		Stack->AddChild(std::make_shared<MSeparator>(), {.Limits = {1.f, 1.f}});
		Stack->AddChild(Row);
		const auto Weak = weak_from_this();
		auto Query = [Weak](auto Member) -> FMonaMenuEntry {
			auto Self = Weak.lock();
			auto State = Self ? Self->Source.lock() : nullptr;
			auto List = Self ? Self->Actions.lock() : nullptr;
			if (!State || !List || !((*State).*Member)) return {"Unavailable", {}, false};
			const auto& Command = (*State).*Member;
			std::string Label = "Browser";
			if (Member == &FStatusBarState::Console)
				Label = State->Unread ? std::format("Console ({})", State->Unread) : "Console";
			else if (Member == &FStatusBarState::Activity)
				Label = State->ActiveTasks ? std::format("Activity ({})", State->ActiveTasks) : "Activity";
			return {std::move(Label), Command->ActiveChord.ToString(), List->CanExecuteAction(Command), List->IsActionChecked(Command)};
		};
		auto Run = [Weak](auto Member) {
			if (auto Self = Weak.lock())
				if (auto State = Self->Source.lock()) Self->Execute((*State).*Member);
		};
		auto Add = [&](auto Member, EEditorIcon Icon) {
			auto Button = std::make_shared<MEditorTool>(FEditorToolAction{
				[Query, Member] { return Query(Member); }, [Run, Member] { Run(Member); }}, Icon, Icon);
			Button->Initialize(&FMonaStyles::Status, 5);
			Row->AddChild(Button, {}, {.Padding = {4, 2, 4, 1}, .Vertical = EMonaAlign::Center});
			return Button;
		};
		Content = Add(&FStatusBarState::ContentDrawer, EEditorIcon::Folder);
		Console = Add(&FStatusBarState::Console, EEditorIcon::Terminal);
		Row->AddChild(std::make_shared<MSeparator>(), {}, {.Padding = {4, 0, 8, 0}, .Vertical = EMonaAlign::Center});
		if (!Document)
		{
			Indicator = std::make_shared<MStatusIndicator>();
			Row->AddChild(Indicator, {}, {.Padding = {3, 0, 0, 0}, .Vertical = EMonaAlign::Center});
			Document = Message = std::make_shared<MEllipsisLabel>("Ready", &FMonaStyles::Caption);
		}
		Row->AddChild(Document, FMonaBoxSize::Fill(), {.Padding = {4, 1, 8, 1}, .Vertical = EMonaAlign::Center});
		if (Message)
		{
			Task = MButton::Create("", [Weak] {
				auto Self = Weak.lock();
				if (!Self || !Self->Strip->IsMounted()) return;
				auto State = Self->Source.lock();
				auto List = Self->Actions.lock();
				if (!State || !List || !State->Invoke || Self->Displayed != State->Target || !State->bEnabled) return;
				const auto Current = List->CaptureTarget();
				if (!Current || Current()) State->Invoke(Self->Displayed);
			});
			Task->SetName("StatusAction");
			Task->SetStyleRole(&FMonaStyles::Tool);
			Row->AddChild(Task, {}, {.Vertical = EMonaAlign::Center});
		}
		Activity = Add(&FStatusBarState::Activity, EEditorIcon::Activity);
		Badge = std::make_shared<MLabel>("", &FMonaStyles::Status);
		Row->AddChild(Badge, {}, {.Vertical = EMonaAlign::Center});
		Overflow = MMenuAnchor::CreateMenu("More", 2, [Query](size_t Index) {
			return Query(Index ? &FStatusBarState::Activity : &FStatusBarState::Console);
		}, [Run](size_t Index) { Run(Index ? &FStatusBarState::Activity : &FStatusBarState::Console); },
		[Commands = Actions] {
			auto List = Commands.lock();
			return List ? List->CaptureTarget() : FMonaUICommandList::FGuard{};
		});
		Row->AddChild(Overflow, {}, {.Padding = {3, 1, 3, 0}, .Vertical = EMonaAlign::Center});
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
		if (Indicator) Indicator->SetCollapsed(!Bound);
		if (Task) Task->SetCollapsed(!Bound || State->Action.empty());
		if (!Bound)
		{
			if (Message) Message->SetText("");
			return;
		}
		Content->Refresh(Width < 300, true, "Open Content Browser");
		Console->Refresh(false);
		Activity->Refresh(false, true, "Activity History");
		if (Compact && State->Unread) Badge->SetText(std::format("({})", State->Unread));
		Overflow->RefreshMenu();
		if (!Message) return;
		Message->SetText(State->Message);
		Message->SetStyleRole(State->StatusType ? &FMonaStyles::Status : &FMonaStyles::Caption);
		auto Role = &FMonaStyles::SuccessMark;
		if (State->StatusType == ENotificationType::Error) Role = &FMonaStyles::ErrorMark;
		else if (State->StatusType == ENotificationType::Warning) Role = &FMonaStyles::WarningMark;
		else if (State->StatusType == ENotificationType::Progress || State->StatusType == ENotificationType::Info)
			Role = &FMonaStyles::InfoMark;
		Indicator->SetStyleRole(Role);
		// A press must never transfer to a replacement task before release.
		if (Task->HasCapture() && Displayed != State->Target) return;
		Displayed = State->Target;
		Task->SetText(State->Action);
		Task->SetEnabled(State->bEnabled);
	}
}
