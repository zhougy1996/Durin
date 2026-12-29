#include "Widgets/StatusBar.h"
#include "EditorToolbar.h"
#include "Misc/FeedbackContext.h"
#include "Notifications/Notification.h"
#include "Styling/MonaBrush.h"
#include "Styling/MonaStyle.h"

namespace Durin
{
	class MStatusDivider final : public TMonaStyled<MImage, &FMonaStyles::Separator>
	{
	public:
		MStatusDivider() { InitializeStyle({}); }

	private:
		auto ApplyStyle(const FMonaBrush& Style) -> void override
		{
			auto Divider = Style;
			const auto Alpha = (Style.Tint >> 24) / 2;
			Divider.Tint = (Style.Tint & 0x00ffffff) | (Alpha << 24);
			SetBrush(Divider);
		}
	};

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
		std::weak_ptr<FMonaUICommandList> Actions;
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
		static auto Create(std::weak_ptr<const FStatusBarSource> Source, std::weak_ptr<FMonaUICommandList> Actions)
			-> std::shared_ptr<MStatusMessage>
		{
			auto Row = std::make_shared<MStatusMessage>();
			Row->Source = std::move(Source);
			Row->Actions = std::move(Actions);
			const auto Weak = std::weak_ptr(Row);
			auto Indicator = std::make_shared<MStatusIndicator>();
			auto Label = std::make_shared<MEllipsisLabel>("", &FMonaStyles::Caption);
			auto Task = MNew<MButton>({.Caption = "", .OnClick = [Weak] { if (auto Self = Weak.lock()) Self->Execute(); }});
			Row->Task = Task;
			Task->SetName("StatusAction");
			Task->SetStyleRole(&FMonaStyles::Tool);
			Task->SetCollapsed(true);
			Indicator->SetCollapsed(true);
			Row->AddChild(Indicator, {}, {.Padding = {3, 0, 0, 0}, .Vertical = EMonaAlign::Center});
			Row->AddChild(Label, FMonaBoxSize::Fill(), {.Padding = {4, 1, 8, 1}, .Vertical = EMonaAlign::Center});
			Row->AddChild(Task, {}, {.Vertical = EMonaAlign::Center});
			Row->Message.Assign(*Row, TAttribute<FMessage>::CreateLambda([Self = Row.get()] {
				auto Next = Self->Read();
				// A held press belongs to its original target until release.
				if (Self->Task->HasCapture() && Next.Target != Self->Message.Get().Target) return Self->Message.Get();
				return Next;
			}), [Source = Row->Source, Indicator, Label, Task](const FMessage& Value) {
				auto Host = Source.lock();
				auto* Manager = Value.Notification && Host ? Host->Notifications.Get() : nullptr;
				const auto* Status = Manager ? Manager->GetStatusNotification() : nullptr;
				auto Role = &FMonaStyles::SuccessMark;
				if (Value.Type == ENotificationType::Error) Role = &FMonaStyles::ErrorMark;
				else if (Value.Type == ENotificationType::Warning) Role = &FMonaStyles::WarningMark;
				else if (Value.Type == ENotificationType::Progress || Value.Type == ENotificationType::Info)
					Role = &FMonaStyles::InfoMark;
				Indicator->SetStyleRole(Role);
				Indicator->SetCollapsed(!Value.Type);
				const bool Ready = Value.Type == ENotificationType::Success && !Status;
				Label->SetStyleRole(Ready ? &FMonaStyles::Caption : &FMonaStyles::Status);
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
			return Row;
		}
	};

	auto MStatusBar::Create(std::weak_ptr<const FStatusBarSource> Source, std::weak_ptr<FMonaUICommandList> Actions,
		std::shared_ptr<MWidget> Document) -> std::shared_ptr<MStatusBar>
	{
		auto Bar = std::make_shared<MStatusBar>();
		Bar->Source = std::move(Source);
		Bar->Actions = std::move(Actions);
		Bar->Initialize(std::move(Document));
		return Bar;
	}

	auto MStatusBar::Initialize(std::shared_ptr<MWidget> Document) -> void
	{
		SetName("StatusBar");
		auto Row = std::make_shared<MEditorStrip>(&FMonaStyles::MenuBar);
		AddChild(Row, {.Limits = {26.f}});
		const auto Weak = std::weak_ptr(std::static_pointer_cast<MStatusBar>(shared_from_this()));
		auto Badge = std::make_shared<MLabel>("", &FMonaStyles::Status);
		Counts.Assign(*this, TAttribute<FCounts>::CreateLambda([this] {
			auto Host = Source.lock();
			if (!Host || Actions.expired()) return FCounts{};
			auto* Manager = Host->Notifications.Get();
			return FCounts{Host->Unread.Get(),
				(Manager ? Manager->GetActiveProgressCount() : 0) + Host->SlowTask.has_value()};
		}), [this, Badge](const FCounts& Value) {
			auto Host = Source.lock();
			auto Caption = [](const FMonaUICommand& Command, size_t Count) {
				return Command && Count ? std::format("{} ({})", Command->GetLabel(), Count) : std::string{};
			};
			ConsoleLabel = Host ? Caption(Host->Console, Value.Unread) : std::string{};
			ActivityLabel = Host ? Caption(Host->Activity, Value.Active) : std::string{};
			Badge->SetText(Value.Unread ? std::format("({})", Value.Unread) : "");
		});
		auto Entry = [this, Weak](auto Member) {
			auto Host = Source.lock();
			auto Command = Host ? (*Host).*Member : nullptr;
			auto Item = FMonaMenuEntry::FromCommand(Actions, Command, [Weak] {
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
			auto Args = MEditorTool::FArguments{}.LabelStyle(&FMonaStyles::Caption).Gap(5).TabIndicator(true)
				.IsVisible_Lambda([Weak, Drawer] {
					auto Self = Weak.lock();
					return Self && Self->IsBound() && (Drawer || !Self->IsCompact());
				});
			if (Drawer)
				Args.Hint("Open Content Browser").CheckedHint("Close Content Browser").Compact_Lambda([Weak] {
					auto Self = Weak.lock();
					return Self && Self->GetSurfaceSize().x < 340;
				});
			auto Button = MNew<MEditorTool>({Entry(Member), Icon}, Args);
			Row->AddChild(Button, {}, {.Padding = {4, 0, 4, 0}});
		};
		Add(&FStatusBarSource::ContentDrawer, EEditorIcon::Folder);
		Add(&FStatusBarSource::Console, EEditorIcon::Terminal);
		Add(&FStatusBarSource::Activity, EEditorIcon::Activity);
		Badge->SetCollapsed(TAttribute<bool>::CreateLambda([Weak] {
			auto Self = Weak.lock();
			return !Self || !Self->IsCompact() || !Self->Counts.Get().Unread;
		}));
		Row->AddChild(Badge, {}, {.Vertical = EMonaAlign::Center});
		auto Overflow = MMenuAnchor::CreateMenu("More", {Entry(&FStatusBarSource::Console), Entry(&FStatusBarSource::Activity)},
			[Commands = Actions] {
				auto List = Commands.lock();
				return List ? List->CaptureTarget() : FMonaUICommandList::FGuard{};
			});
		Overflow->SetCollapsed(TAttribute<bool>::CreateLambda([Weak] {
			auto Self = Weak.lock();
			return !Self || !Self->IsBound() || !Self->IsCompact();
		}));
		Row->AddChild(Overflow, {}, {.Padding = {3, 1, 3, 0}, .Vertical = EMonaAlign::Center});
		if (Document)
		{
			Row->AddChild(std::make_shared<MStatusDivider>(), {}, {.Padding = {4, 0, 8, 0}, .Vertical = EMonaAlign::Center});
			Row->AddChild(Document, FMonaBoxSize::Fill(), {.Padding = {4, 1, 8, 1}, .Vertical = EMonaAlign::Center});
		}
		else Row->AddChild(MStatusMessage::Create(Source, Actions), FMonaBoxSize::Fill(),
			{.Padding = {8, 0, 4, 0}, .Horizontal = EMonaAlign::End, .Vertical = EMonaAlign::Center});
	}
}
