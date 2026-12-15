#include "RHICommandList.h"
#include "Materials/DefaultMaterialService.h"
#include "Materials/MaterialRenderProxy.h"
#include "Materials/MaterialUpdateContext.h"
#include "Templates/GuardValue.h"
#include "Materials/MaterialShaderMap.h"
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

	void FMaterialRenderProxy::RequestUniformExpressions()
	{
		if (bUniformsRequested) return;
		bUniformsRequested = true;
		DeferredUniformExpressions.insert(this);
	}

	void FMaterialRenderProxy::UpdateDeferredCachedUniformExpressions(FRHICommandListImmediate& Commands,
		const std::function<bool(const FMaterialRenderData&)>& Publish)
	{
		CheckRenderingThread();
		check(!Commands.IsInsideRenderPass());
		if (auto* Default = GetFallbackMaterialRenderProxy_RenderThread(nullptr)) Default->RequestUniformExpressions();
		if (DeferredUniformExpressions.empty()) return;
		FRDGBuilder::WaitForAsyncExecuteTask();
		for (auto* Proxy : std::exchange(DeferredUniformExpressions, {}))
		{
			if (!Proxy->bUniformsRequested || !Proxy->RenderingThreadShaderMap) continue;
			if (!Proxy->IsInitialized()) Proxy->InitResource(Commands);
			const auto* Material = Proxy->GetMaterialNoFallback();
			if (Material && !Proxy->UniformExpressionCache->IsUpToDate(Material->Representation)
				&& !Publish(*Material)) DeferredUniformExpressions.insert(Proxy);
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
			std::atomic<uint64> UniformCacheInvalidationCount = 0;
			std::atomic<uint64> PropertyUpdateCount = 0;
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

		auto ApplyStaticProperties(
			FMaterialRenderData& RenderData,
			const FMaterialStaticProperties& StaticProperties
		) -> void
		{
			RenderData.PlanningPassIdentity.ShaderMap.BlendMode =
				StaticProperties.BlendMode;
			RenderData.PlanningPassIdentity.ShaderMap.ShadingModel =
				StaticProperties.ShadingModel;
			RenderData.PlanningPassIdentity.ShaderMap.OpacityMaskThreshold =
				StaticProperties.OpacityMaskThreshold;
			RenderData.PlanningPassIdentity.bIsSky = StaticProperties.bIsSky;
			RenderData.PlanningPassIdentity.bTwoSided =
				StaticProperties.bTwoSided;
			RenderData.PlanningPassIdentity.DepthWritePolicy =
				StaticProperties.DepthWritePolicy;
		}
	}


	auto GetMaterialRenderProxyCounters() -> FMaterialRenderProxyCounters
	{
		return {
			.QueuedPublicationCount = GMaterialRenderProxyCounters.QueuedPublicationCount.load(),
			.PublicationCount = GMaterialRenderProxyCounters.PublicationCount.load(),
			.ProgramUpdateCount = GMaterialRenderProxyCounters.ProgramUpdateCount.load(),
			.ParameterUpdateCount = GMaterialRenderProxyCounters.ParameterUpdateCount.load(),
			.PropertyUpdateCount = GMaterialRenderProxyCounters.PropertyUpdateCount.load(),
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
		GMaterialRenderProxyCounters.PropertyUpdateCount.store(0);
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
		UniformExpressionCache->ReleaseRHI();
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
		if (Publications.empty()) return;
		uint64 Bytes = 0;
		for (const auto& Item : Publications) Bytes += Item.Parameters.GetPayloadBytes();
		GMaterialRenderProxyCounters.QueuedPublicationCount.fetch_add(Publications.size());
		GMaterialRenderProxyCounters.PendingPublicationCount.fetch_add(Publications.size());
		GMaterialRenderProxyCounters.CopiedMaterialPayloadBytes.fetch_add(Bytes);
		const bool SkipDrawLists = (Options & EOptions::SkipUpdateStaticDrawLists)
			&& !(Options & (EOptions::ReregisterComponents | EOptions::RecreateRenderStates));
		EnqueueRenderCommand("UpdateMaterials", [Items = std::move(Publications), SkipDrawLists](FRHICommandListImmediate&) mutable {
			// A scene can detach between collection and execution. Resolve membership here.
			std::unordered_map<FSceneInterface*, std::vector<FMaterialRenderProxy*>> Scenes;
			for (const auto& Item : Items)
			{
				if (SkipDrawLists) { require(Item.Proxy->SceneReferences.empty()); continue; }
				for (const auto& [Scene, References] : Item.Proxy->SceneReferences)
					Scenes[Scene].push_back(Item.Proxy.GetReference());
			}
			// Retire every cached binding before a setter can release its old buffer.
			for (auto& [Scene, Materials] : Scenes) Scene->UpdateStaticDrawListsForMaterials(Materials);
			for (auto& Item : Items)
			{
				auto& Proxy = *Item.Proxy;
				Proxy.RecordUpdate_RenderThread();
				TGuardValue Guard(Proxy.bDrawListsAlreadyUpdated, true);
				Proxy.SetShaderMap_RenderThread(std::move(Item.ShaderMap));
				Proxy.SetProperties_RenderThread(Item.Properties);
				Proxy.InitParameters_RenderThread(std::move(Item.Parameters));
				Proxy.SetCompiling_RenderThread(Item.Compiling);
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

	auto FMaterialRenderProxy::SetShaderMap_GameThread(std::shared_ptr<const FMaterialShaderMap> Program) -> void
	{ QueueMaterialUpdate(*this, [Program = std::move(Program)](auto& Proxy) mutable { Proxy.SetShaderMap_RenderThread(std::move(Program)); }); }
	auto FMaterialRenderProxy::SetShaderMap_RenderThread(std::shared_ptr<const FMaterialShaderMap> Program) -> void
	{
		RecordUpdate_RenderThread();
		if (RenderingThreadShaderMap == Program) return;
		const bool LayoutChanged = !RenderingThreadShaderMap || !Program
			|| RenderingThreadShaderMap->GetUniformExpressionSet().Layout.Identity != Program->GetUniformExpressionSet().Layout.Identity;
		ParameterValues = {};
		if (!LayoutChanged) InvalidateStaticDrawLists_RenderThread();
		bProgramUsesWPO = Program && std::ranges::any_of(Program->GetCompilationOutput().Entries,
			[](const auto& Entry) { return Entry.Requirements.bUsesWPO; });
		RenderingThreadShaderMap = std::move(Program);
		InvalidateUniformExpressionCache_RenderThread(LayoutChanged);
		InvalidateOcclusionHistory_RenderThread();
		GMaterialRenderProxyCounters.ProgramUpdateCount.fetch_add(1);
	}
	auto FMaterialRenderProxy::InitParameters_GameThread(FMaterialInstanceParameterSet Parameters) -> void
	{
		if (GIsGameThreadIdInitialized) CheckGameThread();
		Parameters.ResolveTextureReferences();
		const auto Bytes = Parameters.GetPayloadBytes();
		QueueMaterialUpdate(*this, [Parameters = std::move(Parameters)](auto& Proxy) mutable { Proxy.InitParameters_RenderThread(std::move(Parameters)); }, Bytes);
	}
	auto FMaterialRenderProxy::InitParameters_RenderThread(FMaterialInstanceParameterSet Parameters) -> void
	{
		RecordUpdate_RenderThread();
		check(Parameters.IsRenderThreadSet());
		if (ParameterValues == Parameters) return;
		const bool bCheckDepth = !SceneReferences.empty() && !bProgramUsesWPO && !bCompiling;
		const bool bHadStableDepth = bCheckDepth && HasStableOpaqueDepth_RenderThread();
		// Retire the previous texture bindings even if this proxy is never drawn again.
		CachedResolvedData.Representation = {};
		ParameterValues = std::move(Parameters);
		InvalidateUniformExpressionCache_RenderThread(false);
		InvalidateOcclusionHistory_RenderThread();
		if (bCheckDepth && HasStableOpaqueDepth_RenderThread() != bHadStableDepth) InvalidateStaticDrawLists_RenderThread();
		GMaterialRenderProxyCounters.ParameterUpdateCount.fetch_add(1);
	}
	auto FMaterialRenderProxy::UpdateParameter_GameThread(uint32 FieldIndex, const FMaterialParameterValue& Value) -> void
	{
		if (GIsGameThreadIdInitialized) CheckGameThread();
		auto RenderValue = Value;
		RenderValue.ResolveTextureReference();
		const auto Bytes = RenderValue.GetPayloadBytes();
		QueueMaterialUpdate(*this, [FieldIndex, Value = std::move(RenderValue)](auto& Proxy) mutable { Proxy.UpdateParameter_RenderThread(FieldIndex, std::move(Value)); }, Bytes);
	}
	auto FMaterialRenderProxy::UpdateParameter_RenderThread(uint32 FieldIndex, FMaterialParameterValue Value) -> void
	{
		RecordUpdate_RenderThread();
		check(Value.IsRenderThreadValue());
		if (!RenderingThreadShaderMap || FieldIndex >= RenderingThreadShaderMap->GetUniformExpressionSet().Layout.Fields.size())
		{
			InvalidateOcclusionHistory_RenderThread();
			return;
		}
		FMaterialParameterValue Current;
		const bool bExisting = ParameterValues.GetParameterValue(FieldIndex, Current);
		if (bExisting && Current == Value) return;
		const bool bPreserveOcclusion = CanPreserveOcclusionForParameter(FieldIndex, Value);
		const bool bCheckDepth = !bPreserveOcclusion && !SceneReferences.empty() && !bProgramUsesWPO && !bCompiling;
		const bool bHadStableDepth = bCheckDepth && HasStableOpaqueDepth_RenderThread();
		if (Value.GetType() == EMaterialParameterType::Texture) CachedResolvedData.Representation = {};
		ParameterValues.SetParameter(FieldIndex, Value);
		InvalidateUniformExpressionCache_RenderThread(false);
		if (!bPreserveOcclusion) InvalidateOcclusionHistory_RenderThread();
		if (bCheckDepth && HasStableOpaqueDepth_RenderThread() != bHadStableDepth) InvalidateStaticDrawLists_RenderThread();
		GMaterialRenderProxyCounters.ParameterUpdateCount.fetch_add(1);
	}

	auto FMaterialRenderProxy::SetProperties_GameThread(std::optional<FMaterialStaticProperties> NewProperties) -> void
	{ QueueMaterialUpdate(*this, [NewProperties](auto& Proxy) { Proxy.SetProperties_RenderThread(NewProperties); }); }
	auto FMaterialRenderProxy::SetProperties_RenderThread(std::optional<FMaterialStaticProperties> NewProperties) -> void
	{
		RecordUpdate_RenderThread();
		if (Properties == NewProperties) return;
		InvalidateStaticDrawLists_RenderThread();
		Properties = std::move(NewProperties);
		bHasResolvedData = false;
		if (bUniformsRequested) DeferredUniformExpressions.insert(this);
		InvalidateOcclusionHistory_RenderThread();
		GMaterialRenderProxyCounters.PropertyUpdateCount.fetch_add(1);
	}
	auto FMaterialRenderProxy::SetCompiling_GameThread(bool Compiling) -> void
	{
		if (GIsGameThreadIdInitialized) CheckGameThread();
		if (bCompilingInitialized && bGameThreadCompiling == Compiling) return;
		bCompilingInitialized = true;
		bGameThreadCompiling = Compiling;
		QueueMaterialUpdate(*this, [Compiling](auto& Proxy) { Proxy.SetCompiling_RenderThread(Compiling); });
	}
	auto FMaterialRenderProxy::SetCompiling_RenderThread(bool Compiling) -> void
	{
		RecordUpdate_RenderThread();
		if (bCompiling == Compiling) return;
		InvalidateStaticDrawLists_RenderThread();
		bCompiling = Compiling;
		bHasResolvedData = false;
		if (bUniformsRequested) DeferredUniformExpressions.insert(this);
		InvalidateOcclusionHistory_RenderThread();
	}
	auto FMaterialRenderProxy::InvalidateUniformExpressionCache_GameThread(bool RecreateUniformBuffer) -> void
	{ QueueMaterialUpdate(*this, [RecreateUniformBuffer](auto& Proxy) { Proxy.RecordUpdate_RenderThread(); Proxy.InvalidateUniformExpressionCache_RenderThread(RecreateUniformBuffer); }); }
	auto FMaterialRenderProxy::InvalidateUniformExpressionCache_RenderThread(bool RecreateUniformBuffer) -> void
	{
		CheckRenderingThread();
		if (RecreateUniformBuffer)
		{
			FRDGBuilder::WaitForAsyncExecuteTask();
			InvalidateStaticDrawLists_RenderThread();
			UniformExpressionCache->ReleaseRHI();
		}
		else UniformExpressionCache->InvalidateUniformExpressionCache();
		if (bUniformsRequested) DeferredUniformExpressions.insert(this);
		bHasResolvedData = false;
		GMaterialRenderProxyCounters.UniformCacheInvalidationCount.fetch_add(1);
	}

	auto FMaterialRenderProxy::HasStableOpaqueDepth_RenderThread() -> bool
	{
		CheckRenderingThread();
		if (bProgramUsesWPO || bCompiling) return false;
		const auto* Material = GetMaterialNoFallback();
		bHasValidatedOpaqueDepth = Material && !Material->PlanningPassIdentity.bIsSky && Material->ShaderMap
			&& Material->PlanningPassIdentity.ShaderMap.BlendMode == EMaterialBlendMode::Opaque;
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
		const auto& Fields = RenderingThreadShaderMap->GetUniformExpressionSet().Layout.Fields;
		return FieldIndex < Fields.size() && Fields[FieldIndex].Storage == EMaterialRenderFieldStorage::Uniform && Fields[FieldIndex].Type == Type;
	}

	auto FMaterialRenderData::GetActiveCollections() const -> std::span<const FMaterialParameterCollectionLayout>
	{
		if (!ShaderMap) return {};
		return ShaderMap->GetUniformExpressionSet().CollectionLayouts;
	}

	auto FMaterialRenderProxy::GetMaterialNoFallback() -> const FMaterialRenderData*
	{
		CheckRenderingThread();
		if (!RenderingThreadShaderMap) return nullptr;
		const auto& Material = QueryMaterial_RenderThread();
		return Material.ShaderMap && !Material.IsError() ? &Material : nullptr;
	}

	auto FMaterialRenderProxy::GetMaterialWithFallback() -> const FMaterialRenderData&
	{
		const auto& Material = QueryMaterial_RenderThread();
		if (!Material.bPending) return Material;
		if (auto* Default = GetFallbackMaterialRenderProxy_RenderThread(this))
			if (const auto* ReadyDefault = Default->GetMaterialNoFallback()) return *ReadyDefault;
		return GetErrorMaterialRenderData();
	}

	auto FMaterialRenderProxy::QueryMaterial_RenderThread()
		-> const FMaterialRenderData&
	{
		CheckRenderingThread();
		RequestUniformExpressions();
		if (bHasResolvedData)
		{
			GMaterialRenderProxyCounters.ResolutionCacheHitCount.fetch_add(1);
			return CachedResolvedData;
		}
		GMaterialRenderProxyCounters.ResolutionCacheMissCount.fetch_add(1);

		CachedResolvedData = {.UniformExpressionCache = UniformExpressionCache};
		if (!RenderingThreadShaderMap && bCompiling)
		{
			CachedResolvedData.bPending = true;
			++ResolutionCount;
			bHasResolvedData = true;
			return CachedResolvedData;
		}
		if (RenderingThreadShaderMap)
		{
			CachedResolvedData.ShaderMap = RenderingThreadShaderMap;
			CachedResolvedData.PlanningPassIdentity.ShaderMap.ProgramIdentity =
				RenderingThreadShaderMap->ShaderMapId;
		}
		FMaterialRenderRepresentationBuilder RepresentationBuilder = CachedResolvedData.ShaderMap
			? FMaterialRenderRepresentationBuilder(std::shared_ptr<const FMaterialRenderLayout>(
				RenderingThreadShaderMap, &RenderingThreadShaderMap->GetUniformExpressionSet().Layout))
			: FMaterialRenderRepresentationBuilder(CachedResolvedData.Representation);
		bool bRepresentationValid = true;
		if (CachedResolvedData.ShaderMap)
			CachedResolvedData.PlanningPassIdentity.ShaderMap.RenderLayout = CachedResolvedData.ShaderMap->GetUniformExpressionSet().Layout.Identity;
		if (RenderingThreadShaderMap)
		{
			const auto WriteFields = [&](const FMaterialInstanceParameterSet& Parameters) {
				for (const auto& Field : Parameters.GetFields())
					bRepresentationValid &= RepresentationBuilder.WriteBoundParameter(Field.FieldIndex, Field.Value);
			};
			WriteFields(ParameterValues);
			GMaterialRenderProxyCounters.IndexedParameterWriteCount.fetch_add(
				ParameterValues.GetParameterCount());
		}
		if (Properties)
		{
			ApplyStaticProperties(
				CachedResolvedData, *Properties);
		}
		FMaterialRenderRepresentation CompiledRepresentation;
		FMaterialRenderValidationDiagnostic ValidationDiagnostic;
		if (!CachedResolvedData.ShaderMap
			|| !bRepresentationValid
			|| !RepresentationBuilder.Build(
				CompiledRepresentation, ValidationDiagnostic))
		{
			RecordMaterialFallbackReason(
				EMaterialFallbackReason::MaterialDataInvalid);
			CachedResolvedData = GetErrorMaterialRenderData();
			GMaterialRenderProxyCounters.RepresentationValidationFailureCount
				.fetch_add(1);
		}
		else
		{
			CachedResolvedData.Representation = std::move(CompiledRepresentation);
		}

		++ResolutionCount;
		bHasResolvedData = true;
		return CachedResolvedData;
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
				Proxy = {};
			});
	}
}
