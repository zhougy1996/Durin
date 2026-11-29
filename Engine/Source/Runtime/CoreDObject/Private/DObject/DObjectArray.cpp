#include "DObject/DObjectArray.h"

#include "DObject/Object.h"
#include "DObject/Package.h"
#include "CoreGlobals.h"
#include "Threading/RunnableThread.h"

namespace Durin
{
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
		++Revision;
	}

	auto FDObjectArray::DetachFromSlot(DObject* ObjToRemove) -> uint32
	{
		auto It = ObjectToSlot.find(ObjToRemove);
		check(It != ObjectToSlot.end());

		const uint32 SlotIndex = It->second;
		FObjectSlot& Slot = Slots[SlotIndex];
		RemoveFromOuterIndex(ObjToRemove, ObjToRemove->GetOuter());
		const uint32 DenseIndex = Slot.DenseIndex;
		DObject* MovedObject = Objects.back();
		Objects[DenseIndex] = MovedObject;
		Objects.pop_back();

		if (MovedObject != ObjToRemove)
		{
			const uint32 MovedSlotIndex = ObjectToSlot.find(MovedObject)->second;
			Slots[MovedSlotIndex].DenseIndex = DenseIndex;
		}

		if (ObjToRemove->IsGarbage())
		{
			check(GarbageObjectCount > 0);
			--GarbageObjectCount;
		}

		ObjectToSlot.erase(It);
		Slot.Object = nullptr;
		Slot.DenseIndex = 0;
		Slot.OuterIndex = std::numeric_limits<uint32>::max();
		++Revision;
		return SlotIndex;
	}

	auto FDObjectArray::ReleaseSlot(uint32 SlotIndex) -> void
	{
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

	auto FDObjectArray::GetAll(EObjectQueryScope Scope) const -> std::vector<DObject*>
	{
		if (Scope == EObjectQueryScope::IncludeUnpublished) return Objects;

		std::vector<DObject*> Result;
		Result.reserve(Objects.size());
		for (DObject* Object : Objects)
		{
			const DPackage* Package = Object->GetPackage();
			if ((!Package || !Package->IsGraphPrivate())
				&& (Scope != EObjectQueryScope::LiveOnly || !Object->IsTemplateObject())) Result.push_back(Object);
		}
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
		{
			const DPackage* Package = Object->GetPackage();
			if ((bIncludeGarbage || !Object->IsGarbage())
				&& (Scope == EObjectQueryScope::IncludeUnpublished || !Package || !Package->IsGraphPrivate())
				&& (Scope != EObjectQueryScope::LiveOnly || !Object->IsTemplateObject()))
			{
				Result.push_back(Object);
			}
		}
		return Result;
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
		auto& ObjectsWithOuter = It->second;
		check(Slot.OuterIndex < ObjectsWithOuter.size());
		check(ObjectsWithOuter[Slot.OuterIndex] == Object);

		const uint32 RemoveIndex = Slot.OuterIndex;
		DObject* MovedObject = ObjectsWithOuter.back();
		ObjectsWithOuter[RemoveIndex] = MovedObject;
		ObjectsWithOuter.pop_back();
		Slot.OuterIndex = std::numeric_limits<uint32>::max();

		if (MovedObject != Object)
		{
			auto MovedSlotIt = ObjectToSlot.find(MovedObject);
			check(MovedSlotIt != ObjectToSlot.end());
			Slots[MovedSlotIt->second].OuterIndex = RemoveIndex;
		}

		if (ObjectsWithOuter.empty()) OuterToObjects.erase(It);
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
