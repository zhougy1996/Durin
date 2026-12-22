#include "DObject/DObjectArray.h"

#include "DObject/Class.h"
#include "DObject/Object.h"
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

	auto FDObjectArray::Contains(const DObject* Object) const -> bool
	{
		return Object && Object->InternalIndex < Slots.Num() && Slots[Object->InternalIndex].Object == Object;
	}

	auto FDObjectArray::GetSlotChecked(const DObject* Object) -> FDObjectItem&
	{
		require(Contains(Object));
		return Slots[Object->InternalIndex];
	}

	auto FDObjectArray::GetStrongReferenceCount(const DObject* Object) -> uint32
	{
		return GetSlotChecked(Object).GetRefCount();
	}

	auto FDObjectArray::ClearReachableAndGetStrongReferenceCount(DObject* Object) -> uint32
	{
		return GetSlotChecked(Object).ClearFlags(EObjectInternalFlags::Reachable);
	}

	auto DObject::GetInternalFlags() const -> EObjectInternalFlags
	{
		// Native constructors run before registration and destructors after detachment.
		if (InternalIndex == InvalidInternalIndex) return EObjectInternalFlags::None;
		return GDObjectArray.GetSlotChecked(this).GetFlags();
	}

	auto DObject::SetInternalFlags(EObjectInternalFlags InFlags) -> void
	{
		GDObjectArray.GetSlotChecked(this).SetFlags(InFlags);
	}

	auto DObject::ClearInternalFlags(EObjectInternalFlags InFlags) -> void
	{
		GDObjectArray.GetSlotChecked(this).ClearFlags(InFlags);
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
		for (const DObject* Object : Objects) GetSlotChecked(Object).RetireExitPins();
	}

	auto FDObjectArray::MakeKey(const DObject* Object) const -> FObjectKey
	{
		FObjectKey Key;
		if (Contains(Object))
		{
			Key.ObjectIndex = Object->InternalIndex;
			Key.ObjectSerialNumber = Slots[Key.ObjectIndex].ObjectSerialNumber;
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
		ObjToAdd->InternalIndex = SlotIndex;
		Slot.DenseIndex = static_cast<uint32>(Objects.size());
		Objects.push_back(ObjToAdd);
		AddToOuterIndex(ObjToAdd, Slot);
		HashOuter.emplace(FOuterName{ObjToAdd->GetOuter(), ObjToAdd->GetFName()}, ObjToAdd);
		auto& Instances = ClassToObjects[ObjToAdd->GetClass()];
		Slot.ClassIndex = static_cast<uint32>(Instances.size());
		Instances.push_back(ObjToAdd);
		++Revision;
	}

	auto FDObjectArray::DetachFromSlot(DObject* ObjToRemove) -> uint32
	{
		FDObjectItem& Slot = GetSlotChecked(ObjToRemove);
		require(Slot.GetRefCount() == 0);
		ExtractNameEntry(ObjToRemove);
		RemoveFromOuterIndex(ObjToRemove, Slot);
		auto ClassIt = ClassToObjects.find(ObjToRemove->GetClass());
		check(ClassIt != ClassToObjects.end());
		RemoveFromBucket(ClassIt->second, ObjToRemove, &FDObjectItem::ClassIndex, Slot);
		if (ClassIt->second.empty()) ClassToObjects.erase(ClassIt);
		RemoveFromBucket(Objects, ObjToRemove, &FDObjectItem::DenseIndex, Slot);

		if (ObjToRemove->IsGarbage())
		{
			check(GarbageObjectCount > 0);
			--GarbageObjectCount;
		}

		Slot.ResetForDetach();
		Slot.Object = nullptr;
		++Revision;
		return std::exchange(ObjToRemove->InternalIndex, DObject::InvalidInternalIndex);
	}

	auto FDObjectArray::DetachForOverwrite(DObject* Object) -> uint32
	{
		const uint32 Index = DetachFromSlot(Object);
		// Repeated replacement by a base class must retain the first allocation's alignment.
		auto& Alignment = Slots[Index].OriginalAllocationAlignment;
		if (!Alignment) Alignment = Object->GetClass()->GetMinAlignment();
		return Index;
	}

	auto FDObjectArray::ReleaseSlot(uint32 SlotIndex) -> size_t
	{
		auto& Slot = Slots[SlotIndex];
		check(!Slot.Object);
		++Slot.ObjectSerialNumber;
		if (Slot.ObjectSerialNumber == 0) Slot.ObjectSerialNumber = 1;
		FreeSlots.push_back(SlotIndex);
		return std::exchange(Slot.OriginalAllocationAlignment, 0);
	}

	auto FDObjectArray::DeleteObject(DObject* Object) -> void
	{
		check(!OuterToObjects.contains(Object));
		const size_t Alignment = ReleaseSlot(DetachFromSlot(Object));
		if (!Alignment)
		{
			delete Object;
			return;
		}
		Object->~DObject();
		Private::FreeObjectStorage(Object, Alignment);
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
			if (Object == Ignore || Object->HasAnyInternalFlags(EObjectInternalFlags::BeginDestroyed)) continue;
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
			RemoveFromOuterIndex(Object, Slot);
			Object->OuterPrivate = NewOuter;
			AddToOuterIndex(Object, Slot);
			++Revision;
		}
		Object->NamePrivate = NewName;
		Entry.key() = {NewOuter, NewName};
		HashOuter.insert(std::move(Entry));
	}

	auto FDObjectArray::AddToOuterIndex(DObject* Object, FDObjectItem& Slot) -> void
	{
		auto& ObjectsWithOuter = OuterToObjects[Object->GetOuter()];
		check(Slot.OuterIndex == std::numeric_limits<uint32>::max());
		Slot.OuterIndex = static_cast<uint32>(ObjectsWithOuter.size());
		ObjectsWithOuter.push_back(Object);
	}

	auto FDObjectArray::RemoveFromOuterIndex(DObject* Object, FDObjectItem& Slot) -> void
	{
		auto It = OuterToObjects.find(Object->GetOuter());
		check(It != OuterToObjects.end());
		RemoveFromBucket(It->second, Object, &FDObjectItem::OuterIndex, Slot);
		if (It->second.empty()) OuterToObjects.erase(It);
	}

	auto FDObjectArray::RemoveFromBucket(std::vector<DObject*>& Bucket, DObject* Object,
		uint32 FDObjectItem::* Index, FDObjectItem& Slot) -> void
	{
		const uint32 Position = Slot.*Index;
		check(Position < Bucket.size() && Bucket[Position] == Object);
		auto* Moved = Bucket.back();
		Bucket[Position] = Moved;
		Bucket.pop_back();
		Slot.*Index = std::numeric_limits<uint32>::max();
		if (Moved != Object)
			GetSlotChecked(Moved).*Index = Position;
	}

	auto FDObjectArray::NotifyObjectMarkedGarbage() -> void
	{
		++GarbageObjectCount;
		++Revision;
	}
}
