#include "DObject/DurinPropertyTypes.h"

#include "ArchiveFields.h"
#include "DObject/Class.h"
#include "DObject/StructBase.h"
#include "NumericArray.h"
#include "PropertyIdentityPrivate.h"

namespace Durin
{
	namespace
	{
		constexpr uint64 MaxContainerElements = 10'000'000;

		auto IsPackageArchive(const FObjectArchive& Ar) -> bool
		{
			return Ar.GetPurpose() == EArchivePurpose::AuthoredPackage
				|| Ar.GetPurpose() == EArchivePurpose::CookedPackage;
		}

		auto CheckPropertyValueResult(FObjectArchive& Ar, const std::expected<void, FPropertyValueError>& Result) -> bool
		{
			if (Result) return true;
			Ar.FailPropertyValue(Result.error());
			return false;
		}

		template<typename T>
		auto SerializeScalar(FProperty& Property, Private::FPropertyItem& Item) -> void
		{
			auto& Value = *Property.ContainerPtrToValuePtr<T>(Item.Container, Item.ArrayIndex);
			if constexpr (std::is_same_v<T, FGuid> || std::is_same_v<T, std::byte>)
			{
				T Encoded = Item.Ar.IsSaving() ? Value : T{};
				if constexpr (std::is_same_v<T, std::byte>) Item.Slot.SerializeByte(Encoded);
				else Item.Slot << Encoded;
				if (Item.Ar.IsLoading() && !Item.Ar.IsError()) Value = Encoded;
			}
			else Item.Slot << Value;
		}
	}

	auto FProperty::SerializeItem(Private::FPropertyItem Item) -> void
	{
		auto& [Ar, Slot, Container, ArrayIndex, bIncludeRawObjectReferences] = Item;
		if (Ar.IsError()) return;
		if (!Container)
		{
			Ar.SetError("Invalid reflected property serialization request.");
			return;
		}
		Ar.NotifyReflectedPropertyValue(*this, Container, ArrayIndex);

		SerializeValue(Item);
	}

	auto FProperty::SerializeValue(Private::FPropertyItem& Item) -> void
	{
		Item.Ar.SetError("Unsupported reflected property kind.");
	}

#define DURIN_SERIALIZE_PLAIN(Tag, Native, Base) \
	auto F##Tag##Property::SerializeValue(Private::FPropertyItem& Item) -> void \
	{ \
		SerializeScalar<Native>(*this, Item); \
	}
	DURIN_FOR_EACH_PLAIN_PROPERTY(DURIN_SERIALIZE_PLAIN)
#undef DURIN_SERIALIZE_PLAIN

	auto FBlobProperty::SerializeValue(Private::FPropertyItem& Item) -> void
	{
		Item.Slot.SerializeBlob(*ContainerPtrToValuePtr<FByteBuffer>(Item.Container, Item.ArrayIndex));
	}

	auto FBulkDataProperty::SerializeValue(Private::FPropertyItem& Item) -> void
	{
		Item.Slot.SerializeBulkProperty(GetValuePtr(Item.Container, Item.ArrayIndex), *Transfer);
	}

	auto FEnumProperty::SerializeValue(Private::FPropertyItem& Item) -> void
	{
		using U = DurinCodeGen::EEnumUnderlyingType;
		switch (GetUnderlyingType())
		{
		case U::Int8: return SerializeScalar<int8>(*this, Item);
		case U::Int16: return SerializeScalar<int16>(*this, Item);
		case U::Int32: return SerializeScalar<int32>(*this, Item);
		case U::Int64: return SerializeScalar<int64>(*this, Item);
		case U::UInt8: return SerializeScalar<uint8>(*this, Item);
		case U::UInt16: return SerializeScalar<uint16>(*this, Item);
		case U::UInt32: return SerializeScalar<uint32>(*this, Item);
		case U::UInt64: return SerializeScalar<uint64>(*this, Item);
		default: Item.Ar.Fail(EArchiveFailureCode::UnsupportedType, "Enum underlying width is unsupported.");
		}
	}

