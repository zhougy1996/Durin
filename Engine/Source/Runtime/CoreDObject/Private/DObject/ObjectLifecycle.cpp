#include "DObject/Internal/ObjectLoading.h"
#include "DObject/ObjectLifecycle.h"

#include "DObject/Class.h"
#include "DObject/DObjectArray.h"
#include "DObject/Function.h"
#include "DObject/Internal/GarbageCollection.h"
#include "DObject/Object.h"
#include "DObject/ObjectDelegates.h"
#include "DObject/Package.h"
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
		FGarbageCollectionOptions GConfiguredOptions;

		struct FPhaseTiming
		{
			double TotalMilliseconds = 0.0;
			double MaxMilliseconds = 0.0;

			auto Record(double Start) -> void
			{
				const double Elapsed = (FTime::Seconds() - Start) * 1000.0;
				TotalMilliseconds += Elapsed;
				MaxMilliseconds = std::max(MaxMilliseconds, Elapsed);
			}
		};

		// Mark and purge never overlap cycles. Capture once after draining the previous purge.
		struct FGarbageCollectionCycle
		{
			FGarbageCollectionOptions Options;
			uint64 InitialObjectCount = 0;
			uint64 InitialGarbageCount = 0;
			FPhaseTiming Mark{};
			FPhaseTiming Purge{};

			auto CanRunParallel() const -> bool
			{
				return Options.bAllowParallelGC && !FDObjectArray::IsExitPurge() && GetTaskSchedulerWorkerCount();
			}

			auto CanDeferGather() const -> bool
			{
				return Options.bAllowIncrementalGather && Options.bIncrementalBeginDestroyEnabled;
			}
		} GCycle;
		std::optional<bool> GCollectionRequest;

		// Keeps the collector single-entry while object lifecycle callbacks run.
		class FGarbageCollectionScope
		{
		public:
			FGarbageCollectionScope()
			{
				requiref(!GIsGarbageCollecting, "Garbage collection cannot be entered recursively.");
				Private::SuspendLoadingAccess(true);
				GIsGarbageCollecting = true;
			}

			~FGarbageCollectionScope()
			{
				GIsGarbageCollecting = false;
				Private::ResumeLoadingAccess();
			}
		};

		auto CheckObjectThread() -> void
		{
			if (GIsGameThreadIdInitialized) CheckGameThread();
		}

		auto NotifyPackageVisibilityChanged(DPackage* Package) -> void
		{
			if (Package && Package->IsAssetPackage() && !Package->IsGraphPrivate())
				OnAssetPackagesChanged().Broadcast(&Package->GetPackagePathIdentity());
		}

		Private::FReachabilityAnalysis* ActiveMarker = nullptr;
	}

	namespace Private
	{
		struct FMarkCollector : FReferenceCollector
		{
			using EMarkPolicy = FDObjectItem::EMarkPolicy;
			using EMarkResult = FDObjectItem::EMarkResult;

			// Only work that outlives the current binding needs a version check.
			struct FMarkHandle
			{
				uint32 Index;
				uint32 BindingVersion;

				auto Resolve() const -> DObject*
				{
					const auto& Item = GDObjectArray.Slots[Index];
					return Item.BindingVersion == BindingVersion ? Item.Object : nullptr;
				}
			};

			std::vector<FMarkHandle> Pending;
			std::vector<FMarkHandle> ChangedOwners;
			bool bAllowElimination = true;
			bool bEliminated = false;

			auto Mark(uint32 Index, FDObjectItem& Item, EMarkPolicy Policy) -> EMarkResult
			{
				const auto Result = Item.TryMarkReachable(GDObjectArray.AlternateReachable.load(std::memory_order_relaxed), Policy);
				if (Result == EMarkResult::Marked) Pending.push_back({Index, Item.BindingVersion});
				return Result;
			}

			auto Mark(const DObject* Object, EMarkPolicy Policy) -> EMarkResult
			{
				if (!Object) return EMarkResult::Unchanged;
				const uint32 Index = Object->InternalIndex;
				if (Index == DObject::InvalidInternalIndex)
				{
					// Detached objects report Unreachable while native hosts may have no slot.
					return Policy == EMarkPolicy::LiveOnly && Object->IsGarbage()
						? EMarkResult::Garbage : EMarkResult::Unchanged;
				}
				auto& Item = GDObjectArray.Slots[Index];
				check(Item.Object == Object);
				return Mark(Index, Item, Policy);
			}

			auto MarkOuter(const DObject& Child, EMarkPolicy Policy) -> bool
			{
				const uint32 Index = Child.OuterIndexOrAlignment;
				if (Index == DObject::InvalidInternalIndex) return false;
				auto& Item = GDObjectArray.Slots[Index];
				return Item.Object == Child.GetOuter() && Mark(Index, Item, Policy) == EMarkResult::Marked;
			}

			auto AllowEliminatingReferences(bool bAllow) -> void final { bAllowElimination = bAllow; }
			auto AddReferencedObject(DObject*& Object) -> void final
			{
				const auto Policy = bAllowElimination ? EMarkPolicy::LiveOnly : EMarkPolicy::IncludeGarbage;
				if (Mark(Object, Policy) == EMarkResult::Garbage)
				{
					Object = nullptr;
					bEliminated = true;
				}
			}
		};
	}

	namespace
	{
		struct FMarkBlock final : Private::FMarkCollector
		{
			size_t NumDeferred = 0;
			Private::FDeferredReferenceClears Clears;

			auto Trace(std::span<FMarkHandle> Input) -> void
			{
				// Each worker owns a disjoint range. Compact serial work into its consumed prefix.
				NumDeferred = 0;
				for (const auto Handle : Input)
				{
					auto* Object = Handle.Resolve();
					if (!Object) continue;
					bEliminated = false;
					if (!Private::FGCReferenceSchemaRegistry::TryVisitInParallel(*Object, *this, Clears))
					{
						Input[NumDeferred++] = Handle;
						continue;
					}
					MarkOuter(*Object, EMarkPolicy::LiveOnly);
					if (bEliminated) ChangedOwners.push_back(Handle);
				}
			}
		};

		struct FMarkSlice
		{
			double Start;
			double Limit;
			bool Resuming = IsIncrementalReachabilityAnalysisPending();
			bool AllowParallel = GCycle.CanRunParallel();

			auto IsIncremental() const -> bool { return Limit > 0.0; }
			auto Expired() const -> bool { return IsIncremental() && FTime::Seconds() - Start >= Limit; }
		};

		// An absent limit drains synchronously. Zero still admits one unit per slice.
		struct FPurgeSlice
		{
			std::optional<double> Limit;
			double Start = FTime::Seconds();
			bool Started = false;

			auto Take() -> bool { return Take(Limit); }

			auto Take(std::optional<double> Budget) -> bool
			{
				if (Started && Budget && FTime::Seconds() - Start >= *Budget) return false;
				Started = true;
				return true;
			}
		};
	}

	namespace Private
	{
		class FReachabilityAnalysis final : public FMarkCollector
		{
		public:
			EObjectFlags RetentionFlags = EObjectFlags::NoFlags;

			auto RequestFinalReferenceScan() -> void override { bRescan = true; }

			auto SeedRoots(EObjectFlags KeepFlags) -> void;

			auto NotifyChanges() const -> void
			{
				std::vector<DObject*> Owners;
				Owners.reserve(ChangedOwners.size());
				for (auto Handle : ChangedOwners)
					if (auto* Object = Handle.Resolve()) Owners.push_back(Object);
				if (!Owners.empty()) OnObjectReferencesEliminated().Broadcast(Owners);
			}

			auto Drain(const FMarkSlice& Slice) -> bool
			{
				TGuardValue TraceScope(ActiveMarker, this);
				// Only owners visited before this slice could have changed between slices.
				const size_t PreviousOwners = FinalOwners.size();
				if (!DrainWork(Slice)) return false;
				if (!Slice.Resuming) return true;

				ReviewNativeReferences(PreviousOwners);
				// Review itself may exhaust the budget or publish more work.
				if (!HasWork()) return true;
				return !Slice.Expired() && DrainWork(Slice);
			}

		private:
			auto HasWork() const -> bool { return !Deferred.empty() || !Pending.empty(); }

			auto DrainWork(const FMarkSlice& Slice) -> bool
			{
				// Even a slice spent seeding roots must make progress before yielding.
				const bool Incremental = Slice.IsIncremental();
				do
				{
					if (!Deferred.empty()) TraceSerial(Deferred, Incremental);
					else if (Pending.empty()) return true;
					else if (Slice.AllowParallel && bAllowElimination && Pending.size() >= 128)
						TraceParallel(Incremental);
					else TraceSerial(Pending, Incremental);
				} while (!Slice.Expired());
				return !HasWork();
			}

			auto TraceSerial(std::vector<FMarkHandle>& Queue, bool Incremental) -> void
			{
				const auto Handle = Queue.back();
				Queue.pop_back();
				if (auto* Object = Handle.Resolve())
				{
					MarkOuter(*Object, EMarkPolicy::LiveOnly);
					FOwner Owner{Handle};
					Visit(Object, Owner);
					if (bRescan && Incremental) FinalOwners.push_back(Owner);
				}
			}

			auto ReviewNativeReferences(size_t PreviousOwners) -> void
			{
				Private::AddFunctionParameterReferences(*this);
				for (auto& Owner : std::span(FinalOwners).first(PreviousOwners))
					if (auto* Object = Owner.Handle.Resolve())
						Visit(Object, Owner);
			}

			auto TraceParallel(bool Incremental) -> void
			{
				constexpr size_t BlockSize = 32;
				const size_t Count = std::min<size_t>(Pending.size(), Incremental ? 512 : 4096);
				const size_t Begin = Pending.size() - Count;
				const size_t NumBlocks = (Count + BlockSize - 1) / BlockSize;
				if (Blocks.size() < NumBlocks) Blocks.resize(NumBlocks);

				auto Input = std::span(Pending).subspan(Begin);
				Tasks::ParallelFor("GC.Reachability", NumBlocks, [&](size_t Index) {
					const size_t Offset = Index * BlockSize;
					Blocks[Index].Trace(Input.subspan(Offset, std::min(BlockSize, Count - Offset)));
				});
				for (size_t I = 0; I < NumBlocks; ++I)
					Deferred.append_range(Input.subspan(I * BlockSize, Blocks[I].NumDeferred));
				Pending.resize(Begin);
				auto Merge = [](auto& Destination, auto& Source) {
					Destination.append_range(Source);
					Source.clear();
				};
				for (size_t I = 0; I < NumBlocks; ++I)
				{
					auto& Block = Blocks[I];
					// Consume all borrowed slots before callbacks or a slice boundary can move them.
					Block.Clears.Apply();
					Merge(ChangedOwners, Block.ChangedOwners);
					Merge(Pending, Block.Pending);
				}
			}

			struct FOwner
			{
				FMarkHandle Handle;
				bool Reported = false;
			};

			auto Visit(DObject* Object, FOwner& Owner) -> void
			{
				bEliminated = false;
				bRescan = false;
				Object->AddReferencedObjects(*this);
				if (bEliminated && !Owner.Reported)
				{
					ChangedOwners.push_back(Owner.Handle);
					Owner.Reported = true;
				}
			}

			bool bRescan = false;
			std::vector<FMarkBlock> Blocks;
			std::vector<FMarkHandle> Deferred;
			std::vector<FOwner> FinalOwners;
		};
	}

	namespace
	{
		std::optional<Private::FReachabilityAnalysis> GMarker;

		auto CurrentMarker() -> Private::FReachabilityAnalysis*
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
		GMarker->Mark(this, FDObjectItem::EMarkPolicy::IncludeGarbage);
	}

	auto Private::MarkNewObject(uint32 Index, FDObjectItem& Item) -> void
	{
		GMarker->Mark(Index, Item, FDObjectItem::EMarkPolicy::IncludeGarbage);
	}

	auto Private::MarkNewKeepFlags(DObject* Object, EObjectFlags Added) -> void
	{
		if (EnumHasAnyFlags(Added, GMarker->RetentionFlags)) GMarker->Mark(Object, FDObjectItem::EMarkPolicy::LiveOnly);
	}

	auto Private::FReachabilityAnalysis::SeedRoots(EObjectFlags KeepFlags) -> void
	{
		RetentionFlags = KeepFlags | EObjectFlags::Intrinsic;
		// The previous purge completed before this flip. Newly bound slots have
		// neither mark, so they cannot inherit reachability from a prior cycle.
		auto& Alternate = GDObjectArray.AlternateReachable;
		Alternate.store(!Alternate.load(std::memory_order_relaxed), std::memory_order_relaxed);

		auto& Slots = GDObjectArray.Slots;
		auto& Candidates = GDObjectArray.RootIndices;
		// Partition the retained prefix into ordinary roots and other candidates.
		// Workers can drop pins but only the game thread can add candidates.
		size_t Ordinary = 0;
		size_t Kept = 0;
		const bool KeepStandalone = EnumHasAnyFlags(KeepFlags, EObjectFlags::Standalone);
		for (size_t Read = 0; Read < Candidates.size(); ++Read)
		{
			const uint32 Index = Candidates[Read];
			auto& Item = Slots[Index];
			auto* Object = Item.Object;
			const auto State = Item.GetRootState();
			bool IsOrdinary = false;
			if (State.Pinned)
			{
				// Before ordinary roots enter the queue, every mark implies pin closure.
				if (Mark(Index, Item, EMarkPolicy::IncludeGarbage) == EMarkResult::Marked)
					while (MarkOuter(*Object, EMarkPolicy::IncludeGarbage)) Object = Object->GetOuter();
			}
			else
			{
				const bool Standalone = Object && Object->HasAnyObjectFlags(EObjectFlags::Standalone);
				IsOrdinary = Object && (State.Rooted || (Standalone && KeepStandalone) || IsPermanentObject(Object));
				if (!IsOrdinary && !Standalone)
				{
					Slots.RootCandidate(Index) = false;
					continue;
				}
			}

			if (Kept != Read) Candidates[Kept] = Index;
			if (IsOrdinary)
			{
				if (Ordinary != Kept) std::swap(Candidates[Ordinary], Candidates[Kept]);
				++Ordinary;
			}
			++Kept;
		}
		Candidates.resize(Kept);

		AddFunctionParameterReferences(*this);
		for (uint32 Index : std::span(Candidates).first(Ordinary))
			Mark(Index, Slots[Index], EMarkPolicy::LiveOnly);

		const auto OtherFlags = KeepFlags & ~(EObjectFlags::Standalone | EObjectFlags::Intrinsic);
		if (OtherFlags != EObjectFlags::NoFlags)
		{
			for (DObject* Object : GDObjectArray.Objects.View())
				if (Object->HasAnyObjectFlags(OtherFlags)) Mark(Object, EMarkPolicy::LiveOnly);
		}
	}

	auto DObject::TryAddRef() const -> bool
	{
		// Only raw acquisitions can create a root. Reject workers before reading object state.
		if ((GIsGameThreadIdInitialized && !IsInGameThread()) || FDObjectArray::IsExitPurge()
			|| (GIsGarbageCollecting && !ActiveMarker)) return false;
		auto* Item = GDObjectArray.FindLiveSlot(this);
		if (!Item || GDObjectArray.IsReconstructingObject(this)) return false;
		if (Item->AddRef() != 1) return true;

		GDObjectArray.TrackRootCandidate(InternalIndex);
		// The initial snapshot has already been seeded. Trace the new root and
		// its full Outer chain before the worklist can close.
		if (auto* Marker = CurrentMarker())
		{
			Marker->Mark(InternalIndex, *Item, FDObjectItem::EMarkPolicy::IncludeGarbage);
			for (auto* Outer = GetOuter(); Outer; Outer = Outer->GetOuter())
				Marker->Mark(Outer, FDObjectItem::EMarkPolicy::IncludeGarbage);
		}
		return true;
	}

	auto DObject::SetInternalFlags(EObjectInternalFlags InFlags) -> void
	{
		require(!EnumHasAnyFlags(InFlags, EObjectInternalFlags::Garbage));
		const bool bRoot = EnumHasAnyFlags(InFlags, EObjectInternalFlags::RootSet);
		if (bRoot) CheckObjectThread();
		auto* Item = bRoot ? GDObjectArray.FindSlot(this) : &GDObjectArray.GetSlotChecked(this);
		if (!Item) return;
		// Root eligibility applies only to the root bit in a combined update.
		if (bRoot && (IsTemplateObject() || !GDObjectArray.IsLive(*Item) || EnumHasAnyFlags(InFlags, PendingKillFlags)))
		{
			InFlags &= ~EObjectInternalFlags::RootSet;
			if (InFlags == EObjectInternalFlags::None) return;
		}
		const auto Added = Item->SetFlags(InFlags);
		// Direct BeginDestroy can invalidate captured exports outside a GC cycle.
		if (EnumHasAnyFlags(Added, PendingKillFlags)) ++GDObjectArray.Revision;
		if (!EnumHasAnyFlags(Added, EObjectInternalFlags::RootSet)) return;

		GDObjectArray.TrackRootCandidate(InternalIndex);
		if (auto* Marker = CurrentMarker())
			Marker->Mark(InternalIndex, *Item, FDObjectItem::EMarkPolicy::LiveOnly);
	}

	auto DObject::ClearInternalFlags(EObjectInternalFlags InFlags) -> void
	{
		require(!EnumHasAnyFlags(InFlags, EObjectInternalFlags::Garbage));
		if (!EnumHasAnyFlags(InFlags, EObjectInternalFlags::RootSet))
		{
			GDObjectArray.GetSlotChecked(this).ClearFlags(InFlags);
			return;
		}

		CheckObjectThread();
		// Removal is valid during retirement. The next root scan prunes stale candidates.
		if (auto* Item = GDObjectArray.FindSlot(this)) Item->ClearFlags(InFlags);
	}

	auto AddToRoot(DObject* Object) -> void
	{
		if (Object) Object->SetInternalFlags(EObjectInternalFlags::RootSet);
	}

	auto RemoveFromRoot(DObject* Object) -> void
	{
		if (Object) Object->ClearInternalFlags(EObjectInternalFlags::RootSet);
	}

	auto FDObjectArray::MarkGarbage(FDObjectItem& Item, bool bAllowTemplate) -> void
	{
		auto* Object = Item.Object;
		const auto Flags = GetInternalFlags(Item);
		if (EnumHasAnyFlags(Flags, EObjectInternalFlags::Garbage) || Private::IsPermanentObject(Object)
			|| (Object->IsTemplateObject() && !bAllowTemplate)) return;
		// After mark closure an explicit request can precede the purge cursor.
		if (EnumHasAnyFlags(Flags, EObjectInternalFlags::Unreachable))
			if (auto* Owner = Object->GetPackage(); Owner && Owner != Object) Owner->RetireDiskExport(Item);
		CommitGarbage(Item, Flags);
	}

	auto FDObjectArray::CommitGarbage(FDObjectItem& Item, EObjectInternalFlags Flags) -> void
	{
		auto* Object = Item.Object;
		requiref(!EnumHasAnyFlags(Flags, EObjectInternalFlags::RootSet), "RemoveFromRoot before marking garbage.");

		// Publish the complete state before export removal can notify observers.
		Item.SetFlags(EObjectInternalFlags::Garbage);
		++GarbageObjectCount;
		++Revision;
		if (auto* Package = Object->GetExportPackage())
		{
			Package->UnregisterTopLevelAsset(Object, EnumHasAnyFlags(Flags, EObjectInternalFlags::Unreachable));
			Package->NotifyExportsChanged();
		}
		NotifyPackageVisibilityChanged(Cast<DPackage>(Object));
		NotifyObjectReferencesInvalidated(*Object);
	}

	auto MarkAsGarbage(DObject* Object) -> void
	{
		if (Object) Object->MarkAsGarbage();
	}

	auto DObject::MarkAsGarbage() -> void
	{
		CheckObjectThread();
		if (auto* Item = GDObjectArray.FindSlot(this)) GDObjectArray.MarkGarbage(*Item);
	}

	auto DObject::ClearGarbage() -> void
	{
		CheckObjectThread();
		if (IsGarbageCollecting() || IsTemplateObject()) return;
		auto* Item = GDObjectArray.FindSlot(this);
		if (!Item) return;
		const auto Flags = GDObjectArray.GetInternalFlags(*Item);
		if (!EnumHasAnyFlags(Flags, EObjectInternalFlags::Garbage)
			|| EnumHasAnyFlags(Flags, EObjectInternalFlags::Unreachable | EObjectInternalFlags::BeginDestroyed | EObjectInternalFlags::FinishDestroyed)) return;

		// A name or map collision must leave the object retired and invisible.
		auto* Package = GetExportPackage();
		if (Package && !Package->RegisterTopLevelAsset(this)) return;
		Item->ClearFlags(EObjectInternalFlags::Garbage);
		GDObjectArray.RemoveGarbage();
		++GDObjectArray.Revision;
		if (Package) Package->NotifyExportsChanged();
		NotifyPackageVisibilityChanged(Cast<DPackage>(this));
	}

	auto MarkObjectHierarchyAsGarbage(DObject* RootObject) -> void
	{
		CheckObjectThread();
		auto* Root = GDObjectArray.FindSlot(RootObject);
		if (!Root || RootObject->IsTemplateObject()) return;

		// Marking changes flags/counters only, so the Outer index remains stable.
		// Follow its sibling back-pointers instead of allocating rollback storage or
		// recursing on a potentially deep partially constructed hierarchy.
		DObject* Current = RootObject;
		for (;;)
		{
			GDObjectArray.MarkGarbage(Current == RootObject ? *Root : GDObjectArray.GetSlotChecked(Current));
			const auto Children = GDObjectArray.ChildrenOf(Current);
			if (!Children.empty())
			{
				Current = Children.front();
				continue;
			}
			while (Current != RootObject)
			{
				const auto NextIndex = static_cast<size_t>(GDObjectArray.Indexed(Current).Data.OuterIndex) + 1;
				Current = Current->GetOuter();
				const auto Siblings = GDObjectArray.ChildrenOf(Current);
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

		auto MarkTemplateObjectHierarchyAsGarbage(DObject* RootObject) -> void
		{
			CheckObjectThread();
			if (!RootObject || !GDObjectArray.Contains(RootObject) || !RootObject->IsTemplateObject()) return;

			for (auto* Object : GDObjectArray.GetObjectHierarchy(RootObject, EObjectQueryScope::IncludeUnpublished, true))
				GDObjectArray.MarkGarbage(GDObjectArray.GetSlotChecked(Object), true);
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
			return Private::ReleaseClassDefaultObjectsForBatch(std::move(Classes));
		}
	}

	auto ReleaseClassDefaultObjects() -> void
	{
		CheckObjectThread();
		(void)ReleaseMatchingClassDefaultObjects([](const DClass*) { return true; });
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
		std::vector<DObject*> Order;

		auto Start() -> void
		{
			check(Order.empty());
			MaskBase = WindowEnd = 0;
			ChainBegin = ReverseEnd = 0;
			End = GDObjectArray.Slots.Num();
			Alternate = GDObjectArray.AlternateReachable.load(std::memory_order_relaxed);
			++GDObjectArray.ReachabilityEpoch;
			GDObjectArray.bGatheringUnreachable = true;
		}

		auto Advance(FPurgeSlice& Slice, std::optional<double> Budget) -> bool
		{
			if (!GDObjectArray.bGatheringUnreachable) return true;
			while (MaskBase < End)
			{
				if (!Slice.Take(Budget)) return false;
				if (MaskBase == WindowEnd) ScanWindow();
				else OrderBatch();
			}
			GDObjectArray.bGatheringUnreachable = false;
			return true;
		}

	private:
		static constexpr auto Classified = EObjectInternalFlags::Reachable | EObjectInternalFlags::Unreachable;
		static constexpr uint32 MasksPerWindow = 128;
		static constexpr uint32 SlotsPerMask = 64;
		static constexpr uint32 WindowSize = MasksPerWindow * SlotsPerMask;
		std::array<uint64, MasksPerWindow> Masks;
		uint32 MaskBase = 0;
		uint32 WindowEnd = 0;
		uint32 End = 0;
		bool Alternate = false;

		// Only the unfinished suffix of Order can be in child-first order.
		size_t ChainBegin = 0;
		size_t ReverseEnd = 0;

		auto ScanWindow() -> void
		{
			const uint32 Size = std::min(End - MaskBase, WindowSize);
			WindowEnd = MaskBase + Size;
			const uint32 Count = (Size + SlotsPerMask - 1) / SlotsPerMask;
			static_assert(FChunkedFixedDObjectArray::NumElementsPerChunk % WindowSize == 0);
			const auto Window = GDObjectArray.Slots.ItemsInChunk(MaskBase, Size);
			std::array<uint8, MasksPerWindow> Retained;
			auto Scan = [this, Window, &Retained](uint64 Block) {
				uint64 Candidates = 0;
				uint8 Kept = 0;
				const uint32 Offset = static_cast<uint32>(Block) * SlotsPerMask;
				for (uint32 Bit = 0; Bit < std::min<size_t>(SlotsPerMask, Window.size() - Offset); ++Bit)
				{
					const auto& Item = Window[Offset + Bit];
					if (!Item.Object) continue;
					const auto Flags = Item.GetFlags(Alternate);
					if (!EnumHasAnyFlags(Flags, Classified))
						Candidates |= uint64{1} << Bit;
					else if (EnumHasAllFlags(Flags, EObjectInternalFlags::Reachable | EObjectInternalFlags::Garbage))
						++Kept;
				}
				Masks[Block] = Candidates;
				Retained[Block] = Kept;
			};
			if (Count >= 32 && GCycle.CanRunParallel())
				Tasks::ParallelFor("GC.GatherUnreachable", Count, 4, Scan);
			else
				for (uint32 Block = 0; Block < Count; ++Block) Scan(Block);

			for (uint32 Block = 0; Block < Count; ++Block)
				GLastGarbageCollectionStats.RetainedGarbageCount += Retained[Block];
		}

		auto TryAppend(FDObjectItem& Item) -> bool
		{
			// An earlier chain can claim an ancestor still present in a window mask.
			if (Item.SetFlags(EObjectInternalFlags::Unreachable) == EObjectInternalFlags::None) return false;
			check(!Private::IsPermanentObject(Item.Object));
			Order.push_back(Item.Object);
			return true;
		}

		auto StartChain() -> bool
		{
			auto& Mask = Masks[(MaskBase % WindowSize) / SlotsPerMask];
			if (!Mask)
			{
				MaskBase += std::min(SlotsPerMask, WindowEnd - MaskBase);
				return false;
			}
			auto& Item = GDObjectArray.Slots[MaskBase + std::countr_zero(Mask)];
			Mask &= Mask - 1;
			return TryAppend(Item);
		}

		auto AppendOuter() -> bool
		{
			const DObject* Child = Order.back();
			if (Child->OuterIndexOrAlignment >= End) return false;
			auto& Parent = GDObjectArray.Slots[Child->OuterIndexOrAlignment];
			// Compare identity without dereferencing an expired native host.
			return Parent.Object == Child->GetOuter()
				&& !EnumHasAnyFlags(Parent.GetFlags(Alternate), Classified)
				&& TryAppend(Parent);
		}

		auto OrderBatch() -> void
		{
			// Keep the current mask until its last candidate's chain is ordered.
			constexpr size_t BatchSize = 64;
			for (size_t Work = 0; Work < BatchSize && MaskBase < WindowEnd; ++Work)
			{
				if (ChainBegin == Order.size() && !StartChain()) continue;
				if (!ReverseEnd)
				{
					if (AppendOuter()) continue;
					ReverseEnd = Order.size();
				}

				auto Chain = std::span(Order).subspan(ChainBegin, ReverseEnd - ChainBegin);
				if (Chain.size() / 2 > BatchSize)
				{
					std::swap_ranges(Chain.begin(), Chain.begin() + BatchSize, Chain.rbegin());
					ChainBegin += BatchSize;
					ReverseEnd -= BatchSize;
					break;
				}
				if (Chain.size() > 1) std::ranges::reverse(Chain);
				ChainBegin = Order.size();
				ReverseEnd = 0;
			}
			GLastGarbageCollectionStats.CandidateObjectCount = Order.size();
		}
	};

	namespace
	{
		enum class EPurgePhase { Gather, Notify, Begin, Finish, Detach, Delete, Idle };
		enum class EPurgeTarget { Unhash, Destroy };
	}

	namespace Private
	{
		struct FObjectPurge
		{
			EPurgePhase Phase = EPurgePhase::Idle;
			FUnreachableObjectGather Gather;
			size_t Index = 0;
			std::deque<DObject*> Waiting;

			auto Start() -> void
			{
				check(Phase == EPurgePhase::Idle);
				Gather.Start();
				Phase = EPurgePhase::Gather;
			}

			auto IsUnhashPending() const -> bool { return Phase < EPurgePhase::Finish; }

			auto Unhash(FPurgeSlice& Slice) -> void
			{
				const auto& Options = GCycle.Options;
				if (Phase == EPurgePhase::Gather)
				{
					auto Budget = GCycle.CanDeferGather() ? Slice.Limit : std::nullopt;
					if (Budget && Options.GatherTimeLimit > 0)
						Budget = std::min(*Budget, Options.GatherTimeLimit);
					if (!Gather.Advance(Slice, Budget) || !Retire(Slice, Budget)) return;
					Index = 0;
					Phase = EPurgePhase::Notify;
				}

				const auto Budget = Options.bIncrementalBeginDestroyEnabled ? Slice.Limit : std::nullopt;
				auto& Order = Gather.Order;
				if (Phase == EPurgePhase::Notify)
				{
					// Detach every render binding before the first resource release.
					constexpr size_t NotificationBatchSize = 256;
					while (Index < Order.size())
					{
						if (!Slice.Take(Budget)) return;
						const size_t Remaining = Order.size() - Index;
						const size_t Count = Budget ? std::min(Remaining, NotificationBatchSize) : Remaining;
						OnObjectsPendingDestruction().Broadcast(std::span<DObject* const>(Order).subspan(Index, Count));
						Index += Count;
					}
					Index = 0;
					Phase = EPurgePhase::Begin;
				}

				while (Index < Order.size())
				{
					if (!Slice.Take(Budget)) return;
					// Shutdown may already have routed BeginDestroy before this sweep.
					auto* Object = Order[Index++];
					if (!Object->HasAnyInternalFlags(EObjectInternalFlags::BeginDestroyed))
						Private::BeginObjectDestroy(Object);
				}
				Phase = EPurgePhase::Finish;
			}

			auto Destroy(FPurgeSlice& Slice) -> void
			{
				auto& Order = Gather.Order;
				if (Phase == EPurgePhase::Finish)
				{
					if (!Finish(Slice)) return;
					Index = Order.size();
					Phase = EPurgePhase::Detach;
				}
				// Free every slot before the first destructor, then destroy children first.
				if (Phase == EPurgePhase::Detach)
				{
					while (Index)
					{
						if (!Slice.Take()) return;
						if (GDObjectArray.TryDetachForPurge(Order[Index - 1])) --Index;
					}
					Phase = EPurgePhase::Delete;
				}
				while (!Order.empty())
				{
					if (!Slice.Take()) return;
					FDObjectArray::DestroyDetachedObject(Order.back());
					Order.pop_back();
				}
				Phase = EPurgePhase::Idle;
			}

		private:
			auto Retire(FPurgeSlice& Slice, std::optional<double> Budget) -> bool
			{
				// Cache only adjacent parent/child lookups within this slice.
				DPackage* Package = nullptr;
				DObject* Previous = nullptr;
				while (Index < Gather.Order.size())
				{
					if (!Slice.Take(Budget)) return false;
					auto* Object = Gather.Order[Index++];
					auto& Item = GDObjectArray.GetSlotChecked(Object);
					const auto Flags = Item.GetFlags();
					if (EnumHasAnyFlags(Flags, EObjectInternalFlags::Garbage))
					{
						Previous = nullptr;
						continue;
					}
					if (!Previous || Object->GetOuter() != Previous) Package = Object->GetPackage();
					if (Package && Package != Object)
						Package->RetireDiskExport(Item);
					if (!Object->IsTemplateObject()) GDObjectArray.CommitGarbage(Item, Flags);
					Previous = Object;
				}
				return true;
			}

			auto Finish(FPurgeSlice& Slice) -> bool
			{
				// A limited slice retries only objects already blocked on entry.
				size_t Retries = Waiting.size();
				while (Index)
				{
					if (!Slice.Take()) return false;
					auto* Object = Gather.Order[--Index];
					if (!Private::TryFinishObjectDestroy(Object)) Waiting.push_back(Object);
				}
				while (!Waiting.empty())
				{
					if (!Retries)
					{
						if (Slice.Limit) return false;
						std::this_thread::yield();
						Retries = Waiting.size();
					}
					if (!Slice.Take()) return false;
					--Retries;
					auto* Object = Waiting.front();
					Waiting.pop_front();
					if (!Private::TryFinishObjectDestroy(Object)) Waiting.push_back(Object);
				}
				return true;
			}
		};
	}

	namespace
	{
		Private::FObjectPurge GPurge;

		auto PurgeGarbage(std::optional<double> Limit, EPurgeTarget Target = EPurgeTarget::Destroy) -> void
		{
			if (GPurge.Phase == EPurgePhase::Idle) return;
			FPurgeSlice Slice{Limit};
			if (GPurge.IsUnhashPending()) GPurge.Unhash(Slice);
			if (Target == EPurgeTarget::Destroy && !GPurge.IsUnhashPending()) GPurge.Destroy(Slice);
			GCycle.Purge.Record(Slice.Start);
			if (GPurge.Phase != EPurgePhase::Idle) return;
			DURIN_INFO_CATEGORY(
				"GC",
				"Collected: {:.2f} ms (mark {:.2f}, max {:.2f}, purge {:.2f}, max {:.2f}) | "
				"objects {} -> {} | garbage={} candidates={} retained={}",
				GCycle.Mark.TotalMilliseconds + GCycle.Purge.TotalMilliseconds,
				GCycle.Mark.TotalMilliseconds, GCycle.Mark.MaxMilliseconds,
				GCycle.Purge.TotalMilliseconds, GCycle.Purge.MaxMilliseconds,
				GCycle.InitialObjectCount, GDObjectArray.GetNum(), GCycle.InitialGarbageCount,
				GLastGarbageCollectionStats.CandidateObjectCount, GLastGarbageCollectionStats.RetainedGarbageCount);
		}
	}

	auto ConfigureGarbageCollection(FGarbageCollectionOptions Options) -> FGarbageCollectionOptions
	{
		CheckObjectThread();
		Options.ReachabilityTimeLimit = std::max(0.0, Options.ReachabilityTimeLimit);
		Options.GatherTimeLimit = std::max(0.0, Options.GatherTimeLimit);
		return std::exchange(GConfiguredOptions, Options);
	}

	auto Private::IsObjectRetirementPending() -> bool
	{
		CheckObjectThread();
		return GPurge.Phase == EPurgePhase::Gather;
	}

	auto IsIncrementalUnhashPending() -> bool
	{
		CheckObjectThread();
		return GPurge.IsUnhashPending();
	}

	auto UnhashUnreachableObjects(bool bUseTimeLimit, double TimeLimit) -> bool
	{
		if (!IsIncrementalUnhashPending()) return false;
		if (GDObjectArray.IsReconstructingObjects()) return true;
		const FGarbageCollectionScope CollectionScope;
		PurgeGarbage(bUseTimeLimit ? std::optional(TimeLimit) : std::nullopt, EPurgeTarget::Unhash);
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
		PurgeGarbage(bUseTimeLimit ? std::optional(TimeLimit) : std::nullopt);
	}

	auto TryCollectGarbage(EObjectFlags KeepFlags, bool bPerformFullPurge) -> bool
	{
		if (!Private::IsObjectOwnerThread() || IsGarbageCollecting() || GDObjectArray.IsReconstructingObjects()
			|| !Private::SuspendLoadingAccess(false)) return false;
		struct FResume { ~FResume() { Private::ResumeLoadingAccess(); } } Resume;
		CollectGarbage(KeepFlags, bPerformFullPurge);
		return true;
	}

	enum class ECollectionMode { Configured, SynchronousMark, FullPurge };

	static auto AdvanceReachability(double Start, ECollectionMode Mode,
		const std::function<void()>& PostReachability) -> void
	{
		const double Limit = Mode == ECollectionMode::Configured ? GCycle.Options.ReachabilityTimeLimit : 0.0;
		const FMarkSlice Slice{Start, Limit};
		if (!Slice.Resuming && Slice.IsIncremental())
			Private::GIsIncrementalReachabilityPending.store(true, std::memory_order_relaxed);

		auto& Marker = *GMarker;
		const bool Complete = Marker.Drain(Slice);
		GCycle.Mark.Record(Start);
		if (!Complete) return;

		Private::GIsIncrementalReachabilityPending.store(false, std::memory_order_relaxed);
		GLastGarbageCollectionStats = {
			.CollectionSerial = GLastGarbageCollectionStats.CollectionSerial + 1,
			.CollectionFrame = GFrameCounter};
		Marker.NotifyChanges();
		GMarker.reset();
		if (PostReachability) PostReachability();
		GPurge.Start();
		const bool bPerformFullPurge = Mode == ECollectionMode::FullPurge;
		if (bPerformFullPurge || !GCycle.CanDeferGather())
			PurgeGarbage(bPerformFullPurge ? std::nullopt : std::optional(DefaultPurgeTimeLimit));
		GLastGarbageCollectionStats.CollectionTime = FTime::Seconds();
		GLastGarbageCollectionStats.ObjectCountAfterCollection = GDObjectArray.GetNum();
	}

	static auto ResumeReachability(ECollectionMode Mode) -> void
	{
		CheckObjectThread();
		if (!IsIncrementalReachabilityAnalysisPending() || GDObjectArray.IsReconstructingObjects()) return;
		const FGarbageCollectionScope CollectionScope;
		AdvanceReachability(FTime::Seconds(), Mode, {});
	}

	auto PerformIncrementalReachabilityAnalysis() -> void
	{
		ResumeReachability(ECollectionMode::Configured);
	}

	auto FinalizeIncrementalReachabilityAnalysis() -> void
	{
		ResumeReachability(ECollectionMode::SynchronousMark);
	}

	static auto StartCollection(EObjectFlags KeepFlags, ECollectionMode Mode,
		const std::function<void()>& PostReachability) -> void
	{
		CheckObjectThread();
		const bool bPerformFullPurge = Mode == ECollectionMode::FullPurge;
		if (GDObjectArray.IsReconstructingObjects()) { RequestGarbageCollection(bPerformFullPurge); return; }
		requiref(!IsGarbageCollecting(),
			"CollectGarbage cannot run from collector callbacks; request GC instead.");
		FinalizeIncrementalReachabilityAnalysis();
		const FGarbageCollectionScope CollectionScope;
		if (!GCollectionRequest.value_or(false) || bPerformFullPurge) GCollectionRequest.reset();
		PurgeGarbage(std::nullopt);
		const double Start = FTime::Seconds();
		GCycle = {GConfiguredOptions, GDObjectArray.GetNum(), GetGarbageObjectCount()};
		auto& Marker = GMarker.emplace();
		Marker.SeedRoots(KeepFlags);
		AdvanceReachability(Start, Mode, PostReachability);
	}

	auto CollectGarbage(EObjectFlags KeepFlags, bool bPerformFullPurge) -> void
	{
		StartCollection(KeepFlags, bPerformFullPurge ? ECollectionMode::FullPurge : ECollectionMode::Configured, {});
	}

	auto Private::CollectGarbageWithPostReachability(EObjectFlags KeepFlags, bool bPerformFullPurge,
		const std::function<void()>& PostReachability) -> void
	{
		// The caller owns the callback and may restore package residency in it.
		StartCollection(KeepFlags, bPerformFullPurge ? ECollectionMode::FullPurge : ECollectionMode::SynchronousMark, PostReachability);
	}

	auto GetGarbageObjectCount() -> uint64
	{
		return GDObjectArray.GetGarbageNum();
	}

	auto GetLastGarbageCollectionStats() -> const FGarbageCollectionStats&
	{
		return GLastGarbageCollectionStats;
	}

	auto Private::CheckNoDeferredDestroyObjects(const char* Context) -> void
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

		checkf(false, "{} left object destruction pending.", Context);
	}
}
