#include "RHICommandList.h"
#include "EditorSupportDelegates.h"
#include "Materials/MaterialRenderProxy.h"
#include "Materials/MaterialUpdateContext.h"
#include "Materials/MaterialShaderMap.h"
#include "Materials/MaterialCompilationConfiguration.h"
#include "Materials/MaterialInterface.h"

#include "RenderingThread.h"
#include "RDG/RDG.h"
#include "Rendering/SceneInterface.h"
#include "Threading/RunnableThread.h"

namespace Durin
{
	namespace
	{
		// Configured proxies already separate feature levels. Only the render thread mutates this set.
		std::unordered_set<FMaterialRenderProxy*> DeferredUniformExpressions;
	}

	void FMaterialRenderProxy::CancelCacheUniformExpressions()
	{
		DeferredUniformExpressions.erase(this);
		bUniformsRequested = false;
	}

	void FMaterialRenderProxy::RequestUniformExpressions() const
	{
		if (bOwnerReleased || bUniformsRequested) return;
		bUniformsRequested = true;
		DeferredUniformExpressions.insert(const_cast<FMaterialRenderProxy*>(this));
	}

	void FMaterialRenderProxy::UpdateDeferredCachedUniformExpressions(FRHICommandListImmediate& Commands,
		const std::function<void(const std::shared_ptr<const FMaterialShaderMap>&, FUniformExpressionCache&)>& Publish)
	{
		CheckRenderingThread();
		check(!Commands.IsInsideRenderPass());
		for (const auto Level : SupportedMaterialFeatureLevels)
			if (auto* Default = GetDefaultMaterial_RenderThread(Level)) Default->RequestUniformExpressions();
		if (DeferredUniformExpressions.empty()) return;
		FRDGBuilder::WaitForAsyncExecuteTask();
		for (auto* Proxy : std::exchange(DeferredUniformExpressions, {}))
		{
			const auto& Material = Proxy->MaterialResource;
			if (!Proxy->bUniformsRequested || !Material || !Material->IsRenderingThreadShaderMapComplete()) continue;
			const auto& Map = Material->GetRenderingThreadShaderMap();
			auto& Cache = Proxy->UniformExpressionCache;
			if (Cache.IsUpToDate(Map.get()) || !Proxy->EvaluateUniformExpressions(Map)) continue;
			if (!Proxy->IsInitialized()) Proxy->InitResource(Commands);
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
			Proxy->ReleaseResource();
			Proxy->RequestUniformExpressions();
		}
	}

	auto FMaterialRenderProxy::AddSceneReference(FSceneInterface& Scene) -> void
	{
		CheckRenderingThread();
		RequestUniformExpressions();
		auto& References = SceneReferences[&Scene];
		if (++References == 1) ActiveBindings.fetch_add(1, std::memory_order_relaxed);
	}
	auto FMaterialRenderProxy::RemoveSceneReference(FSceneInterface& Scene) -> void
	{
		CheckRenderingThread();
		const auto Found = SceneReferences.find(&Scene); require(Found != SceneReferences.end() && Found->second);
		if (!--Found->second)
		{
			SceneReferences.erase(Found);
			ActiveBindings.fetch_sub(1, std::memory_order_relaxed);
		}
	}
	auto FMaterialRenderProxy::ReleaseRHI() -> void
	{
		CancelCacheUniformExpressions();
		FRDGBuilder::WaitForAsyncExecuteTask();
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
			EnqueueRenderCommand("RetireMaterialProxy", [Retire](FRHICommandListImmediate&) { Retire(); });
		else Retire();
	}

	namespace
	{
		template<class F> auto QueueMaterialUpdate(FMaterialRenderProxy* Proxy, F Work) -> void
		{
			if (GIsGameThreadIdInitialized) CheckGameThread();
			EnqueueRenderCommand("UpdateMaterialResource", [Proxy, Work = std::move(Work)](FRHICommandListImmediate&) mutable {
				Work(*Proxy);
			});
#if DURIN_WITH_EDITOR
				FEditorSupportDelegates::RedrawAllViewports.Broadcast();
#endif
		}
	}
	auto FMaterialUpdateContext::Submit() -> void
	{
		if (Proxies.empty() && Resources.empty()) return;
		EnqueueRenderCommand("UpdateMaterials", [Items = std::move(Proxies), Updates = std::move(Resources)](FRHICommandListImmediate&) mutable {
			Apply_RenderThread(Items, Updates);
		});
#if DURIN_WITH_EDITOR
			FEditorSupportDelegates::RedrawAllViewports.Broadcast();
#endif
	}

