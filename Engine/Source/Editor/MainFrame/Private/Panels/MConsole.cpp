#include "Panels/MConsole.h"
#include "Containers/ArrayView.h"
#include "Styling/MonaBrush.h"
#include "Styling/MonaTextStyle.h"
#include "Styling/MonaCoreStyle.h"
#include "Widgets/MListView.h"
#include "Panels/ConsoleToolAdapter.h"
#include "Panels/ConsoleToolArguments.h"
#include "EditorToolbar.h"
#include "Misc/Clipboard.h"
#include "Misc/StringHelper.h"
#include "Logging/Logger.h"
#include "Widgets/MComboBox.h"
#include "Widgets/MEditableText.h"
#include "Widgets/MLabel.h"
#include "Widgets/MSeparator.h"
#include "Widgets/MTableRow.h"
#include "Widgets/SMenuAnchor.h"
#include "Widgets/MSearchBox.h"
#include "Widgets/MTableView.h"

namespace Durin::MainFrame
{
	namespace
	{
		auto FormatTime(const FLogRecord& Record) -> std::array<char, 16>
		{
			const std::time_t Time = std::chrono::system_clock::to_time_t(Record.Timestamp);
			std::tm LocalTime{};
#ifdef _WIN32
			localtime_s(&LocalTime, &Time);
#else
			localtime_r(&Time, &LocalTime);
#endif
			std::array<char, 16> TimeText{};
			std::strftime(TimeText.data(), TimeText.size(), "%H:%M:%S", &LocalTime);
			return TimeText;
		}

		auto FormatConsoleMetadata(const FLogRecord& Record) -> std::string
		{
			auto Text = std::format("[{}][{}][{}]", FormatTime(Record).data(), LogLevelName(Record.Level), Record.Module);
			if (Record.ThreadId || !Record.ThreadName.empty())
				Text += std::format(" [thread {} {}]", Record.ThreadId, Record.ThreadName);
			if (!Record.File.empty()) Text += std::format(" [{}:{}]", Record.File, Record.Line);
			if (!Record.Function.empty()) Text += std::format(" [{}]", Record.Function);
			return Text;
		}

		auto FormatConsoleRecord(const FConsoleRecord& Record) -> std::string
		{
			if (Record.Type != EConsoleRecordType::Log) return Record.Text;
			return FormatConsoleMetadata(Record.Log) + " " + Record.Log.Message;
		}

		auto CommonPrefix(const std::vector<std::string>& Values) -> std::string
		{
			std::string Prefix = Values.front();
			for (size_t Index = 1; Index < Values.size(); ++Index)
			{
				size_t Length = 0;
				while (Length < Prefix.size() && Length < Values[Index].size()
					&& StringUtils::ToLowerAscii(Prefix[Length])
						== StringUtils::ToLowerAscii(Values[Index][Length]))
					++Length;
				Prefix.resize(Length);
			}
			return Prefix;
		}
	}

	class MConsole::MCommandLine final : public MEditableText
	{
	public:
		struct FArguments { std::weak_ptr<MConsole> View; };
		auto Construct(FArguments Args) -> void
		{
			MEditableText::Construct({});
			Owner = std::move(Args.View);
			SetKeepDraftOnFocusLoss(true);
		}

	private:
		std::weak_ptr<MConsole> Owner;
		std::deque<std::string> Recall;
		size_t RecallDepth = 0;

		auto Submit() -> void
		{
			auto View = Owner.lock();
			if (!View) return;
			auto Output = View->History.lock();
			auto Tools = View->ToolAdapter.lock();
			if (!Output || !Tools) return;

			// Dispatch can move focus or reopen the Console.
			std::string Line(GetCurrentText());
			ReplaceDraft({});
			RecallDepth = 0;
			if (Line.find_first_not_of(" \t\r\n") == std::string::npos) return;
			const bool Retain = Line.size() <= MaxConsoleToolTextBytes;
			if (Retain) Output->AddText(EConsoleRecordType::Command, std::format("> {}", Line));
			Output->AddResult(Tools->Execute(Line));
			if (!Retain) return;
			if (Recall.empty() || Recall.front() != Line) Recall.push_front(std::move(Line));
			if (Recall.size() > 100) Recall.pop_back();
			View->JumpToLatest();
		}

