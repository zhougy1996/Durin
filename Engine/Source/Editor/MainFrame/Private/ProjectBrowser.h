#pragma once

#include "CoreMinimal.h"
#include "Project/ProjectHistory.h"
#include "Widgets/MListView.h"

namespace Durin
{
	class MEditableText;
	class MLabel;
	class MButton;
}

namespace Durin::MainFrame
{
	class FProjectBrowser final : public MVerticalBox
	{
	public:
		static auto Create(std::function<void(std::string)> OnOpen, std::string StartupError,
			std::function<void()> OnClose = {}) -> std::shared_ptr<FProjectBrowser>;
		static auto RecordCurrentProject() -> void;
		auto FocusList() -> void { List->RequestFocus(); }
		auto SetError(std::string Text) -> void;

	private:
		auto Load(std::string Selected = {}) -> void;
		auto Filter(std::string_view Selected) -> void;
		auto Select(FMonaListItemId Item) -> void;
		auto OnKeyDown(const FMonaGeometry& Geometry, const FMonaKeyEvent& Event) -> FMonaReply override;

		FProjectHistory History = MakeDefaultProjectHistory();
		std::shared_ptr<MListView<FMonaListItemId>> List;
		std::shared_ptr<MButton> Open, Remove;
		std::shared_ptr<MEditableText> Search;
		std::shared_ptr<MLabel> Message, Count, EmptyTitle, EmptyHint;
		std::shared_ptr<MWidget> Empty;
		std::string Selection;
		std::function<void(std::string)> OpenProject;
		std::function<void()> Close;
		auto OpenPath(std::string Path) -> void;
		auto Browse() -> void;
		auto RemoveRecent(const std::string& Path) -> void;
	};
}
