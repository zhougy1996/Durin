#include "Asset/Redirector.h"
#include "Asset/Load.h"
#include "DObject/Package.h"
#include "Panels/ConsoleSession.h"
#include "Panels/ConsoleToolAdapter.h"

#include "AssetRegistry/Catalog.h"
#include "AssetTools/IAssetTools.h"
#include "Editor/EditorEngine.h"

#include "Misc/StringHelper.h"

namespace Durin::MainFrame
{
	struct FConsoleSessionState
	{
		std::atomic<bool> bClearRequested = false;
		FConsoleRecordModel Records;
	};

	static constexpr size_t MaxCommandHistory = 100;
	constexpr auto AccumulateConsoleUnreadImportantRecord(
		uint32 CurrentCount, ELogLevel Level) -> uint32
	{
		if (Level < ELogLevel::Warn) return CurrentCount;
		return CurrentCount >= 999 ? 999 : CurrentCount + 1;
	}

	auto LevelName(ELogLevel Level) -> const char*
	{
		switch (Level)
		{
		case ELogLevel::Trace: return "Trace";
		case ELogLevel::Debug: return "Debug";
		case ELogLevel::Info: return "Info";
		case ELogLevel::Warn: return "Warn";
		case ELogLevel::Error: return "Error";
		case ELogLevel::Fatal: return "Fatal";
		default: return "Unknown";
		}
	}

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
		auto Text = std::format("[{}][{}][{}]", FormatTime(Record).data(), LevelName(Record.Level), Record.GetCategory());
		if (!Record.CategoryOverride.empty() && Record.Module != Record.CategoryOverride && !Record.Module.empty())
			Text += std::format(" [module {}]", Record.Module);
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

