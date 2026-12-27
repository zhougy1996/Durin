#include "DObject/DObjectArray.h"

#include "DObject/Class.h"
#include "DObject/DObjectGlobals.h"
#include "DObject/Internal/GarbageCollection.h"
#include "DObject/Object.h"
#include "DObject/ObjectLifecycle.h"
#include "DObject/Package.h"
#include "ObjectDestruction.h"
#include "CoreGlobals.h"
#include "Threading/RunnableThread.h"

namespace Durin
{
	namespace
	{
		constinit std::atomic_bool GExitPurge{false};
	}

	FDObjectArray GDObjectArray;

	FObjectKey::FObjectKey(const DObject* Object)
	{
		if (GIsGameThreadIdInitialized) CheckGameThread();
		*this = GDObjectArray.MakeKey(Object);
	}

	auto FObjectKey::ResolveObjectPtr() const -> DObject*
	{
		if (GIsGameThreadIdInitialized) CheckGameThread();
		auto* Object = GDObjectArray.Resolve(*this);
		return Object && !Object->IsPendingKill() ? Object : nullptr;
	}

	auto FDObjectArray::FindSlot(const DObject* Object) const -> const FDObjectItem*
	{
		if (!Object || Object->InternalIndex >= Slots.Num()) return nullptr;
		const auto& Slot = Slots[Object->InternalIndex];
		return Slot.Object == Object ? &Slot : nullptr;
	}

	auto FDObjectArray::FindSlot(const DObject* Object) -> FDObjectItem*
	{
		return const_cast<FDObjectItem*>(std::as_const(*this).FindSlot(Object));
	}

	auto FDObjectArray::Contains(const DObject* Object) const -> bool
	{
		return FindSlot(Object) != nullptr;
	}

	auto FDObjectArray::GetSlotChecked(const DObject* Object) -> FDObjectItem&
	{
		auto* Slot = FindSlot(Object);
		require(Slot);
		return *Slot;
	}

	auto FDObjectArray::GetStrongReferenceCount(const DObject* Object) -> uint32
	{
		return GetSlotChecked(Object).GetRefCount();
	}

	auto FDObjectArray::MarkRootAsDirty(uint32 Index) -> void
	{
		// Multiple producers, one GC consumer. Repeated transitions only need
		// one entry because the consumer reads the current packed state.
		auto& Item = Slots[Index];
		if (Item.RootDirty.exchange(true, std::memory_order_acq_rel))
		{
			// A worker dropping the previous occupant's last pin may have claimed
			// the link but not published it yet. Only the game thread can add a
			// root. Make it visible now and recheck ownership at snapshot time.
			if (GIsGameThreadIdInitialized && IsInGameThread()) RootIndices.insert(Index);
			return;
		}
		Item.NextDirtyRoot = DirtyRootHead.load(std::memory_order_relaxed);
		while (!DirtyRootHead.compare_exchange_weak(Item.NextDirtyRoot, Index, std::memory_order_release,
			std::memory_order_relaxed)) {}
	}

	auto DObject::SetFlags(EObjectFlags Flags) -> void
	{
		const EObjectFlags Added = Flags & ~ObjectFlags;
		ObjectFlags |= Flags;
		if (Added != EObjectFlags::NoFlags && IsIncrementalReachabilityAnalysisPending())
			Private::MarkNewKeepFlags(this, Added);
		if (InternalIndex != InvalidInternalIndex && EnumHasAnyFlags(Added, EObjectFlags::Standalone | EObjectFlags::Intrinsic))
			GDObjectArray.MarkRootAsDirty(InternalIndex);
	}

	auto DObject::ClearFlags(EObjectFlags Flags) -> void
	{
		const EObjectFlags Removed = Flags & ObjectFlags;
		ObjectFlags &= ~Flags;
		if (InternalIndex != InvalidInternalIndex && EnumHasAnyFlags(Removed, EObjectFlags::Standalone | EObjectFlags::Intrinsic))
			GDObjectArray.MarkRootAsDirty(InternalIndex);
	}

	auto FDObjectArray::TryMarkReachable(DObject* Object) -> std::optional<FMarkHandle>
	{
		auto* Slot = FindSlot(Object);
		if (!Slot || !Slot->SetFlags(EObjectInternalFlags::Reachable, AlternateReachable.load(std::memory_order_relaxed)))
			return std::nullopt;
		return FMarkHandle{Object->InternalIndex, Slot->BindingVersion};
	}

