#include "PropertyEditor/PropertyHandleImpl.h"

#include "CoreGlobals.h"
#include "Editor/EditorEngine.h"
#include "DObject/Class.h"
#include "DObject/DurinPropertyTypes.h"
#include "DObject/MathStructs.h"
#include "DObject/Object.h"
#include "DObject/Property.h"
#include "DObject/SoftObjectPtr.h"
#include "DObject/TransactionObjectReference.h"
#include "Math/Color.h"
#include "Math/Vector.h"
#include "PropertyEditor/PropertyValueDraft.h"
#include "Transactions/Transactor.h"
#include "PropertyEditor/PropertyEditSession.h"

namespace Durin::PropertyEditor
{
	namespace
	{
		auto Reject(std::string* OutError, std::string_view Message) -> bool
		{
			if (OutError) *OutError = Message;
			return false;
		}

		auto IsEditableMember(const FProperty* Property) -> bool
		{
			return Property && !Property->HasAnyPropertyFlags(EPropertyFlags::ReadOnly);
		}

		struct FStructValue
		{
			const DStruct* Type;
			const void* Data;
		};

		template<typename TValue>
		auto MatchesValueType(const FProperty* Property) -> bool
		{
			using DurinCodeGen::EPropertyGenFlags;
			if (!Property || Property->HasValueAccessors()) return false;
			if constexpr (std::is_same_v<TValue, int32>) return Property->GetKind() == EPropertyGenFlags::Int32;
			if constexpr (std::is_same_v<TValue, float>) return Property->GetKind() == EPropertyGenFlags::Float;
			if constexpr (std::is_same_v<TValue, double>) return Property->GetKind() == EPropertyGenFlags::Double;
			if constexpr (std::is_same_v<TValue, bool>) return Property->GetKind() == EPropertyGenFlags::Bool;
			if constexpr (std::is_same_v<TValue, FObjectKey>)
				return Property->GetKind() == EPropertyGenFlags::Object && Property->GetReferencedClass();
			if constexpr (std::is_same_v<TValue, FSoftObjectPath>)
				return Property->GetKind() == EPropertyGenFlags::SoftObject && Property->GetReferencedClass()
					&& static_cast<const FSoftObjectProperty*>(Property)->HasSoftValueAccessors();
			if constexpr (std::is_same_v<TValue, FWeakObjectPtr>)
				return Property->GetKind() == EPropertyGenFlags::WeakObject && Property->GetReferencedClass()
					&& static_cast<const FWeakObjectProperty*>(Property)->HasWeakValueAccessors();
			if constexpr (std::is_same_v<TValue, FPropertyEnumValue>)
				return Property->GetKind() == EPropertyGenFlags::Enum && static_cast<const FEnumProperty*>(Property)->GetEnum();
			if (Property->GetKind() != EPropertyGenFlags::Struct) return false;
			const auto* Type = static_cast<const FStructProperty*>(Property)->GetStruct();
			if constexpr (std::is_same_v<TValue, FVector2>) return Type == Z_Construct_DStruct_FVector2();
			if constexpr (std::is_same_v<TValue, FVector3>) return Type == Z_Construct_DStruct_FVector3();
			if constexpr (std::is_same_v<TValue, FVector4>) return Type == Z_Construct_DStruct_FVector4();
			if constexpr (std::is_same_v<TValue, FLinearColor>) return Type == Z_Construct_DStruct_FLinearColor();
			return std::is_same_v<TValue, FStructValue>;
		}

		auto IsEditablePath(const FPropertyEditTarget& Target) -> bool
		{
			return Target.Object->CanEditChange(Target.MemberProperty)
				&& std::ranges::all_of(Target.Path, [](const auto& Segment) { return IsEditableMember(Segment.Property); });
		}

		auto IsSupportedMember(const FProperty* Property) -> bool
		{
			if (MatchesValueType<FObjectKey>(Property))
				return static_cast<const FObjectProperty*>(Property)->HasObjectValueWriter();
			return MatchesValueType<int32>(Property) || MatchesValueType<float>(Property) || MatchesValueType<double>(Property)
				|| MatchesValueType<bool>(Property) || MatchesValueType<FPropertyEnumValue>(Property)
				|| MatchesValueType<FSoftObjectPath>(Property) || MatchesValueType<FWeakObjectPtr>(Property)
				|| MatchesValueType<FStructValue>(Property);
		}

