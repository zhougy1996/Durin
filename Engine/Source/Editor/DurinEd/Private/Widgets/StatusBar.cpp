#include "Widgets/StatusBar.h"
#include "Styling/MonaCoreStyle.h"
#include "EditorToolbar.h"
#include "Misc/FeedbackContext.h"
#include "Notifications/Notification.h"
#include "Styling/MonaBrush.h"
#include "Widgets/MButton.h"
#include "Widgets/MLabel.h"
#include "Widgets/SMenuAnchor.h"

namespace Durin
{
	class MStatusIndicator final : public MImage
	{
	public:
		MStatusIndicator() { OnStyleChanged(); }

	private:
		auto ApplyStyle(const FMonaBrush& Style) -> void
		{
			auto Dot = FMonaBrush::Rounded(Style.Tint, 3);
			Dot.Size = {6, 6};
			SetBrush(Dot);
		}

	public:
		auto SetStyleName(FName Value) -> void
		{
			if (!CanChange() || Value.IsNone() || StyleName == Value) return;
			StyleName = Value;
			OnStyleChanged();
		}

	protected:
		auto OnStyleChanged() -> void override
		{
			ApplyStyle(MonaCoreStyle::Resolve(GetStyleSet()).GetWidgetStyle<FMonaBrush>(StyleName));
		}

	private:
		FName StyleName = "SuccessMark";
	};

	struct FStatusBarAction
	{
		enum class EKind { None, Invoke, CancelProgress, CancelSlowTask };
		EKind Kind = EKind::None;
		uint64 Id = 0;
		auto operator==(const FStatusBarAction&) const -> bool = default;
		auto Execute(FNotificationManager& Notifications, FFeedbackContext& Feedback) const -> bool;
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

	// Only the primary bar has a notification area. A document supplies its own center widget.
	class MStatusMessage final : public MHorizontalBox
	{
		struct FMessage
		{
			std::optional<ENotificationType> Type;
			std::optional<double> Progress;
			std::string SlowText;
			FNotificationId Notification = 0;
			uint64 Revision = 0;
			FStatusBarAction Target;
			bool CancelRequested = false;
			auto operator==(const FMessage&) const -> bool = default;
		};

		std::weak_ptr<const FStatusBarSource> Source;
		std::weak_ptr<FUICommandList> Actions;
		TMonaAttribute<FMessage, EMonaInvalidateWidgetReason::None> Message;
		std::shared_ptr<MButton> Task;

		auto Read() const -> FMessage
		{
			using EKind = FStatusBarAction::EKind;
			auto Host = Source.lock();
			auto* Manager = Host ? Host->Notifications.Get() : nullptr;
			if (!Manager || Actions.expired()) return {};
			if (const auto& Slow = Host->SlowTask)
			{
				FMessage Value{ENotificationType::Progress, Slow->Fraction, Slow->Message.empty() ? Slow->Title : Slow->Message};
				if (Slow->bCanCancel)
				{
					Value.Target = {EKind::CancelSlowTask, Slow->Id};
					Value.CancelRequested = Slow->bCancelRequested;
				}
				return Value;
			}
			const auto* Status = Manager->GetStatusNotification();
			if (!Status)
			{
				if (Manager->GetActiveProgressCount()) return {ENotificationType::Progress};
				return {.Type = ENotificationType::Success};
			}
			FMessage Value{.Type = Status->Type, .Progress = Status->Progress,
				.Notification = Status->Id, .Revision = Status->Revision};
			if (Status->ActionLabel())
			{
				Value.Target = {Status->CanCancel() ? EKind::CancelProgress : EKind::Invoke, Status->Id};
				Value.CancelRequested = Status->bCancelRequested;
			}
			return Value;
		}

		auto CanExecute() const -> bool
		{
			const auto& Value = Message.Get();
			if (Value.CancelRequested || Actions.expired()) return false;
			auto Host = Source.lock();
			if (!Host) return false;
			if (Value.Target.Kind != FStatusBarAction::EKind::Invoke) return Value.Target.Kind != FStatusBarAction::EKind::None;
			auto* Manager = Host->Notifications.Get();
			const auto* Status = Manager ? Manager->GetStatusNotification() : nullptr;
			if (!Status || Status->Id != Value.Target.Id || !Status->Action) return false;
			// Extension code can retire the notification while evaluating its predicate.
			const auto Enabled = Status->Action->IsEnabled;
			return !Enabled || Enabled();
		}