	auto DObject::GetInternalFlags() const -> EObjectInternalFlags
	{
		if (InternalIndex == InvalidInternalIndex)
		{
			// Package and native registries may still hold a detached object
			// until its destructor runs in a later slice. Never expose it as live.
			return OuterIndexOrAlignment == InvalidInternalIndex ? EObjectInternalFlags::None :
				EObjectInternalFlags::Unreachable | EObjectInternalFlags::BeginDestroyed | EObjectInternalFlags::FinishDestroyed;
		}
		auto Flags = GDObjectArray.GetSlotChecked(this).GetFlags(GDObjectArray.AlternateReachable.load(std::memory_order_relaxed));
		if (GDObjectArray.bGatheringUnreachable && !EnumHasAnyFlags(Flags, EObjectInternalFlags::Reachable))
			Flags |= EObjectInternalFlags::Unreachable;
		return Flags;
	}

	auto DObject::SetInternalFlags(EObjectInternalFlags InFlags) -> void
	{
		auto& Item = GDObjectArray.GetSlotChecked(this);
		const bool AddRoot = EnumHasAnyFlags(InFlags, EObjectInternalFlags::RootSet) && !Item.GetRootState().Rooted;
		Item.SetFlags(InFlags, GDObjectArray.AlternateReachable.load(std::memory_order_relaxed));
		if (AddRoot) GDObjectArray.MarkRootAsDirty(InternalIndex);
	}

	auto DObject::ClearInternalFlags(EObjectInternalFlags InFlags) -> void
	{
		auto& Item = GDObjectArray.GetSlotChecked(this);
		const bool RemoveRoot = EnumHasAnyFlags(InFlags, EObjectInternalFlags::RootSet) && Item.GetRootState().Rooted;
		if (Item.ClearFlags(InFlags) == 0 && RemoveRoot) GDObjectArray.MarkRootAsDirty(InternalIndex);
	}

	auto FDObjectArray::IsExitPurge() -> bool
	{
		return GExitPurge.load(std::memory_order_acquire);
	}

	auto FDObjectArray::BeginExitPurge() -> void
	{
		// Worker owners must be quiescent before terminal object shutdown.
		GExitPurge.store(true, std::memory_order_release);
		// No future release may touch an allocation. Retire all pins together,
		// keeping the normal destruction and slot-reuse checks intact.
		for (const DObject* Object : Objects)
		{
			auto& Item = GetSlotChecked(Object);
			if (!Item.GetRefCount()) continue;
			Item.RetireExitPins();
			MarkRootAsDirty(Object->InternalIndex);
		}
	}

	auto FDObjectArray::MakeKey(const DObject* Object) const -> FObjectKey
	{
		FObjectKey Key;
		if (const auto* Slot = FindSlot(Object))
		{
			Key.ObjectIndex = Object->InternalIndex;
			Key.ObjectSerialNumber = Slot->ObjectSerialNumber;
		}
		return Key;
	}

	auto FDObjectArray::Resolve(FObjectKey Key) const -> DObject*
	{
		if (Key.IsNull() || Key.ObjectIndex >= Slots.Num()) return nullptr;
		const auto& Slot = Slots[Key.ObjectIndex];
		return Slot.ObjectSerialNumber == Key.ObjectSerialNumber ? Slot.Object : nullptr;
	}

