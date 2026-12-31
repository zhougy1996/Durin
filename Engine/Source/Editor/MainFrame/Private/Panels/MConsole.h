#pragma once

#include "Panels/ConsoleHistory.h"
#include "Widgets/MListView.h"

namespace Durin { class MEditableText; class MLabel; class MComboBox; class MIconButton; }

namespace Durin::MainFrame
{
	class FConsoleToolAdapter;

	struct FConsoleDisplayOptions
	{
		bool bShowTime = false;
		bool bShowSource = false;
		bool bWrapLines = true;
	};

	class MConsole final : public MVerticalBox
	{
	public:
		struct FArguments
		{
			std::shared_ptr<FConsoleHistory> History;
			std::shared_ptr<FConsoleToolAdapter> Tools;
		};
		auto Construct(FArguments Args) -> void;
		auto FocusInput() -> void;

		auto CopyText() const -> std::string;

	private:
		class MCommandLine;
		std::weak_ptr<FConsoleHistory> History;
		std::weak_ptr<FConsoleToolAdapter> ToolAdapter;
		std::shared_ptr<MCommandLine> Command;
		std::shared_ptr<MEditableText> SearchInput;
		FConsoleDisplayOptions Display;
		EConsoleIssue IssueFilter = EConsoleIssue::None;
		ELogLevel Minimum = ELogLevel::Debug;
		auto BuildVisibleItems(const std::deque<FConsoleRecord>& Records) -> std::vector<uint64>;
		auto OnHistoryChanged() -> void;
		auto JumpToLatest() -> void;
		std::shared_ptr<MIconButton> Warnings, Errors, Follow, Clear;
		std::vector<uint64> VisibleRecords;
		std::shared_ptr<MListView<uint64>> List;
		std::shared_ptr<MLabel> Empty, Count;
		auto OnRootChanged() -> void override { RequestWidgetUpdate(); }
		auto OnWidgetUpdate() -> void override;
		auto UpdateFollow() -> void;
		auto ToggleFollow() -> void;
		auto HasDynamicChildren() const -> bool override { return true; }
		auto UpdateChildrenAfterLayout() -> void override;
		bool Compact = false;
		bool Following = true;
		uint64 LastSeen = 0;
		bool Away = false;
	};
}
