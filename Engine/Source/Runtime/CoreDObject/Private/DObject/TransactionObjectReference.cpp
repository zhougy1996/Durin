#include "DObject/TransactionObjectReference.h"

#include "DObject/Object.h"
#include "DObject/Package.h"
#include "DObject/ObjectLifecycle.h"
#include "DObject/Class.h"
#include "DObject/DObjectArray.h"

namespace Durin
{
	auto CanTransactObject(const DObject& Object) -> bool
	{
		if (!IsValid(&Object) || !Object.GetClass()) return false;
		if (!Object.IsTemplateObject()) return Object.GetOuter() || Object.IsA(DPackage::StaticClass());
		if (!Object.HasAnyObjectFlags(EObjectFlags::Transactional)) return false;
		const DObject* Root = &Object;
		while (Root->HasAnyObjectFlags(EObjectFlags::DefaultSubobject))
		{
			Root = Root->GetOuter();
			if (!IsValid(Root)) return false;
		}
		return Root->IsClassDefaultObject() && Root->GetClass()->GetDefaultObject() == Root;
	}

	FPersistentObjectRef::FPersistentObjectRef(DObject* Object)
		: Handle(FObjectKey(Object))
	{
		if (!IsValid(Object)) { Root = Handle; return; }
		DObject* RootObject = nullptr;
		for (auto* Current = Object; Current; Current = Current->GetOuter())
		{
			const bool bUseOuter = Current->HasAnyObjectFlags(EObjectFlags::DefaultSubobject)
				|| (Current->IsClassDefaultObject() && Current->GetClass()->GetDefaultObject() == Current);
			if (bUseOuter) RootObject = nullptr;
			else if (!RootObject) RootObject = Current;
		}
		Root = FObjectKey(RootObject);
		for (auto* Current = Object; Current && Current != RootObject; Current = Current->GetOuter())
			Hierarchy.push_back({Current->GetFName(), FObjectKey(Current->GetClass()), Current->IsClassDefaultObject(),
				Current->HasAnyObjectFlags(EObjectFlags::DefaultSubobject)});
		std::ranges::reverse(Hierarchy);
	}

	auto FPersistentObjectRef::FromKey(FObjectKey Handle) -> FPersistentObjectRef
	{
		FPersistentObjectRef Result;
		Result.Handle = Handle;
		Result.Root = Handle;
		return Result;
	}

	auto FPersistentObjectRef::GetHash() const noexcept -> size_t
	{
		size_t Hash = Root.GetHash();
		auto Combine = [&](size_t Part) { Hash ^= Part + 0x9e3779b9 + (Hash << 6) + (Hash >> 2); };
		for (const auto& Entry : Hierarchy)
		{
			Combine(std::hash<FName>{}(Entry.Name));
			Combine(Entry.Class.GetHash());
			Combine(Entry.bClassDefault);
			Combine(Entry.bDefaultSubobject);
		}
		return Hash;
	}

	auto FPersistentObjectRef::Resolve() const -> DObject*
	{
		DObject* Object = ResolveObjectKey(Root);
		if (!IsValid(Object)) return nullptr;
		if (Hierarchy.empty()) return Object;
		auto Matches = [](const DObject* Child, const FSubObject& Entry) {
			return IsValid(Child) && Child->GetFName() == Entry.Name && FObjectKey(Child->GetClass()) == Entry.Class
				&& Child->IsClassDefaultObject() == Entry.bClassDefault
				&& Child->HasAnyObjectFlags(EObjectFlags::DefaultSubobject) == Entry.bDefaultSubobject
				&& (!Entry.bClassDefault || Child->GetClass()->GetDefaultObject() == Child);
		};
		if (auto* Leaf = ResolveObjectKey(Handle))
		{
			auto* Parent = Leaf;
			for (const auto& Entry : std::views::reverse(Hierarchy))
			{
				if (!Matches(Parent, Entry)) { Parent = nullptr; break; }
				Parent = Parent->GetOuter();
			}
			if (Parent == Object) return Leaf;
		}
		Handle = {};
		for (const auto& Entry : Hierarchy)
		{
			DObject* Next = nullptr;
			for (auto* Child : GDObjectArray.GetObjectsWithOuter(Object, EObjectQueryScope::IncludeTemplates))
				if (Matches(Child, Entry))
				{
					if (Next) return nullptr;
					Next = Child;
				}
			if (!Next) return nullptr;
			Object = Next;
		}
		Handle = FObjectKey(Object);
		return Object;
	}

