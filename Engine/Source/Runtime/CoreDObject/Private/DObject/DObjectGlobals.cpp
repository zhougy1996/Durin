#include "DObject/DObjectGlobals.h"
#include "Threading/RunnableThread.h"
#include "CoreGlobals.h"
#include "Misc/StringHelper.h"
#include "DObject/PropertyKindTraits.h"
#include "DObject/PropertyValidation.h"
#include "QualifiedTypeRegistry.h"
#include "Misc/CoreDelegates.h"
#include "Misc/Name.h"

#include "Modules/ModuleManager.h"
#include "DObject/Class.h"
#include "DObject/DObjectArray.h"
#include "DObject/DurinPropertyTypes.h"
#include "DObject/MathStructs.h"
#include "DObject/ObjectLifecycle.h"
#include "DObject/Package.h"
#include "GCReferenceSchema.h"

namespace Durin
{
	namespace
	{
		bool GDObjectRuntimePrepared = false;
		std::atomic_bool GDObjectInitialized = false;
		FDelegateHandle GDObjectExitHandle;

		auto GetGeneratedPropertyOwnerName(const FFieldVariant& Owner) -> std::string
		{
			if (DObject* Object = Owner.ToDObject())
			{
				if (const auto* Function = Cast<DFunction>(Object))
					return Function->GetOuterDClass()->GetQualifiedName().ToString() + "::" + Function->GetName();
				return Object->GetName();
			}
			if (FField* Field = Owner.ToField()) return GetGeneratedPropertyOwnerName(Field->GetOwnerVariant()) + "." + Field->NamePrivate.ToString();
			return "<null>";
		}

		auto GetExpectedPropertyLayout(DurinCodeGen::EPropertyGenFlags Kind) -> DurinCodeGen::EPropertyParamLayout
		{
			switch (Kind)
			{
			case DurinCodeGen::EPropertyGenFlags::Bool:
			case DurinCodeGen::EPropertyGenFlags::Int8:
			case DurinCodeGen::EPropertyGenFlags::Int16:
			case DurinCodeGen::EPropertyGenFlags::Int32:
			case DurinCodeGen::EPropertyGenFlags::Int64:
			case DurinCodeGen::EPropertyGenFlags::UInt8:
			case DurinCodeGen::EPropertyGenFlags::UInt16:
			case DurinCodeGen::EPropertyGenFlags::UInt32:
			case DurinCodeGen::EPropertyGenFlags::UInt64:
			case DurinCodeGen::EPropertyGenFlags::Float:
			case DurinCodeGen::EPropertyGenFlags::Double:
			case DurinCodeGen::EPropertyGenFlags::String:
			case DurinCodeGen::EPropertyGenFlags::Name:
			case DurinCodeGen::EPropertyGenFlags::Guid:
			case DurinCodeGen::EPropertyGenFlags::Byte:
				return DurinCodeGen::EPropertyParamLayout::Plain;
			case DurinCodeGen::EPropertyGenFlags::Enum: return DurinCodeGen::EPropertyParamLayout::Enum;
			case DurinCodeGen::EPropertyGenFlags::Object: return DurinCodeGen::EPropertyParamLayout::Object;
			case DurinCodeGen::EPropertyGenFlags::Array: return DurinCodeGen::EPropertyParamLayout::Array;
			case DurinCodeGen::EPropertyGenFlags::Map: return DurinCodeGen::EPropertyParamLayout::Map;
			case DurinCodeGen::EPropertyGenFlags::Struct: return DurinCodeGen::EPropertyParamLayout::Struct;
			case DurinCodeGen::EPropertyGenFlags::SoftObject: return DurinCodeGen::EPropertyParamLayout::SoftObject;
			case DurinCodeGen::EPropertyGenFlags::WeakObject: return DurinCodeGen::EPropertyParamLayout::WeakObject;
			case DurinCodeGen::EPropertyGenFlags::Blob: return DurinCodeGen::EPropertyParamLayout::Blob;
			case DurinCodeGen::EPropertyGenFlags::BulkData: return DurinCodeGen::EPropertyParamLayout::BulkData;
			case DurinCodeGen::EPropertyGenFlags::None: return DurinCodeGen::EPropertyParamLayout::Generic;
			default: return DurinCodeGen::EPropertyParamLayout::Invalid;
			}
		}

		auto IsValidValueOps(const DurinCodeGen::FPropertyValueOps& Ops) -> bool
		{
			return Ops.ValueSize > 0
				   && Ops.ValueAlignment > 0
				   && (Ops.ValueAlignment & (Ops.ValueAlignment - 1)) == 0
				   && Ops.InitializeValue
				   && Ops.DestroyValue
				   && Ops.CopyConstructValue
				   && Ops.CopyAssignValue;
		}

		auto HasTransientPropertyContext(const FFieldVariant& Owner, EPropertyFlags Flags) -> bool
		{
			if (EnumHasAnyFlags(Flags, EPropertyFlags::Transient)) return true;
			for (FField* Field = Owner.ToField(); Field; Field = Field->GetOwnerVariant().ToField())
			{
				// Generated property descriptors only nest fields beneath container properties.
				if (static_cast<FProperty*>(Field)->HasAnyPropertyFlags(EPropertyFlags::Transient)) return true;
			}
			return false;
		}

		auto SetValueOps(FProperty* Property, const DurinCodeGen::FPropertyValueOps& Ops) -> void
		{
			Property->SetValueLifecycle(
				Ops.ValueSize,
				Ops.ValueAlignment,
				Ops.InitializeValue,
				Ops.DestroyValue,
				Ops.CopyConstructValue,
				Ops.CopyAssignValue
			);
		}

		template<typename TValue, typename TProperty>
		auto ConstructPlainProperty(
			const FFieldVariant& Owner,
			const DurinCodeGen::FPropertyParamsBase* Params
		) -> std::shared_ptr<FProperty>
		{
			static_assert(sizeof(TValue) <= std::numeric_limits<uint16>::max());
			auto Property = std::make_shared<TProperty>(
				Owner,
				FName(Params->NameUTF8),
				EObjectFlags::NoFlags,
				Params->Flags,
				Params->ArrayDim,
				Params->Offset,
				static_cast<uint16>(sizeof(TValue)),
				Params->Kind,
				nullptr
			);
			SetValueOps(Property.get(), DurinCodeGen::MakePropertyValueOps<TValue>());
			return Property;
		}

		template<typename TValue>
		auto SetEnumValueOps(FProperty* Property) -> void
		{
			SetValueOps(Property, DurinCodeGen::MakePropertyValueOps<TValue>());
		}

		auto InstallEnumValueOps(
			FProperty* Property,
			DurinCodeGen::EEnumUnderlyingType UnderlyingType
		) -> bool
		{
			switch (UnderlyingType)
			{
			case DurinCodeGen::EEnumUnderlyingType::Int8: SetEnumValueOps<int8>(Property); return true;
			case DurinCodeGen::EEnumUnderlyingType::Int16: SetEnumValueOps<int16>(Property); return true;
			case DurinCodeGen::EEnumUnderlyingType::Int32: SetEnumValueOps<int32>(Property); return true;
			case DurinCodeGen::EEnumUnderlyingType::Int64: SetEnumValueOps<int64>(Property); return true;
			case DurinCodeGen::EEnumUnderlyingType::UInt8: SetEnumValueOps<uint8>(Property); return true;
			case DurinCodeGen::EEnumUnderlyingType::UInt16: SetEnumValueOps<uint16>(Property); return true;
			case DurinCodeGen::EEnumUnderlyingType::UInt32: SetEnumValueOps<uint32>(Property); return true;
			case DurinCodeGen::EEnumUnderlyingType::UInt64: SetEnumValueOps<uint64>(Property); return true;
			default: return false;
			}
		}

