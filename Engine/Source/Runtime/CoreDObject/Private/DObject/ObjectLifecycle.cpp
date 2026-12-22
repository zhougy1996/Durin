#include "DObject/ObjectLifecycle.h"

#include "DObject/Class.h"
#include "DObject/DObjectArray.h"
#include "DObject/DObjectGlobals.h"
#include "DObject/DurinPropertyTypes.h"
#include "DObject/Function.h"
#include "DObject/Internal/GarbageCollection.h"
#include "DObject/Object.h"
#include "DObject/ObjectDelegates.h"
#include "DObject/Package.h"
#include "DObject/StrongObjectPtr.h"
#include "CoreGlobals.h"
#include "Misc/Time.h"
#include "Templates/GuardValue.h"
#include "Threading/RunnableThread.h"
#include "GCReferenceSchema.h"
#include "ObjectDestruction.h"

namespace Durin
{
    namespace
    {
        struct FPurgeObserver { std::function<void(DObject&)> Callback; bool Active = true; };
        auto PurgeObservers() -> std::map<uint64, std::shared_ptr<FPurgeObserver>>&
        { static std::map<uint64, std::shared_ptr<FPurgeObserver>> Values; return Values; }
        uint64 NextPurgeObserver = 1;
    }
    FObjectReferencePurgeRegistration::FObjectReferencePurgeRegistration(std::function<void(DObject&)> Callback)
        : Identity(NextPurgeObserver++)
    {
        CheckGameThread(); require(Callback);
        PurgeObservers().emplace(Identity, std::make_shared<FPurgeObserver>(FPurgeObserver{std::move(Callback)}));
    }
    FObjectReferencePurgeRegistration::~FObjectReferencePurgeRegistration()
    {
        CheckGameThread(); auto It = PurgeObservers().find(Identity);
        if (It != PurgeObservers().end()) { It->second->Active = false; PurgeObservers().erase(It); }
    }
    auto NotifyObjectReferencesInvalidated(DObject& Object) -> void
    {
        CheckGameThread(); const auto Snapshot = PurgeObservers();
        for (const auto& [Id, Observer] : Snapshot) if (Observer->Active) Observer->Callback(Object);
    }

	namespace
	{
		FGarbageCollectionStats GLastGarbageCollectionStats;
		bool GIsGarbageCollecting = false;
		std::optional<bool> GCollectionRequest;
		std::deque<DObject*> GPendingPurge;
		std::deque<DObject*> GPendingDelete;

		// Keeps the collector single-entry while object lifecycle callbacks run.
		class FGarbageCollectionScope
		{
		public:
			FGarbageCollectionScope()
			{
				requiref(!GIsGarbageCollecting, "Garbage collection cannot be entered recursively.");
				GIsGarbageCollecting = true;
			}

			~FGarbageCollectionScope()
			{
				GIsGarbageCollecting = false;
			}
		};

		auto CheckObjectThread() -> void
		{
			if (GIsGameThreadIdInitialized) CheckGameThread();
		}

		auto IsPermanentObject(DObject* Object) -> bool
		{
			if (!Object) return true;
			if (EnumHasAnyFlags(Object->GetObjectFlags(), EObjectFlags::Intrinsic)) return true;
			DClass* ObjectClass = Object->GetClass();
			return ObjectClass && DType::StaticClass() && Object->IsA(DType::StaticClass());
		}

		auto MarkGarbageInternal(DObject* Object, bool bAllowTemplate = false) -> void
		{
			if (!Object || !GDObjectArray.Contains(Object) || IsPermanentObject(Object) || Object->IsGarbage()
				|| (Object->IsTemplateObject() && !bAllowTemplate)) return;
			requiref(!Object->HasAnyInternalFlags(EObjectInternalFlags::RootSet), "RemoveFromRoot before marking garbage.");
			Object->SetInternalFlags(EObjectInternalFlags::Garbage);
			if (auto* Package = Cast<DPackage>(Object->GetOuter()); Package && std::ranges::contains(Package->GetTopLevelAssets(), Object))
			{
				Object->SetInternalFlags(EObjectInternalFlags::WasRegisteredTopLevelAsset);
				Package->UnregisterTopLevelAsset(Object);
			}
			if (const auto* Package = Cast<DPackage>(Object); Package && Package->IsAssetPackage() && !Package->IsGraphPrivate())
				OnAssetPackagesChanged().Broadcast(&Package->GetPackagePathIdentity());
			GDObjectArray.NotifyObjectMarkedGarbage();
			NotifyObjectReferencesInvalidated(*Object);
		}