	auto FObjectProperty::SerializeValue(Private::FPropertyItem& Item) -> void
	{
		auto& [Ar, Slot, Container, ArrayIndex, bIncludeRawObjectReferences] = Item;
		// Only container positions can reach here with an excluded raw pointer.
		// Positional archives retain one empty record per such element.
		if (!Private::IncludeProperty(Ar, *this, bIncludeRawObjectReferences))
		{
			if (!Ar.IsError()) { auto Empty = Slot.EnterRecord(); }
			return;
		}
		DObject* ReferencedObject = GetObjectPropertyValue(Container, ArrayIndex);
		Slot << ReferencedObject;
		if (Ar.IsLoading() && !Ar.IsError())
		{
			SetObjectPropertyValue(Container, ReferencedObject, ArrayIndex);
		}
	}

	auto FSoftObjectProperty::SerializeValue(Private::FPropertyItem& Item) -> void
	{
		auto& Ar = Item.Ar;
		FSoftObjectPtr* Value = GetSoftObjectPtr(Item.Container, Item.ArrayIndex);
		if (!Value)
		{
			Ar.SetError("Soft object property has no typed value accessor.");
			return;
		}
		FSoftObjectPath Path = Ar.IsSaving() ? Value->ToSoftObjectPath() : FSoftObjectPath();
		Item.Slot << Path;
		if (Ar.IsLoading() && !Ar.IsError())
		{
			if (!Path.IsValid()) Value->Reset();
			else *Value = std::move(Path);
		}
	}

	auto FWeakObjectProperty::SerializeValue(Private::FPropertyItem& Item) -> void
	{
		FWeakObjectPtr* Value = GetWeakObjectPtr(Item.Container, Item.ArrayIndex);
		if (!Value)
		{
			Item.Ar.SetError("Weak object property has no typed value accessor.");
			return;
		}
		Item.Slot << *Value;
	}

	auto FStructProperty::SerializeValue(Private::FPropertyItem& Item) -> void
	{
		auto& [Ar, Slot, Container, ArrayIndex, bIncludeRawObjectReferences] = Item;
		if (!Struct)
		{
			Ar.SetError("Struct property has no reflected type.");
			return;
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
				Slot.SerializeCustomStruct(StructValue, Struct->GetOps().Serialize);
				return;
			}
			if (Ar.GetPurpose() == EArchivePurpose::AuthoredPackage
				&& !Struct->HasCompleteAuthoredFields())
			{
				Ar.Fail(EArchiveFailureCode::MalformedSerializer,
					"CustomStructCodecRequired: authored struct fallback does not declare AuthoredFieldsComplete.");
				return;
			}
			auto Nested = Slot.EnterRecord();
			Private::SerializeReflectedFields(Ar, Nested, *Struct, Struct->GetQualifiedName(), StructValue,
				EPropertyScope::DeclaredOnly, bIncludeRawObjectReferences, OmittedProperties);
		};
		if (Ar.IsSaving())
		{
			SerializeStructValue(GetValuePtr(Container, ArrayIndex));
			return;
		}