		auto Complete() -> void
		{
			const auto Input = GetCurrentText();
			if (Input.find_first_of(" \t") != std::string_view::npos) return;
			auto View = Owner.lock();
			if (!View) return;
			auto Tools = View->ToolAdapter.lock();
			if (!Tools) return;
			const auto Matches = Tools->FindCompletions(Input);
			if (Matches.empty()) return;
			if (Matches.size() == 1) return ReplaceDraft(Matches.front() + " ");

			if (auto Output = View->History.lock())
			{
				std::string Text = "Matches:";
				for (const auto& Match : Matches) Text += " " + Match;
				Output->AddText(EConsoleRecordType::Result, Text);
				View->JumpToLatest();
			}
			auto Prefix = CommonPrefix(Matches);
			if (Prefix != Input) ReplaceDraft(std::move(Prefix));
		}

		auto OnKeyDown(const FMonaGeometry& Geometry, const FMonaKeyEvent& Event) -> FMonaReply override
		{
			if (Event.IsCancel() && !HasCapture()) return FMonaReply::Unhandled();
			if (Event.IsSubmit())
			{
				if (!Event.bRepeat) Submit();
				return FMonaReply::Handled().ReleaseMouseCapture();
			}
			if (Event.Mods == EKeyModFlags::None)
			{
				switch (Event.Key)
				{
				case EKey::Tab:
					if (GetCurrentText().empty()) return FMonaReply::Unhandled();
					Complete();
					return FMonaReply::Handled();
				case EKey::Up:
					if (RecallDepth < Recall.size()) ReplaceDraft(Recall[RecallDepth++]);
					return FMonaReply::Handled();
				case EKey::Down:
					if (RecallDepth)
					{
						--RecallDepth;
						ReplaceDraft(RecallDepth ? Recall[RecallDepth - 1] : std::string{});
					}
					return FMonaReply::Handled();
				default: break;
				}
			}
			return MEditableText::OnKeyDown(Geometry, Event);
		}
	};

	namespace
	{
		auto FindRecord(const FConsoleHistory& History, uint64 Id) -> const FConsoleRecord*
		{
			const auto& Records = History.GetRecords();
			const auto It = std::ranges::lower_bound(Records, Id, {}, &FConsoleRecord::Id);
			return It != Records.end() && It->Id == Id ? &*It : nullptr;
		}

		class MConsoleLine final : public MHorizontalBox
		{
		public:
			struct FArguments { const FConsoleRecord& Record; const FConsoleDisplayOptions& Display; };
			auto Construct(FArguments Args) -> void
			{
				const auto& [Record, Display] = Args;
				const bool Log = Record.Type == EConsoleRecordType::Log;
				if (Log)
				{
					const auto& Entry = Record.Log;
					Level = Entry.Level;
					if (Display.bShowTime)
					{
						Time = MNew<MLabel>({.Text = FormatTime(Entry).data()});
						AddSlot({.Content = Time, .Layout = {.Padding = {0, 0, 6, 0}, .Vertical = EMonaAlign::Start}});
					}
					LevelLabel = MNew<MLabel>({.Text = LogLevelName(Level)});
					AddSlot({.Content = LevelLabel});
					if (Display.bShowSource && !Entry.Module.empty())
					{
						auto Label = MNew<MEllipsisLabel>({.Text = std::format("[{}]", Entry.Module)});
						Label->SetMiddleEllipsis(true);
						Source = Label;
						AddSlot({.Content = Source, .Placement = {.Limits = {.Max = 144}}, .Layout = {.Padding = {2, 0, 4, 0}, .Vertical = EMonaAlign::Start}});
					}
				}
				else if (Record.Type == EConsoleRecordType::Error) Level = ELogLevel::Error;
				else if (Record.Type == EConsoleRecordType::Warning) Level = ELogLevel::Warn;

				const auto& Text = Log ? Record.Log.Message : Record.Text;
				if (Display.bWrapLines) Message = MNew<MWrappedLabel>({.Text = Text});
				else Message = MNew<MEllipsisLabel>({.Text = Text});
				AddSlot({.Content = Message, .Placement = FMonaBoxSize::Fill(), .Layout = {.Vertical = EMonaAlign::Start}});
				OnStyleChanged();
			}

