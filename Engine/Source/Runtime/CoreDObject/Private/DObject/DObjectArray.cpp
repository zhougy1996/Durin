#include "DObject/Internal/ObjectLoading.h"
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
		const auto* Slot = GDObjectArray.FindSlot(*this);
		return Slot && GDObjectArray.IsLive(*Slot) ? Slot->Object : nullptr;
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

	auto FDObjectArray::FindSlot(FObjectKey Key) const -> const FDObjectItem*
	{
		if (Key.ObjectIndex >= Slots.Num()) return nullptr;
		const auto& Slot = Slots[Key.ObjectIndex];
		return Slot.ObjectSerialNumber == Key.ObjectSerialNumber && Slot.Object ? &Slot : nullptr;
	}

	auto FDObjectArray::IsLive(const FDObjectItem& Item) const -> bool
	{
		return !EnumHasAnyFlags(GetInternalFlags(Item), DObject::PendingKillFlags);
	}

	auto FDObjectArray::FindLiveSlot(const DObject* Object) -> FDObjectItem*
	{
		auto* Slot = FindSlot(Object);
		return Slot && IsLive(*Slot) ? Slot : nullptr;
	}

	auto IsValid(const DObject* Object) -> bool
	{
		return GDObjectArray.FindLiveSlot(Object) != nullptr;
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

	auto FDObjectArray::TrackRootCandidate(uint32 Index) -> void
	{
		check(!GIsGameThreadIdInitialized || IsInGameThread());
		auto Candidate = Slots.RootCandidate(Index);
		if (Candidate) return;
		RootIndices.push_back(Index);
		Candidate = true;
	}

	auto DObject::SetFlags(EObjectFlags Flags) -> void
	{
		const EObjectFlags Added = Flags & ~ObjectFlags;
		if (Added == EObjectFlags::NoFlags) return;
		const bool bAffectsExports = InternalIndex != InvalidInternalIndex && EnumHasAnyFlags(Added, NonExportFlags);
		auto* Previous = bAffectsExports ? GetExportPackage() : nullptr;
		ObjectFlags |= Flags;
		if (bAffectsExports) ++GDObjectArray.Revision;
		if (IsIncrementalReachabilityAnalysisPending()) Private::MarkNewKeepFlags(this, Added);
		if (InternalIndex != InvalidInternalIndex && EnumHasAnyFlags(Added, EObjectFlags::Standalone | EObjectFlags::Intrinsic))
			GDObjectArray.TrackRootCandidate(InternalIndex);
		// An unreachable object may still be awaiting export withdrawal in Retire.
		if (Previous && !HasAnyInternalFlags(EObjectInternalFlags::Garbage))
		{
			Previous->UnregisterTopLevelAsset(this);
			Previous->NotifyExportsChanged();
		}
	}

	auto DObject::ClearFlags(EObjectFlags Flags) -> void
	{
		const auto Removed = ObjectFlags & Flags;
		ObjectFlags &= ~Flags;
		if (InternalIndex == InvalidInternalIndex || !EnumHasAnyFlags(Removed, NonExportFlags)) return;
		++GDObjectArray.Revision;
		if (auto* Package = GetExportPackage(); Package && !IsGarbage())
		{
			if (Package->RegisterTopLevelAsset(this)) Package->NotifyExportsChanged();
			else ObjectFlags |= Removed & NonExportFlags;
		}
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
		return GDObjectArray.GetInternalFlags(GDObjectArray.GetSlotChecked(this));
	}

	auto FDObjectArray::GetInternalFlags(const FDObjectItem& Item) const -> EObjectInternalFlags
	{
		auto Flags = Item.GetFlags(AlternateReachable.load(std::memory_order_relaxed));
		if (bGatheringUnreachable && !EnumHasAnyFlags(Flags, EObjectInternalFlags::Reachable))
			Flags |= EObjectInternalFlags::Unreachable;
		return Flags;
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
		for (const DObject* Object : Objects.View())
		{
			auto& Item = GetSlotChecked(Object);
			if (!Item.GetRefCount()) continue;
			Item.RetireExitPins();
		}
	}

	auto FDObjectArray::MakeKey(const DObject* Object) const -> FObjectKey
	{
		const auto* Slot = FindSlot(Object);
		return Slot ? MakeKey(*Slot) : FObjectKey{};
	}

	auto FDObjectArray::MakeKey(const FDObjectItem& Item) -> FObjectKey
	{
		FObjectKey Key;
		Key.ObjectIndex = Item.Object->InternalIndex;
		Key.ObjectSerialNumber = Item.ObjectSerialNumber;
		return Key;
	}

	auto FDObjectArray::Resolve(FObjectKey Key) const -> DObject*
	{
		if (!Private::IsObjectOwnerThread()) return {};
		const auto* Slot = FindSlot(Key);
		return Slot ? Slot->Object : nullptr;
	}

	auto FDObjectArray::Add(DObject* ObjToAdd, std::optional<uint32> ExistingSlot) -> void
	{
		require(ObjToAdd && ObjToAdd->InternalIndex == DObject::InvalidInternalIndex);

		// Grow only at registration. Renaming and package publication relink in place.
		if (Objects.View().size() == HashOuter.size())
		{
			HashOuter.assign(std::max<size_t>(64, HashOuter.size() * 2), DObject::InvalidInternalIndex);
			for (auto* Object : Objects.View()) LinkName(Indexed(Object));
		}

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
			Slot.TryMarkReachable(AlternateReachable.load(std::memory_order_relaxed), FDObjectItem::EMarkPolicy::IncludeGarbage);
		ObjToAdd->InternalIndex = SlotIndex;
		// Constructors can register default subobjects before their Outer is bound.
		for (auto* Child : ChildrenOf(ObjToAdd)) Child->OuterIndexOrAlignment = SlotIndex;
		const auto Entry = Indexed(ObjToAdd);
		AddToBucket(Objects, Entry, &FDObjectIndexData::DenseIndex);
		AddToOuterIndex(Entry);
		AddToBucket(ClassToObjects[ObjToAdd->GetClass()], Entry, &FDObjectIndexData::ClassIndex);
		LinkName(Entry);
		if (IsIncrementalReachabilityAnalysisPending()) Private::MarkNewObject(SlotIndex, Slot);
		// During bootstrap the reflected class hierarchy may still be incomplete.
		// Otherwise ordinary allocations need no root work until ownership changes.
		if (!IsDObjectInitialized() || ObjToAdd->HasAnyObjectFlags(EObjectFlags::Standalone)
			|| Private::IsPermanentObject(ObjToAdd))
			TrackRootCandidate(SlotIndex);
		++Revision;
	}

	auto FDObjectArray::DetachFromSlot(DObject* ObjToRemove) -> uint32
	{
		FDObjectItem& Slot = GetSlotChecked(ObjToRemove);
		require(Slot.GetRefCount() == 0);
		const auto Flags = Slot.GetFlags();
		check(EnumHasAllFlags(Flags, EObjectInternalFlags::BeginDestroyed | EObjectInternalFlags::FinishDestroyed));
		const auto Entry = Indexed(ObjToRemove);
		UnlinkName(Entry);
		RemoveFromOuterIndex(Entry);
		auto ClassIt = ClassToObjects.find(ObjToRemove->GetClass());
		check(ClassIt != ClassToObjects.end());
		RemoveFromBucket(ClassIt->second, Entry, &FDObjectIndexData::ClassIndex);
		if (ClassIt->second.View().empty()) ClassToObjects.erase(ClassIt);
		RemoveFromBucket(Objects, Entry, &FDObjectIndexData::DenseIndex);

		if (EnumHasAnyFlags(Flags, EObjectInternalFlags::Garbage)) RemoveGarbage();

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
		auto& Alignment = Slots.IndexData(Index).OriginalAllocationAlignment;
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
		return std::exchange(Slots.IndexData(SlotIndex).OriginalAllocationAlignment, 0);
	}

	auto FDObjectArray::TryDetachForPurge(DObject* Object) -> bool
	{
		// Dead children have already detached. A forcibly garbage Outer can still
		// have live children. Pop from the tail through normal rename so no sibling
		// needs reindexing and no bucket reference survives package callbacks.
		if (const auto Children = ChildrenOf(Object); !Children.empty())
		{
			auto* Child = Children.back();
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
		if (!Private::IsObjectOwnerThread()) return {};
		std::vector<DObject*> Result;
		if (!Class) return Result;
		const auto Append = [&](std::span<DObject* const> Instances) {
			for (auto* Object : Instances)
				if ((Scope == EObjectQueryScope::IncludeUnpublished || !Object->IsPendingKill()) && MatchesScope(Object, Scope))
					Result.push_back(Object);
		};
		if (bIncludeDerivedClasses)
		{
			for (const auto& [Type, Instances] : ClassToObjects)
				if (Type && Type->IsChildOf(Class)) Append(Instances.View());
		}
		else if (const auto It = ClassToObjects.find(Class); It != ClassToObjects.end())
		{
			Result.reserve(It->second.View().size());
			Append(It->second.View());
		}
		return Result;
	}

	auto FDObjectArray::GetAll(EObjectQueryScope Scope) const -> std::vector<DObject*>
	{
		if (!Private::IsObjectOwnerThread()) return {};
		if (Scope == EObjectQueryScope::IncludeUnpublished) return {Objects.View().begin(), Objects.View().end()};

		std::vector<DObject*> Result;
		Result.reserve(Objects.View().size());
		for (DObject* Object : Objects.View())
			if (MatchesScope(Object, Scope)) Result.push_back(Object);
		return Result;
	}

	auto FDObjectArray::GetObjectsWithOuter(
		const DObject* Outer,
		EObjectQueryScope Scope,
		bool bIncludeGarbage
	) const -> std::vector<DObject*>
	{
		if (!Private::IsObjectOwnerThread()) return {};
		const auto Children = ChildrenOf(Outer);
		std::vector<DObject*> Result;
		Result.reserve(Children.size());
		for (DObject* Object : Children)
			if ((bIncludeGarbage || !Object->IsGarbage()) && MatchesScope(Object, Scope))
				Result.push_back(Object);
		return Result;
	}

	auto FDObjectArray::GetObjectHierarchy(DObject* Root, EObjectQueryScope Scope, bool bIncludeGarbage) const
		-> std::vector<DObject*>
	{
		if (!Private::IsObjectOwnerThread()) return {};
		if (!Root || !Contains(Root)) return {};
		if (Scope != EObjectQueryScope::IncludeUnpublished)
			if (const auto* Package = Root->GetPackage(); Package && Package->IsGraphPrivate()) return {};

		// The Outer tree is acyclic. Use the snapshot as a queue without copying each child bucket.
		std::vector<DObject*> Result{Root};
		for (size_t Index = 0; Index < Result.size(); ++Index)
			Result.append_range(ChildrenOf(Result[Index]));

		if (!bIncludeGarbage || Scope == EObjectQueryScope::LiveOnly)
			std::erase_if(Result, [&](const DObject* Object) {
				return (!bIncludeGarbage && Object->IsGarbage())
					|| (Scope == EObjectQueryScope::LiveOnly && Object->IsTemplateObject());
			});
		return Result;
	}

	auto FDObjectArray::NameBucket(const DObject* Outer, FName Name) const -> size_t
	{
		// Mix aligned addresses before combining them with consecutive name suffixes.
		const uint64 OuterHash = reinterpret_cast<uintptr_t>(Outer) * 0x9e3779b97f4a7c15ULL;
		return (GetTypeHash(Name) ^ (OuterHash >> 32)) & (HashOuter.size() - 1);
	}

	auto FDObjectArray::LinkName(FIndexedObject Entry) -> void
	{
		auto [Object, Links] = Entry;
		auto& Head = HashOuter[NameBucket(Object->GetOuter(), Object->GetFName())];
		Links.PreviousName = DObject::InvalidInternalIndex;
		Links.NextName = Head;
		if (Head != DObject::InvalidInternalIndex) Slots.IndexData(Head).PreviousName = Object->InternalIndex;
		Head = Object->InternalIndex;
	}

	auto FDObjectArray::UnlinkName(FIndexedObject Entry) -> void
	{
		// Equal identities can coexist during publication and retirement.
		auto [Object, Links] = Entry;
		auto& Link = Links.PreviousName == DObject::InvalidInternalIndex
			? HashOuter[NameBucket(Object->GetOuter(), Object->GetFName())]
			: Slots.IndexData(Links.PreviousName).NextName;
		check(Link == Object->InternalIndex);
		Link = Links.NextName;
		if (Links.NextName != DObject::InvalidInternalIndex)
			Slots.IndexData(Links.NextName).PreviousName = Links.PreviousName;
	}

	auto FDObjectArray::FindByName(const DObject* Outer, FName Name, auto Accept) const -> DObject*
	{
		if (!Private::IsObjectOwnerThread()) return {};
		if (HashOuter.empty()) return nullptr;
		uint32 Index = HashOuter[NameBucket(Outer, Name)];
		while (Index != DObject::InvalidInternalIndex)
		{
			const auto& Slot = Slots[Index];
			auto* Object = Slot.Object;
			if (Object->GetOuter() == Outer && Object->GetFName() == Name && Accept(Object)) return Object;
			Index = Slots.IndexData(Index).NextName;
		}
		return nullptr;
	}

	auto FDObjectArray::FindObjectWithOuter(const DObject* Outer, FName Name, EObjectQueryScope Scope) const -> DObject*
	{
		return FindByName(Outer, Name, [Scope](DObject* Object) {
			return !Object->IsGarbage() && MatchesScope(Object, Scope);
		});
	}

	auto FDObjectArray::FindObjectWithOuter(const DObject* Outer, FName Name, const DObject* Ignore) const -> DObject*
	{
		auto* Found = FindNameOccupant(Outer, Name, Ignore);
		return Found && MatchesScope(Found, EObjectQueryScope::IncludeTemplates) ? Found : nullptr;
	}

	auto FDObjectArray::FindNameOccupant(const DObject* Outer, FName Name, const DObject* Ignore) const -> DObject*
	{
		return FindByName(Outer, Name, [=](DObject* Object) {
			if (Object == Ignore) return false;
			const auto Flags = Object->GetInternalFlags();
			if (EnumHasAnyFlags(Flags, EObjectInternalFlags::Unreachable | EObjectInternalFlags::BeginDestroyed)) return false;
			if (EnumHasAnyFlags(Flags, EObjectInternalFlags::Garbage) && (!Outer || Name.IsNone() || Object->IsTemplateObject()))
			{
				const auto* Package = Outer ? Outer->GetPackage() : nullptr;
				if (!Package || !Package->IsAssetPackage()) return false;
			}
			// A private loading root already owns its name. A prepared replacement does not.
			const auto* Package = Outer ? nullptr : Object->GetPackage();
			return !Package || !Package->IsGraphPrivate() || Package->OwnsPackageRegistration();
		});
	}

	auto FDObjectArray::IsObjectNameAvailable(const DObject* Outer, FName Name, const DObject* Ignore) const -> bool
	{
		return !FindNameOccupant(Outer, Name, Ignore) && std::ranges::none_of(Reconstructing, [&](const auto& Entry) {
			return Entry.Outer == Outer && Entry.Name == Name && Entry.Object != Ignore;
		});
	}

	auto FDObjectArray::ChildrenOf(const DObject* Outer) const -> std::span<DObject* const>
	{
		const auto It = OuterToObjects.find(Outer);
		if (It == OuterToObjects.end()) return {};
		return It->second.View();
	}

	auto FDObjectArray::UpdateObjectIdentity(DObject* Object, DObject* NewOuter, FName NewName) -> void
	{
		if (Object->OuterPrivate == NewOuter && Object->NamePrivate == NewName)
		{
			if (!Object->NamePrivate.Equals(NewName, ENameCase::CaseSensitive)) ++NameRevision;
			Object->NamePrivate = NewName;
			return;
		}
		const auto Entry = Indexed(Object);
		UnlinkName(Entry);
		if (Object->OuterPrivate != NewOuter)
		{
			RemoveFromOuterIndex(Entry);
			Object->OuterPrivate = NewOuter;
			if (NewOuter && IsIncrementalReachabilityAnalysisPending()) NewOuter->MarkAsReachable();
			AddToOuterIndex(Entry);
			++Revision;
		}
		if (Object->NamePrivate != NewName) ++NameRevision;
		Object->NamePrivate = NewName;
		LinkName(Entry);
	}

	auto FDObjectArray::AddToOuterIndex(FIndexedObject Entry) -> void
	{
		auto* Outer = Entry.Object->GetOuter();
		Entry.Object->OuterIndexOrAlignment = Outer ? Outer->InternalIndex : DObject::InvalidInternalIndex;
		AddToBucket(OuterToObjects[Outer], Entry, &FDObjectIndexData::OuterIndex);
	}

	auto FDObjectArray::RemoveFromOuterIndex(FIndexedObject Entry) -> void
	{
		auto It = OuterToObjects.find(Entry.Object->GetOuter());
		check(It != OuterToObjects.end());
		RemoveFromBucket(It->second, Entry, &FDObjectIndexData::OuterIndex);
		if (It->second.View().empty()) OuterToObjects.erase(It);
	}

	auto FDObjectArray::Indexed(DObject* Object) -> FIndexedObject
	{
		check(Contains(Object));
		return {Object, Slots.IndexData(Object->InternalIndex)};
	}

	auto FDObjectArray::AddToBucket(FObjectBucket& Bucket, FIndexedObject Entry, uint32 FDObjectIndexData::* Index) -> void
	{
		Entry.Data.*Index = static_cast<uint32>(Bucket.View().size());
		Bucket.Push(Entry.Object);
	}

	auto FDObjectArray::RemoveFromBucket(FObjectBucket& Bucket, FIndexedObject Entry, uint32 FDObjectIndexData::* Index) -> void
	{
		auto Members = Bucket.View();
		const uint32 Position = std::exchange(Entry.Data.*Index, std::numeric_limits<uint32>::max());
		check(Position < Members.size() && Members[Position] == Entry.Object);
		if (Position != Members.size() - 1)
		{
			auto* Moved = Members.back();
			Members[Position] = Moved;
			auto& MovedData = Indexed(Moved).Data;
			MovedData.*Index = Position;
		}
		Bucket.Pop();
	}

	auto FDObjectArray::RemoveGarbage() -> void
	{
		check(GarbageObjectCount > 0);
		--GarbageObjectCount;
	}
}
