#include "Panels/MActivityHistory.h"
#include "Styling/MonaFrameStyle.h"
#include "Widgets/MIndexListView.h"
#include "Editor/EditorEngine.h"
#include "Notifications/Notification.h"
#include "Widgets/MBorder.h"
#include "Widgets/MButton.h"
#include "Widgets/MLabel.h"
#include "Widgets/MTableView.h"

namespace Durin::MainFrame
{
	namespace
	{
		class MActivityRow final : public MBorder
		{
		public:
			auto RefreshHistory(const std::vector<FNotification>& History) -> void
			{
				if (Position < History.size()) Update(History[History.size() - 1 - Position]);
			}

			auto GetId() const -> FNotificationId { return Id; }
			struct FArguments
			{
				TWeakObjectPtr<DEditorEngine> Owner;
				size_t HistoryIndex = 0;
				const FNotification* Toast = nullptr;
			};
			auto Construct(FArguments Args) -> void
			{
				const auto Owner = Args.Owner;
				Position = Args.HistoryIndex;
				const auto* Source = Args.Toast;
				if (!Source)
				{
					auto* Editor = Owner.Get();
					if (!Editor) return;
					const auto& History = Editor->GetNotificationManager().GetHistory();
					if (Position >= History.size()) return;
					Source = &History[History.size() - 1 - Position];
				}
				const auto& Item = *Source;
				const bool Toast = Args.Toast != nullptr;
				Id = Item.Id;
				if (Toast) ToastHost = Owner;
				auto Body = MNew<MHorizontalBox>({});
				if (Toast) SetFrameStyle(FMonaFrameStyle{});
				SetContent(Body, {.Padding = Toast ? FMonaMargin{10, 8, 8, 8} : FMonaMargin{}});
				auto Text = MNew<MVerticalBox>({});
				Text->AddSlot({.Content = Message = MNew<MEllipsisLabel>({.Text = ""})});
				Text->AddSlot({.Content = Details = MNew<MEllipsisLabel>({.Text = "", .Role = "Status"})});
				Body->AddSlot({.Content = Text, .Placement = FMonaBoxSize::Fill()});
				// Completion must not turn a pending Cancel press into an action invocation.
				if (Item.CanCancel())
				{
					Cancel = MNew<MButton>({.Caption = "Cancel", .OnClick = [Owner, Target = Id] {
						if (auto* Editor = Owner.Get()) Editor->GetNotificationManager().RequestCancel(Target);
					}});
					Cancel->SetName("ActivityAction");
					Body->AddSlot({.Content = Cancel, .Layout = {.Vertical = EMonaAlign::Center}});
				}
				if (Item.Action)
				{
					Action = MNew<MButton>({.Caption = Item.Action->Label, .OnClick = [Owner, Target = Id] {
						if (auto* Editor = Owner.Get()) Editor->GetNotificationManager().InvokeAction(Target);
					}});
					Action->SetName("ActivityAction");
					if (Item.Action->IsEnabled) Action->SetEnabled(TAttribute<bool>::CreateLambda(Item.Action->IsEnabled));
					Body->AddSlot({.Content = Action, .Layout = {.Vertical = EMonaAlign::Center}});
				}
				if (Toast)
					Body->AddSlot({.Content = MNew<MButton>({.Caption = "Dismiss", .OnClick = [Owner, Target = Id] {
						if (auto* Editor = Owner.Get()) Editor->GetNotificationManager().Dismiss(Target);
					}}), .Layout = {.Vertical = EMonaAlign::Center}});
				Update(Item);
			}

			auto Update(const FNotification& Item) -> void
			{
				if (Id != Item.Id) return;
				constexpr const char* Names[] = {"Info", "Completed", "Warning", "Error", "In progress"};
				std::string Prefix = Names[static_cast<size_t>(Item.Type)];
				if (Item.Progress) Prefix += std::format(" {:.0f}%", *Item.Progress * 100);
				Message->SetText(Prefix + "   " + Item.Message);
				Details->SetText(Item.Details);
				if (Cancel)
				{
					Cancel->SetCollapsed(!Item.CanCancel());
					Cancel->SetEnabled(!Item.bCancelRequested);
					if (Item.CanCancel()) Cancel->SetText(Item.ActionLabel());
				}
				if (!Action) return;
				Action->SetCollapsed(Item.CanCancel() || !Item.Action);
			}

			auto OnHoverChanged(bool Hovered) -> void override
			{
				if (auto* Editor = ToastHost.Get()) Editor->GetNotificationManager().SetHovered(Id, Hovered);
			}

		private:
			TWeakObjectPtr<DEditorEngine> ToastHost;
			size_t Position = 0;
			FNotificationId Id = 0;
			std::shared_ptr<MEllipsisLabel> Message, Details;
			std::shared_ptr<MButton> Action, Cancel;
		};
	}

