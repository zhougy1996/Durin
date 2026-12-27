#include "Panels/MActivityHistory.h"
#include "Editor/EditorEngine.h"
#include "Notifications/Notification.h"
#include "Widgets/MControls.h"
#include "Widgets/MTableView.h"

namespace Durin::MainFrame
{
	namespace
	{
		class MActivityRow final : public MHorizontalBox
		{
		public:
			auto Construct(TWeakObjectPtr<DEditorEngine> Owner, int32 Index) -> void
			{
				Position = Index;
				auto Text = std::make_shared<MVerticalBox>();
				Text->AddChild(Message = std::make_shared<MEllipsisLabel>(""));
				Text->AddChild(Details = std::make_shared<MEllipsisLabel>("", &FMonaStyles::Status));
				AddChild(Text, FMonaBoxSize::Fill());
				auto* Editor = Owner.Get();
				if (!Editor) return;
				const auto& History = Editor->GetNotificationManager().GetHistory();
				if (Position >= History.size()) return;
				const auto& Item = History[History.size() - 1 - Position];
				Id = Item.Id;
				Action = MButton::Create("", [Owner, Target = Id, Cancel = Item.CanCancel()] {
					if (auto* Current = Owner.Get())
					{
						auto& Manager = Current->GetNotificationManager();
						if (Cancel) Manager.RequestCancel(Target);
						else Manager.InvokeAction(Target);
					}
				});
				Action->SetName("ActivityAction");
				AddChild(Action, {}, {.Vertical = EMonaAlign::Center});
				Update(History);
			}

			auto Update(const std::vector<FNotification>& History) -> void
			{
				if (Position >= History.size() || !Action) return;
				const auto& Item = History[History.size() - 1 - Position];
				if (Id != Item.Id) return;
				constexpr const char* Names[] = {"Info", "Completed", "Warning", "Error", "In progress"};
				std::string Prefix = Names[static_cast<size_t>(Item.Type)];
				if (Item.Progress) Prefix += std::format(" {:.0f}%", *Item.Progress * 100);
				Message->SetText(Prefix + "   " + Item.Message);
				Details->SetText(Item.Details);
				const auto* Label = Item.ActionLabel();
				Action->SetCollapsed(!Label);
				if (!Label) return;
				Action->SetText(Label);
				// Enablement can retire the history. Never borrow Item across the call.
				const auto Enabled = Item.Action ? Item.Action->IsEnabled : std::function<bool()>{};
				Action->SetEnabled(!Item.bCancelRequested && (!Enabled || Enabled()));
			}

		private:
			size_t Position;
			FNotificationId Id = 0;
			std::shared_ptr<MEllipsisLabel> Message, Details;
			std::shared_ptr<MButton> Action;
		};
	}

	auto MActivityHistory::Create(DEditorEngine& Editor) -> std::shared_ptr<MActivityHistory>
	{
		auto View = std::make_shared<MActivityHistory>();
		View->Construct(Editor);
		return View;
	}

	auto MActivityHistory::Construct(DEditorEngine& Editor) -> void
	{
		Host = &Editor;
		auto Toolbar = std::make_shared<MHorizontalBox>();
		Toolbar->AddChild(Summary = std::make_shared<MLabel>("No activity this session", &FMonaStyles::Heading),
			FMonaBoxSize::Fill(), {.Vertical = EMonaAlign::Center});
		Clear = MButton::Create("Clear history", [Owner = Host] {
			if (auto* Current = Owner.Get()) Current->GetNotificationManager().ClearHistory();
		});
		Toolbar->AddChild(Clear);
		AddChild(Toolbar);
		List = std::make_shared<MListView>(56.f, [Owner = Host](int32 I, std::shared_ptr<MWidget>) {
			auto Row = std::make_shared<MActivityRow>();
			Row->Construct(Owner, I);
			return Row;
		});
		AddChild(MTableView::Create(List), FMonaBoxSize::Fill());
	}

	auto MActivityHistory::Refresh() -> void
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
				static_cast<MActivityRow&>(*Row).Update(History);
	}
}
