#pragma once

#include "CoreMinimal.h"
#include "EngineAPI.h"
#include "DObject/TransactionObjectAnnotation.h"
#include "DObject/TransactionDiff.h"
#include "DObject/TransactionObjectReference.h"
#include "Engine/ComponentInstanceDataCache.h"
#include "Misc/Transaction.h"

namespace Durin
{
	class AActor;
	struct FActorTransactionAnnotationData
	{
		FPersistentObjectRef Target;
		FComponentInstanceDataCache ComponentInstanceData;
		FActorRootComponentReconstructionData RootData;
	};

	// Supplements Actor serialization with component instance data and conditional
	// generated-root reconstruction data. Construction owns derived component fields.
	class FActorTransactionAnnotation final : public ITransactionObjectAnnotation
	{
	public:
		ENGINE_API explicit FActorTransactionAnnotation(const AActor& Actor, const FActorTransactionAnnotation* Previous = nullptr);
		ENGINE_API static auto CreateIfRequired(const AActor& Actor) -> std::shared_ptr<FActorTransactionAnnotation>;
		ENGINE_API auto CreateSnapshot(const DObject& Object) const -> std::shared_ptr<ITransactionObjectAnnotation> override;
		auto SupportsAdditionalObjectChanges() const -> bool override { return true; }
		ENGINE_API auto ComputeAdditionalObjectChanges(const ITransactionObjectAnnotation* OriginalAnnotation,
			std::unordered_map<DObject*, FTransactionObjectChange>& OutAdditionalObjectChanges) -> void override;
		auto GetComponentInstanceDataCache() const -> const FComponentInstanceDataCache& { return Data.ComponentInstanceData; }
		auto GetRootReconstructionData() const -> const FActorRootComponentReconstructionData& { return Data.RootData; }
		ENGINE_API auto AddReferencedObjects(FReferenceCollector& Collector) -> void override;
		ENGINE_API auto GetAllocatedSize() const -> size_t override;
	private:
		struct FDiffableComponentInfo
		{
			FActorComponentInstanceSourceInfo Source;
			FDiffableObject Observation;
		};
		FActorTransactionAnnotationData Data;
		std::vector<FDiffableComponentInfo> DiffableComponents;
	};
}
