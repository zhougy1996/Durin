#include "RHICommandList.h"
#include "EditorSupportDelegates.h"
#include "Materials/MaterialRenderProxy.h"
#include "Materials/MaterialUpdateContext.h"
#include "Materials/MaterialShaderMap.h"
#include "Materials/MaterialCompilationConfiguration.h"
#include "Materials/MaterialInterface.h"

#include "RenderingThread.h"
#include "Rendering/SceneInterface.h"
#include "Threading/RunnableThread.h"

namespace Durin
{
	namespace
	{
		// The node address identifies both proxy and configuration. Render thread only.
		std::unordered_set<FMaterialRenderBinding*> DeferredUniformExpressions;

		// Stop before the writer when checking whether a descendant shadows an edit.
		auto FindOverride(const FMaterialProxyParameters* Node, const FUniformExpressionSet& Program,
			const FMaterialInputIndex& Input, FName Name, const FMaterialProxyParameters* Stop = nullptr)
			-> const FMaterialParameterValue*
		{
			for (uint32 Depth = 0; Node && Node != Stop && Depth < MaterialMaximumParentDepth; ++Depth, Node = Node->Parent.get())
			{
				const auto It = Node->Local.find({Input.Type, Name});
				if (It != Node->Local.end() && Program.Matches(Input, It->second)) return &It->second;
			}
			return nullptr;
		}
	}

	void FMaterialRenderBinding::CancelCacheUniformExpressions()
	{
		DeferredUniformExpressions.erase(this);
		bUniformsRequested = false;
	}

	void FMaterialRenderBinding::RequestUniformExpressions() const
	{
		if (Proxy.bOwnerReleased || bUniformsRequested) return;
		bUniformsRequested = true;
		DeferredUniformExpressions.insert(const_cast<FMaterialRenderBinding*>(this));
	}

	void FMaterialRenderProxy::UpdateDeferredCachedUniformExpressions(FRHICommandListImmediate& Commands,
		const std::function<void(const std::shared_ptr<const FMaterialShaderMap>&, FUniformExpressionCache&)>& Publish)
	{
		CheckRenderingThread();
		check(!Commands.IsInsideRenderPass());
		for (const auto Level : SupportedMaterialFeatureLevels)
			for (const auto Quality : SupportedMaterialQualityLevels)
				if (auto* Default = GetDefaultMaterial_RenderThread(Level, Quality)) Default->RequestUniformExpressions();
		if (DeferredUniformExpressions.empty()) return;
		for (auto* Binding : std::exchange(DeferredUniformExpressions, {}))
		{
			const auto& Material = Binding->MaterialResource;
			if (!Binding->bUniformsRequested || !Material || !Material->IsRenderingThreadShaderMapComplete()) continue;
			const auto& Map = Material->GetRenderingThreadShaderMap();
			auto& Cache = Binding->UniformExpressionCache;
			if (Cache.IsUpToDate(Map.get()) || !Binding->EvaluateUniformExpressions(Map)) continue;
			if (!Binding->Proxy.IsInitialized()) Binding->Proxy.InitResource(Commands);
			Publish(Map, Cache);
		}
	}

	auto FMaterialRenderProxy::ReleaseRHIForAllResources() -> void
	{
		std::vector<FMaterialRenderProxy*> Proxies;
		VisitInitializedRenderResources([&](FRenderResource& Resource) {
			if (auto* Proxy = dynamic_cast<FMaterialRenderProxy*>(&Resource)) Proxies.push_back(Proxy);
		});
		for (auto* Proxy : Proxies)
		{
			std::vector<FMaterialRenderBinding*> Requested;
			for (auto* Binding : Proxy->PublishedBindings)
				if (Binding->bUniformsRequested) Requested.push_back(Binding);
			Proxy->ReleaseResource();
			for (auto* Binding : Requested) Binding->RequestUniformExpressions();
		}
	}

