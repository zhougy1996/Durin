#include "PropertyEditor/PropertyLabel.h"
#include "PropertyEditor/FixedArrayProperty.h"
#include "Misc/StringHelper.h"

namespace Durin
{
	auto MakePropertyDisplayName(std::string_view PropertyName, DurinCodeGen::EPropertyGenFlags Kind,
		std::string_view ExplicitDisplayName) -> std::string
	{
		if (!ExplicitDisplayName.empty()) return std::string(ExplicitDisplayName);
		// The leading b is a C++ type convention, not part of a boolean's display name.
		if (Kind == DurinCodeGen::EPropertyGenFlags::Bool && PropertyName.size() > 1 && PropertyName.front() == 'b'
			&& std::isupper(static_cast<unsigned char>(PropertyName[1])))
		{
			PropertyName.remove_prefix(1);
		}
		return StringUtils::HumanizeName(PropertyName);
	}

	auto PropertyEditor::MakeMemberLabel(const FProperty& Property) -> std::string
	{
		const FPropertyMetadata& Metadata = Property.GetTypedMetadata();
		static const FName DisplayNameMetaDataKey("DisplayName");
		return MakePropertyDisplayName(
			Property.NamePrivate.ToString(),
			Property.GetKind(),
			Metadata.DisplayName.empty() ? Property.GetMetaData(DisplayNameMetaDataKey) : Metadata.DisplayName
		);
	}

	auto MakePropertyLabel(const FProperty& Property, uint32 ArrayIndex) -> std::string
	{
		if (const DEnum* Enum = PropertyEditor::GetArrayIndexEnum(Property))
		{
			if (const FEnumValue* Value = Enum->FindValueRecordByValue(ArrayIndex))
				return Value->DisplayName.empty()
					? StringUtils::HumanizeName(Value->Name.ToString()) : Value->DisplayName;
		}
		std::string Label = PropertyEditor::MakeMemberLabel(Property);
		if (Property.GetArrayDim() > 1) Label = std::format("{}[{}]", Label, ArrayIndex);
		return Label;
	}
}