		auto GatherDestroyOrder(std::span<DObject* const> Candidates) -> std::vector<DObject*>
		{
			struct FStackEntry
			{
				DObject* Object;
				bool bExpanded;
			};

			std::vector<DObject*> Order;
			std::vector<FStackEntry> Stack;
			// Sweep selected registered, non-permanent objects. No callbacks or
			// physical removals intervene while ordering this snapshot.
			std::unordered_set<DObject*> Remaining(Candidates.begin(), Candidates.end());
			Stack.reserve(Candidates.size());
			for (DObject* Candidate : Candidates) Stack.push_back({Candidate, false});

			while (!Stack.empty())
			{
				const FStackEntry Entry = Stack.back();
				Stack.pop_back();
				DObject* Object = Entry.Object;
				if (Entry.bExpanded)
				{
					Order.push_back(Object);
					continue;
				}
				if (!Remaining.erase(Object)) continue;

				Stack.push_back({Object, true});
				for (DObject* Inner : GDObjectArray.GetObjectsWithOuter(Object, EObjectQueryScope::IncludeUnpublished, true))
				{
					if (Remaining.contains(Inner)) Stack.push_back({Inner, false});
				}
			}
			return Order;
		}

		// Physical destruction is deliberately narrower than a public destruction
		// request: GC must complete every lifecycle phase before reaching this point.
		auto DestroyObject(DObject* Object) -> void
		{
			check(Object);
			check(GDObjectArray.Contains(Object));
			check(Object->HasAnyInternalFlags(EObjectInternalFlags::BeginDestroyed));
			check(Object->HasAnyInternalFlags(EObjectInternalFlags::FinishDestroyed));

			// A forcibly garbage Outer may still have a reachable child. Removing the
			// Outer detaches such children instead of treating hierarchy as ownership.
			for (DObject* Child : GDObjectArray.GetObjectsWithOuter(Object, EObjectQueryScope::IncludeUnpublished, true))
			{
				auto* Destination = GetTransientPackage();
				const FName Name = GDObjectArray.IsObjectNameAvailable(Destination, Child->GetFName(), Child)
					? Child->GetFName() : MakeUniqueObjectName(Destination, Child->GetClass());
				require(Child->LowLevelRename(Name, Destination));
			}
			GDObjectArray.DeleteObject(Object);
		}

		class FMarkReferenceCollector;
		FMarkReferenceCollector* ActiveMarker = nullptr;

		class FMarkReferenceCollector : public FReferenceCollector
		{
		public:
			auto AllowEliminatingReferences(bool bAllow) -> void override { bAllowElimination = bAllow; }
			auto AddReferencedObject(DObject*& Object) -> void override
			{
				if (!Object) return;
				if (bAllowElimination && Object->IsGarbage())
				{
					Object = nullptr;
					bEliminated = true;
				}
				else Enqueue(Object, true);
			}

			auto Enqueue(DObject* Object, bool bIncludeGarbage = false) -> void
			{
				if (!Object || !GDObjectArray.Contains(Object) || (!bIncludeGarbage && Object->IsGarbage())
					|| Object->HasAnyInternalFlags(EObjectInternalFlags::Reachable)) return;
				Object->SetInternalFlags(EObjectInternalFlags::Reachable);
				Pending.push_back(Object);
			}

