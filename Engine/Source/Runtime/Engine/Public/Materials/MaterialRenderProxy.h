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
	struct FMaterial;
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
		uint64 CopiedMaterialPayloadBytes = 0;
		uint64 ResolutionCacheMissCount = 0;
		uint64 BindingUpdateCount = 0;
		uint64 RepresentationValidationFailureCount = 0;
	};

	ENGINE_API auto GetMaterialRenderProxyCounters()
		-> FMaterialRenderProxyCounters;
	// Reset only on GameThread after relevant publication commands are drained.
	ENGINE_API auto ResetMaterialRenderProxyCounters() -> void;

	// Owns render-thread material state behind one stable counted identity.
	class FMaterialRenderProxy final : public FRenderResource
	{
	public:
		// Ends owner publication and texture access even if a draw retains the proxy.
		ENGINE_API static void ReleaseOwner_GameThread(FMaterialRenderProxyRef Proxy);
		explicit FMaterialRenderProxy(std::optional<ERHIFeatureLevel> Level = {}) : FeatureLevel(Level) {}
		ENGINE_API static auto GetDefaultMaterial_RenderThread(ERHIFeatureLevel Level) -> FMaterialRenderProxy*;
		ENGINE_API auto AddSceneReference(FSceneInterface& Scene) -> void;
		ENGINE_API auto RemoveSceneReference(FSceneInterface& Scene) -> void;
		ENGINE_API auto ReleaseRHI() -> void override;
		ENGINE_API static auto ReleaseRHIForAllResources() -> void;
		ENGINE_API static void UpdateDeferredCachedUniformExpressions(FRHICommandListImmediate& Commands,
			const std::function<void(const FMaterial&, FUniformExpressionCache&)>& Publish);
		auto GetFriendlyName() const -> std::string override { return "MaterialRenderProxy"; }

		ENGINE_API auto AddRef() const -> uint32;
		ENGINE_API auto Release() const -> uint32;
		auto GetRefCount() const -> uint32
		{
			return ReferenceCount.load(std::memory_order_relaxed);
		}

		ENGINE_API auto SetMaterial_GameThread(std::shared_ptr<const FMaterial> Material, FMaterialInstanceParameterSet Parameters) -> void;
		ENGINE_API auto SetMaterial_RenderThread(std::shared_ptr<const FMaterial> Material, FMaterialInstanceParameterSet Parameters) -> void;
		ENGINE_API auto UpdateParameter_RenderThread(uint32 FieldIndex, FMaterialParameterValue Value) -> void;
		ENGINE_API auto InvalidateUniformExpressionCache_GameThread(bool RecreateUniformBuffer = false) -> void;
		ENGINE_API auto InvalidateUniformExpressionCache_RenderThread(bool RecreateUniformBuffer = false) -> void;

		// RenderThread only. Identifies a published opaque material with stable vertex positions. Never resolves a dirty material.
		ENGINE_API auto HasStableOpaqueDepth_RenderThread() -> bool;

		ENGINE_API auto GetMaterialNoFallback(ERHIFeatureLevel Level) const -> const FMaterial*;
		ENGINE_API auto GetFallback(ERHIFeatureLevel Level) const -> const FMaterialRenderProxy*;
		// The output proxy owns the parameters and uniform cache of the selected material.
		ENGINE_API auto GetMaterialWithFallback(ERHIFeatureLevel Level,
			const FMaterialRenderProxy*& OutProxy) const -> const FMaterial&;
		ENGINE_API auto EvaluateUniformExpressions_RenderThread() const -> bool;
		auto GetUniformExpressionCache() const -> const FUniformExpressionCache& { return UniformExpressionCache; }
		ENGINE_API auto GetFeatureLevel() const -> ERHIFeatureLevel;

	private:
		friend struct FMaterialProxyTestAccess;
		friend class FMaterialUpdateContext;
		friend class DMaterialInterface;
		friend class FViewportClient;
		auto InstallMaterial(std::shared_ptr<const FMaterial> Material, FMaterialInstanceParameterSet Parameters) -> void;
		auto UpdateParameters_GameThread(FMaterialInstanceParameterSet Parameters) -> void;
		auto UpdateParameter_GameThread(uint32 FieldIndex, const FMaterialParameterValue& Value) -> void;
		template<class F> void ChangeParameters(bool PreserveOcclusion, F&& Write);
		void InvalidateUniforms(bool RecreateUniformBuffer);
		void CancelCacheUniformExpressions();
		void ReleaseOwner();
		bool bOwnerReleased = false;
		~FMaterialRenderProxy() override = default;
		void RequestUniformExpressions() const;
		void Retire_RenderThread();
		mutable bool bUniformsRequested = false;

		// Only attached scenes and persistent viewport slots request shader work.
		// Render commands and copied view snapshots retain lifetime independently.
		std::atomic<uint32> ActiveBindings = 0;
		mutable std::atomic<uint32> ReferenceCount = 0;
		mutable FUniformExpressionCache UniformExpressionCache;
		std::shared_ptr<const FMaterial> MaterialResource;
		auto GetShaderMap_RenderThread() const -> const FMaterialShaderMap*;
		FMaterialInstanceParameterSet ParameterValues;
		auto RecordUpdate_RenderThread() -> void;
		auto InvalidateStaticDrawLists_RenderThread() -> void;
		auto InvalidateOcclusionHistory_RenderThread() -> void;
		auto CanPreserveOcclusionForParameter(uint32 FieldIndex, const FMaterialParameterValue& Value) const -> bool;
		std::unordered_map<FSceneInterface*, uint32> SceneReferences;

		const std::optional<ERHIFeatureLevel> FeatureLevel;
		bool bHasValidatedOpaqueDepth = false;

	};
}
