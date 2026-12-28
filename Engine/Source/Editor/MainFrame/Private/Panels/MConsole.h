#pragma once

#include "Widgets/MWidget.h"

namespace Durin { class MTextEntry; class MLabel; class MComboBox; class MIconButton; }

namespace Durin::MainFrame
{
	class FConsoleSession;

	class MConsole final : public MVerticalBox
	{
	public:
		static auto Create(const std::shared_ptr<FConsoleSession>& Session) -> std::shared_ptr<MConsole>;
		auto FocusInput() -> void;

	private:
		auto Construct(const std::shared_ptr<FConsoleSession>& Session) -> void;
		std::weak_ptr<FConsoleSession> Owner;
		std::shared_ptr<MTextEntry> Command;
		std::shared_ptr<MComboBox> Level;
		std::shared_ptr<MIconButton> Warnings, Errors, Follow, Clear;
		std::shared_ptr<MListView> List;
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
