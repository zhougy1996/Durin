#pragma once

#include "CoreMinimal.h"

#include "CoreDObjectAPI.h"
#include "DObject/PropertyDiagnostic.h"
#include "DObject/AuthoredOverridePath.h"
#include "DObjectFwd.h"
#include "DObject/ObjectMacros.h"
#include "DObject/ObjectKey.h"
#include "DObject/OverriddenPropertyRestore.h"
#include "DObject/StrongObjectPtr.h"
#include "Serialization/BinaryArchiveFormatter.h"
#include "Serialization/StructuredArchive.h"

namespace Durin
{
	class FProperty;
	class FMapProperty;
	namespace Private { struct FCanonicalMapEntries; struct FCanonicalMapKeys; }
	class FObjectReplacementMap;
	class FPersistentObjectRef;
	class FPropertyValueSnapshotPayload;
	class FPropertyValueSnapshot;

	enum class EArchiveObjectReferenceKind : uint8 { Null, Internal, External };

	inline constexpr uint32 ArchiveMaxDepth = 64;
	inline constexpr uint64 ArchiveMaxFields = 1'000'000;
	inline constexpr size_t ArchiveMaxPathLength = 1024;

	struct FArchiveLogicalTypeDescriptor
	{
		enum class EKind : uint8
		{
			Scalar, Enum, String, Name, Guid, Bytes, BulkData, Object, SoftObject, WeakObject,
			Struct, Array, Map, FixedArray
		};

		EKind Kind = EKind::Bytes;
		bool bSigned = false;
		bool bFloating = false;
		uint8 BitWidth = 0;
		FName QualifiedType;
		uint32 NativeFieldVersion = 0;
		uint32 FixedArrayDimension = 0;
		std::shared_ptr<FArchiveLogicalTypeDescriptor> ElementType;
		std::shared_ptr<FArchiveLogicalTypeDescriptor> KeyType;
		std::shared_ptr<FArchiveLogicalTypeDescriptor> ValueType;

		COREDOBJECT_API static auto Scalar(bool bSigned, uint8 BitWidth, bool bFloating = false) -> FArchiveLogicalTypeDescriptor;
		COREDOBJECT_API static auto Enum(FName QualifiedType, bool bSigned, uint8 BitWidth) -> FArchiveLogicalTypeDescriptor;
		COREDOBJECT_API static auto String() -> FArchiveLogicalTypeDescriptor;
		COREDOBJECT_API static auto Name() -> FArchiveLogicalTypeDescriptor;
		COREDOBJECT_API static auto Guid() -> FArchiveLogicalTypeDescriptor;
		COREDOBJECT_API static auto Bytes() -> FArchiveLogicalTypeDescriptor;
		COREDOBJECT_API static auto BulkData() -> FArchiveLogicalTypeDescriptor;
		COREDOBJECT_API static auto Object(FName QualifiedType = {}) -> FArchiveLogicalTypeDescriptor;
		COREDOBJECT_API static auto SoftObject(FName QualifiedType = {}) -> FArchiveLogicalTypeDescriptor;
		COREDOBJECT_API static auto WeakObject(FName QualifiedType = {}) -> FArchiveLogicalTypeDescriptor;
		COREDOBJECT_API static auto Struct(FName QualifiedType, uint32 NativeFieldVersion = 0) -> FArchiveLogicalTypeDescriptor;
		COREDOBJECT_API static auto Array(FArchiveLogicalTypeDescriptor Element) -> FArchiveLogicalTypeDescriptor;
		COREDOBJECT_API static auto Map(FArchiveLogicalTypeDescriptor Key, FArchiveLogicalTypeDescriptor Value) -> FArchiveLogicalTypeDescriptor;
		COREDOBJECT_API static auto FixedArray(FArchiveLogicalTypeDescriptor Element, uint32 Dimension) -> FArchiveLogicalTypeDescriptor;
	};

	struct FArchiveFieldDescriptor
	{
		FName DeclaringType;
		FName Name;
		FArchiveLogicalTypeDescriptor LogicalType;
		uint32 ArrayDimension = 1;
		EPropertyFlags PropertyFlags = EPropertyFlags::None;
	};