			auto SeedRoots(EObjectFlags KeepFlags) -> void
			{
				const auto Objects = GDObjectArray.GetAll(EObjectQueryScope::IncludeUnpublished);
				for (DObject* Object : Objects)
				{
					if (GDObjectArray.ClearReachableAndGetStrongReferenceCount(Object)) Enqueue(Object, true);
				}

				// Only native pins retain marked Outers. Expand after all old marks are clear
				// and before ordinary roots enter the same deduplicated worklist.
				for (size_t Index = 0; Index < Pending.size(); ++Index)
					Enqueue(Pending[Index]->GetOuter(), true);

				Private::AddFunctionParameterReferences(*this);
				for (DObject* Object : Objects)
				{
					if (Object->HasAnyInternalFlags(EObjectInternalFlags::RootSet)
						|| Object->HasAnyObjectFlags(KeepFlags) || IsPermanentObject(Object))
						Enqueue(Object);
				}
			}

			auto Drain() -> uint64
			{
				uint64 MarkedCount = 0;
				std::vector<DObject*> ChangedOwners;
				{
					TGuardValue TraceScope(ActiveMarker, this);
					while (!Pending.empty())
					{
						DObject* Object = Pending.back();
						Pending.pop_back();
						++MarkedCount;
						// Outer is a one-way lifetime reference: a reachable child keeps its
						// hierarchy alive, but the hierarchy never owns or keeps children alive.
						Enqueue(Object->GetOuter());
						bEliminated = false;
						Object->AddReferencedObjects(*this);
						if (bEliminated) ChangedOwners.push_back(Object);
					}
				}
				if (!ChangedOwners.empty()) OnObjectReferencesEliminated().Broadcast(ChangedOwners);
				return MarkedCount;
			}

		private:
			bool bAllowElimination = true;
			bool bEliminated = false;
			std::vector<DObject*> Pending;
		};
	}

	auto Private::CanAcquireStrongReference(const DObject* Object) -> bool
	{
		// Raw pointers and object flags are game-thread only. Workers copy an
		// existing owner, so their increments can never create a new root.
		return (!GIsGameThreadIdInitialized || IsInGameThread()) && !FDObjectArray::IsExitPurge()
			&& (!GIsGarbageCollecting || ActiveMarker) && IsValid(Object)
			&& !GDObjectArray.IsReconstructingObject(Object);
	}

	auto DObject::AddRef() const -> void
	{
		require(!FDObjectArray::IsExitPurge());
		if (GDObjectArray.GetSlotChecked(this).AddRef() != 1) return;

		require(Private::CanAcquireStrongReference(this));
		// The initial snapshot has already been seeded. Trace the new root and
		// its full Outer chain before the worklist can close.
		if (ActiveMarker)
			for (auto* Current = const_cast<DObject*>(this); Current; Current = Current->GetOuter())
				ActiveMarker->Enqueue(Current, true);
	}

	auto AddToRoot(DObject* Object) -> void
	{
		CheckObjectThread();
		if (!IsValid(Object) || Object->IsTemplateObject()) return;
		Object->SetInternalFlags(EObjectInternalFlags::RootSet);
	}

	auto RemoveFromRoot(DObject* Object) -> void
	{
		CheckObjectThread();
		if (!GDObjectArray.Contains(Object)) return;
		Object->ClearInternalFlags(EObjectInternalFlags::RootSet);
	}

	auto IsValid(const DObject* Object) -> bool
	{
		return Object && GDObjectArray.Contains(Object) && !Object->IsPendingKill();
	}

	auto MarkAsGarbage(DObject* Object) -> void
	{
		CheckObjectThread();
		MarkGarbageInternal(Object);
	}

	auto DObject::MarkAsGarbage() -> void { Durin::MarkAsGarbage(this); }

	auto DObject::ClearGarbage() -> void
	{
		CheckObjectThread();
		if (!IsGarbage() || IsGarbageCollecting() || IsTemplateObject()
			|| HasAnyInternalFlags(EObjectInternalFlags::BeginDestroyed | EObjectInternalFlags::FinishDestroyed)) return;
		DPackage* RestoredPackage = nullptr;
		if (HasAnyInternalFlags(EObjectInternalFlags::WasRegisteredTopLevelAsset))
		{
			RestoredPackage = Cast<DPackage>(GetOuter());
			if (!RestoredPackage || !RestoredPackage->RegisterTopLevelAsset(this, false)) return;
		}
		ClearInternalFlags(EObjectInternalFlags::Garbage | EObjectInternalFlags::WasRegisteredTopLevelAsset);
		check(GDObjectArray.GarbageObjectCount > 0);
		--GDObjectArray.GarbageObjectCount;
		if (RestoredPackage && !RestoredPackage->IsGraphPrivate())
			OnAssetPackagesChanged().Broadcast(&RestoredPackage->GetPackagePathIdentity());
		if (const auto* Package = Cast<DPackage>(this); Package && Package->IsAssetPackage() && !Package->IsGraphPrivate())
			OnAssetPackagesChanged().Broadcast(&Package->GetPackagePathIdentity());
	}

