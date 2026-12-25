#include "PropertyEditor/NumericPropertyEdit.h"

#include "DObject/Class.h"
#include "DObject/Property.h"
#include "DObject/PropertyKindTraits.h"
#include "DObject/PropertyChange.h"
#include "PropertyEditor/StructPropertyChildren.h"
#include "PropertyNumberMetadata.h"

namespace Durin::PropertyEditor
{
	namespace
	{
		auto SupportsScalar(const FProperty& Property) -> bool
		{
			using DurinCodeGen::EPropertyGenFlags;
			return (Property.HasValueAccessors() ? IsVectorAxis(Property) : IsVisibleField(Property)
					|| (Property.GetOwnerProperty() && (Property.GetOwnerProperty()->GetKind() == EPropertyGenFlags::Array
						|| Property.GetOwnerProperty()->GetKind() == EPropertyGenFlags::Map)))
				&& DurinCodeGen::IsNumericKind(Property.GetKind());
		}

		auto VisitNumber(DurinCodeGen::EPropertyGenFlags Kind, auto Visit) -> decltype(Visit(int32{}))
		{
			using enum DurinCodeGen::EPropertyGenFlags;
			switch (Kind)
			{
			case Int8: return Visit(int8{});
			case Int16: return Visit(int16{});
			case Int32: return Visit(int32{});
			case Int64: return Visit(int64{});
			case UInt8: return Visit(uint8{});
			case UInt16: return Visit(uint16{});
			case UInt32: return Visit(uint32{});
			case UInt64: return Visit(uint64{});
			case Float: return Visit(float{});
			case Double: return Visit(double{});
			default: return {};
			}
		}
	}

	auto IPropertyHandle::GetNumericMetadataProperty() const -> const FProperty*
	{
		const auto* Field = GetProperty();
		if (!Field || !IsVectorAxis(*Field)) return Field;
		const auto Target = ResolveTarget();
		return Target.Path.size() >= 2 ? Target.Path[Target.Path.size() - 2].Property : Field;
	}

	auto FNumericPropertyEdit::BindScalar(std::shared_ptr<IPropertyHandle> InHandle)
		-> std::shared_ptr<FNumericPropertyEdit>
	{
		const auto* Property = InHandle ? InHandle->GetProperty() : nullptr;
		if (!Property || !SupportsScalar(*Property) || (Property->GetArrayDim() > 1 && !InHandle->GetIndexInArray())) return {};

		auto Binding = std::shared_ptr<FNumericPropertyEdit>(new FNumericPropertyEdit);
		Binding->Handle = std::move(InHandle);
		Binding->Leaf = Property;
		Binding->MemberProperty = Binding->Handle->GetMemberProperty();
		Binding->MetadataField = Binding->Handle->GetNumericMetadataProperty();
		if (IsVectorAxis(*Property)) Binding->DefaultStep = 0.1;
		return Binding;
	}

	auto FNumericPropertyEdit::IsInteger() const -> bool
	{
		return Leaf && DurinCodeGen::IsIntegralKind(Leaf->GetKind());
	}

	auto FNumericPropertyEdit::GetParameters() const -> FNumericPropertyParams
	{
		FNumericPropertyParams Params;
		if (!MetadataField) return Params;
		const auto& Meta = MetadataField->GetTypedMetadata();
		Params.Minimum = PropertyNumberValue(Meta.ClampMin);
		Params.Maximum = PropertyNumberValue(Meta.ClampMax);
		Params.SliderMinimum = PropertyNumberValue(Meta.UIMin);
		Params.SliderMaximum = PropertyNumberValue(Meta.UIMax);
		if (!Params.SliderMinimum) Params.SliderMinimum = Params.Minimum;
		if (!Params.SliderMaximum) Params.SliderMaximum = Params.Maximum;
		Params.AllowSpin = (!Handle || Handle->GetNumPerObjectValues() == 1) && AllowsNumericSpin(*MetadataField);
		Params.Units = PropertyUnitLabel(Meta.Units);
		Params.Step = PropertyNumberValue(Meta.Step).value_or(IsInteger() ? FNumericValue(1) : FNumericValue(DefaultStep));
		Params.Precision = IsInteger() ? 0 : Meta.Precision >= 0 ? Meta.Precision : 3;
		return Params;
	}

