#include "Materials/MaterialUpdateContext.h"

#include "Components/PrimitiveComponent.h"
#include "CoreGlobals.h"
#include "Materials/MaterialInterface.h"
#include "Materials/MaterialInstance.h"
#include "Materials/ObjectCacheContext.h"
#include "Threading/RunnableThread.h"
#include "RenderingThread.h"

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
		if (UpdatedMaterials.empty()) return;
		std::vector<DMaterialInterface*> Roots(UpdatedMaterials.begin(), UpdatedMaterials.end());
		UpdatedMaterials.clear();
		const bool DynamicOnly = Roots.size() == 1 && Roots.front()->IsDynamicInstance();
		const auto Dependents = DynamicOnly
			? TObjectCacheIterator<DMaterialInterface>({}) : Objects.GetMaterialsAffectedByMaterials(Roots);
		// Explicit roots may be private to a loading package and absent from discovery.
		std::unordered_set<DMaterialInterface*> Affected(Roots.begin(), Roots.end());
		for (auto* Owner : Dependents) Affected.insert(Owner);
		// A child may switch drawing resources while its parent's requests stay valid.
		// Discover once, before publication consumes the closure or calls out to the editor.
		if (IsRenderingThreadRunning() && !DynamicOnly)
			for (auto* Primitive : Objects.GetPrimitivesUsingMaterials(Affected))
				Primitive->MarkRenderStateDirty();
		auto Publish = [&](auto&& Self, DMaterialInterface* Owner) -> void {
			if (!Affected.erase(Owner) || !IsValid(Owner)) return;
			if (auto* Parent = Owner->GetParent()) Self(Self, Parent);
#if DURIN_WITH_EDITOR
			if (Notify)
				if (auto* Instance = Cast<DMaterialInstance>(Owner)) Instance->RefreshParameterBindings(ParentChanged);
#endif
			Owner->CollectMaterialResources(*this);
		};
		for (auto* Root : Roots) Publish(Publish, Root);
		for (auto* Owner : Dependents) Publish(Publish, Owner);
		Submit();
		if (Notify)
		{
			Objects.EndDiscovery();
			Notify->BroadcastParameterChanges(Dependents);
		}
	}

	auto FMaterialUpdateContext::AddResource(const std::shared_ptr<FMaterial>& Resource) -> void
	{
		Resources.try_emplace(Resource, Resource->GetGameThreadShaderMap(),
			Resource->GetResourceStatus().State == EMaterialResourceState::Preparing);
	}

#if DURIN_WITH_EDITOR
	void FMaterialUpdateContext::BindDemand(FMaterialRenderBinding& Binding, const DMaterialInterface* Source)
	{
		std::shared_ptr<std::atomic<uint32>> Counter;
		if (Source)
		{
			auto& Demand = Source->RenderDemand[Binding.Configuration];
			if (!Demand) Demand = std::make_shared<std::atomic<uint32>>(0);
			Counter = Demand;
		}
		Binding.SetDemand(std::move(Counter));
	}
#endif

	auto FMaterialUpdateContext::AddBinding(const DMaterialInterface& Owner, FMaterialRenderBinding& Binding, const std::shared_ptr<FMaterialResource>& Resource) -> void
	{
#if DURIN_WITH_EDITOR
		BindDemand(Binding, Owner.ResolveShaderResourceOwner());
#endif
		if (Resource) AddResource(Resource);
		Bindings.emplace_back(&Binding, Resource, Resource ? Owner.ResolveDrawPolicy(*Resource) : FMaterialDrawPolicy{});
	}
}