	// Borrowed during field selection and entry. Schema consumers materialize an owned descriptor.
	struct FArchiveFieldView
	{
		FName DeclaringType;
		FName Name;
		FProperty* Property;
		const FArchiveFieldDescriptor* Native;

		COREDOBJECT_API auto MakeDescriptor() const -> FArchiveFieldDescriptor;
	};

	// Logical traversal segments borrow no reflection pointers. Selectors are transient.
	enum class EPropertyVisitorSegmentKind : uint8 { Field, FixedArrayElement, ArrayElement, MapKey, MapValue };
	struct FPropertyVisitorSegment
	{
		EPropertyVisitorSegmentKind Kind = EPropertyVisitorSegmentKind::Field;
		FName DeclaringType;
		FName Name;
		uint64 Index = 0;
		FByteBuffer CanonicalMapKey;
	};

	struct FSerializedPropertyChainState
	{
		std::vector<FPropertyVisitorSegment> Segments;
		size_t Base = 0;
		size_t Depth = 0;
		uint64 Revision = 0;
	};

	class FPropertyVisitorPath;
	// Archive-owned reusable storage. Reading the active chain never copies a vector.
	class FArchiveSerializedPropertyChain final
	{
	public:
		FArchiveSerializedPropertyChain() = default;
		FArchiveSerializedPropertyChain(const FArchiveSerializedPropertyChain&) = delete;
		auto operator=(const FArchiveSerializedPropertyChain&) -> FArchiveSerializedPropertyChain& = delete;
		auto GetSegments() const -> std::span<const FPropertyVisitorSegment>
		{ return std::span(State->Segments).subspan(State->Base, State->Depth - State->Base); }
		COREDOBJECT_API auto GetVisitorPath() const -> FPropertyVisitorPath;
	private:
		std::shared_ptr<FSerializedPropertyChainState> State = std::make_shared<FSerializedPropertyChainState>();
		COREDOBJECT_API auto Push(EPropertyVisitorSegmentKind Kind, uint64 Index = 0,
			FName DeclaringType = {}, FName Name = {}) -> void;
		COREDOBJECT_API auto Pop() -> void;
		friend class FObjectArchive;
		friend class FPropertyVisitorPath;
	};

	// A checked view, invalid after any chain mutation or its archive's destruction.
	// Durable conversion explicitly copies canonical tokens; native fields keep logical identity.
	class FPropertyVisitorPath final
	{
	public:
		FPropertyVisitorPath() = default;
		COREDOBJECT_API auto IsValid() const -> bool;
		COREDOBJECT_API auto GetSegments() const -> std::span<const FPropertyVisitorSegment>;
		COREDOBJECT_API auto ToDurablePath() const -> std::expected<FAuthoredOverridePath, EAuthoredOverrideFailureReason>;
	private:
		std::weak_ptr<const FSerializedPropertyChainState> State;
		uint64 Revision = 0;
		friend class FArchiveSerializedPropertyChain;
	};

	// Selects the effective source for one reflected field during a save.
	enum class EArchivePropertySaveDisposition : uint8
	{
		LiveValue,
		Omit,
		ReplacementValue,
	};

	struct FArchivePropertySaveValue
	{
		const void* Container = nullptr;
		uint32 ArrayIndex = 0;
	};

	class FObjectArchive;
	class FArchiveObjectScope
	{
	public:
		FArchiveObjectScope() = default;
		FArchiveObjectScope(const FArchiveObjectScope&) = delete;
		auto operator=(const FArchiveObjectScope&) -> FArchiveObjectScope& = delete;
		COREDOBJECT_API FArchiveObjectScope(FArchiveObjectScope&& Other) noexcept;
		COREDOBJECT_API auto operator=(FArchiveObjectScope&& Other) noexcept -> FArchiveObjectScope&;
		COREDOBJECT_API ~FArchiveObjectScope();
	private:
		explicit FArchiveObjectScope(FObjectArchive* InArchive) : Archive(InArchive) {}
		FObjectArchive* Archive = nullptr;
		friend class FObjectArchive;
	};

