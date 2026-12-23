#include "PropertyEditor/NumericPropertyEdit.h"

#include "DObject/Class.h"
#include "DObject/Property.h"
#include "DObject/PropertyChange.h"
#include "PropertyEditor/PropertyHandleImpl.h"
#include "PropertyNumberMetadata.h"

namespace Durin::PropertyEditor
{
	namespace
	{
		auto SupportsScalar(const FProperty& Property) -> bool
		{
			using DurinCodeGen::EPropertyGenFlags;
			return Property.GetArrayDim() == 1 && !Property.HasValueAccessors()
				&& Property.HasAnyPropertyFlags(EPropertyFlags::Edit)
				&& (Property.GetKind() == EPropertyGenFlags::Float || Property.GetKind() == EPropertyGenFlags::Double
					|| Property.GetKind() == EPropertyGenFlags::Int32);
		}
	}

	auto FNumericPropertyEdit::BindScalar(std::shared_ptr<IPropertyHandle> InHandle)
		-> std::shared_ptr<FNumericPropertyEdit>
	{
		const auto* Reflected = dynamic_cast<const FPropertyHandleBase*>(InHandle.get());
		if (!Reflected) return {};
		const auto* Property = Reflected->GetLayoutProperty().Property;
		using DurinCodeGen::EPropertyGenFlags;
		if (!Property || !SupportsScalar(*Property)) return {};

		auto Binding = std::shared_ptr<FNumericPropertyEdit>(new FNumericPropertyEdit);
		Binding->Handle = std::move(InHandle);
		Binding->Leaf = Binding->MemberProperty = Property;
		if (Property->GetKind() == EPropertyGenFlags::Int32) Binding->Storage = EStorage::Int32;
		if (Property->GetKind() == EPropertyGenFlags::Double) Binding->Storage = EStorage::Double;
		return Binding;
	}

	auto FNumericPropertyEdit::GetParameters() const -> FNumericPropertyParams
	{
		FNumericPropertyParams Params;
		Params.Step = DefaultStep;
		if (!Leaf) return Params;
		const auto& Meta = Leaf->GetTypedMetadata();
		Params.Minimum = PropertyNumberValue(Meta.ClampMin);
		Params.Maximum = PropertyNumberValue(Meta.ClampMax);
		Params.Units = PropertyUnitLabel(Meta.Units);
		if (Leaf->GetKind() == DurinCodeGen::EPropertyGenFlags::Int32)
		{
			Params.Precision = 0;
			Params.Step = PropertyDragSpeed(Meta, 1.);
		}
		else
		{
			Params.Step = PropertyDragSpeed(Meta, DefaultStep);
			if (Meta.Precision >= 0) Params.Precision = Meta.Precision;
		}
		return Params;
	}

	auto FNumericPropertyEdit::IsEditable(const DObject* LiveOwner) const -> bool
	{
		if (LiveOwner) return MemberProperty && LiveOwner->CanEditChange(MemberProperty);
		return Handle && Handle->IsEditable();
	}

	auto FNumericPropertyEdit::Read() const -> std::optional<double>
	{
		if (!Handle) return {};
		if (Storage == EStorage::Int32)
		{
			int32 Value;
			if (Handle->GetValue(Value) == FPropertyAccess::Success) return Value;
		}
		else if (Storage == EStorage::Double)
		{
			double Value;
			if (Handle->GetValue(Value) == FPropertyAccess::Success && std::isfinite(Value)) return Value;
		}
		else
		{
			float Value;
			if (Handle->GetValue(Value) == FPropertyAccess::Success && std::isfinite(Value)) return Value;
		}
		return {};
	}

	auto FNumericPropertyEdit::ReadLive(const DObject&, double) const -> std::optional<double>
	{
		return Read();
	}

	auto FNumericPropertyEdit::Preview(double Proposal, std::string& Error) -> bool
	{
		if (!IsActive() || !IsEditable() || !std::isfinite(Proposal))
		{
			Error = "Invalid numeric preview.";
			return false;
		}
		return Write(Proposal, Error) && IsActive();
	}

	auto FNumericPropertyEdit::PreviewSlider(double Proposal, std::string& Error) -> bool
	{
		// A value outside the suggested range can move back without snapping on first input.
		if (IsActive() && std::isfinite(Proposal))
		{
			const auto& Meta = Leaf->GetTypedMetadata();
			if (auto Min = PropertyNumberValue(Meta.UIMin)) Proposal = std::max(Proposal, std::min(*Min, Original));
			if (auto Max = PropertyNumberValue(Meta.UIMax)) Proposal = std::min(Proposal, std::max(*Max, Original));
		}
		return Preview(Proposal, Error);
	}

	auto FNumericPropertyEdit::Write(double Proposal, std::string& Error) -> bool
	{
		if (Storage == EStorage::Int32)
		{
			if (Proposal < std::numeric_limits<int32>::min() || Proposal > std::numeric_limits<int32>::max()
				|| std::trunc(Proposal) != Proposal)
			{
				Error = "Expected an exact 32-bit integer.";
				return false;
			}
			return Session.Update(static_cast<int32>(Proposal), &Error);
		}
		if (Storage == EStorage::Double) return Session.Update(Proposal, &Error);
		if (std::abs(Proposal) > std::numeric_limits<float>::max())
		{
			Error = "The property value is outside the float range.";
			return false;
		}
		return Session.Update(static_cast<float>(Proposal), &Error);
	}

	FNumericPropertyEdit::~FNumericPropertyEdit()
	{
		if (IsActive()) Session.Cancel();
	}

	auto FNumericPropertyEdit::Begin(std::string& Error) -> bool
	{
		const auto Current = Read();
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
		const bool bRestore = IsEditable() && (!bCommit || !Current || *Current == Original);
		const auto Result = Session.Finish(bRestore, &Error);
		if (Result == FPropertyEditSession::EFinishResult::Deferred)
		{
			Error = "Wait for the current property notification to finish.";
			return false;
		}
		return Result == FPropertyEditSession::EFinishResult::Closed;
	}
}