	// Scene attachment runs on the render thread. Persistent views and reparenting
	// run on the game thread. Only these transitions touch the demand counter.
	void FMaterialRenderBinding::ChangeDemand(int Delta)
	{
#if DURIN_WITH_EDITOR
		std::scoped_lock Lock(DemandMutex);
		check(Delta > 0 || ActiveBindings);
		ActiveBindings += Delta;
		if (Demand) Demand->fetch_add(Delta, std::memory_order_relaxed);
#endif
	}

#if DURIN_WITH_EDITOR
	void FMaterialRenderBinding::SetDemand(std::shared_ptr<std::atomic<uint32>> Counter)
	{
		std::scoped_lock Lock(DemandMutex);
		if (Counter == Demand) return;
		if (Demand) Demand->fetch_sub(ActiveBindings, std::memory_order_relaxed);
		Demand = std::move(Counter);
		if (Demand) Demand->fetch_add(ActiveBindings, std::memory_order_relaxed);
	}
#endif

	auto FMaterialRenderBinding::AddSceneReference(FSceneInterface& Scene) -> void
	{
		CheckRenderingThread();
		RequestUniformExpressions();
		auto& References = SceneReferences[&Scene];
		if (++References == 1) ChangeDemand(1);
	}
	auto FMaterialRenderBinding::RemoveSceneReference(FSceneInterface& Scene) -> void
	{
		CheckRenderingThread();
		const auto Found = SceneReferences.find(&Scene); require(Found != SceneReferences.end() && Found->second);
		if (!--Found->second)
		{
			SceneReferences.erase(Found);
			if (SceneReferences.empty()) CancelCacheUniformExpressions();
			ChangeDemand(-1);
		}
	}
	auto FMaterialRenderProxy::ReleaseRHI() -> void
	{
		for (auto* Binding : PublishedBindings) Binding->ReleaseRHI();
	}

	void FMaterialRenderBinding::ReleaseRHI()
	{
		CancelCacheUniformExpressions();
		bHasValidatedOpaqueDepth = false;
		NotifyScenes_RenderThread(true);
		UniformExpressionCache.ReleaseRHI();
	}
	void FMaterialRenderProxyDeleter::operator()(FMaterialRenderProxy* Proxy) const
	{
		auto Retire = [Proxy] {
			Proxy->ReleaseOwner();
			DeleteRenderResource(Proxy);
		};
		if (IsRenderingThreadRunning() && !IsInRenderingThread())
			EnqueueRenderCommandDeferred("RetireMaterialProxy", [Retire](FRHICommandListImmediate&) { Retire(); });
		else Retire();
	}

	namespace
	{
		template<class T, class F> auto QueueMaterialUpdate(T* Target, F Work) -> void
		{
			if (GIsGameThreadIdInitialized) CheckGameThread();
			EnqueueRenderCommand("UpdateMaterialResource", [Target, Work = std::move(Work)](FRHICommandListImmediate&) mutable {
				Work(*Target);
			});
#if DURIN_WITH_EDITOR
				FEditorSupportDelegates::RedrawAllViewports.Broadcast();
#endif
		}
	}
	auto FMaterialUpdateContext::Submit() -> void
	{
		if (Bindings.empty() && Resources.empty() && Parameters.empty()) return;
		EnqueueRenderCommand("UpdateMaterials", [Items = std::move(Bindings), Updates = std::move(Resources),
			States = std::move(Parameters)](FRHICommandListImmediate&) mutable {
			Apply_RenderThread(Items, Updates, States);
		});
#if DURIN_WITH_EDITOR
			FEditorSupportDelegates::RedrawAllViewports.Broadcast();
#endif
	}

