#pragma once

#include "Panels/ConsoleRecordModel.h"
#include "Console/ConsoleCommand.h"

namespace Durin { class DEditorEngine; }

namespace Durin::MainFrame
{
	struct FConsoleSessionState;
	class FConsoleToolAdapter;
	auto LevelName(ELogLevel Level) -> const char*;
	auto FormatConsoleRecord(const FConsoleRecord& Record) -> std::string;

	// One log consumer for the editor session, including while the Console is hidden.
	class FConsoleSession final
	{
	public:
		explicit FConsoleSession(DEditorEngine& Editor);
		~FConsoleSession();
		auto Tick() -> void;
		auto GetUnreadImportantRecordCount() const -> uint32 { return UnreadImportantRecordCount; }
		auto RequestScrollToLatest() -> void { bScrollToLatest = true; }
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

	private:
		auto MarkRecordsChanged() -> void;
		auto RefreshVisibleRecords() -> void;
		uint64 Revision = 1;
		std::unique_ptr<FConsoleToolAdapter> ToolAdapter;
		std::shared_ptr<FConsoleSessionState> State;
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
		bool bVisibleRecordsDirty = true;
		bool bScrollToLatest = false;
		uint32 UnreadImportantRecordCount = 0;

		auto PollLogRecords() -> void;
		auto ClearRecords() -> void;
		auto ApplyPendingRequests() -> void;
	};
}