	auto FDObjectArray::Add(DObject* ObjToAdd, std::optional<uint32> ExistingSlot) -> void
	{
		require(ObjToAdd && ObjToAdd->InternalIndex == DObject::InvalidInternalIndex);

		uint32 SlotIndex;
		if (ExistingSlot)
		{
			SlotIndex = *ExistingSlot;
			require(SlotIndex < Slots.Num());
		}
		else if (FreeSlots.empty())
		{
			SlotIndex = Slots.AddSingle();
		}
		else
		{
			SlotIndex = FreeSlots.back();
			FreeSlots.pop_back();
		}

		FDObjectItem& Slot = Slots[SlotIndex];
		require(!Slot.Object && Slot.GetRefCount() == 0);
		Slot.Object = ObjToAdd;
		// A new occupant can be below the suspended gather cursor's high-water mark.
		if (bGatheringUnreachable)
			Slot.SetFlags(EObjectInternalFlags::Reachable, AlternateReachable.load(std::memory_order_relaxed));
		ObjToAdd->InternalIndex = SlotIndex;
		// Constructors can register default subobjects before their Outer is bound.
		if (const auto Children = OuterToObjects.find(ObjToAdd); Children != OuterToObjects.end())
			for (auto* Child : Children->second) Child->OuterIndexOrAlignment = SlotIndex;
		Slot.DenseIndex = static_cast<uint32>(Objects.size());
		Objects.push_back(ObjToAdd);
		AddToOuterIndex(ObjToAdd, Slot);
		HashOuter.emplace(FOuterName{ObjToAdd->GetOuter(), ObjToAdd->GetFName()}, ObjToAdd);
		auto& Instances = ClassToObjects[ObjToAdd->GetClass()];
		Slot.ClassIndex = static_cast<uint32>(Instances.size());
		Instances.push_back(ObjToAdd);
		if (IsIncrementalReachabilityAnalysisPending()) ObjToAdd->MarkAsReachable();
		// During bootstrap the reflected class hierarchy may still be incomplete.
		// Otherwise ordinary allocations need no root work until ownership changes.
		if (!IsDObjectInitialized() || ObjToAdd->HasAnyObjectFlags(EObjectFlags::Standalone)
			|| Private::IsPermanentObject(ObjToAdd))
			MarkRootAsDirty(SlotIndex);
		++Revision;
	}

	auto FDObjectArray::DetachFromSlot(DObject* ObjToRemove) -> uint32
	{
		FDObjectItem& Slot = GetSlotChecked(ObjToRemove);
		require(Slot.GetRefCount() == 0);
		const auto Flags = Slot.GetFlags();
		check(EnumHasAllFlags(Flags, EObjectInternalFlags::BeginDestroyed | EObjectInternalFlags::FinishDestroyed));
		ExtractNameEntry(ObjToRemove);
		RemoveFromOuterIndex(Slot);
		auto ClassIt = ClassToObjects.find(ObjToRemove->GetClass());
		check(ClassIt != ClassToObjects.end());
		RemoveFromBucket(ClassIt->second, Slot, &FDObjectItem::ClassIndex);
		if (ClassIt->second.empty()) ClassToObjects.erase(ClassIt);
		RemoveFromBucket(Objects, Slot, &FDObjectItem::DenseIndex);

		if (EnumHasAnyFlags(Flags, EObjectInternalFlags::Garbage))
		{
			check(GarbageObjectCount > 0);
			--GarbageObjectCount;
		}

		RootIndices.erase(ObjToRemove->InternalIndex);
		Slot.ResetForDetach();
		Slot.Object = nullptr;
		++Revision;
		return std::exchange(ObjToRemove->InternalIndex, DObject::InvalidInternalIndex);
	}

	auto FDObjectArray::DetachForOverwrite(DObject* Object) -> uint32
	{
		const uint32 Index = DetachFromSlot(Object);
		Object->OuterIndexOrAlignment = DObject::InvalidInternalIndex;
		// Repeated replacement by a base class must retain the first allocation's alignment.
		auto& Alignment = Slots[Index].OriginalAllocationAlignment;
		if (!Alignment) Alignment = Object->GetClass()->GetMinAlignment();
		return Index;
	}

	auto FDObjectArray::ReleaseSlot(uint32 SlotIndex) -> uint32
	{
		auto& Slot = Slots[SlotIndex];
		check(!Slot.Object);
		++Slot.ObjectSerialNumber;
		if (Slot.ObjectSerialNumber == 0) Slot.ObjectSerialNumber = 1;
		FreeSlots.push_back(SlotIndex);
		return std::exchange(Slot.OriginalAllocationAlignment, 0);
	}

	auto FDObjectArray::TryDetachForPurge(DObject* Object) -> bool
	{
		// Dead children have already detached. A forcibly garbage Outer can still
		// have live children. Pop from the tail through normal rename so no sibling
		// needs reindexing and no bucket reference survives package callbacks.
		if (const auto It = OuterToObjects.find(Object); It != OuterToObjects.end())
		{
			auto* Child = It->second.back();
			auto* Destination = GetTransientPackage();
			const FName Name = IsObjectNameAvailable(Destination, Child->GetFName(), Child)
				? Child->GetFName() : MakeUniqueObjectName(Destination, Child->GetClass());
			require(Child->LowLevelRename(Name, Destination));
			return false;
		}
		Object->OuterIndexOrAlignment = ReleaseSlot(DetachFromSlot(Object));
		return true;
	}