		private:
			ELogLevel Level = ELogLevel::Info;
			std::shared_ptr<MLabel> Time, LevelLabel, Source, Message;

			auto OnStyleChanged() -> void override
			{
				const auto& Palette = MonaCoreStyle::Resolve(GetStyleSet());
				const auto& SecondaryTextStyle = Palette.GetWidgetStyle<FMonaLabelStyle>("SecondaryText");
				// Keep the same metrics for every column, including wrapped continuations.
				auto Text = SecondaryTextStyle;
				Text.Text.Foreground = Palette.GetWidgetStyle<FMonaLabelStyle>("Caption").Text.Foreground;
				if (Time) Time->SetStyle(Text);
				if (Source) Source->SetStyle(Text);
				uint32 Marker = Text.Text.Foreground;
				auto& Body = Text.Text.Foreground;
				switch (Level)
				{
				case ELogLevel::Trace: break;
				case ELogLevel::Debug:
					Marker = Palette.GetWidgetStyle<FMonaBrush>("InfoMark").Tint;
					Body = SecondaryTextStyle.Text.Foreground;
					break;
				case ELogLevel::Info:
					Marker = Palette.GetWidgetStyle<FMonaBrush>("SuccessMark").Tint;
					Body = Palette.GetWidgetStyle<FMonaLabelStyle>("Label").Text.Foreground;
					break;
				case ELogLevel::Warn: Marker = Body = Palette.GetWidgetStyle<FMonaBrush>("WarningMark").Tint; break;
				case ELogLevel::Fatal: Text.Text.Weight = 700; [[fallthrough]];
				case ELogLevel::Error: Marker = Body = Palette.GetWidgetStyle<FMonaBrush>("ErrorMark").Tint; break;
				}
				Message->SetStyle(Text);
				if (LevelLabel)
				{
					Text.Text.Foreground = Marker;
					Text.Text.Weight = Level == ELogLevel::Fatal ? 900 : 600;
					LevelLabel->SetStyle(Text);
					const float Width = 56.f * Text.Text.FontSize / 13.f;
					SetSlot({.Content = LevelLabel, .Placement = {.Limits = {Width, Width}}, .Layout = {.Vertical = EMonaAlign::Start}});
				}
			}
		};

		auto ConsoleRow(const FConsoleRecord& Record, const FConsoleDisplayOptions& Display) -> std::shared_ptr<MTableRow>
		{
			auto Row = MNew<MTableRow>({});
			if (Record.Type == EConsoleRecordType::Log) Row->SetToolTipText(FormatConsoleMetadata(Record.Log));
			auto Line = MNew<MConsoleLine>({Record, Display});
			Row->SetContent(Line, {.Padding = {6, 0, 8, 0}});
			return Row;
		}
	}

