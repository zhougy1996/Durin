#pragma once

#include "CoreMinimal.h"
#include "Delegates/Delegate.h"

#include "CoreDObjectAPI.h"
#include "DObject/ObjectHandle.h"
#include "DObject/ObjectKey.h"
#include "DObject/ObjectLifecycle.h"
#include "DObject/PropertyDiagnostic.h"
#include "DObject/ContainerOps.h"

namespace Durin
{
	class DObject;
	class DPackage;
	class FObjectGraphReplacement;
	class FObjectReplacementMap;
	COREDOBJECT_API auto OnObjectsReinstanced() -> TMulticastDelegate<void(const FObjectReplacementMap&)>&;

	// No result reports partial publication. Stale and all preparation failures preserve live state.
	enum class EObjectReplacementError : uint8
	{
		None, InvalidGraph, IncompatibleType, UnmappedReference, Unsupported,
		MapCollision, BudgetExceeded, Stale, Busy, ParticipantRejected, AllocationFailure
	};

	enum class EObjectReplacementMapReason : uint8
	{
		None, PackageBudget, InvalidPackagePair, InvalidObject, DuplicateIdentity,
		ObjectBudget, IncompatibleType,
	};

	struct FObjectReplacementMapError
	{
		EObjectReplacementError Code = EObjectReplacementError::None;
		EObjectReplacementMapReason Reason = EObjectReplacementMapReason::None;
		size_t PackageIndex = 0;
		uint64 ActualCount = 0;
		uint64 MaximumCount = 0;
		std::string ObjectPath;
		std::string ExpectedType;
		std::string ActualType;
		auto HasError() const -> bool { return Code != EObjectReplacementError::None; }
	};

	COREDOBJECT_API auto ToString(const FObjectReplacementMapError& Error) -> std::string;

	enum class EObjectReplacementReason : uint8
	{
		None,
		DetachedUnmappedReference,
		ArrayMutableTraversal,
		ArrayTraversal,
		MapOperations,
		MapTransactionalOperations,
		MapAllocation,
		MapValueCopy,
		MapInsertion,
		MapTraversal,
		ReferenceMetadata,
		ReferenceBudget,
		ReferenceWriter,
		TemplateReference,
		ExternalUnmappedReference,
		ReferenceType,
		StructMetadata,
		NativeStructAdapter,
		ArrayReferenceMetadata,
		MapReferenceMetadata,
		ReferenceTraversal,
		ContainerCommit,
		ContainerCopy,
		ContainerComparison,
		NativeOwnerParticipant,
		AlreadyActive,
		PackageReservation,
		InvalidParticipant,
		RootedObject,
		StrongOwnerClaim,
		PrepareAllocation,
		PrepareException,
		NotPrepared,
		ObjectMembershipChanged,
		ObjectIdentityChanged,
		ObjectRootChanged,
		PackageChanged,
		ParticipantChanged,
		StrongOwnerChanged,
		ReferenceSlotsChanged,
		ContainerChanged,
		ValidationMutation,
		ValidateAllocation,
		ValidateException,
		ReplacementMap,
		ParticipantBusy,
		ParticipantUnmappedPackage,
		ParticipantRejected,
	};
	struct FObjectReplacementError
	{
		EObjectReplacementError Code = EObjectReplacementError::None;
		EObjectReplacementReason Reason = EObjectReplacementReason::None;
		std::string ObjectPath;
		std::string PropertyName;
		std::string ExpectedType;
		std::string ActualType;
		std::vector<std::string> Route;
		uint32 ArrayIndex = 0;
		uint64 ActualCount = 0;
		uint64 MaximumCount = 0;
		uint64 ExpectedCount = 0;
		uint64 ActualRevision = 0;
		uint64 ExpectedRevision = 0;
		size_t ParticipantIndex = 0;
		std::string Message;
		std::variant<std::monostate, FPropertyValueError, FObjectReplacementMapError, EContainerOpResult> Cause;
	};
	COREDOBJECT_API auto ToString(const FObjectReplacementError& Error) -> std::string;

	// Current stays registered until Prepared and every reference plan can commit together.
	// A null Current denotes a new package; its reserved path remains invisible until commit.
	struct FObjectReplacementPackagePair
	{
		DPackage* Current = nullptr;
		DPackage* Prepared = nullptr;
	};

	struct FObjectReplacementBudget
	{
		uint64 MaximumPackages = 16;
		uint64 MaximumObjects = 65536;
		uint64 MaximumReferenceSlots = 1048576;
	};