	auto FDObjectArray::DestroyDetachedObject(DObject* Object) -> void
	{
		// Clear the temporary detached state before user destructor code runs.
		if (const size_t Alignment = std::exchange(Object->OuterIndexOrAlignment, DObject::InvalidInternalIndex))
		{
			Object->~DObject();
			Private::FreeObjectStorage(Object, Alignment);
		}
		else delete Object;
	}

	namespace
	{
		auto MatchesScope(const DObject* Object, EObjectQueryScope Scope) -> bool
		{
			if (Scope == EObjectQueryScope::IncludeUnpublished) return true;
			const auto* Package = Object->GetPackage();
			return (!Package || !Package->IsGraphPrivate())
				&& (Scope != EObjectQueryScope::LiveOnly || !Object->IsTemplateObject());
		}
	}

	auto FDObjectArray::GetObjectsOfClass(const DClass* Class, EObjectQueryScope Scope, bool bIncludeDerivedClasses) const
		-> std::vector<DObject*>
	{
		std::vector<DObject*> Result;
		if (!Class) return Result;
		const auto Append = [&](const std::vector<DObject*>& Instances) {
			for (auto* Object : Instances)
				if ((Scope == EObjectQueryScope::IncludeUnpublished || !Object->IsPendingKill()) && MatchesScope(Object, Scope))
					Result.push_back(Object);
		};
		if (bIncludeDerivedClasses)
		{
			for (const auto& [Type, Instances] : ClassToObjects)
				if (Type && Type->IsChildOf(Class)) Append(Instances);
		}
		else if (const auto It = ClassToObjects.find(Class); It != ClassToObjects.end())
		{
			Result.reserve(It->second.size());
			Append(It->second);
		}
		return Result;
	}

	auto FDObjectArray::GetAll(EObjectQueryScope Scope) const -> std::vector<DObject*>
	{
		if (Scope == EObjectQueryScope::IncludeUnpublished) return Objects;

		std::vector<DObject*> Result;
		Result.reserve(Objects.size());
		for (DObject* Object : Objects)
			if (MatchesScope(Object, Scope)) Result.push_back(Object);
		return Result;
	}

	auto FDObjectArray::GetObjectsWithOuter(
		const DObject* Outer,
		EObjectQueryScope Scope,
		bool bIncludeGarbage
	) const -> std::vector<DObject*>
	{
		const auto It = OuterToObjects.find(Outer);
		if (It == OuterToObjects.end()) return {};

		std::vector<DObject*> Result;
		Result.reserve(It->second.size());
		for (DObject* Object : It->second)
			if ((bIncludeGarbage || !Object->IsGarbage()) && MatchesScope(Object, Scope))
				Result.push_back(Object);
		return Result;
	}

	auto FDObjectArray::GetObjectHierarchy(DObject* Root, EObjectQueryScope Scope, bool bIncludeGarbage) const
		-> std::vector<DObject*>
	{
		if (!Root || !Contains(Root)) return {};
		if (Scope != EObjectQueryScope::IncludeUnpublished)
			if (const auto* Package = Root->GetPackage(); Package && Package->IsGraphPrivate()) return {};

		// The Outer tree is acyclic. Use the snapshot as a queue without copying each child bucket.
		std::vector<DObject*> Result{Root};
		for (size_t Index = 0; Index < Result.size(); ++Index)
			if (const auto It = OuterToObjects.find(Result[Index]); It != OuterToObjects.end())
				Result.append_range(It->second);

		if (!bIncludeGarbage || Scope == EObjectQueryScope::LiveOnly)
			std::erase_if(Result, [&](const DObject* Object) {
				return (!bIncludeGarbage && Object->IsGarbage())
					|| (Scope == EObjectQueryScope::LiveOnly && Object->IsTemplateObject());
			});
		return Result;
	}

	auto FDObjectArray::FindObjectWithOuter(const DObject* Outer, FName Name, EObjectQueryScope Scope) const -> DObject*
	{
		for (auto [It, End] = HashOuter.equal_range({Outer, Name}); It != End; ++It)
		{
			auto* Object = It->second;
			if (!Object->IsGarbage() && MatchesScope(Object, Scope)) return Object;
		}
		return nullptr;
	}

