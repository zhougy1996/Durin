#pragma once

#include "PropertyEditor/ReferenceActions.h"
#include "PropertyEditor/RetainedPropertyLayout.h"
#include "Widgets/MWidget.h"

namespace Durin
{
	class MButton;
	class MComboBox;
	class MEditableText;
	class AActor;
	class DClass;
}

namespace Durin::PropertyEditor
{
	class FReferencePicker;

	class MObjectReference final : public MVerticalBox
	{
	public:
		using FAssign = std::function<bool(FReferenceValue)>;
		DURINED_API static auto Create(std::string Label, const DClass* Required, const FReferenceDisplay& Initial,
			FAssign Assign, std::function<void()> Load, std::function<void(std::string)> Error,
			TObjectKey<AActor> ContextActor = {}, std::function<bool()> IsCurrent = {},
			FReferenceActions Actions = {}, FReferenceAssetFilter Filter = {}) -> std::shared_ptr<MObjectReference>;
		DURINED_API auto Display(const FReferenceDisplay& State) -> void;

	private:
		auto Toggle() -> void;
		auto UpdateChoices(std::string_view Text) -> void;
		auto OnInput(const FMonaInput& Event) -> FMonaReply override;
		auto OnDragOver(const FMonaDragDropEvent& Event) -> bool override;
		auto OnDrop(const FMonaDragDropEvent& Event) -> bool override;
		auto Execute(EReferenceAction Action) -> void;
		FReferenceActions Actions;
		FReferenceAssetFilter Filter;
		FReferenceValue Current;
		std::shared_ptr<MComboBox> Menu;
		const DClass* Required = nullptr;
		TObjectKey<AActor> ContextActor;
		FReferenceValue Empty;
		std::function<bool()> IsCurrent;
		uint64 ListRevision = 0;
		FAssign Assign;
		std::function<void(std::string)> Error;
		std::shared_ptr<MButton> Value, Clear, Load;
		std::shared_ptr<MEditableText> Input;
		std::shared_ptr<MComboBox> Choices;
		std::shared_ptr<FReferencePicker> Search;
		TMonaAttribute<uint64, EMonaInvalidateWidgetReason::None> SearchRevision;
	};
}