	void FMaterialUpdateContext::Apply_RenderThread(std::span<FProxy> Items, FResources& Updates)
	{
		CheckRenderingThread();
		// Compare against the incoming state before changing a shared resource. A
		// direct caller may already have replaced the map on the same resource.
		std::unordered_map<FSceneInterface*, std::vector<FMaterialRenderProxy*>> Scenes;
		const auto Installed = [](const FMaterial& Material) {
			return FPublication{Material.GetRenderingThreadShaderMap(), Material.GetEffectiveProperties(), Material.IsCompiling_RenderThread()};
		};
		const auto Incoming = [&](const std::shared_ptr<const FMaterial>& Material) {
			const auto It = Updates.find(std::const_pointer_cast<FMaterial>(Material));
			return It == Updates.end() ? Installed(*Material) : It->second;
		};
		std::unordered_set<FMaterialRenderProxy*> Reused;
		for (auto& [Proxy, Material, Parameters] : Items)
		{
			if (Proxy->bOwnerReleased) continue;
			const auto Collect = [&](bool RetireDraws) {
				for (const auto& [Scene, References] : Proxy->SceneReferences)
				{
					auto& Materials = Scenes[Scene];
					if (RetireDraws) Materials.push_back(Proxy);
				}
			};
			const auto& Old = Proxy->MaterialResource;
			if (Old && Material && Old != Material)
			{
				const auto Current = Installed(*Old);
				// Cached commands may still hold the old resource after the switch.
				if (Current == Incoming(Material) && Current == Incoming(Old)
					&& Current.ShaderMap && Current.ShaderMap->GetUniformProgram() == Parameters.Program)
				{
					// The old program can evaluate both sides of this value change.
					Proxy->ReplaceParameters(std::move(Parameters), Collect);
					Reused.insert(Proxy);
					continue;
				}
			}
			Proxy->InvalidateUniformExpressionCache_RenderThread();
			Collect(true);
		}
		for (auto& [Scene, Materials] : Scenes)
		{
			if (!Materials.empty()) Scene->UpdateStaticDrawListsForMaterials(Materials);
			Scene->InvalidateOcclusionHistory_RenderThread();
		}
		for (auto& [Material, State] : Updates)
			Material->SetRenderingThreadShaderMap(std::move(State.ShaderMap), State.Properties, State.Compiling);
		for (auto& [Proxy, Material, Parameters] : Items)
		{
			if (Proxy->bOwnerReleased) continue;
			Proxy->MaterialResource = std::move(Material);
			if (Reused.contains(Proxy)) continue;
			const auto* Map = Proxy->GetShaderMap_RenderThread();
			Proxy->UniformExpressionCache.ReleaseIncompatibleBuffer(Map);
			Proxy->ParameterValues = Map && Map->GetUniformProgram() == Parameters.Program
				? std::move(Parameters) : FMaterialUniformInputs{};
			Proxy->bHasValidatedOpaqueDepth = false;
		}
	}

	auto FMaterialRenderProxy::InvalidateStaticDrawLists_RenderThread() -> void
	{
		FMaterialRenderProxy* Material = this;
		for (const auto& [Scene, References] : SceneReferences) Scene->UpdateStaticDrawListsForMaterials(std::span(&Material, 1));
	}
	void FMaterialRenderProxy::NotifyScenes_RenderThread(bool RetireDraws)
	{
		for (const auto& [Scene, References] : SceneReferences) Scene->InvalidateOcclusionHistory_RenderThread();
		if (RetireDraws) InvalidateStaticDrawLists_RenderThread();
	}
	auto FMaterialRenderProxy::GetShaderMap_RenderThread() const -> const FMaterialShaderMap*
	{
		return MaterialResource ? MaterialResource->GetRenderingThreadShaderMap().get() : nullptr;
	}

	auto FMaterialRenderProxy::SetMaterial_GameThread(std::shared_ptr<const FMaterial> Material,
		FMaterialUniformInputs Parameters) -> void
	{
		QueueMaterialUpdate(this, [Material = std::move(Material), Parameters = std::move(Parameters)](auto& Proxy) mutable {
			Proxy.SetMaterial_RenderThread(std::move(Material), std::move(Parameters));
		});
	}

	auto FMaterialRenderProxy::SetMaterial_RenderThread(std::shared_ptr<const FMaterial> Material,
		FMaterialUniformInputs Parameters) -> void
	{
		FMaterialUpdateContext::FProxy Item{this, std::move(Material), std::move(Parameters)};
		FMaterialUpdateContext::FResources Resources;
		FMaterialUpdateContext::Apply_RenderThread(std::span(&Item, 1), Resources);
	}