		auto IsMatchingEnumSize(DurinCodeGen::EEnumUnderlyingType UnderlyingType, uint16 UnderlyingSize) -> bool
		{
			switch (UnderlyingType)
			{
			case DurinCodeGen::EEnumUnderlyingType::Int8: return UnderlyingSize == sizeof(int8);
			case DurinCodeGen::EEnumUnderlyingType::Int16: return UnderlyingSize == sizeof(int16);
			case DurinCodeGen::EEnumUnderlyingType::Int32: return UnderlyingSize == sizeof(int32);
			case DurinCodeGen::EEnumUnderlyingType::Int64: return UnderlyingSize == sizeof(int64);
			case DurinCodeGen::EEnumUnderlyingType::UInt8: return UnderlyingSize == sizeof(uint8);
			case DurinCodeGen::EEnumUnderlyingType::UInt16: return UnderlyingSize == sizeof(uint16);
			case DurinCodeGen::EEnumUnderlyingType::UInt32: return UnderlyingSize == sizeof(uint32);
			case DurinCodeGen::EEnumUnderlyingType::UInt64: return UnderlyingSize == sizeof(uint64);
			default: return false;
			}
		}

		auto ExpectedMetadataNumericKind(const FProperty* Property) -> EPropertyMetadataNumericKind
		{
			if (!Property) return EPropertyMetadataNumericKind::None;
			const DurinCodeGen::EPropertyGenFlags Kind = Property->GetKind();
			if (DurinCodeGen::IsSignedIntegralKind(Kind)) return EPropertyMetadataNumericKind::Signed;
			if (DurinCodeGen::IsUnsignedIntegralKind(Kind)) return EPropertyMetadataNumericKind::Unsigned;
			if (Kind == DurinCodeGen::EPropertyGenFlags::Float) return EPropertyMetadataNumericKind::Float;
			if (Kind == DurinCodeGen::EPropertyGenFlags::Double) return EPropertyMetadataNumericKind::Double;
			switch (Kind)
			{
			case DurinCodeGen::EPropertyGenFlags::Struct:
			{
				const DStruct* Struct = static_cast<const FStructProperty*>(Property)->GetStruct();
				if (Struct == Z_Construct_DStruct_FVector2f()
					|| Struct == Z_Construct_DStruct_FVector3f()
					|| Struct == Z_Construct_DStruct_FVector4f()
					|| Struct == Z_Construct_DStruct_FQuatf()) return EPropertyMetadataNumericKind::Float;
				if (Struct == Z_Construct_DStruct_FVector2()
					|| Struct == Z_Construct_DStruct_FVector3()
					|| Struct == Z_Construct_DStruct_FVector4()
					|| Struct == Z_Construct_DStruct_FQuat()) return EPropertyMetadataNumericKind::Double;
				return EPropertyMetadataNumericKind::None;
			}
			default: return EPropertyMetadataNumericKind::None;
			}
		}

		template<typename T>
		auto MetadataNumbersFitIntegralProperty(const FPropertyMetadataParams& Metadata) -> bool
		{
			for (const FPropertyMetadataNumber* Number : {&Metadata.Step, &Metadata.ClampMin,
				&Metadata.ClampMax, &Metadata.UIMin, &Metadata.UIMax})
			{
				if (Number->Kind == EPropertyMetadataNumericKind::None) continue;
				if constexpr (std::is_signed_v<T>)
				{
					if (Number->Signed < std::numeric_limits<T>::min()
						|| Number->Signed > std::numeric_limits<T>::max()) return false;
				}
				else if (Number->Unsigned > std::numeric_limits<T>::max()) return false;
			}
			return true;
		}

		auto MetadataNumbersFitProperty(const FProperty* Property,
			const FPropertyMetadataParams& Metadata) -> bool
		{
			switch (Property->GetKind())
			{
			case DurinCodeGen::EPropertyGenFlags::Int8: return MetadataNumbersFitIntegralProperty<int8>(Metadata);
			case DurinCodeGen::EPropertyGenFlags::Int16: return MetadataNumbersFitIntegralProperty<int16>(Metadata);
			case DurinCodeGen::EPropertyGenFlags::Int32: return MetadataNumbersFitIntegralProperty<int32>(Metadata);
			case DurinCodeGen::EPropertyGenFlags::Int64: return MetadataNumbersFitIntegralProperty<int64>(Metadata);
			case DurinCodeGen::EPropertyGenFlags::UInt8: return MetadataNumbersFitIntegralProperty<uint8>(Metadata);
			case DurinCodeGen::EPropertyGenFlags::UInt16: return MetadataNumbersFitIntegralProperty<uint16>(Metadata);
			case DurinCodeGen::EPropertyGenFlags::UInt32: return MetadataNumbersFitIntegralProperty<uint32>(Metadata);
			case DurinCodeGen::EPropertyGenFlags::UInt64: return MetadataNumbersFitIntegralProperty<uint64>(Metadata);
			default: return true;
			}
		}

		template<typename T>
		auto MetadataNumberValue(const FPropertyMetadataNumber& Number) -> T
		{
			if constexpr (std::is_same_v<T, int64>) return Number.Signed;
			if constexpr (std::is_same_v<T, uint64>) return Number.Unsigned;
			if constexpr (std::is_same_v<T, float>) return Number.Float;
			return Number.Double;
		}

		template<typename T>
		auto ValidateMetadataNumbers(const FPropertyMetadataParams& Metadata) -> bool
		{
			auto Present = [](const FPropertyMetadataNumber& Number) {
				return Number.Kind != EPropertyMetadataNumericKind::None;
			};
			auto Finite = [](T Value) {
				if constexpr (std::is_floating_point_v<T>) return std::isfinite(Value);
				return true;
			};
			if (Present(Metadata.Step)
				&& (!Finite(MetadataNumberValue<T>(Metadata.Step)) || MetadataNumberValue<T>(Metadata.Step) <= T{})) return false;
			for (const FPropertyMetadataNumber* Number : {&Metadata.ClampMin, &Metadata.ClampMax, &Metadata.UIMin, &Metadata.UIMax})
				if (Present(*Number) && !Finite(MetadataNumberValue<T>(*Number))) return false;
			if (Present(Metadata.ClampMin) && Present(Metadata.ClampMax)
				&& MetadataNumberValue<T>(Metadata.ClampMin) > MetadataNumberValue<T>(Metadata.ClampMax)) return false;
			if (Present(Metadata.UIMin) && Present(Metadata.UIMax)
				&& MetadataNumberValue<T>(Metadata.UIMin) > MetadataNumberValue<T>(Metadata.UIMax)) return false;
			if (Present(Metadata.ClampMin) && Present(Metadata.UIMin)
				&& MetadataNumberValue<T>(Metadata.UIMin) < MetadataNumberValue<T>(Metadata.ClampMin)) return false;
			if (Present(Metadata.ClampMax) && Present(Metadata.UIMax)
				&& MetadataNumberValue<T>(Metadata.UIMax) > MetadataNumberValue<T>(Metadata.ClampMax)) return false;
			return true;
		}

