#include "RHICommandList.h"
#include "Materials/MaterialRenderProxy.h"
#include "Materials/MaterialUpdateContext.h"
#include "Templates/GuardValue.h"
#include "Materials/MaterialShaderMap.h"
#include "Materials/MaterialCompilationConfiguration.h"
#include "Materials/MaterialInterface.h"

#include "RenderingThread.h"
#include "RDG/RDG.h"
#include "Rendering/SceneInterface.h"
#include "Texture/Texture2D.h"
#include "Threading/RunnableThread.h"

namespace Durin
{
	namespace
	{
		// Configured proxies already separate feature levels. Only the render thread mutates this set.
		std::unordered_set<FMaterialRenderProxy*> DeferredUniformExpressions;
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
			if (!Proxy->IsInitialized()) Proxy->InitResource(Commands);
			const auto* Material = Proxy->GetMaterialNoFallback(Proxy->GetFeatureLevel());
			if (!Material || !Material->IsRenderingThreadShaderMapComplete()) continue;
			if (!Proxy->EvaluateUniformExpressions_RenderThread()) continue;
			auto& Cache = Proxy->UniformExpressionCache;
			if (!Cache.IsUpToDate(Material->GetRenderingThreadShaderMap().get())) Publish(*Material, Cache);
		}
	}

	void FMaterialRenderProxy::ReleaseTexture_RenderThread(const DTexture* Texture)
	{
		CheckRenderingThread();
		// Parameter publication registers even proxies that have never drawn.
		// RHI shutdown moves released resources back to the deferred queue.
		auto Clear = [Texture](FMaterialRenderProxy& Proxy) {
			for (const auto& Field : Proxy.ParameterValues.GetFields())
			{
				if (Field.Value.GetType() != EMaterialParameterType::Texture
					|| Field.Value.GetTexture().Texture.Get() != Texture) continue;
				auto Value = Field.Value;
				Value.GetTexture().Texture.Reset();
				Proxy.ParameterValues.SetParameter(Field.FieldIndex, Value);
				Proxy.InvalidateUniformExpressionCache_RenderThread();
				Proxy.InvalidateOcclusionHistory_RenderThread();
			}
		};
		VisitInitializedRenderResources([&](FRenderResource& Resource) {
			if (auto* Proxy = dynamic_cast<FMaterialRenderProxy*>(&Resource)) Clear(*Proxy);
		});
		for (auto* Proxy : DeferredUniformExpressions)
			if (!Proxy->IsInitialized()) Clear(*Proxy);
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
			std::atomic<uint64> UniformCacheInvalidationCount = 0;
			std::atomic<uint64> ParameterUpdateCount = 0;
			std::atomic<uint64> ProgramUpdateCount = 0;
			std::atomic<uint64> PendingPublicationCount = 0;
			std::atomic<uint64> CopiedMaterialPayloadBytes = 0;
			std::atomic<uint64> ResolutionCacheHitCount = 0;
			std::atomic<uint64> ResolutionCacheMissCount = 0;
			std::atomic<uint64> BindingUpdateCount = 0;
			std::atomic<uint64> RepresentationValidationFailureCount = 0;
			std::atomic<uint64> IndexedParameterWriteCount = 0;
		};

		FMaterialRenderProxyAtomicCounters GMaterialRenderProxyCounters;
	}

	auto GetMaterialRenderProxyCounters() -> FMaterialRenderProxyCounters
	{
		return {
			.QueuedPublicationCount = GMaterialRenderProxyCounters.QueuedPublicationCount.load(),
			.PublicationCount = GMaterialRenderProxyCounters.PublicationCount.load(),
			.ProgramUpdateCount = GMaterialRenderProxyCounters.ProgramUpdateCount.load(),
			.ParameterUpdateCount = GMaterialRenderProxyCounters.ParameterUpdateCount.load(),
			.UniformCacheInvalidationCount = GMaterialRenderProxyCounters.UniformCacheInvalidationCount.load(),
			.PendingPublicationCount = GMaterialRenderProxyCounters.PendingPublicationCount.load(),
			.CopiedMaterialPayloadBytes = GMaterialRenderProxyCounters.CopiedMaterialPayloadBytes.load(),
			.ResolutionCacheHitCount = GMaterialRenderProxyCounters.ResolutionCacheHitCount.load(),
			.ResolutionCacheMissCount = GMaterialRenderProxyCounters.ResolutionCacheMissCount.load(),
			.BindingUpdateCount = GMaterialRenderProxyCounters.BindingUpdateCount.load(),
			.RepresentationValidationFailureCount = GMaterialRenderProxyCounters.RepresentationValidationFailureCount.load(),
			.IndexedParameterWriteCount = GMaterialRenderProxyCounters.IndexedParameterWriteCount.load(),
		};
	}

	auto ResetMaterialRenderProxyCounters() -> void
	{
		if (GIsGameThreadIdInitialized) CheckGameThread();
		GMaterialRenderProxyCounters.QueuedPublicationCount.store(0);
		GMaterialRenderProxyCounters.PublicationCount.store(0);
		GMaterialRenderProxyCounters.UniformCacheInvalidationCount.store(0);
		GMaterialRenderProxyCounters.ParameterUpdateCount.store(0);
		GMaterialRenderProxyCounters.ProgramUpdateCount.store(0);
		GMaterialRenderProxyCounters.PendingPublicationCount.store(0);
		GMaterialRenderProxyCounters.CopiedMaterialPayloadBytes.store(0);
		GMaterialRenderProxyCounters.ResolutionCacheHitCount.store(0);
		GMaterialRenderProxyCounters.ResolutionCacheMissCount.store(0);
		GMaterialRenderProxyCounters.BindingUpdateCount.store(0);
		GMaterialRenderProxyCounters.RepresentationValidationFailureCount.store(0);
		GMaterialRenderProxyCounters.IndexedParameterWriteCount.store(0);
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
		++SceneReferences[&Scene];
	}
	auto FMaterialRenderProxy::RemoveSceneReference(FSceneInterface& Scene) -> void
	{
		CheckRenderingThread();
		const auto Found = SceneReferences.find(&Scene); require(Found != SceneReferences.end() && Found->second);
		if (!--Found->second) SceneReferences.erase(Found);
	}
	auto FMaterialRenderProxy::ReleaseRHI() -> void
	{
		DeferredUniformExpressions.erase(this);
		bUniformsRequested = false;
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
		DeferredUniformExpressions.erase(this);
		bUniformsRequested = false;
		DeleteRenderResource(this);
	}

	namespace
	{
		template<class F> auto QueueMaterialUpdate(FMaterialRenderProxy& Proxy, F Work, uint64 Bytes = 0) -> void
		{
			if (GIsGameThreadIdInitialized) CheckGameThread();
			GMaterialRenderProxyCounters.QueuedPublicationCount.fetch_add(1);
			GMaterialRenderProxyCounters.PendingPublicationCount.fetch_add(1);
			GMaterialRenderProxyCounters.CopiedMaterialPayloadBytes.fetch_add(Bytes);
			EnqueueRenderCommand("UpdateMaterialResource", [Proxy = FMaterialRenderProxyRef(&Proxy), Work = std::move(Work)](FRHICommandListImmediate&) mutable {
				GMaterialRenderProxyCounters.PendingPublicationCount.fetch_sub(1);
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
		GMaterialRenderProxyCounters.PendingPublicationCount.fetch_add(Proxies.size());
		GMaterialRenderProxyCounters.CopiedMaterialPayloadBytes.fetch_add(Bytes);
		const bool SkipDrawLists = (Options & EOptions::SkipUpdateStaticDrawLists)
			&& !(Options & (EOptions::ReregisterComponents | EOptions::RecreateRenderStates));
		EnqueueRenderCommand("UpdateMaterials", [Items = std::move(Proxies), Updates = std::move(Resources), SkipDrawLists](FRHICommandListImmediate&) mutable {
			// A scene can detach between collection and execution. Resolve membership here.
			std::unordered_map<FSceneInterface*, std::vector<FMaterialRenderProxy*>> Scenes;
			for (const auto& [Proxy, Material, Parameters] : Items)
			{
				if (SkipDrawLists) { require(Proxy->SceneReferences.empty()); continue; }
				for (const auto& [Scene, References] : Proxy->SceneReferences)
					Scenes[Scene].push_back(Proxy.GetReference());
			}
			for (auto& [Scene, Materials] : Scenes) Scene->UpdateStaticDrawListsForMaterials(Materials);
			for (auto& [Material, State] : Updates)
				Material->SetRenderingThreadShaderMap(std::move(State.ShaderMap), State.Properties, State.Compiling);
			for (auto& [Proxy, Material, Parameters] : Items)
			{
				Proxy->RecordUpdate_RenderThread();
				TGuardValue Guard(Proxy->bDrawListsAlreadyUpdated, true);
				Proxy->SetMaterial_RenderThread(std::move(Material));
				Proxy->InitParameters_RenderThread(std::move(Parameters));
			}
			GMaterialRenderProxyCounters.PendingPublicationCount.fetch_sub(Items.size());
		});
	}

	auto FMaterialRenderProxy::RecordUpdate_RenderThread() -> void
	{
		CheckRenderingThread();
		// A full snapshot counts as one publication across all of its setters.
		if (bDrawListsAlreadyUpdated) return;
		++PublicationCount;
		GMaterialRenderProxyCounters.PublicationCount.fetch_add(1);
	}
	auto FMaterialRenderProxy::InvalidateStaticDrawLists_RenderThread() -> void
	{
		if (bDrawListsAlreadyUpdated) return;
		FMaterialRenderProxy* Material = this;
		for (const auto& [Scene, References] : SceneReferences) Scene->UpdateStaticDrawListsForMaterials(std::span(&Material, 1));
	}
	auto FMaterialRenderProxy::InvalidateOcclusionHistory_RenderThread() -> void
	{
		bHasValidatedOpaqueDepth = false;
		for (const auto& [Scene, References] : SceneReferences) Scene->InvalidateOcclusionHistory_RenderThread();
	}
	auto FMaterialRenderProxy::EvaluateParameters_GameThread(const DMaterialInterface& Owner, const FMaterialShaderMap& Map)
		-> std::optional<FMaterialInstanceParameterSet>
	{
		FMaterialInstanceParameterSet Values;
		for (uint32 Index = 0; Index < Map.GetUniformExpressionSet().ActiveParameters.size(); ++Index)
		{
			const auto& Parameter = Map.GetUniformExpressionSet().ActiveParameters[Index];
			const auto* Name = Parameter.Id.GetName();
			FResolvedMaterialParameter Resolved;
			if (!Name || !Owner.ResolveParameterValueByInfo({.Name = *Name}, Resolved)
				|| !Parameter.MatchesValue(Resolved.Value)) return {};
			Values.SetParameter(Index, Resolved.Value);
		}
		return Values;
	}

	auto FMaterialRenderProxy::UpdateUniformExpressions_GameThread(const DMaterialInterface& Owner, const FMaterialShaderMap* Map,
		std::span<const FMaterialParameterInfo> ChangedParameters) -> void
	{
		if (ChangedParameters.empty() || !Map)
		{
			auto Values = Map ? EvaluateParameters_GameThread(Owner, *Map) : std::nullopt;
			InitParameters_GameThread(std::move(Values).value_or(FMaterialInstanceParameterSet{}));
			return;
		}
		for (const auto& Info : ChangedParameters)
		{
			const auto Field = Map->FindParameterField(Info);
			FResolvedMaterialParameter Parameter;
			if (Field && Owner.ResolveParameterValueByInfo(Info, Parameter))
				UpdateParameter_GameThread(*Field, Parameter.Value);
		}
	}

	auto FMaterialRenderProxy::GetShaderMap_RenderThread() const -> const FMaterialShaderMap*
	{
		return MaterialResource ? MaterialResource->GetRenderingThreadShaderMap().get() : nullptr;
	}

	auto FMaterialRenderProxy::SetMaterial_GameThread(std::shared_ptr<const FMaterial> Material) -> void
	{
		QueueMaterialUpdate(*this, [Material = std::move(Material)](auto& Proxy) mutable {
			Proxy.SetMaterial_RenderThread(std::move(Material));
		});
	}

	auto FMaterialRenderProxy::SetMaterial_RenderThread(std::shared_ptr<const FMaterial> Material) -> void
	{
		if (bOwnerReleased) return;
		RecordUpdate_RenderThread();
		const bool PolicyChanged = bDrawListsAlreadyUpdated || bool(MaterialResource) != bool(Material)
			|| (Material && (MaterialResource->GetEffectiveProperties() != Material->GetEffectiveProperties()
				|| MaterialResource->IsCompiling_RenderThread() != Material->IsCompiling_RenderThread()));
		MaterialResource = std::move(Material);
		const auto* Program = GetShaderMap_RenderThread();
		const auto* Layout = Program ? &Program->GetUniformExpressionSet().Layout : nullptr;
		const auto& Parameters = UniformExpressionCache.Representation;
		const auto* Previous = Parameters.GetRecordId() ? &Parameters.GetLayout() : nullptr;
		if (Previous == Layout)
		{
			if (PolicyChanged)
			{
				InvalidateStaticDrawLists_RenderThread();
				InvalidateOcclusionHistory_RenderThread();
			}
			return;
		}
		const bool LayoutChanged = !Previous || !Layout || Previous->Identity != Layout->Identity;
		ParameterValues = {};
		if (!LayoutChanged) InvalidateStaticDrawLists_RenderThread();
		InvalidateUniformExpressionCache_RenderThread(LayoutChanged);
		InvalidateOcclusionHistory_RenderThread();
		GMaterialRenderProxyCounters.ProgramUpdateCount.fetch_add(1);
	}
	auto FMaterialRenderProxy::InitParameters_GameThread(FMaterialInstanceParameterSet Parameters) -> void
	{
		if (GIsGameThreadIdInitialized) CheckGameThread();
		const auto Bytes = Parameters.GetPayloadBytes();
		QueueMaterialUpdate(*this, [Parameters = std::move(Parameters)](auto& Proxy) mutable { Proxy.InitParameters_RenderThread(std::move(Parameters)); }, Bytes);
	}
	auto FMaterialRenderProxy::InitParameters_RenderThread(FMaterialInstanceParameterSet Parameters) -> void
	{
		if (bOwnerReleased) return;
		RecordUpdate_RenderThread();
		if (ParameterValues == Parameters) return;
		const auto* Map = GetShaderMap_RenderThread();
		const bool bCheckDepth = !SceneReferences.empty() && Map && !Map->MaterialModifiesMeshPosition() && !MaterialResource->IsCompiling_RenderThread();
		const bool bHadStableDepth = bCheckDepth && HasStableOpaqueDepth_RenderThread();
		// Retire the previous texture bindings even if this proxy is never drawn again.
		InvalidateUniformExpressionCache_RenderThread(false);
		if (!IsInitialized() && Parameters.GetParameterCount()) InitResource(FRHICommandListImmediate::Get());
		ParameterValues = std::move(Parameters);
		InvalidateOcclusionHistory_RenderThread();
		if (bCheckDepth && HasStableOpaqueDepth_RenderThread() != bHadStableDepth) InvalidateStaticDrawLists_RenderThread();
		GMaterialRenderProxyCounters.ParameterUpdateCount.fetch_add(1);
	}
	auto FMaterialRenderProxy::UpdateParameter_GameThread(uint32 FieldIndex, const FMaterialParameterValue& Value) -> void
	{
		if (GIsGameThreadIdInitialized) CheckGameThread();
		QueueMaterialUpdate(*this, [FieldIndex, Value](auto& Proxy) mutable {
			Proxy.UpdateParameter_RenderThread(FieldIndex, std::move(Value));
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
		const bool bPreserveOcclusion = CanPreserveOcclusionForParameter(FieldIndex, Value);
		const bool bCheckDepth = !bPreserveOcclusion && !SceneReferences.empty() && Map && !Map->MaterialModifiesMeshPosition() && !MaterialResource->IsCompiling_RenderThread();
		const bool bHadStableDepth = bCheckDepth && HasStableOpaqueDepth_RenderThread();
		InvalidateUniformExpressionCache_RenderThread(false);
		if (!IsInitialized()) InitResource(FRHICommandListImmediate::Get());
		ParameterValues.SetParameter(FieldIndex, Value);
		if (!bPreserveOcclusion) InvalidateOcclusionHistory_RenderThread();
		if (bCheckDepth && HasStableOpaqueDepth_RenderThread() != bHadStableDepth) InvalidateStaticDrawLists_RenderThread();
		GMaterialRenderProxyCounters.ParameterUpdateCount.fetch_add(1);
	}

	auto FMaterialRenderProxy::InvalidateUniformExpressionCache_GameThread(bool RecreateUniformBuffer) -> void
	{ QueueMaterialUpdate(*this, [RecreateUniformBuffer](auto& Proxy) { Proxy.RecordUpdate_RenderThread(); Proxy.InvalidateUniformExpressionCache_RenderThread(RecreateUniformBuffer); }); }
	auto FMaterialRenderProxy::InvalidateUniformExpressionCache_RenderThread(bool RecreateUniformBuffer) -> void
	{
		CheckRenderingThread();
		FRDGBuilder::WaitForAsyncExecuteTask();
		if (RecreateUniformBuffer)
		{
			InvalidateStaticDrawLists_RenderThread();
			UniformExpressionCache.ReleaseRHI();
		}
		else UniformExpressionCache.InvalidateUniformExpressionCache();
		if (bUniformsRequested) DeferredUniformExpressions.insert(this);
		GMaterialRenderProxyCounters.UniformCacheInvalidationCount.fetch_add(1);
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
		const auto& Layout = Map->GetUniformExpressionSet().Layout;
		if (&UniformExpressionCache.Representation.GetLayout() == &Layout)
		{
			GMaterialRenderProxyCounters.ResolutionCacheHitCount.fetch_add(1);
			return true;
		}
		++ResolutionCount;
		GMaterialRenderProxyCounters.ResolutionCacheMissCount.fetch_add(1);
		FMaterialRenderRepresentationBuilder Builder(
			std::shared_ptr<const FMaterialRenderLayout>(MaterialResource->GetRenderingThreadShaderMap(), &Layout));
		bool Valid = true;
		for (const auto& Field : ParameterValues.GetFields())
			Valid &= Builder.WriteBoundParameter(Field.FieldIndex, Field.Value);
		GMaterialRenderProxyCounters.IndexedParameterWriteCount.fetch_add(ParameterValues.GetParameterCount());
		FMaterialRenderValidationDiagnostic Diagnostic;
		const bool Built = Valid && Builder.Build(UniformExpressionCache.Representation, Diagnostic);
		if (!Built)
		{
			RecordMaterialFallbackReason(EMaterialFallbackReason::MaterialDataInvalid);
			GMaterialRenderProxyCounters.RepresentationValidationFailureCount.fetch_add(1);
		}
		return Built;
	}

	auto FMaterialRenderProxy::GetPublicationCount_RenderThread() const
		-> uint64
	{
		CheckRenderingThread();
		return PublicationCount;
	}

	auto FMaterialRenderProxy::GetResolutionCount_RenderThread() const
		-> uint64
	{
		CheckRenderingThread();
		return ResolutionCount;
	}

	auto ReleaseMaterialRenderProxy_GameThread(
		FMaterialRenderProxyRef Proxy
	) -> void
	{
		if (!Proxy) return;
		if (GIsGameThreadIdInitialized) CheckGameThread();
		if (!IsRenderingThreadRunning()) return;
		EnqueueRenderCommandDeferred("ReleaseMaterialRenderProxy",
			[Proxy = std::move(Proxy)](FRHICommandListImmediate&) mutable {
				Proxy->bOwnerReleased = true;
				DeferredUniformExpressions.erase(Proxy.GetReference());
				Proxy->bUniformsRequested = false;
				Proxy->ParameterValues = {};
				if (Proxy->IsInitialized()) Proxy->ReleaseResource();
				Proxy = {};
			});
	}
}
