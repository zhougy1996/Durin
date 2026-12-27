#pragma once

#include "Dialogs/FileDialog.h"
#include "Project/ProjectHistory.h"
#include "Widgets/MWidget.h"

namespace Durin
{
	class MLabel;
	class MButton;
}

namespace Durin::MainFrame
{
	class FProjectBrowser final : public MVerticalBox
	{
	public:
		explicit FProjectBrowser(FProjectHistory InHistory) : History(std::move(InHistory)) {}
		static auto Create(bool CanReturn, std::string StartupError = {},
			FProjectHistory History = MakeDefaultProjectHistory()) -> std::shared_ptr<FProjectBrowser>;
		static auto RecordCurrentProject() -> void;
		auto FocusList() -> void { List->RequestFocus(); }
		auto Tick(void* Parent, const std::function<decltype(OpenFileDialog)>& Picker = OpenFileDialog) -> std::optional<std::string>;
		auto WantsClose() const -> bool { return Closing; }
		auto SetError(std::string Text) -> void;

	private:
		auto Load(std::string Selected = {}) -> void;
		auto Select(FMonaListItemId Item) -> void;
		auto OnInput(const FMonaInput& Event) -> FMonaReply override;

		FProjectHistory History;
		std::shared_ptr<MListView> List;
		std::shared_ptr<MButton> Open, Remove;
		std::shared_ptr<MLabel> Message, Empty;
		enum class EAction { None, Open, Remove, Browse };
		auto Queue(EAction Action) -> void;
		EAction Pending = EAction::None;
		std::string Selection, PendingPath;
		bool AllowClose = false;
		bool Closing = false;
	};
}