		auto ValidateTypedMetadataRegistration(const FProperty* Property,
			const FPropertyMetadataParams* Metadata) -> bool
		{
			if (!Metadata) return true;
			if ((Metadata->DisplayName && Metadata->DisplayName[0] == '\0')
				|| (Metadata->ToolTip && Metadata->ToolTip[0] == '\0')
				|| (Metadata->Category && Metadata->Category[0] == '\0')) return false;
			if (Metadata->Units > EPropertyUnit::Kilometers || Metadata->Precision < -1) return false;

			const EPropertyMetadataNumericKind Expected = ExpectedMetadataNumericKind(Property);
			const bool bHasNumericMetadata = Metadata->Units != EPropertyUnit::None
				|| Metadata->Precision >= 0 || Metadata->Step.Kind != EPropertyMetadataNumericKind::None
				|| Metadata->ClampMin.Kind != EPropertyMetadataNumericKind::None
				|| Metadata->ClampMax.Kind != EPropertyMetadataNumericKind::None
				|| Metadata->UIMin.Kind != EPropertyMetadataNumericKind::None
				|| Metadata->UIMax.Kind != EPropertyMetadataNumericKind::None;
			if (!bHasNumericMetadata) return true;
			if (Expected == EPropertyMetadataNumericKind::None
				|| !Property->HasAnyPropertyFlags(EPropertyFlags::Edit)) return false;
			for (const FPropertyMetadataNumber* Number : {&Metadata->Step, &Metadata->ClampMin,
				&Metadata->ClampMax, &Metadata->UIMin, &Metadata->UIMax})
				if (Number->Kind != EPropertyMetadataNumericKind::None && Number->Kind != Expected) return false;
			if (!MetadataNumbersFitProperty(Property, *Metadata)) return false;
			if ((Expected == EPropertyMetadataNumericKind::Signed || Expected == EPropertyMetadataNumericKind::Unsigned)
				&& Metadata->Precision >= 0) return false;
			if (Expected == EPropertyMetadataNumericKind::Float && Metadata->Precision > 9) return false;
			if (Expected == EPropertyMetadataNumericKind::Double && Metadata->Precision > 17) return false;
			switch (Expected)
			{
			case EPropertyMetadataNumericKind::Signed: return ValidateMetadataNumbers<int64>(*Metadata);
			case EPropertyMetadataNumericKind::Unsigned: return ValidateMetadataNumbers<uint64>(*Metadata);
			case EPropertyMetadataNumericKind::Float: return ValidateMetadataNumbers<float>(*Metadata);
			case EPropertyMetadataNumericKind::Double: return ValidateMetadataNumbers<double>(*Metadata);
			default: return false;
			}
		}

		auto ValidateDeprecationRegistration(const FProperty* Property) -> bool
		{
			if (!Property->HasAnyPropertyFlags(EPropertyFlags::Deprecated)) return true;
			if (Property->HasAnyPropertyFlags(EPropertyFlags::Edit | EPropertyFlags::Transient)) return false;
			const std::string Name = Property->NamePrivate.ToString();
			return Name.size() > std::string_view("_DEPRECATED").size()
				&& Name.ends_with("_DEPRECATED");
		}

