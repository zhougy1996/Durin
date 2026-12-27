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
#include "Serialization/Archive.h"

namespace Durin
{
	class FProperty;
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

	COREDOBJECT_API auto AreArchiveLogicalTypesEquivalent(
		const FArchiveLogicalTypeDescriptor& Left,
		const FArchiveLogicalTypeDescriptor& Right) -> bool;

	struct FArchiveFieldDescriptor
	{
		FName DeclaringType;
		FName Name;
		FArchiveLogicalTypeDescriptor LogicalType;
		uint32 ArrayDimension = 1;
		EPropertyFlags PropertyFlags = EPropertyFlags::None;
	};

	// Borrowed for OnEnterField only. Schema consumers materialize an owned descriptor.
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
	class FArchivePathScope
	{
	public:
		FArchivePathScope() = default;
		FArchivePathScope(const FArchivePathScope&) = delete;
		auto operator=(const FArchivePathScope&) -> FArchivePathScope& = delete;
		COREDOBJECT_API FArchivePathScope(FArchivePathScope&& Other) noexcept;
		COREDOBJECT_API auto operator=(FArchivePathScope&& Other) noexcept -> FArchivePathScope&;
		COREDOBJECT_API ~FArchivePathScope();
	private:
		explicit FArchivePathScope(FObjectArchive* InArchive) : Archive(InArchive) {}
		FObjectArchive* Archive = nullptr;
		friend class FObjectArchive;
	};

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

	class FArchiveFieldScope
	{
	public:
		FArchiveFieldScope() = default;
		FArchiveFieldScope(const FArchiveFieldScope&) = delete;
		auto operator=(const FArchiveFieldScope&) -> FArchiveFieldScope& = delete;
		COREDOBJECT_API FArchiveFieldScope(FArchiveFieldScope&& Other) noexcept;
		COREDOBJECT_API auto operator=(FArchiveFieldScope&& Other) noexcept -> FArchiveFieldScope&;
		COREDOBJECT_API ~FArchiveFieldScope();
	private:
		explicit FArchiveFieldScope(FObjectArchive* InArchive) : Archive(InArchive) {}
		FObjectArchive* Archive = nullptr;
		friend class FObjectArchive;
	};

	// Adds reflected fields and object-reference semantics over the Core byte Archive.
	class FObjectArchive : public FArchive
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
		COREDOBJECT_API auto EnterField(FProperty& Property, FName FallbackOwner = {}) -> FArchiveFieldScope;
		COREDOBJECT_API auto EnterField(const FArchiveFieldDescriptor& Field) -> FArchiveFieldScope;
		COREDOBJECT_API auto EnterFixedArrayElement(uint64 Index) -> FArchivePathScope;
		COREDOBJECT_API auto EnterArrayElement(uint64 Index) -> FArchivePathScope;
		COREDOBJECT_API auto EnterMapKey(uint64 Index) -> FArchivePathScope;
		COREDOBJECT_API auto EnterMapValue(uint64 Index) -> FArchivePathScope;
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
		// Call from OnEnterObject when replay verifies every field against an already checked schema.
		auto ReplayValidatedFieldSchema() -> void { ObjectScopes.back().bCheckFields = false; }
		virtual COREDOBJECT_API auto OnEnterObject(DObject& Object) -> void;
		virtual COREDOBJECT_API auto OnLeaveObject() -> void;
		virtual COREDOBJECT_API auto OnEnterField(const FArchiveFieldView& Field) -> void;
		virtual COREDOBJECT_API auto OnLeaveField() -> void;
		virtual COREDOBJECT_API auto OnEnterFixedArrayElement(uint64 Index) -> void;
		virtual COREDOBJECT_API auto OnEnterArrayElement(uint64 Index) -> void;
		virtual COREDOBJECT_API auto OnEnterMapKey(uint64 Index) -> void;
		virtual COREDOBJECT_API auto OnEnterMapValue(uint64 Index) -> void;
		virtual COREDOBJECT_API auto OnCanonicalMapKey(
			uint64 Index, FByteView Token) -> void;
		virtual COREDOBJECT_API auto OnLeavePath() -> void;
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
		struct FObjectScopeState
		{
			size_t PreviousChainBase = 0;
			size_t PreviousOpenFields = 0;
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
		auto EnterFieldView(const FArchiveFieldView& Field) -> FArchiveFieldScope;
		auto PopPropertySegment() -> void;
		COREDOBJECT_API auto CloseObjectScope() -> void;
		COREDOBJECT_API auto CloseFieldScope() -> void;
		COREDOBJECT_API auto ClosePathScope() -> void;
		std::vector<FObjectScopeState> ObjectScopes;
		size_t OpenFieldScopes = 0;
		FArchiveSerializedPropertyChain PropertyChain;
		std::unique_ptr<FOverriddenPropertyRestoreContext> OverrideRestoration;

		friend class FArchiveObjectScope;
		friend class FArchiveFieldScope;
		friend class FArchivePathScope;
	};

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

	COREDOBJECT_API auto RequireObjectArchive(FArchive& Ar) -> FObjectArchive*;
	COREDOBJECT_API auto EnterArchiveObject(FArchive& Ar, DObject& Object) -> FArchiveObjectScope;
	COREDOBJECT_API auto EnterArchiveField(
		FArchive& Ar, const FArchiveFieldDescriptor& Field) -> FArchiveFieldScope;
	COREDOBJECT_API auto EnterArchiveFixedArrayElement(FArchive& Ar, uint64 Index) -> FArchivePathScope;
	COREDOBJECT_API auto EnterArchiveArrayElement(FArchive& Ar, uint64 Index) -> FArchivePathScope;
	COREDOBJECT_API auto EnterArchiveMapKey(FArchive& Ar, uint64 Index) -> FArchivePathScope;
	COREDOBJECT_API auto EnterArchiveMapValue(FArchive& Ar, uint64 Index) -> FArchivePathScope;
	COREDOBJECT_API auto NotifyArchiveCanonicalMapKey(
		FArchive& Ar, uint64 Index, FByteView Token) -> void;
	COREDOBJECT_API auto MarkArchiveBaseReflectedFieldsSerialized(FArchive& Ar) -> void;
	COREDOBJECT_API auto NotifyArchiveReflectedPropertyValue(
		FArchive& Ar, FProperty& Property, const void* Container, uint32 ArrayIndex) -> void;
	COREDOBJECT_API auto SerializeArchiveObjectReference(FArchive& Ar, DObject*& Value) -> void;
	COREDOBJECT_API auto SerializeArchiveSoftObjectValue(FArchive& Ar, FSoftObjectPath& Value) -> void;
	COREDOBJECT_API auto SerializeArchiveWeakObjectReference(FArchive& Ar, FWeakObjectPtr& Value) -> void;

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
	COREDOBJECT_API auto SerializeDObjectProperties(FArchive& Ar, DObject& Object) -> void;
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