	auto MarkObjectHierarchyAsGarbage(DObject* RootObject) -> void
	{
		CheckObjectThread();
		if (!RootObject || !GDObjectArray.Contains(RootObject) || RootObject->IsTemplateObject()) return;

		// Marking changes flags/counters only, so the Outer index remains stable.
		// Follow its sibling back-pointers instead of allocating rollback storage or
		// recursing on a potentially deep partially constructed hierarchy.
		DObject* Current = RootObject;
		for (;;)
		{
			MarkGarbageInternal(Current);
			const auto Children = GDObjectArray.OuterToObjects.find(Current);
			if (Children != GDObjectArray.OuterToObjects.end() && !Children->second.empty())
			{
				Current = Children->second.front();
				continue;
			}
			while (Current != RootObject)
			{
				const auto NextIndex = static_cast<size_t>(GDObjectArray.GetSlotChecked(Current).OuterIndex) + 1;
				Current = Current->GetOuter();
				const auto& Siblings = GDObjectArray.OuterToObjects.find(Current)->second;
				if (NextIndex < Siblings.size())
				{
					Current = Siblings[NextIndex];
					break;
				}
			}
			if (Current == RootObject) break;
		}
	}

	namespace Private
	{
		auto ReleaseDStructDefaultOwnership(DStruct* Struct) -> void
		{
			if (Struct) Struct->DestroyDefaultStorage(Struct->ReleaseDefaultValue());
		}

		auto ReleaseClassDefaultObjectOwnership(DClass* Class) -> DObject*
		{
			return Class ? Class->ReleaseDefaultObjectOwnership() : nullptr;
		}

		auto MarkTemplateObjectHierarchyAsGarbage(DObject* RootObject) -> void
		{
			CheckObjectThread();
			if (!RootObject || !GDObjectArray.Contains(RootObject) || !RootObject->IsTemplateObject()) return;

			for (auto* Object : GDObjectArray.GetObjectHierarchy(RootObject, EObjectQueryScope::IncludeUnpublished, true))
				MarkGarbageInternal(Object, true);
		}
	}

	namespace
	{
		template<typename Predicate>
		auto ReleaseMatchingClassDefaultObjects(Predicate&& Matches) -> bool
		{
			std::vector<DClass*> Classes;
			for (auto* Class : GDObjectArray.GetObjectsOfClass<DClass>(EObjectQueryScope::IncludeUnpublished))
				if (Matches(Class)) Classes.push_back(Class);
			auto Depth = [](const DClass* Class) {
				uint32 Result = 0;
				for (; Class; Class = Class->GetSuperClass()) ++Result;
				return Result;
			};
			std::ranges::sort(Classes, [&](const DClass* Left, const DClass* Right) {
				const uint32 LeftDepth = Depth(Left);
				const uint32 RightDepth = Depth(Right);
				if (LeftDepth != RightDepth) return LeftDepth > RightDepth;
				return Left->GetQualifiedName().ToString() > Right->GetQualifiedName().ToString();
			});

			bool bReleased = false;
			for (DClass* Class : Classes)
			{
				if (DObject* Object = Private::ReleaseClassDefaultObjectOwnership(Class))
				{
					bReleased = true;
					Private::MarkTemplateObjectHierarchyAsGarbage(Object);
				}
			}
			return bReleased;
		}
	}

	auto ReleaseClassDefaultObjects() -> void
	{
		CheckObjectThread();
		(void)ReleaseMatchingClassDefaultObjects([](const DClass*) { return true; });
	}

	void Private::ReleaseClassDefaultObjectForTests(DClass* Class)
	{
		CheckObjectThread();
		if (DObject* Object = Private::ReleaseClassDefaultObjectOwnership(Class))
		{
			Private::MarkTemplateObjectHierarchyAsGarbage(Object);
		}
	}