		auto ConstructGeneratedProperty(
			const FFieldVariant& Owner,
			const DurinCodeGen::FPropertyParamsBase* PropertyParams
		) -> std::shared_ptr<FProperty>
		{
			check(PropertyParams);
			FProperty* Property = nullptr;
			struct FPropertyTree
			{
				std::vector<std::shared_ptr<FProperty>> Children;
				std::shared_ptr<FProperty> Root;
			};
			auto Tree = std::make_shared<FPropertyTree>();
			auto Own = [&]<typename P>(P* Value) -> FProperty* {
				Tree->Root = std::shared_ptr<P>(Value);
				return Value;
			};
			auto Child = [&](const DurinCodeGen::FPropertyParamsBase* Params) -> FProperty* {
				auto Value = ConstructGeneratedProperty(FFieldVariant(Property), Params);
				auto* Result = Value.get();
				Tree->Children.push_back(std::move(Value));
				return Result;
			};
			const DurinCodeGen::EPropertyParamLayout ExpectedLayout = GetExpectedPropertyLayout(PropertyParams->Kind);
			if (PropertyParams->Layout != ExpectedLayout)
			{
				checkf(
					false,
					"PropertyRegistration.KindLayoutMismatch owner '{}' property '{}'.",
					GetGeneratedPropertyOwnerName(Owner),
					PropertyParams->NameUTF8 ? PropertyParams->NameUTF8 : "<null>"
				);
				return nullptr;
			}
			const bool bHasMutableAccessor = PropertyParams->MutableValueAccessor != nullptr;
			const bool bHasConstAccessor = PropertyParams->ConstValueAccessor != nullptr;
			if (bHasMutableAccessor != bHasConstAccessor || (bHasMutableAccessor && PropertyParams->Offset != 0))
			{
				checkf(false, "PropertyRegistration.AccessorPairMismatch owner '{}' property '{}'.", GetGeneratedPropertyOwnerName(Owner), PropertyParams->NameUTF8 ? PropertyParams->NameUTF8 : "<null>");
				return nullptr;
			}
			if ((PropertyParams->MetaData == nullptr) != (PropertyParams->NumMetaData == 0))
			{
				checkf(false, "PropertyRegistration.MetadataMismatch owner '{}' property '{}'.", GetGeneratedPropertyOwnerName(Owner), PropertyParams->NameUTF8 ? PropertyParams->NameUTF8 : "<null>");
				return nullptr;
			}
			if ((PropertyParams->LegacyNames == nullptr) != (PropertyParams->NumLegacyNames == 0))
			{
				checkf(false, "PropertyRegistration.LegacyNamesMismatch owner '{}' property '{}'.", GetGeneratedPropertyOwnerName(Owner), PropertyParams->NameUTF8 ? PropertyParams->NameUTF8 : "<null>");
				return nullptr;
			}

			switch (PropertyParams->Kind)
			{
			case DurinCodeGen::EPropertyGenFlags::Bool:
				Tree->Root = ConstructPlainProperty<bool, FBoolProperty>(Owner, PropertyParams);
				Property = Tree->Root.get();
				break;
			case DurinCodeGen::EPropertyGenFlags::String:
				Tree->Root = ConstructPlainProperty<std::string, FStringProperty>(Owner, PropertyParams);
				Property = Tree->Root.get();
				break;
			case DurinCodeGen::EPropertyGenFlags::Name:
				Tree->Root = ConstructPlainProperty<FName, FNameProperty>(Owner, PropertyParams);
				Property = Tree->Root.get();
				break;
			case DurinCodeGen::EPropertyGenFlags::Guid:
				Tree->Root = ConstructPlainProperty<FGuid, FGuidProperty>(Owner, PropertyParams);
				Property = Tree->Root.get();
				break;
			case DurinCodeGen::EPropertyGenFlags::Enum:
				{
					const auto* EnumParams = static_cast<const DurinCodeGen::FEnumPropertyParams*>(PropertyParams);
					DEnum* ReferencedEnum = EnumParams->EnumResolver ? EnumParams->EnumResolver() : nullptr;
					if (!ReferencedEnum || !IsMatchingEnumSize(ReferencedEnum->GetUnderlyingType(), ReferencedEnum->GetUnderlyingSize()))
					{
						checkf(false, "EnumPropertyRegistration.InvalidDescriptor owner '{}' property '{}'.", GetGeneratedPropertyOwnerName(Owner), PropertyParams->NameUTF8 ? PropertyParams->NameUTF8 : "<null>");
						return nullptr;
					}
					Property = Own(new FEnumProperty(
						Owner,
						FName(PropertyParams->NameUTF8),
						EObjectFlags::NoFlags,
						PropertyParams->Flags,
						PropertyParams->ArrayDim,
						PropertyParams->Offset,
						ReferencedEnum->GetUnderlyingSize(),
						PropertyParams->Kind,
						nullptr,
						ReferencedEnum
					));
					requiref(InstallEnumValueOps(Property, ReferencedEnum->GetUnderlyingType()),
						"A reflected enum property has an unsupported underlying type.");
					break;
				}
			case DurinCodeGen::EPropertyGenFlags::Object:
				{
					const auto* ObjectParams = static_cast<const DurinCodeGen::FObjectPropertyParams*>(PropertyParams);
					DClass* ExpectedClass = ObjectParams->ClassResolver ? ObjectParams->ClassResolver() : nullptr;
					const bool bValidStorage = ObjectParams->Storage == DurinCodeGen::FObjectPropertyParams::EStorage::Raw
											   || ObjectParams->Storage == DurinCodeGen::FObjectPropertyParams::EStorage::ObjectPtr;
					if (!ExpectedClass || !bValidStorage || !IsValidValueOps(ObjectParams->ValueOps)
						|| ObjectParams->ValueOps.ValueSize > std::numeric_limits<uint16>::max()
						|| !ObjectParams->ReadObjectValue || !ObjectParams->WriteObjectValue)
					{
						checkf(false, "ObjectPropertyRegistration.InvalidDescriptor owner '{}' property '{}'.", GetGeneratedPropertyOwnerName(Owner), PropertyParams->NameUTF8 ? PropertyParams->NameUTF8 : "<null>");
						return nullptr;
					}
					Property = Own(new FObjectProperty(
						Owner,
						FName(PropertyParams->NameUTF8),
						EObjectFlags::NoFlags,
						PropertyParams->Flags,
						PropertyParams->ArrayDim,
						PropertyParams->Offset,
						static_cast<uint16>(ObjectParams->ValueOps.ValueSize),
						PropertyParams->Kind,
						ExpectedClass,
						ObjectParams->Storage == DurinCodeGen::FObjectPropertyParams::EStorage::ObjectPtr,
						ObjectParams->ReadObjectValue,
						ObjectParams->WriteObjectValue
					));
					SetValueOps(Property, ObjectParams->ValueOps);
					break;
				}
			case DurinCodeGen::EPropertyGenFlags::SoftObject:
				{
					const auto* SoftParams = static_cast<const DurinCodeGen::FSoftObjectPropertyParams*>(PropertyParams);
					const std::string OwnerName = GetGeneratedPropertyOwnerName(Owner);
					const char* PropertyName = PropertyParams->NameUTF8 ? PropertyParams->NameUTF8 : "<null>";
					DClass* ExpectedClass = SoftParams->ExpectedClassResolver ? SoftParams->ExpectedClassResolver() : nullptr;
					if (!ExpectedClass || !SoftParams->MutableSoftValueAccessor || !SoftParams->ConstSoftValueAccessor
						|| !IsValidValueOps(SoftParams->ValueOps)
						|| SoftParams->ValueOps.ValueSize > std::numeric_limits<uint16>::max())
					{
						checkf(false, "SoftObjectPropertyRegistration.InvalidDescriptor owner '{}' property '{}'.", OwnerName, PropertyName);
						return nullptr;
					}
					Property = Own(new FSoftObjectProperty(
						Owner,
						FName(PropertyParams->NameUTF8),
						EObjectFlags::NoFlags,
						PropertyParams->Flags,
						PropertyParams->ArrayDim,
						PropertyParams->Offset,
						static_cast<uint16>(SoftParams->ValueOps.ValueSize),
						ExpectedClass,
						SoftParams->MutableSoftValueAccessor,
						SoftParams->ConstSoftValueAccessor
					));
					SetValueOps(Property, SoftParams->ValueOps);
					break;
				}
			case DurinCodeGen::EPropertyGenFlags::WeakObject:
				{
					const auto* WeakParams = static_cast<const DurinCodeGen::FWeakObjectPropertyParams*>(PropertyParams);
					const std::string OwnerName = GetGeneratedPropertyOwnerName(Owner);
					const char* PropertyName = PropertyParams->NameUTF8 ? PropertyParams->NameUTF8 : "<null>";
					DClass* ExpectedClass = WeakParams->ExpectedClassResolver ? WeakParams->ExpectedClassResolver() : nullptr;
					if (!HasTransientPropertyContext(Owner, PropertyParams->Flags))
					{
						checkf(false, "WeakObjectPropertyRegistration.NonTransient owner '{}' property '{}'.", OwnerName, PropertyName);
						return nullptr;
					}
					if (!ExpectedClass || !WeakParams->MutableWeakValueAccessor || !WeakParams->ConstWeakValueAccessor
						|| !IsValidValueOps(WeakParams->ValueOps)
						|| WeakParams->ValueOps.ValueSize > std::numeric_limits<uint16>::max())
					{
						checkf(false, "WeakObjectPropertyRegistration.InvalidDescriptor owner '{}' property '{}'.", OwnerName, PropertyName);
						return nullptr;
					}
					Property = Own(new FWeakObjectProperty(
						Owner, FName(PropertyParams->NameUTF8), EObjectFlags::NoFlags,
						PropertyParams->Flags, PropertyParams->ArrayDim, PropertyParams->Offset,
						static_cast<uint16>(WeakParams->ValueOps.ValueSize), ExpectedClass,
						WeakParams->MutableWeakValueAccessor, WeakParams->ConstWeakValueAccessor));
					SetValueOps(Property, WeakParams->ValueOps);
					break;
				}
			case DurinCodeGen::EPropertyGenFlags::Struct:
				{
					const auto* StructParams = static_cast<const DurinCodeGen::FStructPropertyParams*>(PropertyParams);
					const std::string OwnerName = GetGeneratedPropertyOwnerName(Owner);
					const char* PropertyName = PropertyParams->NameUTF8 ? PropertyParams->NameUTF8 : "<null>";
					if (!StructParams->StructResolver)
					{
						checkf(false, "StructPropertyRegistration.MissingResolver owner '{}' property '{}'.", OwnerName, PropertyName);
						return nullptr;
					}
					DStruct* ReferencedStruct = StructParams->StructResolver();
					if (!ReferencedStruct)
					{
						checkf(false, "StructPropertyRegistration.NullDescriptor owner '{}' property '{}'.", OwnerName, PropertyName);
						return nullptr;
					}
					if (ReferencedStruct->GetStructureSize() == 0 || ReferencedStruct->GetStructureSize() > std::numeric_limits<uint16>::max())
					{
						checkf(false, "StructPropertyRegistration.InvalidSize owner '{}' property '{}'.", OwnerName, PropertyName);
						return nullptr;
					}
					const uint32 Alignment = ReferencedStruct->GetMinAlignment();
					if (Alignment == 0 || (Alignment & (Alignment - 1)) != 0)
					{
						checkf(false, "StructPropertyRegistration.InvalidAlignment owner '{}' property '{}'.", OwnerName, PropertyName);
						return nullptr;
					}
					Property = Own(new FStructProperty(
						Owner,
						FName(PropertyParams->NameUTF8),
						EObjectFlags::NoFlags,
						PropertyParams->Flags,
						PropertyParams->ArrayDim,
						PropertyParams->Offset,
						ReferencedStruct
					));
					break;
				}
			case DurinCodeGen::EPropertyGenFlags::Array:
				{
					const auto* ArrayParams = static_cast<const DurinCodeGen::FArrayPropertyParams*>(PropertyParams);
					const FArrayOps* Ops = ArrayParams->OpsResolver ? ArrayParams->OpsResolver() : nullptr;
					if (!IsValidArrayOps(Ops) || !ArrayParams->InnerParams || Ops->ContainerSize > std::numeric_limits<uint16>::max())
					{
						checkf(false, "ArrayPropertyRegistration.InvalidDescriptor owner '{}' property '{}'.", GetGeneratedPropertyOwnerName(Owner), PropertyParams->NameUTF8 ? PropertyParams->NameUTF8 : "<null>");
						return nullptr;
					}
					Property = Own(new FArrayProperty(
						Owner,
						FName(PropertyParams->NameUTF8),
						EObjectFlags::NoFlags,
						PropertyParams->Flags,
						PropertyParams->ArrayDim,
						PropertyParams->Offset,
						static_cast<uint16>(Ops->ContainerSize),
						PropertyParams->Kind,
						nullptr,
						Ops
					));
					static_cast<FArrayProperty*>(Property)->SetInner(Child(ArrayParams->InnerParams));
					break;
				}
			case DurinCodeGen::EPropertyGenFlags::Map:
				{
					const auto* MapParams = static_cast<const DurinCodeGen::FMapPropertyParams*>(PropertyParams);
					if (MapParams->KeyParams && MapParams->KeyParams->Kind == DurinCodeGen::EPropertyGenFlags::WeakObject)
					{
						checkf(false, "MapPropertyRegistration.WeakKeyUnsupported owner '{}' property '{}'.", GetGeneratedPropertyOwnerName(Owner), PropertyParams->NameUTF8 ? PropertyParams->NameUTF8 : "<null>");
						return nullptr;
					}
					const FMapOps* Ops = MapParams->OpsResolver ? MapParams->OpsResolver() : nullptr;
					if (!IsValidMapOps(Ops) || !MapParams->KeyParams || !MapParams->ValueParams || Ops->ContainerSize > std::numeric_limits<uint16>::max())
					{
						checkf(false, "MapPropertyRegistration.InvalidDescriptor owner '{}' property '{}'.", GetGeneratedPropertyOwnerName(Owner), PropertyParams->NameUTF8 ? PropertyParams->NameUTF8 : "<null>");
						return nullptr;
					}
					Property = Own(new FMapProperty(
						Owner,
						FName(PropertyParams->NameUTF8),
						EObjectFlags::NoFlags,
						PropertyParams->Flags,
						PropertyParams->ArrayDim,
						PropertyParams->Offset,
						static_cast<uint16>(Ops->ContainerSize),
						PropertyParams->Kind,
						nullptr,
						Ops
					));
					FProperty* KeyProperty = Child(MapParams->KeyParams);
					if (KeyProperty && KeyProperty->GetKind() == DurinCodeGen::EPropertyGenFlags::WeakObject)
					{
						checkf(false, "MapPropertyRegistration.WeakKeyUnsupported owner '{}' property '{}'.", GetGeneratedPropertyOwnerName(Owner), PropertyParams->NameUTF8 ? PropertyParams->NameUTF8 : "<null>");
						return nullptr;
					}
					static_cast<FMapProperty*>(Property)->SetKeyProp(KeyProperty);
					static_cast<FMapProperty*>(Property)->SetValueProp(Child(MapParams->ValueParams));
					break;
				}
			case DurinCodeGen::EPropertyGenFlags::Int8:
				Tree->Root = ConstructPlainProperty<int8, FNumericProperty>(Owner, PropertyParams);
				Property = Tree->Root.get();
				break;
			case DurinCodeGen::EPropertyGenFlags::Int16:
				Tree->Root = ConstructPlainProperty<int16, FNumericProperty>(Owner, PropertyParams);
				Property = Tree->Root.get();
				break;
			case DurinCodeGen::EPropertyGenFlags::Int32:
				Tree->Root = ConstructPlainProperty<int32, FNumericProperty>(Owner, PropertyParams);
				Property = Tree->Root.get();
				break;
			case DurinCodeGen::EPropertyGenFlags::Int64:
				Tree->Root = ConstructPlainProperty<int64, FNumericProperty>(Owner, PropertyParams);
				Property = Tree->Root.get();
				break;
			case DurinCodeGen::EPropertyGenFlags::UInt8:
				Tree->Root = ConstructPlainProperty<uint8, FNumericProperty>(Owner, PropertyParams);
				Property = Tree->Root.get();
				break;
			case DurinCodeGen::EPropertyGenFlags::UInt16:
				Tree->Root = ConstructPlainProperty<uint16, FNumericProperty>(Owner, PropertyParams);
				Property = Tree->Root.get();
				break;
			case DurinCodeGen::EPropertyGenFlags::UInt32:
				Tree->Root = ConstructPlainProperty<uint32, FNumericProperty>(Owner, PropertyParams);
				Property = Tree->Root.get();
				break;
			case DurinCodeGen::EPropertyGenFlags::UInt64:
				Tree->Root = ConstructPlainProperty<uint64, FNumericProperty>(Owner, PropertyParams);
				Property = Tree->Root.get();
				break;
			case DurinCodeGen::EPropertyGenFlags::Byte:
				Tree->Root = ConstructPlainProperty<std::byte, FProperty>(Owner, PropertyParams);
				Property = Tree->Root.get();
				break;
			case DurinCodeGen::EPropertyGenFlags::Blob:
				{
					const auto* BlobParams = static_cast<const DurinCodeGen::FBlobPropertyParams*>(PropertyParams);
					if (!IsValidValueOps(BlobParams->ValueOps)
						|| BlobParams->ValueOps.ValueSize > std::numeric_limits<uint16>::max())
					{
						checkf(false, "BlobPropertyRegistration.InvalidDescriptor owner '{}' property '{}'.",
							GetGeneratedPropertyOwnerName(Owner),
							PropertyParams->NameUTF8 ? PropertyParams->NameUTF8 : "<null>");
						return nullptr;
					}
					Property = Own(new FProperty(
						Owner, FName(PropertyParams->NameUTF8), EObjectFlags::NoFlags,
						PropertyParams->Flags, PropertyParams->ArrayDim, PropertyParams->Offset,
						static_cast<uint16>(BlobParams->ValueOps.ValueSize), PropertyParams->Kind, nullptr));
					SetValueOps(Property, BlobParams->ValueOps);
					break;
				}
			case DurinCodeGen::EPropertyGenFlags::BulkData:
				{
					const auto* BulkParams = static_cast<const DurinCodeGen::FBulkDataPropertyParams*>(PropertyParams);
					if (!IsValidValueOps(BulkParams->Ops.ValueOps)
						|| BulkParams->Ops.ValueOps.ValueSize > std::numeric_limits<uint16>::max()
						|| !BulkParams->Ops.SerializeValue || !BulkParams->Ops.IdenticalValue)
					{
						checkf(false, "BulkDataPropertyRegistration.InvalidDescriptor owner '{}' property '{}'.",
							GetGeneratedPropertyOwnerName(Owner),
							PropertyParams->NameUTF8 ? PropertyParams->NameUTF8 : "<null>");
						return nullptr;
					}
					Property = Own(new FProperty(
						Owner, FName(PropertyParams->NameUTF8), EObjectFlags::NoFlags,
						PropertyParams->Flags, PropertyParams->ArrayDim, PropertyParams->Offset,
						static_cast<uint16>(BulkParams->Ops.ValueOps.ValueSize),
						PropertyParams->Kind, nullptr));
					SetValueOps(Property, BulkParams->Ops.ValueOps);
					Property->SetBulkDataOperations(
						BulkParams->Ops.SerializeValue, BulkParams->Ops.IdenticalValue);
					break;
				}
			case DurinCodeGen::EPropertyGenFlags::Float:
				Tree->Root = ConstructPlainProperty<float, FNumericProperty>(Owner, PropertyParams);
				Property = Tree->Root.get();
				break;
			case DurinCodeGen::EPropertyGenFlags::Double:
				Tree->Root = ConstructPlainProperty<double, FNumericProperty>(Owner, PropertyParams);
				Property = Tree->Root.get();
				break;
			case DurinCodeGen::EPropertyGenFlags::None:
				{
					const auto* GenericParams = static_cast<const DurinCodeGen::FGenericPropertyParams*>(PropertyParams);
					if (GenericParams->ElementSize == 0 || !IsValidValueOps(GenericParams->ValueOps)
						|| GenericParams->ValueOps.ValueSize > GenericParams->ElementSize)
					{
						checkf(false, "GenericPropertyRegistration.InvalidDescriptor owner '{}' property '{}'.", GetGeneratedPropertyOwnerName(Owner), PropertyParams->NameUTF8 ? PropertyParams->NameUTF8 : "<null>");
						return nullptr;
					}
					Property = Own(new FProperty(
						Owner,
						FName(PropertyParams->NameUTF8),
						EObjectFlags::NoFlags,
						PropertyParams->Flags,
						PropertyParams->ArrayDim,
						PropertyParams->Offset,
						GenericParams->ElementSize,
						PropertyParams->Kind,
						nullptr
					));
					SetValueOps(Property, GenericParams->ValueOps);
					break;
				}
			default:
				check(false);
				return nullptr;
			}

			if (!ValidateTypedMetadataRegistration(Property, PropertyParams->TypedMetadata))
			{
				checkf(false, "PropertyRegistration.InvalidTypedMetadata owner '{}' property '{}'.",
					GetGeneratedPropertyOwnerName(Owner), PropertyParams->NameUTF8 ? PropertyParams->NameUTF8 : "<null>");
				Tree->Root.reset();
				return nullptr;
			}
			if (!ValidateDeprecationRegistration(Property))
			{
				checkf(false, "PropertyRegistration.InvalidDeprecation owner '{}' property '{}'.",
					GetGeneratedPropertyOwnerName(Owner), PropertyParams->NameUTF8 ? PropertyParams->NameUTF8 : "<null>");
				Tree->Root.reset();
				return nullptr;
			}
			Property->SetValueAccessors(PropertyParams->MutableValueAccessor, PropertyParams->ConstValueAccessor);
			Property->SetTypedMetadata(PropertyParams->TypedMetadata);
			Property->InitializeDeprecation();
			if (PropertyParams->Kind == DurinCodeGen::EPropertyGenFlags::Array)
			{
				const FArrayOps& Ops = static_cast<FArrayProperty*>(Property)->GetOps();
				Property->SetValueLifecycle(Ops.ContainerSize, Ops.ContainerAlignment, Ops.Initialize, Ops.Destroy,
					Ops.CopyConstruct, Ops.CopyAssign);
			}
			else if (PropertyParams->Kind == DurinCodeGen::EPropertyGenFlags::Map)
			{
				const FMapOps& Ops = static_cast<FMapProperty*>(Property)->GetOps();
				Property->SetValueLifecycle(Ops.ContainerSize, Ops.ContainerAlignment, Ops.Initialize, Ops.Destroy,
					Ops.CopyConstruct, Ops.CopyAssign);
			}
			for (size_t Index = 0; PropertyParams->MetaData && Index < PropertyParams->NumMetaData; ++Index)
			{
				const DurinCodeGen::FMetaDataPair& Pair = PropertyParams->MetaData[Index];
				if (Pair.Key && Pair.Key[0] != '\0') Property->SetMetaData(FName(Pair.Key), Pair.Value ? Pair.Value : "");
			}
			Property->SetLegacyNames(std::span(PropertyParams->LegacyNames, PropertyParams->NumLegacyNames));
			if (PropertyParams->NativeValueOps.ValueSize) SetValueOps(Property, PropertyParams->NativeValueOps);
			if (const auto Error = ValidateNativeProperty(*Property))
			{
				checkf(false, "PropertyRegistration.InvalidNativeStorage owner '{}' property '{}': {}",
					GetGeneratedPropertyOwnerName(Owner), Error->PropertyPath, Error->Reason);
				return nullptr;
			}
			return {std::move(Tree), Property};
		}
	} // namespace