	class FArchiveValueScope
	{
	public:
		FArchiveValueScope() = default;
		explicit operator bool() const { return Archive != nullptr; }
		FArchiveValueScope(const FArchiveValueScope&) = delete;
		auto operator=(const FArchiveValueScope&) -> FArchiveValueScope& = delete;
		COREDOBJECT_API FArchiveValueScope(FArchiveValueScope&& Other) noexcept;
		COREDOBJECT_API ~FArchiveValueScope();
	private:
		explicit FArchiveValueScope(FObjectArchive* InArchive) : Archive(InArchive) {}
		FObjectArchive* Archive = nullptr;
		friend class FObjectArchive;
	};

	// Adds reflected fields and object-reference semantics over the Core byte Archive.
	class FObjectArchive : public FArchive, private FBinaryArchiveFormatter
	{
	public:
		COREDOBJECT_API explicit FObjectArchive(FArchiveState State, FArchiveVersionContext Versions = {});
		COREDOBJECT_API auto FailPropertyValue(const FPropertyValueError& Error) -> void;
		COREDOBJECT_API auto FailMapKey(const FReflectedMapKeyError& Error) -> void;
		COREDOBJECT_API auto FailValidation(const FObjectValidationError& Error) -> void;
		auto GetValueFailureCause() const -> const auto& { return ValueFailureCause; }

	private:
		FObjectArchiveValueCause ValueFailureCause;
	public:

		COREDOBJECT_API auto EnterObject(DObject& Object) -> FArchiveObjectScope;
		auto GetSerializedPropertyChain() const -> const FArchiveSerializedPropertyChain& { return PropertyChain; }
		COREDOBJECT_API auto SerializeObject(DObject& Object) -> void;
		using FArchive::Serialize;
		auto GetFormatter() -> FStructuredArchiveFormatter& { return *this; }
		virtual COREDOBJECT_API auto OpenField(const FArchiveFieldView& Field, const void* Source) -> FArchiveValueScope;
		COREDOBJECT_API auto SelectElement(EPropertyVisitorSegmentKind Kind, uint64 Index) -> FArchiveValueScope;
		virtual auto TryWriteNumericArray(FByteView) -> bool { return false; }
		virtual auto TryWriteNumericMap(const FMapProperty&, const Private::FCanonicalMapEntries&,
			const Private::FCanonicalMapKeys&) -> bool { return false; }
		COREDOBJECT_API auto NotifyCanonicalMapKey(
			uint64 Index, FByteView Token) -> void;
		COREDOBJECT_API auto MarkBaseReflectedFieldsSerialized() -> void;
		COREDOBJECT_API auto NotifyReflectedPropertyValue(
			FProperty& Property,
			const void* Container,
			uint32 ArrayIndex) -> void;
		COREDOBJECT_API auto ResolvePropertySaveValue(
			FProperty& Property,
			const void* Container,
			uint32 ArrayIndex,
			FArchivePropertySaveValue& OutValue) -> EArchivePropertySaveDisposition;

		virtual COREDOBJECT_API auto SerializeObjectReference(DObject*& Value) -> void;
		virtual COREDOBJECT_API auto SerializeSoftObjectValue(FSoftObjectPath& Value) -> void;
		virtual COREDOBJECT_API auto SerializeWeakObjectReference(FWeakObjectPtr& Value) -> void;

	protected:
		// A derived load archive supplies Forced intent; Core proves eligibility and owns staging.
		COREDOBJECT_API auto PrepareOverriddenPropertyRestoration(DObject& Object) -> void;
		COREDOBJECT_API auto ObserveOverriddenProperty() -> void;
		COREDOBJECT_API auto TakeOverriddenPropertyRestoration() -> std::unique_ptr<FOverriddenPropertyRestoreContext>;
		virtual COREDOBJECT_API auto OnEnterObject(DObject& Object) -> void;
		virtual COREDOBJECT_API auto OnLeaveObject() -> void;
		virtual auto IsCurrentFieldAvailable() const -> bool { return true; }
		virtual COREDOBJECT_API auto OnEnterField(const FArchiveFieldView& Field) -> void;
		virtual COREDOBJECT_API auto OnLeaveValue(EPropertyVisitorSegmentKind Kind) -> void;
		virtual auto OnSelectElement(EPropertyVisitorSegmentKind, uint64) -> void {}
		virtual COREDOBJECT_API auto OnReflectedPropertyValue(
			FProperty& Property,
			const void* Container,
			uint32 ArrayIndex) -> void;
		virtual COREDOBJECT_API auto OnResolvePropertySaveValue(
			FProperty& Property,
			const void* Container,
			uint32 ArrayIndex,
			FArchivePropertySaveValue& OutValue) -> EArchivePropertySaveDisposition;