		auto ResolveBoundPath(DObject* Owner, const FPropertyEditTarget& Target, FResolvedPropertyValue& OutValue) -> bool
		{
			return Owner && Target.SnapshotContainer == Owner && ResolveReflectedPropertyValue(Target, OutValue).has_value();
		}
	}

	template<typename TValue>
	static auto PrepareTypedValue(const FPropertyEditTarget& Target, const TValue& Value,
		FPropertyValueDraft& Draft, FPropertyValueSnapshotPayload& Proposed, std::string* OutError) -> bool
	{
		if (!IsEditablePath(Target) || !MatchesValueType<TValue>(Target.LeafProperty))
			return Reject(OutError, "The property edit cannot write this value.");
		if (!Draft.IsValid()) return Reject(OutError, FormatPropertyValueDraftError(Draft.GetError()));

		FResolvedPropertyValue Leaf;
		if (const auto Resolved = Draft.Resolve(Target, Leaf.Property, Leaf.Container, Leaf.ArrayIndex); !Resolved)
			return Reject(OutError, FormatPropertyValueDraftError(Resolved.error()));
		if constexpr (std::is_same_v<TValue, FStructValue>)
		{
			if (static_cast<const FStructProperty*>(Leaf.Property)->GetStruct() != Value.Type
				|| !Leaf.Property->CopyAssignValue(Leaf.Property->GetValuePtr(Leaf.Container, Leaf.ArrayIndex), Value.Data))
				return Reject(OutError, "Incompatible reflected structure.");
		}
		else if constexpr (std::is_same_v<TValue, FPropertyEnumValue>)
		{
			const auto* Field = static_cast<const FEnumProperty*>(Leaf.Property);
			if (Field->GetEnum() != Value.Type || !Value.Type->FindValueRecordByValue(Value.Value))
				return Reject(OutError, "Invalid enum choice.");
			Field->SetValueFromUInt64(Leaf.Container, Value.Value, Leaf.ArrayIndex);
		}
		else if constexpr (std::is_same_v<TValue, FSoftObjectPath>)
		{
			auto* Reference = static_cast<const FSoftObjectProperty*>(Leaf.Property)->GetSoftObjectPtr(Leaf.Container, Leaf.ArrayIndex);
			if (!Reference) return Reject(OutError, "The soft reference is unavailable.");
			*Reference = Value;
		}
		else if constexpr (std::is_same_v<TValue, FWeakObjectPtr>)
		{
			auto* Reference = static_cast<const FWeakObjectProperty*>(Leaf.Property)->GetWeakObjectPtr(Leaf.Container, Leaf.ArrayIndex);
			if (!Reference) return Reject(OutError, "The weak reference is unavailable.");
			auto* Object = Value.Get();
			if (!Value.GetKey().IsNull() && (!Object || !Object->IsA(Leaf.Property->GetReferencedClass())))
				return Reject(OutError, "The weak target is no longer available or has an incompatible class.");
			*Reference = Value;
		}
		else if constexpr (std::is_same_v<TValue, FObjectKey>)
		{
			const auto* Field = static_cast<const FObjectProperty*>(Leaf.Property);
			auto* Object = Value.ResolveObjectPtr();
			if (!Value.IsNull() && (!Object || !Object->IsA(Field->GetReferencedClass())))
				return Reject(OutError, "The selected object is no longer available or has an incompatible class.");
			if (!Field->HasObjectValueWriter()) return Reject(OutError, "The reference cannot be assigned.");
			Field->SetObjectPropertyValue(Leaf.Container, Object, Leaf.ArrayIndex);
		}
		else *Leaf.Property->ContainerPtrToValuePtr<TValue>(Leaf.Container, Leaf.ArrayIndex) = Value;
		if (const auto Validated = ValidatePropertyEditValue(
			Draft.GetRootProperty(), Draft.GetRootContainer(), Draft.GetRootArrayIndex()); !Validated)
			return Reject(OutError, ToString(Validated.error()));

		if (const auto Captured = Draft.Capture(Proposed); !Captured)
			return Reject(OutError, FormatPropertyValueDraftError(Captured.error()));
		return true;
	}

	auto MakePropertyHandle(FPropertyEditTarget Target) -> std::shared_ptr<IPropertyHandle>
	{
		return std::make_shared<FPropertyHandleBase>(std::move(Target));
	}

