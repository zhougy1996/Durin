#pragma once

#include "CoreMinimal.h"

#include "EngineAPI.h"
#include "RHIFeatureLevel.h"
#include "Materials/MaterialRenderTypes.h"
#include "Materials/MaterialTypes.h"
#include "Materials/MaterialParameterValues.h"
#include "Templates/RefCounting.h"

namespace Durin
{
	class DMaterialInterface;
	class FSceneInterface;
	class FMaterialShaderMap;

	// Rebind one slot or the complete slot array in one scene update.
	// Submit immediately on the game thread through the scene, in proxy lifecycle order;
	// this value is not a deferred/asynchronous result or a replayable command.
	struct FMaterialRenderProxyBindingUpdate
	{
		FMaterialRenderProxyBindingUpdate(uint32 Index, FMaterialRenderProxyRef Proxy)
			: Binding(FSlot{Index, std::move(Proxy)}) {}
		explicit FMaterialRenderProxyBindingUpdate(std::vector<FMaterialRenderProxyRef> Proxies)
			: Binding(std::move(Proxies)) {}

		auto ApplyTo(std::span<FMaterialRenderProxyRef> Materials) const -> bool;

	private:
		struct FSlot
		{
			uint32 Index;
			FMaterialRenderProxyRef Proxy;
		};
		std::variant<FSlot, std::vector<FMaterialRenderProxyRef>> Binding;
	};

	// Reports proxy-owned publication and render-thread resolution work.
	struct FMaterialRenderProxyCounters
	{
		uint64 QueuedPublicationCount = 0;
		uint64 PublicationCount = 0;
		uint64 ProgramUpdateCount = 0;
		uint64 ParameterUpdateCount = 0;
		uint64 PropertyUpdateCount = 0;
		uint64 UniformCacheInvalidationCount = 0;
		uint64 PendingPublicationCount = 0;
		uint64 CopiedMaterialPayloadBytes = 0;
		uint64 ResolutionCacheHitCount = 0;
		uint64 ResolutionCacheMissCount = 0;
		uint64 BindingUpdateCount = 0;
		uint64 RepresentationValidationFailureCount = 0;
		uint64 IndexedParameterWriteCount = 0;
	};

	ENGINE_API auto GetMaterialRenderProxyCounters()
		-> FMaterialRenderProxyCounters;
	// Reset only on GameThread after relevant publication commands are drained.
	ENGINE_API auto ResetMaterialRenderProxyCounters() -> void;

	// Owns render-thread material state behind one stable counted identity.
	class FMaterialRenderProxy final : public FRenderResource
	{
	public:
		explicit FMaterialRenderProxy(std::optional<ERHIFeatureLevel> Level = {}) : FeatureLevel(Level) {}
		ENGINE_API static auto GetDefaultMaterial_RenderThread(ERHIFeatureLevel Level) -> FMaterialRenderProxy*;
		ENGINE_API static auto ResolveMaterial(const FMaterialRenderProxyRef& Proxy) -> const FMaterialRenderData&;
		ENGINE_API auto AddSceneReference(FSceneInterface& Scene) -> void;
		ENGINE_API auto RemoveSceneReference(FSceneInterface& Scene) -> void;
		ENGINE_API auto ReleaseRHI() -> void override;
		ENGINE_API static auto ReleaseRHIForAllResources() -> void;
		ENGINE_API static void UpdateDeferredCachedUniformExpressions(FRHICommandListImmediate& Commands,
			const std::function<bool(const FMaterialRenderData&)>& Publish);
		auto GetFriendlyName() const -> std::string override { return "MaterialRenderProxy"; }

		ENGINE_API auto AddRef() const -> uint32;
		ENGINE_API auto Release() const -> uint32;
		auto GetRefCount() const -> uint32
		{
			return ReferenceCount.load(std::memory_order_relaxed);
		}