	auto DurinCodeGen::ConstructDFunction(DClass* Owner, const FFunctionParams& Params) -> DFunction*
	{
		require(Owner && Params.Name && *Params.Name);
		// Construction owns all fields before the object becomes visible to GC.
		auto Function = std::unique_ptr<DFunction>(new DFunction(Owner, Params));
		Function->RegisterMetadata();
		return Function.release();
	}

	auto DurinCodeGen::ConstructProperties(DStructBase& Owner, const FPropertyParamsBase* const* Properties, size_t NumProperties) -> void
	{
		Owner.CheckPropertiesMutable();
		require(!NumProperties || Properties);
		for (size_t Index = 0; Index < NumProperties; ++Index)
		{
			require(Properties[Index]);
			Owner.AddOwnedProperty(ConstructProperty(FFieldVariant(&Owner), *Properties[Index]));
		}
	}

	auto DurinCodeGen::ConstructProperty(const FFieldVariant& Owner, const FPropertyParamsBase& Params) -> std::shared_ptr<FProperty>
	{
        auto Property = ConstructGeneratedProperty(Owner, &Params);
        if (Property)
        {
            const auto ReadWrite = Property->HasAnyPropertyFlags(EPropertyFlags::ScriptReadWrite);
            require(!ReadWrite || !Property->HasAnyPropertyFlags(EPropertyFlags::ScriptReadOnly | EPropertyFlags::ReadOnly | EPropertyFlags::NonTransactional));
            if (ReadWrite && Owner.IsDObject() && Cast<DClass>(Owner.ToDObject()))
                require(Property->HasAnyPropertyFlags(EPropertyFlags::Edit));
            FScriptExposure Name; Name.Name = Property->GetMetaData("ScriptName"); require(Name.Validate());
        }
        return Property;
	}