	auto ReleaseClassDefaultObjectsForModule(FName ModuleName) -> bool
	{
		CheckObjectThread();
		const std::string ModulePackagePath = std::format("/Cpp/{}", ModuleName);
		const auto IsModuleClass = [&](const DClass* Class) {
			const auto* Package = Class->GetPackage();
			return Package && Package->GetPackagePath() == ModulePackagePath;
		};
		const auto HasModuleTemplates = [&] {
			for (auto* Class : GDObjectArray.GetObjectsOfClass<DClass>(EObjectQueryScope::IncludeUnpublished))
				if (IsModuleClass(Class) && std::ranges::any_of(
					GDObjectArray.GetObjectHierarchy(Class, EObjectQueryScope::IncludeUnpublished, true),
					&DObject::IsTemplateObject)) return true;
			return false;
		};
		if (!ReleaseMatchingClassDefaultObjects(IsModuleClass) && !HasModuleTemplates()) return true;

		if (IsIncrementalPurgePending()) IncrementalPurgeGarbage();
		if (!IsIncrementalPurgePending()) CollectGarbage(EObjectFlags::Standalone, false);
		return !HasModuleTemplates();
	}

	namespace
	{
		template<typename Predicate>
		auto ReleaseMatchingDStructDefaults(Predicate&& Matches) -> void
		{
			std::vector<DStruct*> Structs;
			for (auto* Struct : GDObjectArray.GetObjectsOfClass<DStruct>(EObjectQueryScope::IncludeUnpublished))
				if (Matches(Struct)) Structs.push_back(Struct);
			std::ranges::sort(Structs, [](const DStruct* Left, const DStruct* Right) {
				return Left->GetQualifiedName().ToString() > Right->GetQualifiedName().ToString();
			});
			for (DStruct* Struct : Structs)
			{
				Private::ReleaseDStructDefaultOwnership(Struct);
			}
		}
	}

	auto ReleaseDStructDefaults() -> void
	{
		CheckObjectThread();
		ReleaseMatchingDStructDefaults([](const DStruct*) { return true; });
	}

	auto ReleaseDStructDefaultsForModule(FName ModuleName) -> void
	{
		CheckObjectThread();
		const std::string ModulePackagePath = std::format("/Cpp/{}", ModuleName);
		ReleaseMatchingDStructDefaults([&](const DStruct* Struct) {
			const DPackage* Package = Struct->GetPackage();
			return Package && Package->GetPackagePath() == ModulePackagePath;
		});
	}

	auto OnObjectsPendingDestruction() -> TMulticastDelegate<void(std::span<DObject* const>)>&
	{
		static TMulticastDelegate<void(std::span<DObject* const>)> Event;
		return Event;
	}

	auto OnObjectReferencesEliminated() -> TMulticastDelegate<void(std::span<DObject* const>)>&
	{
		static TMulticastDelegate<void(std::span<DObject* const>)> Event;
		return Event;
	}

	auto ForEachObjectReference(DObject* Object, FReferenceCollector& Collector) -> void
	{
		if (!Object || !Object->GetClass()) return;
		Private::FGCReferenceSchemaRegistry::Visit(Object->GetClass(), Object, Collector);
	}

	auto RequestGarbageCollection(bool bForcePurge) -> void
	{
		CheckObjectThread();
		GCollectionRequest = GCollectionRequest.value_or(false) || bForcePurge;
	}

	auto IsGarbageCollecting() -> bool { CheckObjectThread(); return GIsGarbageCollecting; }
	auto IsGarbageCollectionRequested() -> bool { CheckObjectThread(); return GCollectionRequest.has_value(); }
	auto Private::IsFullPurgeRequested() -> bool { CheckObjectThread(); return GCollectionRequest.value_or(false); }
	auto IsIncrementalPurgePending() -> bool { CheckObjectThread(); return !GPendingPurge.empty() || !GPendingDelete.empty(); }

