#pragma once

#include "CoreMinimal.h"
#include "Math/NumericValue.h"
#include "PropertyEditor/PropertyHandle.h"

namespace Durin::PropertyEditor
{
	struct FNumericPropertyParams
	{
		std::optional<FNumericValue> Minimum, Maximum;
		std::optional<FNumericValue> SliderMinimum, SliderMaximum;
		FNumericValue Step = 0.05;
		bool AllowSpin = true;
		int Precision = 3;
		std::string_view Units;
	};

	// Converts range and spin input. The property handle owns undo and restoration.
	class FNumericPropertyEdit final
	{
	public:
		DURINED_API static auto BindScalar(std::shared_ptr<IPropertyHandle> Handle) -> std::shared_ptr<FNumericPropertyEdit>;
		DURINED_API ~FNumericPropertyEdit();
		DURINED_API auto GetParameters() const -> FNumericPropertyParams;
		DURINED_API auto ReadState() const -> TPropertyRead<FNumericValue>;
		auto Read() const -> std::optional<FNumericValue> { return ReadState().Common(); }
		DURINED_API auto Begin(std::string& Error, std::optional<FNumericValue> Expected = {}) -> bool;
		DURINED_API auto Preview(FNumericValue Proposal, std::string& Error) -> bool;
		DURINED_API auto PreviewSlider(FNumericValue Proposal, std::string& Error) -> bool;
		DURINED_API auto Finish(bool bCommit, std::string& Error) -> bool;
		auto GetHandle() const -> const std::shared_ptr<IPropertyHandle>& { return Handle; }
		auto IsEditable() const -> bool { return Handle && Handle->IsEditable(); }
		auto IsActive() const -> bool { return Original.has_value(); }
		DURINED_API auto IsInteger() const -> bool;
		auto GetLeaf() const -> const FProperty* { return Leaf; }
		auto GetMemberProperty() const -> const FProperty* { return MemberProperty; }

	private:
		FNumericPropertyEdit() = default;
		auto Write(FNumericValue Proposal, std::string& Error) -> bool;
		const FProperty* Leaf = nullptr;
		const FProperty* MemberProperty = nullptr;
		std::shared_ptr<IPropertyHandle> Handle;
		double DefaultStep = 0.05;

		const FProperty* MetadataField = nullptr;
		std::optional<FNumericValue> Original;
	};
}