	auto FNumericPropertyEdit::Read() const -> std::optional<FNumericValue>
	{
		if (!Handle || !Leaf) return {};
		return VisitNumber(Leaf->GetKind(), [&](auto Value) -> std::optional<FNumericValue> {
			if (Handle->GetValue(Value) != FPropertyAccess::Success || !FNumericValue(Value).IsFinite()) return {};
			return Value;
		});
	}

	auto FNumericPropertyEdit::MixedSample() const -> std::optional<FNumericValue>
	{
		if (!Handle || Handle->GetNumPerObjectValues() == 1 || !Leaf) return {};
		return VisitNumber(Leaf->GetKind(), [&](auto Value) -> std::optional<FNumericValue> {
			if (Handle->GetValue(Value) != FPropertyAccess::MultipleValues
				|| Handle->GetFirstHandle().GetValue(Value) != FPropertyAccess::Success) return {};
			return Value;
		});
	}

	auto FNumericPropertyEdit::Preview(FNumericValue Proposal, std::string& Error) -> bool
	{
		if (!IsActive() || !IsEditable() || !Proposal.IsFinite())
		{
			Error = "Invalid numeric preview.";
			return false;
		}
		return Write(Proposal, Error) && IsActive();
	}

	auto FNumericPropertyEdit::PreviewSlider(FNumericValue Proposal, std::string& Error) -> bool
	{
		const auto Params = GetParameters();
		if (!Params.AllowSpin)
		{
			Error = "This field only accepts typed input.";
			return false;
		}
		// Let existing outliers move back gradually without snapping on first input.
		if (Proposal.IsFinite())
		{
			if (Params.SliderMinimum) Proposal = std::max(Proposal, std::min(*Params.SliderMinimum, Original));
			if (Params.SliderMaximum) Proposal = std::min(Proposal, std::max(*Params.SliderMaximum, Original));
		}
		return Preview(Proposal, Error);
	}

	auto FNumericPropertyEdit::Write(FNumericValue Proposal, std::string& Error) -> bool
	{
		return VisitNumber(Leaf->GetKind(), [&]<typename T>(T) {
			if constexpr (std::integral<T>)
			{
				if (auto Exact = Proposal.AsInteger<T>()) return Session.Update(*Exact, &Error);
				Error = "Expected a whole number in the property's integer range.";
			}
			else
			{
				const double Value = Proposal.AsDouble();
				if (std::abs(Value) <= std::numeric_limits<T>::max()) return Session.Update(static_cast<T>(Value), &Error);
				Error = "The property value is outside the floating-point range.";
			}
			return false;
		});
	}

	FNumericPropertyEdit::~FNumericPropertyEdit()
	{
		if (IsActive()) Session.Cancel();
	}

	auto FNumericPropertyEdit::Begin(std::string& Error) -> bool
	{
		auto Current = Read();
		bMixed = !Current;
		if (bMixed) Current = MixedSample();
		if (!Current || !IsEditable())
		{
			Error = "The property is no longer editable.";
			return false;
		}
		if (!Session.Begin(Handle, true, true, &Error)) return false;
		Original = *Current;
		return true;
	}

	auto FNumericPropertyEdit::Finish(bool bCommit, std::string& Error) -> bool
	{
		if (!IsActive()) return true;
		const auto Current = Read();
		// Restoring a preview is a write too. Let the session report lost access and retain undo.
		const bool bRestore = IsEditable() && (!bCommit || !Current || (!bMixed && *Current == Original));
		const auto Result = Session.Finish(bRestore, &Error);
		if (Result == FPropertyEditSession::EFinishResult::Deferred)
		{
			Error = "Wait for the current property notification to finish.";
			return false;
		}
		return Result == FPropertyEditSession::EFinishResult::Closed;
	}
}
