#include "DObject/Internal/ObjectLoading.h"

#include "CoreGlobals.h"
#include "DObject/DObjectArray.h"
#include "DObject/Class.h"
#include "DObject/DObjectGlobals.h"
#include "DObject/ObjectLifecycle.h"
#include "DObject/Package.h"
#include "DObject/SoftObjectPathServices.h"
#include "Threading/RunnableThread.h"

namespace Durin
{
	namespace
	{
		std::mutex ClaimMutex;
		std::unordered_set<FPackagePath> Claimed;
		thread_local const FLoadingObjectEvent* CurrentEvent = nullptr;

		// Admission and completion only. No mutex spans a callback, queue wait,
		// registry access or pin operation. A queued event is never a GC reader.
		std::mutex AccessMutex;
		std::condition_variable Quiescent;
		uint32 Active = 0;
		uint32 Suspensions = 0;
		bool bClosed = true;
		std::thread::id Owner;
	}

	auto Private::InitializeLoadingAccess() -> void
	{
		Owner = std::this_thread::get_id();
		bClosed = false;
	}

	auto Private::IsObjectOwnerThread() -> bool
	{
		if (GIsGameThreadIdInitialized) return IsInGameThread();
		return Owner == std::thread::id{} || Owner == std::this_thread::get_id();
	}

	auto Private::SuspendLoadingAccess(bool bWait) -> bool
	{
		require(IsObjectOwnerThread());
		std::unique_lock Lock(AccessMutex);
		if (!bWait && Active) return false;
		++Suspensions;
		Quiescent.wait(Lock, [] { return Active == 0; });
		return true;
	}

	auto Private::ResumeLoadingAccess() -> void
	{
		std::lock_guard Lock(AccessMutex);
		require(Suspensions);
		--Suspensions;
	}

	auto Private::ShutdownLoadingAccess() -> void
	{
		require(IsObjectOwnerThread());
		std::unique_lock Lock(AccessMutex);
		bClosed = true;
		Quiescent.wait(Lock, [] { return Active == 0; });
	}

	FLoadingObjectEvent::FLoadingObjectEvent(ELoadingOperation Operation,
		DClass* Type, DObject* Target)
		: Operation(Operation), Type(Type), Target(Target)
	{
	}

	FLoadingObjectEvent::~FLoadingObjectEvent()
	{
		require(Private::IsObjectOwnerThread() && State.load() != EState::Running);
	}

	auto FLoadingObjectEvent::Allows(ELoadingOperation Operation, DClass* Type, const DObject* Target) -> bool
	{
		return CurrentEvent && CurrentEvent->Operation == Operation && CurrentEvent->Type == Type
			&& CurrentEvent->Target.Get() == Target;
	}

	auto FLoadingObjectEvent::TryRunOnTarget(const std::function<void(DObject&)>& Callback) -> bool
	{
		if (Operation == ELoadingOperation::Construct || !Callback) return false;
		return TryRun([&] { Callback(*Target); });
	}

	auto FLoadingObjectEvent::TryRun(const std::function<void()>& Work) -> bool
	{
		if (!Work || CurrentEvent || Private::IsObjectOwnerThread()) return false;
		{
			std::lock_guard Lock(AccessMutex);
			if (bClosed || Suspensions || IsIncrementalReachabilityAnalysisPending() || State.load() != EState::Ready) return false;
			State.store(EState::Running);
			++Active;
		}
		CurrentEvent = this;
		struct FRelease
		{
			FLoadingObjectEvent& Event;
			~FRelease()
			{
				CurrentEvent = nullptr;
				std::lock_guard Lock(AccessMutex);
				Event.State.store(EState::Finished);
				if (--Active == 0) Quiescent.notify_all();
			}
		} Release{*this};
		Work();
		return true;
	}