	auto MakePropertyHandle(DObject& Object, FName Member, uint32 ArrayIndex) -> std::shared_ptr<IPropertyHandle>
	{
		return std::make_shared<FPropertyHandleBase>(Object, Member, ArrayIndex);
	}

	FPropertyHandleBase::FPropertyHandleBase(DObject& InObject, FName InMember, std::optional<uint32> InArrayIndex)
		: Object(&InObject), Member(InMember), ArrayIndex(InArrayIndex)
	{}

	FPropertyHandleBase::FPropertyHandleBase(FPropertyEditTarget Target)
		: Object(Target.Object), PathTarget(std::move(Target))
	{}

	auto FPropertyHandleBase::ResolveMember(DObject*& OutOwner) const -> const FProperty*
	{
		const auto Target = GetLayoutProperty();
		OutOwner = Target.Object;
		if (!Target.Property || (!ArrayIndex && Target.Property->GetArrayDim() > 1)) return nullptr;
		return Target.Property;
	}

	auto FPropertyHandleBase::GetValue(int32& OutValue) const -> FPropertyAccess::Result
	{
		return ReadValue(OutValue) ? FPropertyAccess::Success : FPropertyAccess::Fail;
	}

	auto FPropertyHandleBase::GetValue(float& OutValue) const -> FPropertyAccess::Result
	{
		return ReadValue(OutValue) ? FPropertyAccess::Success : FPropertyAccess::Fail;
	}

	auto FPropertyHandleBase::GetValue(double& OutValue) const -> FPropertyAccess::Result
	{
		return ReadValue(OutValue) ? FPropertyAccess::Success : FPropertyAccess::Fail;
	}

	auto FPropertyHandleBase::GetValue(bool& OutValue) const -> FPropertyAccess::Result
	{
		return ReadValue(OutValue) ? FPropertyAccess::Success : FPropertyAccess::Fail;
	}

	auto FPropertyHandleBase::GetValue(FPropertyEnumValue& OutValue) const -> FPropertyAccess::Result
	{
		return ReadValue(OutValue) ? FPropertyAccess::Success : FPropertyAccess::Fail;
	}

	auto FPropertyHandleBase::GetValue(FObjectKey& OutValue) const -> FPropertyAccess::Result
	{
		return ReadValue(OutValue) ? FPropertyAccess::Success : FPropertyAccess::Fail;
	}

	auto FPropertyHandleBase::GetValue(FSoftObjectPath& OutValue) const -> FPropertyAccess::Result
	{
		return ReadValue(OutValue) ? FPropertyAccess::Success : FPropertyAccess::Fail;
	}

	auto FPropertyHandleBase::GetValue(FWeakObjectPtr& OutValue) const -> FPropertyAccess::Result
	{
		return ReadValue(OutValue) ? FPropertyAccess::Success : FPropertyAccess::Fail;
	}

	auto FPropertyHandleBase::GetValue(FVector2& OutValue) const -> FPropertyAccess::Result
	{
		return ReadValue(OutValue) ? FPropertyAccess::Success : FPropertyAccess::Fail;
	}

	auto FPropertyHandleBase::GetValue(FVector3& OutValue) const -> FPropertyAccess::Result
	{
		return ReadValue(OutValue) ? FPropertyAccess::Success : FPropertyAccess::Fail;
	}

	auto FPropertyHandleBase::GetValue(FVector4& OutValue) const -> FPropertyAccess::Result
	{
		return ReadValue(OutValue) ? FPropertyAccess::Success : FPropertyAccess::Fail;
	}

	auto FPropertyHandleBase::GetValue(FLinearColor& OutValue) const -> FPropertyAccess::Result
	{
		return ReadValue(OutValue) ? FPropertyAccess::Success : FPropertyAccess::Fail;
	}


