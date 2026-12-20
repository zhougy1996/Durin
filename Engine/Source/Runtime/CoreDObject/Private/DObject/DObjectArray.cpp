#include "DObject/DObjectArray.h"

#include "DObject/Class.h"
#include "DObject/Object.h"
#include "DObject/Package.h"
#include "CoreGlobals.h"
#include "Threading/RunnableThread.h"

namespace Durin
{
	FDObjectArray GDObjectArray;

	auto FDObjectArray::LockObjectHandles() -> std::unique_lock<std::mutex>
	{
		static std::mutex Mutex;
		return std::unique_lock(Mutex);
	}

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

	auto FDObjectArray::MakeKey(const DObject* Object) const -> FObjectKey
	{
		FObjectKey Key;
		const auto It = ObjectToSlot.find(Object);
		if (It != ObjectToSlot.end())
		{
			Key.ObjectIndex = It->second;
			Key.ObjectSerialNumber = Slots[It->second].ObjectSerialNumber;
		}
		return Key;
	}

	auto FDObjectArray::Resolve(FObjectKey Key) const -> DObject*
	{
		if (Key.IsNull() || Key.ObjectIndex >= Slots.size()) return nullptr;
		const auto& Slot = Slots[Key.ObjectIndex];
		return Slot.ObjectSerialNumber == Key.ObjectSerialNumber ? Slot.Object : nullptr;
	}

	auto FDObjectArray::Add(DObject* ObjToAdd, std::optional<uint32> ExistingSlot) -> void
	{
		check(ObjToAdd);
		check(!Contains(ObjToAdd));
		const auto Lock = LockObjectHandles();

		uint32 SlotIndex;
		if (ExistingSlot) SlotIndex = *ExistingSlot;
		else if (FreeSlots.empty())
		{
			SlotIndex = static_cast<uint32>(Slots.size());
			Slots.emplace_back();
		}
		else
		{
			SlotIndex = FreeSlots.back();
			FreeSlots.pop_back();
		}

		FObjectSlot& Slot = Slots[SlotIndex];
		check(!Slot.Object);
		Slot.Object = ObjToAdd;
		Slot.DenseIndex = static_cast<uint32>(Objects.size());
		Objects.push_back(ObjToAdd);
		ObjectToSlot.emplace(ObjToAdd, SlotIndex);
		AddToOuterIndex(ObjToAdd, ObjToAdd->GetOuter());
		auto& Instances = ClassToObjects[ObjToAdd->GetClass()];
		Slot.ClassIndex = static_cast<uint32>(Instances.size());
		Instances.push_back(ObjToAdd);
		++Revision;
	}

	auto FDObjectArray::DetachFromSlot(DObject* ObjToRemove) -> uint32
	{
		auto It = ObjectToSlot.find(ObjToRemove);
		check(It != ObjectToSlot.end());

		const uint32 SlotIndex = It->second;
		FObjectSlot& Slot = Slots[SlotIndex];
		RemoveFromOuterIndex(ObjToRemove, ObjToRemove->GetOuter());
		auto ClassIt = ClassToObjects.find(ObjToRemove->GetClass());
		check(ClassIt != ClassToObjects.end());
		RemoveFromBucket(ClassIt->second, ObjToRemove, &FObjectSlot::ClassIndex, Slot);
		if (ClassIt->second.empty()) ClassToObjects.erase(ClassIt);
		RemoveFromBucket(Objects, ObjToRemove, &FObjectSlot::DenseIndex, Slot);

		if (ObjToRemove->IsGarbage())
		{
			check(GarbageObjectCount > 0);
			--GarbageObjectCount;
		}

		const auto Lock = LockObjectHandles();
		ObjectToSlot.erase(It);
		Slot.Object = nullptr;
		++Revision;
		return SlotIndex;
	}

	auto FDObjectArray::ReleaseSlot(uint32 SlotIndex) -> void
	{
		const auto Lock = LockObjectHandles();
		auto& Slot = Slots[SlotIndex];
		Slot.OriginalAllocationAlignment = 0;
		++Slot.ObjectSerialNumber;
		if (Slot.ObjectSerialNumber == 0) Slot.ObjectSerialNumber = 1;
		FreeSlots.push_back(SlotIndex);
	}

	auto FDObjectArray::DeleteObject(DObject* Object) -> void
	{
		check(!OuterToObjects.contains(Object));
		const auto Index = DetachFromSlot(Object);
		const size_t Alignment = Slots[Index].OriginalAllocationAlignment;
		ReleaseSlot(Index);
		if (!Alignment)
		{
			delete Object;
			return;
		}
		// An overwrite can replace an over-aligned subclass with its base.
		Object->~DObject();
		if (Alignment > __STDCPP_DEFAULT_NEW_ALIGNMENT__) ::operator delete(Object, std::align_val_t(Alignment));
		else ::operator delete(Object);
	}

