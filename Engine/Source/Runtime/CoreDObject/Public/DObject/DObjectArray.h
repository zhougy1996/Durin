#pragma once

#include "CoreMinimal.h"

#include "CoreDObjectAPI.h"
#include "Containers/InlineAllocator.h"
#include "DObject/Internal/ChunkedObjectArray.h"
#include "DObject/ObjectKey.h"
#include "Misc/Name.h"

namespace Durin
{
	namespace PackagePrivate { class FCaptureGraph; }
	namespace Private
	{
		struct FMarkCollector;
		class FReachabilityAnalysis;
		struct FObjectPurge;
		auto MarkTemplateObjectHierarchyAsGarbage(DObject* RootObject) -> void;
	}
	class DClass;
	class DObject;
	struct FStaticConstructObjectParameters;

	enum class EObjectQueryScope : uint8
	{
		LiveOnly,
		IncludeTemplates,
		// GC and replacement internals only; includes isolated and retiring graphs.
		IncludeUnpublished,
	};

	// Owns object slots and dense iteration state with non-owning Outer and class indexes.
	class FDObjectArray
	{
	public:
		// One purge step moves a surviving child or releases the slot. True means detached.
		auto TryDetachForPurge(DObject* Object) -> bool;
		static auto DestroyDetachedObject(DObject* Object) -> void;
		// Non-null raw inputs require readable storage. Capture a key before collection.
		COREDOBJECT_API auto Contains(const DObject* Object) const -> bool;
		COREDOBJECT_API auto MakeKey(const DObject* Object) const -> FObjectKey;
		COREDOBJECT_API auto Resolve(FObjectKey Key) const -> DObject*;

		// Registered objects only. Native owners are independent of the manual root flag.
		COREDOBJECT_API auto GetStrongReferenceCount(const DObject* Object) -> uint32;
		auto BeginExitPurge() -> void;
		COREDOBJECT_API static auto IsExitPurge() -> bool;
		auto GetNum() const -> uint64 { return Objects.View().size(); }
		auto GetRevision() const -> uint64 { return Revision; }
		// A rename within one Outer leaves membership and replacement validation unchanged.
		auto GetNameRevision() const -> uint64 { return NameRevision; }
		auto GetGarbageNum() const -> uint64 { return GarbageObjectCount; }
		COREDOBJECT_API auto GetAll(EObjectQueryScope Scope) const -> std::vector<DObject*>;
		// Unordered snapshot. Published queries omit pending destruction.
		COREDOBJECT_API auto GetObjectsOfClass(
			const DClass* Class, EObjectQueryScope Scope, bool bIncludeDerivedClasses = true
		) const -> std::vector<DObject*>;
		// The range owns the snapshot, not the objects. T must be a reflected class.
		template<typename T>
		auto GetObjectsOfClass(EObjectQueryScope Scope, bool bIncludeDerivedClasses = true) const
		{
			return GetObjectsOfClass(T::StaticClass(), Scope, bIncludeDerivedClasses)
				| std::views::transform([](DObject* Object) { return static_cast<T*>(Object); });
		}
		// Outer membership is maintained with swap removal, so query order is not stable.
		COREDOBJECT_API auto GetObjectsWithOuter(
			const DObject* Outer,
			EObjectQueryScope Scope,
			bool bIncludeGarbage = false
		) const -> std::vector<DObject*>;

		// Root and descendants, parents before children. Filtering a node does not prune its descendants.
		COREDOBJECT_API auto GetObjectHierarchy(
			DObject* Root, EObjectQueryScope Scope, bool bIncludeGarbage = false
		) const -> std::vector<DObject*>;

		// First matching direct child in the requested scope, excluding garbage.
		COREDOBJECT_API auto FindObjectWithOuter(const DObject* Outer, FName Name, EObjectQueryScope Scope) const -> DObject*;

		// Public name lookup includes retained garbage and templates, excluding private graphs.
		COREDOBJECT_API auto FindObjectWithOuter(const DObject* Outer, FName Name, const DObject* Ignore = nullptr) const -> DObject*;
		COREDOBJECT_API auto IsObjectNameAvailable(const DObject* Outer, FName Name, const DObject* Ignore = nullptr) const -> bool;
		auto IsReconstructingObject(const DObject* Object) const -> bool
		{
			return std::ranges::contains(Reconstructing, Object, &FReconstruction::Object);
		}
		auto IsReconstructingObjects() const -> bool { return !Reconstructing.empty(); }