	void FMaterialUpdateContext::Apply_RenderThread(std::span<FBinding> Items, FResources& Updates, std::span<FParameters> States)
	{
		CheckRenderingThread();
		// Compare against the incoming state before changing a shared resource. A
		// direct caller may already have replaced the map on the same resource.
		std::unordered_map<FSceneInterface*, std::vector<FMaterialRenderBinding*>> Scenes;
		const auto Installed = [](const FMaterial& Material) {
			return FPublication{Material.GetRenderingThreadShaderMap(), Material.IsPreparing_RenderThread()};
		};
		const auto Incoming = [&](const std::shared_ptr<const FMaterial>& Material) {
			const auto It = Updates.find(std::const_pointer_cast<FMaterial>(Material));
			return It == Updates.end() ? Installed(*Material) : It->second;
		};
		const auto Collect = [&](FMaterialRenderBinding* Binding, bool RetireDraws) {
			for (const auto& [Scene, References] : Binding->SceneReferences)
			{
				auto& Materials = Scenes[Scene];
				if (RetireDraws) Materials.push_back(Binding);
			}
		};
		std::unordered_map<FMaterialRenderBinding*, bool> Reused;
		for (auto& [Binding, Material, Policy] : Items)
		{
			if (Binding->Proxy.bOwnerReleased) continue;
			const auto& Old = Binding->MaterialResource;
			if (Old && Material && Old != Material && Binding->DrawPolicy == Policy)
			{
				const auto Current = Installed(*Old);
				// Cached commands may still hold the old resource after the switch.
				if (Current.ShaderMap && Current == Incoming(Material) && Current == Incoming(Old))
					Reused.emplace(Binding, !Binding->SceneReferences.empty() && Binding->HasStableOpaqueDepth_RenderThread());
			}
			Binding->InvalidateParameters_RenderThread();
			if (!Reused.contains(Binding)) Collect(Binding, true);
		}
		for (auto& [Proxy, State] : States)
			if (!Proxy->bOwnerReleased) *Proxy->Parameters = std::move(State);
		for (const auto& [Binding, Stable] : Reused)
			if (!Binding->SceneReferences.empty()) Collect(Binding, Stable != Binding->HasStableOpaqueDepth_RenderThread());
		for (auto& [Scene, Materials] : Scenes)
		{
			if (!Materials.empty()) Scene->UpdateStaticDrawListsForMaterials(Materials);
			Scene->InvalidateOcclusionHistory_RenderThread();
		}
		for (auto& [Material, State] : Updates)
			Material->SetRenderingThreadShaderMap(std::move(State.ShaderMap), State.Preparing);
		for (auto& [Binding, Material, Policy] : Items)
		{
			if (Binding->Proxy.bOwnerReleased) continue;
			auto& Published = Binding->Proxy.PublishedBindings;
			if (!std::ranges::contains(Published, Binding)) Published.push_back(Binding);
			Binding->MaterialResource = std::move(Material);
			Binding->DrawPolicy = Policy;
			if (Reused.contains(Binding)) continue;
			const auto* Map = Binding->GetShaderMap_RenderThread();
			Binding->UniformExpressionCache.ReleaseIncompatibleBuffer(Map);
			Binding->bHasValidatedOpaqueDepth = false;
		}
	}

	auto FMaterialRenderBinding::InvalidateStaticDrawLists_RenderThread() -> void
	{
		FMaterialRenderBinding* Material = this;
		for (const auto& [Scene, References] : SceneReferences) Scene->UpdateStaticDrawListsForMaterials(std::span(&Material, 1));
	}
	void FMaterialRenderBinding::NotifyScenes_RenderThread(bool RetireDraws)
	{
		for (const auto& [Scene, References] : SceneReferences) Scene->InvalidateOcclusionHistory_RenderThread();
		if (RetireDraws) InvalidateStaticDrawLists_RenderThread();
	}
	auto FMaterialRenderBinding::GetShaderMap_RenderThread() const -> const FMaterialShaderMap*
	{
		return MaterialResource ? MaterialResource->GetRenderingThreadShaderMap().get() : nullptr;
	}

	void FMaterialRenderProxy::RebindParameters(FMaterialProxyParameters State)
	{
		if (!IsRenderingThreadRunning())
		{
			*Parameters = std::move(State);
			return;
		}
		QueueMaterialUpdate(this, [State = std::move(State)](FMaterialRenderProxy& Proxy) mutable {
			if (Proxy.bOwnerReleased) return;
			std::vector<std::pair<FMaterialRenderBinding*, bool>> DepthChecks;
			for (auto* Binding : Proxy.PublishedBindings)
			{
				if (!Binding->SceneReferences.empty())
					DepthChecks.emplace_back(Binding, Binding->HasStableOpaqueDepth_RenderThread());
				Binding->InvalidateParameters_RenderThread();
				Binding->bHasValidatedOpaqueDepth = false;
			}
			*Proxy.Parameters = std::move(State);
			for (const auto& [Binding, Stable] : DepthChecks)
				Binding->NotifyScenes_RenderThread(Stable != Binding->HasStableOpaqueDepth_RenderThread());
		});
	}

