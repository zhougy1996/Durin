#include "DObject/ObjectLifecycle.h"

#include "DObject/Class.h"
#include "DObject/DObjectArray.h"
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

		class FReachabilityAnalysis;
		FReachabilityAnalysis* ActiveMarker = nullptr;

		struct FMarkCollector : FReferenceCollector
		{
			using FMarkHandle = FDObjectArray::FMarkHandle;
			std::vector<FMarkHandle> Pending;
			std::vector<FMarkHandle> ChangedOwners;
			bool bAllowElimination = true;
			bool bEliminated = false;

			auto Mark(DObject* Object) -> void
			{
				if (auto Handle = GDObjectArray.TryMarkReachable(Object)) Pending.push_back(*Handle);
			}

			auto MarkLive(DObject* Object) -> void
			{
				if (Object && !Object->IsGarbage()) Mark(Object);
			}

			auto AllowEliminatingReferences(bool bAllow) -> void final { bAllowElimination = bAllow; }
			auto AddReferencedObject(DObject*& Object) -> void final
			{
				if (Object && bAllowElimination && Object->IsGarbage())
				{
					Object = nullptr;
					bEliminated = true;
				}
				else Mark(Object);
			}
		};

		struct FMarkBlock final : FMarkCollector
		{
			size_t NumDeferred = 0;
			Private::FDeferredReferenceClears Clears;

			auto Trace(std::span<FMarkHandle> Input) -> void
			{
				// Each worker owns a disjoint range. Compact serial work into its consumed prefix.
				NumDeferred = 0;
				for (const auto Handle : Input)
				{
					auto* Object = GDObjectArray.ResolveMark(Handle);
					if (!Object) continue;
					bEliminated = false;
					if (!Private::FGCReferenceSchemaRegistry::TryVisitInParallel(*Object, *this, Clears))
					{
						Input[NumDeferred++] = Handle;
						continue;
					}
					MarkLive(Object->GetOuter());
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

		class FReachabilityAnalysis final : public FMarkCollector
		{
		public:
			EObjectFlags RetentionFlags = EObjectFlags::NoFlags;

			auto RequestFinalReferenceScan() -> void override { bRescan = true; }

			auto SeedRoots(EObjectFlags KeepFlags) -> void
			{
				RetentionFlags = KeepFlags | EObjectFlags::Intrinsic;
				const auto Roots = GDObjectArray.BeginReachability(KeepFlags);
				for (DObject* Object : Roots.Pinned) Mark(Object);
				// Only native pins retain marked Outers.
				for (size_t Index = 0; Index < Pending.size(); ++Index)
					Mark(GDObjectArray.ResolveMark(Pending[Index])->GetOuter());

				Private::AddFunctionParameterReferences(*this);
				for (DObject* Object : Roots.Ordinary) MarkLive(Object);
			}

			auto NotifyChanges() const -> void
			{
				std::vector<DObject*> Owners;
				Owners.reserve(ChangedOwners.size());
				for (auto Handle : ChangedOwners)
					if (auto* Object = GDObjectArray.ResolveMark(Handle)) Owners.push_back(Object);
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
				if (auto* Object = GDObjectArray.ResolveMark(Handle))
				{
					MarkLive(Object->GetOuter());
					FOwner Owner{Handle};
					Visit(Object, Owner);
					if (bRescan && Incremental) FinalOwners.push_back(Owner);
				}
			}

			auto ReviewNativeReferences(size_t PreviousOwners) -> void
			{
				Private::AddFunctionParameterReferences(*this);
				for (auto& Owner : std::span(FinalOwners).first(PreviousOwners))
					if (auto* Object = GDObjectArray.ResolveMark(Owner.Handle))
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

		std::optional<FReachabilityAnalysis> GMarker;

		auto CurrentMarker() -> FReachabilityAnalysis*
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
		GMarker->Mark(const_cast<DObject*>(this));
	}

	auto Private::MarkNewKeepFlags(DObject* Object, EObjectFlags Added) -> void
	{
		if (EnumHasAnyFlags(Added, GMarker->RetentionFlags)) GMarker->MarkLive(Object);
	}

	auto FDObjectArray::BeginReachability(EObjectFlags KeepFlags) -> FRootSnapshot
	{
		// The previous purge completed before this flip. Newly bound slots have
		// neither mark, so they cannot inherit reachability from a prior cycle.
		AlternateReachable.store(!AlternateReachable.load(std::memory_order_relaxed), std::memory_order_relaxed);
		uint32 Index = DirtyRootHead.exchange(NoDirtyRoot, std::memory_order_acquire);
		while (Index != NoDirtyRoot)
		{
			auto& Item = Slots[Index];
			auto& Link = Slots.DirtyRoot(Index);
			const uint32 Next = Link.Next;
			// Reopen admission before sampling. A racing change is either
			// observed here or enqueued for the next snapshot.
			Link.Queued.exchange(false, std::memory_order_acq_rel);
			const auto State = Item.GetRootState();
			auto* Object = Item.Object;
			if (Object && (State.Pinned || State.Rooted || Object->HasAnyObjectFlags(EObjectFlags::Standalone)
				|| Private::IsPermanentObject(Object)))
				RootIndices.insert(Index);
			else
				RootIndices.erase(Index);
			Index = Next;
		}

		FRootSnapshot Result;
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
			for (DObject* Object : Objects.View())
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
				Marker->Mark(Current);
	}

	auto AddToRoot(DObject* Object) -> void
	{
		CheckObjectThread();
		if (!IsValid(Object) || Object->IsTemplateObject()) return;
		Object->SetInternalFlags(EObjectInternalFlags::RootSet);
		if (auto* Marker = CurrentMarker()) Marker->MarkLive(Object);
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
			if (!Item.SetFlags(EObjectInternalFlags::Unreachable)) return false;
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
					if (Object->HasAnyInternalFlags(EObjectInternalFlags::Garbage))
					{
						Previous = nullptr;
						continue;
					}
					if (!Previous || Object->GetOuter() != Previous) Package = Object->GetPackage();
					if (Package && Package != Object && Package->IsAssetPackage()
						&& Package->HasAnyInternalFlags(EObjectInternalFlags::Reachable)
						&& Package->HasDiskExport(Object))
						Package->MarkPartiallyLoaded();
					MarkGarbageInternal(Object);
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
		} GPurge;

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
		if (IsGarbageCollecting() || GDObjectArray.IsReconstructingObjects()) return false;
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
