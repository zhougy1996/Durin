#include "Materials/MaterialUpdateContext.h"

#include "ComponentReregisterContext.h"
#include "Components/PrimitiveComponent.h"
#include "CoreGlobals.h"
#include "DObject/DObjectArray.h"
#include "Materials/Material.h"
#include "Materials/MaterialInstance.h"
#include "Materials/ObjectCacheContext.h"
#include "RenderingThread.h"
#include "Threading/RunnableThread.h"

namespace Durin
{
	FMaterialUpdateContext::FMaterialUpdateContext(uint32 InOptions, std::optional<ERHIBackend> ShaderPlatform)
		: Options(InOptions), Active(!ShaderPlatform || *ShaderPlatform == DMaterialInterface::GetRenderingConfiguration().Backend)
	{
		if (GIsGameThreadIdInitialized) CheckGameThread();
		if (!Active || !IsRenderingThreadRunning()) return;
		if (Options & (EOptions::ReregisterComponents | EOptions::RecreateRenderStates))
		{
			for (auto* Component : GDObjectArray.GetObjectsOfClass<DActorComponent>(EObjectQueryScope::LiveOnly))
			{
				if (!IsValid(Component) || !Component->IsRegistered() || Component->IsBeingDestroyed()) continue;
				if (Options & EOptions::ReregisterComponents)
					Registrations.push_back(std::make_unique<FComponentReregisterContext>(Component));
				else if (auto* Primitive = Cast<DPrimitiveComponent>(Component); Primitive && Primitive->HasSceneProxy())
				{
					RenderStates.emplace_back(Primitive);
					Primitive->DestroyRenderState();
				}
			}
		}
		if (Options & EOptions::SyncWithRenderingThread) FlushRenderingCommands();
	}

	FMaterialUpdateContext::~FMaterialUpdateContext()
	{
		if (!Active) return;
		if (GIsGameThreadIdInitialized) CheckGameThread();
		if ((Options & EOptions::SyncWithRenderingThread) && IsRenderingThreadRunning()) FlushRenderingCommands();
		if (!UpdatedMaterials.empty())
		{
			FObjectCacheContext Objects;
			Update(Objects, nullptr, false);
		}
		for (const auto& Weak : RenderStates)
			if (auto* Primitive = Cast<DPrimitiveComponent>(Weak.Get()); IsValid(Primitive) && Primitive->IsRegistered()
				&& !Primitive->IsBeingDestroyed() && !Primitive->HasSceneProxy())
				Primitive->MarkRenderStateDirty(EPrimitiveRenderStateDirtyFlags::MaterialBinding);
	}

	auto FMaterialUpdateContext::AddMaterial(DMaterial* Material) -> void { AddMaterialInterface(Material); }
	auto FMaterialUpdateContext::AddMaterialInstance(DMaterialInstance* Instance) -> void { AddMaterialInterface(Instance); }
	auto FMaterialUpdateContext::AddMaterialInterface(DMaterialInterface* Interface) -> void
	{
		if (GIsGameThreadIdInitialized) CheckGameThread();
		if (Interface) UpdatedMaterials.insert(Interface);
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
			if (auto* Instance = Cast<DMaterialInstance>(Owner))
			{
				if (Notify) Instance->RefreshParameterBindings(ParentChanged);
				if (!(Options & EOptions::SkipRecacheStaticPermutations) && !Owner->IsDynamicInstance()
					&& Owner->OwnsCookedShaderResource() && CanonicalizeMaterialShaderProperties(Owner->GetStaticProperties())
						!= Owner->CompilationState.LastObservedShaderProperties)
				{
					Owner->CompilationState.AdvanceAuthoredRevision();
					Owner->ScheduleMaterialEdit(&Objects);
				}
			}
			Owner->PSOPrecacheOwner.Invalidate();
			if (!++Owner->RenderChangeCount) ++Owner->RenderChangeCount;
			Owner->bMaterialProxyPublicationDirty = true;
			Owner->PublishCompilationResources(EMaterialRenderDirtyFlags::AllRenderState, {}, this);
			Owner->SubmitMaterialRenderProxyState(EMaterialRenderDirtyFlags::AllRenderState, {}, this);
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

	auto FMaterialUpdateContext::AddProxy(const DMaterialInterface& Owner, FMaterialRenderProxy& Proxy, const FMaterialResource* Resource) -> void
	{
		auto& Item = Publications.emplace_back();
		Item.Proxy = FMaterialRenderProxyRef(&Proxy);
		if (Resource)
		{
			Item.ShaderMap = Resource->GetGameThreadShaderMap();
			Item.Collections = Resource->CollectionBindings;
			Item.Properties = Resource->GetEffectiveProperties(Owner);
			Item.Parameters = Owner.BuildMaterialRenderParameters(*Resource);
		}
		Item.Compiling = Resource && Resource->HasPendingPreparation();
		Proxy.bCompilingInitialized = true;
		Proxy.bGameThreadCompiling = Item.Compiling;
	}
}