	void FMaterialRenderProxy::UpdateParameters(std::vector<FWrite> Writes, std::vector<FMaterialRenderProxy*> Dependents)
	{
		auto Apply = [Writes = std::move(Writes), Dependents = std::move(Dependents)](FMaterialRenderProxy& Source) mutable {
			if (Source.bOwnerReleased) return;
			std::vector<std::pair<FMaterialRenderBinding*, bool>> DepthChecks;
			const auto Invalidate = [&](FMaterialRenderProxy& Proxy) {
				for (auto* Binding : Proxy.PublishedBindings)
				{
					const auto* Map = Binding->GetShaderMap_RenderThread();
					if (!Map) continue;
					const auto& Program = Map->GetUniformExpressionSet();
					bool Numeric = false, Resources = false;
					for (const auto& [Key, Value] : Writes)
					{
						const auto Input = Map->FindParameterInput(Key.Type, {.Name = Key.Name});
						if (!Input) continue;
						if (FindOverride(Proxy.Parameters.get(), Program, *Input, Key.Name, Source.Parameters.get())) continue;
						if (Input->IsTexture()) Resources = true;
						else Numeric = true;
					}
					if (!Numeric && !Resources) continue;
					const bool Safe = !Resources && Binding->bHasValidatedOpaqueDepth && Program.Preshader.Instructions.empty();
					if (!Safe && !Binding->SceneReferences.empty())
						DepthChecks.emplace_back(Binding, Binding->HasStableOpaqueDepth_RenderThread());
					Binding->InvalidateParameters_RenderThread(!Numeric);
					if (!Safe) Binding->bHasValidatedOpaqueDepth = false;
				}
			};
			Invalidate(Source);
			for (auto* Proxy : Dependents) Invalidate(*Proxy);
			// Publish the whole batch between depth checks, including override removals.
			for (auto& [Key, Value] : Writes)
				if (Value) Source.Parameters->Local.insert_or_assign(Key, std::move(*Value));
				else Source.Parameters->Local.erase(Key);
			for (const auto& [Binding, Stable] : DepthChecks)
				Binding->NotifyScenes_RenderThread(Stable != Binding->HasStableOpaqueDepth_RenderThread());
		};
		if (IsRenderingThreadRunning()) QueueMaterialUpdate(this, std::move(Apply));
		else Apply(*this);
	}

	void FMaterialRenderBinding::RefreshTextureBindings_GameThread()
	{
		QueueMaterialUpdate(this, [](auto& Binding) {
			if (!Binding.Proxy.bOwnerReleased) Binding.InvalidateParameters_RenderThread(true);
		});
	}

	void FMaterialRenderBinding::InvalidateParameters_RenderThread(bool ResourcesOnly)
	{
		CheckRenderingThread();
		if (ResourcesOnly) UniformExpressionCache.InvalidateResources();
		else UniformExpressionCache.InvalidateUniformExpressionCache();
		if (bUniformsRequested) DeferredUniformExpressions.insert(this);
	}

	auto FMaterialRenderBinding::HasStableOpaqueDepth_RenderThread() -> bool
	{
		CheckRenderingThread();
		const auto* Map = GetShaderMap_RenderThread();
		if (!Map || MaterialResource->IsPreparing_RenderThread() || Map->MaterialModifiesMeshPosition()) return false;
		const auto Draw = GetDrawBinding(GetFeatureLevel());
		bHasValidatedOpaqueDepth = Draw && !Draw->Properties.bIsSky
			&& Draw->Properties.BlendMode == EMaterialBlendMode::Opaque
			&& Draw->Properties.DepthWritePolicy != EMaterialDepthWritePolicy::Disabled
			&& EvaluateUniformExpressions_RenderThread();
		return bHasValidatedOpaqueDepth;
	}

