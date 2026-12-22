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
#include "Tasks/Task.h"
#include "Tasks/TaskScheduler.h"
#include "Templates/GuardValue.h"
#include "Threading/RunnableThread.h"
#include "GCReferenceSchema.h"
#include "ObjectDestruction.h"

namespace Durin
{
	std::atomic_bool Private::GIsIncrementalReachabilityPending{false};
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
		bool GAllowIncrementalReachability = false;
		double GReachabilityTimeLimit = 0.005;
		std::optional<bool> GCollectionRequest;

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

		auto MarkGarbageInternal(DObject* Object, bool bAllowTemplate = false) -> void
		{
			if (!Object || !GDObjectArray.Contains(Object) || Private::IsPermanentObject(Object)
				|| Object->HasAnyInternalFlags(EObjectInternalFlags::Garbage)
				|| (Object->IsTemplateObject() && !bAllowTemplate)) return;
			requiref(!Object->HasAnyInternalFlags(EObjectInternalFlags::RootSet), "RemoveFromRoot before marking garbage.");
			Object->SetInternalFlags(EObjectInternalFlags::Garbage);
			if (auto* Package = Cast<DPackage>(Object->GetOuter()); Package && Package->IsAssetPackage())
			{
				if (!Object->HasAnyInternalFlags(EObjectInternalFlags::Unreachable)
					&& std::ranges::contains(Package->GetTopLevelAssets(), Object))
					Object->SetInternalFlags(EObjectInternalFlags::WasRegisteredTopLevelAsset);
				Package->UnregisterTopLevelAsset(Object);
			}
			if (const auto* Package = Cast<DPackage>(Object); Package && Package->IsAssetPackage() && !Package->IsGraphPrivate())
				OnAssetPackagesChanged().Broadcast(&Package->GetPackagePathIdentity());
			GDObjectArray.NotifyObjectMarkedGarbage();
			NotifyObjectReferencesInvalidated(*Object);
		}