	template<typename TValue>
	auto FPropertyHandleBase::ReadValue(TValue& OutValue) const -> bool
	{
		FResolvedPropertyValue Resolved;
		if (PathTarget)
		{
			if (!ResolveBoundPath(Object.Get(), ResolveTarget(), Resolved)) return false;
		}
		else
		{
			DObject* Owner = nullptr;
			const auto* Property = ResolveMember(Owner);
			Resolved = {Property, Owner, ArrayIndex.value_or(0)};
		}
		if (!MatchesValueType<TValue>(Resolved.Property)) return false;
		if constexpr (std::is_same_v<TValue, FPropertyEnumValue>)
		{
			const auto* Field = static_cast<const FEnumProperty*>(Resolved.Property);
			OutValue = {Field->GetEnum(), Field->GetValueAsUInt64(Resolved.Container, Resolved.ArrayIndex)};
		}
		else if constexpr (std::is_same_v<TValue, FSoftObjectPath>)
		{
			const auto* Reference = static_cast<const FSoftObjectProperty*>(Resolved.Property)
				->GetSoftObjectPtr(Resolved.Container, Resolved.ArrayIndex);
			if (!Reference) return false;
			OutValue = Reference->ToSoftObjectPath();
		}
		else if constexpr (std::is_same_v<TValue, FWeakObjectPtr>)
		{
			const auto* Reference = static_cast<const FWeakObjectProperty*>(Resolved.Property)
				->GetWeakObjectPtr(Resolved.Container, Resolved.ArrayIndex);
			if (!Reference) return false;
			OutValue = *Reference;
		}
		else if constexpr (std::is_same_v<TValue, FObjectKey>)
			OutValue = FObjectKey(static_cast<const FObjectProperty*>(Resolved.Property)->GetObjectPropertyValue(
				Resolved.Container, Resolved.ArrayIndex));
		else OutValue = *Resolved.Property->ContainerPtrToValuePtr<TValue>(Resolved.Container, Resolved.ArrayIndex);
		return true;
	}

	auto FPropertyHandleBase::IsEditable() const -> bool
	{
		if (PathTarget)
		{
			const auto Target = ResolveTarget();
			FResolvedPropertyValue Leaf;
			return ResolveBoundPath(Object.Get(), Target, Leaf) && IsEditablePath(Target) && IsSupportedMember(Target.LeafProperty);
		}
		DObject* Owner = nullptr;
		const auto* Property = ResolveMember(Owner);
		return Owner && IsSupportedMember(Property) && Owner->CanEditChange(Property);
	}

	auto FPropertyHandleBase::ResolveTarget() const -> FPropertyEditTarget
	{
		if (PathTarget)
		{
			auto Target = *PathTarget;
			Target.Object = Object.Get();
			if (!Target.ResolveArrayRow()) Target.Object = nullptr;
			return Target;
		}
		DObject* Owner = nullptr;
		const auto* Property = ResolveMember(Owner);
		return FPropertyEditTarget::ForMember(Owner, IsSupportedMember(Property) ? Property : nullptr, ArrayIndex.value_or(0));
	}

	auto FPropertyHandleBase::GetLayoutProperty() const -> FLayoutProperty
	{
		if (PathTarget)
		{
			const auto Target = ResolveTarget();
			if (Target.Path.size() != 1 || !Target.Validate() || Target.SnapshotContainer != Target.Object
				|| Target.SnapshotProperty != Target.MemberProperty) return {};
			auto* Property = Target.Object->GetClass()->FindPropertyByName(Target.MemberProperty->NamePrivate);
			if (Property != Target.MemberProperty) return {};
			return {Target.Object, Property, Target.SnapshotArrayIndex};
		}
		auto* Owner = Object.Get();
		auto* Property = Owner ? Owner->GetClass()->FindPropertyByName(Member) : nullptr;
		if (Property && ArrayIndex.value_or(0) >= Property->GetArrayDim()) Property = nullptr;
		return {Owner, Property, ArrayIndex};
	}

	auto FPropertyHandleBase::SetValue(const int32& Value, EPropertyValueSetFlags::Type Flags) -> FPropertyAccess::Result
	{
		return SetValueWithFlags(Value, Flags);
	}

	auto FPropertyHandleBase::SetValue(const float& Value, EPropertyValueSetFlags::Type Flags) -> FPropertyAccess::Result
	{
		return SetValueWithFlags(Value, Flags);
	}

	auto FPropertyHandleBase::SetValue(const double& Value, EPropertyValueSetFlags::Type Flags) -> FPropertyAccess::Result
	{
		return SetValueWithFlags(Value, Flags);
	}

	auto FPropertyHandleBase::SetValue(const bool& Value, EPropertyValueSetFlags::Type Flags) -> FPropertyAccess::Result
	{
		return SetValueWithFlags(Value, Flags);
	}