	// Maps package-relative Outer/name identity; a null replacement denotes a removed object.
	class FObjectReplacementMap
	{
	public:
		struct FEntry
		{
			DObject* Previous = nullptr;
			DObject* Replacement = nullptr;
			FObjectKey PreviousIdentity, ReplacementIdentity;
		};
		COREDOBJECT_API auto Build(std::span<const FObjectReplacementPackagePair> Packages,
			const FObjectReplacementBudget& Budget = {}) -> std::expected<void, FObjectReplacementMapError>;
		// Explicit native reinstancing, without package discovery or publication.
		// Callers keep both graphs alive and coordinate all other reference owners.
		COREDOBJECT_API auto BuildFromObjects(std::span<const FEntry> Objects,
			const FObjectReplacementBudget& Budget = {}) -> std::expected<void, FObjectReplacementMapError>;
		COREDOBJECT_API auto Find(DObject* Previous) const -> const FEntry*;
		COREDOBJECT_API auto ValidateIdentities() const -> bool;
		// Exact-generation mapping only. Expired weak handles stay expired; removed
		// weak targets clear, while expired/removed hard targets reject preparation.
		COREDOBJECT_API auto RemapObjectKey(FObjectKey Key, bool bWeak = false) const
			-> std::expected<FObjectKey, FObjectReplacementError>;
		auto GetEntries() const -> std::span<const FEntry> { return Entries; }
		auto GetPreparedObjects() const -> std::span<DObject* const> { return PreparedObjects; }

	private:
		std::vector<FEntry> Entries;
		std::unordered_map<DObject*, size_t> Indices;
		std::vector<DObject*> PreparedObjects;
	};

	class FReinstancingReferenceCollector final : public FReferenceCollector
	{
	public:
		explicit FReinstancingReferenceCollector(const FObjectReplacementMap& InMap) : Map(InMap) {}
		auto AddReferencedObject(DObject*& Object) -> void override
		{
			if (const auto* Entry = Map.Find(Object); Entry && Entry->Replacement) Object = Entry->Replacement;
		}
	private:
		const FObjectReplacementMap& Map;
	};

	// Native owners must retain their storage/module for the operation's lifetime.
	// Prepare may fail. Validate is observational. Commit/Abort cannot allocate,
	// broadcast, reenter replacement/GC, throw, or invoke fallible resource work.
	class IObjectReplacementParticipant
	{
	public:
		virtual ~IObjectReplacementParticipant() = default;
		virtual auto Prepare(const FObjectReplacementMap& Map) -> std::expected<void, FObjectReplacementError> = 0;
		virtual auto Validate() const -> bool = 0;
		virtual auto CoversNativeReferences(const DObject& Owner) const -> bool = 0;
		// Counts exact old-generation FStrongObjectPtr owners rebound by this participant.
		virtual auto GetStrongReferenceCount(const DObject& Object) const -> uint32 = 0;
		virtual auto Commit() noexcept -> void = 0;
		// Runs once after every participant has committed, while both generations are pinned.
		virtual auto PostCommit() noexcept -> void {}
		virtual auto Abort() noexcept -> void = 0;
		virtual auto CanRetire() const -> bool = 0;
	};

	// Owns detached container storage; GC enumeration is never a write API.
	class FObjectReferenceReplacementPlan
	{
	public:
		COREDOBJECT_API FObjectReferenceReplacementPlan();
		COREDOBJECT_API ~FObjectReferenceReplacementPlan();
		FObjectReferenceReplacementPlan(const FObjectReferenceReplacementPlan&) = delete;
		auto operator=(const FObjectReferenceReplacementPlan&) -> FObjectReferenceReplacementPlan& = delete;

	private:
		struct FImpl;
		std::unique_ptr<FImpl> Impl;
		friend class FObjectGraphReplacement;
	};

	// GameThread-only, single-operation memory publication. Prepare takes ownership of
	// candidate graphs only on success. Abort retires accepted candidates through GC.
	// After TryCommit succeeds, retain this owner until Retire succeeds; destruction
	// before runtime participants acknowledge retirement is a contract violation.
	class FObjectGraphReplacement
	{
	public:
		COREDOBJECT_API FObjectGraphReplacement();
		COREDOBJECT_API ~FObjectGraphReplacement();
		FObjectGraphReplacement(const FObjectGraphReplacement&) = delete;
		auto operator=(const FObjectGraphReplacement&) -> FObjectGraphReplacement& = delete;
		// Owner-thread observation for callers waiting to retry Prepare.
		COREDOBJECT_API static auto IsActive() -> bool;
		COREDOBJECT_API auto Prepare(std::span<const FObjectReplacementPackagePair> Packages,
			std::span<const std::shared_ptr<IObjectReplacementParticipant>> Participants = {},
			const FObjectReplacementBudget& Budget = {}) -> std::expected<void, FObjectReplacementError>;
		// Revalidates and consumes the prepared writes without yielding to an observer.
		COREDOBJECT_API auto TryCommit() -> std::expected<void, FObjectReplacementError>;
		COREDOBJECT_API auto Abort() noexcept -> void;
		// False means a participant or new external strong reference still retains the old graph.
		COREDOBJECT_API auto Retire() -> bool;
		COREDOBJECT_API auto GetMap() const -> const FObjectReplacementMap&;

	private:
		struct FImpl;
		std::unique_ptr<FImpl> Impl;
		auto CommitPrepared() noexcept -> void;
	};
}