		// Physical destruction is deliberately narrower than a public destruction
		// request: GC must complete every lifecycle phase before reaching this point.
		auto DetachObject(DObject* Object) -> void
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
			GDObjectArray.DetachForPurge(Object);
		}

		class FMarkReferenceCollector;
		FMarkReferenceCollector* ActiveMarker = nullptr;

		struct FMarkQueue : FReferenceCollector
		{
			std::vector<DObject*> Pending;

			auto Enqueue(DObject* Object, bool bIncludeGarbage = false) -> void
			{
				if (Object && (bIncludeGarbage || !Object->IsGarbage()) && GDObjectArray.TryMarkReachable(Object))
					Pending.push_back(Object);
			}
		};

		struct FMarkBlock final : FMarkQueue
		{
			std::vector<DObject*> Deferred;
			bool NeedsElimination = false;

			auto AddReferencedObject(DObject*& Object) -> void override
			{
				if (Object && Object->IsGarbage()) NeedsElimination = true;
				else Enqueue(Object, true);
			}

			auto Trace(DObject* Object) -> void
			{
				const auto* Type = Object->GetClass();
				if (Type && Type->UsesDefaultReferenceCollector(*Object)
					&& Private::FGCReferenceSchemaRegistry::CanVisitInParallel(Type))
				{
					Enqueue(Object->GetOuter());
					NeedsElimination = false;
					ForEachObjectReference(Object, *this);
					if (!NeedsElimination) return;
				}
				// Replay only read-only walks requiring writeback. Native callbacks run once.
				Deferred.push_back(Object);
			}
		};

		class FMarkReferenceCollector : public FMarkQueue
		{
		public:
			bool AllowParallel = false;
			FGarbageCollectionStats Stats;
			EObjectFlags RetentionFlags = EObjectFlags::NoFlags;
			uint64 InitialObjectCount = 0;
			uint64 InitialGarbageCount = 0;

			auto RequestFinalReferenceScan() -> void override { bRescan = true; }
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

			auto SeedRoots(EObjectFlags KeepFlags) -> void
			{
				RetentionFlags = KeepFlags | EObjectFlags::Intrinsic;
				const auto Roots = GDObjectArray.BeginReachability(KeepFlags, Stats);
				for (DObject* Object : Roots.Pinned) Enqueue(Object, true);
				// Only native pins retain marked Outers.
				for (size_t Index = 0; Index < Pending.size(); ++Index)
					Enqueue(Pending[Index]->GetOuter(), true);

				Private::AddFunctionParameterReferences(*this);
				for (DObject* Object : Roots.Ordinary) Enqueue(Object);
			}

			auto Forget(DObject* Object) -> void
			{
				std::erase(Pending, Object);
				std::erase(Deferred, Object);
				std::erase(ChangedOwners, Object);
				std::erase(FinalOwners, Object);
			}

			auto Drain(double Start, double Limit) -> bool
			{
				TGuardValue TraceScope(ActiveMarker, this);
				// Only owners visited before this slice could have changed between slices.
				const size_t PreviousOwners = FinalOwners.size();
				++Stats.ReachabilityIterations;
				bool ReviewNativeReferences = Stats.ReachabilityIterations > 1;
				for (;;)
				{
					while (!Pending.empty() || !Deferred.empty())
					{
						if (Deferred.empty() && AllowParallel && Pending.size() >= 128 && bAllowElimination
							&& !FDObjectArray::IsExitPurge() && GetTaskSchedulerWorkerCount())
						{
							TraceParallel(Limit > 0.0);
						}
						else
						{
							auto& Queue = Deferred.empty() ? Pending : Deferred;
							DObject* Object = Queue.back();
							Queue.pop_back();
							++Stats.MarkedObjectCount;
							Enqueue(Object->GetOuter());
							Visit(Object);
							if (bRescan && Limit > 0.0) FinalOwners.push_back(Object);
						}
						if ((!Pending.empty() || !Deferred.empty()) && Limit > 0.0 && FTime::Seconds() - Start >= Limit)
							return false;
					}

					if (!ReviewNativeReferences) return true;
					ReviewNativeReferences = false;
					Private::AddFunctionParameterReferences(*this);
					for (size_t Index = 0; Index < PreviousOwners; ++Index)
						Visit(FinalOwners[Index], true);
					if (Pending.empty()) return true;
					if (Limit > 0.0 && FTime::Seconds() - Start >= Limit) return false;
				}
			}

			std::vector<DObject*> ChangedOwners;

		private:
			auto TraceParallel(bool Incremental) -> void
			{
				constexpr size_t BlockSize = 32;
				const size_t Count = std::min<size_t>(Pending.size(), Incremental ? 512 : 4096);
				const size_t Begin = Pending.size() - Count;
				const size_t NumBlocks = (Count + BlockSize - 1) / BlockSize;
				if (Blocks.size() < NumBlocks) Blocks.resize(NumBlocks);

				// Freeze the input until all tasks join. No worker-owned state survives a slice.
				Tasks::ParallelFor("GC.Reachability", NumBlocks, [&](uint64 Index) {
					auto& Block = Blocks[Index];
					const size_t End = std::min(Count, (Index + 1) * BlockSize);
					for (size_t I = Index * BlockSize; I < End; ++I)
						Block.Trace(Pending[Begin + I]);
				});
				Pending.resize(Begin);
				++Stats.ParallelMarkBatches;
				Stats.MarkedObjectCount += Count;
				for (size_t I = 0; I < NumBlocks; ++I)
				{
					auto& Block = Blocks[I];
					Stats.MarkedObjectCount -= Block.Deferred.size();
					Pending.append_range(Block.Pending);
					Deferred.append_range(Block.Deferred);
					Block.Pending.clear();
					Block.Deferred.clear();
				}
			}

			auto Visit(DObject* Object, bool bFinalScan = false) -> void
			{
				bEliminated = false;
				bRescan = false;
				Object->AddReferencedObjects(*this);
				if (bEliminated && (!bFinalScan || !std::ranges::contains(ChangedOwners, Object)))
					ChangedOwners.push_back(Object);
			}

			bool bAllowElimination = true;
			bool bEliminated = false;
			bool bRescan = false;
			std::vector<FMarkBlock> Blocks;
			std::vector<DObject*> Deferred;
			std::vector<DObject*> FinalOwners;
		};

		std::optional<FMarkReferenceCollector> GMarker;

		auto CurrentMarker() -> FMarkReferenceCollector*
		{
			if (ActiveMarker) return ActiveMarker;
			return IsIncrementalReachabilityAnalysisPending() ? &*GMarker : nullptr;
		}
	}

	auto DObject::MarkAsReachable() const -> void
	{
		if (!IsIncrementalReachabilityAnalysisPending()) return;
		// Independent worker copies are borrows. Only the game thread publishes graph edges.
		if (GIsGameThreadIdInitialized && !IsInGameThread()) return;
		GMarker->Enqueue(const_cast<DObject*>(this), true);
	}

	auto Private::MarkNewKeepFlags(DObject* Object, EObjectFlags Added) -> void
	{
		if (EnumHasAnyFlags(Added, GMarker->RetentionFlags)) GMarker->Enqueue(Object);
	}

	auto Private::ForgetObjectForReachability(DObject* Object) -> void
	{
		if (IsIncrementalReachabilityAnalysisPending()) GMarker->Forget(Object);
	}

	auto FDObjectArray::BeginReachability(EObjectFlags KeepFlags, FGarbageCollectionStats& Stats) -> FRootSnapshot
	{
		// The previous purge completed before this flip. Newly bound slots have
		// neither mark, so they cannot inherit reachability from a prior cycle.
		AlternateReachable.store(!AlternateReachable.load(std::memory_order_relaxed), std::memory_order_relaxed);
		uint32 Index = DirtyRootHead.exchange(NoDirtyRoot, std::memory_order_acquire);
		while (Index != NoDirtyRoot)
		{
			auto& Item = Slots[Index];
			const uint32 Next = Item.NextDirtyRoot;
			// Reopen admission before sampling. A racing change is either
			// observed here or enqueued for the next snapshot.
			Item.RootDirty.exchange(false, std::memory_order_acq_rel);
			const auto State = Item.GetRootState();
			auto* Object = Item.Object;
			if (Object && (State.Pinned || State.Rooted || Object->HasAnyObjectFlags(EObjectFlags::Standalone)
				|| Private::IsPermanentObject(Object)))
				RootIndices.insert(Index);
			else
				RootIndices.erase(Index);
			++Stats.DirtyRootCount;
			Index = Next;
		}

		FRootSnapshot Result;
		Stats.RootCandidateCount = RootIndices.size();
		for (uint32 RootIndex : RootIndices)
		{
			const auto& Item = Slots[RootIndex];
			auto* Object = Item.Object;
			const auto State = Item.GetRootState();
			if (State.Pinned) Result.Pinned.push_back(Object);
			else if (State.Rooted || Object->HasAnyObjectFlags(KeepFlags) || Private::IsPermanentObject(Object))
				Result.Ordinary.push_back(Object);
		}

		const auto OtherFlags = KeepFlags & ~(EObjectFlags::Standalone | EObjectFlags::Intrinsic);
		if (OtherFlags != EObjectFlags::NoFlags)
		{
			Stats.KeepFlagScanCount = Objects.size();
			for (DObject* Object : Objects)
				if (Object->HasAnyObjectFlags(OtherFlags)) Result.Ordinary.push_back(Object);
		}
		return Result;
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
		GDObjectArray.MarkRootAsDirty(InternalIndex);
		// The initial snapshot has already been seeded. Trace the new root and
		// its full Outer chain before the worklist can close.
		if (auto* Marker = CurrentMarker())
			for (auto* Current = const_cast<DObject*>(this); Current; Current = Current->GetOuter())
				Marker->Enqueue(Current, true);
	}

	auto AddToRoot(DObject* Object) -> void
	{
		CheckObjectThread();
		if (!IsValid(Object) || Object->IsTemplateObject()) return;
		Object->SetInternalFlags(EObjectInternalFlags::RootSet);
		if (auto* Marker = CurrentMarker()) Marker->Enqueue(Object);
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
			|| HasAnyInternalFlags(EObjectInternalFlags::Unreachable | EObjectInternalFlags::BeginDestroyed | EObjectInternalFlags::FinishDestroyed)) return;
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

		FinalizeIncrementalReachabilityAnalysis();
		if (IsIncrementalPurgePending()) IncrementalPurgeGarbage();
		if (!IsIncrementalPurgePending()) Private::CollectGarbageWithPostReachability(EObjectFlags::Standalone, false, {});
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
	// Stable slots allow live objects to be reconstructed and new slots to be
	// populated while this cursor is suspended. Never snapshot the dense array.
	struct FUnreachableObjectGather
	{
		static constexpr uint32 WordsPerWindow = 128;
		struct FWord
		{
			uint64 Candidates;
			uint32 Retained;
		};
		std::array<FWord, WordsPerWindow> Words;
		uint32 Next = 0;
		uint32 End = 0;
		uint32 Window = 0;
		uint32 Word = 0;
		uint32 Count = 0;
		bool Alternate = false;
		bool Parallel = false;
		std::vector<DObject*> Order;
		size_t ChainBegin = 0;
		size_t ReverseEnd = 0;

		auto Start(bool AllowParallel) -> void
		{
			Next = Word = Count = 0;
			ChainBegin = ReverseEnd = 0;
			End = GDObjectArray.Slots.Num();
			Alternate = GDObjectArray.AlternateReachable.load(std::memory_order_relaxed);
			Parallel = AllowParallel;
			GDObjectArray.bGatheringUnreachable = true;
		}

		// Workers read stable slots only. Each writes one disjoint mask and
		// joins before any callbacks, index mutation or return to the host.
		auto ScanWindow() -> void
		{
			Window = Next;
			const uint32 Size = std::min(End - Next, WordsPerWindow * 64);
			Next += Size;
			Word = 0;
			Count = (Size + 63) / 64;
			auto Scan = [this, Size](uint64 Block) {
				FWord Result{};
				const uint32 Offset = static_cast<uint32>(Block) * 64;
				for (uint32 Bit = 0; Bit < std::min(64u, Size - Offset); ++Bit)
				{
					const auto& Item = GDObjectArray.Slots[Window + Offset + Bit];
					if (!Item.Object) continue;
					const auto Flags = Item.GetFlags(Alternate);
					if (!EnumHasAnyFlags(Flags, EObjectInternalFlags::Reachable))
						Result.Candidates |= uint64{1} << Bit;
					else if (EnumHasAnyFlags(Flags, EObjectInternalFlags::Garbage))
						++Result.Retained;
				}
				Words[Block] = Result;
			};
			if (Parallel && Count >= 32 && !FDObjectArray::IsExitPurge() && GetTaskSchedulerWorkerCount())
			{
				Tasks::ParallelFor("GC.GatherUnreachable", Count, 4, Scan);
				++GLastGarbageCollectionStats.ParallelGatherBatches;
			}
			else for (uint32 Block = 0; Block < Count; ++Block) Scan(Block);
		}

		auto Append(FDObjectItem& Item) -> void
		{
			check(!Private::IsPermanentObject(Item.Object));
			Item.SetFlags(EObjectInternalFlags::Unreachable);
			Order.push_back(Item.Object);
			++GLastGarbageCollectionStats.CandidateObjectCount;
		}

		auto Step() -> bool
		{
			// Build each child-to-parent chain in the output itself. Reverse it
			// incrementally so even a very deep hierarchy can yield mid-chain.
			if (ReverseEnd)
			{
				if (ChainBegin + 1 < ReverseEnd)
					std::swap(Order[ChainBegin++], Order[--ReverseEnd]);
				else
				{
					ChainBegin = Order.size();
					ReverseEnd = 0;
				}
				return true;
			}
			if (ChainBegin < Order.size())
			{
				const DObject* Child = Order.back();
				if (Child->OuterIndexOrAlignment < End)
				{
					auto& Parent = GDObjectArray.Slots[Child->OuterIndexOrAlignment];
					// Compare identity without dereferencing an expired native host.
					if (Parent.Object == Child->GetOuter() && !EnumHasAnyFlags(Parent.GetFlags(Alternate),
						EObjectInternalFlags::Reachable | EObjectInternalFlags::Unreachable))
					{
						Append(Parent);
						return true;
					}
				}
				if (ChainBegin + 1 == Order.size()) ++ChainBegin;
				else ReverseEnd = Order.size();
				return true;
			}

			if (Word == Count)
			{
				if (Next == End)
				{
					GDObjectArray.bGatheringUnreachable = false;
					return false;
				}
				ScanWindow();
				return true;
			}
			auto& Mask = Words[Word];
			if (!Mask.Candidates)
			{
				GLastGarbageCollectionStats.RetainedGarbageCount += Mask.Retained;
				++Word;
				return true;
			}
			auto& Item = GDObjectArray.Slots[Window + Word * 64 + std::countr_zero(Mask.Candidates)];
			Mask.Candidates &= Mask.Candidates - 1;
			// An earlier chain may already have visited this parent.
			if (!EnumHasAnyFlags(Item.GetFlags(Alternate), EObjectInternalFlags::Unreachable)) Append(Item);
			return true;
		}
	};

	namespace
	{
		struct FPurgeSettings
		{
			bool IncrementalGather = false;
			double GatherLimit = 0.0;
			bool IncrementalBegin = true;
			bool Parallel = true;
		} GPurgeSettings;

		enum class EPurgePhase { Idle, Gather, Retire, Notify, Begin, Finish, Detach, Delete };

		struct FObjectPurge
		{
			EPurgePhase Phase = EPurgePhase::Idle;
			FPurgeSettings Settings;
			uint64 InitialObjectCount = 0;
			uint64 InitialGarbageCount = 0;
			FUnreachableObjectGather Gather;
			size_t Index = 0;
			std::deque<DObject*> Waiting;

			auto Start() -> void
			{
				check(Phase == EPurgePhase::Idle);
				Settings = GPurgeSettings;
				Gather.Start(Settings.Parallel);
				Phase = EPurgePhase::Gather;
			}

			auto Advance(bool Limited, double Limit, double Start, bool UnhashOnly) -> void
			{
				auto& Order = Gather.Order;
				const double GatherLimit = Settings.GatherLimit > 0 ? std::min(Limit, Settings.GatherLimit) : Limit;
				bool DidWork = false;
				size_t Polls = Waiting.size();
				DPackage* Package = nullptr;
				DObject* Previous = nullptr;
				while (Phase != EPurgePhase::Idle)
				{
					const bool Gathering = Phase == EPurgePhase::Gather || Phase == EPurgePhase::Retire;
					const bool Timed = Gathering ? Settings.IncrementalGather && Settings.IncrementalBegin :
						(Phase >= EPurgePhase::Finish || Settings.IncrementalBegin);
					if (Limited && Timed && DidWork && FTime::Seconds() - Start >= (Gathering ? GatherLimit : Limit))
						return;

					switch (Phase)
					{
					case EPurgePhase::Gather:
						if (Gather.Step()) break;
						Index = 0;
						Phase = EPurgePhase::Retire;
						continue;
					case EPurgePhase::Retire:
					{
						if (Index == Order.size())
						{
							Index = 0;
							Phase = EPurgePhase::Notify;
							continue;
						}
						DObject* Object = Order[Index++];
						// Reuse the package for adjacent parent/child entries within this
						// slice. Looking up every ancestor makes long chains quadratic.
						if (!Object->HasAnyInternalFlags(EObjectInternalFlags::Garbage))
						{
							if (!Previous || Object->GetOuter() != Previous) Package = Object->GetPackage();
							if (Package && Package != Object && Package->IsAssetPackage()
								&& Package->HasAnyInternalFlags(EObjectInternalFlags::Reachable)
								&& Package->HasDiskExport(Object))
								Package->MarkPartiallyLoaded();
							MarkGarbageInternal(Object);
							Previous = Object;
						}
						else Previous = nullptr;
						break;
					}
					case EPurgePhase::Notify:
					{
						// Render bindings must all be detached before the first resource
						// release. Bound listener traversal without interleaving BeginDestroy.
						if (Index == Order.size())
						{
							Index = 0;
							Phase = EPurgePhase::Begin;
							continue;
						}
						constexpr size_t NotificationBatchSize = 256;
						const size_t Remaining = Order.size() - Index;
						const size_t Count = Limited && Settings.IncrementalBegin
							? std::min(Remaining, NotificationBatchSize) : Remaining;
						OnObjectsPendingDestruction().Broadcast(std::span<DObject* const>(Order).subspan(Index, Count));
						Index += Count;
						break;
					}
					case EPurgePhase::Begin:
						if (Index == Order.size())
						{
							Phase = EPurgePhase::Finish;
							if (UnhashOnly) return;
							continue;
						}
						if (DObject* Object = Order[Index++]; !Object->HasAnyInternalFlags(EObjectInternalFlags::BeginDestroyed))
							Private::BeginObjectDestroy(Object);
						break;
					case EPurgePhase::Finish:
					{
						// Walk the original batch once. Only blocked objects need a retry queue.
						if (Index)
						{
							auto* Object = Order[--Index];
							if (!Private::TryFinishObjectDestroy(Object)) Waiting.push_back(Object);
							break;
						}
						if (Waiting.empty())
						{
							Index = Order.size();
							Phase = EPurgePhase::Detach;
							continue;
						}
						if (!Polls)
						{
							if (Limited) return;
							std::this_thread::yield();
							Polls = Waiting.size();
						}
						--Polls;
						DObject* Object = Waiting.front();
						Waiting.pop_front();
						if (!Private::TryFinishObjectDestroy(Object)) Waiting.push_back(Object);
						break;
					}
					case EPurgePhase::Detach:
						// UE frees all indices before the first destructor. Reuse Order
						// for detached allocations, preserving child-first destruction.
						if (Index) DetachObject(Order[--Index]);
						if (!Index) Phase = EPurgePhase::Delete;
						break;
					case EPurgePhase::Delete:
						if (!Order.empty())
						{
							FDObjectArray::DestroyDetachedObject(Order.back());
							Order.pop_back();
							++GLastGarbageCollectionStats.SweptObjectCount;
						}
						if (Order.empty()) Phase = EPurgePhase::Idle;
						break;
					case EPurgePhase::Idle:
						break;
					}
					DidWork = true;
				}
			}
		} GPurge;

		auto PurgeGarbage(bool bUseTimeLimit, double TimeLimit, bool UnhashOnly = false) -> void
		{
			if (GPurge.Phase == EPurgePhase::Idle) return;
			const double Start = FTime::Seconds();
			GPurge.Advance(bUseTimeLimit, TimeLimit, Start, UnhashOnly);
			const double Elapsed = (FTime::Seconds() - Start) * 1000.0;
			auto& Stats = GLastGarbageCollectionStats;
			Stats.DeferredDestroyObjectCount = Stats.CandidateObjectCount - Stats.SweptObjectCount;
			Stats.SweepMilliseconds += Elapsed;
			++Stats.PurgeIterations;
			Stats.MaxPurgeIterationMilliseconds = std::max(Stats.MaxPurgeIterationMilliseconds, Elapsed);
			if (GPurge.Phase != EPurgePhase::Idle) return;
			DURIN_INFO_CATEGORY(
				"GC",
				"Collected: {:.2f} ms (mark {:.2f} over {} slices, max {:.2f}, purge {:.2f} over {} slices, max {:.2f}) | objects {} -> {} | "
				"rootCandidates={} dirtyRoots={} keepScan={} reachable={} candidates={} freed={} pending={} garbage={} parallelMarkBatches={} parallelWindows={}",
				Stats.MarkMilliseconds + Stats.SweepMilliseconds,
				Stats.MarkMilliseconds,
				Stats.ReachabilityIterations,
				Stats.MaxReachabilityIterationMilliseconds,
				Stats.SweepMilliseconds,
				Stats.PurgeIterations,
				Stats.MaxPurgeIterationMilliseconds,
				GPurge.InitialObjectCount,
				GDObjectArray.GetNum(),
				Stats.RootCandidateCount,
				Stats.DirtyRootCount,
				Stats.KeepFlagScanCount,
				Stats.MarkedObjectCount,
				Stats.CandidateObjectCount,
				Stats.SweptObjectCount,
				Stats.DeferredDestroyObjectCount,
				GPurge.InitialGarbageCount, Stats.ParallelMarkBatches, Stats.ParallelGatherBatches);
		}
	}

	auto ConfigureIncrementalPurge(bool bAllowIncrementalGather, double GatherTimeLimit, bool bIncrementalBeginDestroyEnabled,
		bool bAllowParallelGC) -> void
	{
		CheckObjectThread();
		GPurgeSettings = {bAllowIncrementalGather, std::max(0.0, GatherTimeLimit), bIncrementalBeginDestroyEnabled,
			bAllowParallelGC};
	}

	auto IsIncrementalUnhashPending() -> bool
	{
		CheckObjectThread();
		return GPurge.Phase >= EPurgePhase::Gather && GPurge.Phase <= EPurgePhase::Begin;
	}

	auto UnhashUnreachableObjects(bool bUseTimeLimit, double TimeLimit) -> bool
	{
		if (!IsIncrementalUnhashPending()) return false;
		if (GDObjectArray.IsReconstructingObjects()) return true;
		const FGarbageCollectionScope CollectionScope;
		PurgeGarbage(bUseTimeLimit, TimeLimit, true);
		return IsIncrementalUnhashPending();
	}

	auto IsIncrementalPurgePending() -> bool
	{
		CheckObjectThread();
		return GPurge.Phase != EPurgePhase::Idle;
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

	auto SetIncrementalReachabilityAnalysisEnabled(bool bEnabled) -> void
	{
		CheckObjectThread();
		GAllowIncrementalReachability = bEnabled;
	}

	auto GetIncrementalReachabilityAnalysisEnabled() -> bool { return GAllowIncrementalReachability; }
	auto SetReachabilityAnalysisTimeLimit(double Seconds) -> void
	{
		CheckObjectThread();
		GReachabilityTimeLimit = std::max(0.0, Seconds);
	}
	auto GetReachabilityAnalysisTimeLimit() -> double { return GReachabilityTimeLimit; }

	static auto AdvanceReachability(double Start, double Limit, bool bPerformFullPurge,
		const std::function<void()>& PostReachability) -> void
	{
		auto& Marker = *GMarker;
		const bool Complete = Marker.Drain(Start, Limit);
		const double Elapsed = (FTime::Seconds() - Start) * 1000.0;
		Marker.Stats.MarkMilliseconds += Elapsed;
		Marker.Stats.MaxReachabilityIterationMilliseconds = std::max(Marker.Stats.MaxReachabilityIterationMilliseconds, Elapsed);
		if (!Complete) return;

		Private::GIsIncrementalReachabilityPending.store(false, std::memory_order_relaxed);
		GPurge.InitialObjectCount = Marker.InitialObjectCount;
		GPurge.InitialGarbageCount = Marker.InitialGarbageCount;
		GLastGarbageCollectionStats = Marker.Stats;
		GLastGarbageCollectionStats.CollectionFrame = GFrameCounter;
		if (!Marker.ChangedOwners.empty()) OnObjectReferencesEliminated().Broadcast(Marker.ChangedOwners);
		GMarker.reset();
		if (PostReachability) PostReachability();
		GPurge.Start();
		if (bPerformFullPurge || !GPurgeSettings.IncrementalGather || !GPurgeSettings.IncrementalBegin)
			PurgeGarbage(!bPerformFullPurge, 0.002);
		GLastGarbageCollectionStats.CollectionTime = FTime::Seconds();
		GLastGarbageCollectionStats.ObjectCountAfterCollection = GDObjectArray.GetNum();
	}

	auto PerformIncrementalReachabilityAnalysis(double TimeLimit) -> void
	{
		CheckObjectThread();
		if (!IsIncrementalReachabilityAnalysisPending() || GDObjectArray.IsReconstructingObjects()) return;
		const FGarbageCollectionScope CollectionScope;
		AdvanceReachability(FTime::Seconds(), TimeLimit, false, {});
	}

	auto FinalizeIncrementalReachabilityAnalysis() -> void
	{
		PerformIncrementalReachabilityAnalysis(0.0);
	}

	static auto StartCollection(EObjectFlags KeepFlags, bool bPerformFullPurge, double Limit,
		const std::function<void()>& PostReachability) -> void
	{
		CheckObjectThread();
		if (GDObjectArray.IsReconstructingObjects()) { RequestGarbageCollection(bPerformFullPurge); return; }
		requiref(!IsGarbageCollecting(),
			"CollectGarbage cannot run from collector callbacks; request GC instead.");
		FinalizeIncrementalReachabilityAnalysis();
		const FGarbageCollectionScope CollectionScope;
		if (!GCollectionRequest.value_or(false) || bPerformFullPurge) GCollectionRequest.reset();
		PurgeGarbage(false, 0.0);
		const double Start = FTime::Seconds();
		auto& Marker = GMarker.emplace();
		Marker.Stats.CollectionSerial = GLastGarbageCollectionStats.CollectionSerial + 1;
		Marker.InitialObjectCount = GDObjectArray.GetNum();
		Marker.InitialGarbageCount = GetGarbageObjectCount();
		Marker.AllowParallel = GPurgeSettings.Parallel;
		Marker.SeedRoots(KeepFlags);
		Private::GIsIncrementalReachabilityPending.store(Limit > 0.0, std::memory_order_relaxed);
		AdvanceReachability(Start, Limit, bPerformFullPurge, PostReachability);
	}

	auto CollectGarbage(EObjectFlags KeepFlags, bool bPerformFullPurge) -> void
	{
		const double Limit = GAllowIncrementalReachability && !bPerformFullPurge ? GReachabilityTimeLimit : 0.0;
		StartCollection(KeepFlags, bPerformFullPurge, Limit, {});
	}

	auto Private::CollectGarbageWithPostReachability(EObjectFlags KeepFlags, bool bPerformFullPurge,
		const std::function<void()>& PostReachability) -> void
	{
		// The caller owns the callback and may restore package residency in it.
		StartCollection(KeepFlags, bPerformFullPurge, 0.0, PostReachability);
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
			if (!Object || !Object->HasAnyInternalFlags(EObjectInternalFlags::Unreachable))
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
