#pragma once

#include "CoreMinimal.h"
#include "CoreDObjectAPI.h"
#include "DObject/TransactionObjectEvent.h"

namespace Durin
{
	class FReferenceCollector;
	class DObject;

	// Supplements serialized state with object-owned reconstruction information.
	// Captured annotations own their data and enumerate every retained hard edge.
	// Captured values stay fixed; reinstancing can update their references. Transaction history owns them in process.
	class ITransactionObjectAnnotation
	{
	public:
		virtual ~ITransactionObjectAnnotation() = default;
		// Follows the same callback contract as FChange::AddReferencedObjects.
		virtual auto AddReferencedObjects(FReferenceCollector& Collector) -> void = 0;
		virtual auto GetAllocatedSize() const -> size_t = 0;
		virtual auto SupportsAdditionalObjectChanges() const -> bool { return false; }
		virtual auto ComputeAdditionalObjectChanges(const ITransactionObjectAnnotation* OriginalAnnotation,
			std::unordered_map<DObject*, FTransactionObjectChange>& OutAdditionalObjectChanges) -> void {}
		// Refresh from live state while preserving any recovery participant scope
		// introduced by this snapshot. Ordinary annotations simply use the object hook.
		COREDOBJECT_API virtual auto CreateSnapshot(const DObject& Object) const -> std::shared_ptr<ITransactionObjectAnnotation>;
	};

}
