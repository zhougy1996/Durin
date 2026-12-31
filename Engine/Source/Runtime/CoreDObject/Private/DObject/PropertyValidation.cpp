#include "DObject/PropertyValidation.h"

#include "DObject/Class.h"
#include "DObject/DurinPropertyTypes.h"
#include "DObject/ObjectPtr.h"
#include "DObject/SoftObjectPtr.h"
#include "DObject/WeakObjectPtr.h"
#include "PropertyStorage.h"

namespace Durin
{
	auto ValidateNativeProperty(const FProperty& Property, FNativePropertyValidationOptions Options) -> std::optional<FPropertyValidationError>
	{
		using E = EPropertyValidationError;
		auto Fail = [&](E Code, std::string Reason) -> std::optional<FPropertyValidationError> {
			return FPropertyValidationError{Code, Property.NamePrivate.ToString(), std::move(Reason)};
		};
		const auto Size = Property.GetValueSize(), Alignment = Property.GetValueAlignment();
		if (!Property.GetArrayDim() || !Size || !Alignment || (Alignment & (Alignment - 1))
			|| Size > Property.GetElementSize()) return Fail(E::InvalidStorage, "native value size/alignment is invalid or exceeds the element stride");
		auto Matches = [&](uint32 ExpectedSize, uint32 ExpectedAlignment) {
			return Size == ExpectedSize && Alignment == ExpectedAlignment;
		};
		if (const auto* EnumField = CastField<FEnumProperty>(&Property))
		{
			const auto* Enum = EnumField->GetEnum();
			if (!Enum) return Fail(E::MissingReferencedType, "enum descriptor is missing");
			const auto* Underlying = Private::EnumStorageOps(Enum);
			if (!Underlying || Enum->GetUnderlyingSize() != Size || !Matches(Underlying->ValueSize, Underlying->ValueAlignment))
				return Fail(E::InvalidStorage, "enum storage does not match its underlying native type");
		}
		else if (const auto* Reference = CastField<FObjectPropertyBase>(&Property))
		{
			if (!Reference->GetReferencedClass()) return Fail(E::MissingReferencedType, "referenced object class is missing");
			if (const auto* ObjectField = CastField<FObjectProperty>(Reference))
			{
				if (!Matches(ObjectField->IsObjectPtrWrapper() ? sizeof(TObjectPtr<DObject>) : sizeof(DObject*),
					ObjectField->IsObjectPtrWrapper() ? alignof(TObjectPtr<DObject>) : alignof(DObject*)))
					return Fail(E::InvalidStorage, "object pointer storage does not match its native representation");
				if (!ObjectField->HasObjectValueWriter()) return Fail(E::MissingValueOperations, "object value writer is missing");
			}
			else if (const auto* SoftObjectField = CastField<FSoftObjectProperty>(Reference))
			{
				if (!Matches(sizeof(TSoftObjectPtr<DObject>), alignof(TSoftObjectPtr<DObject>))) return Fail(E::InvalidStorage, "soft object storage does not match its native representation");
				if (!SoftObjectField->HasSoftValueAccessors()) return Fail(E::MissingValueOperations, "soft object accessors are missing");
			}
			else if (const auto* WeakObjectField = CastField<FWeakObjectProperty>(Reference))
			{
				if (!Matches(sizeof(TWeakObjectPtr<DObject>), alignof(TWeakObjectPtr<DObject>))) return Fail(E::InvalidStorage, "weak object storage does not match its native representation");
				if (!WeakObjectField->HasWeakValueAccessors()) return Fail(E::MissingValueOperations, "weak object accessors are missing");
			}
		}
		else if (const auto* StructField = CastField<FStructProperty>(&Property))
		{
			const auto* Struct = StructField->GetStruct();
			if (!Struct) return Fail(E::MissingReferencedType, "struct descriptor is missing");
		}
		else if (const auto* ArrayField = CastField<FArrayProperty>(&Property))
		{
			if (!ArrayField->GetInner()) return Fail(E::MissingContainerField, "array element property is missing");
		}
		else if (const auto* MapField = CastField<FMapProperty>(&Property))
		{
			if (!MapField->GetKeyProp() || !MapField->GetValueProp()) return Fail(E::MissingContainerField, "map key/value property is missing");
		}
		if (Options.RequireValueOperations && (!Property.HasValueLifecycle() || !Property.CanCopyConstructValue() || !Property.CanCopyAssignValue()))
			return Fail(E::MissingValueOperations, "native initialization, destruction or copy operations are missing");
		return {};
	}
}