	auto FPropertyHandleBase::SetValue(const FPropertyEnumValue& Value, EPropertyValueSetFlags::Type Flags) -> FPropertyAccess::Result
	{
		return SetValueWithFlags(Value, Flags);
	}

	auto FPropertyHandleBase::SetValue(const FObjectKey& Value, EPropertyValueSetFlags::Type Flags) -> FPropertyAccess::Result
	{
		return SetValueWithFlags(Value, Flags);
	}

	auto FPropertyHandleBase::SetValue(const FSoftObjectPath& Value, EPropertyValueSetFlags::Type Flags) -> FPropertyAccess::Result
	{
		return SetValueWithFlags(Value, Flags);
	}

	auto FPropertyHandleBase::SetValue(const FWeakObjectPtr& Value, EPropertyValueSetFlags::Type Flags) -> FPropertyAccess::Result
	{
		return SetValueWithFlags(Value, Flags);
	}

	auto FPropertyHandleBase::SetValue(const FVector2& Value, EPropertyValueSetFlags::Type Flags) -> FPropertyAccess::Result
	{
		return SetValueWithFlags(Value, Flags);
	}

	auto FPropertyHandleBase::SetValue(const FVector3& Value, EPropertyValueSetFlags::Type Flags) -> FPropertyAccess::Result
	{
		return SetValueWithFlags(Value, Flags);
	}

	auto FPropertyHandleBase::SetValue(const FVector4& Value, EPropertyValueSetFlags::Type Flags) -> FPropertyAccess::Result
	{
		return SetValueWithFlags(Value, Flags);
	}

	auto FPropertyHandleBase::SetValue(const FLinearColor& Value, EPropertyValueSetFlags::Type Flags) -> FPropertyAccess::Result
	{
		return SetValueWithFlags(Value, Flags);
	}

	auto FPropertyHandleBase::SetStructValue(const DStruct* Type, const void* Value, EPropertyValueSetFlags::Type Flags) -> FPropertyAccess::Result
	{
		return SetValueWithFlags(FStructValue{Type, Value}, Flags);
	}

	static auto PreparePropertyWrite(const FPropertyEditTarget& Target, DObject* Owner,
		EPropertyValueSetFlags::Type Flags, std::optional<FScopedTransaction>& Scope) -> bool
	{
		if (!CanApplyEditorEdit() || !FPropertyEditSession::CanPublish()) return false;
		const bool bTransactional = !Target.SnapshotProperty->HasAnyPropertyFlags(EPropertyFlags::NonTransactional);
		Scope.emplace("ReflectedProperty", std::format("Edit {}", Target.MemberProperty->NamePrivate),
			Owner, bTransactional && !(Flags & EPropertyValueSetFlags::NotTransactable));
		if (!CanApplyEditorEdit() || !IsValid(Owner)) return false;
		const auto Recording = ResolveEditorTransactor(false);
		if (!Recording) return false;
		if (!bTransactional || !*Recording) return true;
		if (!Owner->IsTemplateObject()) Owner->SetFlags(EObjectFlags::Transactional);
		return CanTransactObject(*Owner) && Owner->HasAnyObjectFlags(EObjectFlags::Transactional);
	}

	auto FPropertyHandleBase::FinishInteractiveChange() -> void
	{
		if (const auto Target = ResolveTarget(); Target.Object) NotifyValueSet(Target, EPropertyValueSetFlags::DefaultFlags, false);
	}

	auto FPropertyHandleBase::SetValueFromSnapshot(const FPropertyValueSnapshot& Value, EPropertyValueSetFlags::Type Flags)
		-> std::expected<bool, EPropertyWriteFailure>
	{
		return PublishValue(Flags, [&](const FPropertyEditTarget& Target, FPropertyValueSnapshotPayload& Before) -> std::expected<bool, std::string> {
			if (Value.GetPayload() == Before) return false;
			FPropertyValueDraft Draft(Target, &Value.GetPayload());
			return WriteDraft(Target, Draft, Flags, Before);
		});
	}