	auto MConsole::Construct(FArguments Args) -> void
	{
		History = Args.History;
		ToolAdapter = Args.Tools;
		const auto Weak = History;
		const auto WeakView = std::weak_ptr(std::static_pointer_cast<MConsole>(shared_from_this()));
		auto Tools = MNew<MEditorStrip>({.Role = "ToolBar"});
		auto Search = MNew<MSearchBox>(MSearchBox::FArguments{}
			.SearchIcon(EditorIcon(EEditorIcon::Search))
			.ClearIcon(EditorIcon(EEditorIcon::Close))
			.HintText("Search logs")
			.OnTextChanged([WeakView](std::string_view) {
				if (auto View = WeakView.lock()) View->RequestWidgetUpdate();
			}));
		SearchInput = Search->GetInput();
		SearchInput->SetName("Search logs");
		SearchInput->SetKeepDraftOnFocusLoss(true);
		auto SearchSlot = MNew<MSizeBox>({.Width = {.Override = 420}, .Content = Search});
		Tools->AddSlot({.Content = SearchSlot, .Placement = {.Rule = EMonaSizeRule::StretchContent, .Grow = 0}, .Layout = {.Padding = {8, 4, 6, 4}}});

		std::vector<std::string> Levels;
		for (size_t I = 0; I <= static_cast<size_t>(ELogLevel::Fatal); ++I)
		{
			const auto Value = static_cast<ELogLevel>(I);
			Levels.emplace_back(std::string(LogLevelName(Value)) + (Value == ELogLevel::Fatal ? "" : "+"));
		}
		auto Level = MNew<MComboBox>(MComboBox::FArguments{}.Options(std::move(Levels))
			.Selection_Weak(WeakView, [](auto& View) -> std::optional<size_t> {
				if (View.IssueFilter != EConsoleIssue::None) return {};
				return size_t(View.Minimum);
			})
			.FallbackText_Weak(WeakView, [](auto& View) { return View.IssueFilter == EConsoleIssue::Warning ? "Warn" : "Error+"; })
			.OnSelect([WeakView](size_t I) {
				if (auto View = WeakView.lock())
				{
					View->IssueFilter = EConsoleIssue::None;
					View->Minimum = static_cast<ELogLevel>(I);
					View->RequestWidgetUpdate();
				}
			}));
		Level->SetFitOptions(true);
		Level->SetToolTipText("Show this log level and above");
		Tools->AddSlot({.Content = Level, .Placement = {.Limits = {.Min = 92}}, .Layout = {.Padding = {0, 4, 6, 4}}});
		auto Divider = [&] {
			Tools->AddSlot({.Content = MNew<MSeparator>({}), .Layout = {.Padding = {2, 0, 2, 0}, .Vertical = EMonaAlign::Center}});
		};
		Divider();
		auto IssueButton = [&](EConsoleIssue Issue, const char* Hint, EEditorIcon Icon, FName Tint) {
			auto Button = MNew<MIconButton>({.Icon = EditorIcon(Icon), .Name = Hint, .OnClick = [WeakView, Issue] {
				if (auto View = WeakView.lock())
				{
					View->IssueFilter = View->IssueFilter == Issue ? EConsoleIssue::None : Issue;
					View->RequestWidgetUpdate();
				}
			}, .Tint = Tint});
			Tools->AddSlot({.Content = Button, .Layout = {.Padding = {2, 4, 2, 4}}});
			return Button;
		};
		Warnings = IssueButton(EConsoleIssue::Warning, "Show only warnings", EEditorIcon::Warning, "WarningMark");
		Errors = IssueButton(EConsoleIssue::Error, "Show errors and fatal records", EEditorIcon::Error, "ErrorMark");
		Tools->AddSlot({.Content = std::make_shared<MLeafWidget>(), .Placement = {.Rule = EMonaSizeRule::StretchContent}});

		Follow = MNew<MIconButton>({.Icon = EditorIcon(EEditorIcon::Follow), .Name = "Follow new records",
			.OnClick = [WeakView] {
				if (auto View = WeakView.lock()) View->ToggleFollow();
			}});
		Follow->SetChecked(TAttribute<bool>::CreateWeak(WeakView, [](auto& View) { return View.Following; }));
		Follow->SetCaption("Follow");
		Follow->SetName("Console follow");
		Tools->AddSlot({.Content = Follow, .Layout = {.Padding = {2, 4, 6, 4}}});
		Divider();
		Clear = MNew<MIconButton>({.Icon = EditorIcon(EEditorIcon::Trash), .Name = "Clear console", .OnClick = [Weak] {
			if (auto S = Weak.lock()) S->Clear();
		}});
		Tools->AddSlot({.Content = Clear, .Layout = {.Padding = {2, 4, 0, 4}}});
		AddSlot({.Content = Tools});
		Empty = MNew<MLabel>({.Text = "No console records.", .Role = "Caption"});
		AddSlot({.Content = Empty, .Layout = {.Padding = {8, 6, 8, 0}}});
		TMonaItemsSource<uint64> Source(&VisibleRecords, [](TConstArrayView<uint64> Items, uint64 Id) -> std::optional<int32> {
			const auto It = std::ranges::lower_bound(Items, Id);
			if (It == Items.end() || *It != Id) return {};
			return static_cast<int32>(It - Items.begin());
		});
		List = MNew<MListView<uint64>>({.ItemHeight = 24, .ListItemsSource = std::move(Source), .OnGenerateRow =
			[Output = Args.History, WeakView](uint64 Id, const std::shared_ptr<MTableViewBase>&) {
				const auto* Record = FindRecord(*Output, Id);
				auto View = WeakView.lock();
				require(Record && View);
				return ConsoleRow(*Record, View->Display);
			}});
		List->EnableMeasuredRows();
		List->SetControlSpaceSelectionEnabled(false);
		List->SetSelectionMode(EMonaSelectionMode::Single);
		const auto Rows = std::weak_ptr(List);
		struct FDisplayOption
		{
			const char* Label;
			bool FConsoleDisplayOptions::* Flag;
		};
		static constexpr FDisplayOption Options[] = {
			{"Show time", &FConsoleDisplayOptions::bShowTime},
			{"Show source", &FConsoleDisplayOptions::bShowSource},
			{"Wrap lines", &FConsoleDisplayOptions::bWrapLines}
		};
		FMenuEntries Entries;
		Entries.push_back({"Copy row", {
			.Execute = [Weak, Rows] {
				auto S = Weak.lock();
				auto View = Rows.lock();
				if (!S || !View) return;
				for (auto Item : View->GetSelectedItems())
					if (auto* Record = FindRecord(*S, Item)) Clipboard::Copy(FormatConsoleRecord(*Record));
			},
			.CanExecute = [Rows] { auto View = Rows.lock(); return View && !View->GetSelectedItems().empty(); }}});
		Entries.push_back({"Copy visible", {
			.Execute = [WeakView] { if (auto View = WeakView.lock()) Clipboard::Copy(View->CopyText()); },
			.CanExecute = [Rows] { auto View = Rows.lock(); return View && View->ItemCount() > 0; }}});
		for (auto [Label, Field] : Options)
			Entries.push_back({Label, {
				.Execute = [WeakView, Field] {
					if (auto View = WeakView.lock())
					{
						auto& Flag = View->Display.*Field;
						Flag = !Flag;
						View->List->RebuildList();
					}
				},
				.IsChecked = [WeakView, Field] { auto View = WeakView.lock(); return View && View->Display.*Field; }}});
		auto Actions = MNew<SMenuAnchor>({.Caption = "⋯", .Entries = std::move(Entries)});
		Actions->SetName("Console actions");
		Actions->SetToolTipText("Copy and display options");
		Tools->AddSlot({.Content = Actions, .Placement = {.Limits = {.Min = 28}}, .Layout = {.Padding = {4, 4, 8, 4}}});
		AddSlot({.Content = MNew<MTableView>({.Body = List}), .Placement = FMonaBoxSize::Fill()});
		auto Input = MNew<MEditorStrip>({.Role = "ToolBar"});
		Input->AddSlot({.Content = MNew<MEditorIcon>({.Icon = EEditorIcon::Terminal}), .Layout = {.Padding = {8, 0, 4, 0}, .Vertical = EMonaAlign::Center}});
		Command = MNew<MCommandLine>({WeakView});
		Command->SetName("ConsoleInput");
		Command->SetToolTipText("Enter to run, Tab to complete, Up and Down for history");
		auto Prompt = MNew<MOverlay>({});
		Prompt->AddSlot({.Content = Command});
		auto CommandHint = MNew<MEditorFieldHint>({.Text = "Enter command…"});
		CommandHint->SetCollapsed(TAttribute<bool>::CreateLambda([Field = Command] {
			return !Field->GetCurrentText().empty();
		}));
		Prompt->AddSlot({.Content = CommandHint, .Placement = 1, .Layout = {.Padding = {.Left = 8}, .Vertical = EMonaAlign::Center}});
		Input->AddSlot({.Content = Prompt, .Placement = FMonaBoxSize::Fill(), .Layout = {.Padding = {0, 4, 8, 4}}});
		Count = MNew<MLabel>({.Text = "", .Role = "Caption"});
		Input->AddSlot({.Content = Count, .Layout = {.Padding = {0, 0, 8, 0}, .Vertical = EMonaAlign::Center}});
		AddSlot({.Content = Input});
		Args.History->OnChanged.AddSP(WeakView, &MConsole::OnHistoryChanged);
		List->SetOnScrolled([WeakView](FMonaTableScrollMetrics Metrics) {
			if (auto Self = WeakView.lock())
			{
				const bool AtEnd = Metrics.Offset >= Metrics.MaxOffset() - 2.f;
				if (!AtEnd || Self->Away) Self->Following = AtEnd;
				Self->Away = !AtEnd;
				Self->UpdateFollow();
			}
		});
	}

