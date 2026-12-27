#pragma once

#include "Widgets/MWidget.h"

namespace Durin { class MSearchBox; class MTextEntry; class MLabel; class MMenuAnchor; class MComboBox; class MIconButton; }

namespace Durin::MainFrame
{
	class FConsoleSession;

	class MConsole final : public MVerticalBox
	{
	public:
		static auto Create(const std::shared_ptr<FConsoleSession>& Session) -> std::shared_ptr<MConsole>;
		auto Refresh() -> void;
		auto FocusInput() -> void;
		auto GetList() const -> const std::shared_ptr<MListView>& { return List; }

	private:
		auto Construct(const std::shared_ptr<FConsoleSession>& Session) -> void;
		std::weak_ptr<FConsoleSession> Owner;
		std::shared_ptr<MTextEntry> Command;
		std::shared_ptr<MSearchBox> Search;
		std::shared_ptr<MComboBox> Level;
		std::shared_ptr<MIconButton> Warnings, Errors, Follow, Clear;
		std::shared_ptr<MListView> List;
		std::shared_ptr<MLabel> Empty, CommandHint, Count;
		std::shared_ptr<MMenuAnchor> Actions;
		uint64 Revision = 0;
		uint64 LastSeen = 0;
		bool Away = false;
	};
}