	template<class F> void FMaterialRenderProxy::ReplaceParameters(FMaterialUniformInputs Parameters, F&& Notify)
	{
		// Retirement clears even an inactive proxy that still owns texture references.
		const auto* Map = GetShaderMap_RenderThread();
		if (Parameters.Program && (!Map || Map->GetUniformProgram() != Parameters.Program)) return;
		if (ParameterValues == Parameters) return;
		const auto Change = ParameterValues.Program == Parameters.Program && ParameterValues.Numeric == Parameters.Numeric
			? EParameterChange::Resources : EParameterChange::Numeric;
		Notify(ChangeParameters(Change, [&] { ParameterValues = std::move(Parameters); }));
	}

	auto FMaterialRenderProxy::UpdateParameters_GameThread(FMaterialUniformInputs Parameters) -> void
	{
		if (!IsRenderingThreadRunning())
		{
			if (!bOwnerReleased) ParameterValues = std::move(Parameters);
			return;
		}
		QueueMaterialUpdate(this, [Parameters = std::move(Parameters)](auto& Proxy) mutable {
			if (Proxy.bOwnerReleased) return;
			CheckRenderingThread();
			Proxy.ReplaceParameters(std::move(Parameters), [&](bool RetireDraws) {
				Proxy.NotifyScenes_RenderThread(RetireDraws);
			});
		});
	}

	void FMaterialRenderProxy::UpdateInputs_GameThread(FUniformProgram Program, std::vector<FInputWrite> Writes)
	{
		QueueMaterialUpdate(this, [Program = std::move(Program), Writes = std::move(Writes)](auto& Proxy) mutable {
			Proxy.ApplyInputs_RenderThread(*Program, Writes);
		});
	}

	auto FMaterialRenderProxy::UpdateParameter_RenderThread(const FMaterialInputIndex& Input, FMaterialParameterValue Value) -> void
	{
		CheckRenderingThread();
		if (bOwnerReleased || !ParameterValues.Program) return;
		const auto& Program = *ParameterValues.Program;
		if (auto Write = FMaterialUniformInputs::Prepare(Program, Input, Value))
			ApplyInputs_RenderThread(Program, std::span(&*Write, 1));
	}

	void FMaterialRenderProxy::ApplyInputs_RenderThread(const FUniformExpressionSet& Program, std::span<FInputWrite> Writes)
	{
		CheckRenderingThread();
		if (bOwnerReleased || ParameterValues.Program.get() != &Program) return;
		const auto* Map = GetShaderMap_RenderThread();
		if (!Map || Map->GetUniformProgram().get() != &Program) return;
		const auto Unchanged = std::ranges::remove_if(Writes, [&](const FInputWrite& Write) {
			return !ParameterValues.IsChanged(Write);
		});
		Writes = Writes.first(Unchanged.begin() - Writes.begin());
		if (Writes.empty()) return;
		const auto IsNumeric = [](const FInputWrite& Write) {
			return std::holds_alternative<FMaterialUniformInputs::FLanes>(Write.Value);
		};
		const bool Numeric = std::ranges::any_of(Writes, IsNumeric);
		auto Change = Numeric ? EParameterChange::Numeric : EParameterChange::Resources;
		if (bHasValidatedOpaqueDepth && Program.Preshader.Instructions.empty() && std::ranges::all_of(Writes, IsNumeric))
			Change = EParameterChange::DepthSafeNumeric;
		// Scene depth checks may evaluate immediately. Publish the entire batch between checks.
		const bool RetireDraws = ChangeParameters(Change, [&] {
			for (auto& Write : Writes) ParameterValues.Commit(std::move(Write));
		});
		if (Change != EParameterChange::DepthSafeNumeric) NotifyScenes_RenderThread(RetireDraws);
	}

	template<class F> bool FMaterialRenderProxy::ChangeParameters(EParameterChange Change, F&& Write)
	{
		const bool PreserveOcclusion = Change == EParameterChange::DepthSafeNumeric;
		const bool CheckDepth = !PreserveOcclusion && !SceneReferences.empty();
		const bool HadStableDepth = CheckDepth && HasStableOpaqueDepth_RenderThread();
		InvalidateParameters_RenderThread(Change);
		Write();
		if (!PreserveOcclusion) bHasValidatedOpaqueDepth = false;
		return CheckDepth && HasStableOpaqueDepth_RenderThread() != HadStableDepth;
	}

	auto FMaterialRenderProxy::InvalidateUniformExpressionCache_GameThread() -> void
	{
		QueueMaterialUpdate(this, [](auto& Proxy) {
			if (Proxy.bOwnerReleased) return;
			Proxy.InvalidateUniformExpressionCache_RenderThread();
		});
	}

