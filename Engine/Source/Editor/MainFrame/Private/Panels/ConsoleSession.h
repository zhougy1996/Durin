#pragma once

#include "Panels/ConsoleRecordModel.h"
#include "Console/ConsoleCommand.h"

namespace Durin { class DEditorEngine; }

namespace Durin::MainFrame
{
	struct FConsolePanelState;
	class FConsoleToolAdapter;
	auto LevelName(ELogLevel Level) -> const char*;
	auto FormatTime(const FLogRecord& Record) -> std::array<char, 16>;
	auto FormatConsoleRecord(const FConsoleRecord& Record) -> std::string;

	// One consumer for the host, independent of which view is mounted.
	class FConsoleSession
	{
	public:
		explicit FConsoleSession(DEditorEngine& Editor);
		~FConsoleSession();
		auto Tick() -> void;
		auto GetUnreadImportantRecordCount() const -> uint32 { return UnreadImportantRecordCount; }
		auto RequestScrollToLatest() -> void { ScrollToLatestFrames = 2; }
		auto ExecuteCommand(std::string CommandLine) -> void;
		auto Recall(bool Older) -> std::optional<std::string>;
		auto Complete(std::string_view Input) -> std::string;
		auto Clear() -> void;
		auto GetRecords() const -> const std::deque<FConsoleRecord>&;
		auto GetCommand() const -> std::string_view { return CommandText.data(); }
		auto SetCommand(std::string_view Text) -> void;
		auto CopyText() const -> std::string;
		auto SetFilter(std::string_view Text, ELogLevel Minimum) -> void;
		auto GetFilter() const -> std::string_view { return SearchText.data(); }
		auto GetMinimum() const -> ELogLevel { return MinimumLogLevel; }
		auto GetRevision() const -> uint64 { return Revision; }
		auto GetVisible() -> std::span<const size_t> { RefreshVisibleRecords(); return VisibleRecordIndices; }
		auto ReadVisible() -> bool;
		bool bAutoScroll = true;

	protected:
		auto MarkRecordsChanged() -> void;
		auto RefreshVisibleRecords() -> void;
		uint64 Revision = 1;
		bool bVisibleRecordLayoutDirty = true;
		std::unique_ptr<FConsoleToolAdapter> ToolAdapter;
		std::shared_ptr<FConsolePanelState> State;
		FConsoleCommandHandle ClearCommandHandle = 0;
		FConsoleCommandHandle AssetFixUpCommandHandle = 0;
		uint64 NextLogSequence = 1;
		uint64 EvictedLogRecordCount = 0;
		std::array<char, 128> SearchText{};
		std::array<char, 512> CommandText{};
		ELogLevel MinimumLogLevel = ELogLevel::Debug;
		std::vector<size_t> VisibleRecordIndices;
		std::vector<std::string> History;
		int HistoryPosition = -1;
		bool bHasNewConsoleRecords = false;
		bool bVisibleRecordsDirty = true;
		uint8 ScrollToLatestFrames = 0;
		uint32 UnreadImportantRecordCount = 0;

	private:
		auto PollLogRecords() -> bool;
		auto ClearRecords() -> void;
		auto ApplyPendingRequests() -> bool;
	};
}
