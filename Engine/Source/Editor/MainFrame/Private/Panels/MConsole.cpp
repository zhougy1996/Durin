#include "Panels/MConsole.h"
#include "Widgets/MListView.h"
#include "Panels/ConsoleSession.h"
#include "EditorToolbar.h"
#include "Misc/Clipboard.h"
#include "Logging/Logger.h"
#include "Widgets/MControls.h"
#include "Widgets/MSearchBox.h"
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

		class MConsoleLine final : public MHorizontalBox
		{
		public:
			auto Initialize(const FConsoleRecord& Record, const FConsoleSession& Session) -> void
			{
				const bool Log = Record.Type == EConsoleRecordType::Log;
				if (Log)
				{
					const auto& Entry = Record.Log;
					Level = Entry.Level;
					if (Session.bShowTime)
					{
						Time = std::make_shared<MLabel>(FormatTime(Entry).data());
						AddChild(Time, {}, {.Padding = {0, 0, 6, 0}, .Vertical = EMonaAlign::Start});
					}
					LevelLabel = std::make_shared<MLabel>(LogLevelName(Level));
					AddChild(LevelLabel);
					if (Session.bShowSource && !Entry.Module.empty())
					{
						auto Label = std::make_shared<MEllipsisLabel>(std::format("[{}]", Entry.Module));
						Label->SetMiddleEllipsis(true);
						Source = Label;
						AddChild(Source, {.Limits = {.Max = 144.f}}, {.Padding = {2, 0, 4, 0}, .Vertical = EMonaAlign::Start});
					}
				}
				else if (Record.Type == EConsoleRecordType::Error) Level = ELogLevel::Error;
				else if (Record.Type == EConsoleRecordType::HistoryGap) Level = ELogLevel::Warn;

				const auto& Text = Log ? Record.Log.Message : Record.Text;
				if (Session.bWrapLines) Message = std::make_shared<MWrappedLabel>(Text);
				else Message = std::make_shared<MEllipsisLabel>(Text);
				AddChild(Message, FMonaBoxSize::Fill(), {.Vertical = EMonaAlign::Start});
				OnStyleChanged();
			}

		private:
			ELogLevel Level = ELogLevel::Info;
			std::shared_ptr<MLabel> Time, LevelLabel, Source, Message;

			auto OnStyleChanged() -> void override
			{
				const auto& Palette = FMonaStyleSet::Resolve(GetStyleSet());
				// Keep the same metrics for every column, including wrapped continuations.
				auto Text = Palette.SecondaryText;
				Text.Text.Foreground = Palette.Caption.Text.Foreground;
				if (Time) Time->SetStyle(Text);
				if (Source) Source->SetStyle(Text);
				uint32 Marker = Text.Text.Foreground;
				auto& Body = Text.Text.Foreground;
				switch (Level)
				{
				case ELogLevel::Trace: break;
				case ELogLevel::Debug:
					Marker = Palette.InfoMark.Tint;
					Body = Palette.SecondaryText.Text.Foreground;
					break;
				case ELogLevel::Info:
					Marker = Palette.SuccessMark.Tint;
					Body = Palette.Label.Text.Foreground;
					break;
				case ELogLevel::Warn: Marker = Body = Palette.WarningMark.Tint; break;
				case ELogLevel::Fatal: Text.Text.Weight = 700; [[fallthrough]];
				case ELogLevel::Error: Marker = Body = Palette.ErrorMark.Tint; break;
				}
				Message->SetStyle(Text);
				if (LevelLabel)
				{
					Text.Text.Foreground = Marker;
					Text.Text.Weight = Level == ELogLevel::Fatal ? 900 : 600;
					LevelLabel->SetStyle(Text);
					const float Width = 56.f * Text.Text.FontSize / 13.f;
					SetSlot(LevelLabel, {.Limits = {Width, Width}}, {.Vertical = EMonaAlign::Start});
				}
			}
		};

		auto ConsoleRow(const FConsoleRecord& Record, const FConsoleSession& Session) -> std::shared_ptr<MWidget>
		{
			auto Row = std::make_shared<MTableRow>();
			if (Record.Type == EConsoleRecordType::Log) Row->SetToolTipText(FormatConsoleMetadata(Record.Log));
			auto Line = std::make_shared<MConsoleLine>();
			Line->Initialize(Record, Session);
			Row->SetContent(Line, {.Padding = {6, 0, 8, 0}});
			return Row;
		}
	}

	auto MConsole::Create(const std::shared_ptr<FConsoleSession>& Session) -> std::shared_ptr<MConsole>
	{
		auto View = std::make_shared<MConsole>();
		View->Construct(Session);
		Session->OnRecordsChanged.AddSP(View->shared_from_this(), &MConsole::RequestWidgetUpdate);
		View->List->SetOnScrolled([Weak = std::weak_ptr(View)](FMonaTableScrollMetrics Metrics) {
			if (auto Self = Weak.lock())
			{
				const bool AtEnd = Metrics.Offset >= Metrics.MaxOffset() - 2.f;
				if (!AtEnd || Self->Away) Self->Following = AtEnd;
				Self->Away = !AtEnd;
				Self->UpdateFollow();
			}
		});
		return View;
	}

	auto MConsole::Construct(const std::shared_ptr<FConsoleSession>& Session) -> void
	{
		Owner = Session;
		const auto Weak = Owner;
		auto Tools = std::make_shared<MEditorStrip>(&FMonaStyles::ToolBar);
		auto Search = MNew<MSearchBox>(MSearchBox::FArguments{}
			.SearchIcon(EditorIcon(EEditorIcon::Search))
			.ClearIcon(EditorIcon(EEditorIcon::Close))
			.InitialText(std::string(Session->GetFilter()))
			.HintText("Search logs")
			.OnTextChanged([Weak](std::string_view Text) {
				if (auto S = Weak.lock()) S->SetFilter(Text, S->GetMinimum());
			}));
		Search->GetInput()->SetName("Search logs");
		auto SearchSlot = std::make_shared<MSizeBox>();
		SearchSlot->SetConstraints({.Override = 420.f}, {});
		SearchSlot->SetContent(Search);
		Tools->AddChild(SearchSlot, {.Rule = EMonaSizeRule::StretchContent, .Grow = 0}, {.Padding = {8, 4, 6, 4}});

		std::vector<std::string> Levels;
		for (size_t I = 0; I < FConsoleRecordModel::LogLevelCount; ++I)
		{
			const auto Value = static_cast<ELogLevel>(I);
			Levels.emplace_back(std::string(LogLevelName(Value)) + (Value == ELogLevel::Fatal ? "" : "+"));
		}
		auto Level = MNew<MComboBox>(MComboBox::FArguments{}.Options(std::move(Levels))
			.Selection_Weak(Weak, [](auto& S) -> std::optional<size_t> {
				if (S.GetIssueFilter() != EConsoleIssue::None) return {};
				return size_t(S.GetMinimum());
			})
			.FallbackText_Weak(Weak, [](auto& S) { return S.GetIssueFilter() == EConsoleIssue::Warning ? "Warn" : "Error+"; })
			.OnSelect([Weak](size_t I) {
				if (auto S = Weak.lock())
				{
					S->SetIssueFilter(EConsoleIssue::None);
					S->SetFilter(S->GetFilter(), static_cast<ELogLevel>(I));
				}
			}));
		Level->SetFitOptions(true);
		Level->SetToolTipText("Show this log level and above");
		Tools->AddChild(Level, {.Limits = {.Min = 92.f}}, {.Padding = {0, 4, 6, 4}});
		auto Divider = [&] {
			Tools->AddChild(std::make_shared<MSeparator>(), {}, {.Padding = {2, 0, 2, 0}, .Vertical = EMonaAlign::Center});
		};
		Divider();
		auto IssueButton = [&](EConsoleIssue Issue, const char* Hint, EEditorIcon Icon, MIconButton::FTint Tint) {
			auto Button = MIconButton::Create(EditorIcon(Icon), Hint, [Weak, Issue] {
				if (auto S = Weak.lock())
					S->SetIssueFilter(S->GetIssueFilter() == Issue ? EConsoleIssue::None : Issue);
			}, Tint);
			Tools->AddChild(Button, {}, {.Padding = {2, 4, 2, 4}});
			return Button;
		};
		Warnings = IssueButton(EConsoleIssue::Warning, "Show only warnings", EEditorIcon::Warning, &FMonaStyles::WarningMark);
		Errors = IssueButton(EConsoleIssue::Error, "Show errors and fatal records", EEditorIcon::Error, &FMonaStyles::ErrorMark);
		Tools->AddChild(std::make_shared<MLeafWidget>(), {.Rule = EMonaSizeRule::StretchContent});

		const auto WeakView = std::weak_ptr(std::static_pointer_cast<MConsole>(shared_from_this()));
		Follow = MIconButton::Create(EditorIcon(EEditorIcon::Follow), "Follow new records",
			[WeakView] {
				if (auto View = WeakView.lock()) View->ToggleFollow();
			});
		Follow->SetChecked(TAttribute<bool>::CreateWeak(WeakView, [](auto& View) { return View.Following; }));
		Follow->SetCaption("Follow");
		Follow->SetName("Console follow");
		Tools->AddChild(Follow, {}, {.Padding = {2, 4, 6, 4}});
		Divider();
		Clear = MIconButton::Create(EditorIcon(EEditorIcon::Trash), "Clear console", [Weak] {
			if (auto S = Weak.lock()) S->Clear();
		});
		Tools->AddChild(Clear, {}, {.Padding = {2, 4, 0, 4}});
		AddChild(Tools);
		Empty = std::make_shared<MLabel>("No console records.", &FMonaStyles::Caption);
		AddChild(Empty, {}, {.Padding = {8, 6, 8, 0}});
		List = std::make_shared<MListView>(24.f, FMonaListItemsSource::Create({}),
			[Weak](FMonaListItemId Id, std::shared_ptr<MWidget>) -> std::shared_ptr<MWidget> {
				const auto S = Weak.lock();
				const auto* Record = S ? FindRecord(*S, Id.Value) : nullptr;
				if (!Record) return std::make_shared<MLabel>("");
				return ConsoleRow(*Record, *S);
			});
		List->EnableMeasuredRows();
		List->SetControlSpaceSelectionEnabled(false);
		List->SetSelectionMode(EMonaSelectionMode::Single);
		const auto Rows = std::weak_ptr(List);
		struct FDisplayOption
		{
			const char* Label;
			bool FConsoleSession::* Flag;
		};
		static constexpr FDisplayOption Options[] = {
			{"Show time", &FConsoleSession::bShowTime},
			{"Show source", &FConsoleSession::bShowSource},
			{"Wrap lines", &FConsoleSession::bWrapLines}
		};
		FMonaMenu Entries;
		Entries.push_back({"Copy row", {
			.Execute = [Weak, Rows] {
				auto S = Weak.lock();
				auto View = Rows.lock();
				if (!S || !View) return;
				for (auto Item : View->GetSelectedItems())
					if (auto* Record = FindRecord(*S, Item.Value)) Clipboard::Copy(FormatConsoleRecord(*Record));
			},
			.CanExecute = [Rows] { auto View = Rows.lock(); return View && !View->GetSelectedItems().empty(); }}});
		Entries.push_back({"Copy visible", {
			.Execute = [Weak] { if (auto S = Weak.lock()) Clipboard::Copy(S->CopyText()); },
			.CanExecute = [Weak] { auto S = Weak.lock(); return S && !S->GetVisible().empty(); }}});
		for (auto [Label, Field] : Options)
			Entries.push_back({Label, {
				.Execute = [Weak, Rows, Field] {
					auto S = Weak.lock();
					auto View = Rows.lock();
					if (!S || !View) return;
					auto& Flag = (*S).*Field;
					Flag = !Flag;
					View->RebuildList();
				},
				.IsChecked = [Weak, Field] { auto S = Weak.lock(); return S && (*S).*Field; }}});
		auto Actions = MMenuAnchor::CreateMenu("⋯", std::move(Entries));
		Actions->SetName("Console actions");
		Actions->SetToolTipText("Copy and display options");
		Tools->AddChild(Actions, {.Limits = {.Min = 28.f}}, {.Padding = {4, 4, 8, 4}});
		AddChild(MTableView::Create(List), FMonaBoxSize::Fill());
		auto Input = std::make_shared<MEditorStrip>(&FMonaStyles::ToolBar);
		Input->AddChild(std::make_shared<MEditorIcon>(EEditorIcon::Terminal),
			{}, {.Padding = {8, 0, 4, 0}, .Vertical = EMonaAlign::Center});
		Command = std::make_shared<MCommandLine>(Session);
		Command->SetName("ConsoleInput");
		Command->SetToolTipText("Enter to run, Tab to complete, Up and Down for history");
		auto Prompt = std::make_shared<MOverlay>();
		Prompt->AddChild(Command);
		auto CommandHint = std::make_shared<MEditorFieldHint>("Enter command…");
		CommandHint->SetCollapsed(TAttribute<bool>::CreateLambda([Field = Command] {
			return !Field->GetCurrentText().empty();
		}));
		Prompt->AddChild(CommandHint, 1, {.Padding = {.Left = 8}, .Vertical = EMonaAlign::Center});
		Input->AddChild(Prompt, FMonaBoxSize::Fill(), {.Padding = {0, 4, 8, 4}});
		Count = std::make_shared<MLabel>("", &FMonaStyles::Caption);
		Input->AddChild(Count, {}, {.Padding = {0, 0, 8, 0}, .Vertical = EMonaAlign::Center});
		AddChild(Input);
	}

	auto MConsole::FocusInput() -> void
	{
		Command->RequestFocus();
	}

	auto MConsole::ToggleFollow() -> void
	{
		Following = !Following;
		if (Following)
		{
			Away = false;
			const auto& Items = List->GetItemsSource()->GetItems();
			if (!Items.empty()) List->RequestScrollIntoView(Items.back());
		}
		UpdateFollow();
	}

	auto MConsole::UpdateChildrenAfterLayout() -> void
	{
		const bool Narrow = GetArrangedGeometry().GetLocalSize().x < 600;
		if (Compact == Narrow) return;
		Compact = Narrow;
		UpdateFollow();
	}

	auto MConsole::UpdateFollow() -> void
	{
		const auto& Items = List->GetItemsSource()->GetItems();
		if (Following && !Items.empty()) LastSeen = Items.back().Value;
		Follow->SetToolTipText(Away ? "Jump to latest and resume following" :
			Following ? "Pause following new records" : "Follow new records");
		if (!Away) return Follow->SetCaption("Follow", Compact);
		const auto Pending = Items.end() - std::ranges::upper_bound(Items, LastSeen, {}, &FMonaListItemId::Value);
		Follow->SetCaption(Pending ? std::format("{} new", Pending) : "Latest", Compact && !Pending);
	}

	auto MConsole::OnWidgetUpdate() -> void
	{
		const auto S = Owner.lock();
		if (!S) return;
		const auto Before = List->GetScrollMetrics();
		const auto Old = List->GetItemsSource();
		const auto Index = List->GetLineAtOffset(Before.Offset);
		const float Within = Before.Offset - List->GetLineOffset(Index);
		if (S->ReadVisible())
		{
			Following = true;
			Away = false;
		}
		const auto& Visible = S->GetVisible();
		const auto Issue = S->GetIssueFilter();
		Warnings->SetCount(S->GetWarningCount(), Issue == EConsoleIssue::Warning);
		Errors->SetCount(S->GetErrorCount(), Issue == EConsoleIssue::Error);
		Clear->SetEnabled(!S->GetRecords().empty());
		std::vector<FMonaListItemId> Items;
		Items.reserve(Visible.size());
		for (auto I : Visible) Items.push_back({S->GetRecords()[I].Id});
		List->RefreshItems(FMonaListItemsSource::Create(Items));
		const auto Total = S->GetRecords().size();
		Count->SetText(Items.size() == Total ? std::format("{} record{}", Total, Total == 1 ? "" : "s")
			: std::format("{} of {}", Items.size(), Total));
		Empty->SetText(S->GetRecords().empty() ? "No console records." : "No records match the current filters.");
		Empty->SetCollapsed(!Items.empty());
		if (Items.empty()) Away = false;
		UpdateFollow();
		if (Items.empty()) return;
		if (Following) List->RequestScrollIntoView(Items.back());
		else if (static_cast<size_t>(Index) < Old->GetItems().size())
		{
			const auto Next = List->GetItemsSource()->FindIndex(Old->GetItems()[Index]);
			List->SetScrollOffset(Next ? List->GetLineOffset(*Next) + Within : 0.f);
		}
	}
}
