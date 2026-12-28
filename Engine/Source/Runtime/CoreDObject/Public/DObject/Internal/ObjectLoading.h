#pragma once

#include "CoreMinimal.h"
#include "CoreDObjectAPI.h"
#include "DObject/AssetPath.h"
#include "DObject/StrongObjectPtr.h"

namespace Durin
{
	class DClass;
	class DPackage;
	class FPackageLoadScope;

	enum class ELoadingOperation : uint8 { Construct, Restore, Validate, PostLoad };

	// Owner-issued access pins the exact target until the worker has joined.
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
		friend class FPackageLoadScope;
		auto TryRun(const std::function<void()>& Work) -> bool;
		std::unique_ptr<DObject> Constructed;
		FLoadingObjectEvent(ELoadingOperation Operation, DClass* Type, DObject* Target);
		ELoadingOperation Operation;
		DClass* Type;
		TStrongObjectPtr<DObject> Target;
		enum class EState { Ready, Running, Finished };
		std::atomic<EState> State = EState::Ready;
	};

	// Owns one package identity and its original objects until loading finishes.
	class FPackageLoadScope
	{
	public:
		FPackageLoadScope() = default;
		FPackageLoadScope(const FPackageLoadScope&) = delete;
		auto operator=(const FPackageLoadScope&) -> FPackageLoadScope& = delete;
		COREDOBJECT_API ~FPackageLoadScope();
		COREDOBJECT_API static auto IsClaimed(const FPackagePath& Path) -> bool;
		COREDOBJECT_API static auto IsIdle() -> bool;
		COREDOBJECT_API auto Reserve(const FPackagePath& Path, DPackage* Existing) -> DPackage*;
		auto GetPackage() const -> DPackage* { return Root.Get(); }
		auto GetExistingObjects() const -> const std::unordered_set<DObject*>* { return ExistingObjects.empty() ? nullptr : &ExistingObjects; }
		COREDOBJECT_API auto Publish() -> void;
		// Target is the private Outer for construction or the private export for other operations.
		COREDOBJECT_API auto TryIssue(ELoadingOperation Operation,
			DClass* Type, DObject* Target) -> std::unique_ptr<FLoadingObjectEvent>;

	private:
		FPackagePath Claim;
		TStrongObjectPtr<DPackage> Root;
		// Resident objects survive a failed partial restore. Only new exports retire.
		std::unordered_set<DObject*> ExistingObjects;
		std::vector<TStrongObjectPtr<DObject>> ExistingPins;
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
