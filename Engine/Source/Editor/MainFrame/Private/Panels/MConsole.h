#pragma once

#include "Widgets/MWidget.h"

namespace Durin { class MEditableText; class MLabel; }

namespace Durin::MainFrame
{
	class FConsoleSession;

	class MConsole final : public MVerticalBox
	{
	public:
		static auto Create(const std::shared_ptr<FConsoleSession>& Session) -> std::shared_ptr<MConsole>;
		auto Refresh() -> void;
		auto FocusInput() -> void { Command->RequestFocus(); }
		auto GetList() const -> const std::shared_ptr<MListView>& { return List; }

	private:
		auto Construct(const std::shared_ptr<FConsoleSession>& Session) -> void;
		std::weak_ptr<FConsoleSession> Owner;
		std::shared_ptr<MWidget> Command;
		std::shared_ptr<MEditableText> Search;
		std::shared_ptr<MListView> List;
		std::shared_ptr<MLabel> Empty;
		uint64 Revision = 0;
	};
}