	auto FPackageLoadScope::TryIssue(ELoadingOperation Operation,
		DClass* Type, DObject* Target) -> std::unique_ptr<FLoadingObjectEvent>
	{
		EClassFlags Capability;
		switch (Operation)
		{
		case ELoadingOperation::Construct: Capability = EClassFlags::AsyncConstruct; break;
		case ELoadingOperation::Restore: Capability = EClassFlags::AsyncRestore; break;
		case ELoadingOperation::Validate: Capability = EClassFlags::AsyncValidate; break;
		case ELoadingOperation::PostLoad: Capability = EClassFlags::AsyncPostLoad; break;
		default: return {};
		}
		if (!Private::IsObjectOwnerThread() || !Type || !Type->HasAnyClassFlags(Capability)
			|| IsGarbageCollecting() || IsIncrementalReachabilityAnalysisPending() || IsIncrementalPurgePending()
			|| !IsValid(Target) || Target->IsTemplateObject()) return {};
		auto* Package = Target->GetPackage();
		if (!Package || Package != Root.Get() || !Package->IsGraphPrivate() || GetExistingObjects()) return {};
		if (Operation == ELoadingOperation::Construct)
		{
			if (!CanConstructObjectOfClass(Type, DObject::StaticClass())) return {};
		}
		else if (Target->GetClass() != Type) return {};
		if (Operation == ELoadingOperation::Validate || Operation == ELoadingOperation::PostLoad)
		{
			if (!Target->IsReadyForAsyncPostLoad()) return {};
			// A fresh graph's non-package Outers have pending callbacks too.
			for (auto* Outer = Target->GetOuter(); Outer != Package; Outer = Outer->GetOuter())
				if (!IsValid(Outer) || !Outer->GetClass()->HasAnyClassFlags(Capability)
					|| !Outer->IsReadyForAsyncPostLoad()) return {};
		}
		return std::unique_ptr<FLoadingObjectEvent>(new FLoadingObjectEvent(Operation, Type, Target));
	}

	auto FPackageLoadScope::IsClaimed(const FPackagePath& Path) -> bool
	{
		std::lock_guard Lock(ClaimMutex);
		return Claimed.contains(Path);
	}

	auto FPackageLoadScope::IsIdle() -> bool
	{
		std::lock_guard Lock(ClaimMutex);
		return Claimed.empty();
	}

	auto FPackageLoadScope::Reserve(const FPackagePath& Path, DPackage* Existing) -> DPackage*
	{
		if (!Private::IsObjectOwnerThread() || Claim.IsValid() || !Path.IsValid()
			|| FindPackage(Path.GetView()) != Existing) return nullptr;
		{
			std::lock_guard Lock(ClaimMutex);
			if (!Claimed.insert(Path).second) return nullptr;
			Claim = Path;
		}
		auto* Package = Existing;
		if (!Package)
		{
			if (!GDObjectArray.IsObjectNameAvailable(nullptr, FName(Path.GetView()))) return nullptr;
			Package = NewObject<DPackage>(nullptr, FName(Path.GetView()));
			Package->bGraphPrivate = true;
			Package->InitializeAssetPackage(Path);
		}
		else
		{
			if (!IsValid(Package) || !Package->IsAssetPackage() || Package->IsFullyLoaded()) return nullptr;
			for (auto* Object : GDObjectArray.GetObjectHierarchy(Package, EObjectQueryScope::IncludeUnpublished))
			{
				ExistingObjects.insert(Object);
				if (Object != Package) ExistingPins.emplace_back(Object);
			}
			Package->bGraphPrivate = true;
			Private::InvalidateSoftObjectCaches();
		}
		Root.Reset(Package);
		return Package;
	}

	auto FPackageLoadScope::Publish() -> void
	{
		require(Private::IsObjectOwnerThread() && Root);
		Root->bGraphPrivate = false;
		Private::InvalidateSoftObjectCaches();
	}

	FPackageLoadScope::~FPackageLoadScope()
	{
		if (!Claim.IsValid()) return;
		require(Private::IsObjectOwnerThread());
		if (Root && Root->IsGraphPrivate())
		{
			if (GetExistingObjects())
			{
				for (auto* Object : GDObjectArray.GetObjectHierarchy(Root.Get(), EObjectQueryScope::IncludeUnpublished))
					if (!Object->IsGarbage() && !ExistingObjects.contains(Object))
						MarkObjectHierarchyAsGarbage(Object);
				Root->bGraphPrivate = false;
				Private::InvalidateSoftObjectCaches();
			}
			else
			{
				MarkObjectHierarchyAsGarbage(Root.Get());
				Root->RetireGarbageRegistration();
			}
		}
		std::lock_guard Lock(ClaimMutex);
		Claimed.erase(Claim);
	}
}