	namespace
	{
		// Finish a ready batch before deleting it. Waiting objects rotate fairly.
		auto PurgeGarbage(bool bUseTimeLimit, double TimeLimit) -> void
		{
			const double Start = FTime::Seconds();
			bool bDidWork = false;
			auto BudgetExpired = [&] {
				return bUseTimeLimit && bDidWork && FTime::Seconds() - Start >= TimeLimit;
			};
			auto DeleteReady = [&] {
				while (!GPendingDelete.empty() && !BudgetExpired())
				{
					DObject* Object = GPendingDelete.front();
					GPendingDelete.pop_front();
					DestroyObject(Object);
					++GLastGarbageCollectionStats.SweptObjectCount;
					bDidWork = true;
				}
			};
			// Complete the prior ready batch first, even with a zero budget.
			DeleteReady();
			do
			{
				const size_t PassSize = GPendingPurge.size();
				for (size_t Visited = 0; Visited < PassSize && !BudgetExpired(); ++Visited)
				{
					DObject* Object = GPendingPurge.front();
					GPendingPurge.pop_front();
					if (Private::TryFinishObjectDestroy(Object)) GPendingDelete.push_back(Object);
					else GPendingPurge.push_back(Object);
					bDidWork = true;
				}
				DeleteReady();
				if (bUseTimeLimit) break;
				if (!GPendingPurge.empty()) std::this_thread::yield();
			} while (!GPendingPurge.empty());
			GLastGarbageCollectionStats.DeferredDestroyObjectCount = GPendingPurge.size() + GPendingDelete.size();
			GLastGarbageCollectionStats.SweepMilliseconds += (FTime::Seconds() - Start) * 1000.0;
		}
	}

	auto IncrementalPurgeGarbage(bool bUseTimeLimit, double TimeLimit) -> void
	{
		CheckObjectThread();
		if (GDObjectArray.IsReconstructingObjects()) return;
		const FGarbageCollectionScope CollectionScope;
		PurgeGarbage(bUseTimeLimit, TimeLimit);
	}

	auto TryCollectGarbage(EObjectFlags KeepFlags, bool bPerformFullPurge) -> bool
	{
		if (IsGarbageCollecting() || GDObjectArray.IsReconstructingObjects()) return false;
		CollectGarbage(KeepFlags, bPerformFullPurge);
		return true;
	}

	auto CollectGarbage(EObjectFlags KeepFlags, bool bPerformFullPurge) -> void
	{
		Private::CollectGarbageWithPostReachability(KeepFlags, bPerformFullPurge, {});
	}