		auto Execute() -> void
		{
			auto Host = Source.lock();
			auto List = Actions.lock();
			if (!Host || !List || !IsMounted()) return;
			const auto Current = List->CaptureTarget();
			if (Current && !Current()) return;
			if (auto* Manager = Host->Notifications.Get()) Message.Get().Target.Execute(*Manager, FFeedbackContext::Get());
		}

	public:
		struct FArguments
		{
			std::weak_ptr<const FStatusBarSource> Source;
			std::weak_ptr<FUICommandList> Actions;
		};
		auto Construct(FArguments Args) -> void
		{
			Source = std::move(Args.Source);
			Actions = std::move(Args.Actions);
			const auto Weak = std::weak_ptr(std::static_pointer_cast<MStatusMessage>(shared_from_this()));
			auto Indicator = std::make_shared<MStatusIndicator>();
			auto Label = MNew<MEllipsisLabel>({.Text = "", .Role = "Caption"});
			Task = MNew<MButton>({.Caption = "", .OnClick = [Weak] { if (auto Self = Weak.lock()) Self->Execute(); }});
			Task->SetName("StatusAction");
			Task->SetStyleName("Tool");
			Task->SetCollapsed(true);
			Indicator->SetCollapsed(true);
			AddSlot({.Content = Indicator, .Layout = {.Padding = {3, 0, 0, 0}, .Vertical = EMonaAlign::Center}});
			AddSlot({.Content = Label, .Placement = FMonaBoxSize::Fill(), .Layout = {.Padding = {4, 1, 8, 1}, .Vertical = EMonaAlign::Center}});
			AddSlot({.Content = Task, .Layout = {.Vertical = EMonaAlign::Center}});
			Message.Assign(*this, TAttribute<FMessage>::CreateLambda([Self = this] {
				auto Next = Self->Read();
				// A held press belongs to its original target until release.
				if (Self->Task->HasCapture() && Next.Target != Self->Message.Get().Target) return Self->Message.Get();
				return Next;
			}), [Source = Source, Indicator, Label, Task = Task](const FMessage& Value) {
				auto Host = Source.lock();
				auto* Manager = Value.Notification && Host ? Host->Notifications.Get() : nullptr;
				const auto* Status = Manager ? Manager->GetStatusNotification() : nullptr;
				FName Role = "SuccessMark";
				if (Value.Type == ENotificationType::Error) Role = "ErrorMark";
				else if (Value.Type == ENotificationType::Warning) Role = "WarningMark";
				else if (Value.Type == ENotificationType::Progress || Value.Type == ENotificationType::Info)
					Role = "InfoMark";
				Indicator->SetStyleName(Role);
				Indicator->SetCollapsed(!Value.Type);
				const bool Ready = Value.Type == ENotificationType::Success && !Status;
				Label->SetStyleName(Ready ? "Caption" : "Status");
				auto Text = Status ? Status->Message : Ready ? "Ready" : Value.SlowText;
				if (Value.Type == ENotificationType::Progress)
				{
					auto Prefix = Value.Progress ? std::format("{:.0f}%", *Value.Progress * 100.) : std::string("Working");
					Text = Text.empty() ? Prefix : Prefix + "   " + Text;
				}
				Label->SetText(std::move(Text));
				const char* Action = Status ? Status->ActionLabel() : nullptr;
				if (Value.Target.Kind == FStatusBarAction::EKind::CancelSlowTask)
					Action = Value.CancelRequested ? "Canceling..." : "Cancel";
				Task->SetText(Action ? Action : "");
				Task->SetCollapsed(!Action || !*Action);
			});
			Task->SetEnabled(TAttribute<bool>::CreateLambda([Weak] {
				auto Self = Weak.lock();
				return Self && Self->CanExecute();
			}));
		}
	};

