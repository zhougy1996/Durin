#pragma once

#include "CoreMinimal.h"
#include "DObject/Archive.h"
#include "DObject/TransactionObjectReference.h"
#include "DObject/TransactionObjectId.h"
#include "Misc/Transaction.h"

namespace Durin
{
	// Replay stores table indices in immutable bytes. History retains targets captured from both hard and weak fields.
	struct FSerializedObject
	{
		std::shared_ptr<const FByteBuffer> SerializedData = std::make_shared<const FByteBuffer>();
		std::vector<FPersistentObjectRef> ReferencedObjects;
		COREDOBJECT_API auto AddReferencedObjects(FReferenceCollector& Collector) -> void;
		COREDOBJECT_API auto operator==(const FSerializedObject& Other) const -> bool;
	};

	// Metadata captured alongside the payload, never a mutable identity registry.
	struct FSerializedObjectInfo
	{
		FPersistentObjectRef Target, Class, Outer, Package;
		FTransactionObjectId Identity;
		EObjectFlags OriginalFlags = EObjectFlags::NoFlags;
		bool bIsPendingKill = false;
		auto WasTransient() const -> bool { return EnumHasAnyFlags(OriginalFlags, EObjectFlags::Transient); }
		COREDOBJECT_API auto AddReferencedObjects(FReferenceCollector& Collector) -> void;
		auto operator==(const FSerializedObjectInfo& Other) const -> bool
		{
			return Target == Other.Target && Class == Other.Class && Outer == Other.Outer
				&& Package == Other.Package && bIsPendingKill == Other.bIsPendingKill && OriginalFlags == Other.OriginalFlags && Identity.OriginalName == Other.Identity.OriginalName;
		}
	};

	struct FTransactionSchema
	{
		FByteBuffer Layout;
		std::vector<FArchiveFieldDescriptor> Fields;
		auto operator==(const FTransactionSchema&) const -> bool = default;
	};

	// Compatibility, filtering and reference layout belong to transfer, not annotations.
	struct FTransactionSerializationContext
	{
		FTransactionSchema Schema;
		FArchiveVersionContext Versions;
		std::vector<FName> ExcludedMembers;
		std::vector<uint64> ReferenceOffsets;
		COREDOBJECT_API auto IsCompatibleWith(const FTransactionSerializationContext& Other) const -> bool;
	};

	struct FSerializedTaggedData
	{
		FName DeclaringType;
		FName Name;
		uint64 Begin = 0, End = 0;
		bool bReflected = false;
		auto operator==(const FSerializedTaggedData&) const -> bool = default;
	};

	// One capture owns the reference slots used by replay and diff.
	struct FDiffableObject
	{
		FSerializedObjectInfo ObjectInfo;
		std::optional<FSerializedObject> SerializedObject;
		std::shared_ptr<const FTransactionSerializationContext> SerializationContext;
		std::vector<FSerializedTaggedData> SerializedTaggedData;
		COREDOBJECT_API auto AddReferencedObjects(FReferenceCollector& Collector) -> void;
		COREDOBJECT_API auto TryGetAllocatedSize(size_t& OutBytes) const -> bool;
	};

	// These helpers never acquire or restore transaction annotations and never
	// compensate a failed load. The replay coordinator owns that failure policy.
	COREDOBJECT_API auto CaptureSerializedObject(DObject& Object,
		const FDiffableObject* CapturePolicy = nullptr)
		-> std::expected<FDiffableObject, std::string>;
	// A load fault propagates at the failing field or metadata change, preserving earlier writes.
	COREDOBJECT_API auto LoadSerializedObject(DObject& Object, const FDiffableObject& Capture) -> void;
}
