#include "Materials/MaterialUpdateContext.h"

#include "Components/PrimitiveComponent.h"
#include "CoreGlobals.h"
#include "Materials/MaterialInterface.h"
#include "Materials/MaterialInstance.h"
#include "Materials/ObjectCacheContext.h"
#include "PSOPrecacheComponent.h"
#include "Threading/RunnableThread.h"

namespace Durin
{
	FMaterialUpdateContext::~FMaterialUpdateContext()
	{
		if (UpdatedMaterials.empty()) return;
		if (GIsGameThreadIdInitialized) CheckGameThread();
		FObjectCacheContext Objects;
		Update(Objects, nullptr, false);
	}

	auto FMaterialUpdateContext::AddMaterialInterface(DMaterialInterface* Interface) -> void
	{
		if (GIsGameThreadIdInitialized) CheckGameThread();
		if (Interface) UpdatedMaterials.insert(Interface);
	}

	auto FMaterialUpdateContext::CommitEdit(FObjectCacheContext& Objects, DMaterialInterface& Root, bool Notify, bool ParentChanged) -> void
	{
		AddMaterialInterface(&Root);
		Update(Objects, Notify ? &Root : nullptr, ParentChanged);
	}

	auto FMaterialUpdateContext::Update(FObjectCacheContext& Objects, DMaterialInterface* Notify, bool ParentChanged) -> void
	{
		std::vector<DMaterialInterface*> Roots(UpdatedMaterials.begin(), UpdatedMaterials.end());
		UpdatedMaterials.clear();
		const auto Dependents = Roots.size() == 1 && Roots.front()->IsDynamicInstance()
			? TObjectCacheIterator<DMaterialInterface>({}) : Objects.GetMaterialsAffectedByMaterials(Roots);
		// Explicit roots may be private to a loading package and absent from discovery.
		std::unordered_set<DMaterialInterface*> Affected(Roots.begin(), Roots.end());
		for (auto* Owner : Dependents) Affected.insert(Owner);
		auto Publish = [&](auto&& Self, DMaterialInterface* Owner) -> void {
			if (!Affected.erase(Owner) || !IsValid(Owner) || !Owner->bAcceptingMaterialProxyPublications) return;
			if (auto* Parent = Owner->GetParent()) Self(Self, Parent);
			if (Notify)
				if (auto* Instance = Cast<DMaterialInstance>(Owner)) Instance->RefreshParameterBindings(ParentChanged);
			if (!++Owner->RenderChangeCount) ++Owner->RenderChangeCount;
			Owner->CollectMaterialResources(*this);
		};
		for (auto* Root : Roots) Publish(Publish, Root);
		for (auto* Owner : Dependents) Publish(Publish, Owner);
		Submit();
		// A child may leave a shared parent resource whose requests remain valid.
		if (ParentChanged && IsComponentPSOPrecachingEnabled())
			for (auto* Root : Roots)
				for (auto* Primitive : Objects.GetPrimitivesAffectedByMaterial(Root))
					if (Primitive->GetPSOPrecacheComponentData().IsPSOPrecacheCalled())
						Primitive->MarkRenderStateDirty(EPrimitiveRenderStateDirtyFlags::MaterialBinding);
		if (Notify)
		{
			Objects.EndDiscovery();
			Notify->BroadcastParameterChanges(Dependents);
		}
	}

	auto FMaterialUpdateContext::AddResource(const std::shared_ptr<FMaterial>& Resource) -> void
	{
		Resources.try_emplace(Resource, Resource->GetGameThreadShaderMap(),
			Resource->GetEffectiveProperties(), Resource->HasPendingPreparation());
	}

	auto FMaterialUpdateContext::AddProxy(const DMaterialInterface& Owner, FMaterialRenderProxy& Proxy, const std::shared_ptr<FMaterialResource>& Resource) -> void
	{
		if (Resource) AddResource(Resource);
		Proxies.emplace_back(FMaterialRenderProxyRef(&Proxy), Resource,
			Resource ? Owner.BuildMaterialRenderParameters(*Resource) : FMaterialInstanceParameterSet{});
	}
}
