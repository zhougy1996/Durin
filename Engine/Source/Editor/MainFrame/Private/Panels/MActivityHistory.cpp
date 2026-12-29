#include "Panels/MActivityHistory.h"
#include "Widgets/MListView.h"
#include "Editor/EditorEngine.h"
#include "Notifications/Notification.h"
#include "Widgets/MControls.h"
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
			auto ConstructHistory(TWeakObjectPtr<DEditorEngine> Owner, size_t Index) -> void
			{
				Position = Index;
				if (auto* Editor = Owner.Get())
				{
					const auto& History = Editor->GetNotificationManager().GetHistory();
					if (Position < History.size()) Construct(Owner, History[History.size() - 1 - Position]);
				}
			}

			auto Construct(TWeakObjectPtr<DEditorEngine> Owner, const FNotification& Item, bool Toast = false) -> void
			{
				Id = Item.Id;
				if (Toast) ToastHost = Owner;
				auto Body = std::make_shared<MHorizontalBox>();
				if (Toast) SetFrameStyle(FMonaFrameStyle{});
				SetContent(Body, {.Padding = Toast ? FMonaMargin{10, 8, 8, 8} : FMonaMargin{}});
				auto Text = std::make_shared<MVerticalBox>();
				Text->AddChild(Message = std::make_shared<MEllipsisLabel>(""));
				Text->AddChild(Details = std::make_shared<MEllipsisLabel>("", &FMonaStyles::Status));
				Body->AddChild(Text, FMonaBoxSize::Fill());
				// Completion must not turn a pending Cancel press into an action invocation.
				if (Item.CanCancel())
				{
					Cancel = MNew<MButton>({.Caption = "Cancel", .OnClick = [Owner, Target = Id] {
						if (auto* Editor = Owner.Get()) Editor->GetNotificationManager().RequestCancel(Target);
					}});
					Cancel->SetName("ActivityAction");
					Body->AddChild(Cancel, {}, {.Vertical = EMonaAlign::Center});
				}
				if (Item.Action)
				{
					Action = MNew<MButton>({.Caption = Item.Action->Label, .OnClick = [Owner, Target = Id] {
						if (auto* Editor = Owner.Get()) Editor->GetNotificationManager().InvokeAction(Target);
					}});
					Action->SetName("ActivityAction");
					if (Item.Action->IsEnabled) Action->SetEnabled(TAttribute<bool>::CreateLambda(Item.Action->IsEnabled));
					Body->AddChild(Action, {}, {.Vertical = EMonaAlign::Center});
				}
				if (Toast)
					Body->AddChild(MNew<MButton>({.Caption = "Dismiss", .OnClick = [Owner, Target = Id] {
						if (auto* Editor = Owner.Get()) Editor->GetNotificationManager().Dismiss(Target);
					}}), {}, {.Vertical = EMonaAlign::Center});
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

	auto MActivityToasts::Create(DEditorEngine& Editor) -> std::shared_ptr<MActivityToasts>
	{
		auto View = std::make_shared<MActivityToasts>();
		View->Host = &Editor;
		Editor.GetNotificationManager().OnToastsChanged.AddSP(View->shared_from_this(), &MActivityToasts::RequestWidgetUpdate);
		return View;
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
		const auto Id = [](const auto& Row) { return static_cast<MActivityRow&>(*Row).GetId(); };
		if (!std::ranges::equal(Rows, Ordered, {}, Id, &FNotification::Id))
		{
			const auto Previous = Rows;
			for (const auto& Row : Previous) RemoveChild(Row);
			for (const auto& Item : Ordered)
			{
				auto Row = std::make_shared<MActivityRow>();
				Row->Construct(Host, Item, true);
				AddChild(Row, {}, {.Padding = {0, 4, 0, 0}});
			}
		}
		else
		{
			size_t Index = 0;
			for (const auto& Item : Ordered)
			{
				auto& Row = static_cast<MActivityRow&>(*Rows[Index++]);
				Row.Update(Item);
			}
		}
		SetCollapsed(Visible.empty());
	}

	auto MActivityHistory::Create(DEditorEngine& Editor) -> std::shared_ptr<MActivityHistory>
	{
		auto View = std::make_shared<MActivityHistory>();
		View->Construct(Editor);
		Editor.GetNotificationManager().OnHistoryChanged.AddSP(View->shared_from_this(), &MActivityHistory::RequestWidgetUpdate);
		return View;
	}

	auto MActivityHistory::Construct(DEditorEngine& Editor) -> void
	{
		Host = &Editor;
		auto Toolbar = std::make_shared<MHorizontalBox>();
		Toolbar->AddChild(Summary = std::make_shared<MLabel>("No activity this session", &FMonaStyles::Heading),
			FMonaBoxSize::Fill(), {.Vertical = EMonaAlign::Center});
		Clear = MNew<MButton>({.Caption = "Clear history", .OnClick = [Owner = Host] {
			if (auto* Current = Owner.Get()) Current->GetNotificationManager().ClearHistory();
		}});
		Toolbar->AddChild(Clear);
		AddChild(Toolbar);
		List = MNew<MListView>(56.f, {.OnGenerateRow = [Owner = Host](int32 I, std::shared_ptr<MWidget>) {
			auto Row = std::make_shared<MActivityRow>();
			Row->ConstructHistory(Owner, I);
			return Row;
		}});
		AddChild(MNew<MTableView>({.Body = List}), FMonaBoxSize::Fill());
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
			List->RefreshItems(static_cast<int32>(Count));
		}
		else
			for (const auto& Row : List->GetRealizedRows())
				static_cast<MActivityRow&>(*Row).RefreshHistory(History);
	}
}