	auto FObjectInitializer::Get() -> const FObjectInitializer&
	{
		static thread_local FObjectInitializer Instance;
		return Instance;
	}

	static auto ShutdownDObject() -> void
	{
		FCoreDelegates::OnExit.Remove(std::exchange(GDObjectExitHandle, {}));
		FModuleManager::Get().SetProcessLoadedObjectsCallback({});
		if (IsDObjectInitialized())
		{
			ReleaseClassDefaultObjects();
			ReleaseDStructDefaults();
		}
		CollectGarbage(EObjectFlags::NoFlags);
		// Collect objects that lost their last reference during the first purge.
		CollectGarbage(EObjectFlags::NoFlags);
		CheckNoDeferredDestroyObjects("shutdown object destruction");
		GDObjectInitialized.store(false, std::memory_order_release);
	}

	auto InitDObject() -> void
	{
		requiref(IsFNameInitialized() && !GDObjectRuntimePrepared,
			"InitDObject must run once after FNameInit.");
		GetTransientPackage();
		FModuleManager::Get().SetProcessLoadedObjectsCallback(ProcessNewlyLoadedDObjects);
		GDObjectExitHandle = FCoreDelegates::OnExit.AddStatic(ShutdownDObject);
		GDObjectRuntimePrepared = true;
	}

