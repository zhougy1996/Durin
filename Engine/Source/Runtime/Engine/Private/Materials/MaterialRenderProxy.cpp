#include "RHICommandList.h"
#include "EditorSupportDelegates.h"
#include "Materials/MaterialRenderProxy.h"
#include "Materials/MaterialShared.h"
#include "Materials/MaterialUniformInputs.h"
#include "Materials/MaterialShaderMap.h"
#include "Materials/MaterialCompilationConfiguration.h"
#include "Materials/MaterialFwd.h"
#include "Materials/MaterialParameters.h"
#include "Materials/MaterialProperties.h"

#include "RenderingThread.h"
#include "Rendering/SceneInterface.h"
#include "Threading/RunnableThread.h"
#include "Templates/GuardValue.h"

namespace Durin
{
	namespace
	{
		// Render thread only. One request covers every installed feature level.
		std::unordered_set<FMaterialRenderProxy*> DeferredUniformExpressions;
		// Includes proxies waiting for their first successful compilation.
		std::unordered_set<FMaterialRenderProxy*> PublishedProxies;
		bool ReleasingAllProxies = false;

		auto FindOverride(const FMaterialProxyParameters* Node, const FUniformExpressionSet& Program,
			const FMaterialInputIndex& Input, FName Name)
			-> const FMaterialParameterValue*
		{
			for (uint32 Depth = 0; Node && Depth < MaterialMaximumParentDepth; ++Depth, Node = Node->Parent.get())
			{
				const auto It = Node->Local.find({Input.Type, Name});
				if (It != Node->Local.end() && Program.Matches(Input, It->second)) return &It->second;
			}
			return nullptr;
		}
	}