	auto MConsole::FocusInput() -> void
	{
		Command->RequestFocus();
	}

	auto MConsole::JumpToLatest() -> void
	{
		Following = true;
		Away = false;
		RequestWidgetUpdate();
	}

	auto MConsole::BuildVisibleItems(const std::deque<FConsoleRecord>& Records) -> std::vector<uint64>
	{
		using StringUtils::ContainsInsensitive;
		std::vector<uint64> Items;
		Items.reserve(Records.size());
		size_t WarningCount = 0, ErrorCount = 0;
		const auto Search = SearchInput->GetCurrentText();
		for (const auto& Record : Records)
		{
			const bool IsLog = Record.Type == EConsoleRecordType::Log;
			if (!Search.empty())
			{
				const bool Matches = IsLog
					? ContainsInsensitive(Record.Log.Module, Search) || ContainsInsensitive(Record.Log.Message, Search)
					: ContainsInsensitive(Record.Text, Search);
				if (!Matches) continue;
			}

			const auto Issue = Record.Issue();
			WarningCount += Issue == EConsoleIssue::Warning;
			ErrorCount += Issue == EConsoleIssue::Error;
			if (IssueFilter == EConsoleIssue::None ? IsLog && Record.Log.Level < Minimum : Issue != IssueFilter) continue;
			Items.push_back(Record.Id);
		}
		Warnings->SetCount(WarningCount, IssueFilter == EConsoleIssue::Warning);
		Errors->SetCount(ErrorCount, IssueFilter == EConsoleIssue::Error);
		return Items;
	}