	auto FPropertyHandleBase::SetValueFromDraft(FPropertyValueDraft& Draft, EPropertyValueSetFlags::Type Flags)
		-> std::expected<bool, EPropertyWriteFailure>
	{
		auto Result = PublishValue(Flags, [&](const FPropertyEditTarget& Target, FPropertyValueSnapshotPayload& Before) {
			return WriteDraft(Target, Draft, Flags, Before);
		}, !Draft.IsCoordinateDraft());
		if (Result.value_or(false) && PathTarget && Draft.GetRenamedKey())
		{
			auto& Segment = PathTarget->Path[PathTarget->Path.size() - 2];
			Segment.MapKey = Draft.GetRenamedKey()->GetPayload();
			Segment.MapKeyData = SerializeMapPathKey(*Draft.GetRenamedKey());
		}
		return Result;
	}

	template<typename TWrite>
	auto FPropertyHandleBase::PublishValue(EPropertyValueSetFlags::Type Flags, TWrite&& Write, bool bCaptureSnapshot)
		-> std::expected<bool, EPropertyWriteFailure>
	{
		LastError.clear();
		auto Fail = [&](EPropertyWriteFailure Kind, std::string Message) {
			LastError = std::move(Message);
			return std::unexpected(Kind);
		};
		const TStrongObjectPtr<DObject> Owner(Object.Get());
		if (!Owner) return Fail(EPropertyWriteFailure::Access, "The reflected-property edit target is no longer live.");
		const auto Target = ResolveTarget();
		if (auto Valid = Target.Validate(); !Valid)
			return Fail(EPropertyWriteFailure::Access, FormatPropertyEditPathError(Valid.error()));
		if (GEditor && GEditor->IsShutdownRequested())
			return Fail(EPropertyWriteFailure::Access, "The editor is shutting down.");
		if (!IsEditablePath(Target)) return Fail(EPropertyWriteFailure::Access, "The property is no longer editable.");

		std::optional<FScopedTransaction> Scope;
		if (!PreparePropertyWrite(Target, Owner.Get(), Flags, Scope))
			return Fail(EPropertyWriteFailure::Access, "The property edit is unavailable.");
		if (!IsEditablePath(Target))
			return Fail(EPropertyWriteFailure::Access, "The property is no longer editable.");
		FPropertyValueSnapshotPayload Before;
		if (bCaptureSnapshot)
		{
			if (auto Capture = CapturePropertyValuePayload(Target.SnapshotProperty, Target.SnapshotContainer,
				Target.SnapshotArrayIndex, Before); !Capture)
				return Fail(EPropertyWriteFailure::Value, ToString(Capture.error()));
		}
		auto Result = Write(Target, Before);
		if (!Result) return Fail(EPropertyWriteFailure::Value, std::move(Result.error()));
		NotifyValueSet(Target, Flags, *Result);
		return *Result;
	}

	template<typename TValue>
	auto FPropertyHandleBase::SetValueWithFlags(const TValue& Value, EPropertyValueSetFlags::Type Flags) -> FPropertyAccess::Result
	{
		LastError.clear();
		auto Fail = [&](std::string_view Message) { LastError = Message; return FPropertyAccess::Fail; };
		if (!IsEditable()) return Fail("The property is unavailable or read-only.");
		const auto Target = ResolveTarget();
		if (!Target.Object || !Target.SnapshotProperty) return Fail("The property edit target is unavailable.");
		const TStrongObjectPtr<DObject> Owner(Target.Object);
		if (!Owner || (GEditor && GEditor->IsShutdownRequested()))
			return Fail("The property edit target is unavailable.");

		std::optional<FScopedTransaction> Scope;
		if (!PreparePropertyWrite(Target, Owner.Get(), Flags, Scope)) return Fail("The property edit is unavailable.");

		FPropertyValueSnapshotPayload Before;
		if (const auto Capture = CapturePropertyValuePayload(Target.SnapshotProperty, Target.SnapshotContainer,
			Target.SnapshotArrayIndex, Before); !Capture)
			return Fail(ToString(Capture.error()));
		FPropertyValueDraft Draft(Target, &Before);
		FPropertyValueSnapshotPayload Proposed;
		if (!PrepareTypedValue(Target, Value, Draft, Proposed, &LastError)) return FPropertyAccess::Fail;
		const bool bProposedChange = Proposed != Before;
		bool bChanged = false;
		if (bProposedChange)
		{
			auto Result = WriteDraft(Target, Draft, Flags, Before);
			if (!Result)
			{
				LastError = std::move(Result.error());
				return FPropertyAccess::Fail;
			}
			bChanged = *Result;
		}
		NotifyValueSet(Target, Flags, bChanged);
		return FPropertyAccess::Success;
	}
}
