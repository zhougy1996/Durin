#pragma once

#include "CoreMinimal.h"

#include "CoreDObjectAPI.h"
#include "DObject/ObjectHandle.h"
#include "DObject/ObjectKey.h"
#include "Misc/Name.h"

namespace Durin
{
	class DObject;
	struct FStaticConstructObjectParameters;

	enum class EObjectQueryScope : uint8
	{
		LiveOnly,
		IncludeTemplates,
		// GC and replacement internals only; includes isolated and retiring graphs.
		IncludeUnpublished,
	};

	// Owns object handles and dense iteration state while indexing non-owning Outer relationships.
	class FDObjectArray
	{
	public:
		auto DeleteObject(DObject* Object) -> void;
		COREDOBJECT_API auto Contains(const DObject* Object) const -> bool;
		COREDOBJECT_API auto MakeHandle(const DObject* Object) const -> FObjectHandle;
		COREDOBJECT_API auto Resolve(FObjectHandle Handle) const -> DObject*;
		COREDOBJECT_API auto MakeKey(const DObject* Object) const -> FObjectKey;
		COREDOBJECT_API auto Resolve(FObjectKey Key) const -> DObject*;

		auto GetNum() const -> uint64 { return static_cast<uint64>(Objects.size()); }
		auto GetRevision() const -> uint64 { return Revision; }
		auto GetGarbageNum() const -> uint64 { return GarbageObjectCount; }
		COREDOBJECT_API auto GetAll(EObjectQueryScope Scope) const -> std::vector<DObject*>;
		auto Snapshot(EObjectQueryScope Scope) const -> std::vector<DObject*> { return GetAll(Scope); }
		// Outer membership is maintained with swap removal, so query order is not stable.
		COREDOBJECT_API auto GetObjectsWithOuter(
			const DObject* Outer,
			EObjectQueryScope Scope,
			bool bIncludeGarbage = false
		) const -> std::vector<DObject*>;

		// Registered named objects occupy their Outer until renamed, moved, or removed.
		COREDOBJECT_API auto FindObjectWithOuter(const DObject* Outer, FName Name, const DObject* Ignore = nullptr) const -> DObject*;
		COREDOBJECT_API auto IsObjectNameAvailable(const DObject* Outer, FName Name, const DObject* Ignore = nullptr) const -> bool;
		auto IsReconstructingObjects() const -> bool { return !Reconstructing.empty(); }

		COREDOBJECT_API auto NotifyObjectMarkedGarbage() -> void;

	private:
		struct FObjectSlot
		{
			DObject* Object = nullptr;
			uint32 ObjectSerialNumber = 1;
			size_t OriginalAllocationAlignment = 0;
			uint32 DenseIndex = 0;
			// Mutable back-pointer into the current Outer's vector, not a stable object ID.
			uint32 OuterIndex = std::numeric_limits<uint32>::max();
		};

		struct FReconstruction
		{
			const DObject* Outer;
			FName Name;
			DObject* Object;
		};
		std::vector<FReconstruction> Reconstructing;
		auto Add(DObject* Object, std::optional<uint32> ExistingSlot) -> void;
		auto DetachFromSlot(DObject* Object) -> uint32;
		auto ReleaseSlot(uint32 Index) -> void;
		std::vector<FObjectSlot> Slots;
		std::vector<uint32> FreeSlots;
		std::vector<DObject*> Objects;
		std::unordered_map<const DObject*, uint32> ObjectToSlot;
		// This is a non-owning query index. OuterPrivate remains the hierarchy source
		// of truth, including for top-level objects indexed under nullptr.
		std::unordered_map<const DObject*, std::vector<DObject*>> OuterToObjects;
		uint64 GarbageObjectCount = 0;
		uint64 Revision = 1;

		auto ReparentObject(DObject* Object, DObject* NewOuter) -> void;
		auto AddToOuterIndex(DObject* Object, const DObject* Outer) -> void;
		auto RemoveFromOuterIndex(DObject* Object, const DObject* Outer) -> void;

		friend class DObject;
		friend COREDOBJECT_API auto MarkObjectHierarchyAsGarbage(DObject* RootObject) -> void;
		friend COREDOBJECT_API auto StaticConstructObject(const FStaticConstructObjectParameters& Params) -> DObject*;
	};

	extern COREDOBJECT_API FDObjectArray GDObjectArray;
}
