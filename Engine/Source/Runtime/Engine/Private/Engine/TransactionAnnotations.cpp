#include "Engine/TransactionAnnotations.h"

#include "Components/ActorComponent.h"
#include "Components/SceneComponent.h"
#include "CoreGlobals.h"
#include "DObject/Class.h"
#include "DObject/ObjectLifecycle.h"
#include "Engine/Actor.h"

namespace Durin
{

	FActorTransactionAnnotation::FActorTransactionAnnotation(const AActor& Actor, const FActorTransactionAnnotation* Previous)
		: Data{FPersistentObjectRef(const_cast<AActor*>(&Actor)),
			FComponentInstanceDataCache(Actor), FActorRootComponentReconstructionData(Actor, Previous ? &Previous->Data.RootData : nullptr)}
	{
		if (!GUndo && !GIsTransacting) return;
		for (const auto& Component : Actor.GetComponents())
		{
			if (!IsValid(Component.Get()) || Component->GetCreationMethod() != EComponentCreationMethod::Generated) continue;
			auto Observation = DiffUtil::GetDiffableObject(*Component);
			if (!Observation) throw std::runtime_error(Observation.error());
			DiffableComponents.push_back({FActorComponentInstanceSourceInfo(Component.Get()), std::move(*Observation)});
		}
	}

	auto FActorTransactionAnnotation::CreateIfRequired(const AActor& Actor) -> std::shared_ptr<FActorTransactionAnnotation>
	{
		auto Annotation = std::make_shared<FActorTransactionAnnotation>(Actor);
		// Generated components need a historical endpoint even when all use their defaults.
		if (Annotation->Data.ComponentInstanceData.HasInstanceData() || Annotation->Data.RootData.HasInstanceData()
			|| std::ranges::any_of(Actor.GetComponents(), [](const auto& Component) {
				return Component && Component->GetCreationMethod() == EComponentCreationMethod::Generated;
			})) return Annotation;
		return nullptr;
	}

	auto FActorTransactionAnnotation::CreateSnapshot(const DObject& Object) const -> std::shared_ptr<ITransactionObjectAnnotation>
	{
		auto* Actor = Cast<AActor>(const_cast<DObject*>(&Object));
		if (!Actor || Data.Target.Resolve() != Actor) throw std::runtime_error("Actor annotation snapshot refresh target is incompatible.");
		return std::make_shared<FActorTransactionAnnotation>(*Actor, this);
	}
	auto FActorTransactionAnnotation::ComputeAdditionalObjectChanges(const ITransactionObjectAnnotation* OriginalAnnotation,
		std::unordered_map<DObject*, FTransactionObjectChange>& OutAdditionalObjectChanges) -> void
	{
		const auto* Actor = Cast<AActor>(Data.Target.Get());
		if (!Actor) return;
		const auto* Original = dynamic_cast<const FActorTransactionAnnotation*>(OriginalAnnotation);
		for (const auto& Component : Actor->GetComponents())
		{
			FActorGeneratedComponentKey Key;
			if (!IsValid(Component.Get()) || !Actor->GetGeneratedComponentKey(Component.Get(), Key)) continue;
			auto FindObservation = [&](const FActorTransactionAnnotation& Annotation) -> const FDiffableObject* {
				for (const auto& Entry : Annotation.DiffableComponents)
					if (Entry.Source.MatchesComponent(*Component, &Key)) return &Entry.Observation;
				return nullptr;
			};
			const auto* Before = Original ? FindObservation(*Original) : nullptr;
			const auto* After = FindObservation(*this);
			if (!Before && !After) continue;
			FTransactionObjectChange Change;
			if (After)
			{
				FDiffableObject Absent;
				if (!Before)
				{
					Absent.ObjectInfo = After->ObjectInfo;
					Absent.ObjectInfo.bIsPendingKill = true;
				}
				auto Diff = DiffUtil::GenerateObjectDiff(Before ? *Before : Absent, *After, *Component);
				if (!Diff) throw std::runtime_error(Diff.error());
				Change = std::move(*Diff);
				std::erase(Change.ChangedProperties, FName("CreationMethod"));
				if (const auto* Scene = Cast<DSceneComponent>(Component.Get()); Scene && Scene != Actor->GetRootComponent()
					&& Scene->IsTransformModifiedByConstructionScript())
					std::erase_if(Change.ChangedProperties, &DSceneComponent::IsRelativeTransformProperty);
			}
			else
			{
				Change = FTransactionObjectChange(Before->ObjectInfo.Identity, Before->ObjectInfo.OriginalFlags);
				Change.bHasPendingKillChange = true;
			}
			if (!Change.HasChanges()) continue;
			auto [Entry, Inserted] = OutAdditionalObjectChanges.try_emplace(Component.Get(), std::move(Change));
			if (!Inserted)
			{
				auto& Existing = Entry->second;
				for (auto Name : Change.ChangedProperties)
					if (!std::ranges::contains(Existing.ChangedProperties, Name)) Existing.ChangedProperties.push_back(Name);
				Existing.bNameChanged |= Change.bNameChanged;
				Existing.bOuterChanged |= Change.bOuterChanged;
				Existing.bNonPropertyDataChanged |= Change.bNonPropertyDataChanged;
				Existing.bHasPendingKillChange |= Change.bHasPendingKillChange;
			}
		}
	}

	auto FActorTransactionAnnotation::AddReferencedObjects(FReferenceCollector& Collector) -> void
	{
		Data.Target.AddReferencedObjects(Collector);
		Data.ComponentInstanceData.AddReferencedObjects(Collector);
		Data.RootData.AddReferencedObjects(Collector);
		for (auto& Entry : DiffableComponents)
		{
			Entry.Source.AddReferencedObjects(Collector);
			// Observation keys follow replacement but never keep a retired generation alive.
			if (!IsGarbageCollecting()) Entry.Observation.AddReferencedObjects(Collector);
		}
	}
	auto FActorTransactionAnnotation::GetAllocatedSize() const -> size_t
	{
		constexpr auto Limit = std::numeric_limits<size_t>::max();
		const auto CacheSize = Data.ComponentInstanceData.GetAllocatedSize(), RootSize = Data.RootData.GetAllocatedSize();
		if (CacheSize == Limit || RootSize == Limit) return Limit;
		// Cache/root objects are inline in Data; count only their dynamic storage again.
		const auto CacheBytes = CacheSize - sizeof(Data.ComponentInstanceData);
		const auto RootBytes = RootSize - sizeof(Data.RootData);
		if (CacheBytes > Limit - sizeof(*this) || RootBytes > Limit - sizeof(*this) - CacheBytes) return Limit;
		size_t Total = sizeof(*this) + CacheBytes + RootBytes;
		if (DiffableComponents.capacity() > (Limit - Total) / sizeof(FDiffableComponentInfo)) return Limit;
		Total += DiffableComponents.capacity() * sizeof(FDiffableComponentInfo);
		for (const auto& Entry : DiffableComponents)
		{
			size_t Bytes = 0;
			if (!Entry.Observation.TryGetAllocatedSize(Bytes) || Bytes > Limit - Total) return Limit;
			Total += Bytes;
		}
		return Total;
	}
}
