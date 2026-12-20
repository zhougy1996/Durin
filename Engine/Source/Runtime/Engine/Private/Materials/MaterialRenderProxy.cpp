#include "RHICommandList.h"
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
		const std::function<void(const FMaterial&, FUniformExpressionCache&)>& Publish)
	{
		CheckRenderingThread();
		check(!Commands.IsInsideRenderPass());
		for (const auto Level : SupportedMaterialFeatureLevels)
			if (auto* Default = GetDefaultMaterial_RenderThread(Level)) Default->RequestUniformExpressions();
		if (DeferredUniformExpressions.empty()) return;
		FRDGBuilder::WaitForAsyncExecuteTask();
		for (auto* Proxy : std::exchange(DeferredUniformExpressions, {}))
		{
			if (!Proxy->bUniformsRequested || !Proxy->GetShaderMap_RenderThread()) continue;
			const auto* Material = Proxy->GetMaterialNoFallback(Proxy->GetFeatureLevel());
			if (!Material || !Material->IsRenderingThreadShaderMapComplete()) continue;
			if (!Proxy->EvaluateUniformExpressions_RenderThread()) continue;
			if (!Proxy->IsInitialized()) Proxy->InitResource(Commands);
			auto& Cache = Proxy->UniformExpressionCache;
			if (!Cache.IsUpToDate(Material->GetRenderingThreadShaderMap().get())) Publish(*Material, Cache);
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

	namespace
	{

		struct FMaterialRenderProxyAtomicCounters
		{
			std::atomic<uint64> QueuedPublicationCount = 0;
			std::atomic<uint64> PublicationCount = 0;
			std::atomic<uint64> CopiedMaterialPayloadBytes = 0;
			std::atomic<uint64> ResolutionCacheMissCount = 0;
			std::atomic<uint64> BindingUpdateCount = 0;
			std::atomic<uint64> RepresentationValidationFailureCount = 0;
		};

		FMaterialRenderProxyAtomicCounters GMaterialRenderProxyCounters;
	}

	auto GetMaterialRenderProxyCounters() -> FMaterialRenderProxyCounters
	{
		return {
			.QueuedPublicationCount = GMaterialRenderProxyCounters.QueuedPublicationCount.load(),
			.PublicationCount = GMaterialRenderProxyCounters.PublicationCount.load(),
			.CopiedMaterialPayloadBytes = GMaterialRenderProxyCounters.CopiedMaterialPayloadBytes.load(),
			.ResolutionCacheMissCount = GMaterialRenderProxyCounters.ResolutionCacheMissCount.load(),
			.BindingUpdateCount = GMaterialRenderProxyCounters.BindingUpdateCount.load(),
			.RepresentationValidationFailureCount = GMaterialRenderProxyCounters.RepresentationValidationFailureCount.load(),
		};
	}

	auto ResetMaterialRenderProxyCounters() -> void
	{
		if (GIsGameThreadIdInitialized) CheckGameThread();
		GMaterialRenderProxyCounters.QueuedPublicationCount.store(0);
		GMaterialRenderProxyCounters.PublicationCount.store(0);
		GMaterialRenderProxyCounters.CopiedMaterialPayloadBytes.store(0);
		GMaterialRenderProxyCounters.ResolutionCacheMissCount.store(0);
		GMaterialRenderProxyCounters.BindingUpdateCount.store(0);
		GMaterialRenderProxyCounters.RepresentationValidationFailureCount.store(0);
	}

	auto FMaterialRenderProxyBindingUpdate::ApplyTo(std::span<FMaterialRenderProxyRef> Materials) const -> bool
	{
		CheckRenderingThread();
		if (const auto* Slot = std::get_if<FSlot>(&Binding))
		{
			if (Slot->Index >= Materials.size()) return false;
			Materials[Slot->Index] = Slot->Proxy;
		}
		else
		{
			const auto& All = std::get<std::vector<FMaterialRenderProxyRef>>(Binding);
			if (All.size() != Materials.size()) return false;
			std::ranges::copy(All, Materials.begin());
		}
		GMaterialRenderProxyCounters.BindingUpdateCount.fetch_add(1);
		return true;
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
		InvalidateOcclusionHistory_RenderThread();
		FMaterialRenderProxy* Material = this;
		for (const auto& [Scene, References] : SceneReferences) Scene->UpdateStaticDrawListsForMaterials(std::span(&Material, 1));
		UniformExpressionCache.ReleaseRHI();
	}
	auto FMaterialRenderProxy::AddRef() const -> uint32
	{
		const uint32 Previous =
			ReferenceCount.fetch_add(1, std::memory_order_acquire);
		check(Previous != std::numeric_limits<uint32>::max());
		return Previous + 1;
	}

	auto FMaterialRenderProxy::Release() const -> uint32
	{
		const uint32 Previous =
			ReferenceCount.fetch_sub(1, std::memory_order_release);
		check(Previous != 0);
		const uint32 Remaining = Previous - 1;
		if (Remaining == 0)
		{
			std::atomic_thread_fence(std::memory_order_acquire);
			auto* Proxy = const_cast<FMaterialRenderProxy*>(this);
			if (IsRenderingThreadRunning() && !IsInRenderingThread())
				EnqueueRenderCommand("RetireMaterialProxy", [Proxy](FRHICommandListImmediate&) { Proxy->Retire_RenderThread(); });
			else Proxy->Retire_RenderThread();
		}
		return Remaining;
	}

	void FMaterialRenderProxy::Retire_RenderThread()
	{
		CancelCacheUniformExpressions();
		DeleteRenderResource(this);
	}

	namespace
	{
		template<class F> auto QueueMaterialUpdate(FMaterialRenderProxy& Proxy, F Work, uint64 Bytes = 0) -> void
		{
			if (GIsGameThreadIdInitialized) CheckGameThread();
			GMaterialRenderProxyCounters.QueuedPublicationCount.fetch_add(1);
			GMaterialRenderProxyCounters.CopiedMaterialPayloadBytes.fetch_add(Bytes);
			EnqueueRenderCommand("UpdateMaterialResource", [Proxy = FMaterialRenderProxyRef(&Proxy), Work = std::move(Work)](FRHICommandListImmediate&) mutable {
				Work(*Proxy);
			});
		}
	}
	auto FMaterialUpdateContext::Submit() -> void
	{
		if (Proxies.empty() && Resources.empty()) return;
		uint64 Bytes = 0;
		for (const auto& [Proxy, Material, Parameters] : Proxies) Bytes += Parameters.GetPayloadBytes();
		GMaterialRenderProxyCounters.QueuedPublicationCount.fetch_add(Proxies.size());
		GMaterialRenderProxyCounters.CopiedMaterialPayloadBytes.fetch_add(Bytes);
		const bool SkipDrawLists = (Options & EOptions::SkipUpdateStaticDrawLists)
			&& !(Options & (EOptions::ReregisterComponents | EOptions::RecreateRenderStates));
		EnqueueRenderCommand("UpdateMaterials", [Items = std::move(Proxies), Updates = std::move(Resources), SkipDrawLists](FRHICommandListImmediate&) mutable {
			// A scene can detach between collection and execution. Resolve membership here.
			std::unordered_map<FSceneInterface*, std::vector<FMaterialRenderProxy*>> Scenes;
			for (const auto& [Proxy, Material, Parameters] : Items)
			{
				if (Proxy->bOwnerReleased) continue;
				if (SkipDrawLists) { require(Proxy->SceneReferences.empty()); continue; }
				for (const auto& [Scene, References] : Proxy->SceneReferences)
					Scenes[Scene].push_back(Proxy.GetReference());
			}
			for (auto& [Scene, Materials] : Scenes)
			{
				Scene->UpdateStaticDrawListsForMaterials(Materials);
				Scene->InvalidateOcclusionHistory_RenderThread();
			}
			for (auto& [Material, State] : Updates)
				Material->SetRenderingThreadShaderMap(std::move(State.ShaderMap), State.Properties, State.Compiling);
			for (auto& [Proxy, Material, Parameters] : Items)
			{
				if (Proxy->bOwnerReleased) continue;
				Proxy->InstallMaterial(std::move(Material), std::move(Parameters));
			}
		});
	}

	auto FMaterialRenderProxy::RecordUpdate_RenderThread() -> void
	{
		CheckRenderingThread();
		GMaterialRenderProxyCounters.PublicationCount.fetch_add(1);
	}
	auto FMaterialRenderProxy::InvalidateStaticDrawLists_RenderThread() -> void
	{
		FMaterialRenderProxy* Material = this;
		for (const auto& [Scene, References] : SceneReferences) Scene->UpdateStaticDrawListsForMaterials(std::span(&Material, 1));
	}
	auto FMaterialRenderProxy::InvalidateOcclusionHistory_RenderThread() -> void
	{
		bHasValidatedOpaqueDepth = false;
		for (const auto& [Scene, References] : SceneReferences) Scene->InvalidateOcclusionHistory_RenderThread();
	}
	auto FMaterialRenderProxy::GetShaderMap_RenderThread() const -> const FMaterialShaderMap*
	{
		return MaterialResource ? MaterialResource->GetRenderingThreadShaderMap().get() : nullptr;
	}

	auto FMaterialRenderProxy::SetMaterial_GameThread(std::shared_ptr<const FMaterial> Material,
		FMaterialInstanceParameterSet Parameters) -> void
	{
		const auto Bytes = Parameters.GetPayloadBytes();
		QueueMaterialUpdate(*this, [Material = std::move(Material), Parameters = std::move(Parameters)](auto& Proxy) mutable {
			Proxy.SetMaterial_RenderThread(std::move(Material), std::move(Parameters));
		}, Bytes);
	}

	// The caller has retired the affected scene commands, individually or as a batch.
	auto FMaterialRenderProxy::InstallMaterial(std::shared_ptr<const FMaterial> Material,
		FMaterialInstanceParameterSet Parameters) -> void
	{
		RecordUpdate_RenderThread();
		MaterialResource = std::move(Material);
		const auto* Map = GetShaderMap_RenderThread();
		const auto* Layout = Map ? &Map->GetUniformExpressionSet().Layout : nullptr;
		InvalidateUniforms(UniformExpressionCache.RequiresNewBuffer(Layout));
		ParameterValues = std::move(Parameters);
		bHasValidatedOpaqueDepth = false;
	}

	auto FMaterialRenderProxy::SetMaterial_RenderThread(std::shared_ptr<const FMaterial> Material,
		FMaterialInstanceParameterSet Parameters) -> void
	{
		if (bOwnerReleased) return;
		// Distinct resources can publish the same program and policy. The same
		// resource may already have replaced its map in an earlier command.
		if (Material && MaterialResource && Material != MaterialResource
			&& Material->GetRenderingThreadShaderMap().get() == GetShaderMap_RenderThread()
			&& MaterialResource->GetEffectiveProperties() == Material->GetEffectiveProperties()
			&& MaterialResource->IsCompiling_RenderThread() == Material->IsCompiling_RenderThread())
		{
			MaterialResource = std::move(Material);
			RecordUpdate_RenderThread();
			if (ParameterValues != Parameters)
				ChangeParameters(false, [&] { ParameterValues = std::move(Parameters); });
			return;
		}
		InvalidateStaticDrawLists_RenderThread();
		InvalidateOcclusionHistory_RenderThread();
		InstallMaterial(std::move(Material), std::move(Parameters));
	}

	auto FMaterialRenderProxy::UpdateParameters_GameThread(FMaterialInstanceParameterSet Parameters) -> void
	{
		if (!IsRenderingThreadRunning())
		{
			if (!bOwnerReleased) ParameterValues = std::move(Parameters);
			return;
		}
		const auto Bytes = Parameters.GetPayloadBytes();
		QueueMaterialUpdate(*this, [Parameters = std::move(Parameters)](auto& Proxy) mutable {
			if (Proxy.bOwnerReleased) return;
			Proxy.RecordUpdate_RenderThread();
			if (Proxy.ParameterValues != Parameters)
				Proxy.ChangeParameters(false, [&] { Proxy.ParameterValues = std::move(Parameters); });
		}, Bytes);
	}

	auto FMaterialRenderProxy::UpdateParameter_GameThread(uint32 FieldIndex, const FMaterialParameterValue& Value) -> void
	{
		QueueMaterialUpdate(*this, [FieldIndex, Value](auto& Proxy) {
			Proxy.UpdateParameter_RenderThread(FieldIndex, Value);
		}, Value.GetPayloadBytes());
	}

	auto FMaterialRenderProxy::UpdateParameter_RenderThread(uint32 FieldIndex, FMaterialParameterValue Value) -> void
	{
		if (bOwnerReleased) return;
		RecordUpdate_RenderThread();
		const auto* Map = GetShaderMap_RenderThread();
		if (!Map || FieldIndex >= Map->GetUniformExpressionSet().Layout.Fields.size())
		{
			InvalidateOcclusionHistory_RenderThread();
			return;
		}
		FMaterialParameterValue Current;
		const bool bExisting = ParameterValues.GetParameterValue(FieldIndex, Current);
		if (bExisting && Current == Value) return;
		ChangeParameters(CanPreserveOcclusionForParameter(FieldIndex, Value), [&] {
			ParameterValues.SetParameter(FieldIndex, Value);
		});
	}

	template<class F> void FMaterialRenderProxy::ChangeParameters(bool PreserveOcclusion, F&& Write)
	{
		const auto* Map = GetShaderMap_RenderThread();
		const bool CheckDepth = !PreserveOcclusion && !SceneReferences.empty() && Map
			&& !Map->MaterialModifiesMeshPosition() && !MaterialResource->IsCompiling_RenderThread();
		const bool HadStableDepth = CheckDepth && HasStableOpaqueDepth_RenderThread();
		InvalidateUniforms(false);
		Write();
		if (!PreserveOcclusion) InvalidateOcclusionHistory_RenderThread();
		if (CheckDepth && HasStableOpaqueDepth_RenderThread() != HadStableDepth)
			InvalidateStaticDrawLists_RenderThread();
	}

	auto FMaterialRenderProxy::InvalidateUniformExpressionCache_GameThread(bool RecreateUniformBuffer) -> void
	{
		QueueMaterialUpdate(*this, [RecreateUniformBuffer](auto& Proxy) {
			if (Proxy.bOwnerReleased) return;
			Proxy.RecordUpdate_RenderThread();
			Proxy.InvalidateUniformExpressionCache_RenderThread(RecreateUniformBuffer);
		});
	}

	auto FMaterialRenderProxy::InvalidateUniformExpressionCache_RenderThread(bool RecreateUniformBuffer) -> void
	{
		CheckRenderingThread();
		if (RecreateUniformBuffer) InvalidateStaticDrawLists_RenderThread();
		InvalidateUniforms(RecreateUniformBuffer);
	}

	void FMaterialRenderProxy::InvalidateUniforms(bool RecreateUniformBuffer)
	{
		FRDGBuilder::WaitForAsyncExecuteTask();
		if (RecreateUniformBuffer) UniformExpressionCache.ReleaseRHI();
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

	auto FMaterialRenderProxy::CanPreserveOcclusionForParameter(uint32 FieldIndex, const FMaterialParameterValue& Value) const -> bool
	{
		// A known numeric uniform in a validated opaque program without WPO cannot change depth coverage.
		// Check the value before publication so a fallback caused by an invalid write also invalidates history.
		if (!bHasValidatedOpaqueDepth) return false;
		EMaterialRenderValueType Type;
		FVector4 Components(0.0);
		switch (Value.GetType())
		{
		case EMaterialParameterType::Scalar:
			Type = EMaterialRenderValueType::Scalar;
			Components.x = Value.GetScalar();
			break;
		case EMaterialParameterType::Vector2:
			Type = EMaterialRenderValueType::Vector2;
			Components = FVector4(Value.GetVector2(), 0.0, 0.0);
			break;
		case EMaterialParameterType::Vector:
			Type = EMaterialRenderValueType::Vector3;
			Components = FVector4(Value.GetVector(), 0.0);
			break;
		case EMaterialParameterType::Vector4:
			Type = EMaterialRenderValueType::Vector4;
			Components = Value.GetVector4();
			break;
		default: return false;
		}
		// The representation packs uniform components as float, including authored double vectors.
		const auto Values = std::array{Components.x, Components.y, Components.z, Components.w};
		if (!std::ranges::all_of(Values, [](double Component) {
			return std::abs(Component) <= std::numeric_limits<float>::max();
		})) return false;
		const auto* Map = GetShaderMap_RenderThread();
		if (!Map) return false;
		const auto& Fields = Map->GetUniformExpressionSet().Layout.Fields;
		return FieldIndex < Fields.size() && Fields[FieldIndex].Storage == EMaterialRenderFieldStorage::Uniform && Fields[FieldIndex].Type == Type;
	}

	auto FMaterialRenderProxy::GetFeatureLevel() const -> ERHIFeatureLevel
	{
		return FeatureLevel ? *FeatureLevel : FSceneInterface::GetDefaultFeatureLevel();
	}

	auto FMaterialRenderProxy::GetMaterialNoFallback(ERHIFeatureLevel Level) const -> const FMaterial*
	{
		CheckRenderingThread();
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
			if (Material && Material->IsRenderingThreadShaderMapComplete()
				&& OutProxy->EvaluateUniformExpressions_RenderThread()) return *Material;
			OutProxy = OutProxy->GetFallback(Level);
			requiref(OutProxy, "A complete default surface material is required for feature level {}.", static_cast<uint32>(Level));
		}
	}

	auto FMaterialRenderProxy::EvaluateUniformExpressions_RenderThread() const -> bool
	{
		CheckRenderingThread();
		if (bOwnerReleased) return false;
		RequestUniformExpressions();
		const auto* Map = GetShaderMap_RenderThread();
		if (!Map) return false;
		if (UniformExpressionCache.IsEvaluatedFor(Map->GetUniformExpressionSet().Layout)) return true;
		GMaterialRenderProxyCounters.ResolutionCacheMissCount.fetch_add(1);
		const bool Built = FUniformExpressionSet::Evaluate(
			{MaterialResource->GetRenderingThreadShaderMap(), &Map->GetUniformExpressionSet()},
			ParameterValues, UniformExpressionCache.Representation);
		if (!Built)
		{
			RecordMaterialFallbackReason(EMaterialFallbackReason::MaterialDataInvalid);
			GMaterialRenderProxyCounters.RepresentationValidationFailureCount.fetch_add(1);
		}
		// CPU-only evaluation (e.g. mesh classification) needs no device teardown.
		if (Built && !IsInitialized() && std::ranges::any_of(UniformExpressionCache.Representation.GetResources(),
			[](const auto& Binding) { return Binding.Reference || Binding.Sampler; }))
			const_cast<FMaterialRenderProxy*>(this)->InitResource(FRHICommandListImmediate::Get());
		return Built;
	}

	void FMaterialRenderProxy::ReleaseOwner_GameThread(FMaterialRenderProxyRef Proxy)
	{
		if (!Proxy) return;
		if (GIsGameThreadIdInitialized) CheckGameThread();
		if (!IsRenderingThreadRunning()) return Proxy->ReleaseOwner();
		EnqueueRenderCommandDeferred("ReleaseMaterialRenderProxy",
			[Proxy = std::move(Proxy)](FRHICommandListImmediate&) { Proxy->ReleaseOwner(); });
	}

	void FMaterialRenderProxy::ReleaseOwner()
	{
		if (bOwnerReleased) return;
		bOwnerReleased = true;
		ParameterValues = {};
		if (IsInitialized()) ReleaseResource();
		else CancelCacheUniformExpressions();
	}
}
