#pragma once

#include "CoreMinimal.h"
#include "PropertyEditor/ReferenceActions.h"
#include "Settings/EditorSettings.h"

namespace Durin
{
	class MSizeBox;
	class MEditableText;
	class MLabel;
	class MHorizontalBox;
	class MVerticalBox;
	class MWidget;
	namespace PropertyEditor { class MObjectReference; }
}

namespace Durin::MainFrame
{
	class FMainFrameSettings;

	class FEditorSettingsWindow final : public ISettingsForm, public std::enable_shared_from_this<FEditorSettingsWindow>
	{
	public:
		explicit FEditorSettingsWindow(FMainFrameSettings& Settings, PropertyEditor::FReferenceActions Actions = {});
		auto Open(std::string Page, std::function<void()> Close) -> std::shared_ptr<MWidget>;
		auto Refresh() -> void;

	private:
		friend struct FEditorSettingsWindowTestAccess;
		auto Rebuild(bool OpenPage) -> void;
		auto Add(const std::shared_ptr<MWidget>& Widget) -> void;
		auto Guard() -> std::function<std::shared_ptr<FEditorSettingsWindow>()>;
		auto Finish(bool Accepted, std::string Message = {}) -> bool;

		auto Note(std::string Text, std::string_view Tooltip = {}) -> void override;
		auto Toggle(std::string Label, bool Value, std::function<bool(bool)> Save) -> void override;
		auto Choice(std::string Label, std::vector<std::string> Options, size_t Index,
			std::function<bool(size_t)> Save) -> void override;
		auto Number(std::string Label, double Value, double Min, double Max,
			std::function<bool(double)> Save, bool Integer) -> void override;
		auto Asset(std::string Label, const DClass* ExactClass, std::string Mount,
			const FSoftObjectPath& Value, std::function<bool(const FSoftObjectPath&)> Assign) -> void override;
		auto Action(std::string Label, bool Enabled, std::function<bool(std::string&)> Execute) -> void override;

		FMainFrameSettings& Host;
		PropertyEditor::FReferenceActions Actions;
		std::shared_ptr<MVerticalBox> Root, Fields;
		std::shared_ptr<MHorizontalBox> Buttons;
		std::shared_ptr<MSizeBox> Categories, Content;
		std::shared_ptr<MEditableText> Search;
		std::shared_ptr<MLabel> Error;
		std::vector<std::shared_ptr<PropertyEditor::MObjectReference>> Pickers;
		std::string SelectedPage = "editor.appearance";
		std::string Filter;
		std::function<bool()> CanEdit;
		uint64 Revision = 0, Generation = 0, ActiveRegistration = 0;
		bool Editable = true;
		bool Dirty = false;
	};
}
