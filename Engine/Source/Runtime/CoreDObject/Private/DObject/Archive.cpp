#include "DObject/Archive.h"
#include "ArchiveFields.h"
#include "DObject/ObjectGroupDuplication.h"

#include "DObject/Class.h"
#include "DObject/Package.h"
#include "DObject/DObjectArray.h"
#include "DObject/DObjectGlobals.h"
#include "DObject/DurinPropertyTypes.h"
#include "NumericArray.h"
#include "DObject/Object.h"
#include "DObject/ObjectKey.h"
#include "DObject/OverridableManager.h"
#include "DObject/ObjectLifecycle.h"
#include "DObject/ObjectGraphReplacement.h"
#include "DObject/SoftObjectPtr.h"
#include "DObject/TransactionObjectReference.h"
#include "GCReferenceSchema.h"
#include "PropertyIdentityPrivate.h"

namespace Durin
{
	auto AreArchiveLogicalTypesEquivalent(
		const FArchiveLogicalTypeDescriptor& Left,
		const FArchiveLogicalTypeDescriptor& Right) -> bool
	{
		if (Left.Kind != Right.Kind || Left.bSigned != Right.bSigned
			|| Left.bFloating != Right.bFloating || Left.BitWidth != Right.BitWidth
			|| Left.QualifiedType != Right.QualifiedType
			|| Left.NativeFieldVersion != Right.NativeFieldVersion
			|| Left.FixedArrayDimension != Right.FixedArrayDimension) return false;
		auto ChildEqual = [](const auto& A, const auto& B) {
			return (!A && !B) || (A && B && AreArchiveLogicalTypesEquivalent(*A, *B));
		};
		return ChildEqual(Left.ElementType, Right.ElementType)
			&& ChildEqual(Left.KeyType, Right.KeyType)
			&& ChildEqual(Left.ValueType, Right.ValueType);
	}

	auto Private::BuildUniqueMapKeys(FArchive& Ar, FCanonicalMapEntries& Map) -> const FCanonicalMapKeys*
	{
		const auto* Keys = Map.BuildKeys();
		if (!Keys) return nullptr;
		const auto* Data = Keys->Tokens.data();
		if (std::ranges::adjacent_find(Keys->Order, [Data](const auto& A, const auto& B) {
			return A.Size == B.Size && std::memcmp(Data + A.Offset, Data + B.Offset, A.Size) == 0;
		}) != Keys->Order.end())
		{
			Ar.SetError("CanonicalMapKeyCollision: distinct entries produced the same canonical token.");
			return nullptr;
		}
		return Keys;
	}

	auto FArchiveSerializedPropertyChain::GetVisitorPath() const -> FPropertyVisitorPath
	{
		FPropertyVisitorPath Path;
		Path.State = State;
		Path.Revision = State->Revision;
		return Path;
	}
	auto FPropertyVisitorPath::IsValid() const -> bool
	{
		const auto Current = State.lock();
		return Current && Current->Revision == Revision;
	}
	auto FPropertyVisitorPath::GetSegments() const -> std::span<const FPropertyVisitorSegment>
	{
		const auto Current = State.lock();
		if (!Current || Current->Revision != Revision) return {};
		return std::span(Current->Segments).subspan(Current->Base, Current->Depth - Current->Base);
	}
	auto FPropertyVisitorPath::ToDurablePath() const
		-> std::expected<FAuthoredOverridePath, EAuthoredOverrideFailureReason>
	{
		if (!IsValid()) return std::unexpected(EAuthoredOverrideFailureReason::StaleTraversal);
		FAuthoredOverridePath Result;
		const auto Segments = GetSegments();
		Result.reserve(Segments.size());
		for (const auto& Segment : Segments)
		{
			switch (Segment.Kind)
			{
			case EPropertyVisitorSegmentKind::Field:
				Result.push_back(FAuthoredOverridePathToken::Field(Segment.DeclaringType, Segment.Name)); break;
			case EPropertyVisitorSegmentKind::FixedArrayElement:
				Result.push_back(FAuthoredOverridePathToken::FixedArrayElement(Segment.Index)); break;
			case EPropertyVisitorSegmentKind::ArrayElement:
				Result.push_back(FAuthoredOverridePathToken::ArrayElement(Segment.Index)); break;
			case EPropertyVisitorSegmentKind::MapValue:
				if (Segment.CanonicalMapKey.empty()) return std::unexpected(EAuthoredOverrideFailureReason::MapKeyUnavailable);
				Result.push_back(FAuthoredOverridePathToken::MapValue(Segment.CanonicalMapKey)); break;
			case EPropertyVisitorSegmentKind::MapKey:
				return std::unexpected(EAuthoredOverrideFailureReason::InvalidToken);
			}
		}
		return Result;
	}
	auto FArchiveSerializedPropertyChain::Push(EPropertyVisitorSegmentKind Kind, uint64 Index,
		FName DeclaringType, FName Name) -> void
	{
		if (State->Depth == State->Segments.size()) State->Segments.emplace_back();
		auto& Segment = State->Segments[State->Depth];
		// A saving Map uses the same depth for its key and its value. Keep the
		// notified token in that slot until the corresponding value consumes it.
		using enum EPropertyVisitorSegmentKind;
		if (Segment.Kind != MapKey || Segment.Index != Index || (Kind != MapKey && Kind != MapValue))
			Segment.CanonicalMapKey.clear();
		Segment.Kind = Kind;
		Segment.Index = Index;
		Segment.DeclaringType = DeclaringType;
		Segment.Name = Name;
		++State->Depth;
		++State->Revision;
	}
	auto FArchiveSerializedPropertyChain::Pop() -> void
	{
		// Discard an unconsumed child key when its owning scope closes.
		if (State->Depth < State->Segments.size()) State->Segments[State->Depth].CanonicalMapKey.clear();
		if (State->Depth > State->Base) --State->Depth;
		++State->Revision;
	}
	auto FObjectArchive::FailValidation(const FObjectValidationError& Error) -> void
	{
		if (IsError()) return;
		ValueFailureCause = Error;
		Fail(EArchiveFailureCode::InvalidData, ToString(Error));
	}
	auto FObjectArchive::FailPropertyValue(const FPropertyValueError& Error) -> void
	{
		if (IsError() || !Error.HasError()) return;
		ValueFailureCause = Error;
		Fail(EArchiveFailureCode::UnsupportedOperation, ToString(Error));
	}
	auto FObjectArchive::FailMapKey(const FReflectedMapKeyError& Error) -> void
	{
		if (IsError() || !Error.HasError()) return;
		ValueFailureCause = Error;
		Fail(EArchiveFailureCode::UnsupportedType, ToString(Error));
	}

	auto FObjectKey::SerializeForSnapshot(FArchive& Archive) -> void
	{
		Archive << ObjectIndex << ObjectSerialNumber;
	}

	auto FPropertyValueSnapshotPayload::TryGetAllocatedSize(size_t& OutBytes) const -> bool
	{
		const size_t ByteCapacity = Bytes.capacity();
		if (ReferencedObjectKeys.capacity() > std::numeric_limits<size_t>::max()
			/ sizeof(FObjectKey)) return false;
		const size_t HandleBytes = ReferencedObjectKeys.capacity() * sizeof(FObjectKey);
		if (ByteCapacity > std::numeric_limits<size_t>::max() - HandleBytes) return false;
		OutBytes = ByteCapacity + HandleBytes;
		if (WeakReferenceOffsets.capacity() > (std::numeric_limits<size_t>::max() - OutBytes) / sizeof(size_t)) return false;
		OutBytes += WeakReferenceOffsets.capacity() * sizeof(size_t);
		return true;
	}

	auto FPropertyValueSnapshotPayload::WithResolvedReferences(std::span<const FPersistentObjectRef> References) const
		-> std::expected<FPropertyValueSnapshotPayload, std::string>
	{
		if (References.size() != ReferencedObjectKeys.size()) return std::unexpected("Snapshot reference table shape changed.");
		auto Result = *this;
		for (size_t Index = 0; Index < References.size(); ++Index)
		{
			auto* Object = References[Index].Resolve();
			if (!Object) return std::unexpected("Snapshot transaction reference is unavailable.");
			Result.ReferencedObjectKeys[Index] = FObjectKey(Object);
		}
		return Result;
	}

	auto FPropertyValueSnapshotPayload::HasReplacementReferences(const FObjectReplacementMap& Map) const -> bool
	{
		for (auto Key : ReferencedObjectKeys) if (Map.Find(Key.ResolveObjectPtr())) return true;
		for (size_t Offset : WeakReferenceOffsets)
		{
			if (Offset > Bytes.size() || sizeof(uint64) > Bytes.size() - Offset) return true;
			FObjectMemoryReader Reader(FByteView(Bytes).subspan(Offset, sizeof(uint64)));
			FObjectKey Key; Key.SerializeForSnapshot(Reader);
			if (Reader.IsError() || Map.Find(Key.ResolveObjectPtr())) return true;
		}
		return false;
	}

	auto FPropertyValueSnapshotPayload::CreateReplacement(const FObjectReplacementMap& Map) const
		-> std::expected<FPropertyValueSnapshotPayload, std::string>
	{
		auto Result = *this;
		for (auto& Key : Result.ReferencedObjectKeys)
		{
			auto Mapped = Map.RemapObjectKey(Key);
			if (!Mapped) return std::unexpected(ToString(Mapped.error()));
			Key = *Mapped;
		}
		for (size_t Offset : WeakReferenceOffsets)
		{
			if (Offset > Bytes.size() || sizeof(uint64) > Bytes.size() - Offset) return std::unexpected("Invalid weak snapshot reference slot.");
			FObjectMemoryReader Reader(FByteView(Bytes).subspan(Offset, sizeof(uint64)));
			FObjectKey Key; Key.SerializeForSnapshot(Reader);
			if (Reader.IsError()) return std::unexpected("Invalid weak snapshot reference.");
			auto Mapped = Map.RemapObjectKey(Key, true);
			if (!Mapped) return std::unexpected(ToString(Mapped.error()));
			FByteBuffer Encoded;
			FObjectMemoryWriter Writer(Encoded); Mapped->SerializeForSnapshot(Writer);
			if (Writer.IsError() || Encoded.size() != sizeof(uint64)) return std::unexpected("Invalid weak snapshot replacement.");
			std::copy(Encoded.begin(), Encoded.end(), Result.Bytes.begin() + Offset);
		}
		return Result;
	}

	auto FPropertyValueSnapshotPayload::operator==(
		const FPropertyValueSnapshotPayload& Other) const -> bool
	{
		if (this == &Other) return true;
		if (Property != Other.Property || bTransacting != Other.bTransacting) return false;
		if (!Property) return true;
		// A direct weak snapshot stores the exact key. Clearing an expired key changes
		// that identity even though both values resolve to null in object comparisons.
		if (Property->GetKind() == DurinCodeGen::EPropertyGenFlags::WeakObject) return Bytes == Other.Bytes;

		FReflectedValueStorage Left;
		FReflectedValueStorage Right;
		if (Left.DefaultConstruct(Property, 0)
			&& Right.DefaultConstruct(Property, 0)
			&& RestorePropertyValuePayload(Property, Left.GetContainer(), 0, *this)
			&& RestorePropertyValuePayload(Property, Right.GetContainer(), 0, Other))
		{
			return ArePropertyValuesIdentical(
				Property, Left.GetContainer(), 0, Right.GetContainer(), 0);
		}
		return Bytes == Other.Bytes
			&& ReferencedObjectKeys == Other.ReferencedObjectKeys;
	}

	namespace
	{
		constexpr uint64 MaximumSoftObjectPathBytes = 1024 * 1024;

		auto ShouldSerializeTransientWeakProperty(const FArchive& Ar, const FProperty* Property) -> bool
		{
			if (!Property || (Ar.GetPurpose() != EArchivePurpose::ObjectGraph
				&& Ar.GetPurpose() != EArchivePurpose::Duplicate)) return false;
			std::unordered_set<const DStruct*> VisitedStructs;
			std::function<bool(const FProperty*)> ContainsWeak = [&](const FProperty* Candidate) {
				if (!Candidate) return false;
				switch (Candidate->GetKind())
				{
				case DurinCodeGen::EPropertyGenFlags::WeakObject:
					return true;
				case DurinCodeGen::EPropertyGenFlags::Struct:
				{
					const DStruct* Struct = static_cast<const FStructProperty*>(Candidate)->GetStruct();
					if (!Struct || !VisitedStructs.emplace(Struct).second) return false;
					bool bContainsWeak = false;
					Struct->ForEachProperty([&](FProperty* Field) {
						if (!bContainsWeak) bContainsWeak = ContainsWeak(Field);
					}, EPropertyScope::DeclaredOnly);
					return bContainsWeak;
				}
				case DurinCodeGen::EPropertyGenFlags::Array:
					return ContainsWeak(static_cast<const FArrayProperty*>(Candidate)->GetInner());
				case DurinCodeGen::EPropertyGenFlags::Map:
					return ContainsWeak(static_cast<const FMapProperty*>(Candidate)->GetValueProp());
				default:
					return false;
				}
			};
			return ContainsWeak(Property);
		}

		auto ShouldSerializeReflectedProperty(const FArchive& Ar, const FProperty* Property) -> bool
		{
			if (!Property) return false;
			if (Ar.GetPurpose() == EArchivePurpose::Transaction)
			{
				if (Property->HasAnyPropertyFlags(EPropertyFlags::NonTransactional | EPropertyFlags::Deprecated)) return false;
			}
			else if (Property->HasAnyPropertyFlags(EPropertyFlags::Transient)
				&& !ShouldSerializeTransientWeakProperty(Ar, Property)) return false;
			if (Property->IsDeprecated()
				&& (Ar.IsSaving()
					|| !Ar.HasCapability(EArchiveCapability::CustomVersions))) return false;
			return !Ar.IsFilterEditorOnly()
				|| !Property->HasAnyPropertyFlags(EPropertyFlags::EditorOnly);
		}

		auto MakeLogicalTypeDescriptor(FProperty* Property) -> FArchiveLogicalTypeDescriptor
		{
			if (!Property) return FArchiveLogicalTypeDescriptor::Bytes();
			switch (Property->GetKind())
			{
			case DurinCodeGen::EPropertyGenFlags::Bool: return FArchiveLogicalTypeDescriptor::Scalar(false, 8);
			case DurinCodeGen::EPropertyGenFlags::Int8: return FArchiveLogicalTypeDescriptor::Scalar(true, 8);
			case DurinCodeGen::EPropertyGenFlags::Int16: return FArchiveLogicalTypeDescriptor::Scalar(true, 16);
			case DurinCodeGen::EPropertyGenFlags::Int32: return FArchiveLogicalTypeDescriptor::Scalar(true, 32);
			case DurinCodeGen::EPropertyGenFlags::Int64: return FArchiveLogicalTypeDescriptor::Scalar(true, 64);
			case DurinCodeGen::EPropertyGenFlags::UInt8: return FArchiveLogicalTypeDescriptor::Scalar(false, 8);
			case DurinCodeGen::EPropertyGenFlags::UInt16: return FArchiveLogicalTypeDescriptor::Scalar(false, 16);
			case DurinCodeGen::EPropertyGenFlags::UInt32: return FArchiveLogicalTypeDescriptor::Scalar(false, 32);
			case DurinCodeGen::EPropertyGenFlags::UInt64: return FArchiveLogicalTypeDescriptor::Scalar(false, 64);
			case DurinCodeGen::EPropertyGenFlags::Float: return FArchiveLogicalTypeDescriptor::Scalar(true, 32, true);
			case DurinCodeGen::EPropertyGenFlags::Double: return FArchiveLogicalTypeDescriptor::Scalar(true, 64, true);
			case DurinCodeGen::EPropertyGenFlags::String: return FArchiveLogicalTypeDescriptor::String();
			case DurinCodeGen::EPropertyGenFlags::Name: return FArchiveLogicalTypeDescriptor::Name();
			case DurinCodeGen::EPropertyGenFlags::Guid: return FArchiveLogicalTypeDescriptor::Guid();
			case DurinCodeGen::EPropertyGenFlags::Byte: return FArchiveLogicalTypeDescriptor::Bytes();
			case DurinCodeGen::EPropertyGenFlags::Blob: return FArchiveLogicalTypeDescriptor::Bytes();
			case DurinCodeGen::EPropertyGenFlags::BulkData: return FArchiveLogicalTypeDescriptor::BulkData();
			case DurinCodeGen::EPropertyGenFlags::Object:
				return FArchiveLogicalTypeDescriptor::Object(Property->GetReferencedClass()
					? Property->GetReferencedClass()->GetQualifiedName() : FName());
			case DurinCodeGen::EPropertyGenFlags::SoftObject:
				return FArchiveLogicalTypeDescriptor::SoftObject(Property->GetReferencedClass()
					? Property->GetReferencedClass()->GetQualifiedName() : FName());
			case DurinCodeGen::EPropertyGenFlags::WeakObject:
				return FArchiveLogicalTypeDescriptor::WeakObject(Property->GetReferencedClass()
					? Property->GetReferencedClass()->GetQualifiedName() : FName());
			case DurinCodeGen::EPropertyGenFlags::Struct:
			{
				auto* Struct = static_cast<FStructProperty*>(Property)->GetStruct();
				return FArchiveLogicalTypeDescriptor::Struct(Struct ? Struct->GetQualifiedName() : FName());
			}
			case DurinCodeGen::EPropertyGenFlags::Array:
				return FArchiveLogicalTypeDescriptor::Array(MakeLogicalTypeDescriptor(static_cast<FArrayProperty*>(Property)->GetInner()));
			case DurinCodeGen::EPropertyGenFlags::Map:
			{
				auto* Map = static_cast<FMapProperty*>(Property);
				return FArchiveLogicalTypeDescriptor::Map(
					MakeLogicalTypeDescriptor(Map->GetKeyProp()), MakeLogicalTypeDescriptor(Map->GetValueProp()));
			}
			case DurinCodeGen::EPropertyGenFlags::Enum:
			{
				auto* EnumProperty = static_cast<FEnumProperty*>(Property);
				DEnum* Enum = EnumProperty->GetEnum();
				const auto Underlying = EnumProperty->GetUnderlyingType();
				const bool bSigned = Underlying == DurinCodeGen::EEnumUnderlyingType::Int8
					|| Underlying == DurinCodeGen::EEnumUnderlyingType::Int16
					|| Underlying == DurinCodeGen::EEnumUnderlyingType::Int32
					|| Underlying == DurinCodeGen::EEnumUnderlyingType::Int64;
				return FArchiveLogicalTypeDescriptor::Enum(
					Enum ? Enum->GetQualifiedName() : FName(), bSigned,
					static_cast<uint8>(Property->GetElementSize() * 8));
			}
			default: return FArchiveLogicalTypeDescriptor::Bytes();
			}
		}