	private:
		auto Serialize(DObject*& Value) -> void override { SerializeObjectReference(Value); }
		auto Serialize(FWeakObjectPtr& Value) -> void override { SerializeWeakObjectReference(Value); }
		auto Serialize(FSoftObjectPath& Value) -> void override { SerializeSoftObjectValue(Value); }

		struct FObjectScopeState
		{
			size_t PreviousChainBase = 0;
			const DObject* Object = nullptr;
			bool bBaseMarked = false;
			bool bCheckFields = true;

			// Only siblings of records still on the stack are live. Links are one-based.
			struct FField
			{
				FName DeclaringType;
				FName Name;
				size_t Depth;
				size_t Previous;
				auto Bucket(size_t Count) const -> size_t;
			};
			std::vector<FField> Fields;
			std::vector<size_t> Buckets;
			auto AddField(const FArchiveFieldView& Field, size_t Depth) -> bool;
			auto LeaveRecord(size_t Depth) -> void;
		};

		COREDOBJECT_API auto GetPathString() const -> std::string override;
		auto PopPropertySegment() -> void;
		COREDOBJECT_API auto CloseObjectScope() -> void;
		COREDOBJECT_API auto CloseValueScope() -> void;
		std::vector<FObjectScopeState> ObjectScopes;
		FArchiveSerializedPropertyChain PropertyChain;
		std::unique_ptr<FOverriddenPropertyRestoreContext> OverrideRestoration;

		friend class FArchiveObjectScope;
		friend class FArchiveValueScope;
	};

	COREDOBJECT_API auto RequireObjectArchive(FArchive& Ar) -> FObjectArchive*;
	COREDOBJECT_API auto SerializeReflectedField(FStructuredArchive::FRecord& Record, FProperty& Property,
		FName Owner, void* Container) -> void;

	// The descriptor is borrowed only while selecting the field. Absent fields
	// skip the visitor. A present empty array still transfers its count.
	template<typename Visitor>
	auto VisitField(FStructuredArchive::FRecord& Record, const FArchiveFieldDescriptor& Descriptor, Visitor&& Transfer) -> bool
	{
		auto* Context = RequireObjectArchive(Record.GetArchive());
		if (!Context || Context->IsError()) return false;
		auto Scope = Context->OpenField({Descriptor.DeclaringType, Descriptor.Name, nullptr, &Descriptor}, nullptr);
		if (!Scope || Context->IsError()) return false;
		auto Slot = Record.EnterField(Descriptor.Name.GetPlainNameView());
		if (!Slot) return false;
		Transfer(Slot);
		return !Context->IsError();
	}

	template<typename T>
	auto SerializeField(FStructuredArchive::FRecord& Record, const FArchiveFieldDescriptor& Descriptor, T& Value) -> void
	{
		VisitField(Record, Descriptor, [&](auto& Slot) { Slot << Value; });
	}

	template<typename T>
	auto SerializeBulkField(FStructuredArchive::FRecord& Record, const FArchiveFieldDescriptor& Descriptor,
		T& Value, const FArchiveBulkDataParameters& Parameters) -> void
	{
		VisitField(Record, Descriptor, [&](auto& Slot) {
			Slot.SerializeWith([&] { Value.Serialize(Record.GetArchive(), Parameters); });
		});
	}

	template<typename Visitor>
	auto SerializeStructField(FStructuredArchive::FRecord& Record, const FArchiveFieldDescriptor& Descriptor,
		Visitor&& Transfer) -> void
	{
		VisitField(Record, Descriptor, [&](auto& Slot) {
			auto Nested = Slot.EnterRecord();
			Transfer(Nested);
		});
	}