	auto InitializeDObjectClasses() -> void
	{
		requiref(GDObjectExitHandle.IsValid() && !IsDObjectInitialized(),
			"InitializeDObjectClasses must run once after InitDObject.");
		ProcessNewlyLoadedDObjects();
		DObjectProcessRegistrants();
		FModuleManager::Get().StartProcessingNewlyLoadedObjects();
		GDObjectInitialized.store(true, std::memory_order_release);
	}

	auto IsDObjectInitialized() -> bool
	{
		return GDObjectInitialized.load(std::memory_order_acquire);
	}

	static auto StaticAllocateObject(DClass* Class, DObject* Outer, FName Name, size_t Size) -> DObject*
	{
		require(Class);
		const size_t Alignment = Class->GetMinAlignment();
		require(Alignment && (Alignment & (Alignment - 1)) == 0);
		// Match the allocation selected by the native type's virtual deleting destructor.
		DObject* Obj = static_cast<DObject*>(Alignment > __STDCPP_DEFAULT_NEW_ALIGNMENT__
			? ::operator new(Size, std::align_val_t(Alignment)) : ::operator new(Size));
		assert(Obj && "Memory allocation failed");
		new (Obj) DObject(Class, Outer, Name);

		return Obj;
	}

	auto MakeUniqueObjectName(const DObject* Outer, const DClass* Class, FName BaseName) -> FName
	{
		if (GIsGameThreadIdInitialized) CheckGameThread();
		check(Class);
		const std::string Base = BaseName.IsNone() ? Class->GetShortName() : BaseName.ToString();
		static uint64 NextNumber = 0;
		FName Candidate;
		do { Candidate = FName(std::format("{}_{}", Base, NextNumber++)); }
		while (!GDObjectArray.IsObjectNameAvailable(Outer, Candidate));
		return Candidate;
	}

	auto StaticConstructObject(const FStaticConstructObjectParameters& Params) -> DObject*
	{
		check(Params.Purpose != EObjectConstructionPurpose::ClassDefaultObject
			|| (Params.Class && Params.Outer == Params.Class));
		check(Params.Purpose != EObjectConstructionPurpose::ClassDefaultSubobject
			|| (Params.Outer && Params.Outer->IsClassDefaultObject()));
		requiref(Params.Outer || (Params.Class == DPackage::StaticClass() && !Params.Name.IsNone()),
			"Only an explicitly named root package can be constructed without an Outer (class {}, name {}).", Params.Class->GetName(), Params.Name.ToString());
		const FName Name = Params.Name.IsNone() ? MakeUniqueObjectName(Params.Outer, Params.Class) : Params.Name;
		DObject* Obj = nullptr;
		std::optional<uint32> ReusedSlot;
		size_t AllocationAlignment = Params.Class->GetMinAlignment();
		EObjectInternalFlags PreservedFlags = EObjectInternalFlags::None;
		struct FOverwriteScope
		{
			std::vector<FDObjectArray::FReconstruction>& Active;
			bool bEntered = false;
			~FOverwriteScope() { if (bEntered) Active.pop_back(); }
		} Overwrite{GDObjectArray.Reconstructing};

		if (Params.Outer && !Params.Name.IsNone())
		{
			requiref(std::ranges::none_of(Overwrite.Active, [&](const auto& Entry) {
				return Entry.Outer == Params.Outer && Entry.Name == Params.Name;
			}), "Recursive construction while overwriting '{}'.", Params.Name.ToString());
			Obj = GDObjectArray.FindObjectWithOuter(Params.Outer, Params.Name);
		}
		if (const auto* Package = Cast<DPackage>(Params.Outer); Package && Package->IsAssetPackage()
			&& Params.Purpose != EObjectConstructionPurpose::Generated && !EnumHasAnyFlags(Params.Flags, EObjectFlags::Transient))
		{
			if (const auto* Map = Package->GetMapAsset(); Map && Map != Obj && Params.Class->IsChildOf(Map->GetMapAssetBaseClass()))
				return nullptr;
		}
		if (Obj)
		{
			requiref(Obj->IsA(Params.Class), "Cannot replace an object of a different class at '{}'.", Obj->GetObjectPath());
			requiref(!Obj->IsTemplateObject() && !IsGarbageCollecting() && !Obj->HasAnyInternalFlags(
				EObjectInternalFlags::BeginDestroyed | EObjectInternalFlags::FinishDestroyed), "Cannot reconstruct '{}' during destruction.", Obj->GetObjectPath());
			Overwrite.Active.push_back({Params.Outer, Params.Name, Obj});
			Overwrite.bEntered = true;
			PreservedFlags = Obj->GetInternalFlags() & EObjectInternalFlags::RootSet;
			const size_t OldAlignment = Obj->GetClass()->GetMinAlignment();
			Obj->SetInternalFlags(EObjectInternalFlags::BeginDestroyed);
			Obj->BeginDestroy();
			while (!Obj->IsReadyForFinishDestroy()) std::this_thread::yield();
			Obj->FinishDestroy();
			Obj->SetInternalFlags(EObjectInternalFlags::FinishDestroyed);
			if (auto* DirectPackage = Cast<DPackage>(Params.Outer)) DirectPackage->UnregisterTopLevelAsset(Obj);
			ReusedSlot = GDObjectArray.DetachFromSlot(Obj);
			auto& Slot = GDObjectArray.Slots[*ReusedSlot];
			if (!Slot.OriginalAllocationAlignment) Slot.OriginalAllocationAlignment = OldAlignment;
			AllocationAlignment = Slot.OriginalAllocationAlignment;
			Obj->~DObject();
		}
		else
		{
			Obj = StaticAllocateObject(Params.Class, Params.Outer, Name, Params.Size);
		}

		DClass* InClass = Params.Class;

		assert(InClass && InClass->ClassConstructor);

		FObjectInitializer ObjectInitializer;
		ObjectInitializer.Obj = Obj;
		ObjectInitializer.Class = InClass;
		ObjectInitializer.Outer = Params.Outer;
		ObjectInitializer.Name = Name;
		ObjectInitializer.Flags = Params.Flags;
		ObjectInitializer.Purpose = Params.Purpose;

		try
		{
			InClass->ClassConstructor(ObjectInitializer);
		}
		catch (...)
		{
			// The failed most-derived object no longer has a lifetime. Detach
			// completed children through the raw index without querying that Outer.
			const auto It = GDObjectArray.OuterToObjects.find(Obj);
			if (It != GDObjectArray.OuterToObjects.end())
			{
				const auto Children = It->second;
				for (DObject* Child : Children) GDObjectArray.ReparentObject(Child, nullptr);
				for (DObject* Child : Children)
				{
					if (Child->IsTemplateObject()) Private::MarkTemplateObjectHierarchyAsGarbage(Child);
					else MarkObjectHierarchyAsGarbage(Child);
				}
			}
			if (ReusedSlot) GDObjectArray.ReleaseSlot(*ReusedSlot);
			if (AllocationAlignment > __STDCPP_DEFAULT_NEW_ALIGNMENT__) ::operator delete(Obj, std::align_val_t(AllocationAlignment));
			else ::operator delete(Obj);
			throw;
		}

		Obj->SetOuterPrivate(Params.Outer);
		Obj->SetInternalFlags(PreservedFlags);
		Obj->AddObject(Name, ReusedSlot);
		try
		{
			if (GIsGameThreadIdInitialized) CheckGameThread();
			Obj->PostInitProperties();
		}
		catch (...)
		{
			// Construction succeeded: preserve the object's lifetime for normal
			// virtual destruction, unlike a throwing native constructor above.
			if (Obj->IsTemplateObject()) Private::MarkTemplateObjectHierarchyAsGarbage(Obj);
			else MarkObjectHierarchyAsGarbage(Obj);
			throw;
		}

		return Obj;
	}