		auto WriteString(FArchive& Ar, std::string& Value) -> void { Ar << Value; }

		auto CheckPropertyValueResult(FArchive& Ar, const std::expected<void, FPropertyValueError>& Result) -> bool
		{
			if (Result) return true;
			if (auto* ObjectArchive = dynamic_cast<FObjectArchive*>(&Ar))
				ObjectArchive->FailPropertyValue(Result.error());
			else Ar.Fail(EArchiveFailureCode::UnsupportedOperation, ToString(Result.error()));
			return false;
		}

		auto SerializePropertyValue(FArchive& Ar, FProperty* Property, void* Container, uint32 ArrayIndex, bool bIncludeRawObjectReferences = false) -> void;

		auto SerializeReflectedFields(FArchive& InArchive, const DStructBase& Type, FName Owner, void* Container,
			EPropertyScope Scope, bool bIncludeRawObjectReferences, std::vector<FName>* OmittedProperties = nullptr) -> void
		{
			auto* Archive = RequireObjectArchive(InArchive);
			if (!Archive) return;
			auto& Ar = *Archive;
			const bool bResolveSaveValues = Ar.IsSaving();
			Type.ForEachProperty([&](FProperty* Field) {
				if (Ar.IsError() || !ShouldSerializeReflectedProperty(Ar, Field)) return;

				// Resolve element zero before entering the field so an omitted field emits no scope.
				FArchivePropertySaveValue Value{Container, 0};
				if (bResolveSaveValues && Ar.ResolvePropertySaveValue(*Field, Container, 0, Value)
					== EArchivePropertySaveDisposition::Omit) return;

				auto FieldScope = Ar.EnterField(*Field, Owner);
				if (OmittedProperties && !Ar.IsCurrentFieldAvailable())
				{
					OmittedProperties->push_back(Field->NamePrivate);
					return;
				}
				const uint32 Count = Field->GetArrayDim();
				for (uint32 Index = 0; Index < Count && !Ar.IsError(); ++Index)
				{
					if (Index != 0)
					{
						Value = {Container, Index};
						if (bResolveSaveValues && Ar.ResolvePropertySaveValue(*Field, Container, Index, Value)
							== EArchivePropertySaveDisposition::Omit)
						{
							Ar.Fail(EArchiveFailureCode::MalformedSerializer,
								"A reflected fixed-array property cannot be partially omitted.");
							return;
						}
					}
					auto Element = Count > 1 ? Ar.EnterFixedArrayElement(Index) : FArchivePathScope();
					SerializePropertyValue(Ar, Field, const_cast<void*>(Value.Container), Value.ArrayIndex, bIncludeRawObjectReferences);
				}
			}, Scope);
		}

		struct FArchiveArrayVisitContext
		{
			FArchive& Archive;
			FProperty* Inner;
			bool bIncludeRawObjectReferences;
		};

		auto SerializeArrayElement(void* RawContext, uint64 Index, const void* Element) -> bool
		{
			auto& Context = *static_cast<FArchiveArrayVisitContext*>(RawContext);
			auto ElementScope = EnterArchiveArrayElement(Context.Archive, Index);
			SerializePropertyValue(Context.Archive, Context.Inner, const_cast<void*>(Element), 0,
				Context.bIncludeRawObjectReferences);
			return !Context.Archive.IsError();
		}

		struct FArchiveMapVisitContext
		{
			FArchive& Archive;
			FMapProperty* Property;
			bool bIncludeRawObjectReferences;
			uint64 NextIndex = 0;
		};

		auto SerializeMapEntry(void* RawContext, const void* Key, const void* Value) -> bool
		{
			auto& Context = *static_cast<FArchiveMapVisitContext*>(RawContext);
			const uint64 Index = Context.NextIndex++;
			{
				auto KeyScope = EnterArchiveMapKey(Context.Archive, Index);
				SerializePropertyValue(Context.Archive, Context.Property->GetKeyProp(), const_cast<void*>(Key), 0,
					Context.bIncludeRawObjectReferences);
			}
			{
				auto ValueScope = EnterArchiveMapValue(Context.Archive, Index);
				SerializePropertyValue(Context.Archive, Context.Property->GetValueProp(), const_cast<void*>(Value), 0,
					Context.bIncludeRawObjectReferences);
			}
			return !Context.Archive.IsError();
		}