	template<typename Visitor>
	auto SerializeArrayField(FStructuredArchive::FRecord& Record, const FArchiveFieldDescriptor& Descriptor,
		uint64& Count, uint64 Limit, Visitor&& Transfer) -> bool
	{
		return VisitField(Record, Descriptor, [&](auto& Slot) {
			// VisitField has checked the object context.
			auto& Context = static_cast<FObjectArchive&>(Record.GetArchive());
			auto Items = Slot.EnterArray(Count, Limit);
			for (uint64 Index = 0; Index < Count && !Context.IsError(); ++Index)
			{
				auto Path = Context.SelectElement(EPropertyVisitorSegmentKind::ArrayElement, Index);
				auto Item = Items.EnterElement();
				if (Item) Transfer(Item, Index);
			}
		});
	}

	template<typename T, typename Visitor>
	auto SerializeSequenceField(FStructuredArchive::FRecord& Record, const FArchiveFieldDescriptor& Descriptor,
		std::vector<T>& Values, uint64 Limit, Visitor&& Transfer) -> void
	{
		auto& Ar = Record.GetArchive();
		uint64 Count = Values.size();
		std::vector<T> Loaded;
		const bool Present = SerializeArrayField(Record, Descriptor, Count, std::min<uint64>(Limit, Loaded.max_size()),
			[&](auto& Slot, uint64 Index) {
				auto Item = Slot.EnterRecord();
				Transfer(Item, Ar.IsLoading() ? Loaded.emplace_back() : Values[Index]);
			});
		if (Present && Ar.IsLoading() && !Ar.IsError()) Values.swap(Loaded);
	}

	// Object-aware canonical memory writer used by graph and reflection adapters.
	class FObjectMemoryWriter : public FObjectArchive
	{
	public:
		COREDOBJECT_API explicit FObjectMemoryWriter(
			FByteBuffer& InBytes,
			EArchivePurpose Purpose = EArchivePurpose::ObjectGraph);
		COREDOBJECT_API auto SerializeRawBytes(FMutableByteView Bytes) -> void override;
		auto Tell() const -> uint64 override { return static_cast<uint64>(Bytes.size()); }
	private:
		FByteBuffer& Bytes;
	};

	// Object-aware canonical memory reader used by graph and reflection adapters.
	class FObjectMemoryReader : public FObjectArchive
	{
	public:
		COREDOBJECT_API explicit FObjectMemoryReader(
			FByteView InBytes,
			EArchivePurpose Purpose = EArchivePurpose::ObjectGraph);
		COREDOBJECT_API auto SerializeRawBytes(FMutableByteView Bytes) -> void override;
		auto GetRemainingPayloadBytes() const -> uint64 override
		{
			return static_cast<uint64>(Bytes.size()) - Offset;
		}
		auto Tell() const -> uint64 override { return Offset; }
	private:
		FByteView Bytes;
		uint64 Offset = 0;
	};

	// Transitional source aliases; new persistent byte code includes Core's
	// canonical archives directly, while existing object consumers migrate by stage.
	using FMemoryWriter = FObjectMemoryWriter;
	using FMemoryReader = FObjectMemoryReader;

	// Owns property-snapshot bytes and exact hard-reference identities without retaining them.
	class FPropertyValueSnapshotPayload
	{
	public:
		FPropertyValueSnapshotPayload() = default;
		auto IsValid() const -> bool { return Property != nullptr; }
		auto GetProperty() const -> const FProperty* { return Property; }
		auto IsTransacting() const -> bool { return bTransacting; }
		auto GetBytes() const -> const FByteBuffer& { return Bytes; }
		auto GetReferencedObjectKeys() const -> const std::vector<FObjectKey>&
		{
			return ReferencedObjectKeys;
		}
		COREDOBJECT_API auto operator==(const FPropertyValueSnapshotPayload& Other) const -> bool;
		// Reports only capacity owned by the payload, excluding referenced managed objects.
		COREDOBJECT_API auto TryGetAllocatedSize(size_t& OutBytes) const -> bool;
		COREDOBJECT_API auto HasReplacementReferences(const FObjectReplacementMap& Map) const -> bool;
		COREDOBJECT_API auto CreateReplacement(const FObjectReplacementMap& Map) const
			-> std::expected<FPropertyValueSnapshotPayload, std::string>;
		// Materialize caller-owned transaction references as a temporary exact
		// table for the shared decoder. No roots or additional ownership are acquired.
		COREDOBJECT_API auto WithResolvedReferences(std::span<const FPersistentObjectRef> References) const
			-> std::expected<FPropertyValueSnapshotPayload, std::string>;