	auto MActivityToasts::Construct(FArguments Args) -> void
	{
		Host = &Args.Editor;
		Args.Editor.GetNotificationManager().OnToastsChanged.AddSP(shared_from_this(), &MActivityToasts::RequestWidgetUpdate);
	}

	auto MActivityToasts::VisibleToasts(const FNotificationManager& Notifications) -> std::vector<FNotification>
	{
		constexpr size_t MaxVisibleNotifications = 5;
		const std::vector<FNotification>& Active = Notifications.GetNotifications();
		// An action or eligibility callback can retire the live collection during presentation.
		std::vector<FNotification> Visible;
		Visible.reserve(std::min(MaxVisibleNotifications, Active.size()));
		for (auto Iterator = Active.rbegin(); Iterator != Active.rend() && Visible.size() < MaxVisibleNotifications; ++Iterator)
		{
			if (Iterator->Type == ENotificationType::Progress) Visible.push_back(*Iterator);
		}
		for (auto Iterator = Active.rbegin(); Iterator != Active.rend() && Visible.size() < MaxVisibleNotifications; ++Iterator)
		{
			if (Iterator->Type != ENotificationType::Progress) Visible.push_back(*Iterator);
		}
		return Visible;
	}

	auto MActivityToasts::OnWidgetUpdate() -> void
	{
		auto* Editor = Host.Get();
		if (!Editor || !IsMounted()) return;
		auto& Manager = Editor->GetNotificationManager();
		const auto Visible = MActivityToasts::VisibleToasts(Manager);
		const auto Ordered = Visible | std::views::reverse;
		const auto& Rows = GetChildren();
		bool Rebuild = Rows.Num() != Visible.size();
		for (size_t I = 0; !Rebuild && I < Rows.Num(); ++I)
			Rebuild = static_cast<MActivityRow&>(*Rows.GetChildAt(I)).GetId() != Ordered[I].Id;
		if (Rebuild)
		{
			for (size_t I = Rows.Num(); I-- > 0;) RemoveChild(Rows.GetChildAt(I));
			for (const auto& Item : Ordered)
			{
				auto Row = MNew<MActivityRow>({.Owner = Host, .Toast = &Item});
				AddSlot({.Content = Row, .Layout = {.Padding = {0, 4, 0, 0}}});
			}
		}
		else
		{
			for (size_t I = 0; I < Rows.Num(); ++I)
				static_cast<MActivityRow&>(*Rows.GetChildAt(I)).Update(Ordered[I]);
		}
		SetCollapsed(Visible.empty());
	}

	auto MActivityHistory::Construct(FArguments Args) -> void
	{
		Host = &Args.Editor;
		Args.Editor.GetNotificationManager().OnHistoryChanged.AddSP(shared_from_this(), &MActivityHistory::RequestWidgetUpdate);
		auto Toolbar = MNew<MHorizontalBox>({});
		Toolbar->AddSlot({.Content = Summary = MNew<MLabel>({.Text = "No activity this session", .Role = "Heading"}),
			.Placement = FMonaBoxSize::Fill(), .Layout = {.Vertical = EMonaAlign::Center}});
		Clear = MNew<MButton>({.Caption = "Clear history", .OnClick = [Owner = Host] {
			if (auto* Current = Owner.Get()) Current->GetNotificationManager().ClearHistory();
		}});
		Toolbar->AddSlot({.Content = Clear});
		AddSlot({.Content = Toolbar});
		List = MNew<MIndexListView>({.ItemHeight = 56, .OnGenerateRow = [Owner = Host](int32 I, const std::shared_ptr<MTableViewBase>&) {
			return MNew<MTableRowBase>({.Content = MNew<MActivityRow>({.Owner = Owner, .HistoryIndex = static_cast<size_t>(I)})});
		}});
		AddSlot({.Content = MNew<MTableView>({.Body = List}), .Placement = FMonaBoxSize::Fill()});
	}

	auto MActivityHistory::OnWidgetUpdate() -> void
	{
		auto* Editor = Host.Get();
		if (!Editor || !IsMounted()) return;
		const auto& History = Editor->GetNotificationManager().GetHistory();
		const auto Latest = History.empty() ? 0 : History.back().Id;
		Clear->SetEnabled(!History.empty());
		if (Count != History.size() || Latest != Newest)
		{
			Count = History.size();
			Newest = Latest;
			Summary->SetText(Count ? std::format("Activity this session ({})", Count) : "No activity this session");
			List->SetItemCount(static_cast<int32>(Count));
		}
		else
			for (size_t I = 0; I < List->GetNumRealizedRows(); ++I)
			{
				const auto Row = List->GetRealizedRowAt(I);
				static_cast<MActivityRow&>(*Row->GetContent()).RefreshHistory(History);
			}
	}
}