	auto MStatusBar::Construct(FArguments Args) -> void
	{
		Source = std::move(Args.Source);
		Actions = std::move(Args.Actions);
		SetName("StatusBar");
		auto Row = MNew<MEditorStrip>({.Role = "MenuBar"});
		AddSlot({.Content = Row, .Placement = {.Limits = {26}}});
		const auto Weak = std::weak_ptr(std::static_pointer_cast<MStatusBar>(shared_from_this()));
		auto Badge = MNew<MLabel>({.Text = "", .Role = "Status"});
		Counts.Assign(*this, TAttribute<FCounts>::CreateLambda([this] {
			auto Host = Source.lock();
			if (!Host || Actions.expired()) return FCounts{};
			auto* Manager = Host->Notifications.Get();
			return FCounts{Host->Unread.Get(),
				(Manager ? Manager->GetActiveProgressCount() : 0) + Host->SlowTask.has_value()};
		}), [this, Badge](const FCounts& Value) {
			auto Host = Source.lock();
			auto Caption = [](const std::shared_ptr<const FUICommandInfo>& Command, size_t Count) {
				return Command && Count ? std::format("{} ({})", Command->GetLabel(), Count) : std::string{};
			};
			ConsoleLabel = Host ? Caption(Host->Console, Value.Unread) : std::string{};
			ActivityLabel = Host ? Caption(Host->Activity, Value.Active) : std::string{};
			Badge->SetText(Value.Unread ? std::format("({})", Value.Unread) : "");
		});
		auto Entry = [this, Weak](auto Member) {
			auto Host = Source.lock();
			auto Command = Host ? (*Host).*Member : nullptr;
			auto Item = FMenuEntryBlock::FromCommand(Actions, Command, [Weak] {
				auto Self = Weak.lock();
				return Self && Self->IsBound() && Self->IsMounted();
			});
			if (Command && Member != &FStatusBarSource::ContentDrawer)
				Item.Label = TAttribute<std::string>::CreateLambda([Weak, Command, Member] {
					auto Self = Weak.lock();
					if (!Self) return std::string{};
					const auto& Caption = Member == &FStatusBarSource::Console ? Self->ConsoleLabel : Self->ActivityLabel;
					return Caption.empty() ? Command->GetLabel() : Caption;
				});
			return Item;
		};
		auto Add = [&](auto Member, EEditorIcon Icon) {
			const bool Drawer = Member == &FStatusBarSource::ContentDrawer;
			auto Args = MEditorTool::FArguments{}.Entry(Entry(Member)).Icon(Icon).LabelStyle("Caption").Gap(5).TabIndicator(true)
				.IsVisible_Lambda([Weak, Drawer] {
					auto Self = Weak.lock();
					return Self && Self->IsBound() && (Drawer || !Self->IsCompact());
				});
			if (Drawer)
				Args.Hint("Open Content Browser").CheckedHint("Close Content Browser").Compact_Lambda([Weak] {
					auto Self = Weak.lock();
					return Self && Self->GetSurfaceSize().x < 340;
				});
			auto Button = MNew<MEditorTool>(std::move(Args));
			Row->AddSlot({.Content = Button, .Layout = {.Padding = {4, 0, 4, 0}}});
		};
		Add(&FStatusBarSource::ContentDrawer, EEditorIcon::Folder);
		Add(&FStatusBarSource::Console, EEditorIcon::Terminal);
		Add(&FStatusBarSource::Activity, EEditorIcon::Activity);
		Badge->SetCollapsed(TAttribute<bool>::CreateLambda([Weak] {
			auto Self = Weak.lock();
			return !Self || !Self->IsCompact() || !Self->Counts.Get().Unread;
		}));
		Row->AddSlot({.Content = Badge, .Layout = {.Vertical = EMonaAlign::Center}});
		auto Overflow = MNew<SMenuAnchor>({.Caption = "More", .Entries = {Entry(&FStatusBarSource::Console), Entry(&FStatusBarSource::Activity)},
			.Capture = [Commands = Actions] {
				auto List = Commands.lock();
				return List ? List->CaptureTarget() : FUICommandList::FGuard{};
			}});
		Overflow->SetCollapsed(TAttribute<bool>::CreateLambda([Weak] {
			auto Self = Weak.lock();
			return !Self || !Self->IsBound() || !Self->IsCompact();
		}));
		Row->AddSlot({.Content = Overflow, .Layout = {.Padding = {3, 0, 3, 0}, .Vertical = EMonaAlign::Center}});
		if (Args.Document)
		{
			Row->AddSlot({.Content = MNew<MEditorDivider>({}), .Layout = {.Padding = {4, 0, 8, 0}, .Vertical = EMonaAlign::Center}});
			Row->AddSlot({.Content = Args.Document, .Placement = FMonaBoxSize::Fill(), .Layout = {.Padding = {4, 1, 8, 1}, .Vertical = EMonaAlign::Center}});
		}
		else Row->AddSlot({.Content = MNew<MStatusMessage>({Source, Actions}), .Placement = FMonaBoxSize::Fill(),
			.Layout = {.Padding = {8, 0, 4, 0}, .Horizontal = EMonaAlign::End, .Vertical = EMonaAlign::Center}});
	}
}