	private:
		const FProperty* Property = nullptr;
		bool bTransacting = false;
		FByteBuffer Bytes;
		std::vector<FObjectKey> ReferencedObjectKeys;
		std::vector<size_t> WeakReferenceOffsets;
		friend COREDOBJECT_API auto CapturePropertyValuePayload(
			const FProperty*, const void*, uint32, FPropertyValueSnapshotPayload&, bool) -> std::expected<void, FPropertySnapshotError>;
		friend COREDOBJECT_API auto RestorePropertyValuePayload(
			const FProperty*, void*, uint32, const FPropertyValueSnapshotPayload&, bool) -> std::expected<void, FPropertySnapshotError>;
	};

	// Owns the hard references needed to restore a captured property value.
	class FPropertyValueSnapshot
	{
	public:
		FPropertyValueSnapshot() = default;
		FPropertyValueSnapshot(const FPropertyValueSnapshot&) = default;
		COREDOBJECT_API auto operator=(const FPropertyValueSnapshot& Other) -> FPropertyValueSnapshot&;
		COREDOBJECT_API FPropertyValueSnapshot(FPropertyValueSnapshot&& Other) noexcept;
		COREDOBJECT_API auto operator=(FPropertyValueSnapshot&& Other) noexcept -> FPropertyValueSnapshot&;
		auto IsValid() const -> bool { return Payload.IsValid(); }
		auto GetProperty() const -> const FProperty* { return Payload.GetProperty(); }
		auto GetBytes() const -> const FByteBuffer& { return Payload.GetBytes(); }
		auto GetReferencedObjects() const
		{
			return StrongReferences | std::views::transform(&TStrongObjectPtr<DObject>::Get);
		}
		auto GetPayload() const -> const FPropertyValueSnapshotPayload& { return Payload; }
		COREDOBJECT_API auto operator==(const FPropertyValueSnapshot& Other) const -> bool;
	private:
		FPropertyValueSnapshotPayload Payload;
		std::vector<TStrongObjectPtr<DObject>> StrongReferences;
		friend COREDOBJECT_API auto CapturePropertyValue(const FProperty*, const void*, uint32, FPropertyValueSnapshot&) -> std::expected<void, FPropertySnapshotError>;
		friend COREDOBJECT_API auto RestorePropertyValue(const FProperty*, void*, uint32, const FPropertyValueSnapshot&) -> std::expected<void, FPropertySnapshotError>;
	};