	auto FPersistentObjectRef::Get() const -> DObject*
	{
		if (!Hierarchy.empty()) return Resolve();
		auto* Retained = GDObjectArray.Resolve(Root);
		return Retained && !Retained->HasAnyInternalFlags(
			EObjectInternalFlags::BeginDestroyed | EObjectInternalFlags::FinishDestroyed) ? Retained : nullptr;
	}

	auto FPersistentObjectRef::IsStale() const -> bool
	{
		return !IsNull() && Resolve() == nullptr;
	}

	auto FPersistentObjectRef::AddReferencedObjects(FReferenceCollector& Collector) -> void
	{
		auto Visit = [&](FObjectKey& Key, bool bRetainGarbage = false) {
			DObject* Original = bRetainGarbage && IsGarbageCollecting() ? GDObjectArray.Resolve(Key) : ResolveObjectKey(Key);
			if (!Original) return;
			DObject* Object = Original;
			Collector.AddReferencedObject(Object);
			if (Object != Original) Key = FObjectKey(Object);
		};
		const auto OldRoot = Root;
		Visit(Root, true);
		if (Hierarchy.empty())
		{
			if (Root != OldRoot) Handle = Root;
			return;
		}
		const auto OldLeaf = Handle;
		Visit(Handle);
		bool bInvalidate = Root != OldRoot || OldLeaf != Handle;
		for (auto& Entry : Hierarchy)
		{
			const auto OldClass = Entry.Class;
			Visit(Entry.Class);
			bInvalidate |= Entry.Class != OldClass;
		}
		if (bInvalidate) Handle = {};
	}
	auto FPersistentObjectRef::AddReferencedObjects(
		FReferenceCollector& Collector) const -> void
	{
		// Never perform name lookup during collector traversal (UE's ARO contract).
		DObject* Object = IsGarbageCollecting() ? GDObjectArray.Resolve(Root) : ResolveObjectKey(Root);
		if (Object) Collector.AddReferencedObject(Object);
		for (const auto& Entry : Hierarchy)
		{
			Object = ResolveObjectKey(Entry.Class);
			if (Object) Collector.AddReferencedObject(Object);
		}
		// A logical subobject caches a weak leaf. Its root resolves the replacement
		// after reinstancing, so a retired cache entry must be allowed to expire.
		if (Handle != Root)
		{
			Object = ResolveObjectKey(Handle);
			if (Object) Collector.AddReferencedObject(Object);
		}
	}

	auto FTransactionObjectReferenceSet::Add(FPersistentObjectRef Reference) -> void
	{
		if (Reference.IsNull()
			|| std::ranges::contains(References, Reference)) return;
		References.push_back(Reference);
	}

	auto FTransactionObjectReferenceSet::AddReferencedObjects(FReferenceCollector& Collector) -> void
	{
		for (auto& Reference : References) Reference.AddReferencedObjects(Collector);
	}
	auto FTransactionObjectReferenceSet::AddReferencedObjects(
		FReferenceCollector& Collector) const -> void
	{
		for (const FPersistentObjectRef& Reference : References)
			Reference.AddReferencedObjects(Collector);
	}

	auto FTransactionObjectReferenceSet::TryGetAllocatedSize(size_t& OutBytes) const -> bool
	{
		if (References.capacity() > std::numeric_limits<size_t>::max()
			/ sizeof(FPersistentObjectRef)) return false;
		OutBytes = References.capacity() * sizeof(FPersistentObjectRef);
		for (const auto& Ref : References)
		{
			if (Ref.GetAllocatedSize() > std::numeric_limits<size_t>::max() - OutBytes) return false;
			OutBytes += Ref.GetAllocatedSize();
		}
		return true;
	}

}
