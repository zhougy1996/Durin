#include "RHICommandList.h"
#include "EditorSupportDelegates.h"
#include "Materials/MaterialRenderProxy.h"
#include "MaterialRenderResources.h"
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

namespace Durin
{
	namespace
	{
		// Render thread only. One request covers every installed feature level.
		std::unordered_set<FMaterialRenderProxy*> DeferredUniformExpressions;

		auto FindOverride(const FMaterialProxyParameters* Node, const FUniformExpressionSet& Program,
			const FMaterialInputIndex& Input, FName Name)
			-> const FMaterialParameterValue*
		{
			// Proxy links are published independently of the object graph. Guard cycles without allocating.
			const auto* Slow = Node;
			bool AdvanceSlow = false;
			while (Node)
			{
				const auto It = Node->Local.find({Input.Type, Name});
				if (It != Node->Local.end() && Program.Matches(Input, It->second)) return &It->second;
				Node = Node->Parent.get();
				if (AdvanceSlow) Slow = Slow->Parent.get();
				AdvanceSlow = !AdvanceSlow;
				if (Node == Slow) break;
			}
			return nullptr;
		}
	}

	void FMaterialRenderProxy::QueueSceneUniforms()
	{
		if (!SceneReferences.empty()) DeferredUniformExpressions.insert(this);
	}

	void FMaterialRenderProxy::RequestUniformExpressions_RenderThread(ERHIFeatureLevel Level) const
	{
		CheckRenderingThread();
		const auto* Material = GetMaterialNoFallback(Level);
		if (Material && !Levels[size_t(Level)].Cache.IsUpToDate(Material->GetRenderingThreadShaderMap().get()))
			DeferredUniformExpressions.insert(const_cast<FMaterialRenderProxy*>(this));
	}

	void FMaterialRenderProxy::UpdateDeferredCachedUniformExpressions(FRHICommandListImmediate& Commands,
		const std::function<void(const std::shared_ptr<const FMaterialShaderMap>&, FUniformExpressionCache&)>& Publish)
	{
		CheckRenderingThread();
		check(!Commands.IsInsideRenderPass());
		// A scene can need fallback before its first primitive registers the default proxy.
		if (auto* Default = GetDefaultMaterial_RenderThread())
			for (const auto Level : SupportedMaterialFeatureLevels)
				Default->RequestUniformExpressions_RenderThread(Level);
		if (DeferredUniformExpressions.empty()) return;
		std::vector<FMaterialRenderProxy*> Changed;
		for (auto* Proxy : std::exchange(DeferredUniformExpressions, {}))
		{
			if (Proxy->bOwnerReleased) continue;
			bool EvaluationChanged = false;
			for (const auto Level : SupportedMaterialFeatureLevels)
			{
				const auto* Material = Proxy->GetMaterialNoFallback(Level);
				if (!Material) continue;
				auto& State = Proxy->Levels[size_t(Level)];
				const auto& Map = Material->GetRenderingThreadShaderMap();
				if (State.Cache.IsUpToDate(Map.get())) continue;
				const bool Failed = !Proxy->Evaluate(State, Map);
				EvaluationChanged |= std::exchange(State.bEvaluationFailed, Failed) != Failed;
				if (Failed) continue;
				if (!Proxy->IsInitialized()) Proxy->InitResource(Commands);
				Publish(Map, State.Cache);
			}
			if (EvaluationChanged) Changed.push_back(Proxy);
		}
		NotifyScenes(Changed);
	}

	auto FMaterialRenderProxy::AddSceneReference(FSceneInterface& Scene) -> void
	{
		CheckRenderingThread();
		if (++SceneReferences[&Scene] == 1) RequestUniformExpressions_RenderThread(Scene.GetFeatureLevel());
	}

	auto FMaterialRenderProxy::RemoveSceneReference(FSceneInterface& Scene) -> void
	{
		CheckRenderingThread();
		const auto Found = SceneReferences.find(&Scene);
		require(Found != SceneReferences.end() && Found->second);
		if (!--Found->second) SceneReferences.erase(Found);
		if (SceneReferences.empty()) DeferredUniformExpressions.erase(this);
	}