	auto MConsole::CopyText() const -> std::string
	{
		std::string Text;
		if (auto Output = History.lock())
		{
			for (auto Item : List->GetItems())
				if (const auto* Row = FindRecord(*Output, Item))
					Text += FormatConsoleRecord(*Row) + '\n';
		}
		return Text;
	}

	auto MConsole::ToggleFollow() -> void
	{
		Following = !Following;
		if (Following)
		{
			Away = false;
			const auto& Items = VisibleRecords;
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
		const auto& Items = VisibleRecords;
		if (Following && !Items.empty()) LastSeen = Items.back();
		Follow->SetToolTipText(Away ? "Jump to latest and resume following" :
			Following ? "Pause following new records" : "Follow new records");
		if (!Away) return Follow->SetCaption("Follow", Compact);
		const auto Pending = Items.end() - std::ranges::upper_bound(Items, LastSeen);
		Follow->SetCaption(Pending ? std::format("{} new", Pending) : "Latest", Compact && !Pending);
	}

	auto MConsole::OnHistoryChanged() -> void
	{
		// Input can realize rows before the next filtered projection.
		const auto& Records = History.lock()->GetRecords();
		if (!VisibleRecords.empty() && (Records.empty() || VisibleRecords.front() < Records.front().Id))
		{
			const auto End = Records.empty() ? VisibleRecords.end() : std::ranges::lower_bound(VisibleRecords, Records.front().Id);
			VisibleRecords.erase(VisibleRecords.begin(), End);
			List->RequestListRefresh();
		}
		RequestWidgetUpdate();
	}

	auto MConsole::OnWidgetUpdate() -> void
	{
		const auto S = History.lock();
		if (!S) return;
		const auto Anchor = List->CaptureScrollAnchor();
		S->MarkRead();
		const auto& Records = S->GetRecords();
		Clear->SetEnabled(!Records.empty());
		VisibleRecords = BuildVisibleItems(Records);
		const auto& Items = VisibleRecords;
		const auto Total = Records.size();
		Count->SetText(Items.size() == Total ? std::format("{} record{}", Total, Total == 1 ? "" : "s")
			: std::format("{} of {}", Items.size(), Total));
		Empty->SetText(Records.empty() ? "No console records." : "No records match the current filters.");
		Empty->SetCollapsed(!Items.empty());
		if (Items.empty()) Away = false;
		List->SetOnItemsProjected([Weak = std::weak_ptr(List), Anchor, FollowLast = Following] {
			auto View = Weak.lock();
			if (!View || !View->ItemCount()) return;
			if (FollowLast) View->ScrollToRow(View->ItemCount() - 1);
			else View->RestoreScrollAnchor(Anchor);
		});
		List->RequestListRefresh();
		UpdateFollow();
	}
}