		auto SerializePropertyValue(FArchive& Ar, FProperty* Property, void* Container, uint32 ArrayIndex, bool bIncludeRawObjectReferences) -> void
		{
			if (Ar.IsError()) return;
			if (!Ar.IsCurrentFieldAvailable()) return;
			if (!Property || !Container)
			{
				Ar.SetError("Invalid reflected property serialization request.");
				return;
			}
			NotifyArchiveReflectedPropertyValue(Ar, *Property, Container, ArrayIndex);
			switch (Property->GetKind())
			{
			case DurinCodeGen::EPropertyGenFlags::Bool: Ar << *static_cast<bool*>(Property->GetValuePtr(Container, ArrayIndex)); break;
			case DurinCodeGen::EPropertyGenFlags::Int8: Ar << *static_cast<int8*>(Property->GetValuePtr(Container, ArrayIndex)); break;
			case DurinCodeGen::EPropertyGenFlags::Int16: Ar << *static_cast<int16*>(Property->GetValuePtr(Container, ArrayIndex)); break;
			case DurinCodeGen::EPropertyGenFlags::Int32: Ar << *static_cast<int32*>(Property->GetValuePtr(Container, ArrayIndex)); break;
			case DurinCodeGen::EPropertyGenFlags::Int64: Ar << *static_cast<int64*>(Property->GetValuePtr(Container, ArrayIndex)); break;
			case DurinCodeGen::EPropertyGenFlags::UInt8: Ar << *static_cast<uint8*>(Property->GetValuePtr(Container, ArrayIndex)); break;
			case DurinCodeGen::EPropertyGenFlags::UInt16: Ar << *static_cast<uint16*>(Property->GetValuePtr(Container, ArrayIndex)); break;
			case DurinCodeGen::EPropertyGenFlags::UInt32: Ar << *static_cast<uint32*>(Property->GetValuePtr(Container, ArrayIndex)); break;
			case DurinCodeGen::EPropertyGenFlags::UInt64: Ar << *static_cast<uint64*>(Property->GetValuePtr(Container, ArrayIndex)); break;
			case DurinCodeGen::EPropertyGenFlags::Float: Ar << *static_cast<float*>(Property->GetValuePtr(Container, ArrayIndex)); break;
			case DurinCodeGen::EPropertyGenFlags::Double: Ar << *static_cast<double*>(Property->GetValuePtr(Container, ArrayIndex)); break;
			case DurinCodeGen::EPropertyGenFlags::Enum:
			{
				using U = DurinCodeGen::EEnumUnderlyingType;
				switch (static_cast<FEnumProperty*>(Property)->GetUnderlyingType())
				{
				case U::Int8: Ar << *static_cast<int8*>(Property->GetValuePtr(Container, ArrayIndex)); break;
				case U::Int16: Ar << *static_cast<int16*>(Property->GetValuePtr(Container, ArrayIndex)); break;
				case U::Int32: Ar << *static_cast<int32*>(Property->GetValuePtr(Container, ArrayIndex)); break;
				case U::Int64: Ar << *static_cast<int64*>(Property->GetValuePtr(Container, ArrayIndex)); break;
				case U::UInt8: Ar << *static_cast<uint8*>(Property->GetValuePtr(Container, ArrayIndex)); break;
				case U::UInt16: Ar << *static_cast<uint16*>(Property->GetValuePtr(Container, ArrayIndex)); break;
				case U::UInt32: Ar << *static_cast<uint32*>(Property->GetValuePtr(Container, ArrayIndex)); break;
				case U::UInt64: Ar << *static_cast<uint64*>(Property->GetValuePtr(Container, ArrayIndex)); break;
				default: Ar.Fail(EArchiveFailureCode::UnsupportedType, "Enum underlying width is unsupported."); break;
				}
				break;
			}
			case DurinCodeGen::EPropertyGenFlags::String:
			{
				auto* StringProperty = static_cast<FStringProperty*>(Property);
				std::string* Value = StringProperty->GetStringValuePtr(Container, ArrayIndex);
				Ar << *Value;
				break;
			}
			case DurinCodeGen::EPropertyGenFlags::Name:
			{
				auto* NameProperty = static_cast<FNameProperty*>(Property);
				FName* Value = NameProperty->GetNameValuePtr(Container, ArrayIndex);
				Ar << *Value;
				break;
			}
			case DurinCodeGen::EPropertyGenFlags::Guid:
			{
				auto* GuidProperty = static_cast<FGuidProperty*>(Property);
				FGuid* Value = GuidProperty->GetGuidValuePtr(Container, ArrayIndex);
				FGuid SerializedValue = Ar.IsSaving() ? *Value : FGuid();
				Ar << SerializedValue;
				if (Ar.IsLoading() && !Ar.IsError()) *Value = SerializedValue;
				break;
			}
			case DurinCodeGen::EPropertyGenFlags::Byte:
			{
				auto* Value = static_cast<std::byte*>(Property->GetValuePtr(Container, ArrayIndex));
				std::byte Encoded = Ar.IsSaving() ? *Value : std::byte{};
				Ar.SerializeRawBytes(std::span(&Encoded, 1));
				if (Ar.IsLoading() && !Ar.IsError()) *Value = Encoded;
				break;
			}
			case DurinCodeGen::EPropertyGenFlags::Blob:
			{
				auto* Value = static_cast<FByteBuffer*>(
					Property->GetValuePtr(Container, ArrayIndex));
				Ar.SerializeByteBlob(*Value);
				break;
			}
			case DurinCodeGen::EPropertyGenFlags::BulkData:
			{
				if (!Property->SerializeBulkDataValue(
					Ar, Property->GetValuePtr(Container, ArrayIndex)))
					Ar.Fail(EArchiveFailureCode::UnsupportedType,
						"Bulk data property has no semantic Archive operation.");
				break;
			}
			case DurinCodeGen::EPropertyGenFlags::Object:
			{
				auto* ObjectProperty = static_cast<FObjectProperty*>(Property);
				if (!bIncludeRawObjectReferences && !ObjectProperty->IsObjectPtrWrapper())
				{
					if (Ar.GetPurpose() == EArchivePurpose::AuthoredPackage
						|| (Ar.GetPurpose() == EArchivePurpose::Discovery
							&& Ar.HasCapability(EArchiveCapability::CanonicalMapOrder)))
						Ar.Fail(EArchiveFailureCode::UnsupportedType,
							"Raw object pointer properties are not serializable in authored packages.");
					break;
				}
				DObject* ReferencedObject = ObjectProperty->GetObjectPropertyValue(Container, ArrayIndex);
				SerializeArchiveObjectReference(Ar, ReferencedObject);
				if (Ar.IsLoading() && !Ar.IsError())
				{
					ObjectProperty->SetObjectPropertyValue(Container, ReferencedObject, ArrayIndex);
				}
				break;
			}
			case DurinCodeGen::EPropertyGenFlags::SoftObject:
			{
				auto* SoftProperty = static_cast<FSoftObjectProperty*>(Property);
				FSoftObjectPtr* Value = SoftProperty->GetSoftObjectPtr(Container, ArrayIndex);
				if (!Value)
				{
					Ar.SetError("Soft object property has no typed value accessor.");
					break;
				}
				FSoftObjectPath Path = Ar.IsSaving() ? Value->ToSoftObjectPath() : FSoftObjectPath();
				SerializeArchiveSoftObjectValue(Ar, Path);
				if (Ar.IsLoading() && !Ar.IsError())
				{
					if (!Path.IsValid()) Value->Reset();
					else *Value = std::move(Path);
				}
				break;
			}
			case DurinCodeGen::EPropertyGenFlags::WeakObject:
			{
				auto* WeakProperty = static_cast<FWeakObjectProperty*>(Property);
				FWeakObjectPtr* Value = WeakProperty->GetWeakObjectPtr(Container, ArrayIndex);
				if (!Value)
				{
					Ar.SetError("Weak object property has no typed value accessor.");
					break;
				}
				SerializeArchiveWeakObjectReference(Ar, *Value);
				break;
			}
			case DurinCodeGen::EPropertyGenFlags::Struct:
			{
				auto* StructProperty = static_cast<FStructProperty*>(Property);
				DStruct* Struct = StructProperty->GetStruct();
				if (!Struct)
				{
					Ar.SetError("Struct property has no reflected type.");
					break;
				}
				auto SerializeStructValue = [&](void* StructValue, std::vector<FName>* OmittedProperties = nullptr) {
					if (Struct->HasSerializer())
					{
						if (Ar.IsFilterEditorOnly())
						{
							bool bContainsEditorOnly = false;
							Struct->ForEachProperty([&](FProperty* Field) {
								bContainsEditorOnly = bContainsEditorOnly || (Field
									&& Field->HasAnyPropertyFlags(EPropertyFlags::EditorOnly));
							}, EPropertyScope::DeclaredOnly);
							if (bContainsEditorOnly)
							{
								Ar.Fail(EArchiveFailureCode::MalformedSerializer,
									"CustomStructEditorOnlyFilterRequired: a custom struct serializer bypasses automatic EditorOnly filtering.");
								return;
							}
						}
						Struct->GetOps().Serialize(Ar, StructValue);
						return;
					}
					if (Ar.GetPurpose() == EArchivePurpose::AuthoredPackage
						&& !Struct->HasCompleteAuthoredFields())
					{
						Ar.Fail(EArchiveFailureCode::MalformedSerializer,
							"CustomStructCodecRequired: authored struct fallback does not declare AuthoredFieldsComplete.");
						return;
					}
					SerializeReflectedFields(Ar, *Struct, Struct->GetQualifiedName(), StructValue,
						EPropertyScope::DeclaredOnly, bIncludeRawObjectReferences, OmittedProperties);
				};
				if (Ar.IsSaving())
				{
					SerializeStructValue(Property->GetValuePtr(Container, ArrayIndex));
					break;
				}

				if (!Struct->CanDefaultConstruct() || !Struct->CanDestroy()
					|| !Struct->CanCopyAssign())
				{
					Ar.Fail(EArchiveFailureCode::UnsupportedOperation, std::format(
						"DStructOperationUnavailable: transactional loading requires "
						"DefaultConstruct, Destroy, and CopyAssign for '{}'.",
						Struct->GetQualifiedName()));
					break;
				}
				std::optional<FStructProperty> DetachedProperty;
				const FProperty* StorageProperty = Property;
				if (Property->HasValueAccessors())
				{
					DetachedProperty.emplace(
						FFieldVariant(), Property->NamePrivate, EObjectFlags::Transient,
						EPropertyFlags::Transient, 1, 0, Struct);
					StorageProperty = &*DetachedProperty;
				}
				const EArchiveStructBaseline Baseline = Ar.GetStructBaseline();
				if (Ar.IsError()) break;
				FReflectedValueStorage Storage;
				if (!CheckPropertyValueResult(Ar, Storage.DefaultConstruct(StorageProperty, 0)))
				{
					break;
				}
				const void* BaselineValue = Baseline == EArchiveStructBaseline::Parent
					? Property->GetValuePtr(Container, ArrayIndex) : nullptr;
				if (Baseline == EArchiveStructBaseline::TypeDefault)
				{
					BaselineValue = Struct->GetDefaultValue();
					if (!BaselineValue || !Struct->HasCompleteAuthoredFields() || Struct->HasSerializer())
					{
						Ar.Fail(EArchiveFailureCode::UnsupportedOperation, "Struct type default is unavailable.");
						break;
					}
				}
				if (BaselineValue && !CheckPropertyValueResult(Ar, StorageProperty->CopyAssignValue(Storage.GetValue(), BaselineValue)))
				{
					break;
				}
				std::vector<FName> OmittedProperties;
				SerializeStructValue(Storage.GetValue(), Struct->HasPostDeserialize() ? &OmittedProperties : nullptr);
				if (Ar.IsError()) break;
				if (Struct->HasPostDeserialize())
				{
					const FArchiveFormatVersion* DastVersion =
						Ar.GetVersionContext().FindFormat(FName("DAST"));
					FDStructPostDeserializeContext Context{
						.Source = Ar.GetPurpose() == EArchivePurpose::AuthoredPackage
							? EDStructDeserializeSource::AuthoredAsset
							: EDStructDeserializeSource::RuntimeArchive,
						.SourceVersion = DastVersion ? DastVersion->Version : 0,
						.VersionContext = &Ar.GetVersionContext(),
						.LoadedDeprecatedProperties = Ar.GetLoadedDeprecatedProperties(
							Struct->GetQualifiedName()),
						.OmittedProperties = OmittedProperties};
					auto Validation = Struct->GetOps().PostDeserialize(Storage.GetValue(), Context);
					if (!Validation)
					{
						Validation.error().StructName = Struct->GetQualifiedName().ToString();
						Validation.error().SourceVersion = Context.SourceVersion;
						if (auto* ObjectArchive = dynamic_cast<FObjectArchive*>(&Ar)) ObjectArchive->FailValidation(Validation.error());
						else Ar.Fail(EArchiveFailureCode::InvalidData, ToString(Validation.error()));
						break;
					}
				}
				(void)CheckPropertyValueResult(Ar, Property->CopyAssignValue(Property->GetValuePtr(Container, ArrayIndex), Storage.GetValue()));
				break;
			}
			case DurinCodeGen::EPropertyGenFlags::Array:
			{
				auto* ArrayProperty = static_cast<FArrayProperty*>(Property);
				FProperty* Inner = ArrayProperty->GetInner();
				if (!Inner || !ArrayProperty->HasArrayOps()
					|| !ArrayProperty->HasCapability(EArrayOpsFlags::Count))
				{
					Ar.Fail(EArchiveFailureCode::UnsupportedOperation,
						"ArrayOperationUnavailable: Count is required.");
					break;
				}

				uint64 Num = 0;
				if (Ar.IsSaving() && ArrayProperty->GetNum(Container, Num, ArrayIndex) != EContainerOpResult::Success)
				{
					Ar.SetError("ArrayOperationFailed: Count failed.");
					break;
				}
				Ar << Num;
				if (Ar.IsError()) break;
				if (Ar.IsLoading() && Num > 10000000)
				{
					Ar.SetError("Array element count exceeds the supported limit.");
					break;
				}
				if (Ar.IsSaving())
				{
					if (!ArrayProperty->HasCapability(EArrayOpsFlags::ConstTraversal))
					{
						Ar.Fail(EArchiveFailureCode::UnsupportedOperation,
							"ArrayOperationUnavailable: ConstTraversal is required for save.");
						break;
					}
					if (Num && std::endian::native == std::endian::little && Private::HasContiguousNumericLayout(*ArrayProperty))
					{
						if (auto* Writer = dynamic_cast<Private::IContainerCapture*>(&Ar))
						{
							const auto Bytes = Private::GetNumericArrayBytes(*ArrayProperty, Container, ArrayIndex, Num);
							if (Bytes.empty()) Ar.SetError("ArrayOperationFailed: contiguous array data unavailable.");
							else Writer->WriteNumericArray(Bytes);
							break;
						}
					}
					FArchiveArrayVisitContext Context{Ar, Inner, bIncludeRawObjectReferences};
					if (ArrayProperty->VisitElements(Container, &SerializeArrayElement, &Context, ArrayIndex)
						!= EContainerOpResult::Success && !Ar.IsError())
						Ar.SetError("ArrayOperationFailed: ConstTraversal failed.");
					break;
				}

				const FArrayOps& Ops = ArrayProperty->GetOps();
				if (Ar.PreservesContainerParentValues() && !Ops.CopyAssign)
				{ Ar.SetError("Array parent baseline requires CopyAssign."); break; }
				if (!ArrayProperty->HasCapability(EArrayOpsFlags::DetachedStorage | EArrayOpsFlags::TransactionalCommit
					| EArrayOpsFlags::RandomAccess) || (Num > 0 && !ArrayProperty->HasCapability(EArrayOpsFlags::DefaultGrow)))
				{
					Ar.Fail(EArchiveFailureCode::UnsupportedOperation,
						"ArrayOperationUnavailable: transactional load requires DetachedStorage, RandomAccess, DefaultGrow, and TransactionalCommit.");
					break;
				}
				FDetachedContainerStorage Detached;
				EContainerOpResult Result = Detached.Create(Ops);
				if (Result == EContainerOpResult::Success && Ar.PreservesContainerParentValues() && Ops.CopyAssign)
				{
					try { Ops.CopyAssign(Detached.Get(), ArrayProperty->GetValuePtr(Container, ArrayIndex)); }
					catch (...) { Ar.SetError("Transaction array parent baseline copy failed."); return; }
				}
				if (Result == EContainerOpResult::Success) Result = Ops.Resize(Detached.Get(), Num);
				if (Result != EContainerOpResult::Success)
				{
					Ar.SetError(std::format("ArrayOperationFailed: detached allocation/resize returned {}.", static_cast<uint32>(Result)));
					break;
				}
				for (uint64 Index = 0; Index < Num && !Ar.IsError(); ++Index)
				{
					void* Element = nullptr;
					Result = Ops.GetMutableAt(Detached.Get(), Index, &Element);
					if (Result != EContainerOpResult::Success)
					{
						Ar.SetError(std::format("ArrayOperationFailed: element {} access returned {}.", Index, static_cast<uint32>(Result)));
						break;
					}
					auto ElementScope = EnterArchiveArrayElement(Ar, Index);
					SerializePropertyValue(Ar, Inner, Element, 0, bIncludeRawObjectReferences);
				}
				if (!Ar.IsError())
				{
					Result = Ops.Commit(ArrayProperty->GetValuePtr(Container, ArrayIndex), Detached.Get());
					if (Result != EContainerOpResult::Success)
						Ar.SetError(std::format("ArrayOperationFailed: Commit returned {}.", static_cast<uint32>(Result)));
				}
				break;
			}
			case DurinCodeGen::EPropertyGenFlags::Map:
			{
				auto* MapProperty = static_cast<FMapProperty*>(Property);
				if (!MapProperty->HasMapOps() || !MapProperty->GetKeyProp() || !MapProperty->GetValueProp()
					|| !MapProperty->HasCapability(EMapOpsFlags::Count))
				{
					Ar.Fail(EArchiveFailureCode::UnsupportedOperation,
						"MapOperationUnavailable: Count is required.");
					break;
				}
				uint64 Num = 0;
				if (Ar.IsSaving() && MapProperty->GetNum(Container, Num, ArrayIndex) != EContainerOpResult::Success)
				{
					Ar.SetError("MapOperationFailed: Count failed.");
					break;
				}
				Ar << Num;
				if (Ar.IsError()) break;
				if (Ar.IsLoading() && Num > 10000000)
				{
					Ar.SetError("Map element count exceeds the supported limit.");
					break;
				}
				if (Ar.IsSaving())
				{
					if (!MapProperty->HasCapability(EMapOpsFlags::ConstTraversal))
					{
						Ar.Fail(EArchiveFailureCode::UnsupportedOperation,
							"MapOperationUnavailable: ConstTraversal is required for save.");
						break;
					}
					FArchiveMapVisitContext Context{Ar, MapProperty, bIncludeRawObjectReferences};
					if (!Ar.HasCapability(EArchiveCapability::CanonicalMapOrder))
					{
						if (MapProperty->VisitEntries(Container, &SerializeMapEntry, &Context, ArrayIndex)
							!= EContainerOpResult::Success && !Ar.IsError())
							Ar.SetError("MapOperationFailed: ConstTraversal failed.");
						break;
					}
					Private::FCanonicalMapEntries Map;
					if (!Map.Collect(*MapProperty, Container, ArrayIndex, Num))
					{
						Ar.SetError("MapOperationFailed: ConstTraversal failed.");
						break;
					}
					auto* Capture = dynamic_cast<Private::IContainerCapture*>(&Ar);
					const auto* Keys = Capture ? Capture->PrepareMap(*MapProperty, Map) : Private::BuildUniqueMapKeys(Ar, Map);
					if (!Keys)
					{
						if (Map.Error)
						{
							if (auto* ObjectArchive = dynamic_cast<FObjectArchive*>(&Ar)) ObjectArchive->FailMapKey(*Map.Error);
							else Ar.SetError(ToString(*Map.Error));
						}
						break;
					}
					for (const auto& Key : Keys->Order)
					{
						const auto& Entry = Map.Entries[Key.Index];
						// Authored overrides stop at the container. Other archives may expose
						// the complete key to visitors while serializing the mapped value.
						if (!Capture) NotifyArchiveCanonicalMapKey(Ar, Context.NextIndex, Keys->Token(Key));
						if (!SerializeMapEntry(&Context, Entry.Key, Entry.Value)) break;
					}
				}
				else
				{
					if (!MapProperty->HasCapability(EMapOpsFlags::DetachedStorage | EMapOpsFlags::TransactionalCommit | EMapOpsFlags::Insert))
					{
						Ar.Fail(EArchiveFailureCode::UnsupportedOperation,
							"MapOperationUnavailable: transactional load requires DetachedStorage, Insert, and TransactionalCommit.");
						break;
					}
					const FMapOps& Ops = MapProperty->GetOps();
					if (Ar.PreservesContainerParentValues() && !Ops.Lookup)
					{ Ar.SetError("Map parent baseline requires Lookup."); break; }
					FDetachedContainerStorage Detached;
					EContainerOpResult OpResult = Detached.Create(Ops);
					if (OpResult != EContainerOpResult::Success)
					{
						Ar.SetError(std::format("MapOperationFailed: detached allocation returned {}.", static_cast<uint32>(OpResult)));
						break;
					}
					if (Ops.Reserve && (OpResult = Ops.Reserve(Detached.Get(), Num)) != EContainerOpResult::Success)
					{
						Ar.SetError(std::format("MapOperationFailed: Reserve returned {}.", static_cast<uint32>(OpResult)));
						break;
					}
					FReflectedValueStorage KeyStorage;
					FReflectedValueStorage ValueStorage;

					if (Num > 0
						&& (!CheckPropertyValueResult(Ar, KeyStorage.DefaultConstruct(MapProperty->GetKeyProp(), 0))
							|| !CheckPropertyValueResult(Ar, ValueStorage.DefaultConstruct(MapProperty->GetValueProp(), 0))))
					{
						return;
					}
					for (uint64 Index = 0; Index < Num && !Ar.IsError(); ++Index)
					{
						if (Index > 0)
						{
							KeyStorage.Reset();
							ValueStorage.Reset();
							if (!CheckPropertyValueResult(Ar, KeyStorage.DefaultConstruct(MapProperty->GetKeyProp(), 0))
								|| !CheckPropertyValueResult(Ar, ValueStorage.DefaultConstruct(MapProperty->GetValueProp(), 0)))
							{
								return;
							}
						}
						{
							auto KeyScope = EnterArchiveMapKey(Ar, Index);
							SerializePropertyValue(Ar, MapProperty->GetKeyProp(), KeyStorage.GetContainer(), 0, bIncludeRawObjectReferences);
						}
						{
							auto ValueScope = EnterArchiveMapValue(Ar, Index);
							if (Ar.PreservesContainerParentValues() && Ops.Lookup)
							{
								const void* ParentValue = nullptr;
								const auto Lookup = Ops.Lookup(MapProperty->GetValuePtr(Container, ArrayIndex), KeyStorage.GetValue(), &ParentValue);
								if (Lookup == EContainerOpResult::Success && ParentValue)
									if (!CheckPropertyValueResult(Ar, MapProperty->GetValueProp()->CopyAssignValue(ValueStorage.GetValue(), ParentValue))) return;
								if (Lookup != EContainerOpResult::Success && Lookup != EContainerOpResult::NotFound)
								{ Ar.SetError("Transaction map parent baseline lookup failed."); return; }
							}
							SerializePropertyValue(Ar, MapProperty->GetValueProp(), ValueStorage.GetContainer(), 0, bIncludeRawObjectReferences);
						}
						if (Ar.IsError()) return;
						OpResult = Ops.InsertCopy(Detached.Get(), KeyStorage.GetValue(), ValueStorage.GetValue());
						if (OpResult != EContainerOpResult::Success)
						{
							Ar.SetError(OpResult == EContainerOpResult::DuplicateKey
								? std::format("MapDuplicateKey: MapEntry[{}].Key has a duplicate decoded key.", Index)
								: std::format("MapOperationFailed: Insert entry {} returned {}.", Index, static_cast<uint32>(OpResult)));
							return;
						}
					}
					if (!Ar.IsError())
					{
						OpResult = Ops.Commit(MapProperty->GetValuePtr(Container, ArrayIndex), Detached.Get());
						if (OpResult != EContainerOpResult::Success)
							Ar.SetError(std::format("MapOperationFailed: Commit returned {}.", static_cast<uint32>(OpResult)));
					}
				}
				break;
			}
			default:
				Ar.SetError("Unsupported reflected property kind.");
				break;
			}
		}


		auto SnapshotFailure(EPropertySnapshotError Code, const FProperty* Property,
			uint32 ArrayIndex = 0, EPropertySnapshotOperation Operation = EPropertySnapshotOperation::Capture)
			-> std::expected<void, FPropertySnapshotError>
		{
			FPropertySnapshotError Error;
			Error.Code = Code;
			Error.Operation = Operation;
			Error.ArrayIndex = ArrayIndex;
			if (Property)
			{
				Error.PropertyName = Property->NamePrivate.ToString();
				Error.ActualKind = Property->GetKind();
				Error.ArrayDim = Property->GetArrayDim();
				Error.PropertyRoute.push_back(Error.PropertyName);
			}
			return std::unexpected(std::move(Error));
		}

