#include "Panels/MConsole.h"
#include "Panels/ConsoleSession.h"
#include "Misc/Clipboard.h"
#include "Widgets/MControls.h"
#include "Widgets/MTableView.h"

namespace Durin::MainFrame
{
	namespace
	{
		// Submission is explicit, including when a recalled command is unchanged.
		// Focus transfer must never execute a draft.
		class MCommandLine final : public MTextEntry
		{
		public:
			explicit MCommandLine(const std::shared_ptr<FConsoleSession>& Session)
				: MTextEntry(std::string(Session->GetCommand()), {}), Owner(Session) {}

		private:
			auto AcceptText(const std::string& Text, EMonaTextCommit) -> bool override
			{
				SetText(Text);
				return true;
			}

			auto Replace(std::string Text) -> void
			{
				CancelText();
				SetText(Text);
				BeginText(std::move(Text), false);
			}

			auto OnInput(const FMonaInput& Event) -> FMonaReply override
			{
				auto Session = Owner.lock();
				if (!Session) return {};
				if (Event.IsCancel() && !HasCapture()) return {};
				if (Event.Type == EMonaInput::Down || Event.Type == EMonaInput::FocusReceived ||
					Event.Type == EMonaInput::Character || Event.Type == EMonaInput::KeyDown || Event.IsSubmit())
					BeginText(GetText(), false);

				if (Event.IsSubmit())
				{
					if (!Event.bRepeat)
					{
						std::string Line(GetDraft());
						Replace({});
						Session->SetCommand({});
						Session->ExecuteCommand(std::move(Line));
					}
					return {.bHandled = true};
				}
				if (Event.Type == EMonaInput::KeyDown && Event.Mods == EKeyModFlags::None &&
					(Event.Key == EKey::Up || Event.Key == EKey::Down || Event.Key == EKey::Tab))
				{
					if (Event.Key == EKey::Tab)
					{
						if (GetDraft().empty()) return {};
						auto Suffix = Session->Complete(GetDraft());
						if (!Suffix.empty()) Replace(std::string(GetDraft()) + Suffix);
					}
					else if (auto Text = Session->Recall(Event.Key == EKey::Up)) Replace(std::move(*Text));
					Session->SetCommand(GetDraft());
					return {.bHandled = true};
				}
				auto Reply = MTextEntry::OnInput(Event);
				if (IsEditingText())
				{
					Session->SetCommand(GetDraft());
					if (Session->GetCommand() != GetDraft()) Replace(std::string(Session->GetCommand()));
				}
				else SetText(std::string(Session->GetCommand()));
				return Reply;
			}
			std::weak_ptr<FConsoleSession> Owner;
		};

		auto FindRecord(const FConsoleSession& Session, uint64 Id) -> const FConsoleRecord*
		{
			const auto& Records = Session.GetRecords();
			const auto It = std::ranges::lower_bound(Records, Id, {}, &FConsoleRecord::Id);
			return It != Records.end() && It->Id == Id ? &*It : nullptr;
		}
	}

	auto MConsole::Create(const std::shared_ptr<FConsoleSession>& Session) -> std::shared_ptr<MConsole>
	{
		auto View = std::make_shared<MConsole>();
		View->Construct(Session);
		return View;
	}