		const EArchiveStructBaseline Baseline = Ar.GetStructBaseline();
		if (Ar.IsError()) return;
		void* Destination = GetValuePtr(Container, ArrayIndex);
		void* Target = Destination;
		// Complete data starts with constructor defaults, including fields added
		// since the file was saved. Parent patches already have their baseline.
		FReflectedValueStorage Storage;
		if (!IsPackageArchive(Ar) || Baseline == EArchiveStructBaseline::Complete)
		{
			if (!Struct->CanDefaultConstruct() || !Struct->CanDestroy() || !Struct->CanCopyAssign())
			{
				Ar.Fail(EArchiveFailureCode::UnsupportedOperation, std::format(
					"DStructOperationUnavailable: loading requires DefaultConstruct, Destroy, and CopyAssign for '{}'.",
					Struct->GetQualifiedName()));
				return;
			}
			if (!CheckPropertyValueResult(Ar, Storage.ConstructStandalone(*this))) return;
			Target = Storage.GetValue();
			if (Baseline == EArchiveStructBaseline::Parent
				&& !CheckPropertyValueResult(Ar, CopyAssignValue(Target, Destination))) return;
		}
		std::vector<FName> OmittedProperties;
		SerializeStructValue(Target, Struct->HasPostDeserialize() ? &OmittedProperties : nullptr);
		if (Ar.IsError()) return;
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
			auto Validation = Struct->GetOps().PostDeserialize(Target, Context);
			if (!Validation)
			{
				Validation.error().StructName = Struct->GetQualifiedName().ToString();
				Validation.error().SourceVersion = Context.SourceVersion;
				Ar.FailValidation(Validation.error());
				return;
			}
		}
		if (Target != Destination) (void)CheckPropertyValueResult(Ar, CopyAssignValue(Destination, Target));
	}

	namespace
	{
		struct FArchiveArrayVisitContext
		{
			FObjectArchive& Archive;
			FStructuredArchive::FArray& Items;
			FProperty* Inner;
			bool bIncludeRawObjectReferences;
		};

		auto SerializeArrayElement(void* RawContext, uint64, const void* Element) -> bool
		{
			auto& Context = *static_cast<FArchiveArrayVisitContext*>(RawContext);
			auto ElementScope = Context.Archive.SelectElement(EPropertyVisitorSegmentKind::ArrayElement, Context.Items.GetIndex());
			Context.Inner->SerializeItem({Context.Archive, Context.Items.EnterElement(), const_cast<void*>(Element), 0, Context.bIncludeRawObjectReferences});
			return !Context.Archive.IsError();
		}
	}

	auto FArrayProperty::SerializeValue(Private::FPropertyItem& Item) -> void
	{
		auto& [Ar, Slot, Container, ArrayIndex, bIncludeRawObjectReferences] = Item;
		if (!Inner) { Ar.SetError("Missing array element property."); return; }
		void* Destination = GetValuePtr(Container, ArrayIndex);
		const FScriptArrayHelper Live(*this, Destination);
		uint64 Num = Ar.IsSaving() ? Live.Num() : 0;
		auto Items = Slot.EnterArray(Num, MaxContainerElements);
		if (Ar.IsError()) return;
		if (Ar.IsSaving())
		{
			if (Num && std::endian::native == std::endian::little && Private::HasContiguousNumericLayout(*this))
			{
				const auto Bytes = Private::GetNumericArrayBytes(*this, Container, ArrayIndex, Num);
				if (Items.TryWriteNumericArray(Bytes)) return;
			}
			FArchiveArrayVisitContext Context{Ar, Items, Inner, bIncludeRawObjectReferences};
			if (Live.Visit(&SerializeArrayElement, &Context)
				!= EContainerOpResult::Success && !Ar.IsError())
				Ar.SetError("ArrayOperationFailed: ConstTraversal failed.");
			return;
		}

		const bool Preserve = Ar.PreservesContainerParentValues();
		const bool Direct = IsPackageArchive(Ar) && !Preserve;
		if ((!Direct && !CanCommit()) || (Num && !Preserve && !CanGrow()))
		{
			Ar.Fail(EArchiveFailureCode::UnsupportedOperation,
				"ArrayOperationUnavailable: array cannot be initialized and populated.");
			return;
		}
		FReflectedValueStorage Detached;
		if (Direct) Live.Clear();
		else if (!CheckPropertyValueResult(Ar, Detached.ConstructStandalone(*this, Preserve ? Destination : nullptr))) return;
		const FScriptArrayHelper Target(*this, Direct ? Destination : Detached.GetValue());
		auto Result = Target.Resize(Num);
		if (Result != EContainerOpResult::Success)
		{
			Ar.SetError(std::format("ArrayOperationFailed: initialization/resize returned {}.", static_cast<uint32>(Result)));
			return;
		}
		while (Items.GetIndex() < Num && !Ar.IsError())
		{
			const auto Index = Items.GetIndex();
			void* Element = Target.GetElement(Index);
			auto ElementScope = Ar.SelectElement(EPropertyVisitorSegmentKind::ArrayElement, Index);
			Inner->SerializeItem({Ar, Items.EnterElement(), Element, 0, bIncludeRawObjectReferences});
		}
		if (!Ar.IsError() && !Direct)
		{
			Result = Live.Commit(Detached.GetValue());
			if (Result != EContainerOpResult::Success)
				Ar.SetError(std::format("ArrayOperationFailed: Commit returned {}.", static_cast<uint32>(Result)));
		}
	}

	namespace
	{
		auto BuildUniqueMapKeys(FObjectArchive& Ar, Private::FCanonicalMapEntries& Map) -> bool
		{
			const auto* Keys = Map.BuildKeys();
			if (!Keys)
			{
				if (Map.Error) Ar.FailMapKey(*Map.Error);
				return false;
			}
			const auto* Data = Keys->Tokens.data();
			if (std::ranges::adjacent_find(Keys->Order, [Data](const auto& A, const auto& B) {
				return A.Size == B.Size && std::memcmp(Data + A.Offset, Data + B.Offset, A.Size) == 0;
			}) != Keys->Order.end())
			{
				Ar.SetError("CanonicalMapKeyCollision: distinct entries produced the same canonical token.");
				return false;
			}
			return true;
		}

		struct FArchiveMapVisitContext
		{
			FObjectArchive& Archive;
			FStructuredArchive::FArray& Items;
			FMapProperty* Property;
			bool bIncludeRawObjectReferences;
		};

		auto MapEntryAt(const Private::FCanonicalMapEntries& Map, size_t Index)
			-> const Private::FCanonicalMapEntries::FEntry&
		{
			const auto& Order = Map.Keys.Order;
			return Map.Entries[Order.empty() ? Index : Order[Index].Index];
		}

		auto TryWriteNumericMap(FStructuredArchive::FArray& Items, const Private::FCanonicalMapEntries& Map,
			const FMapProperty& Property) -> bool
		{
			struct FSource
			{
				const Private::FCanonicalMapEntries& Map;
				size_t KeySize;
				size_t ValueSize;
			} Source{Map, Property.GetKeyProp()->GetElementSize(), Property.GetValueProp()->GetElementSize()};
			return Items.TryWriteNumericMap({Map.Entries.size(), Source.KeySize, Source.ValueSize, &Source,
				[](const void* Data, size_t Index) -> FNumericMapRows::FRow {
					const auto& Rows = *static_cast<const FSource*>(Data);
					const auto& Row = MapEntryAt(Rows.Map, Index);
					return {{static_cast<const std::byte*>(Row.Key), Rows.KeySize},
						{static_cast<const std::byte*>(Row.Value), Rows.ValueSize}};
				}});
		}

		auto SerializeMapEntry(void* RawContext, const void* Key, const void* Value) -> bool
		{
			auto& Context = *static_cast<FArchiveMapVisitContext*>(RawContext);
			const uint64 Index = Context.Items.GetIndex();
			auto Pair = Context.Items.EnterElement().EnterRecord();
			{
				auto KeyScope = Context.Archive.SelectElement(EPropertyVisitorSegmentKind::MapKey, Index);
				Context.Property->GetKeyProp()->SerializeItem({Context.Archive, KeyScope.OpenSlot(Pair),
					const_cast<void*>(Key), 0, Context.bIncludeRawObjectReferences});
			}
			{
				auto ValueScope = Context.Archive.SelectElement(EPropertyVisitorSegmentKind::MapValue, Index);
				Context.Property->GetValueProp()->SerializeItem({Context.Archive, ValueScope.OpenSlot(Pair),
					const_cast<void*>(Value), 0, Context.bIncludeRawObjectReferences});
			}
			return !Context.Archive.IsError();
		}
	}

	auto FMapProperty::SerializeValue(Private::FPropertyItem& Item) -> void
	{
		auto& [Ar, Slot, Container, ArrayIndex, bIncludeRawObjectReferences] = Item;
		if (!KeyProp || !ValueProp) { Ar.SetError("Missing map key or value property."); return; }
		void* Destination = GetValuePtr(Container, ArrayIndex);
		const FScriptMapHelper Live(*this, Destination);
		uint64 Num = Ar.IsSaving() ? Live.Num() : 0;
		auto Items = Slot.EnterArray(Num, MaxContainerElements);
		if (Ar.IsError()) return;
		if (Ar.IsSaving())
		{
			FArchiveMapVisitContext Context{Ar, Items, this, bIncludeRawObjectReferences};
			const bool Canonical = Ar.HasCapability(EArchiveCapability::CanonicalMapOrder);
			const bool Capture = IsPackageArchive(Ar);
			if (Capture && !Canonical && Num)
			{
				// The detached writer can order keys, but cannot inspect custom Struct equality.
				if (auto Result = ValidateCanonicalMapKeyProperty(KeyProp); !Result)
				{
					Ar.FailMapKey(Result.error());
					return;
				}
			}
			const bool Numeric = (Capture || Canonical) && Num && std::endian::native == std::endian::little
				&& Private::HasDirectNumericLayout(*KeyProp) && Private::HasDirectNumericLayout(*ValueProp);
			if (!Canonical && !Numeric)
			{
				if (Live.Visit(&SerializeMapEntry, &Context)
					!= EContainerOpResult::Success && !Ar.IsError())
					Ar.SetError("MapOperationFailed: ConstTraversal failed.");
				return;
			}
			Private::FCanonicalMapEntries Map;
			if (!Map.Collect(*this, Container, ArrayIndex, Num))
			{
				Ar.SetError("MapOperationFailed: ConstTraversal failed.");
				return;
			}
			if (Canonical && !BuildUniqueMapKeys(Ar, Map)) return;
			if (Numeric && TryWriteNumericMap(Items, Map, *this)) return;
			for (size_t Index = 0; Index < Map.Entries.size(); ++Index)
			{
				if (Canonical)
					Ar.NotifyCanonicalMapKey(Index, Map.Keys.Token(Map.Keys.Order[Index]));
				const auto& Entry = MapEntryAt(Map, Index);
				if (!SerializeMapEntry(&Context, Entry.Key, Entry.Value)) break;
			}
			return;
		}

		const bool Direct = IsPackageArchive(Ar) && !Ar.PreservesContainerParentValues();
		if ((!Direct && !CanCommit()) || (Num && !CanInsert()))
		{
			Ar.Fail(EArchiveFailureCode::UnsupportedOperation,
				"MapOperationUnavailable: map cannot be initialized and populated.");
			return;
		}
		FReflectedValueStorage Detached;
		if (Direct) Live.Clear();
		else if (!CheckPropertyValueResult(Ar, Detached.ConstructStandalone(*this))) return;
		const FScriptMapHelper Target(*this, Direct ? Destination : Detached.GetValue());
		auto OpResult = Target.Reserve(Num);
		if (OpResult != EContainerOpResult::Success)
		{
			Ar.SetError(std::format("MapOperationFailed: Reserve returned {}.", static_cast<uint32>(OpResult)));
			return;
		}
		FReflectedValueStorage KeyStorage;
		FReflectedValueStorage ValueStorage;

		while (Items.GetIndex() < Num && !Ar.IsError())
		{
			const auto Index = Items.GetIndex();
			if (Index > 0)
			{
				KeyStorage.Reset();
				ValueStorage.Reset();
			}
			if (!CheckPropertyValueResult(Ar, KeyStorage.DefaultConstruct(KeyProp))
				|| !CheckPropertyValueResult(Ar, ValueStorage.DefaultConstruct(ValueProp))) return;
			auto Pair = Items.EnterElement().EnterRecord();
			{
				auto KeyScope = Ar.SelectElement(EPropertyVisitorSegmentKind::MapKey, Index);
				KeyProp->SerializeItem({Ar, KeyScope.OpenSlot(Pair), KeyStorage.GetContainer(), 0, bIncludeRawObjectReferences});
			}
			{
				auto ValueScope = Ar.SelectElement(EPropertyVisitorSegmentKind::MapValue, Index);
				if (Ar.PreservesContainerParentValues())
				{
					const void* ParentValue = nullptr;
					const auto Lookup = Live.FindValue(KeyStorage.GetValue(), &ParentValue);
					if (Lookup == EContainerOpResult::Success && ParentValue
						&& !CheckPropertyValueResult(Ar, ValueProp->CopyAssignValue(ValueStorage.GetValue(), ParentValue))) return;
					if (Lookup != EContainerOpResult::Success && Lookup != EContainerOpResult::NotFound)
					{ Ar.SetError("Transaction map parent baseline lookup failed."); return; }
				}
				ValueProp->SerializeItem({Ar, ValueScope.OpenSlot(Pair), ValueStorage.GetContainer(), 0, bIncludeRawObjectReferences});
			}
			if (Ar.IsError()) return;
			OpResult = Target.Insert(KeyStorage.GetValue(), ValueStorage.GetValue());
			if (OpResult != EContainerOpResult::Success)
			{
				Ar.SetError(OpResult == EContainerOpResult::DuplicateKey
					? std::format("MapDuplicateKey: MapEntry[{}].Key has a duplicate decoded key.", Index)
					: std::format("MapOperationFailed: Insert entry {} returned {}.", Index, static_cast<uint32>(OpResult)));
				return;
			}
		}
		if (!Ar.IsError() && !Direct)
		{
			OpResult = Live.Commit(Detached.GetValue());
			if (OpResult != EContainerOpResult::Success)
				Ar.SetError(std::format("MapOperationFailed: Commit returned {}.", static_cast<uint32>(OpResult)));
		}
	}
}