	auto FMaterialRenderProxy::ReleaseRHI() -> void
	{
		requiref(SceneReferences.empty(), "Detach material proxies from scenes before releasing RHI resources.");
		DeferredUniformExpressions.erase(this);
		Levels = {};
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
	void FMaterialRenderProxy::Update(std::vector<FUpdate> Updates)
	{
		QueueMaterialUpdate([Updates = std::move(Updates)](FRHICommandListImmediate&) mutable {
			NotifyScenes(Updates | std::views::transform(&FUpdate::Proxy));
			for (auto& Item : Updates)
			{
				auto& Proxy = *Item.Proxy;
				if (Proxy.bOwnerReleased) continue;
				*Proxy.Parameters = std::move(Item.Parameters);
				Proxy.Policy = Item.Policy;
				Proxy.SetShaderOwner(std::move(Item.ShaderOwner));
				Proxy.Levels = {};
				Proxy.QueueSceneUniforms();
			}
		});
	}

	void FMaterialRenderProxy::SetShaderOwner(std::shared_ptr<FMaterialRenderResources> Owner)
	{
		if (ShaderOwner == Owner) return;
		if (ShaderOwner) ShaderOwner->Proxies.erase(this);
		ShaderOwner = std::move(Owner);
		if (ShaderOwner) ShaderOwner->Proxies.insert(this);
	}

	bool FMaterialRenderResources::Accepts(const FMaterial& Resource, const FMaterialShaderMap* Map) const
	{
		return Map && Resource.Configuration.FeatureLevel <= Configuration.FeatureLevel
			&& Resource.Configuration.MatchesBackendAndQuality(Configuration)
			&& Map->GetCompilationOutput().StaticProperties == ShaderProperties;
	}

	void FMaterialRenderProxy::PublishResource(FMaterialRenderResources& Owner, const std::shared_ptr<FMaterial>& Resource,
		const FMaterialShaderMap* Map)
	{
		CheckRenderingThread();
		const auto Level = Resource->Configuration.FeatureLevel;
		auto& Slot = Owner.Resources[size_t(Level)];
		const bool Install = Owner.Accepts(*Resource, Map);
		if (!Install && Slot != Resource) return;
		NotifyScenes(Owner.Proxies, Level);
		for (auto* Proxy : Owner.Proxies)
		{
			Proxy->Levels[size_t(Level)] = {};
			if (Install) Proxy->QueueSceneUniforms();
		}
		Slot = Install ? Resource : nullptr;
	}

	template<class TProxies>
	void FMaterialRenderProxy::NotifyScenes(const TProxies& Proxies,
		std::optional<ERHIFeatureLevel> Level)
	{
		// Withdraw all commands borrowing the old uniforms before releasing any binding.
		std::unordered_map<FSceneInterface*, std::vector<FMaterialRenderProxy*>> Scenes;
		for (auto* Proxy : Proxies)
			for (const auto& [Scene, References] : Proxy->SceneReferences)
				if (!Level || Scene->GetFeatureLevel() == *Level) Scenes[Scene].push_back(Proxy);
		for (auto& [Scene, Materials] : Scenes)
			Scene->UpdateStaticDrawListsForMaterials(Materials);
	}

	void FMaterialRenderProxy::RebindParameters(FMaterialProxyParameters State)
	{
		EditParameters([State = std::move(State)](auto& Data) mutable { Data = std::move(State); });
	}

	void FMaterialRenderProxy::UpdateParameter(FMaterialParameterKey Key, const FMaterialParameterValue* Value)
	{
		EditParameters([Key, Change = Value ? std::optional(*Value) : std::nullopt](auto& Data) {
			if (Change) Data.Local.insert_or_assign(Key, *Change);
			else Data.Local.erase(Key);
		});
	}

	template<class F>
	void FMaterialRenderProxy::EditParameters(F Edit)
	{
		if (!IsRenderingThreadRunning())
		{
			Edit(*Parameters);
			return;
		}
		QueueMaterialUpdate([this, Edit = std::move(Edit)](FRHICommandListImmediate&) mutable {
			if (bOwnerReleased) return;
			Edit(*Parameters);
			InvalidateParameters();
		});
	}

	void FMaterialRenderProxy::RefreshTextureBindings()
	{
		QueueMaterialUpdate([this](FRHICommandListImmediate&) {
			InvalidateParameters();
		});
	}

	void FMaterialRenderProxy::InvalidateParameters()
	{
		CheckRenderingThread();
		if (bOwnerReleased) return;
		for (auto& State : Levels) State.Cache.InvalidateUniformExpressionCache();
		QueueSceneUniforms();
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
		if (!ShaderOwner || !IsSupportedMaterialFeatureLevel(Level)) return nullptr;
		return ShaderOwner->Resources[size_t(Level)].get();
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
		const auto* Material = GetMaterialNoFallback(Level);
		return Material && Evaluate(Levels[size_t(Level)], Material->GetRenderingThreadShaderMap());
	}

	auto FMaterialRenderProxy::Evaluate(const FLevel& State, const std::shared_ptr<const FMaterialShaderMap>& Map) const -> bool
	{
		if (!Map->GetUniformProgram()) return false;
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
		requiref(SceneReferences.empty(), "Remove primitive references before retiring their material proxy.");
		bOwnerReleased = true;
		*Parameters = {};
		if (IsInitialized()) ReleaseResource();
		else DeferredUniformExpressions.erase(this);
		SetShaderOwner({});
	}
}