		auto ValidateSnapshotProperty(const FProperty* Property, bool bTransacting = false) -> std::expected<void, FPropertySnapshotError>
		{
			if (!Property)
			{
				return SnapshotFailure(EPropertySnapshotError::NullProperty, Property);
			}

			switch (Property->GetKind())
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
			case DurinCodeGen::EPropertyGenFlags::Enum:
			case DurinCodeGen::EPropertyGenFlags::String:
			case DurinCodeGen::EPropertyGenFlags::Name:
			case DurinCodeGen::EPropertyGenFlags::Guid:
			case DurinCodeGen::EPropertyGenFlags::Byte:
			case DurinCodeGen::EPropertyGenFlags::Blob:
			case DurinCodeGen::EPropertyGenFlags::BulkData:
			case DurinCodeGen::EPropertyGenFlags::Object:
			case DurinCodeGen::EPropertyGenFlags::SoftObject:
			case DurinCodeGen::EPropertyGenFlags::WeakObject:
				return {};
			case DurinCodeGen::EPropertyGenFlags::Struct:
			{
				const auto* StructProperty = static_cast<const FStructProperty*>(Property);
				if (!StructProperty->GetStruct())
				{
					return SnapshotFailure(EPropertySnapshotError::MissingStruct, Property);
				}
				std::expected<void, FPropertySnapshotError> Result;
				StructProperty->GetStruct()->ForEachProperty([&](FProperty* Field) {
					if (Result && Field && (bTransacting
						? !Field->HasAnyPropertyFlags(EPropertyFlags::NonTransactional | EPropertyFlags::Deprecated)
						: !Field->HasAnyPropertyFlags(EPropertyFlags::Transient)))
					{
						Result = ValidateSnapshotProperty(Field, bTransacting);
						if (!Result) Result.error().PropertyRoute.insert(Result.error().PropertyRoute.begin(), Property->NamePrivate.ToString());
					}
				}, EPropertyScope::DeclaredOnly);
				return Result;
			}
			case DurinCodeGen::EPropertyGenFlags::Array:
			{
				const auto* ArrayProperty = static_cast<const FArrayProperty*>(Property);
				if (!ArrayProperty->HasArrayOps() || !ArrayProperty->GetInner()
					|| !ArrayProperty->HasCapability(EArrayOpsFlags::Count | EArrayOpsFlags::ConstTraversal
						| EArrayOpsFlags::RandomAccess | EArrayOpsFlags::DefaultGrow
						| EArrayOpsFlags::DetachedStorage | EArrayOpsFlags::TransactionalCommit))
				{
					return SnapshotFailure(EPropertySnapshotError::MissingArrayOperations, Property);
				}
				auto Result = ValidateSnapshotProperty(ArrayProperty->GetInner(), bTransacting);
				if (!Result) Result.error().PropertyRoute.insert(Result.error().PropertyRoute.begin(), Property->NamePrivate.ToString());
				return Result;
			}
			case DurinCodeGen::EPropertyGenFlags::Map:
			{
				const auto* MapProperty = static_cast<const FMapProperty*>(Property);
				if (!MapProperty->HasMapOps() || !MapProperty->GetKeyProp() || !MapProperty->GetValueProp()
					|| !MapProperty->HasCapability(EMapOpsFlags::Count | EMapOpsFlags::ConstTraversal
						| EMapOpsFlags::Insert | EMapOpsFlags::DetachedStorage | EMapOpsFlags::TransactionalCommit))
				{
					return SnapshotFailure(EPropertySnapshotError::MissingMapOperations, Property);
				}
				if (const auto Result = ValidateCanonicalMapKeyProperty(MapProperty->GetKeyProp()); !Result)
				{
					auto Failure = SnapshotFailure(EPropertySnapshotError::InvalidMapKey, Property);
					Failure.error().Cause = Result.error();
					return Failure;
				}
				auto Result = ValidateSnapshotProperty(MapProperty->GetKeyProp(), bTransacting);
				if (Result) Result = ValidateSnapshotProperty(MapProperty->GetValueProp(), bTransacting);
				if (!Result) Result.error().PropertyRoute.insert(Result.error().PropertyRoute.begin(), Property->NamePrivate.ToString());
				return Result;
			}
			default:
				return SnapshotFailure(EPropertySnapshotError::UnsupportedKind, Property);
			}
		}
	}

	auto FArchiveLogicalTypeDescriptor::Scalar(bool bInSigned, uint8 InBitWidth, bool bInFloating) -> FArchiveLogicalTypeDescriptor
	{
		return {.Kind = EKind::Scalar, .bSigned = bInSigned, .bFloating = bInFloating, .BitWidth = InBitWidth};
	}
	auto FArchiveLogicalTypeDescriptor::Enum(FName InQualifiedType, bool bInSigned, uint8 InBitWidth) -> FArchiveLogicalTypeDescriptor
	{
		return {.Kind = EKind::Enum, .bSigned = bInSigned, .BitWidth = InBitWidth, .QualifiedType = InQualifiedType};
	}
	auto FArchiveLogicalTypeDescriptor::String() -> FArchiveLogicalTypeDescriptor { return {.Kind = EKind::String}; }
	auto FArchiveLogicalTypeDescriptor::Name() -> FArchiveLogicalTypeDescriptor { return {.Kind = EKind::Name}; }
	auto FArchiveLogicalTypeDescriptor::Guid() -> FArchiveLogicalTypeDescriptor { return {.Kind = EKind::Guid}; }
	auto FArchiveLogicalTypeDescriptor::Bytes() -> FArchiveLogicalTypeDescriptor { return {.Kind = EKind::Bytes}; }
	auto FArchiveLogicalTypeDescriptor::BulkData() -> FArchiveLogicalTypeDescriptor { return {.Kind = EKind::BulkData}; }
	auto FArchiveLogicalTypeDescriptor::Object(FName Type) -> FArchiveLogicalTypeDescriptor { return {.Kind = EKind::Object, .QualifiedType = Type}; }
	auto FArchiveLogicalTypeDescriptor::SoftObject(FName Type) -> FArchiveLogicalTypeDescriptor { return {.Kind = EKind::SoftObject, .QualifiedType = Type}; }
	auto FArchiveLogicalTypeDescriptor::WeakObject(FName Type) -> FArchiveLogicalTypeDescriptor { return {.Kind = EKind::WeakObject, .QualifiedType = Type}; }
	auto FArchiveLogicalTypeDescriptor::Struct(FName Type, uint32 Version) -> FArchiveLogicalTypeDescriptor
	{
		return {.Kind = EKind::Struct, .QualifiedType = Type, .NativeFieldVersion = Version};
	}
	auto FArchiveLogicalTypeDescriptor::Array(FArchiveLogicalTypeDescriptor Element) -> FArchiveLogicalTypeDescriptor
	{
		FArchiveLogicalTypeDescriptor Result{.Kind = EKind::Array};
		Result.ElementType = std::make_shared<FArchiveLogicalTypeDescriptor>(std::move(Element));
		return Result;
	}
	auto FArchiveLogicalTypeDescriptor::Map(FArchiveLogicalTypeDescriptor Key, FArchiveLogicalTypeDescriptor Value) -> FArchiveLogicalTypeDescriptor
	{
		FArchiveLogicalTypeDescriptor Result{.Kind = EKind::Map};
		Result.KeyType = std::make_shared<FArchiveLogicalTypeDescriptor>(std::move(Key));
		Result.ValueType = std::make_shared<FArchiveLogicalTypeDescriptor>(std::move(Value));
		return Result;
	}
	auto FArchiveLogicalTypeDescriptor::FixedArray(FArchiveLogicalTypeDescriptor Element, uint32 Dimension) -> FArchiveLogicalTypeDescriptor
	{
		FArchiveLogicalTypeDescriptor Result{.Kind = EKind::FixedArray, .FixedArrayDimension = Dimension};
		Result.ElementType = std::make_shared<FArchiveLogicalTypeDescriptor>(std::move(Element));
		return Result;
	}

	FObjectArchive::FObjectArchive(FArchiveState State, FArchiveVersionContext Versions)
		: FArchive(std::move(State), std::move(Versions))
	{
		EnableCapabilities(EArchiveCapability::StructuredFields
			| EArchiveCapability::SoftObjectReferences);
	}
	auto FObjectArchive::PrepareOverriddenPropertyRestoration(DObject& Object) -> void
	{
		OverrideRestoration.reset(new FOverriddenPropertyRestoreContext(Object, *this));
	}
	auto FObjectArchive::ObserveOverriddenProperty() -> void
	{
		if (!OverrideRestoration) return;
		auto& Context = *OverrideRestoration;
		if (IsError() || Context.Reason == EOverrideRestoreFallbackReason::FilteredContext) return;
		auto Path = PropertyChain.GetVisitorPath().ToDurablePath();
		if (ObjectScopes.empty() || !Path || Path->empty()
			|| Path->size() > ArchiveMaxDepth || Context.Candidates.size() >= ArchiveMaxFields
			|| Path->back().Kind != EAuthoredOverridePathTokenKind::Field)
		{
			Fail(EArchiveFailureCode::InvalidData, "Cannot record the overridden property path.");
			return;
		}
		Context.PathVisits += Path->size();
		Context.Candidates.push_back({std::move(*Path), EAuthoredOverrideProvenance::Forced});
	}
	auto FObjectArchive::TakeOverriddenPropertyRestoration() -> std::unique_ptr<FOverriddenPropertyRestoreContext>
	{
		if (OverrideRestoration)
		{
			OverrideRestoration->bComplete = OverrideRestoration->bSawObject && !IsError() && ObjectScopes.empty();
			OverrideRestoration->Traversal = PropertyChain.State;
			OverrideRestoration->TraversalRevision = PropertyChain.State->Revision;
			if (!OverrideRestoration->bComplete) OverrideRestoration->Reason = EOverrideRestoreFallbackReason::ArchiveFailure;
		}
		return std::move(OverrideRestoration);
	}
	auto FOverriddenPropertyRestoreContext::IsEligible() const -> bool
	{
		const auto Current = Traversal.lock();
		return bComplete && Reason != EOverrideRestoreFallbackReason::FilteredContext
			&& Reason != EOverrideRestoreFallbackReason::ArchiveFailure
			&& Current && Current->Revision == TraversalRevision;
	}

	auto FObjectArchive::FObjectScopeState::FField::Bucket(size_t Count) const -> size_t
	{
		return (GetTypeHash(Name) ^ (GetTypeHash(DeclaringType) * 31) ^ Depth) % Count;
	}

	auto FObjectArchive::FObjectScopeState::AddField(const FArchiveFieldView& Field, size_t Depth) -> bool
	{
		if (Fields.size() == Buckets.size())
		{
			Buckets.assign(Buckets.empty() ? 16 : Buckets.size() * 2, 0);
			size_t Index = 0;
			for (auto& Entry : Fields)
				Entry.Previous = std::exchange(Buckets[Entry.Bucket(Buckets.size())], ++Index);
		}
		FField Entry{Field.DeclaringType, Field.Name, Depth, 0};
		auto& Head = Buckets[Entry.Bucket(Buckets.size())];
		for (size_t Link = Head; Link; Link = Fields[Link - 1].Previous)
		{
			const auto& Other = Fields[Link - 1];
			if (Other.Depth == Depth && Other.Name == Field.Name && Other.DeclaringType == Field.DeclaringType)
				return false;
		}
		Entry.Previous = Head;
		Fields.push_back(Entry);
		Head = Fields.size();
		return true;
	}

	auto FObjectArchive::FObjectScopeState::LeaveRecord(size_t Depth) -> void
	{
		while (!Fields.empty() && Fields.back().Depth == Depth)
		{
			const auto& Entry = Fields.back();
			Buckets[Entry.Bucket(Buckets.size())] = Entry.Previous;
			Fields.pop_back();
		}
	}

	auto FObjectArchive::PopPropertySegment() -> void
	{
		if (!ObjectScopes.empty() && ObjectScopes.back().bCheckFields)
			ObjectScopes.back().LeaveRecord(PropertyChain.State->Depth);
		PropertyChain.Pop();
	}

	auto FObjectArchive::GetPathString() const -> std::string
	{
		std::string Path;
		const auto& Chain = *PropertyChain.State;
		size_t Depth = 0;
		auto AppendSegments = [&](size_t End)
		{
			for (; Depth < End; ++Depth)
			{
				const auto& Segment = Chain.Segments[Depth];
				switch (Segment.Kind)
				{
				case EPropertyVisitorSegmentKind::Field:
					Path += std::format(".Field[{}::{}]", Segment.DeclaringType.ToString(), Segment.Name.ToString());
					break;
				case EPropertyVisitorSegmentKind::FixedArrayElement: Path += std::format(".Fixed[{}]", Segment.Index); break;
				case EPropertyVisitorSegmentKind::ArrayElement: Path += std::format(".Array[{}]", Segment.Index); break;
				case EPropertyVisitorSegmentKind::MapKey: Path += std::format(".MapKey[{}]", Segment.Index); break;
				case EPropertyVisitorSegmentKind::MapValue: Path += std::format(".MapValue[{}]", Segment.Index); break;
				}
			}
		};
		for (size_t Index = 0; Index < ObjectScopes.size(); ++Index)
		{
			const auto& Scope = ObjectScopes[Index];
			AppendSegments(Index + 1 < ObjectScopes.size() ? ObjectScopes[Index + 1].PreviousChainBase : Chain.Base);
			const auto& Object = *Scope.Object;
			Path += std::format("Object[?:{}:{}]", Object.GetClass() ? Object.GetClass()->GetQualifiedName().ToString() : "?",
				Object.GetObjectPath());
		}
		AppendSegments(Chain.Depth);
		return Path;
	}

	auto FObjectArchive::EnterObject(DObject& Object) -> FArchiveObjectScope
	{
		if (!HasCapability(EArchiveCapability::StructuredFields))
		{
			Fail(EArchiveFailureCode::UnsupportedCapability, "Object scopes require StructuredFields.");
			return {};
		}
		auto& Scope = ObjectScopes.emplace_back();
		Scope.Object = &Object;
		Scope.PreviousOpenFields = OpenFieldScopes;
		Scope.bCheckFields = GetPurpose() != EArchivePurpose::Duplicate;
		if (OverrideRestoration)
		{
			auto& Context = *OverrideRestoration;
			if (Context.bSawObject || Context.Target.ResolveObjectPtr() != &Object)
				Context.Reason = EOverrideRestoreFallbackReason::ArchiveFailure;
			Context.bSawObject = true;
		}
		ObjectScopes.back().PreviousChainBase = PropertyChain.State->Base;
		PropertyChain.State->Base = PropertyChain.State->Depth;
		++PropertyChain.State->Revision;
		FArchiveObjectScope Result(this);
		OnEnterObject(Object);
		return Result;
	}

	auto FArchiveFieldView::MakeDescriptor() const -> FArchiveFieldDescriptor
	{
		if (Native) return *Native;
		auto Type = MakeLogicalTypeDescriptor(Property);
		const uint32 Dimension = Property->GetArrayDim();
		if (Dimension > 1) Type = FArchiveLogicalTypeDescriptor::FixedArray(std::move(Type), Dimension);
		return {DeclaringType, Name, std::move(Type), Dimension, Property->GetPropertyFlags()};
	}

	auto FObjectArchive::EnterField(FProperty& Property, FName FallbackOwner) -> FArchiveFieldScope
	{
		auto* Owner = Property.GetOwnerVariant().ToDObject();
		if (auto* Class = Cast<DClass>(Owner)) FallbackOwner = Class->GetQualifiedName();
		else if (auto* Struct = Cast<DStruct>(Owner)) FallbackOwner = Struct->GetQualifiedName();
		return EnterFieldView({FallbackOwner, Property.NamePrivate, &Property, nullptr});
	}

	auto FObjectArchive::EnterField(const FArchiveFieldDescriptor& Field) -> FArchiveFieldScope
	{
		return EnterFieldView({Field.DeclaringType, Field.Name, nullptr, &Field});
	}

	auto FObjectArchive::EnterFieldView(const FArchiveFieldView& Field) -> FArchiveFieldScope
	{
		if (!HasCapability(EArchiveCapability::StructuredFields))
		{
			Fail(EArchiveFailureCode::UnsupportedCapability, "Field scopes require StructuredFields.");
			return {};
		}
		if (!ObjectScopes.empty())
		{
			auto& Scope = ObjectScopes.back();
			if (Scope.bCheckFields && !Scope.AddField(Field, PropertyChain.State->Depth))
				Fail(EArchiveFailureCode::DuplicateField, std::format("Field '{}::{}' was serialized more than once.",
					Field.DeclaringType.ToString(), Field.Name.ToString()));
		}
		++OpenFieldScopes;
		PropertyChain.Push(EPropertyVisitorSegmentKind::Field, 0, Field.DeclaringType, Field.Name);
		FArchiveFieldScope Result(this);
		OnEnterField(Field);
		return Result;
	}
	auto FObjectArchive::EnterFixedArrayElement(uint64 Index) -> FArchivePathScope
	{
		PropertyChain.Push(EPropertyVisitorSegmentKind::FixedArrayElement, Index);
		FArchivePathScope Result(this);
		OnEnterFixedArrayElement(Index);
		return Result;
	}
	auto FObjectArchive::EnterArrayElement(uint64 Index) -> FArchivePathScope
	{
		PropertyChain.Push(EPropertyVisitorSegmentKind::ArrayElement, Index);
		FArchivePathScope Result(this);
		OnEnterArrayElement(Index);
		return Result;
	}
	auto FObjectArchive::EnterMapKey(uint64 Index) -> FArchivePathScope
	{
		PropertyChain.Push(EPropertyVisitorSegmentKind::MapKey, Index);
		FArchivePathScope Result(this);
		OnEnterMapKey(Index);
		return Result;
	}
	auto FObjectArchive::EnterMapValue(uint64 Index) -> FArchivePathScope
	{
		PropertyChain.Push(EPropertyVisitorSegmentKind::MapValue, Index);
		FArchivePathScope Result(this);
		OnEnterMapValue(Index);
		return Result;
	}

	auto FObjectArchive::NotifyCanonicalMapKey(uint64 Index, FByteView Token) -> void
	{
		if (IsError()) return;
		auto& Chain = *PropertyChain.State;
		if (Chain.Depth > Chain.Base)
		{
			// Loading discovers the token inside the active value scope. Saving
			// announces it before the key, possibly inside an outer Map value.
			if (IsSaving())
			{
				if (Chain.Depth == Chain.Segments.size()) Chain.Segments.emplace_back();
				auto& Next = Chain.Segments[Chain.Depth];
				Next.Kind = EPropertyVisitorSegmentKind::MapKey;
				Next.Index = Index;
				Next.CanonicalMapKey.assign(Token.begin(), Token.end());
			}
			else Chain.Segments[Chain.Depth - 1].CanonicalMapKey.assign(Token.begin(), Token.end());
		}
		++Chain.Revision;
		OnCanonicalMapKey(Index, Token);
	}

	auto FObjectArchive::MarkBaseReflectedFieldsSerialized() -> void
	{
		if (ObjectScopes.empty()) return;
		auto& Scope = ObjectScopes.back();
		if (Scope.bBaseMarked)
		{
			Fail(EArchiveFailureCode::DuplicateBaseReflectedFields, "Base reflected fields were serialized more than once.");
			return;
		}
		Scope.bBaseMarked = true;
	}

	auto FObjectArchive::CloseFieldScope() -> void
	{
		if (OpenFieldScopes == 0)
		{
			Fail(EArchiveFailureCode::UnbalancedScope, "A field scope closed without a matching open scope.");
			return;
		}
		OnLeaveField();
		PopPropertySegment();
		--OpenFieldScopes;
	}
	auto FObjectArchive::ClosePathScope() -> void { OnLeavePath(); PopPropertySegment(); }

	auto FObjectArchive::CloseObjectScope() -> void
	{
		if (ObjectScopes.empty())
		{
			Fail(EArchiveFailureCode::UnbalancedScope, "An object scope closed without a matching open scope.");
			return;
		}
		const FObjectScopeState& Scope = ObjectScopes.back();
		if (OpenFieldScopes != Scope.PreviousOpenFields)
			Fail(EArchiveFailureCode::UnbalancedScope, "An object scope closed while a field scope remained active.");
		else if (!Scope.bBaseMarked)
			Fail(EArchiveFailureCode::MissingBaseReflectedFields, "The base reflected field walk was not serialized.");
		OnLeaveObject();
		PropertyChain.State->Depth = PropertyChain.State->Base;
		PropertyChain.State->Base = Scope.PreviousChainBase;
		++PropertyChain.State->Revision;
		ObjectScopes.pop_back();
	}

	FArchiveObjectScope::FArchiveObjectScope(FArchiveObjectScope&& Other) noexcept : Archive(std::exchange(Other.Archive, nullptr)) {}
	auto FArchiveObjectScope::operator=(FArchiveObjectScope&& Other) noexcept -> FArchiveObjectScope&
	{
		if (this != &Other) { if (Archive) Archive->CloseObjectScope(); Archive = std::exchange(Other.Archive, nullptr); }
		return *this;
	}
	FArchiveObjectScope::~FArchiveObjectScope() { if (Archive) Archive->CloseObjectScope(); }
	FArchiveFieldScope::FArchiveFieldScope(FArchiveFieldScope&& Other) noexcept : Archive(std::exchange(Other.Archive, nullptr)) {}
	auto FArchiveFieldScope::operator=(FArchiveFieldScope&& Other) noexcept -> FArchiveFieldScope&
	{
		if (this != &Other) { if (Archive) Archive->CloseFieldScope(); Archive = std::exchange(Other.Archive, nullptr); }
		return *this;
	}
	FArchiveFieldScope::~FArchiveFieldScope() { if (Archive) Archive->CloseFieldScope(); }
	FArchivePathScope::FArchivePathScope(FArchivePathScope&& Other) noexcept : Archive(std::exchange(Other.Archive, nullptr)) {}
	auto FArchivePathScope::operator=(FArchivePathScope&& Other) noexcept -> FArchivePathScope&
	{
		if (this != &Other) { if (Archive) Archive->ClosePathScope(); Archive = std::exchange(Other.Archive, nullptr); }
		return *this;
	}
	FArchivePathScope::~FArchivePathScope() { if (Archive) Archive->ClosePathScope(); }

	auto FObjectArchive::OnEnterObject(DObject&) -> void {}
	auto FObjectArchive::OnLeaveObject() -> void {}
	auto FObjectArchive::OnEnterField(const FArchiveFieldView&) -> void {}
	auto FObjectArchive::OnLeaveField() -> void {}
	auto FObjectArchive::OnEnterFixedArrayElement(uint64) -> void {}
	auto FObjectArchive::OnEnterArrayElement(uint64) -> void {}
	auto FObjectArchive::OnEnterMapKey(uint64) -> void {}
	auto FObjectArchive::OnEnterMapValue(uint64) -> void {}
	auto FObjectArchive::OnCanonicalMapKey(uint64, FByteView) -> void {}
	auto FObjectArchive::OnLeavePath() -> void {}
	auto FObjectArchive::OnReflectedPropertyValue(FProperty&, const void*, uint32) -> void {}
	auto FObjectArchive::OnResolvePropertySaveValue(
		FProperty&, const void* Container, uint32 ArrayIndex,
		FArchivePropertySaveValue& OutValue) -> EArchivePropertySaveDisposition
	{
		OutValue = {Container, ArrayIndex};
		return EArchivePropertySaveDisposition::LiveValue;
	}
	auto FObjectArchive::ResolvePropertySaveValue(
		FProperty& Property, const void* Container, uint32 ArrayIndex,
		FArchivePropertySaveValue& OutValue) -> EArchivePropertySaveDisposition
	{
		return OnResolvePropertySaveValue(Property, Container, ArrayIndex, OutValue);
	}
	auto FObjectArchive::NotifyReflectedPropertyValue(
		FProperty& Property, const void* Container, uint32 ArrayIndex) -> void
	{
		OnReflectedPropertyValue(Property, Container, ArrayIndex);
	}

	auto FObjectArchive::SerializeObjectReference(DObject*&) -> void
	{
		Fail(EArchiveFailureCode::UnsupportedCapability, "This Archive does not support ObjectReferences.");
	}
	auto FObjectArchive::SerializeSoftObjectValue(FSoftObjectPath& Value) -> void
	{
		if (!IsCurrentFieldAvailable()) return;
		if (!HasCapability(EArchiveCapability::SoftObjectReferences))
		{
			Fail(EArchiveFailureCode::UnsupportedCapability, "This Archive does not support SoftObjectReferences.");
			return;
		}
		uint8 Kind = IsSaving() && Value.IsValid() ? 1 : 0;
		*this << Kind;
		if (IsError()) return;
		if (Kind == 0) { if (IsLoading()) Value = {}; return; }
		if (Kind != 1) { Fail(EArchiveFailureCode::InvalidData, "Unknown soft object reference tag."); return; }
		std::string Path = IsSaving() ? Value.ToString() : std::string();
		uint64 PathBytes = static_cast<uint64>(Path.size());
		*this << PathBytes;
		if (IsError()) return;
		if (PathBytes == 0 || PathBytes > MaximumSoftObjectPathBytes
			|| (IsLoading() && PathBytes > GetRemainingPayloadBytes()))
		{
			Fail(EArchiveFailureCode::InvalidPath,
				"Soft object path payload is empty, truncated, or exceeds 1 MiB.");
			return;
		}
		if (IsLoading()) Path.resize(static_cast<size_t>(PathBytes));
		SerializeRawBytes(std::as_writable_bytes(std::span<char>(Path.data(), Path.size())));
		if (IsError()) return;
		if (IsLoading())
		{
			FSoftObjectPath Loaded;
			if (const auto PathValidation = FSoftObjectPath::TryCreateWithDiagnostic(Path, Loaded); !PathValidation)
			{
				ValueFailureCause = PathValidation.error();
				Fail(EArchiveFailureCode::InvalidPath, ToString(PathValidation.error()));
			}
			else Value = std::move(Loaded);
		}
	}

	auto FObjectArchive::SerializeWeakObjectReference(FWeakObjectPtr& Value) -> void
	{
		DObject* Object = IsSaving() ? Value.Get() : nullptr;
		SerializeObjectReference(Object);
		if (IsLoading() && !IsError()) Value.SetObject(Object);
	}

	FObjectMemoryWriter::FObjectMemoryWriter(FByteBuffer& InBytes, EArchivePurpose Purpose)
		: FObjectArchive({EArchiveDirection::Save, Purpose,
			EArchiveCapability::StructuredFields | EArchiveCapability::RawBytes
			| EArchiveCapability::Position
			| EArchiveCapability::SoftObjectReferences
			| ((Purpose == EArchivePurpose::PropertySnapshot || Purpose == EArchivePurpose::Transaction) ? EArchiveCapability::CanonicalMapOrder : EArchiveCapability::None)})
		, Bytes(InBytes)
	{
	}

	auto FObjectMemoryWriter::SerializeRawBytes(FMutableByteView Data) -> void
	{
		if (IsError()) return;
		Bytes.insert(Bytes.end(), Data.begin(), Data.end());
	}

	FObjectMemoryReader::FObjectMemoryReader(FByteView InBytes, EArchivePurpose Purpose)
		: FObjectArchive({EArchiveDirection::Load, Purpose,
			EArchiveCapability::StructuredFields | EArchiveCapability::RawBytes
			| EArchiveCapability::Position
			| EArchiveCapability::SoftObjectReferences
			| EArchiveCapability::RemainingPayload
			| ((Purpose == EArchivePurpose::PropertySnapshot || Purpose == EArchivePurpose::Transaction) ? EArchiveCapability::CanonicalMapOrder : EArchiveCapability::None)})
		, Bytes(InBytes)
	{
	}

	auto FObjectMemoryReader::SerializeRawBytes(FMutableByteView Data) -> void
	{
		if (IsError()) return;
		if (Data.size() > GetRemainingPayloadBytes())
		{
			Fail(EArchiveFailureCode::TruncatedPayload, "Truncated byte payload.");
			return;
		}
		if (!Data.empty()) std::memcpy(Data.data(), Bytes.data() + Offset, Data.size());
		Offset += Data.size();
	}

	auto RequireObjectArchive(FArchive& Ar) -> FObjectArchive*
	{
		auto* ObjectArchive = dynamic_cast<FObjectArchive*>(&Ar);
		if (!ObjectArchive)
			Ar.Fail(EArchiveFailureCode::UnsupportedCapability,
				"Reflected object serialization requires a CoreDObject object Archive.");
		return ObjectArchive;
	}

	auto EnterArchiveObject(FArchive& Ar, DObject& Object) -> FArchiveObjectScope
	{
		auto* ObjectArchive = RequireObjectArchive(Ar);
		return ObjectArchive ? ObjectArchive->EnterObject(Object) : FArchiveObjectScope{};
	}

	auto EnterArchiveField(FArchive& Ar, const FArchiveFieldDescriptor& Field) -> FArchiveFieldScope
	{
		auto* ObjectArchive = RequireObjectArchive(Ar);
		return ObjectArchive ? ObjectArchive->EnterField(Field) : FArchiveFieldScope{};
	}

	auto EnterArchiveFixedArrayElement(FArchive& Ar, uint64 Index) -> FArchivePathScope
	{
		auto* ObjectArchive = RequireObjectArchive(Ar);
		return ObjectArchive ? ObjectArchive->EnterFixedArrayElement(Index) : FArchivePathScope{};
	}

	auto EnterArchiveArrayElement(FArchive& Ar, uint64 Index) -> FArchivePathScope
	{
		auto* ObjectArchive = RequireObjectArchive(Ar);
		return ObjectArchive ? ObjectArchive->EnterArrayElement(Index) : FArchivePathScope{};
	}

	auto EnterArchiveMapKey(FArchive& Ar, uint64 Index) -> FArchivePathScope
	{
		auto* ObjectArchive = RequireObjectArchive(Ar);
		return ObjectArchive ? ObjectArchive->EnterMapKey(Index) : FArchivePathScope{};
	}

	auto EnterArchiveMapValue(FArchive& Ar, uint64 Index) -> FArchivePathScope
	{
		auto* ObjectArchive = RequireObjectArchive(Ar);
		return ObjectArchive ? ObjectArchive->EnterMapValue(Index) : FArchivePathScope{};
	}

	auto NotifyArchiveCanonicalMapKey(
		FArchive& Ar, uint64 Index, FByteView Token) -> void
	{
		if (auto* ObjectArchive = RequireObjectArchive(Ar))
			ObjectArchive->NotifyCanonicalMapKey(Index, Token);
	}

	auto MarkArchiveBaseReflectedFieldsSerialized(FArchive& Ar) -> void
	{
		if (auto* ObjectArchive = RequireObjectArchive(Ar))
			ObjectArchive->MarkBaseReflectedFieldsSerialized();
	}

	auto NotifyArchiveReflectedPropertyValue(
		FArchive& Ar, FProperty& Property, const void* Container, uint32 ArrayIndex) -> void
	{
		if (auto* ObjectArchive = RequireObjectArchive(Ar))
			ObjectArchive->NotifyReflectedPropertyValue(Property, Container, ArrayIndex);
	}

	auto SerializeArchiveObjectReference(FArchive& Ar, DObject*& Value) -> void
	{
		if (auto* ObjectArchive = RequireObjectArchive(Ar)) ObjectArchive->SerializeObjectReference(Value);
	}

	auto SerializeArchiveSoftObjectValue(FArchive& Ar, FSoftObjectPath& Value) -> void
	{
		if (auto* ObjectArchive = RequireObjectArchive(Ar)) ObjectArchive->SerializeSoftObjectValue(Value);
	}

	auto SerializeArchiveWeakObjectReference(FArchive& Ar, FWeakObjectPtr& Value) -> void
	{
		if (auto* ObjectArchive = RequireObjectArchive(Ar)) ObjectArchive->SerializeWeakObjectReference(Value);
	}

	auto FPropertyValueSnapshot::operator=(const FPropertyValueSnapshot& Other) -> FPropertyValueSnapshot&
	{
		if (this == &Other) return *this;
		FPropertyValueSnapshot Copy(Other);
		*this = std::move(Copy);
		return *this;
	}

	FPropertyValueSnapshot::FPropertyValueSnapshot(FPropertyValueSnapshot&& Other) noexcept
		: Payload(std::exchange(Other.Payload, {}))
		, StrongReferences(std::move(Other.StrongReferences))
	{
	}

	auto FPropertyValueSnapshot::operator=(FPropertyValueSnapshot&& Other) noexcept -> FPropertyValueSnapshot&
	{
		if (this == &Other) return *this;
		Payload = std::exchange(Other.Payload, {});
		StrongReferences = std::move(Other.StrongReferences);
		return *this;
	}

	auto FPropertyValueSnapshot::operator==(const FPropertyValueSnapshot& Other) const -> bool
	{
		if (this == &Other) return true;
		const FProperty* Property = Payload.GetProperty();
		if (Property != Other.Payload.GetProperty()) return false;
		if (!Property) return true;
		if (Property->GetKind() == DurinCodeGen::EPropertyGenFlags::WeakObject) return Payload == Other.Payload;

		FReflectedValueStorage Left;
		FReflectedValueStorage Right;
		if (Left.DefaultConstruct(Property, 0)
			&& Right.DefaultConstruct(Property, 0)
			&& RestorePropertyValue(Property, Left.GetContainer(), 0, *this)
			&& RestorePropertyValue(Property, Right.GetContainer(), 0, Other))
		{
			return ArePropertyValuesIdentical(
				Property, Left.GetContainer(), 0, Right.GetContainer(), 0);
		}
		return Payload.GetBytes() == Other.Payload.GetBytes()
			&& std::ranges::equal(StrongReferences, Other.StrongReferences, {},
				&TStrongObjectPtr<DObject>::Get, &TStrongObjectPtr<DObject>::Get);
	}

	auto ArePropertySnapshotTypesCompatible(
		const FProperty* CapturedProperty,
		const FProperty* CandidateProperty
	) -> bool
	{
		if (CapturedProperty == CandidateProperty) return CapturedProperty != nullptr;
		if (!CapturedProperty || !CandidateProperty
			|| CapturedProperty->GetKind() != CandidateProperty->GetKind()
			|| CapturedProperty->GetArrayDim() != CandidateProperty->GetArrayDim()
			|| CapturedProperty->GetElementSize() != CandidateProperty->GetElementSize())
		{
			return false;
		}

		auto ReferencedClassName = [](const FProperty* Property) {
			const DClass* Class = Property->GetReferencedClass();
			return Class ? Class->GetQualifiedName() : FName();
		};
		switch (CapturedProperty->GetKind())
		{
		case DurinCodeGen::EPropertyGenFlags::Object:
		case DurinCodeGen::EPropertyGenFlags::SoftObject:
		case DurinCodeGen::EPropertyGenFlags::WeakObject:
			return ReferencedClassName(CapturedProperty)
				== ReferencedClassName(CandidateProperty);
		case DurinCodeGen::EPropertyGenFlags::Struct:
		{
			const DStruct* CapturedStruct =
				static_cast<const FStructProperty*>(CapturedProperty)->GetStruct();
			const DStruct* CandidateStruct =
				static_cast<const FStructProperty*>(CandidateProperty)->GetStruct();
			return CapturedStruct && CandidateStruct
				&& CapturedStruct->GetQualifiedName() == CandidateStruct->GetQualifiedName();
		}
		case DurinCodeGen::EPropertyGenFlags::Array:
			return ArePropertySnapshotTypesCompatible(
				static_cast<const FArrayProperty*>(CapturedProperty)->GetInner(),
				static_cast<const FArrayProperty*>(CandidateProperty)->GetInner());
		case DurinCodeGen::EPropertyGenFlags::Map:
		{
			const auto* CapturedMap = static_cast<const FMapProperty*>(CapturedProperty);
			const auto* CandidateMap = static_cast<const FMapProperty*>(CandidateProperty);
			return ArePropertySnapshotTypesCompatible(
				CapturedMap->GetKeyProp(), CandidateMap->GetKeyProp())
				&& ArePropertySnapshotTypesCompatible(
					CapturedMap->GetValueProp(), CandidateMap->GetValueProp());
		}
		case DurinCodeGen::EPropertyGenFlags::Enum:
		{
			const DEnum* CapturedEnum =
				static_cast<const FEnumProperty*>(CapturedProperty)->GetEnum();
			const DEnum* CandidateEnum =
				static_cast<const FEnumProperty*>(CandidateProperty)->GetEnum();
			return CapturedEnum && CandidateEnum
				&& CapturedEnum->GetQualifiedName() == CandidateEnum->GetQualifiedName();
		}
		default:
			return true;
		}
	}

	static auto SnapshotArchiveFailure(const FObjectArchive& Archive, const FProperty* Property,
		uint32 ArrayIndex, EPropertySnapshotOperation Operation) -> std::expected<void, FPropertySnapshotError>
	{
		auto Result = SnapshotFailure(EPropertySnapshotError::ArchiveFailure, Property, ArrayIndex, Operation);
		if (const auto* Failure = Archive.GetFailure())
		{
			Result.error().ArchiveCode = Failure->Code;
			Result.error().ArchivePath = Failure->Path;
		}
		Result.error().Cause = Archive.GetValueFailureCause();
		if (const auto* Failure = Archive.GetFailure(); Failure && std::holds_alternative<std::monostate>(Result.error().Cause))
			Result.error().Message = Failure->Message;
		return Result;
	}

	auto ValidatePropertyValueSnapshotType(const FProperty* Property, bool bTransacting) -> std::expected<void, FPropertySnapshotError>
	{ return ValidateSnapshotProperty(Property, bTransacting); }

	auto CapturePropertyValuePayload(
		const FProperty* Property,
		const void* Container,
		uint32 ArrayIndex,
		FPropertyValueSnapshotPayload& OutPayload,
		bool bTransacting
	) -> std::expected<void, FPropertySnapshotError>
	{
		constexpr auto Operation = EPropertySnapshotOperation::Capture;
		if (!Container)
		{
			return SnapshotFailure(EPropertySnapshotError::NullContainer, Property, ArrayIndex, Operation);
		}
		if (auto Result = ValidateSnapshotProperty(Property, bTransacting); !Result)
		{
			Result.error().Operation = Operation;
			return Result;
		}
		if (ArrayIndex >= Property->GetArrayDim())
		{
			return SnapshotFailure(EPropertySnapshotError::InvalidArrayIndex, Property, ArrayIndex, Operation);
		}

		class FSnapshotWriter final : public FObjectMemoryWriter, private FReferenceCollector
		{
		public:
			explicit FSnapshotWriter(FPropertyValueSnapshotPayload& Payload)
				: FObjectMemoryWriter(Payload.Bytes, Payload.bTransacting ? EArchivePurpose::Transaction : EArchivePurpose::PropertySnapshot)
				, References(Payload.ReferencedObjectKeys)
				, WeakOffsets(Payload.WeakReferenceOffsets)
			{
				EnableCapabilities(EArchiveCapability::ObjectReferences);
			}
			auto SerializeObjectReference(DObject*& Object) -> void override
			{
				uint64 Id = 0;
				if (Object)
				{
					const FObjectKey Handle = FObjectKey(Object);
					auto It = std::find(References.begin(), References.end(), Handle);
					if (It == References.end())
					{
						References.push_back(Handle);
						Id = static_cast<uint64>(References.size());
					}
					else
					{
						Id = static_cast<uint64>(std::distance(References.begin(), It)) + 1;
					}
				}
				*this << Id;
			}
			auto SerializeWeakObjectReference(FWeakObjectPtr& Value) -> void override
			{
				WeakOffsets.push_back(static_cast<size_t>(Tell()));
				FObjectKey Handle = Value.GetKey();
				Handle.SerializeForSnapshot(*this);
			}
			auto AppendStructReferences() -> void
			{
				// Serialized IDs are positional. Append GC-only references after all IDs are assigned.
				for (FObjectKey Key : StructReferences)
					if (!std::ranges::contains(References, Key)) References.push_back(Key);
			}
		private:
			auto OnReflectedPropertyValue(FProperty& Field, const void* Storage, uint32 Index) -> void override
			{
				if (IsTransacting() || Field.GetKind() != DurinCodeGen::EPropertyGenFlags::Struct) return;
				// The outermost struct's schema already covers nested fields, including
				// omitted members and native references invisible to serialization.
				for (const auto& Segment : GetSerializedPropertyChain().GetSegments())
					if (Segment.Kind == EPropertyVisitorSegmentKind::Field) return;
				auto* Struct = static_cast<FStructProperty&>(Field).GetStruct();
				Private::FGCReferenceSchemaRegistry::Visit(Struct, Field.GetValuePtr(const_cast<void*>(Storage), Index), *this);
			}
			auto AddReferencedObject(DObject*& Object) -> void override
			{
				const FObjectKey Key(Object);
				if (!Key.IsNull() && !std::ranges::contains(StructReferences, Key)) StructReferences.push_back(Key);
			}
			std::vector<FObjectKey> StructReferences;
			std::vector<FObjectKey>& References;
			std::vector<size_t>& WeakOffsets;
		};

		FPropertyValueSnapshotPayload Payload;
		Payload.Property = Property;
		Payload.bTransacting = bTransacting;
		FSnapshotWriter Writer(Payload);
		SerializePropertyValue(Writer, const_cast<FProperty*>(Property), const_cast<void*>(Container), ArrayIndex, true);
		if (Writer.IsError())
		{
			return SnapshotArchiveFailure(Writer, Property, ArrayIndex, Operation);
		}
		Writer.AppendStructReferences();
		OutPayload = std::move(Payload);
		return {};
	}

	auto RestorePropertyValuePayload(
		const FProperty* Property,
		void* Container,
		uint32 ArrayIndex,
		const FPropertyValueSnapshotPayload& Payload,
		bool bPreserveOmittedFields
	) -> std::expected<void, FPropertySnapshotError>
	{
		constexpr auto Operation = EPropertySnapshotOperation::Restore;
		if (!Container)
		{
			return SnapshotFailure(EPropertySnapshotError::NullContainer, Property, ArrayIndex, Operation);
		}
		if (auto Result = ValidateSnapshotProperty(Property, Payload.bTransacting); !Result)
		{
			Result.error().Operation = Operation;
			return Result;
		}
		if (!ArePropertySnapshotTypesCompatible(Payload.Property, Property))
		{
			auto Result = SnapshotFailure(EPropertySnapshotError::IncompatibleType, Property, ArrayIndex, Operation);
			if (Payload.Property)
			{
				Result.error().ExpectedPropertyName = Payload.Property->NamePrivate.ToString();
				Result.error().ExpectedKind = Payload.Property->GetKind();
			}
			return Result;
		}
		if (ArrayIndex >= Property->GetArrayDim())
		{
			return SnapshotFailure(EPropertySnapshotError::InvalidArrayIndex, Property, ArrayIndex, Operation);
		}

		class FSnapshotReader final : public FObjectMemoryReader
		{
		public:
			FSnapshotReader(const FByteBuffer& InBytes, const std::vector<FObjectKey>& InReferences, bool bTransacting, bool bInPreserveOmitted)
				: FObjectMemoryReader(InBytes, bTransacting ? EArchivePurpose::Transaction : EArchivePurpose::PropertySnapshot), References(InReferences), bPreserveOmitted(bInPreserveOmitted)
			{
				EnableCapabilities(EArchiveCapability::ObjectReferences);
			}
			auto GetStructBaseline() -> EArchiveStructBaseline override
			{ return IsTransacting() || bPreserveOmitted ? EArchiveStructBaseline::Parent : EArchiveStructBaseline::Complete; }
			auto PreservesContainerParentValues() const -> bool override { return IsTransacting() || bPreserveOmitted; }

			auto SerializeObjectReference(DObject*& Object) -> void override
			{
				uint64 Id = 0;
				*this << Id;
				if (IsError()) return;
				if (Id > References.size())
				{
					SnapshotCode = EPropertySnapshotError::InvalidReferenceIndex;
					ReferenceIndex = Id;
					Fail(EArchiveFailureCode::InvalidObjectReference, "Invalid property snapshot reference identifier.");
					return;
				}
				Object = nullptr;
				if (Id != 0)
				{
					const FObjectKey Key = References[static_cast<size_t>(Id - 1)];
					Object = Key.ResolveObjectPtr();
				}
				if (Id != 0 && !Object)
				{
					SnapshotCode = EPropertySnapshotError::UnresolvedReference;
					ReferenceIndex = Id;
					Fail(EArchiveFailureCode::InvalidObjectReference, "Property snapshot hard reference no longer resolves.");
				}
			}
			auto SerializeWeakObjectReference(FWeakObjectPtr& Value) -> void override
			{
				FObjectKey Handle;
				Handle.SerializeForSnapshot(*this);
				if (!IsError()) Value.SetKey(Handle);
			}
			EPropertySnapshotError SnapshotCode = EPropertySnapshotError::ArchiveFailure;
			uint64 ReferenceIndex = 0;
		private:
			const std::vector<FObjectKey>& References;
			bool bPreserveOmitted;
		};

		FSnapshotReader Reader(Payload.Bytes, Payload.ReferencedObjectKeys, Payload.bTransacting, bPreserveOmittedFields);
		SerializeReflectedPropertyValue(
			Reader, *const_cast<FProperty*>(Property), Container, ArrayIndex, true);
		if (!Reader.IsError() && Reader.GetRemainingPayloadBytes() != 0)
		{
			Reader.SnapshotCode = EPropertySnapshotError::TrailingBytes;
			Reader.Fail(EArchiveFailureCode::TrailingData, "Property snapshot has trailing bytes.");
		}
		if (!Reader.IsError()) return {};
		auto Result = SnapshotArchiveFailure(Reader, Property, ArrayIndex, Operation);
		Result.error().Code = Reader.SnapshotCode;
		Result.error().ActualCount = Reader.SnapshotCode == EPropertySnapshotError::TrailingBytes
			? Reader.GetRemainingPayloadBytes() : Reader.ReferenceIndex;
		Result.error().ExpectedCount = (Reader.SnapshotCode == EPropertySnapshotError::InvalidReferenceIndex
			|| Reader.SnapshotCode == EPropertySnapshotError::UnresolvedReference)
			? Payload.ReferencedObjectKeys.size() : 0;
		return Result;
	}

	auto CapturePropertyValue(
		const FProperty* Property,
		const void* Container,
		uint32 ArrayIndex,
		FPropertyValueSnapshot& OutSnapshot
	) -> std::expected<void, FPropertySnapshotError>
	{
		FPropertyValueSnapshot Snapshot;
		if (auto Result = CapturePropertyValuePayload(
			Property, Container, ArrayIndex, Snapshot.Payload); !Result) return Result;
		Snapshot.StrongReferences.reserve(Snapshot.Payload.GetReferencedObjectKeys().size());
		for (FObjectKey Handle : Snapshot.Payload.GetReferencedObjectKeys())
		{
			if (DObject* Object = Handle.ResolveObjectPtr())
				Snapshot.StrongReferences.emplace_back(Object);
		}
		OutSnapshot = std::move(Snapshot);
		return {};
	}

	auto RestorePropertyValue(
		const FProperty* Property,
		void* Container,
		uint32 ArrayIndex,
		const FPropertyValueSnapshot& Snapshot
	) -> std::expected<void, FPropertySnapshotError>
	{
		return RestorePropertyValuePayload(
			Property, Container, ArrayIndex, Snapshot.Payload);
	}

	auto ToString(const FPropertySnapshotError& Error) -> std::string
	{
		if (!std::holds_alternative<std::monostate>(Error.Cause))
			return std::visit([](const auto& Cause) -> std::string {
				using T = std::decay_t<decltype(Cause)>;
				if constexpr (std::is_same_v<T, std::monostate>) return {};
				else return ToString(Cause);
			}, Error.Cause);
		if (!Error.Message.empty()) return Error.Message;
		if (!Error.HasError()) return {};
		switch (Error.Code)
		{
		case EPropertySnapshotError::NullProperty: return "Cannot snapshot a null property.";
		case EPropertySnapshotError::MissingStruct: return "Cannot snapshot a struct property without reflected fields.";
		case EPropertySnapshotError::MissingArrayOperations: return "Cannot snapshot an array without Count, ConstTraversal, RandomAccess, DefaultGrow, DetachedStorage, and TransactionalCommit.";
		case EPropertySnapshotError::MissingMapOperations: return "Cannot snapshot a map without Count, ConstTraversal, Insert, DetachedStorage, and TransactionalCommit.";
		case EPropertySnapshotError::UnsupportedKind: return "The reflected property kind does not support value snapshots.";
		case EPropertySnapshotError::None: return {};
		case EPropertySnapshotError::NullContainer: return Error.Operation == EPropertySnapshotOperation::Capture
			? "Cannot snapshot a property from a null container." : "Cannot restore a property into a null container.";
		case EPropertySnapshotError::InvalidArrayIndex: return Error.Operation == EPropertySnapshotOperation::Capture
			? "Property snapshot array index is out of range." : "Property restore array index is out of range.";
		case EPropertySnapshotError::IncompatibleType: return "Property snapshot is incompatible with the requested reflected property.";
		case EPropertySnapshotError::InvalidReferenceIndex: return "Invalid property snapshot reference identifier.";
		case EPropertySnapshotError::UnresolvedReference: return "Property snapshot hard reference no longer resolves.";
		case EPropertySnapshotError::TrailingBytes: return "Property snapshot has trailing bytes.";
		case EPropertySnapshotError::InvalidMapKey: return "Property snapshot Map key is unsupported.";
		case EPropertySnapshotError::ArchiveFailure:
			return std::format("Property snapshot Archive failure {} at '{}'.",
				Error.ArchiveCode ? static_cast<uint32>(*Error.ArchiveCode) : 0, Error.ArchivePath);
		}
		return {};
	}

	auto SerializeReflectedPropertyValue(
		FArchive& Ar,
		FProperty& Property,
		void* Container,
		uint32 ArrayIndex,
		bool bIncludeRawObjectReferences) -> void
	{
		auto* Archive = RequireObjectArchive(Ar);
		if (!Archive) return;
		auto FieldScope = Archive->EnterField(Property);
		auto FixedScope = Property.GetArrayDim() > 1
			? Archive->EnterFixedArrayElement(ArrayIndex) : FArchivePathScope();
		SerializePropertyValue(Ar, &Property, Container, ArrayIndex, bIncludeRawObjectReferences);
	}

	auto SerializeDObjectProperties(FArchive& Ar, DObject& Object) -> void
	{
		MarkArchiveBaseReflectedFieldsSerialized(Ar);
		if (auto* Class = Object.GetClass())
			SerializeReflectedFields(Ar, *Class, Class->GetQualifiedName(), &Object,
				EPropertyScope::IncludeInherited, Ar.IsTransacting());
	}

	static auto ObjectGraphFailure(FObjectGraphError Error, const FObjectArchive* Archive = nullptr) -> std::unexpected<FObjectGraphError>
	{
		if (Archive)
		{
			if (const auto* Failure = Archive->GetFailure())
			{
				Error.ArchiveCode = Failure->Code;
				Error.ArchivePath = Failure->Path;
			}
			Error.Cause = Archive->GetValueFailureCause();
			if (const auto* Failure = Archive->GetFailure(); Failure && std::holds_alternative<std::monostate>(Error.Cause)) Error.Message = Failure->Message;
		}
		return std::unexpected(std::move(Error));
	}

	auto ToString(const FObjectGraphError& Error) -> std::string
	{
		if (Error.Code == EObjectGraphError::None) return {};
		std::string_view Reason;
		switch (Error.Code)
		{
		case EObjectGraphError::None: break;
		case EObjectGraphError::InvalidRoot: Reason = "Missing graph root"; break;
		case EObjectGraphError::TemplateRoot: Reason = "Template root cannot be duplicated"; break;
		case EObjectGraphError::PropertyWrite: Reason = "Graph property serialization failed"; break;
		case EObjectGraphError::Construction: Reason = "Graph object construction failed"; break;
		case EObjectGraphError::OuterIdentity: Reason = "Graph outer identity is unresolved"; break;
		case EObjectGraphError::PropertyRead: Reason = "Graph property deserialization failed"; break;
		case EObjectGraphError::Validation: Reason = "Loaded graph validation rejected the object"; break;
		case EObjectGraphError::MissingClass: Reason = "Graph class has no constructor"; break;
		case EObjectGraphError::AuthoredOverrides: Reason = "Graph authored override copy failed"; break;
		}
		std::string Message = std::format("{}: object={}, archive path={}", Reason,
			Error.ObjectName, Error.ArchivePath);
		if (!std::holds_alternative<std::monostate>(Error.Cause))
			Message += ": " + std::visit([](const auto& Cause) -> std::string {
				if constexpr (std::is_same_v<std::decay_t<decltype(Cause)>, std::monostate>) return {};
				else return ToString(Cause);
			}, Error.Cause);
		else if (Error.OverrideCause) Message += std::format(": Authored override failure {} at '{}'",
			static_cast<uint32>(Error.OverrideCause->Reason), Error.OverrideCause->LogicalPath);
		else if (!Error.Message.empty()) Message += ": " + Error.Message;
		return Message;
	}

	static auto DuplicateRoots(const FObjectDuplicationParameters& Parameters,
		std::span<DObject* const> AdditionalRoots, std::span<const FName> Names = {}) -> std::expected<DObject*, FObjectGraphError>
	{
		auto* RootObject = const_cast<DObject*>(Parameters.SourceObject);
		if (!RootObject || (Parameters.PIEGraph && Parameters.DuplicateMode != EDuplicateMode::PIE))
			return ObjectGraphFailure({.Code = EObjectGraphError::InvalidRoot});
		if (RootObject->IsTemplateObject())
			return ObjectGraphFailure({.Code = EObjectGraphError::TemplateRoot, .ObjectName = RootObject->GetObjectPath()});

		if (!Parameters.DestOuter && (RootObject->GetClass() != DPackage::StaticClass() || Parameters.DestName.IsNone()))
			return ObjectGraphFailure({.Code = EObjectGraphError::OuterIdentity, .ObjectName = RootObject->GetObjectPath()});

		FName RootName = Parameters.DestName;
		if (RootName.IsNone() && RootObject->GetOuter() != Parameters.DestOuter
			&& GDObjectArray.IsObjectNameAvailable(Parameters.DestOuter, RootObject->GetFName()))
			RootName = RootObject->GetFName();

		struct FDuplicateEntry
		{
			DObject* Source;
			DObject* Copy;
			size_t RootIndex;
			size_t Depth;
			size_t End = 0;
			FObjectKey Identity;
			FDuplicateEntry* Next = nullptr;
		};

		class FDuplicateWriter final : public FObjectMemoryWriter
		{
		public:
			FDuplicateWriter(FByteBuffer& Bytes, const FObjectDuplicationParameters& InParams)
				: FObjectMemoryWriter(Bytes, EArchivePurpose::Duplicate), Params(InParams)
			{
				SetDuplicateMode(Params.DuplicateMode);
				EnableCapabilities(EArchiveCapability::ObjectReferences);
			}

			~FDuplicateWriter() override
			{
				for (const auto& Key : Roots) MarkObjectHierarchyAsGarbage(GDObjectArray.Resolve(Key));
			}

			const FObjectDuplicationParameters& Params;
			std::vector<FDuplicateEntry> Entries;
			std::vector<FObjectKey> Roots;
			std::unordered_map<DObject*, size_t> Ids;
			FObjectGraphError Error;

			auto Add(DObject* Source, DObject* Outer, FName Name, size_t RootIndex, size_t Depth, DObject* Copy = nullptr) -> size_t
			{
				if (Params.PIEGraph && (Depth == 0 || Copy) && Params.PIEGraph->StreamedRoots.contains(Source))
					return Reject(Source, EObjectGraphError::InvalidRoot);
				const bool bRoot = Depth == 0;
				if (!Copy)
				{
					auto* Class = Source->GetClass();
					if (!Class || !Class->ClassConstructor)
						return Reject(Source, EObjectGraphError::MissingClass);
					FStaticConstructObjectParameters Construction;
					Construction.Class = Class;
					Construction.Outer = Outer;
					Construction.Name = Name;
					Construction.Size = Class->GetStructureSize();
					if (bRoot) Construction.Flags = Params.ApplyFlags;
					Construction.Purpose = EObjectConstructionPurpose::Duplication;
					Copy = StaticConstructObject(Construction);
					if (!Copy) return Reject(Source, EObjectGraphError::Construction);
					DObjectForceRegistration(Copy);
				}
				if (bRoot) Roots.emplace_back(Copy);
				const auto Id = Entries.size() + 1;
				Ids.insert_or_assign(Source, Id);
				Entries.push_back({Source, Copy, RootIndex, Depth, 0, FObjectKey(Copy)});

				// Only visit children the destination constructor actually created.
				for (auto* Default : GDObjectArray.GetObjectsWithOuter(Copy, EObjectQueryScope::LiveOnly))
				{
					auto* Child = GDObjectArray.FindObjectWithOuter(Source, Default->GetFName(), EObjectQueryScope::LiveOnly);
					if (!Child || Child->HasAnyObjectFlags(EObjectFlags::Transient)) continue;
					if (Child->GetClass() != Default->GetClass())
						return Reject(Child, EObjectGraphError::Construction);
					if (!Add(Child, Copy, Child->GetFName(), RootIndex, Depth + 1, Default)) return 0;
				}
				return Id;
			}

			auto SerializeObjectReference(DObject*& Object) -> void override { Write(Object, false); }
			auto SerializeWeakObjectReference(FWeakObjectPtr& Value) -> void override { Write(Value.Get(), true); }

		private:
			const FReflectedValueStorage* Replacement = nullptr;

			auto OnEnterObject(DObject& Object) -> void override
			{
				if (!Params.PIEGraph) return;
				const auto It = Params.PIEGraph->Replacements.find(&Object);
				Replacement = It == Params.PIEGraph->Replacements.end() ? nullptr : &It->second;
			}

			auto OnResolvePropertySaveValue(FProperty& Property, const void*, uint32 Index,
				FArchivePropertySaveValue& Value) -> EArchivePropertySaveDisposition override
			{
				if (!Replacement || Replacement->GetProperty() != &Property || Replacement->GetArrayIndex() != Index)
					return EArchivePropertySaveDisposition::LiveValue;
				Value = {Replacement->GetContainer(), Index};
				return EArchivePropertySaveDisposition::ReplacementValue;
			}

			auto Reject(DObject* Object, EObjectGraphError Code) -> size_t
			{
				Error = {.Code = Code, .ObjectName = Object->GetObjectPath()};
				Fail(EArchiveFailureCode::InvalidObjectReference, "Cannot construct duplicate.");
				return 0;
			}

			auto Discover(DObject* Object, bool& bForeignWorld) -> size_t
			{
				if (!Object) return 0;
				if (const auto It = Ids.find(Object); It != Ids.end()) return It->second;
				if (Params.PIEGraph && Params.PIEGraph->StreamedRoots.contains(Object))
				{
					bForeignWorld = true;
					return 0;
				}
				const auto Parent = Discover(Object->GetOuter(), bForeignWorld);
				if (bForeignWorld) return 0;
				if (!Parent)
				{
					bForeignWorld = GetDuplicateMode() == EDuplicateMode::PIE && Object->IsMapAsset();
					return 0;
				}
				// Constructing a missing Outer can also register this child.
				if (const auto It = Ids.find(Object); It != Ids.end()) return It->second;
				return Add(Object, Entries[Parent - 1].Copy, Object->GetFName(),
					Entries[Parent - 1].RootIndex, Entries[Parent - 1].Depth + 1);
			}

			auto Write(DObject* Object, bool bWeak) -> void
			{
				if (IsError()) return;
				bool bForeignWorld = false;
				Discover(Object, bForeignWorld);
				if (bForeignWorld)
				{
					if (!bWeak) return Fail(EArchiveFailureCode::InvalidObjectReference,
						"Hard reference escapes the PIE graph to " + Object->GetObjectPath());
					Object = nullptr;
				}
				// Like UE's source pointer, this identity is local to the in-memory copy.
				FObjectKey(Object).SerializeForSnapshot(*this);
			}
		};

		class FDuplicateReader final : public FObjectMemoryReader
		{
		public:
			FDuplicateReader(const FByteBuffer& Bytes, const FDuplicateWriter& InWriter)
				: FObjectMemoryReader(Bytes, EArchivePurpose::Duplicate), Writer(InWriter)
			{
				SetDuplicateMode(Writer.GetDuplicateMode());
				EnableCapabilities(EArchiveCapability::ObjectReferences);
			}

			uint64 End = 0;
			auto GetRemainingPayloadBytes() const -> uint64 override { return End - Tell(); }

			auto SerializeObjectReference(DObject*& Object) -> void override
			{
				FObjectKey Key;
				Key.SerializeForSnapshot(*this);
				if (IsError()) return;
				Object = Key.ResolveObjectPtr();
				if (!Object && !Key.IsNull())
					return Fail(EArchiveFailureCode::InvalidObjectReference, "Invalid duplicate source identity.");
				if (auto* Copy = FindCopy(Object)) Object = Copy;
			}
			auto SerializeSoftObjectValue(FSoftObjectPath& Path) -> void override
			{
				FObjectMemoryReader::SerializeSoftObjectValue(Path);
				if (IsError() || !Path.IsValid()) return;
				if (auto* Copy = FindCopy(FSoftObjectPtr(Path).Get()))
				{
					FSoftObjectPtr Target;
					if (Target.TrySetObject(Copy)) Path = Target.ToSoftObjectPath();
				}
			}
		private:
			auto FindCopy(DObject* Source) const -> DObject*
			{
				if (!Source) return nullptr;
				const auto It = Writer.Ids.find(Source);
				return It == Writer.Ids.end() ? nullptr : Writer.Entries[It->second - 1].Copy;
			}
			const FDuplicateWriter& Writer;
		};

		FByteBuffer Bytes;
		FDuplicateWriter Writer(Bytes, Parameters);
		auto& Entries = Writer.Entries;
		auto& RootKeys = Writer.Roots;
		RootKeys.reserve(1 + AdditionalRoots.size());
		Writer.Ids.emplace(RootObject, 0);
		for (auto* Sibling : AdditionalRoots)
		{
			if (!Sibling || Sibling->GetOuter() != RootObject->GetOuter() || Sibling->IsTemplateObject()
				|| (Sibling->HasAnyObjectFlags(EObjectFlags::Transient) && !EnumHasAnyFlags(Parameters.ApplyFlags, EObjectFlags::Transient))
				|| !Writer.Ids.emplace(Sibling, 0).second)
				return ObjectGraphFailure({.Code = EObjectGraphError::InvalidRoot});
		}

		for (size_t I = 0; I <= AdditionalRoots.size(); ++I)
		{
			auto* Source = I ? AdditionalRoots[I - 1] : RootObject;
			FName Name = I ? Source->GetFName() : RootName;
			if (!Names.empty()) Name = Names[I];
			else if (I && Source->GetOuter() == Parameters.DestOuter)
				Name = MakeUniqueObjectName(Parameters.DestOuter, Source->GetClass(), Name);
			if (!Name.IsNone() && Parameters.DestOuter && GDObjectArray.FindObjectWithOuter(Parameters.DestOuter, Name, EObjectQueryScope::LiveOnly))
				return ObjectGraphFailure({.Code = EObjectGraphError::Construction, .ObjectName = Source->GetObjectPath()});
			if (!Writer.Add(Source, Parameters.DestOuter, Name, I, 0))
				return ObjectGraphFailure(std::move(Writer.Error));
		}

		// Entries is also the queue. Serialization may grow it and invalidate references.
		for (size_t I = 0; I < Entries.size(); ++I)
		{
			auto* Source = Entries[I].Source;
			{
				auto Scope = Writer.EnterObject(*Source);
				Source->Serialize(Writer);
			}
			if (Writer.IsError())
			{
				if (Writer.Error.Code != EObjectGraphError::None) return ObjectGraphFailure(std::move(Writer.Error));
				return ObjectGraphFailure({.Code = EObjectGraphError::PropertyWrite, .ObjectName = Source->GetObjectPath()}, &Writer);
			}
			Entries[I].End = Bytes.size();
		}

		FDuplicateReader Reader(Bytes, Writer);
		for (const auto& Entry : Entries)
		{
			const auto Start = Reader.Tell();
			Reader.End = Entry.End;
			{
				auto Scope = Reader.EnterObject(*Entry.Copy);
				Entry.Copy->Serialize(Reader);
			}
			if (Reader.IsError() || Reader.GetRemainingPayloadBytes() != 0)
				return ObjectGraphFailure({.Code = EObjectGraphError::PropertyRead, .ObjectName = Entry.Source->GetObjectPath(),
					.ActualBytes = Entry.End - Start, .RemainingBytes = Reader.GetRemainingPayloadBytes()}, &Reader);
		}

		for (const auto& Entry : Entries)
		{
			FAuthoredOverrideDiagnostic LedgerDiagnostic;
			if (!FOverridableManager::CopyOverriddenProperties(*Entry.Copy, *Entry.Source, &LedgerDiagnostic, Parameters.DuplicateMode))
				return ObjectGraphFailure({.Code = EObjectGraphError::AuthoredOverrides, .ObjectName = Entry.Source->GetObjectPath(),
					.OverrideCause = LedgerDiagnostic});
		}

		size_t Layers = 0;
		for (const auto& Entry : Entries)
		{
			if (const auto Validated = Entry.Copy->ValidateLoadedObjectGraph({}); !Validated)
				return ObjectGraphFailure({.Code = EObjectGraphError::Validation, .ObjectName = Entry.Source->GetObjectPath(),
					.Cause = Validated.error()});
			Layers = std::max(Layers, Entry.Depth + 1);
		}

		// Constructor children can precede later roots. Visit the original entries deepest first.
		auto Retired = [] { return ObjectGraphFailure({.Code = EObjectGraphError::InvalidRoot,
			.Message = "Duplicate root retired during PostLoad."}); };
		// Entries are stable after discovery. Prepend backwards to keep discovery order within a depth.
		std::vector<FDuplicateEntry*> First(Layers);
		for (size_t I = Entries.size(); I > 0; --I)
		{
			auto& Entry = Entries[I - 1];
			Entry.Next = std::exchange(First[Entry.Depth], &Entry);
			if (auto* Object = Entry.Identity.ResolveObjectPtr()) Object->MarkPendingPostLoad();
		}
		while (Layers)
			for (auto* Entry = First[--Layers]; Entry; Entry = Entry->Next)
			{
				const auto& Root = RootKeys[Entry->RootIndex];
				if (!Root.ResolveObjectPtr()) return Retired();
				if (auto* Object = Entry->Identity.ResolveObjectPtr()) Object->ConditionalPostLoad();
				if (!Root.ResolveObjectPtr()) return Retired();
			}
		if (std::ranges::any_of(RootKeys, [](const auto& Key) { return !Key.ResolveObjectPtr(); })) return Retired();
		if (Parameters.CreatedObjects)
		{
			Parameters.CreatedObjects->reserve(Parameters.CreatedObjects->size() + Entries.size());
			for (const auto& Entry : Entries)
				Parameters.CreatedObjects->insert_or_assign(Entry.Source, Entry.Copy);
		}
		RootKeys.clear(); // Transfer ownership only after successful publication.
		return Entries.front().Copy;
	}

	auto StaticDuplicateObjectEx(const FObjectDuplicationParameters& Parameters) -> std::expected<DObject*, FObjectGraphError>
	{
		return DuplicateRoots(Parameters, {});
	}

	auto DuplicateTransientObjectGroup(std::span<DObject* const> Roots, DObject& Destination,
		std::span<const FName> Names, std::unordered_map<DObject*, DObject*>& Copies) -> std::expected<DObject*, FObjectGraphError>
	{
		Copies.clear();
		if (Roots.empty() || Roots.size() != Names.size() || std::ranges::any_of(Names, &FName::IsNone))
			return ObjectGraphFailure({.Code = EObjectGraphError::InvalidRoot});
		return DuplicateRoots({.SourceObject = Roots.front(), .DestOuter = &Destination, .CreatedObjects = &Copies,
			.ApplyFlags = EObjectFlags::Transient}, Roots.subspan(1), Names);
	}

	auto DuplicateObjectGroup(std::span<DObject* const> Roots, DObject& Destination,
		std::unordered_map<DObject*, DObject*>& Copies, EDuplicateMode Mode) -> std::expected<DObject*, FObjectGraphError>
	{
		Copies.clear();
		if (Roots.empty()) return ObjectGraphFailure({.Code = EObjectGraphError::InvalidRoot});
		return DuplicateRoots({.SourceObject = Roots.front(), .DestOuter = &Destination, .CreatedObjects = &Copies, .DuplicateMode = Mode}, Roots.subspan(1));
	}

	auto DuplicateObject(const DObject* SourceObject, DObject* NewOuter,
		FName NewName,
		std::unordered_map<DObject*, DObject*>* OutDuplicates) -> std::expected<DObject*, FObjectGraphError>
	{
		if (OutDuplicates) OutDuplicates->clear();
		return StaticDuplicateObjectEx({.SourceObject = SourceObject, .DestOuter = NewOuter, .DestName = NewName, .CreatedObjects = OutDuplicates});
	}

	namespace
	{
		auto MakeCopyError(EObjectPropertyCopyError Code, EObjectPropertyCopyOperation Operation,
			const DObject* Source, const DObject* Destination, const FProperty* Property = nullptr,
			uint32 Index = 0) -> std::expected<void, FObjectPropertyCopyError>
		{
			FObjectPropertyCopyError Error{.Code = Code, .Operation = Operation};
			if (Source) { Error.SourcePath = Source->GetObjectPath(); Error.SourceType = Source->GetClass()->GetQualifiedName().ToString(); }
			if (Destination) { Error.DestinationPath = Destination->GetObjectPath(); Error.DestinationType = Destination->GetClass()->GetQualifiedName().ToString(); }
			if (Property) { Error.PropertyName = Property->NamePrivate.ToString(); Error.ArrayIndex = Index; }
			return std::unexpected(std::move(Error));
		}
		auto CopyArchiveDiagnostic(FObjectPropertyCopyError& Error, const FObjectArchive& Archive) -> void
		{
			if (const auto* Failure = Archive.GetFailure())
			{
				Error.ArchiveCode = Failure->Code;
				Error.ArchivePath = Failure->Path;
			}
			std::visit([&](const auto& Cause) { Error.Cause = Cause; }, Archive.GetValueFailureCause());
			if (const auto* Failure = Archive.GetFailure(); Failure && std::holds_alternative<std::monostate>(Error.Cause)) Error.Message = Failure->Message;
		}
	}

	auto ToString(const FObjectPropertyCopyError& Error) -> std::string
	{
		if (!std::holds_alternative<std::monostate>(Error.Cause))
			return std::visit([](const auto& Cause) -> std::string {
				using T = std::decay_t<decltype(Cause)>;
				if constexpr (std::is_same_v<T, std::monostate>) return {};
				else if constexpr (std::is_same_v<T, EContainerOpResult>) return std::format("Default reference traversal failed: {}", static_cast<uint32>(Cause));
				else return ToString(Cause);
			}, Error.Cause);
		if (!Error.Message.empty()) return Error.Message;
		switch (Error.Code)
		{
		case EObjectPropertyCopyError::None: return {};
		case EObjectPropertyCopyError::InvalidObjects: return "Property copying requires matching source and destination classes.";
		case EObjectPropertyCopyError::UnmappedDefaultReference: return "Unmapped default subobject reference.";
		case EObjectPropertyCopyError::ContainerTraversal: return "Default reference container traversal failed.";
		case EObjectPropertyCopyError::ValueCopy:
			return "Default property value copy failed.";
		case EObjectPropertyCopyError::Snapshot:
			return "Editable property snapshot failed.";
		case EObjectPropertyCopyError::ArchiveWrite: case EObjectPropertyCopyError::ArchiveRead:
			return std::format("Property copy Archive failed at '{}', code={}." , Error.ArchivePath,
				static_cast<uint32>(Error.ArchiveCode.value_or(EArchiveFailureCode::InvalidData)));
		case EObjectPropertyCopyError::InvalidReferenceIndex: return "Editable-copy stream contains an invalid reference identifier.";
		case EObjectPropertyCopyError::TrailingBytes: return "Editable-copy stream contains trailing bytes.";
		}
		return {};
	}

	auto InitializeObjectFromDefaults(const DObject* Defaults, DObject* Destination,
		const std::unordered_map<DObject*, DObject*>& ReferenceMap) -> std::expected<void, FObjectPropertyCopyError>
	{
		using E = EObjectPropertyCopyError;
		auto Fail = [&](E Code, FProperty* Property = nullptr, uint32 Index = 0) {
			return MakeCopyError(Code, EObjectPropertyCopyOperation::Defaults, Defaults, Destination, Property, Index);
		};
		if (!Defaults || !Destination || Defaults->GetClass() != Destination->GetClass()) return Fail(E::InvalidObjects);
		using FRemap = std::function<std::expected<void, FObjectPropertyCopyError>(FProperty*, void*, uint32)>;
		struct FRemapContext { FRemap* Function; FProperty* Property; std::expected<void, FObjectPropertyCopyError> Result; };
		FRemap Remap;
		Remap = [&](FProperty* Property, void* Container, uint32 Index) -> std::expected<void, FObjectPropertyCopyError> {
			auto Value = [&]() -> std::expected<void, FObjectPropertyCopyError> {
				switch (Property->GetKind())
				{
				case DurinCodeGen::EPropertyGenFlags::WeakObject:
				{
					auto* Weak = static_cast<FWeakObjectProperty*>(Property)->GetWeakObjectPtr(Container, Index);
					if (!Weak) return Fail(E::ValueCopy, Property, Index);
					// A copied weak handle still points at its template. Resolve it
					// through the same exported pairs as hard references.
					auto* Target = Weak->Get();
					if (const auto It = ReferenceMap.find(Target); It != ReferenceMap.end()) *Weak = It->second;
					else if (Target && Target->IsTemplateObject()) Weak->Reset();
					return {};
				}
				case DurinCodeGen::EPropertyGenFlags::Object:
				{
					auto* ObjectProperty = static_cast<FObjectProperty*>(Property);
					DObject* Object = ObjectProperty->GetObjectPropertyValue(Container, Index);
					if (const auto It = ReferenceMap.find(Object); It != ReferenceMap.end()) Object = It->second;
					if (Object && Object->IsTemplateObject())
					{
						auto Result = Fail(E::UnmappedDefaultReference, Property, Index);
						Result.error().ReferencePath = Object->GetObjectPath();
						return Result;
					}
					ObjectProperty->SetObjectPropertyValue(Container, Object, Index);
					return {};
				}
				case DurinCodeGen::EPropertyGenFlags::Struct:
				{
					auto* Struct = static_cast<FStructProperty*>(Property);
					std::expected<void, FObjectPropertyCopyError> Result;
					Struct->GetStruct()->ForEachProperty([&](FProperty* Field) {
						for (uint32 Element = 0; Result && Element < Field->GetArrayDim(); ++Element)
							Result = Remap(Field, Struct->GetValuePtr(Container, Index), Element);
					});
					return Result;
				}
				case DurinCodeGen::EPropertyGenFlags::Array:
				case DurinCodeGen::EPropertyGenFlags::Map:
				{
					FRemapContext Context{&Remap, nullptr, {}};
					EContainerOpResult Traversal;
					if (Property->GetKind() == DurinCodeGen::EPropertyGenFlags::Array)
					{
						auto* Array = static_cast<FArrayProperty*>(Property);
						Context.Property = Array->GetInner();
						Traversal = Array->VisitMutableElements(Container, [](void* Raw, uint64 ElementIndex, void* Value) {
							auto& C = *static_cast<FRemapContext*>(Raw);
							C.Result = (*C.Function)(C.Property, Value, 0);
							if (!C.Result) C.Result.error().PropertyRoute.insert(C.Result.error().PropertyRoute.begin(), std::to_string(ElementIndex));
							return C.Result.has_value();
						}, &Context, Index);
					}
					else
					{
						auto* Map = static_cast<FMapProperty*>(Property);
						Context.Property = Map->GetValueProp();
						Traversal = Map->VisitMutableEntries(Container, [](void* Raw, const void*, void* Value) {
							auto& C = *static_cast<FRemapContext*>(Raw);
							C.Result = (*C.Function)(C.Property, Value, 0);
							return C.Result.has_value();
						}, &Context, Index);
					}
					if (!Context.Result) return Context.Result;
					if (Traversal != EContainerOpResult::Success)
					{
						auto Result = Fail(E::ContainerTraversal, Property, Index);
						Result.error().Cause = Traversal;
						return Result;
					}
					return {};
				}
				default: return {};
				}
			}();
			if (!Value) Value.error().PropertyRoute.insert(Value.error().PropertyRoute.begin(),
				std::format("{}[{}]", Property->NamePrivate.ToString(), Index));
			return Value;
		};
		std::expected<void, FObjectPropertyCopyError> Result;
		Defaults->GetClass()->ForEachProperty([&](FProperty* Property) {
			if (!Result || !Property || Property->IsDeprecated()
				|| Property->HasAnyPropertyFlags(EPropertyFlags::Transient)) return;
			for (uint32 Index = 0; Index < Property->GetArrayDim(); ++Index)
			{
				const auto Copied = Property->CopyAssignValue(Property->ContainerPtrToValuePtr<void>(Destination, Index),
					Property->ContainerPtrToValuePtr<void>(Defaults, Index));
				if (!Copied)
				{
					Result = Fail(E::ValueCopy, Property, Index);
					Result.error().Cause = Copied.error();
					return;
				}
				Result = Remap(Property, Destination, Index);
				if (!Result) return;
			}
		});
		return Result;
	}

	auto CopyEditableObjectProperties(DObject* Source, DObject* Destination, const std::unordered_map<DObject*, DObject*>& ReferenceMap) -> std::expected<void, FObjectPropertyCopyError>
	{
		return CopyChangedEditableObjectProperties(Source, Destination, ReferenceMap, {});
	}

	auto CopyChangedEditableObjectProperties(DObject* Source, DObject* Destination,
		const std::unordered_map<DObject*, DObject*>& ReferenceMap, const FAcceptEditablePropertyChange& Accept)
		-> std::expected<void, FObjectPropertyCopyError>
	{
		using E = EObjectPropertyCopyError;
		auto Fail = [&](E Code, FProperty* Property = nullptr, uint32 Index = 0) {
			return MakeCopyError(Code, EObjectPropertyCopyOperation::Editable, Source, Destination, Property, Index);
		};
		if (!Source || !Destination || Source->GetClass() != Destination->GetClass()) return Fail(E::InvalidObjects);

		class FEditableCopyWriter final : public FObjectMemoryWriter
		{
		public:
			FEditableCopyWriter(FByteBuffer& Bytes, std::vector<DObject*>& InReferences, bool bCanonical)
				: FObjectMemoryWriter(Bytes, EArchivePurpose::EditableCopy), References(InReferences)
			{
				EnableCapabilities(EArchiveCapability::ObjectReferences);
				if (bCanonical) EnableCapabilities(EArchiveCapability::CanonicalMapOrder);
			}
			auto SerializeObjectReference(DObject*& Object) -> void override
			{
				uint64 Id = 0;
				if (Object)
				{
					auto It = std::ranges::find(References, Object);
					if (It == References.end())
					{
						References.push_back(Object);
						It = std::prev(References.end());
					}
					Id = static_cast<uint64>(std::distance(References.begin(), It)) + 1;
				}
				*this << Id;
			}
		private:
			std::vector<DObject*>& References;
		};

		class FRemappingReader final : public FObjectMemoryReader
		{
		public:
			std::optional<uint64> InvalidReference;
			FRemappingReader(const FByteBuffer& Bytes,
				const std::vector<DObject*>& InReferences,
				const std::unordered_map<DObject*, DObject*>& InReferenceMap)
				: FObjectMemoryReader(Bytes, EArchivePurpose::EditableCopy)
				, References(InReferences)
				, Map(InReferenceMap)
			{
				EnableCapabilities(EArchiveCapability::ObjectReferences);
			}
			auto SerializeObjectReference(DObject*& Object) -> void override
			{
				uint64 Id = 0;
				*this << Id;
				if (IsError()) return;
				if (Id > References.size())
				{
					InvalidReference = Id;
					Fail(EArchiveFailureCode::InvalidObjectReference, ToString(FObjectPropertyCopyError{.Code = EObjectPropertyCopyError::InvalidReferenceIndex}));
					return;
				}
				DObject* SourceReference = Id == 0 ? nullptr : References[static_cast<size_t>(Id - 1)];
				const auto It = Map.find(SourceReference);
				Object = It == Map.end() ? SourceReference : It->second;
			}
		private:
			const std::vector<DObject*>& References;
			const std::unordered_map<DObject*, DObject*>& Map;
		};

		struct FOriginalValue
		{
			FProperty* Property = nullptr;
			uint32 Index = 0;
			FPropertyValueSnapshot Snapshot;
		};
		std::vector<FOriginalValue> OriginalValues;
		std::expected<void, FObjectPropertyCopyError> Result;
		auto RollBack = [&]() {
			for (auto It = OriginalValues.rbegin(); It != OriginalValues.rend(); ++It)
			{
				const auto Restored = RestorePropertyValue(It->Property, Destination, It->Index, It->Snapshot);
				if (!Restored && !Result.error().RollbackCause) Result.error().RollbackCause = Restored.error();
			}
		};

		Source->GetClass()->ForEachProperty([&](FProperty* Property) {
			if (!Result || !Property || !Property->HasAnyPropertyFlags(EPropertyFlags::Edit) || Property->HasAnyPropertyFlags(EPropertyFlags::Transient)) return;
			for (uint32 Index = 0; Index < Property->GetArrayDim(); ++Index)
			{
				FOriginalValue Original{Property, Index, {}};
				const auto Captured = CapturePropertyValue(Property, Destination, Index, Original.Snapshot);
				if (!Captured)
				{
					Result = Fail(E::Snapshot, Property, Index);
					Result.error().Cause = Captured.error();
					return;
				}
				if (Source == Destination && std::ranges::none_of(Original.Snapshot.GetReferencedObjects(),
					[&](DObject* Object) { return ReferenceMap.contains(Object); }))
					continue;

				FByteBuffer Bytes;
				std::vector<DObject*> References;
				FEditableCopyWriter Writer(Bytes, References, static_cast<bool>(Accept));
				SerializeReflectedPropertyValue(Writer, *Property, Source, Index);
				if (Writer.IsError())
				{
					Result = Fail(E::ArchiveWrite, Property, Index);
					CopyArchiveDiagnostic(Result.error(), Writer);
					return;
				}
				if (Accept)
				{
					FByteBuffer CurrentBytes;
					std::vector<DObject*> CurrentReferences;
					FEditableCopyWriter CurrentWriter(CurrentBytes, CurrentReferences, true);
					SerializeReflectedPropertyValue(CurrentWriter, *Property, Destination, Index);
					if (CurrentWriter.IsError())
					{
						Result = Fail(E::ArchiveWrite, Property, Index);
						CopyArchiveDiagnostic(Result.error(), CurrentWriter);
						return;
					}
					auto MappedReferences = References;
					for (DObject*& Reference : MappedReferences)
						if (const auto It = ReferenceMap.find(Reference); It != ReferenceMap.end()) Reference = It->second;
					if (Bytes == CurrentBytes && MappedReferences == CurrentReferences) continue;
					if (!Accept(*Property, MappedReferences)) continue;
				}
				OriginalValues.push_back(std::move(Original));
				FRemappingReader Reader(Bytes, References, ReferenceMap);
				SerializeReflectedPropertyValue(Reader, *Property, Destination, Index);
				if (Reader.IsError() || Reader.GetRemainingPayloadBytes() != 0)
				{
					Result = Fail(Reader.InvalidReference ? E::InvalidReferenceIndex : Reader.IsError() ? E::ArchiveRead : E::TrailingBytes, Property, Index);
					CopyArchiveDiagnostic(Result.error(), Reader);
					Result.error().ActualCount = Reader.InvalidReference.value_or(Reader.GetRemainingPayloadBytes());
					Result.error().ExpectedCount = Reader.InvalidReference ? References.size() : 0;
					return;
				}
			}
		}, EPropertyScope::IncludeInherited);
		if (!Result)
		{
			RollBack();
			return Result;
		}
		if (!OriginalValues.empty() || (!Accept && Source != Destination)) Destination->MarkPackageDirty();
		return {};
	}
}
