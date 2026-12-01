#pragma once

#include "CoreMinimal.h"
#include "DObject/TransactionSerialization.h"
#include "DObject/TransactionObjectEvent.h"

namespace Durin
{
	namespace DiffUtil
	{
		// Observe a live object under its recorded serialization policy.
		COREDOBJECT_API auto GetDiffableObject(DObject& Object,
			const FDiffableObject* CapturePolicy = nullptr) -> std::expected<FDiffableObject, std::string>;
		// An identity-only pending-kill observation compares restored data against the native template.
		COREDOBJECT_API auto GenerateObjectDiff(const FDiffableObject& OldObject, const FDiffableObject& NewObject) -> std::expected<FTransactionObjectChange, std::string>;
		// The caller matched both observations to this live instance by reconstruction identity.
		COREDOBJECT_API auto GenerateObjectDiff(const FDiffableObject& OldObject, const FDiffableObject& NewObject,
			const DObject& MatchedInstance) -> std::expected<FTransactionObjectChange, std::string>;
	}
}