	auto FMaterialRenderBinding::GetMaterialNoFallback(ERHIFeatureLevel Level) const -> const FMaterial*
	{
		check(IsInRenderingThread() || IsInWorkerThread());
		if (Configuration.FeatureLevel != Level) return nullptr;
		return GetShaderMap_RenderThread() ? MaterialResource.get() : nullptr;
	}

	auto FMaterialRenderBinding::GetFallback(ERHIFeatureLevel Level) const -> const FMaterialRenderBinding*
	{
		if (Level != Configuration.FeatureLevel) return nullptr;
		const auto* Default = FMaterialRenderProxy::GetDefaultMaterial_RenderThread(Level, Configuration.Quality);
		return Default && Default != this && Default->Configuration == Configuration ? Default : nullptr;
	}

	auto FMaterialRenderBinding::GetDrawBinding(ERHIFeatureLevel Level) const -> std::optional<FMaterialDrawBinding>
	{
		const auto* Material = GetMaterialNoFallback(Level);
		if (!Material || !Material->IsRenderingThreadShaderMapComplete()) return {};
		const auto& Compiled = Material->GetRenderingThreadShaderMap()->GetCompilationOutput().StaticProperties;
		return FMaterialDrawBinding{*this, *Material, DrawPolicy.Apply(Compiled)};
	}

	auto FMaterialRenderBinding::GetMaterialWithFallback(ERHIFeatureLevel Level) const -> FMaterialDrawBinding
	{
		for (auto* Proxy = this; ; Proxy = Proxy->GetFallback(Level))
		{
			requiref(Proxy, "A complete default surface material is required for feature level {}.", static_cast<uint32>(Level));
			if (auto Draw = Proxy->GetDrawBinding(Level)) return *Draw;
		}
	}

	auto FMaterialRenderBinding::EvaluateUniformExpressions_RenderThread() const -> bool
	{
		CheckRenderingThread();
		if (Proxy.bOwnerReleased) return false;
		RequestUniformExpressions();
		return MaterialResource && EvaluateUniformExpressions(MaterialResource->GetRenderingThreadShaderMap());
	}

	auto FMaterialRenderBinding::EvaluateUniformExpressions(const std::shared_ptr<const FMaterialShaderMap>& Map) const -> bool
	{
		if (!Map || !Map->GetUniformProgram()) return false;
		if (UniformExpressionCache.IsEvaluatedFor(Map.get())) return true;
		FMaterialUniformInputs Inputs(Map->GetUniformProgram());
		Map->GetUniformExpressionSet().VisitInputs([&](const FMaterialInputIndex& Input) {
			if (const auto* Name = Input.Id.GetName())
				if (const auto* Value = FindOverride(Proxy.Parameters.get(), Map->GetUniformExpressionSet(), Input, FName(*Name)))
					Inputs.SetParameter(Input, *Value);
		});
		if (!UniformExpressionCache.Evaluate(Map, Inputs)) return false;
		// CPU-only evaluation (e.g. mesh classification) needs no device teardown.
		if (!Proxy.IsInitialized() && std::ranges::any_of(UniformExpressionCache.GetRepresentation().GetResources(),
			[](const auto& Binding) { return Binding.Reference || Binding.Sampler; }))
			Proxy.InitResource(FRHICommandListImmediate::Get());
		return true;
	}

	void FMaterialRenderProxy::ReleaseOwner()
	{
		bOwnerReleased = true;
		*Parameters = {};
		if (IsInitialized()) ReleaseResource();
		for (auto* Binding : PublishedBindings)
		{
			requiref(Binding->SceneReferences.empty(), "Remove primitive bindings before retiring their material proxy.");
			Binding->CancelCacheUniformExpressions();
			Binding->UniformExpressionCache.InvalidateUniformExpressionCache();
			Binding->MaterialResource.reset();
		}
	}
}
