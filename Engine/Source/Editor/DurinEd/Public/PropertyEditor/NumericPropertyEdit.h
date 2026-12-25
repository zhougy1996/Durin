#pragma once

#include "CoreMinimal.h"
#include "Math/NumericValue.h"
#include "PropertyEditor/PropertyEditSession.h"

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

	// A binding owns one gesture. Only the active session pins the edited owner.
	class FNumericPropertyEdit
	{
	public:
		DURINED_API static auto BindScalar(std::shared_ptr<IPropertyHandle> Handle) -> std::shared_ptr<FNumericPropertyEdit>;
		DURINED_API virtual ~FNumericPropertyEdit();
		DURINED_API auto GetParameters() const -> FNumericPropertyParams;
		DURINED_API virtual auto Read() const -> std::optional<FNumericValue>;
		DURINED_API auto MixedSample() const -> std::optional<FNumericValue>;
		DURINED_API auto Begin(std::string& Error) -> bool;
		DURINED_API auto Preview(FNumericValue Proposal, std::string& Error) -> bool;
		DURINED_API auto PreviewSlider(FNumericValue Proposal, std::string& Error) -> bool;
		DURINED_API auto Finish(bool bCommit, std::string& Error) -> bool;
		auto GetHandle() const -> const std::shared_ptr<IPropertyHandle>& { return Handle; }
		auto IsEditable() const -> bool { return Handle && Handle->IsEditable(); }
		auto IsActive() const -> bool { return Session.IsActive(); }
		DURINED_API auto IsInteger() const -> bool;
		auto GetLeaf() const -> const FProperty* { return Leaf; }
		auto GetMemberProperty() const -> const FProperty* { return MemberProperty; }

	protected:
		FNumericPropertyEdit() = default;
		DURINED_API virtual auto Write(FNumericValue Proposal, std::string& Error) -> bool;
		const FProperty* Leaf = nullptr;
		const FProperty* MemberProperty = nullptr;
		std::shared_ptr<IPropertyHandle> Handle;
		FPropertyEditSession Session;
		double DefaultStep = 0.05;

	private:
		const FProperty* MetadataField = nullptr;
		FNumericValue Original;
		bool bMixed = false;
	};
}