	auto Private::CollectGarbageWithPostReachability(EObjectFlags KeepFlags, bool bPerformFullPurge,
		const std::function<void()>& PostReachability) -> void
	{
		CheckObjectThread();
		if (GDObjectArray.IsReconstructingObjects()) { RequestGarbageCollection(bPerformFullPurge); return; }
		requiref(!IsGarbageCollecting(),
			"CollectGarbage cannot run from collector callbacks; request GC instead.");
		// Complete the previous cycle before starting another reachability snapshot.
		const FGarbageCollectionScope CollectionScope;
		if (!GCollectionRequest.value_or(false) || bPerformFullPurge) GCollectionRequest.reset();
		PurgeGarbage(false, 0.0);
		const uint64 Serial = GLastGarbageCollectionStats.CollectionSerial + 1;
		GLastGarbageCollectionStats = {};
		GLastGarbageCollectionStats.CollectionSerial = Serial;
		GLastGarbageCollectionStats.CollectionFrame = GFrameCounter;
		const uint64 ObjectCountBeforeCollection = GDObjectArray.GetNum();
		const uint64 PendingKillCountBeforeCollection = GetGarbageObjectCount();
		const double CollectionStartTime = FTime::Seconds();
		const double MarkStartTime = FTime::Seconds();
		FMarkReferenceCollector Marker;
		Marker.SeedRoots(KeepFlags);
		GLastGarbageCollectionStats.MarkedObjectCount = Marker.Drain();
		if (PostReachability) PostReachability();
		GLastGarbageCollectionStats.MarkMilliseconds = (FTime::Seconds() - MarkStartTime) * 1000.0;

		std::vector<DObject*> SweepCandidates;
		for (DObject* Object : GDObjectArray.GetAll(EObjectQueryScope::IncludeUnpublished))
		{
			if (!IsPermanentObject(Object) && !Object->HasAnyInternalFlags(EObjectInternalFlags::Reachable))
			{
				SweepCandidates.push_back(Object);
			}
			else if (Object->IsGarbage()) ++GLastGarbageCollectionStats.RetainedGarbageCount;
		}
		GLastGarbageCollectionStats.CandidateObjectCount = static_cast<uint64>(SweepCandidates.size());

		const double SweepStartTime = FTime::Seconds();
		std::vector<DObject*> DestroyOrder = GatherDestroyOrder(SweepCandidates);
		for (DObject* Object : DestroyOrder)
		{
			// An unreachable export may leave its package and sibling exports alive.
			if (!Object->IsGarbage())
			{
				DPackage* Package = Object->GetPackage();
				if (Package && Package != Object && Package->IsAssetPackage()
					&& Package->HasAnyInternalFlags(EObjectInternalFlags::Reachable)
					&& Package->HasDiskExport(Object))
					Package->MarkPartiallyLoaded();
			}
			MarkGarbageInternal(Object);
		}
		if (!DestroyOrder.empty()) OnObjectsPendingDestruction().Broadcast(DestroyOrder);
		for (auto It = DestroyOrder.rbegin(); It != DestroyOrder.rend(); ++It)
		{
			DObject* Object = *It;
			if (Object->HasAnyInternalFlags(EObjectInternalFlags::BeginDestroyed)) continue;
			Private::BeginObjectDestroy(Object);
		}

		GPendingPurge.assign(DestroyOrder.begin(), DestroyOrder.end());
		GLastGarbageCollectionStats.SweepMilliseconds = (FTime::Seconds() - SweepStartTime) * 1000.0;
		PurgeGarbage(!bPerformFullPurge, 0.002);
		GLastGarbageCollectionStats.CollectionTime = FTime::Seconds();
		GLastGarbageCollectionStats.ObjectCountAfterCollection = GDObjectArray.GetNum();
		DURIN_INFO_CATEGORY(
			"GC",
			"Collected: {:.2f} ms (mark {:.2f}, purge {:.2f}) | objects {} -> {} | "
			"reachable={} candidates={} freed={} pending={} garbage={}",
			(FTime::Seconds() - CollectionStartTime) * 1000.0,
			GLastGarbageCollectionStats.MarkMilliseconds,
			GLastGarbageCollectionStats.SweepMilliseconds,
			ObjectCountBeforeCollection,
			GDObjectArray.GetNum(),
			GLastGarbageCollectionStats.MarkedObjectCount,
			GLastGarbageCollectionStats.CandidateObjectCount,
			GLastGarbageCollectionStats.SweptObjectCount,
			GLastGarbageCollectionStats.DeferredDestroyObjectCount,
			PendingKillCountBeforeCollection);
	}

	auto GetGarbageObjectCount() -> uint64
	{
		return GDObjectArray.GetGarbageNum();
	}

	auto GetLastGarbageCollectionStats() -> const FGarbageCollectionStats&
	{
		return GLastGarbageCollectionStats;
	}

	auto CheckNoDeferredDestroyObjects(const char* Context) -> void
	{
		if (!IsIncrementalPurgePending())
		{
			return;
		}

		for (const DObject* Object : GDObjectArray.GetAll(EObjectQueryScope::IncludeUnpublished))
		{
			if (!Object
				|| !Object->HasAnyInternalFlags(
					EObjectInternalFlags::BeginDestroyed))
			{
				continue;
			}
			DURIN_ERROR_CATEGORY(
				"GC",
				"Object destruction remained pending during '{}': path='{}', class='{}', "
				"internal_flags={}.",
				Context,
				Object->GetObjectPath(),
				Object->GetClass()
					? Object->GetClass()->GetQualifiedName().ToString()
					: "<unregistered>",
				static_cast<uint32>(Object->GetInternalFlags()));
		}

		checkf(
			false,
			"{} left {} deferred object(s).",
			Context,
			GLastGarbageCollectionStats.DeferredDestroyObjectCount);
	}
}