	auto NewObject(
		DClass* Class,
		DObject* Outer,
		FName Name,
		EObjectFlags Flags) -> DObject*
	{
		if (!CanConstructObjectOfClass(Class, DObject::StaticClass())) return nullptr;
		FStaticConstructObjectParameters Params;
		Params.Class = Class;
		Params.Outer = Outer;
		Params.Name = Name;
		Params.Size = Class->GetStructureSize();
		Params.Flags = Flags;
		DObject* Object = StaticConstructObject(Params);
		DObjectForceRegistration(Object);
		return Object;
	}

	auto CanConstructObjectOfClass(const DClass* Class, const DClass* RequiredBaseClass) -> bool
	{
		return Class && RequiredBaseClass && Class->IsChildOf(RequiredBaseClass) && Class->ClassConstructor
			   && !Class->HasAnyClassFlags(EClassFlags::Abstract) && Class->GetStructureSize() >= sizeof(DObject);
	}


	auto DurinCodeGen::ConstructDClass(const FClassParams& Params) -> DClass*
	{
		DClass* Class = Params.ClassNoRegisterFunc();
		// A property type resolver can revisit this class before the generated outer
		// singleton is assigned. Return its identity without installing metadata twice.
		static std::unordered_set<DClass*> ConstructingClasses;
		if (!ConstructingClasses.insert(Class).second) return Class;
		struct FConstructionGuard
		{
			std::unordered_set<DClass*>& Classes;
			DClass* Class;
			~FConstructionGuard() { Classes.erase(Class); }
		} Guard{ConstructingClasses, Class};

		DObjectForceRegistration(Class);
		Class->SetQualifiedName(FName(Params.QualifiedClassName));
		Class->CookSchema = Params.CookSchema;
        Class->SetScriptExposure(Params.ScriptExposure);
		Class->SetTypeNames(
			Params.ShortClassName ? Params.ShortClassName : "",
			Params.DisplayName ? Params.DisplayName : "",
			Params.DefaultObjectName ? Params.DefaultObjectName : ""
		);
		Private::RegisterLegacyClassNames(
			Class, std::span(Params.LegacyNames, Params.NumLegacyNames));
		check((Params.Functions != nullptr) == (Params.NumFunctions != 0));
		std::vector<DFunction*> Functions;
		for (size_t Index = 0; Index < Params.NumFunctions; ++Index)
		{
			const auto& Function = Params.Functions[Index];
			check(Function.Name && Function.NativeFunction);
			Functions.push_back(ConstructDFunction(Class, Function));
		}
		Class->RegisterFunctions(std::move(Functions));

		if (!Class->GetChildProperties()) ConstructProperties(*Class, Params.PropertyParams, Params.NumProperties);
		Class->ValidateSerializedPropertyNames();
		Private::FGCReferenceSchemaRegistry::FinalizeAndAssemble(Class);
		return Class;
	}

	auto DurinCodeGen::ConstructDEnum(const FEnumParams& Params) -> DEnum*
	{
		DEnum* Enum = Params.EnumNoRegisterFunc();

		DObjectForceRegistration(Enum);
        Enum->SetScriptExposure(Params.ScriptExposure);
		Private::RegisterQualifiedEnum(Enum);
		Private::RegisterLegacyEnumNames(
			Enum, std::span(Params.LegacyNames, Params.NumLegacyNames));

		return Enum;
	}

	auto DurinCodeGen::ConstructDStruct(const FStructParams& Params) -> DStruct*
	{
		DStruct* Struct = Params.StructNoRegisterFunc();
		DObjectForceRegistration(Struct);
        Struct->SetScriptExposure(Params.ScriptExposure);
		Private::RegisterQualifiedStruct(Struct);
		Private::RegisterLegacyStructNames(
			Struct, std::span(Params.LegacyNames, Params.NumLegacyNames));
		Struct->InitializeOps(Params.Ops);
		if (!Struct->GetChildProperties()) ConstructProperties(*Struct, Params.PropertyParams, Params.NumProperties);
		Struct->ValidateSerializedPropertyNames();
		Private::FGCReferenceSchemaRegistry::FinalizeAndAssemble(Struct);
		if (!Private::IsDStructRegistrationBatchActive())
		{
			const std::array Batch{Struct};
			(void)Private::CreateDStructDefaultsForBatch(Batch);
		}
		return Struct;
	}
} // namespace Durin