	COREDOBJECT_API auto CapturePropertyValuePayload(const FProperty* Property, const void* Container, uint32 ArrayIndex, FPropertyValueSnapshotPayload& OutPayload, bool bTransacting = false) -> std::expected<void, FPropertySnapshotError>;
	// Schema-only preflight also admits an insertion into an empty array without
	// constructing or capturing a representative element.
	COREDOBJECT_API auto ValidatePropertyValueSnapshotType(const FProperty* Property, bool bTransacting = false)
		-> std::expected<void, FPropertySnapshotError>;
	// Explicit parent projection preserves omitted fields in already initialized storage.
	COREDOBJECT_API auto RestorePropertyValuePayload(const FProperty* Property, void* Container, uint32 ArrayIndex, const FPropertyValueSnapshotPayload& Payload, bool bPreserveOmittedFields = false) -> std::expected<void, FPropertySnapshotError>;
	COREDOBJECT_API auto ArePropertySnapshotTypesCompatible(
		const FProperty* CapturedProperty, const FProperty* CandidateProperty) -> bool;
	COREDOBJECT_API auto CapturePropertyValue(const FProperty* Property, const void* Container, uint32 ArrayIndex, FPropertyValueSnapshot& OutSnapshot) -> std::expected<void, FPropertySnapshotError>;
	COREDOBJECT_API auto RestorePropertyValue(const FProperty* Property, void* Container, uint32 ArrayIndex, const FPropertyValueSnapshot& Snapshot) -> std::expected<void, FPropertySnapshotError>;
	COREDOBJECT_API auto SerializeReflectedPropertyValue(FArchive& Ar, FProperty& Property, void* Container, uint32 ArrayIndex = 0, bool bIncludeRawObjectReferences = false) -> void;
	COREDOBJECT_API auto SerializeDObjectProperties(FStructuredArchive::FRecord& Record, DObject& Object) -> void;
	enum class EObjectGraphError : uint8
	{
		None, InvalidRoot, TemplateRoot, PropertyWrite, Construction,
		OuterIdentity, PropertyRead, Validation, MissingClass, AuthoredOverrides
	};
	struct FObjectGraphError
	{
		EObjectGraphError Code = EObjectGraphError::None;
		std::string ObjectName;
		uint64 ActualBytes = 0;
		uint64 RemainingBytes = 0;
		std::optional<EArchiveFailureCode> ArchiveCode;
		std::string ArchivePath;
		std::string Message;
		FObjectArchiveValueCause Cause;
		std::optional<FAuthoredOverrideDiagnostic> OverrideCause;
	};
	COREDOBJECT_API auto ToString(const FObjectGraphError& Error) -> std::string;
	struct FPIEDuplicationGraph;
	struct FObjectDuplicationParameters
	{
		const DObject* SourceObject = nullptr;
		DObject* DestOuter = nullptr;
		FName DestName;
		std::unordered_map<DObject*, DObject*>* CreatedObjects = nullptr;
		// Additional flags applied to the duplicate root before construction.
		EObjectFlags ApplyFlags = EObjectFlags::NoFlags;
		EDuplicateMode DuplicateMode = EDuplicateMode::Normal;
		// Optional selection borrowed for this PIE operation only.
		const FPIEDuplicationGraph* PIEGraph = nullptr;
	};
	COREDOBJECT_API auto StaticDuplicateObjectEx(const FObjectDuplicationParameters& Parameters) -> std::expected<DObject*, FObjectGraphError>;
	// Duplicates the graph discovered by serialization; failure retires candidates and clears OutDuplicates.
	COREDOBJECT_API auto DuplicateObject(
		const DObject* SourceObject,
		DObject* NewOuter,
		FName NewName = FName(),
		std::unordered_map<DObject*, DObject*>* OutDuplicates = nullptr) -> std::expected<DObject*, FObjectGraphError>;

	template<class T>
	auto DuplicateObject(
		T const* SourceObject,
		DObject* Outer,
		const FName Name = NAME_None,
		std::unordered_map<DObject*, DObject*>* OutDuplicates = nullptr) -> std::expected<T*, FObjectGraphError>
	{
		static_assert(std::is_base_of_v<DObject, T>,
			"T must be derived from DObject");
		auto Result = DuplicateObject(
			static_cast<const DObject*>(SourceObject), Outer, Name, OutDuplicates);
		if (!Result) return std::unexpected(std::move(Result.error()));
		return static_cast<T*>(*Result);
	}

	// Initializes a fresh, unpublished destination from a paired default object.
	// The caller owns graph rollback on failure and supplies template reference remapping.
	// Copies reflected values only; native fields must be emitted completely.
	// Does not copy override intent or call Serialize/PostLoad.
	COREDOBJECT_API auto InitializeObjectFromDefaults(const DObject* Defaults, DObject* Destination,
		const std::unordered_map<DObject*, DObject*>& ReferenceMap) -> std::expected<void, FObjectPropertyCopyError>;

	// Passing the same object remaps references in place and preserves its other editable values.
	COREDOBJECT_API auto CopyEditableObjectProperties(DObject* Source, DObject* Destination, const std::unordered_map<DObject*, DObject*>& ReferenceMap) -> std::expected<void, FObjectPropertyCopyError>;
	// Called only for changed values, after remapping their references and before writing.
	using FAcceptEditablePropertyChange = std::function<bool(FProperty&, std::span<DObject* const>)>;
	COREDOBJECT_API auto CopyChangedEditableObjectProperties(DObject* Source, DObject* Destination,
		const std::unordered_map<DObject*, DObject*>& ReferenceMap, const FAcceptEditablePropertyChange& Accept)
		-> std::expected<void, FObjectPropertyCopyError>;
}