	auto FDObjectArray::Contains(const DObject* Object) const -> bool
	{
		return Object != nullptr && ObjectToSlot.contains(Object);
	}

	auto FDObjectArray::MakeHandle(const DObject* Object) const -> FObjectHandle
	{
		if (!Object) return nullptr;
		auto It = ObjectToSlot.find(Object);
		if (It == ObjectToSlot.end()) return nullptr;
		const uint32 SlotIndex = It->second;
		return FObjectHandle(SlotIndex, Slots[SlotIndex].ObjectSerialNumber);
	}

	auto FDObjectArray::Resolve(FObjectHandle Handle) const -> DObject*
	{
		if (IsObjectHandleNull(Handle) || Handle.ObjectIndex >= Slots.size()) return nullptr;
		const FObjectSlot& Slot = Slots[Handle.ObjectIndex];
		return Slot.Object && Slot.ObjectSerialNumber == Handle.ObjectSerialNumber ? Slot.Object : nullptr;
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
		const auto It = OuterToObjects.find(Outer);
		if (It == OuterToObjects.end()) return nullptr;
		for (auto* Object : It->second)
			if (Object->GetFName() == Name && !Object->IsGarbage() && MatchesScope(Object, Scope))
				return Object;
		return nullptr;
	}

	auto FDObjectArray::FindObjectWithOuter(const DObject* Outer, FName Name, const DObject* Ignore) const -> DObject*
	{
		const auto It = OuterToObjects.find(Outer);
		if (It == OuterToObjects.end()) return nullptr;
		for (auto* Object : It->second)
		{
			if (Object == Ignore || Object->GetFName() != Name || Object->HasAnyInternalFlags(EObjectInternalFlags::BeginDestroyed)) continue;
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

	auto FDObjectArray::ReparentObject(DObject* Object, DObject* NewOuter) -> void
	{
		check(Object);
		check(Contains(Object));
		if (Object->OuterPrivate == NewOuter) return;

		RemoveFromOuterIndex(Object, Object->OuterPrivate);
		Object->OuterPrivate = NewOuter;
		AddToOuterIndex(Object, NewOuter);
		++Revision;
	}

	auto FDObjectArray::AddToOuterIndex(DObject* Object, const DObject* Outer) -> void
	{
		check(Object);
		auto& ObjectsWithOuter = OuterToObjects[Outer];
		auto SlotIt = ObjectToSlot.find(Object);
		check(SlotIt != ObjectToSlot.end());
		FObjectSlot& Slot = Slots[SlotIt->second];
		check(Slot.OuterIndex == std::numeric_limits<uint32>::max());
		Slot.OuterIndex = static_cast<uint32>(ObjectsWithOuter.size());
		ObjectsWithOuter.push_back(Object);
	}

	auto FDObjectArray::RemoveFromOuterIndex(DObject* Object, const DObject* Outer) -> void
	{
		auto It = OuterToObjects.find(Outer);
		check(It != OuterToObjects.end());
		auto SlotIt = ObjectToSlot.find(Object);
		check(SlotIt != ObjectToSlot.end());
		FObjectSlot& Slot = Slots[SlotIt->second];
		RemoveFromBucket(It->second, Object, &FObjectSlot::OuterIndex, Slot);
		if (It->second.empty()) OuterToObjects.erase(It);
	}

	auto FDObjectArray::RemoveFromBucket(std::vector<DObject*>& Bucket, DObject* Object,
		uint32 FObjectSlot::* Index, FObjectSlot& Slot) -> void
	{
		const uint32 Position = Slot.*Index;
		check(Position < Bucket.size() && Bucket[Position] == Object);
		auto* Moved = Bucket.back();
		Bucket[Position] = Moved;
		Bucket.pop_back();
		Slot.*Index = std::numeric_limits<uint32>::max();
		if (Moved != Object)
			Slots[ObjectToSlot.at(Moved)].*Index = Position;
	}

	auto FDObjectArray::NotifyObjectMarkedGarbage() -> void
	{
		++GarbageObjectCount;
		++Revision;
	}

	auto MakeObjectHandle(DObject* Object) -> FObjectHandle
	{
		return GDObjectArray.MakeHandle(Object);
	}

	auto ResolveObjectHandle(FObjectHandle Handle) -> DObject*
	{
		return GDObjectArray.Resolve(Handle);
	}
}