	auto FDObjectArray::FindObjectWithOuter(const DObject* Outer, FName Name, const DObject* Ignore) const -> DObject*
	{
		for (auto [It, End] = HashOuter.equal_range({Outer, Name}); It != End; ++It)
		{
			auto* Object = It->second;
			if (Object == Ignore || Object->HasAnyInternalFlags(EObjectInternalFlags::Unreachable | EObjectInternalFlags::BeginDestroyed)) continue;
			if (Object->IsGarbage() && (!Outer || Name.IsNone() || Object->IsTemplateObject()))
			{
				const auto* Package = Outer ? Outer->GetPackage() : nullptr;
				if (!Package || !Package->IsAssetPackage()) continue;
			}
			// Prepared package roots have their own unpublished namespace.
			const auto* Package = Outer ? nullptr : Object->GetPackage();
			if (!Package || !Package->IsGraphPrivate()) return Object;
		}
		return nullptr;
	}

	auto FDObjectArray::IsObjectNameAvailable(const DObject* Outer, FName Name, const DObject* Ignore) const -> bool
	{
		return !FindObjectWithOuter(Outer, Name, Ignore) && std::ranges::none_of(Reconstructing, [&](const auto& Entry) {
			return Entry.Outer == Outer && Entry.Name == Name && Entry.Object != Ignore;
		});
	}

	auto FDObjectArray::ExtractNameEntry(DObject* Object) -> FNameIndex::node_type
	{
		auto [It, End] = HashOuter.equal_range({Object->GetOuter(), Object->GetFName()});
		while (It != End && It->second != Object) ++It;
		require(It != End);
		return HashOuter.extract(It);
	}

	auto FDObjectArray::UpdateObjectIdentity(DObject* Object, DObject* NewOuter, FName NewName) -> void
	{
		// Reuse the node so committing prepared package names needs no allocation.
		auto Entry = ExtractNameEntry(Object);
		if (Object->OuterPrivate != NewOuter)
		{
			auto& Slot = GetSlotChecked(Object);
			RemoveFromOuterIndex(Slot);
			Object->OuterPrivate = NewOuter;
			if (NewOuter && IsIncrementalReachabilityAnalysisPending()) NewOuter->MarkAsReachable();
			AddToOuterIndex(Object, Slot);
			++Revision;
		}
		if (Object->NamePrivate != NewName) ++NameRevision;
		Object->NamePrivate = NewName;
		Entry.key() = {NewOuter, NewName};
		HashOuter.insert(std::move(Entry));
	}

	auto FDObjectArray::AddToOuterIndex(DObject* Object, FDObjectItem& Slot) -> void
	{
		auto* Outer = Object->GetOuter();
		Object->OuterIndexOrAlignment = Outer ? Outer->InternalIndex : DObject::InvalidInternalIndex;
		auto& ObjectsWithOuter = OuterToObjects[Outer];
		check(Slot.OuterIndex == std::numeric_limits<uint32>::max());
		Slot.OuterIndex = static_cast<uint32>(ObjectsWithOuter.size());
		ObjectsWithOuter.push_back(Object);
	}

	auto FDObjectArray::RemoveFromOuterIndex(FDObjectItem& Slot) -> void
	{
		auto It = OuterToObjects.find(Slot.Object->GetOuter());
		check(It != OuterToObjects.end());
		RemoveFromBucket(It->second, Slot, &FDObjectItem::OuterIndex);
		if (It->second.empty()) OuterToObjects.erase(It);
	}

	auto FDObjectArray::RemoveFromBucket(std::vector<DObject*>& Bucket, FDObjectItem& Slot, uint32 FDObjectItem::* Index) -> void
	{
		const uint32 Position = std::exchange(Slot.*Index, std::numeric_limits<uint32>::max());
		check(Position < Bucket.size() && Bucket[Position] == Slot.Object);
		if (Position != Bucket.size() - 1)
		{
			auto* Moved = Bucket.back();
			Bucket[Position] = Moved;
			GetSlotChecked(Moved).*Index = Position;
		}
		Bucket.pop_back();
	}

	auto FDObjectArray::NotifyObjectMarkedGarbage() -> void
	{
		++GarbageObjectCount;
		++Revision;
	}
}