	void FMaterialRenderProxy::CancelUniformExpressions()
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
		if (auto* Default = GetDefaultMaterial_RenderThread()) Default->RequestUniformExpressions();
		if (DeferredUniformExpressions.empty()) return;
		std::vector<FMaterialRenderProxy*> Changed;
		for (auto* Proxy : std::exchange(DeferredUniformExpressions, {}))
		{
			if (!Proxy->bUniformsRequested) continue;
			for (auto& State : Proxy->Levels)
			{
				if (!State.Material) continue;
				const auto& Map = State.Material->GetRenderingThreadShaderMap();
				if (!Map || State.Cache.IsUpToDate(Map.get())) continue;
				const bool Failed = !Proxy->Evaluate(State);
				if (std::exchange(State.bEvaluationFailed, Failed) != Failed && (Changed.empty() || Changed.back() != Proxy))
					Changed.push_back(Proxy);
				if (Failed) continue;
				if (!Proxy->IsInitialized()) Proxy->InitResource(Commands);
				Publish(Map, State.Cache);
			}
		}
		NotifyScenes(Changed, true);
	}

	auto FMaterialRenderProxy::ReleaseRHIForAllResources() -> void
	{
		std::vector<FMaterialRenderProxy*> Proxies;
		VisitInitializedRenderResources([&](FRenderResource& Resource) {
			if (auto* Proxy = dynamic_cast<FMaterialRenderProxy*>(&Resource)) Proxies.push_back(Proxy);
		});
		NotifyScenes(Proxies, true);
		const TGuardValue Scope(ReleasingAllProxies, true);
		for (auto* Proxy : Proxies)
		{
			const bool Requested = Proxy->bUniformsRequested;
			Proxy->ReleaseResource();
			if (Requested) Proxy->RequestUniformExpressions();
		}
	}

	auto FMaterialRenderProxy::AddSceneReference(FSceneInterface& Scene) -> void
	{
		CheckRenderingThread();
		++SceneReferences[&Scene];
		RequestUniformExpressions();
	}

	auto FMaterialRenderProxy::RemoveSceneReference(FSceneInterface& Scene) -> void
	{
		CheckRenderingThread();
		const auto Found = SceneReferences.find(&Scene);
		require(Found != SceneReferences.end() && Found->second);
		if (!--Found->second) SceneReferences.erase(Found);
		if (SceneReferences.empty()) CancelUniformExpressions();
	}

	auto FMaterialRenderProxy::ReleaseRHI() -> void
	{
		CancelUniformExpressions();
		if (!ReleasingAllProxies)
		{
			FMaterialRenderProxy* Single[] = {this};
			NotifyScenes(Single, true);
		}
		for (auto& State : Levels) State.Cache.ReleaseRHI();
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
		template<class F> void QueueMaterialUpdate(F Work)
		{
			if (GIsGameThreadIdInitialized) CheckGameThread();
			EnqueueRenderCommand("UpdateMaterials", std::move(Work));
#if DURIN_WITH_EDITOR
			FEditorSupportDelegates::RedrawAllViewports.Broadcast();
#endif
		}
	}
	void FMaterialRenderProxy::Update(FMaterialCompilationConfiguration Active, std::vector<FUpdate> Updates)
	{
		QueueMaterialUpdate([Active, Updates = std::move(Updates)](FRHICommandListImmediate&) mutable {
			std::vector<FMaterialRenderProxy*> Proxies;
			Proxies.reserve(Updates.size());
			for (const auto& Item : Updates) Proxies.push_back(Item.Proxy);
			NotifyScenes(Proxies, true);
			for (auto& Item : Updates)
			{
				auto& Proxy = *Item.Proxy;
				if (Proxy.bOwnerReleased) continue;
				PublishedProxies.insert(&Proxy);
				Proxy.ShaderOwner = Item.Owner;
				Proxy.Configuration = Active;
				*Proxy.Parameters = std::move(Item.Parameters);
				Proxy.Policy = Item.Policy;
				for (size_t I = 0; I < Proxy.Levels.size(); ++I)
				{
					auto& Level = Proxy.Levels[I];
					Level.Cache.ReleaseRHI();
					Level.Material = std::move(Item.Bindings[I]);
					Level.bEvaluationFailed = false;
				}
				if (Proxy.bUniformsRequested) DeferredUniformExpressions.insert(&Proxy);
			}
		});
	}

	void FMaterialRenderProxy::ShaderMapChanged_RenderThread(FObjectKey Owner, const std::shared_ptr<FMaterial>& Resource)
	{
		CheckRenderingThread();
		const auto& Key = Resource->Configuration;
		if (Owner.IsNull() || !IsSupportedMaterialFeatureLevel(Key.FeatureLevel)) return;
		std::vector<FMaterialRenderProxy*> Changed;
		for (auto* Proxy : PublishedProxies)
			if (Proxy->ShaderOwner == Owner && Key.MatchesBackendAndQuality(Proxy->Configuration))
				Changed.push_back(Proxy);
		NotifyScenes(Changed, true, Key.FeatureLevel);
		for (auto* Proxy : Changed)
		{
			auto& Level = Proxy->Levels[size_t(Key.FeatureLevel)];
			Level.Cache.ReleaseRHI();
			Level.Material = Resource;
			Level.bEvaluationFailed = false;
			if (Proxy->bUniformsRequested) DeferredUniformExpressions.insert(Proxy);
		}
	}

	void FMaterialRenderProxy::NotifyScenes(std::span<FMaterialRenderProxy* const> Proxies, bool RetireDraws,
		std::optional<ERHIFeatureLevel> Level)
	{
		// Withdraw all commands borrowing the old uniforms before releasing any binding.
		std::unordered_map<FSceneInterface*, std::vector<FMaterialRenderProxy*>> Scenes;
		for (auto* Proxy : Proxies)
			for (const auto& [Scene, References] : Proxy->SceneReferences)
				if (!Level || Scene->GetFeatureLevel() == *Level) Scenes[Scene].push_back(Proxy);
		for (auto& [Scene, Materials] : Scenes)
		{
			if (RetireDraws) Scene->UpdateStaticDrawListsForMaterials(Materials);
			Scene->InvalidateOcclusionHistory_RenderThread();
		}
	}

	void FMaterialRenderProxy::RebindParameters(FMaterialProxyParameters State, std::vector<FMaterialRenderProxy*> Dependents)
	{
		EditParameters([State = std::move(State)](auto& Data) mutable { Data = std::move(State); }, std::move(Dependents));
	}

	void FMaterialRenderProxy::UpdateParameter(FMaterialParameterKey Key, const FMaterialParameterValue* Value,
		std::vector<FMaterialRenderProxy*> Dependents)
	{
		EditParameters([Key, Change = Value ? std::optional(*Value) : std::nullopt](auto& Data) {
			if (Change) Data.Local.insert_or_assign(Key, *Change);
			else Data.Local.erase(Key);
		}, std::move(Dependents));
	}

	template<class F>
	void FMaterialRenderProxy::EditParameters(F Edit, std::vector<FMaterialRenderProxy*> Dependents)
	{
		if (!IsRenderingThreadRunning())
		{
			Edit(*Parameters);
			return;
		}
		QueueMaterialUpdate([this, Edit = std::move(Edit), Dependents = std::move(Dependents)](FRHICommandListImmediate&) mutable {
			if (bOwnerReleased) return;
			Edit(*Parameters);
			Dependents.push_back(this);
			for (auto* Proxy : Dependents)
				if (!Proxy->bOwnerReleased) Proxy->InvalidateParameters();
			NotifyScenes(Dependents, false);
		});
	}

	void FMaterialRenderProxy::RefreshTextureBindings()
	{
		QueueMaterialUpdate([this](FRHICommandListImmediate&) {
			if (bOwnerReleased) return;
			InvalidateParameters();
		});
	}

	void FMaterialRenderProxy::InvalidateParameters()
	{
		CheckRenderingThread();
		for (auto& State : Levels) State.Cache.InvalidateUniformExpressionCache();
		if (bUniformsRequested) DeferredUniformExpressions.insert(this);
	}

	auto FMaterialRenderProxy::HasStableOpaqueDepth_RenderThread(ERHIFeatureLevel Level) const -> bool
	{
		CheckRenderingThread();
		const auto Draw = GetDrawBinding(Level);
		if (!Draw) return false;
		const auto& Map = Draw->Material.GetRenderingThreadShaderMap();
		return !Map->MaterialModifiesMeshPosition() && !Draw->Properties.bIsSky
			&& Draw->Properties.BlendMode == EMaterialBlendMode::Opaque
			&& Draw->Properties.DepthWritePolicy != EMaterialDepthWritePolicy::Disabled
			&& EvaluateUniformExpressions_RenderThread(Level);
	}

	auto FMaterialRenderProxy::GetMaterialNoFallback(ERHIFeatureLevel Level) const -> const FMaterial*
	{
		check(IsInRenderingThread() || IsInWorkerThread());
		if (!IsSupportedMaterialFeatureLevel(Level)) return nullptr;
		const auto& Material = Levels[size_t(Level)].Material;
		return Material && Material->GetRenderingThreadShaderMap() ? Material.get() : nullptr;
	}

	auto FMaterialRenderProxy::GetFallback() const -> const FMaterialRenderProxy*
	{
		const auto* Default = GetDefaultMaterial_RenderThread();
		return Default != this ? Default : nullptr;
	}

	auto FMaterialRenderProxy::GetDrawBinding(ERHIFeatureLevel Level) const -> std::optional<FMaterialDrawBinding>
	{
		const auto* Material = GetMaterialNoFallback(Level);
		if (!Material) return {};
		const auto& Compiled = Material->GetRenderingThreadShaderMap()->GetCompilationOutput().StaticProperties;
		return FMaterialDrawBinding{*this, *Material, Policy.Apply(Compiled)};
	}

	auto FMaterialRenderProxy::GetMaterialWithFallback(ERHIFeatureLevel Level) const -> FMaterialDrawBinding
	{
		for (auto* Proxy = this; ; Proxy = Proxy->GetFallback())
		{
			requiref(Proxy, "A complete default surface material is required for feature level {}.", static_cast<uint32>(Level));
			if (auto Draw = Proxy->GetDrawBinding(Level)) return *Draw;
		}
	}

	auto FMaterialRenderProxy::EvaluateUniformExpressions_RenderThread(ERHIFeatureLevel Level) const -> bool
	{
		CheckRenderingThread();
		if (bOwnerReleased || !IsSupportedMaterialFeatureLevel(Level)) return false;
		RequestUniformExpressions();
		return Evaluate(Levels[size_t(Level)]);
	}

	auto FMaterialRenderProxy::Evaluate(const FLevel& State) const -> bool
	{
		if (!State.Material) return false;
		const auto& Map = State.Material->GetRenderingThreadShaderMap();
		if (!Map || !Map->GetUniformProgram()) return false;
		if (State.Cache.IsEvaluatedFor(Map.get())) return true;
		FMaterialUniformInputs Inputs(Map->GetUniformProgram());
		Map->GetUniformExpressionSet().VisitInputs([&](const FMaterialInputIndex& Input) {
			if (const auto* Name = Input.Id.GetName())
				if (const auto* Value = FindOverride(Parameters.get(), Map->GetUniformExpressionSet(), Input, FName(*Name)))
					Inputs.SetParameter(Input, *Value);
		});
		if (!State.Cache.Evaluate(Map, Inputs)) return false;
		// CPU-only evaluation (e.g. mesh classification) needs no device teardown.
		if (!IsInitialized() && std::ranges::any_of(State.Cache.GetRepresentation().GetResources(),
			[](const auto& Binding) { return Binding.Reference || Binding.Sampler; }))
			const_cast<FMaterialRenderProxy*>(this)->InitResource(FRHICommandListImmediate::Get());
		return true;
	}

	void FMaterialRenderProxy::ReleaseOwner()
	{
		PublishedProxies.erase(this);
		bOwnerReleased = true;
		*Parameters = {};
		if (IsInitialized()) ReleaseResource();
		requiref(SceneReferences.empty(), "Remove primitive references before retiring their material proxy.");
		CancelUniformExpressions();
		for (auto& State : Levels)
		{
			State.Cache.InvalidateUniformExpressionCache();
			State.Material.reset();
		}
	}
}