	static auto CommonPrefix(const std::vector<std::string>& Values) -> std::string
	{
		if (Values.empty()) return {};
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
	FConsoleSession::FConsoleSession(DEditorEngine& Editor)
		: Host(Editor), ToolAdapter(std::make_unique<FConsoleToolAdapter>(Editor)), State(std::make_shared<FConsoleSessionState>())
	{
		const std::weak_ptr<FConsoleSessionState> WeakState = State;
		ClearCommandHandle = FConsoleCommandRegistry::Get().RegisterCommand({"clear", "Clears the editor console.", "clear", [WeakState](std::span<const std::string> Args) {
																				 if (!Args.empty()) return FConsoleCommandResult::Failure("Usage: clear");
																				 if (const auto SharedState = WeakState.lock())
																				 {
																					 SharedState->bClearRequested.store(true, std::memory_order_release);
																				 }
																				 return FConsoleCommandResult::Success();
											 }});
		AssetFixUpCommandHandle = FConsoleCommandRegistry::Get().RegisterCommand({
			"asset.fixup_redirectors",
			"Fixes every project redirector without source-control automation.",
			"asset.fixup_redirectors [rewrite-only|rewrite-and-delete]",
			[](std::span<const std::string> Args) {
				if (Args.size() > 1 || (!Args.empty() && Args[0] != "rewrite-only"
					&& Args[0] != "rewrite-and-delete"))
					return FConsoleCommandResult::Failure(
						"Usage: asset.fixup_redirectors [rewrite-only|rewrite-and-delete]");
				if (!GEditor)
					return FConsoleCommandResult::Failure(
						"The editor transactor is unavailable.");
				std::vector<FPackagePath> Redirectors;
				for (const auto& [Path, Data] : CaptureAssetCatalogSnapshot().Assets)
					if ((!Data.TopLevelAssets.empty() && std::ranges::any_of(Data.TopLevelAssets, &FAssetData::IsRedirector)))
						Redirectors.push_back(Path);
				std::ranges::sort(Redirectors,
					[](const FPackagePath& Left, const FPackagePath& Right) {
						return Left.GetView() < Right.GetView();
					});
				const bool bDelete = Args.empty() || Args[0] == "rewrite-and-delete";
				std::string ResultError;
				FFeedbackContext ResultFeedback({}, [&](ELogLevel Level, std::string_view Message) {
					if (Level >= ELogLevel::Error)
					{
						if (!ResultError.empty()) ResultError += "\n";
						ResultError += Message;
					}
				});
				FScopedFeedbackContext Scope(ResultFeedback);
				std::vector<DAssetRedirector*> Objects;
				for (const auto& Path : Redirectors) if (auto* Package = LoadPackage(Path))
					for (auto* Asset : Package->GetTopLevelAssets()) if (auto* Alias = Cast<DAssetRedirector>(Asset)) Objects.push_back(Alias);
				IAssetTools::Get().FixupReferencers(Objects, true, bDelete ? ERedirectFixupMode::DeleteFixedUpRedirectors : ERedirectFixupMode::LeaveFixedUpRedirectors);
				return FConsoleCommandResult::Success("Redirector fix-up request handled; diagnostics report any backend failures.");
			}});
	}

	FConsoleSession::~FConsoleSession()
	{
		FConsoleCommandRegistry::Get().UnregisterCommand(AssetFixUpCommandHandle);
		FConsoleCommandRegistry::Get().UnregisterCommand(ClearCommandHandle);
		State.reset();
	}

	auto FConsoleSession::Tick(float) noexcept -> void
	{
		for (auto& Result : ToolAdapter->Poll())
		{
			State->Records.AddText(Result.bSuccess ? EConsoleRecordType::Result : EConsoleRecordType::Error, std::move(Result.Message));
			MarkRecordsChanged();
		}
		PollLogRecords();
	}

	auto FConsoleSession::PollLogRecords() -> void
	{
		ApplyPendingRequests();
		bool bChanged = false;
		FLogReadResult Read = FLogger::Get().ReadRecords(NextLogSequence);
		// Being exactly one past the newest sequence means the reader is caught up, not that the logger restarted.
		if (Read.NewestAvailableSequence != 0 && NextLogSequence > 1 && Read.NewestAvailableSequence < NextLogSequence - 1)
		{
			State->Records.Clear();
			NextLogSequence = 1;
			EvictedLogRecordCount = 0;
			Read = FLogger::Get().ReadRecords(NextLogSequence);
			bChanged = true;
		}
		if (Read.EvictedRecordCount > 0)
		{
			EvictedLogRecordCount += Read.EvictedRecordCount;
			bChanged = true;
		}
		for (FLogRecord& Log : Read.Records)
		{
			UnreadImportantRecordCount = AccumulateConsoleUnreadImportantRecord(
				UnreadImportantRecordCount, Log.Level);
			State->Records.AddLog(std::move(Log));
			bChanged = true;
		}
		if (EvictedLogRecordCount > 0 && bChanged)
		{
			// Keep the diagnostic visible after a full retained-history batch fills the model.
			State->Records.SetHistoryGap(EvictedLogRecordCount);
		}
		NextLogSequence = Read.NextSequence;
		if (bChanged) MarkRecordsChanged();
	}

	auto FConsoleSession::ApplyPendingRequests() -> void
	{
		if (State->bClearRequested.exchange(false, std::memory_order_acq_rel)) ClearRecords();
	}

	auto FConsoleSession::MarkRecordsChanged() -> void
	{
		bVisibleRecordsDirty = true;
		OnRecordsChanged.Broadcast();
	}

	auto FConsoleSession::RefreshVisibleRecords() -> void
	{
		if (!bVisibleRecordsDirty) return;
		VisibleRecordIndices.clear();
		const std::deque<FConsoleRecord>& Records = State->Records.GetRecords();
		VisibleRecordIndices.reserve(Records.size());
		Warnings = Errors = 0;
		// Counts and shortcuts follow the search, independent of the saved minimum.
		for (size_t Index = 0; Index < Records.size(); ++Index)
		{
			const auto& Record = Records[Index];
			if (!Record.Matches(ELogLevel::Trace, GetFilter())) continue;
			const auto Issue = Record.Issue();
			Warnings += Issue == EConsoleIssue::Warning;
			Errors += Issue == EConsoleIssue::Error;
			const bool PassesLevel = Record.Type != EConsoleRecordType::Log || Record.Log.Level >= MinimumLogLevel;
			if (IssueFilter == EConsoleIssue::None ? PassesLevel : Issue == IssueFilter)
				VisibleRecordIndices.push_back(Index);
		}
		bVisibleRecordsDirty = false;
	}

	auto FConsoleSession::ExecuteCommand(std::string CommandLine) -> void
	{
		if (CommandLine.find_first_not_of(" \t\r\n") == std::string::npos) return;
		State->Records.AddText(EConsoleRecordType::Command, "> " + CommandLine);
		if (History.empty() || History.back() != CommandLine) History.push_back(CommandLine);
		if (History.size() > MaxCommandHistory) History.erase(History.begin());
		HistoryPosition = -1;
		const FConsoleCommandResult Result = ToolAdapter->Execute(CommandLine);
		ApplyPendingRequests();
		if (!Result.Message.empty()) State->Records.AddText(Result.bSuccess ? EConsoleRecordType::Result : EConsoleRecordType::Error, Result.Message);
		bScrollToLatest = true;
		MarkRecordsChanged();
	}

	auto FConsoleSession::Clear() -> void
	{
		State->bClearRequested.store(false, std::memory_order_release);
		ClearRecords();
	}

	auto FConsoleSession::ClearRecords() -> void
	{
		State->Records.Clear();
		EvictedLogRecordCount = 0;
		MarkRecordsChanged();
		UnreadImportantRecordCount = 0;
	}

	auto FConsoleSession::GetRecords() const -> const std::deque<FConsoleRecord>&
	{
		return State->Records.GetRecords();
	}

	auto FConsoleSession::Recall(bool Older) -> std::optional<std::string>
	{
		const int PreviousPosition = HistoryPosition;
		if (Older)
		{
			if (HistoryPosition == -1 && !History.empty())
				HistoryPosition = static_cast<int>(History.size()) - 1;
			else if (HistoryPosition > 0)
				--HistoryPosition;
		}
		else if (HistoryPosition != -1)
		{
			if (++HistoryPosition >= static_cast<int>(History.size())) HistoryPosition = -1;
		}
		if (PreviousPosition == HistoryPosition) return {};
		return HistoryPosition >= 0 ? History[HistoryPosition] : "";
	}

	auto FConsoleSession::Complete(std::string_view Input) -> std::string
	{
		const size_t Space = Input.find_first_of(" \t");
		if (Space != std::string_view::npos) return {};
		const std::vector<std::string> Matches = ToolAdapter->FindCompletions(Input);
		if (Matches.empty()) return {};
		const std::string Completion = Matches.size() == 1 ? Matches.front() + " " : CommonPrefix(Matches);
		if (Matches.size() > 1)
		{
			std::string Text = "Matches:";
			for (const std::string& Match : Matches)
				Text += " " + Match;
			State->Records.AddText(EConsoleRecordType::Result, std::move(Text));
			bScrollToLatest = true;
			MarkRecordsChanged();
		}
		return Completion.size() > Input.size() ? Completion.substr(Input.size()) : "";
	}

	static auto FitInput(std::string_view Text, size_t Limit) -> std::string_view
	{
		if (Text.size() <= Limit) return Text;
		while (Limit && (static_cast<uint8>(Text[Limit]) & 0xc0) == 0x80) --Limit;
		return Text.substr(0, Limit);
	}

	auto FConsoleSession::SetCommand(std::string_view Text) -> void
	{
		Text = FitInput(Text, CommandText.size() - 1);
		if (!Text.empty()) std::memmove(CommandText.data(), Text.data(), Text.size());
		CommandText[Text.size()] = 0;
	}

	auto FConsoleSession::SetIssueFilter(EConsoleIssue Value) -> void
	{
		if (IssueFilter == Value) return;
		IssueFilter = Value;
		MarkRecordsChanged();
	}

	auto FConsoleSession::SetFilter(std::string_view Text, ELogLevel Minimum) -> void
	{
		Text = FitInput(Text, SearchText.size() - 1);
		if (GetFilter() == Text && MinimumLogLevel == Minimum) return;
		if (!Text.empty()) std::memmove(SearchText.data(), Text.data(), Text.size());
		SearchText[Text.size()] = 0;
		MinimumLogLevel = Minimum;
		MarkRecordsChanged();
	}

	auto FConsoleSession::ReadVisible() -> bool
	{
		UnreadImportantRecordCount = 0;
		return std::exchange(bScrollToLatest, false);
	}

	auto FConsoleSession::CopyText() -> std::string
	{
		std::string ClipboardText;
		const auto& Records = GetRecords();
		for (const auto Index : GetVisible())
		{
			ClipboardText += FormatConsoleRecord(Records[Index]);
			ClipboardText.push_back('\n');
		}
		return ClipboardText;
	}
}