		ENGINE_API static auto EvaluateParameters_GameThread(const DMaterialInterface& Owner, const FMaterialShaderMap& Map)
			-> std::optional<FMaterialInstanceParameterSet>;
		ENGINE_API auto UpdateUniformExpressions_GameThread(const DMaterialInterface& Owner, const FMaterialShaderMap* Map,
			std::span<const FMaterialParameterInfo> ChangedParameters) -> void;
		ENGINE_API auto SetShaderMap_GameThread(std::shared_ptr<const FMaterialShaderMap> Program) -> void;
		ENGINE_API auto SetShaderMap_RenderThread(std::shared_ptr<const FMaterialShaderMap> Program) -> void;
		ENGINE_API auto InitParameters_GameThread(FMaterialInstanceParameterSet Parameters) -> void;
		ENGINE_API auto InitParameters_RenderThread(FMaterialInstanceParameterSet Parameters) -> void;
		ENGINE_API auto UpdateParameter_GameThread(uint32 FieldIndex, const FMaterialParameterValue& Value) -> void;
		ENGINE_API auto UpdateParameter_RenderThread(uint32 FieldIndex, FMaterialParameterValue Value) -> void;
		ENGINE_API auto SetProperties_GameThread(std::optional<FMaterialStaticProperties> Properties) -> void;
		ENGINE_API auto SetProperties_RenderThread(std::optional<FMaterialStaticProperties> Properties) -> void;
		ENGINE_API auto SetCompiling_GameThread(bool Compiling) -> void;
		ENGINE_API auto SetCompiling_RenderThread(bool Compiling) -> void;
		ENGINE_API auto InvalidateUniformExpressionCache_GameThread(bool RecreateUniformBuffer = false) -> void;
		ENGINE_API auto InvalidateUniformExpressionCache_RenderThread(bool RecreateUniformBuffer = false) -> void;

		// RenderThread only. Identifies a published opaque material with stable vertex positions. Never resolves a dirty material.
		ENGINE_API auto HasStableOpaqueDepth_RenderThread() -> bool;

		// RenderThread only. A missing/invalid program returns null without selecting a fallback.
		ENGINE_API auto GetMaterialNoFallback() -> const FMaterialRenderData*;
		// RenderThread only. Reports the requested publication, including pending work.
		ENGINE_API auto QueryMaterial_RenderThread() -> const FMaterialRenderData&;
		// RenderThread only. Resolve the whole material. The error record is diagnostic only.
		ENGINE_API auto GetMaterialWithFallback() -> const FMaterialRenderData&;

		ENGINE_API auto GetPublicationCount_RenderThread() const -> uint64;
		ENGINE_API auto GetResolutionCount_RenderThread() const -> uint64;

	private:
		friend class FMaterialUpdateContext;
		~FMaterialRenderProxy() override = default;
		void RequestUniformExpressions();
		void Retire_RenderThread();
		bool bUniformsRequested = false;

		mutable std::atomic<uint32> ReferenceCount = 0;
		const std::shared_ptr<FUniformExpressionCache> UniformExpressionCache = std::make_shared<FUniformExpressionCache>();
		std::shared_ptr<const FMaterialShaderMap> RenderingThreadShaderMap;
		FMaterialInstanceParameterSet ParameterValues;
		std::optional<FMaterialStaticProperties> Properties;
		bool bCompiling = false;
		bool bGameThreadCompiling = false;
		bool bCompilingInitialized = false;
		auto RecordUpdate_RenderThread() -> void;
		auto InvalidateStaticDrawLists_RenderThread() -> void;
		auto InvalidateOcclusionHistory_RenderThread() -> void;
		auto CanPreserveOcclusionForParameter(uint32 FieldIndex, const FMaterialParameterValue& Value) const -> bool;
		std::unordered_map<FSceneInterface*, uint32> SceneReferences;

		FMaterialRenderData CachedResolvedData{.UniformExpressionCache = UniformExpressionCache};
		// Diagnostic counts never participate in ordering or cache validity.
		uint64 PublicationCount = 0;
		uint64 ResolutionCount = 0;
		bool bHasResolvedData = false;
		const std::optional<ERHIFeatureLevel> FeatureLevel;
		bool bHasCompleteShaderMap = false;
		bool bHasValidatedOpaqueDepth = false;
		bool bDrawListsAlreadyUpdated = false;

	};

	// Transfers a game-thread owner reference into the accepted render stream.
	// If admission is already closed, ordinary counted release happens locally.
	ENGINE_API auto ReleaseMaterialRenderProxy_GameThread(
		FMaterialRenderProxyRef Proxy
		) -> void;
}
