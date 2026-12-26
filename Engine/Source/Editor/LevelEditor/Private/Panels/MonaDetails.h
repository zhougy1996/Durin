#pragma once

#include "CoreMinimal.h"
#include "DObject/WeakObjectPtr.h"
#include "Delegates/Delegate.h"
#include "Panels/DetailsPanelTargeting.h"
#include "LevelDetailCustomization.h"
#include "PropertyEditor/RetainedPropertyLayout.h"
#include "PropertyEditor/ReferenceActions.h"
#include "Widgets/MControls.h"

namespace Durin
{
	struct FEditorHistoryCommands;
	class DSceneComponent;
	class DTransactor;
	class MWindow;
}

namespace Durin::LevelEditor
{
	class ILevelEditor;
	auto MakeMonaNumber(std::string_view Label, const PropertyEditor::FNumericPropertyEdit& Binding) -> FMonaNumber;

	// Lives with the level toolkit. Widget callbacks only borrow the current binding.
	class FMonaDetails : public std::enable_shared_from_this<FMonaDetails>
	{
	public:
		using FLayout = std::vector<PropertyEditor::FRetainedDetailRow> (*)(const FDetailLayoutBuilder&);
		FMonaDetails(ILevelEditor& InEditor, FLayout InLayout, std::function<bool()> InPrepare, const FEditorHistoryCommands& InCommands,
			PropertyEditor::FReferenceActions InActions = {})
			: Editor(InEditor), Layout(InLayout), Prepare(std::move(InPrepare)), Commands(InCommands), Actions(std::move(InActions)) {}
		~FMonaDetails();
		static auto CreateStyleSet() -> std::shared_ptr<const FMonaStyleSet>;
		auto IsOpen() const -> bool { return Body != nullptr; }
		auto Content(DTransactor& History) -> std::shared_ptr<MWidget>;
		auto Focus() -> void;
		auto Open(DTransactor& History, std::function<bool()> Activate) -> void;
		auto Attach(const std::shared_ptr<MWindow>& Panel, DTransactor& History) -> void;
		auto Refresh() -> void;
		auto Settle(bool bCommit) -> bool;
		auto Close() -> void;

	private:
		using FBinding = PropertyEditor::FNumericPropertyEdit;
		auto WidgetContext(DObject& Owner) -> FDetailWidgetContext;
		auto MakeValueWidget(DObject& Owner, const PropertyEditor::FRetainedPropertyRow& Row,
			std::shared_ptr<MButton>& OutReset) -> std::shared_ptr<MWidget>;
		auto Selected() const -> DetailsPanelTargeting::FTarget;
		auto MatchesComponents() const -> bool;
		auto ChooseComponent(size_t Index) -> void;
		auto IsCurrent() const -> bool;
		class MDetailsForm;
		auto Build() -> void;
		auto ShowRows() -> void;
		auto Edit(const std::shared_ptr<FBinding>& Binding, EMonaEdit Phase, FNumericValue Value) -> std::optional<FNumericValue>;

		ILevelEditor& Editor;
		FLayout Layout;
		std::optional<FLevelDetailLayoutBuilder> DetailsLayout;
		std::vector<std::unique_ptr<FLevelDetailLayoutBuilder>> OtherLayouts;
		std::shared_ptr<MDetailsForm> Form;
		std::shared_ptr<MSizeBox> Body;
		std::string Filter;
		std::map<std::vector<std::string>, bool> Expansion;
		std::function<bool()> Prepare;
		const FEditorHistoryCommands& Commands;
		PropertyEditor::FReferenceActions Actions;
		std::optional<DetailsPanelTargeting::FTarget> Locked;
		std::weak_ptr<MWindow> Window;
		DetailsPanelTargeting::FTarget Selection;
		struct FComponentOption
		{
			TObjectKey<DActorComponent> Key;
			FName Name;
		};
		std::vector<FComponentOption> Components;
		std::string ActorLabel;
		TWeakObjectPtr<DTransactor> Transactions;
		FDelegateHandle PropertyChanged, Undo, Redo;
		PropertyEditor::FRetainedPropertyRefresh Rows;
		std::shared_ptr<FBinding> Active;
		uint64 Generation = 0;
		bool bRebuild = true;
	};
}