	auto FMaterialRenderProxy::InvalidateUniformExpressionCache_RenderThread() -> void
	{
		InvalidateParameters_RenderThread(EParameterChange::Numeric);
	}

	void FMaterialRenderProxy::RefreshTextureBindings_GameThread()
	{
		QueueMaterialUpdate(this, [](auto& Proxy) {
			if (!Proxy.bOwnerReleased) Proxy.InvalidateParameters_RenderThread(EParameterChange::Resources);
		});
	}

	void FMaterialRenderProxy::InvalidateParameters_RenderThread(EParameterChange Change)
	{
		CheckRenderingThread();
		FRDGBuilder::WaitForAsyncExecuteTask();
		if (Change == EParameterChange::Resources) UniformExpressionCache.InvalidateResources();
		else UniformExpressionCache.InvalidateUniformExpressionCache();
		if (bUniformsRequested) DeferredUniformExpressions.insert(this);
	}

	auto FMaterialRenderProxy::HasStableOpaqueDepth_RenderThread() -> bool
	{
		CheckRenderingThread();
		const auto* Map = GetShaderMap_RenderThread();
		if (!Map || MaterialResource->IsCompiling_RenderThread() || Map->MaterialModifiesMeshPosition()) return false;
		const auto* Material = GetMaterialNoFallback(GetFeatureLevel());
		bHasValidatedOpaqueDepth = Material && Material->IsRenderingThreadShaderMapComplete()
			&& !Material->IsSky() && Material->GetBlendMode() == EMaterialBlendMode::Opaque
			&& EvaluateUniformExpressions_RenderThread();
		return bHasValidatedOpaqueDepth;
	}

	auto FMaterialRenderProxy::GetFeatureLevel() const -> ERHIFeatureLevel
	{
		return FeatureLevel ? *FeatureLevel : FSceneInterface::GetDefaultFeatureLevel();
	}

	auto FMaterialRenderProxy::GetMaterialNoFallback(ERHIFeatureLevel Level) const -> const FMaterial*
	{
		check(IsInRenderingThread() || IsInWorkerThread());
		if (FeatureLevel && *FeatureLevel != Level) return nullptr;
		return GetShaderMap_RenderThread() ? MaterialResource.get() : nullptr;
	}

	auto FMaterialRenderProxy::GetFallback(ERHIFeatureLevel Level) const -> const FMaterialRenderProxy*
	{
		const auto* Default = GetDefaultMaterial_RenderThread(Level);
		return Default != this ? Default : nullptr;
	}

	auto FMaterialRenderProxy::GetMaterialWithFallback(ERHIFeatureLevel Level,
		const FMaterialRenderProxy*& OutProxy) const -> const FMaterial&
	{
		OutProxy = this;
		for (;;)
		{
			const auto* Material = OutProxy->GetMaterialNoFallback(Level);
			if (Material && Material->IsRenderingThreadShaderMapComplete()) return *Material;
			OutProxy = OutProxy->GetFallback(Level);
			requiref(OutProxy, "A complete default surface material is required for feature level {}.", static_cast<uint32>(Level));
		}
	}

	auto FMaterialRenderProxy::EvaluateUniformExpressions_RenderThread() const -> bool
	{
		CheckRenderingThread();
		if (bOwnerReleased) return false;
		RequestUniformExpressions();
		return MaterialResource && EvaluateUniformExpressions(MaterialResource->GetRenderingThreadShaderMap());
	}

	auto FMaterialRenderProxy::EvaluateUniformExpressions(const std::shared_ptr<const FMaterialShaderMap>& Map) const -> bool
	{
		if (!UniformExpressionCache.Evaluate(Map, ParameterValues)) return false;
		// CPU-only evaluation (e.g. mesh classification) needs no device teardown.
		if (!IsInitialized() && std::ranges::any_of(UniformExpressionCache.GetRepresentation().GetResources(),
			[](const auto& Binding) { return Binding.Reference || Binding.Sampler; }))
			const_cast<FMaterialRenderProxy*>(this)->InitResource(FRHICommandListImmediate::Get());
		return true;
	}

	void FMaterialRenderProxy::ReleaseOwner()
	{
		if (bOwnerReleased) return;
		bOwnerReleased = true;
		requiref(SceneReferences.empty(), "Remove primitive bindings before retiring their material proxy.");
		ParameterValues = {};
		if (IsInitialized()) ReleaseResource();
		else
		{
			CancelCacheUniformExpressions();
			UniformExpressionCache.InvalidateUniformExpressionCache();
		}
		MaterialResource.reset();
	}
}
