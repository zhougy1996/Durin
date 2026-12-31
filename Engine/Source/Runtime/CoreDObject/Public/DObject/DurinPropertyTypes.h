#pragma once

#include "CoreMinimal.h"

#include "DObject/ContainerOps.h"
#include "DObject/Property.h"
#include "DObject/SoftObjectPtr.h"
#include "DObject/WeakObjectPtr.h"
#include "Misc/Guid.h"

namespace Durin
{
	class FNumericProperty : public FProperty
	{
	public:
		static COREDOBJECT_API auto StaticClass() -> const FFieldClass*;

	protected:
		using FProperty::FProperty;
		auto SerializeValue(Private::FPropertyItem& Item) -> void override = 0;
	};

	template<typename T> struct TPlainPropertyType;

#define DURIN_DECLARE_PLAIN_PROPERTY(Tag, Native, Base) \
	class F##Tag##Property final : public Base \
	{ \
	public: \
		static COREDOBJECT_API auto StaticClass() -> const FFieldClass*; \
		F##Tag##Property(FFieldVariant InOwner, FName InName, EObjectFlags InFlags, EPropertyFlags InPropertyFlags, \
			uint16 Dim, uint32 InOffset, uint16 Stride = sizeof(Native)) \
			: Base(InOwner, InName, InFlags, InPropertyFlags, Dim, InOffset, Stride, StaticClass(), &TNativeValueOps<Native>) {} \
	private: \
		COREDOBJECT_API auto CompareValue(const Private::FPropertyComparison& Pair) const -> EPropertyIdentityResult override; \
		COREDOBJECT_API auto ValidateBounds(const FPropertyNumericMetadata& Metadata, const void* Value) const \
			-> std::expected<void, FPropertyEditValueError> override; \
		COREDOBJECT_API auto BuildTypeName() const -> FPropertyTypeName override; \
		COREDOBJECT_API auto SerializeValue(Private::FPropertyItem& Item) -> void override; \
	}; \
	template<> struct TPlainPropertyType<Native> { using Type = F##Tag##Property; };

	DURIN_FOR_EACH_PLAIN_PROPERTY(DURIN_DECLARE_PLAIN_PROPERTY)
	DURIN_DECLARE_PLAIN_PROPERTY(Blob, FByteBuffer, FProperty)
#undef DURIN_DECLARE_PLAIN_PROPERTY

	class FBulkDataProperty final : public FProperty
	{
	public:
		static COREDOBJECT_API auto StaticClass() -> const FFieldClass*;
		FBulkDataProperty(FFieldVariant InOwner, FName InName, EObjectFlags InFlags, EPropertyFlags InPropertyFlags,
			uint16 Dim, uint32 InOffset, const DurinCodeGen::FBulkDataPropertyOps& Ops)
			: FProperty(InOwner, InName, InFlags, InPropertyFlags, Dim, InOffset, static_cast<uint16>(Ops.ValueOps->ValueSize),
				StaticClass(), Ops.ValueOps)
			, Transfer(Ops.SerializeValue)
			, Identical(Ops.IdenticalValue)
		{
		}

	private:
		decltype(DurinCodeGen::FBulkDataPropertyOps::SerializeValue) const Transfer;
		decltype(DurinCodeGen::FBulkDataPropertyOps::IdenticalValue) const Identical;

		COREDOBJECT_API auto CompareValue(const Private::FPropertyComparison& Pair) const -> EPropertyIdentityResult override;
		COREDOBJECT_API auto BuildTypeName() const -> FPropertyTypeName override;
		COREDOBJECT_API auto SerializeValue(Private::FPropertyItem& Item) -> void override;
	};

	// Couples enum storage to its DEnum descriptor.
	class FEnumProperty final : public FProperty
	{
	public:
		static COREDOBJECT_API auto StaticClass() -> const FFieldClass*;
		COREDOBJECT_API FEnumProperty(
			FFieldVariant InOwner,
			FName InName,
			EObjectFlags InObjectFlags,
			EPropertyFlags InPropertyFlags,
			uint16 InArrayDim,
			uint32 InOffset,
			uint16 InElementSize,
			DEnum* InReferencedEnum, const FStorageOps* InStorageOps = nullptr
		);

		auto GetEnum() const -> DEnum* { return ReferencedEnum; }
		COREDOBJECT_API auto GetUnderlyingType() const -> DurinCodeGen::EEnumUnderlyingType;
		COREDOBJECT_API auto GetValueAsUInt64(const void* Container, uint32 ArrayIndex = 0) const -> uint64;
		COREDOBJECT_API auto SetValueFromUInt64(void* Container, uint64 Value, uint32 ArrayIndex = 0) const -> void;

		template<typename T>
		auto GetEnumValuePtr(void* Container, uint32 ArrayIndex = 0) const -> T*
		{
			return ContainerPtrToValuePtr<T>(Container, ArrayIndex);
		}

		template<typename T>
		auto GetEnumValuePtr(const void* Container, uint32 ArrayIndex = 0) const -> const T*
		{
			return ContainerPtrToValuePtr<T>(Container, ArrayIndex);
		}

	private:
		COREDOBJECT_API auto CompareValue(const Private::FPropertyComparison& Pair) const -> EPropertyIdentityResult override;
		COREDOBJECT_API auto SameTypeDetails(const FProperty& Other, EPropertyTypeMatch Match) const -> bool override;
		COREDOBJECT_API auto BuildTypeName() const -> FPropertyTypeName override;
		COREDOBJECT_API auto SerializeValue(Private::FPropertyItem& Item) -> void override;

		DEnum* ReferencedEnum = nullptr;
	};

	// Shared class constraint for strong, soft and weak references.
	class FObjectPropertyBase : public FProperty
	{
	public:
		static COREDOBJECT_API auto StaticClass() -> const FFieldClass*;
		auto GetReferencedClass() const -> DClass* { return ReferencedClass; }

	protected:
		FObjectPropertyBase(FFieldVariant InOwner, FName InName, EObjectFlags InFlags, EPropertyFlags InPropertyFlags,
			uint16 Dim, uint32 InOffset, uint16 Stride, const FFieldClass* InClass, DClass* InReferencedClass,
			const FStorageOps* InStorageOps)
			: FProperty(InOwner, InName, InFlags, InPropertyFlags, Dim, InOffset, Stride, InClass, InStorageOps)
			, ReferencedClass(InReferencedClass) {}
		COREDOBJECT_API auto SameTypeDetails(const FProperty& Other, EPropertyTypeMatch Match) const -> bool override;
		auto SerializeValue(Private::FPropertyItem& Item) -> void override = 0;

	private:
		DClass* const ReferencedClass;
	};

	class FObjectProperty final : public FObjectPropertyBase
	{
	public:
		using FReadObjectValue = DurinCodeGen::FObjectPropertyParams::FReadObjectValue;
		using FWriteObjectValue = DurinCodeGen::FObjectPropertyParams::FWriteObjectValue;

		static COREDOBJECT_API auto StaticClass() -> const FFieldClass*;
		COREDOBJECT_API FObjectProperty(
			FFieldVariant InOwner,
			FName InName,
			EObjectFlags InObjectFlags,
			EPropertyFlags InPropertyFlags,
			uint16 InArrayDim,
			uint32 InOffset,
			uint16 InElementSize,
			DClass* InReferencedClass,
			bool bInIsObjectPtrWrapper,
			FReadObjectValue InReadObjectValue,
			FWriteObjectValue InWriteObjectValue, const FStorageOps* InStorageOps = nullptr
		);

		auto IsObjectPtrWrapper() const -> bool { return bIsObjectPtrWrapper; }
		COREDOBJECT_API auto GetObjectPropertyValue(const void* Container, uint32 ArrayIndex = 0) const -> DObject*;
		COREDOBJECT_API auto SetObjectPropertyValue(void* Container, DObject* Value, uint32 ArrayIndex = 0) const -> void;
		auto HasObjectValueWriter() const -> bool { return WriteObjectValue != nullptr; }

	private:
		COREDOBJECT_API auto SameTypeDetails(const FProperty& Other, EPropertyTypeMatch Match) const -> bool override;
		COREDOBJECT_API auto CompareValue(const Private::FPropertyComparison& Pair) const -> EPropertyIdentityResult override;
		COREDOBJECT_API auto EmitReferenceInfo(Private::FGCReferenceBuilder& Builder) -> void override;
		COREDOBJECT_API auto BuildTypeName() const -> FPropertyTypeName override;
		COREDOBJECT_API auto SerializeValue(Private::FPropertyItem& Item) -> void override;

		const bool bIsObjectPtrWrapper;
		FReadObjectValue ReadObjectValue = nullptr;
		FWriteObjectValue WriteObjectValue = nullptr;
	};

	// Describes a typed soft object reference. Its weak cache is never a GC edge.
	class FSoftObjectProperty final : public FObjectPropertyBase
	{
	public:
		using FMutableSoftValueAccessor = DurinCodeGen::FSoftObjectPropertyParams::FMutableSoftValueAccessor;
		using FConstSoftValueAccessor = DurinCodeGen::FSoftObjectPropertyParams::FConstSoftValueAccessor;

		static COREDOBJECT_API auto StaticClass() -> const FFieldClass*;
		COREDOBJECT_API FSoftObjectProperty(
			FFieldVariant InOwner,
			FName InName,
			EObjectFlags InObjectFlags,
			EPropertyFlags InPropertyFlags,
			uint16 InArrayDim,
			uint32 InOffset,
			uint16 InElementSize,
			DClass* InExpectedClass,
			FMutableSoftValueAccessor InMutableSoftValueAccessor,
			FConstSoftValueAccessor InConstSoftValueAccessor, const FStorageOps* InStorageOps = nullptr
		);

		auto HasSoftValueAccessors() const -> bool { return MutableSoftValueAccessor && ConstSoftValueAccessor; }
		COREDOBJECT_API auto GetSoftObjectPtr(void* Container, uint32 ArrayIndex = 0) const -> FSoftObjectPtr*;
		COREDOBJECT_API auto GetSoftObjectPtr(const void* Container, uint32 ArrayIndex = 0) const -> const FSoftObjectPtr*;

	private:
		COREDOBJECT_API auto CompareValue(const Private::FPropertyComparison& Pair) const -> EPropertyIdentityResult override;
		COREDOBJECT_API auto BuildTypeName() const -> FPropertyTypeName override;
		COREDOBJECT_API auto SerializeValue(Private::FPropertyItem& Item) -> void override;

		FMutableSoftValueAccessor MutableSoftValueAccessor = nullptr;
		FConstSoftValueAccessor ConstSoftValueAccessor = nullptr;
	};

	// Describes a typed non-owning object reference. It is never a GC edge.
	class FWeakObjectProperty final : public FObjectPropertyBase
	{
	public:
		using FMutableWeakValueAccessor = DurinCodeGen::FWeakObjectPropertyParams::FMutableWeakValueAccessor;
		using FConstWeakValueAccessor = DurinCodeGen::FWeakObjectPropertyParams::FConstWeakValueAccessor;

		static COREDOBJECT_API auto StaticClass() -> const FFieldClass*;
		COREDOBJECT_API FWeakObjectProperty(
			FFieldVariant InOwner, FName InName, EObjectFlags InObjectFlags,
			EPropertyFlags InPropertyFlags, uint16 InArrayDim, uint32 InOffset,
			uint16 InElementSize, DClass* InExpectedClass,
			FMutableWeakValueAccessor InMutableWeakValueAccessor,
			FConstWeakValueAccessor InConstWeakValueAccessor, const FStorageOps* InStorageOps = nullptr);

		auto HasWeakValueAccessors() const -> bool { return MutableWeakValueAccessor && ConstWeakValueAccessor; }
		COREDOBJECT_API auto GetWeakObjectPtr(void* Container, uint32 ArrayIndex = 0) const -> FWeakObjectPtr*;
		COREDOBJECT_API auto GetWeakObjectPtr(const void* Container, uint32 ArrayIndex = 0) const -> const FWeakObjectPtr*;

	private:
		COREDOBJECT_API auto CompareValue(const Private::FPropertyComparison& Pair) const -> EPropertyIdentityResult override;
		COREDOBJECT_API auto BuildTypeName() const -> FPropertyTypeName override;
		COREDOBJECT_API auto SerializeValue(Private::FPropertyItem& Item) -> void override;

		FMutableWeakValueAccessor MutableWeakValueAccessor = nullptr;
		FConstWeakValueAccessor ConstWeakValueAccessor = nullptr;
	};

	// Describes inline reflected value-struct storage managed through DStruct operations.
	class FStructProperty final : public FProperty
	{
	public:
		static COREDOBJECT_API auto StaticClass() -> const FFieldClass*;
		COREDOBJECT_API FStructProperty(
			FFieldVariant InOwner,
			FName InName,
			EObjectFlags InObjectFlags,
			EPropertyFlags InPropertyFlags,
			uint16 InArrayDim,
			uint32 InOffset,
			DStruct* InStruct
		);

		auto GetStruct() const -> DStruct* { return Struct; }

	private:
		COREDOBJECT_API auto CompareValue(const Private::FPropertyComparison& Pair) const -> EPropertyIdentityResult override;
		COREDOBJECT_API auto SameTypeDetails(const FProperty& Other, EPropertyTypeMatch Match) const -> bool override;
		COREDOBJECT_API auto EmitReferenceInfo(Private::FGCReferenceBuilder& Builder) -> void override;
		COREDOBJECT_API auto ValidateBounds(const FPropertyNumericMetadata& Metadata, const void* Value) const
			-> std::expected<void, FPropertyEditValueError> override;
		COREDOBJECT_API auto BuildTypeName() const -> FPropertyTypeName override;
		COREDOBJECT_API auto SerializeValue(Private::FPropertyItem& Item) -> void override;

		DStruct* Struct = nullptr;
	};

	// Describes reflected vector storage and the property metadata of each element.
	class FArrayProperty final : public FProperty
	{
	public:
		static COREDOBJECT_API auto StaticClass() -> const FFieldClass*;
		COREDOBJECT_API FArrayProperty(
			FFieldVariant InOwner,
			FName InName,
			EObjectFlags InObjectFlags,
			EPropertyFlags InPropertyFlags,
			uint16 InArrayDim,
			uint32 InOffset,
			uint16 InElementSize,
			const FArrayBinding* InOps
		);

		auto SetInner(FProperty* InInner) -> void { CheckMutable(); Inner = InInner; }
		auto GetInner() const -> FProperty* { return Inner; }
		auto CanGrow() const -> bool { return Binding().Grow != nullptr; }
		auto CanCommit() const -> bool { return Binding().Commit != nullptr; }
		auto CanSerializeSnapshot(bool bPreserveParent) const -> bool
		{
			return CanGrow() && CanCommit() && (!bPreserveParent || CanCopyConstructValue());
		}

	private:
		COREDOBJECT_API auto CompareValue(const Private::FPropertyComparison& Pair) const -> EPropertyIdentityResult override;
		COREDOBJECT_API auto SameTypeDetails(const FProperty& Other, EPropertyTypeMatch Match) const -> bool override;
		COREDOBJECT_API auto EmitReferenceInfo(Private::FGCReferenceBuilder& Builder) -> void override;
		COREDOBJECT_API auto VisitInnerFields(const std::function<void(FProperty*)>& Visitor) const -> void override;
		COREDOBJECT_API auto BuildTypeName() const -> FPropertyTypeName override;
		COREDOBJECT_API auto SerializeValue(Private::FPropertyItem& Item) -> void override;

		template<typename> friend class TScriptArrayHelper;
		auto Binding() const -> const FArrayBinding& { return static_cast<const FArrayBinding&>(*GetStorageOps()); }
		FProperty* Inner = nullptr;
	};

	// Describes reflected unordered-map storage and its key/value property metadata.
	class FMapProperty final : public FProperty
	{
	public:
		static COREDOBJECT_API auto StaticClass() -> const FFieldClass*;
		COREDOBJECT_API FMapProperty(
			FFieldVariant InOwner,
			FName InName,
			EObjectFlags InObjectFlags,
			EPropertyFlags InPropertyFlags,
			uint16 InArrayDim,
			uint32 InOffset,
			uint16 InElementSize,
			const FMapBinding* InOps
		);

		auto SetKeyProp(FProperty* InKeyProp) -> void { CheckMutable(); KeyProp = InKeyProp; }
		auto SetValueProp(FProperty* InValueProp) -> void { CheckMutable(); ValueProp = InValueProp; }
		auto GetKeyProp() const -> FProperty* { return KeyProp; }
		auto GetValueProp() const -> FProperty* { return ValueProp; }
		auto CanInsert() const -> bool { return Binding().InsertCopy != nullptr; }
		auto CanCommit() const -> bool { return Binding().Commit != nullptr; }
		auto CanSerializeSnapshot(bool) const -> bool { return CanInsert() && CanCommit(); }

	private:
		COREDOBJECT_API auto CompareValue(const Private::FPropertyComparison& Pair) const -> EPropertyIdentityResult override;
		COREDOBJECT_API auto SameTypeDetails(const FProperty& Other, EPropertyTypeMatch Match) const -> bool override;
		COREDOBJECT_API auto EmitReferenceInfo(Private::FGCReferenceBuilder& Builder) -> void override;
		COREDOBJECT_API auto VisitInnerFields(const std::function<void(FProperty*)>& Visitor) const -> void override;
		COREDOBJECT_API auto BuildTypeName() const -> FPropertyTypeName override;
		COREDOBJECT_API auto SerializeValue(Private::FPropertyItem& Item) -> void override;

		template<typename> friend class TScriptMapHelper;
		auto Binding() const -> const FMapBinding& { return static_cast<const FMapBinding&>(*GetStorageOps()); }
		FProperty* KeyProp = nullptr;
		FProperty* ValueProp = nullptr;
	};

	// Borrows a native array value, not its owning object.
	template<typename V>
	class TScriptArrayHelper
	{
		const FArrayBinding& Native;
		V* Value;
		static constexpr bool Writable = !std::is_const_v<V>;

	public:
		TScriptArrayHelper(const FArrayProperty& Property, V* InValue)
			: Native(Property.Binding()), Value(InValue) { check(Value); }

		auto Num() const -> uint64 { return Native.Num(Value); }
		auto Visit(FArrayConstVisitor Visitor, void* Context) const -> EContainerOpResult
		{
			return Native.VisitConst(Value, Visitor, Context);
		}
		auto VisitMutable(FArrayMutableVisitor Visitor, void* Context) const -> EContainerOpResult requires Writable
		{
			return Native.VisitMutable(Value, Visitor, Context);
		}
		auto Clear() const -> void requires Writable { Native.Clear(Value); }
		auto Commit(void* Staged) const -> EContainerOpResult requires Writable
		{
			return Native.Commit ? Native.Commit(Value, Staged) : EContainerOpResult::Unsupported;
		}
		auto GetElement(uint64 Index) const -> V*
		{
			V* Element = nullptr;
			if constexpr (Writable) Native.GetMutableAt(Value, Index, &Element);
			else Native.GetConstAt(Value, Index, &Element);
			return Element;
		}
		auto Resize(uint64 Count) const -> EContainerOpResult requires Writable { return Native.Resize(Value, Count); }
		auto MoveElement(uint64 From, uint64 To) const -> EContainerOpResult requires Writable
		{
			return Native.MoveElement ? Native.MoveElement(Value, From, To) : EContainerOpResult::Unsupported;
		}
	};

	using FScriptArrayHelper = TScriptArrayHelper<void>;
	using FConstScriptArrayHelper = TScriptArrayHelper<const void>;

	// Borrows a native map value, not its owning object.
	template<typename V>
	class TScriptMapHelper
	{
		const FMapBinding& Native;
		V* Value;
		static constexpr bool Writable = !std::is_const_v<V>;

	public:
		TScriptMapHelper(const FMapProperty& Property, V* InValue)
			: Native(Property.Binding()), Value(InValue) { check(Value); }

		auto Num() const -> uint64 { return Native.Num(Value); }
		auto Visit(FMapConstVisitor Visitor, void* Context) const -> EContainerOpResult
		{
			return Native.VisitConst(Value, Visitor, Context);
		}
		auto VisitMutable(FMapMutableVisitor Visitor, void* Context) const -> EContainerOpResult requires Writable
		{
			return Native.VisitMutable(Value, Visitor, Context);
		}
		auto Clear() const -> void requires Writable { Native.Clear(Value); }
		auto Commit(void* Staged) const -> EContainerOpResult requires Writable
		{
			return Native.Commit ? Native.Commit(Value, Staged) : EContainerOpResult::Unsupported;
		}
		auto FindValue(const void* Key, const void** OutValue) const -> EContainerOpResult
		{
			if (OutValue) *OutValue = nullptr;
			return Native.Lookup(Value, Key, OutValue);
		}
		auto Contains(const void* Key) const -> bool
		{
			const void* Found = nullptr;
			return FindValue(Key, &Found) == EContainerOpResult::Success;
		}
		auto FindMutableEntry(const void* Key, FMutableMapEntry& Entry) const -> EContainerOpResult requires Writable
		{
			Entry = {};
			return Native.LookupMutable(Value, Key, Entry);
		}
		auto Reserve(uint64 Count) const -> EContainerOpResult requires Writable { return Native.Reserve(Value, Count); }
		auto Insert(const void* Key, const void* Mapped) const -> EContainerOpResult requires Writable
		{
			return Native.InsertCopy ? Native.InsertCopy(Value, Key, Mapped) : EContainerOpResult::Unsupported;
		}
		auto Remove(const void* Key) const -> EContainerOpResult requires Writable { return Native.Remove(Value, Key); }
		auto RenameKey(const void* OldKey, const void* NewKey) const -> EContainerOpResult requires Writable
		{
			return Native.RenameKey ? Native.RenameKey(Value, OldKey, NewKey) : EContainerOpResult::Unsupported;
		}
	};

	using FScriptMapHelper = TScriptMapHelper<void>;
	using FConstScriptMapHelper = TScriptMapHelper<const void>;

	COREDOBJECT_API auto ForEachNestedProperty(FProperty* Property, const std::function<void(FProperty*)>& Visitor) -> void;

	// Builds the version-1 logical token; output is unchanged on failure.
	COREDOBJECT_API auto BuildCanonicalMapKeyToken(
		const FProperty* Property,
		const void* Container,
		uint32 ArrayIndex,
		FByteBuffer& OutToken
	) -> std::expected<void, FReflectedMapKeyError>;
	COREDOBJECT_API auto ValidateCanonicalMapKeyProperty(
		const FProperty* Property
	) -> std::expected<void, FReflectedMapKeyError>;
} // namespace Durin
