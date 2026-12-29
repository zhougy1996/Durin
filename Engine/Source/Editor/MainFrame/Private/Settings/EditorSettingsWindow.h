#pragma once

#include "CoreMinimal.h"
#include "PropertyEditor/ReferenceActions.h"
#include "Settings/EditorSettings.h"

namespace Durin
{
	class MSizeBox;
	class MScrollBox;
	class MEditableText;
	class MLabel;
	class MHorizontalBox;
	class MVerticalBox;
	class MWidget;
}

namespace Durin::MainFrame
{
	class FMainFrameSettings;

	class FEditorSettingsWindow final : public ISettingsForm, public std::enable_shared_from_this<FEditorSettingsWindow>
	{
	public:
		explicit FEditorSettingsWindow(FMainFrameSettings& Settings, PropertyEditor::FReferenceActions Actions = {});
		auto IsProject() const -> bool { return ActivePage && ActivePage->bProject; }
		auto ConfirmLeave() -> bool;
		auto Open(std::string Page, std::function<void()> Close) -> std::shared_ptr<MWidget>;

	private:
		auto Appearance() -> FEditorSettingsPage;
		auto RequestRebuild() -> void;
		auto Rebuild(bool OpenPage) -> void;
		auto SelectPage(const std::string& Page) -> bool;
		auto FilterPages() -> void;
		auto ProjectInfo() -> std::shared_ptr<MWidget>;
		auto RebuildFields() -> void;
		auto Add(const std::shared_ptr<MWidget>& Widget) -> void;
		auto AddLabeled(const std::string& Label, const std::shared_ptr<MWidget>& Control) -> void;
		auto Guard() -> std::function<std::shared_ptr<FEditorSettingsWindow>()>;
		auto Finish(bool Accepted, std::string Message = {}) -> bool;

		auto Section(std::string Title) -> void override;
		auto Note(std::string Text, std::string_view Tooltip = {}) -> void override;
		auto Toggle(std::string Label, bool Value, std::function<bool(bool)> Save) -> void override;
		auto Choice(std::string Label, std::vector<std::string> Options, size_t Index,
			std::function<bool(size_t)> Save) -> void override;
		auto Number(std::string Label, double Value, FSettingsNumber Format,
			std::function<bool(double)> Save) -> void override;
		auto Asset(std::string Label, const DClass* ExactClass, std::string Mount,
			const FSoftObjectPath& Value, std::function<bool(const FSoftObjectPath&)> Assign) -> void override;
		auto Action(std::string Label, bool Enabled, std::function<bool(std::string&)> Execute, bool Primary = false) -> void override;

		FMainFrameSettings& Host;
		PropertyEditor::FReferenceActions Actions;
		std::shared_ptr<MVerticalBox> Root, Fields, Group;
		std::shared_ptr<MHorizontalBox> Buttons;
		std::shared_ptr<MSizeBox> Categories, Content, ActionSlot;
		std::shared_ptr<MScrollBox> Scroll;
		std::shared_ptr<MEditableText> Search;
		std::shared_ptr<MLabel> Error, Status;
		std::vector<FEditorSettingsPage> Pages;
		std::string SelectedPage = "editor.appearance";
		std::optional<FEditorSettingsPage> ActivePage;
		uint64 Generation = 0;
		bool RebuildPending = false;
	};
}
