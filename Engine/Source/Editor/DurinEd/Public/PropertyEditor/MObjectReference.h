#pragma once

#include "Asset/AssetPicker.h"
#include "PropertyEditor/RetainedPropertyLayout.h"
#include "Widgets/MWidget.h"

namespace Durin
{
	class MButton;
	class MComboBox;
	class MEditableText;
	class MLabel;
}

namespace Durin::PropertyEditor
{
	class MObjectReference final : public MVerticalBox
	{
	public:
		using FAssign = std::function<void(FReferenceValue)>;
		DURINED_API static auto Create(std::string Label, const DClass* Required, const FReferenceDisplay& Initial,
			FAssign Assign, std::function<void()> Load, std::function<void(std::string)> Error) -> std::shared_ptr<MObjectReference>;
		DURINED_API auto Display(const FReferenceDisplay& State) -> void;
		DURINED_API auto Refresh() -> void;

	private:
		auto Toggle() -> void;
		FAssetPickerConfig Config;
		uint64 ListRevision = 0;
		FAssign Assign;
		std::function<void(std::string)> Error;
		std::shared_ptr<MLabel> WeakLabel;
		std::shared_ptr<MButton> Value, Clear, Load;
		std::shared_ptr<MEditableText> Input;
		std::shared_ptr<MComboBox> Choices;
		std::unique_ptr<AssetPicker::ISearch> Search;
	};
}
