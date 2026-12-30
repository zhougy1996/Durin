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
			Item.Slot << *Property.ContainerPtrToValuePtr<T>(Item.Container, Item.ArrayIndex);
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

		using K = DurinCodeGen::EPropertyGenFlags;
		switch (GetKind())
		{
		case K::Bool: return SerializeScalar<bool>(*this, Item);
		case K::Int8: return SerializeScalar<int8>(*this, Item);
		case K::Int16: return SerializeScalar<int16>(*this, Item);
		case K::Int32: return SerializeScalar<int32>(*this, Item);
		case K::Int64: return SerializeScalar<int64>(*this, Item);
		case K::UInt8: return SerializeScalar<uint8>(*this, Item);
		case K::UInt16: return SerializeScalar<uint16>(*this, Item);
		case K::UInt32: return SerializeScalar<uint32>(*this, Item);
		case K::UInt64: return SerializeScalar<uint64>(*this, Item);
		case K::Float: return SerializeScalar<float>(*this, Item);
		case K::Double: return SerializeScalar<double>(*this, Item);
		case K::String: return SerializeScalar<std::string>(*this, Item);
		case K::Name: return SerializeScalar<FName>(*this, Item);
		case K::Guid:
		{
			auto& Value = *ContainerPtrToValuePtr<FGuid>(Container, ArrayIndex);
			FGuid Encoded = Ar.IsSaving() ? Value : FGuid{};
			Slot << Encoded;
			if (Ar.IsLoading() && !Ar.IsError()) Value = Encoded;
			return;
		}
		case K::Byte:
		{
			auto& Value = *ContainerPtrToValuePtr<std::byte>(Container, ArrayIndex);
			std::byte Encoded = Ar.IsSaving() ? Value : std::byte{};
			Slot.SerializeByte(Encoded);
			if (Ar.IsLoading() && !Ar.IsError()) Value = Encoded;
			return;
		}
		case K::Blob: return Slot.SerializeBlob(*ContainerPtrToValuePtr<FByteBuffer>(Container, ArrayIndex));
		case K::BulkData: return Slot.SerializeBulkProperty(*this, GetValuePtr(Container, ArrayIndex));
		case K::Enum: return static_cast<FEnumProperty&>(*this).SerializeValue(Item);
		case K::Object: return static_cast<FObjectProperty&>(*this).SerializeValue(Item);
		case K::SoftObject: return static_cast<FSoftObjectProperty&>(*this).SerializeValue(Item);
		case K::WeakObject: return static_cast<FWeakObjectProperty&>(*this).SerializeValue(Item);
		case K::Struct: return static_cast<FStructProperty&>(*this).SerializeValue(Item);
		case K::Array: return static_cast<FArrayProperty&>(*this).SerializeValue(Item);
		case K::Map: return static_cast<FMapProperty&>(*this).SerializeValue(Item);
		default: Ar.SetError("Unsupported reflected property kind.");
		}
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
		std::optional<FStructProperty> DetachedProperty;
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
			const FProperty* StorageProperty = this;
			if (HasValueAccessors())
			{
				DetachedProperty.emplace(FFieldVariant(), NamePrivate, EObjectFlags::Transient,
					EPropertyFlags::Transient, 1, 0, Struct);
				StorageProperty = &*DetachedProperty;
			}
			if (!CheckPropertyValueResult(Ar, Storage.DefaultConstruct(StorageProperty, 0))) return;
			Target = Storage.GetValue();
		}
		const void* BaselineValue = Baseline == EArchiveStructBaseline::Parent ? Destination : nullptr;
		if (Baseline == EArchiveStructBaseline::TypeDefault)
		{
			BaselineValue = Struct->GetDefaultValue();
			if (!BaselineValue || !Struct->HasCompleteAuthoredFields() || Struct->HasSerializer())
			{
				Ar.Fail(EArchiveFailureCode::UnsupportedOperation, "Struct type default is unavailable.");
				return;
			}
		}
		if (BaselineValue && BaselineValue != Target
			&& !CheckPropertyValueResult(Ar, CopyAssignValue(Target, BaselineValue))) return;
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
		if (!Inner || !HasArrayOps()
			|| !HasCapability(EArrayOpsFlags::Count))
		{
			Ar.Fail(EArchiveFailureCode::UnsupportedOperation,
				"ArrayOperationUnavailable: Count is required.");
			return;
		}

		uint64 Num = 0;
		if (Ar.IsSaving() && GetNum(Container, Num, ArrayIndex) != EContainerOpResult::Success)
		{
			Ar.SetError("ArrayOperationFailed: Count failed.");
			return;
		}
		auto Items = Slot.EnterArray(Num, MaxContainerElements);
		if (Ar.IsError()) return;
		if (Ar.IsSaving())
		{
			if (!HasCapability(EArrayOpsFlags::ConstTraversal))
			{
				Ar.Fail(EArchiveFailureCode::UnsupportedOperation,
					"ArrayOperationUnavailable: ConstTraversal is required for save.");
				return;
			}
			if (Num && std::endian::native == std::endian::little && Private::HasContiguousNumericLayout(*this))
			{
				const auto Bytes = Private::GetNumericArrayBytes(*this, Container, ArrayIndex, Num);
				if (Items.TryWriteNumericArray(Bytes)) return;
			}
			FArchiveArrayVisitContext Context{Ar, Items, Inner, bIncludeRawObjectReferences};
			if (VisitElements(Container, &SerializeArrayElement, &Context, ArrayIndex)
				!= EContainerOpResult::Success && !Ar.IsError())
				Ar.SetError("ArrayOperationFailed: ConstTraversal failed.");
			return;
		}

		const FArrayOps& Operations = GetOps();
		if (Ar.PreservesContainerParentValues() && !Operations.CopyAssign)
		{ Ar.SetError("Array parent baseline requires CopyAssign."); return; }
		const bool Direct = IsPackageArchive(Ar) && HasCapability(EArrayOpsFlags::Clear);
		if ((!Direct && !HasCapability(EArrayOpsFlags::DetachedStorage | EArrayOpsFlags::TransactionalCommit))
			|| !HasCapability(EArrayOpsFlags::RandomAccess) || (Num > 0 && !HasCapability(EArrayOpsFlags::DefaultGrow)))
		{
			Ar.Fail(EArchiveFailureCode::UnsupportedOperation,
				"ArrayOperationUnavailable: array cannot be initialized and populated.");
			return;
		}
		FDetachedContainerStorage Detached;
		void* Destination = GetValuePtr(Container, ArrayIndex);
		EContainerOpResult Result = Direct ? Operations.Clear(Destination) : Detached.Create(Operations);
		void* Target = Direct ? Destination : Detached.Get();
		if (Result == EContainerOpResult::Success && Ar.PreservesContainerParentValues())
		{
			try { Operations.CopyAssign(Detached.Get(), GetValuePtr(Container, ArrayIndex)); }
			catch (...) { Ar.SetError("Transaction array parent baseline copy failed."); return; }
		}
		if (Result == EContainerOpResult::Success) Result = Operations.Resize(Target, Num);
		if (Result != EContainerOpResult::Success)
		{
			Ar.SetError(std::format("ArrayOperationFailed: initialization/resize returned {}.", static_cast<uint32>(Result)));
			return;
		}
		while (Items.GetIndex() < Num && !Ar.IsError())
		{
			const auto Index = Items.GetIndex();
			void* Element = nullptr;
			Result = Operations.GetMutableAt(Target, Index, &Element);
			if (Result != EContainerOpResult::Success)
			{
				Ar.SetError(std::format("ArrayOperationFailed: element {} access returned {}.", Index, static_cast<uint32>(Result)));
				return;
			}
			auto ElementScope = Ar.SelectElement(EPropertyVisitorSegmentKind::ArrayElement, Index);
			Inner->SerializeItem({Ar, Items.EnterElement(), Element, 0, bIncludeRawObjectReferences});
		}
		if (!Ar.IsError() && !Direct)
		{
			Result = Operations.Commit(Destination, Target);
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
		if (!HasMapOps() || !KeyProp || !ValueProp
			|| !HasCapability(EMapOpsFlags::Count))
		{
			Ar.Fail(EArchiveFailureCode::UnsupportedOperation,
				"MapOperationUnavailable: Count is required.");
			return;
		}
		uint64 Num = 0;
		if (Ar.IsSaving() && GetNum(Container, Num, ArrayIndex) != EContainerOpResult::Success)
		{
			Ar.SetError("MapOperationFailed: Count failed.");
			return;
		}
		auto Items = Slot.EnterArray(Num, MaxContainerElements);
		if (Ar.IsError()) return;
		if (Ar.IsSaving())
		{
			if (!HasCapability(EMapOpsFlags::ConstTraversal))
			{
				Ar.Fail(EArchiveFailureCode::UnsupportedOperation,
					"MapOperationUnavailable: ConstTraversal is required for save.");
				return;
			}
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
				if (VisitEntries(Container, &SerializeMapEntry, &Context, ArrayIndex)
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

		const bool Direct = IsPackageArchive(Ar) && HasCapability(EMapOpsFlags::Clear);
		if ((!Direct && !HasCapability(EMapOpsFlags::DetachedStorage | EMapOpsFlags::TransactionalCommit))
			|| !HasCapability(EMapOpsFlags::Insert))
		{
			Ar.Fail(EArchiveFailureCode::UnsupportedOperation,
				"MapOperationUnavailable: map cannot be initialized and populated.");
			return;
		}
		const FMapOps& Operations = GetOps();
		if (Ar.PreservesContainerParentValues() && !Operations.Lookup)
		{ Ar.SetError("Map parent baseline requires Lookup."); return; }
		FDetachedContainerStorage Detached;
		void* Destination = GetValuePtr(Container, ArrayIndex);
		EContainerOpResult OpResult = Direct ? Operations.Clear(Destination) : Detached.Create(Operations);
		void* Target = Direct ? Destination : Detached.Get();
		if (OpResult != EContainerOpResult::Success)
		{
			Ar.SetError(std::format("MapOperationFailed: initialization returned {}.", static_cast<uint32>(OpResult)));
			return;
		}
		if (Operations.Reserve && (OpResult = Operations.Reserve(Target, Num)) != EContainerOpResult::Success)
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
					const auto Lookup = Operations.Lookup(GetValuePtr(Container, ArrayIndex), KeyStorage.GetValue(), &ParentValue);
					if (Lookup == EContainerOpResult::Success && ParentValue
						&& !CheckPropertyValueResult(Ar, ValueProp->CopyAssignValue(ValueStorage.GetValue(), ParentValue))) return;
					if (Lookup != EContainerOpResult::Success && Lookup != EContainerOpResult::NotFound)
					{ Ar.SetError("Transaction map parent baseline lookup failed."); return; }
				}
				ValueProp->SerializeItem({Ar, ValueScope.OpenSlot(Pair), ValueStorage.GetContainer(), 0, bIncludeRawObjectReferences});
			}
			if (Ar.IsError()) return;
			OpResult = Operations.InsertCopy(Target, KeyStorage.GetValue(), ValueStorage.GetValue());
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
			OpResult = Operations.Commit(Destination, Target);
			if (OpResult != EContainerOpResult::Success)
				Ar.SetError(std::format("MapOperationFailed: Commit returned {}.", static_cast<uint32>(OpResult)));
		}
	}
}
