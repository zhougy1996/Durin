#pragma once

#include "Panels/ConsoleRecordModel.h"
#include "TickableEditorObject.h"
#include "Delegates/Delegate.h"
#include "Console/ConsoleCommand.h"

namespace Durin { class DEditorEngine; }

namespace Durin::MainFrame
{
	struct FConsoleSessionState;
	class FConsoleToolAdapter;
	auto LevelName(ELogLevel Level) -> const char*;
	auto FormatTime(const FLogRecord& Record) -> std::array<char, 16>;
	auto FormatConsoleMetadata(const FLogRecord& Record) -> std::string;
	auto FormatConsoleRecord(const FConsoleRecord& Record) -> std::string;

	// One log consumer for the editor session, including while the Console is hidden.
	class FConsoleSession final : public FTickableEditorObject
	{
	public:
		explicit FConsoleSession(DEditorEngine& Editor);
		~FConsoleSession() override;
		auto GetTickableEditor() const -> DEditorEngine* override { return &Host; }
		auto Tick(float DeltaSeconds) noexcept -> void override;
		TMulticastDelegate<void()> OnRecordsChanged;
		auto GetUnreadImportantRecordCount() const -> uint32 { return UnreadImportantRecordCount; }
		auto ExecuteCommand(std::string CommandLine) -> void;
		auto Recall(bool Older) -> std::optional<std::string>;
		auto Complete(std::string_view Input) -> std::string;
		auto Clear() -> void;
		auto GetRecords() const -> const std::deque<FConsoleRecord>&;
		auto GetCommand() const -> std::string_view { return CommandText.data(); }
		auto SetCommand(std::string_view Text) -> void;
		auto CopyText() -> std::string;
		auto SetFilter(std::string_view Text, ELogLevel Minimum) -> void;
		auto SetIssueFilter(EConsoleIssue Value) -> void;
		auto GetIssueFilter() const -> EConsoleIssue { return IssueFilter; }
		auto GetWarningCount() -> size_t { RefreshVisibleRecords(); return Warnings; }
		auto GetErrorCount() -> size_t { RefreshVisibleRecords(); return Errors; }
		auto GetFilter() const -> std::string_view { return SearchText.data(); }
		auto GetMinimum() const -> ELogLevel { return MinimumLogLevel; }
		auto GetVisible() -> const std::vector<size_t>& { RefreshVisibleRecords(); return VisibleRecordIndices; }
		auto ReadVisible() -> bool;
		bool bShowTime = false;
		bool bShowSource = false;
		bool bWrapLines = true;

	private:
		auto MarkRecordsChanged() -> void;
		auto RefreshVisibleRecords() -> void;
		DEditorEngine& Host;
		std::unique_ptr<FConsoleToolAdapter> ToolAdapter;
		std::shared_ptr<FConsoleSessionState> State;
		FConsoleCommandHandle ClearCommandHandle = 0;
		FConsoleCommandHandle AssetFixUpCommandHandle = 0;
		uint64 NextLogSequence = 1;
		uint64 EvictedLogRecordCount = 0;
		std::array<char, 128> SearchText{};
		std::array<char, 512> CommandText{};
		EConsoleIssue IssueFilter = EConsoleIssue::None;
		size_t Warnings = 0, Errors = 0;
		ELogLevel MinimumLogLevel = ELogLevel::Debug;
		std::vector<size_t> VisibleRecordIndices;
		std::vector<std::string> History;
		int HistoryPosition = -1;
		bool bVisibleRecordsDirty = true;
		bool bScrollToLatest = false;
		uint32 UnreadImportantRecordCount = 0;

		auto PollLogRecords() -> void;
		auto ClearRecords() -> void;
		auto ApplyPendingRequests() -> void;
	};
}