	private:
		static auto MakeKey(const FDObjectItem& Item) -> FObjectKey;
		auto MarkGarbage(FDObjectItem& Item, bool bAllowTemplate = false) -> void;
		auto CommitGarbage(FDObjectItem& Item, EObjectInternalFlags Flags) -> void;
		auto RemoveGarbage() -> void;
		friend struct Private::FObjectPurge;
		friend auto Private::MarkTemplateObjectHierarchyAsGarbage(DObject* RootObject) -> void;

		struct FReconstruction
		{
			const DObject* Outer;
			FName Name;
			DObject* Object;
		};
		std::vector<FReconstruction> Reconstructing;
		auto FindSlot(const DObject* Object) const -> const FDObjectItem*;
		auto FindSlot(const DObject* Object) -> FDObjectItem*;
		auto FindSlot(FObjectKey Key) const -> const FDObjectItem*;
		auto GetInternalFlags(const FDObjectItem& Item) const -> EObjectInternalFlags;
		auto IsLive(const FDObjectItem& Item) const -> bool;
		auto FindLiveSlot(const DObject* Object) -> FDObjectItem*;
		auto GetSlotChecked(const DObject* Object) -> FDObjectItem&;
		auto Add(DObject* Object, std::optional<uint32> ExistingSlot) -> void;
		auto DetachFromSlot(DObject* Object) -> uint32;
		auto DetachForOverwrite(DObject* Object) -> uint32;
		auto ReleaseSlot(uint32 Index) -> uint32;
		using FObjectBucket = TInlineArray<DObject*, 1>;
		// Borrow once per registration, reparent or removal, never across callbacks.
		struct FIndexedObject
		{
			DObject* Object;
			FDObjectIndexData& Data;
		};
		auto Indexed(DObject* Object) -> FIndexedObject;
		static auto AddToBucket(FObjectBucket& Bucket, FIndexedObject Entry, uint32 FDObjectIndexData::* Index) -> void;
		auto RemoveFromBucket(FObjectBucket& Bucket, FIndexedObject Entry, uint32 FDObjectIndexData::* Index) -> void;
		FChunkedFixedDObjectArray Slots;
		// Until gather materializes Unreachable on each slot, the closed mark defines it.
		bool bGatheringUnreachable = false;
		uint64 ReachabilityEpoch = 1;
		friend struct FUnreachableObjectGather;
		friend struct Private::FMarkCollector;
		friend class Private::FReachabilityAnalysis;
		// Game-thread candidates survive releases and slot reuse until the next mark.
		std::vector<uint32> RootIndices;
		std::atomic_bool AlternateReachable{false};
		auto TrackRootCandidate(uint32 Index) -> void;
		std::vector<uint32> FreeSlots;
		FObjectBucket Objects;
		// This is a non-owning query index. OuterPrivate remains the hierarchy source
		// of truth, including for top-level objects indexed under nullptr.
		std::unordered_map<const DObject*, FObjectBucket> OuterToObjects;
		std::unordered_map<const DClass*, FObjectBucket> ClassToObjects;
		uint64 GarbageObjectCount = 0;
		uint64 Revision = 1;
		uint64 NameRevision = 1;

		// Bucket heads and links are slot indices. The object owns the only copy of its key.
		std::vector<uint32> HashOuter;
		auto NameBucket(const DObject* Outer, FName Name) const -> size_t;
		auto LinkName(FIndexedObject Entry) -> void;
		auto UnlinkName(FIndexedObject Entry) -> void;
		auto FindNameOccupant(const DObject* Outer, FName Name, const DObject* Ignore = nullptr) const -> DObject*;
		auto FindByName(const DObject* Outer, FName Name, auto Accept) const -> DObject*;
		auto ChildrenOf(const DObject* Outer) const -> std::span<DObject* const>;
		auto UpdateObjectIdentity(DObject* Object, DObject* NewOuter, FName NewName) -> void;
		auto AddToOuterIndex(FIndexedObject Entry) -> void;
		auto RemoveFromOuterIndex(FIndexedObject Entry) -> void;

		friend class DObject;
		friend class FObjectKey;
		friend COREDOBJECT_API auto IsValid(const DObject* Object) -> bool;
		friend class DPackage;
		friend class FPackageExportSnapshot;
		friend class PackagePrivate::FCaptureGraph;
		friend COREDOBJECT_API auto MarkObjectHierarchyAsGarbage(DObject* RootObject) -> void;
		friend COREDOBJECT_API auto StaticConstructObject(const FStaticConstructObjectParameters& Params) -> DObject*;
	};

	extern COREDOBJECT_API FDObjectArray GDObjectArray;
}