	auto MConsole::Construct(const std::shared_ptr<FConsoleSession>& Session) -> void
	{
		Owner = Session;
		const auto Weak = Owner;
		auto Tools = std::make_shared<MHorizontalBox>();
		std::vector<std::string> Levels;
		for (size_t I = 0; I < FConsoleRecordModel::LogLevelCount; ++I)
			Levels.emplace_back(LevelName(static_cast<ELogLevel>(I)));
		auto Level = MComboBox::Create("Level", std::move(Levels), [Weak](size_t I) {
			if (auto S = Weak.lock()) S->SetFilter(S->GetFilter(), static_cast<ELogLevel>(I));
		});
		Level->SetSelection(static_cast<size_t>(Session->GetMinimum()));
		Tools->AddChild(Level);
		Tools->AddChild(std::make_shared<MLabel>("Filter"), {}, {.Padding = {8, 0, 4, 0}, .Vertical = EMonaAlign::Center});
		Search = std::make_shared<MEditableText>(std::string(Session->GetFilter()), MEditableText::FCommit{});
		Search->SetBubbleUnchangedEscape(true);
		Tools->AddChild(Search, FMonaBoxSize::Fill());
		Tools->AddChild(MCheckBox::Create("Follow", Session->bAutoScroll, [Weak](bool Value) {
			if (auto S = Weak.lock()) S->bAutoScroll = Value;
		}));
		Tools->AddChild(MButton::Create("Latest", [Weak] { if (auto S = Weak.lock()) S->RequestScrollToLatest(); }));
		Tools->AddChild(MButton::Create("Copy visible", [Weak] { if (auto S = Weak.lock()) Clipboard::Copy(S->CopyText()); }));
		Tools->AddChild(MButton::Create("Clear", [Weak] { if (auto S = Weak.lock()) S->Clear(); }));
		AddChild(Tools);
		Empty = std::make_shared<MLabel>("No console records.", &FMonaStyles::Status);
		AddChild(Empty);
		List = std::make_shared<MListView>(24.f, FMonaListItemsSource::Create({}),
			[Weak](FMonaListItemId Id, std::shared_ptr<MWidget>) -> std::shared_ptr<MWidget> {
				const auto S = Weak.lock();
				const auto* Record = S ? FindRecord(*S, Id.Value) : nullptr;
				if (!Record) return std::make_shared<MLabel>("");
				auto Role = &FMonaStyles::Label;
				if (Record->Type == EConsoleRecordType::Error ||
					(Record->Type == EConsoleRecordType::Log && Record->Log.Level >= ELogLevel::Error))
					Role = &FMonaStyles::ErrorText;
				else if (Record->Type == EConsoleRecordType::HistoryGap ||
					(Record->Type == EConsoleRecordType::Log && Record->Log.Level == ELogLevel::Warn))
					Role = &FMonaStyles::Alert;
				return std::make_shared<MEllipsisLabel>(FormatConsoleRecord(*Record), Role);
			});
		List->SetControlSpaceSelectionEnabled(false);
		List->SetSelectionMode(EMonaSelectionMode::Single);
		Tools->AddChild(MButton::Create("Copy row", [Weak, Rows = std::weak_ptr(List)] {
			auto S = Weak.lock();
			auto View = Rows.lock();
			if (!S || !View) return;
			for (auto Item : View->GetSelectedItems())
				if (auto* Record = FindRecord(*S, Item.Value)) Clipboard::Copy(FormatConsoleRecord(*Record));
		}));
		AddChild(MTableView::Create(List), FMonaBoxSize::Fill());
		auto Input = std::make_shared<MHorizontalBox>();
		Input->AddChild(std::make_shared<MLabel>("Command"), {}, {.Padding = {0, 0, 8, 0}, .Vertical = EMonaAlign::Center});
		Command = std::make_shared<MCommandLine>(Session);
		Command->SetName("ConsoleInput");
		Command->SetToolTipText("Enter to run, Tab to complete, Up and Down for history");
		Input->AddChild(Command, FMonaBoxSize::Fill());
		AddChild(Input);
	}

	auto MConsole::Refresh() -> void
	{
		const auto S = Owner.lock();
		if (!S || !IsMounted()) return;
		S->SetFilter(Search->IsEditingText() ? Search->GetDraft() : std::string_view(Search->GetText()), S->GetMinimum());
		const bool Latest = S->ReadVisible();
		const bool Changed = Revision != S->GetRevision();
		if (!Changed && !Latest) return;
		const auto Before = List->GetScrollMetrics();
		const auto Old = List->GetItemsSource();
		const auto Line = List->GetLineHeight();
		const auto Index = static_cast<size_t>(Before.Offset / Line);
		if (Changed)
		{
			const auto Visible = S->GetVisible();
			std::vector<FMonaListItemId> Items;
			Items.reserve(Visible.size());
			for (auto I : Visible) Items.push_back({S->GetRecords()[I].Id});
			List->RefreshItems(FMonaListItemsSource::Create(Items));
			Empty->SetText(S->GetRecords().empty() ? "No console records." : "No records match the current filters.");
			Empty->SetCollapsed(!Items.empty());
			Revision = S->GetRevision();
		}
		const auto Source = List->GetItemsSource();
		if (Source->GetItems().empty()) return;
		if (Latest || ShouldFollowConsole(Before.Offset, Before.MaxOffset(), S->bAutoScroll, Changed))
			List->RequestScrollIntoView(Source->GetItems().back());
		else if (Index < Old->GetItems().size())
		{
			const auto Next = Source->FindIndex(Old->GetItems()[Index]);
			List->SetScrollOffset(Next ? Before.Offset + (float(*Next) - float(Index)) * Line : 0.f);
		}
	}
}
