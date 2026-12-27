#pragma once

#include "CoreMinimal.h"
#include "CoreDObjectAPI.h"
#include "DObject/AssetPath.h"
#include "DObject/StrongObjectPtr.h"

namespace Durin
{
	class DClass;
	class DPackage;
	class FPackageLoadBatch;

	enum class ELoadingOperation : uint8 { Construct, Restore, Validate, PostLoad };

	// A single, owner-issued borrow. The owner keeps the batch alive, joins
	// the worker, then destroys the event before publication or rollback.
	class FLoadingObjectEvent
	{
	public:
		COREDOBJECT_API ~FLoadingObjectEvent();
		FLoadingObjectEvent(const FLoadingObjectEvent&) = delete;
		auto operator=(const FLoadingObjectEvent&) -> FLoadingObjectEvent& = delete;
		COREDOBJECT_API auto TryConstruct(FName Name, EObjectFlags Flags) -> bool;
		COREDOBJECT_API auto RegisterConstructed() -> TStrongObjectPtr<DObject>;
		COREDOBJECT_API auto TryRunOnTarget(const std::function<void(DObject&)>& Callback) -> bool;
		COREDOBJECT_API static auto Allows(ELoadingOperation Operation, DClass* Type,
			const DObject* Target) -> bool;

	private:
		friend class FPackageLoadBatch;
		auto TryRun(const std::function<void()>& Work) -> bool;
		std::unique_ptr<DObject> Constructed;
		FLoadingObjectEvent(FPackageLoadBatch& Batch, ELoadingOperation Operation, DClass* Type, DObject* Target);
		FPackageLoadBatch& Batch;
		ELoadingOperation Operation;
		DClass* Type;
		TStrongObjectPtr<DObject> Target;
		enum class EState { Ready, Running, Finished };
		std::atomic<EState> State = EState::Ready;
	};

	// Claims are detached identities. Only the object owner can attach live
	// packages. A failed batch withdraws fresh roots and restores partial ones.
	class FPackageLoadBatch
	{
	public:
		FPackageLoadBatch() = default;
		FPackageLoadBatch(const FPackageLoadBatch&) = delete;
		auto operator=(const FPackageLoadBatch&) -> FPackageLoadBatch& = delete;
		COREDOBJECT_API ~FPackageLoadBatch();
		COREDOBJECT_API auto TryClaim(std::span<const FPackagePath> Paths) -> bool;
		COREDOBJECT_API static auto IsClaimed(const FPackagePath& Path) -> bool;
		COREDOBJECT_API auto SetSuspended(bool Value) -> void;
		COREDOBJECT_API static auto IsSuspended(const FPackagePath& Path) -> bool;
		COREDOBJECT_API static auto IsIdle() -> bool;
		COREDOBJECT_API auto Reserve(const FPackagePath& Path, DPackage* Existing) -> DPackage*;
		COREDOBJECT_API auto Publish() -> void;
		// Target is the private Outer for construction or the private export for other operations.
		COREDOBJECT_API auto TryIssue(ELoadingOperation Operation,
			DClass* Type, DObject* Target) -> std::unique_ptr<FLoadingObjectEvent>;

	private:
		friend class FLoadingObjectEvent;
		struct FReservation
		{
			TStrongObjectPtr<DPackage> Package;
			bool bExisting;
		};
		std::unordered_set<FPackagePath> Claims;
		std::vector<FReservation> Reservations;
		bool bBorrowed = false;
		auto ReleaseClaims() -> void;
	};

	namespace Private
	{
		COREDOBJECT_API auto IsObjectOwnerThread() -> bool;
		auto InitializeLoadingAccess() -> void;
		auto ShutdownLoadingAccess() -> void;
		auto SuspendLoadingAccess(bool bWait) -> bool;
		auto ResumeLoadingAccess() -> void;
	}
}
