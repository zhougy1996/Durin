#pragma once

#include "CoreMinimal.h"

#include "EngineAPI.h"
#include "RHIFeatureLevel.h"
#include "Materials/MaterialRenderTypes.h"
#include "Materials/MaterialCompilationConfiguration.h"
#include "Materials/MaterialParameterValues.h"

namespace Durin
{
	class DMaterialInterface;
	class FSceneInterface;
	struct FMaterial;
	class FMaterialShaderMap;

	// Borrowed until the next publication. The selected binding supplies the uniform cache.
	struct FMaterialDrawBinding
	{
		const FMaterialRenderBinding& Binding;
		const FMaterial& Material;
		FMaterialStaticProperties Properties;
	};

	// Stable nodes in a proxy. Only the game thread indexes the map. Render readers
	// borrow a specific node, including its immutable backend, level and quality.
	class FMaterialRenderBinding final
	{
	public:
		FMaterialRenderBinding(FMaterialRenderProxy& InProxy, FMaterialCompilationConfiguration Key)
			: Proxy(InProxy), Configuration(Key) {}
		FMaterialRenderProxy& Proxy;
		const FMaterialCompilationConfiguration Configuration;
		auto GetFeatureLevel() const -> ERHIFeatureLevel { return Configuration.FeatureLevel; }
		ENGINE_API auto AddSceneReference(FSceneInterface& Scene) -> void;
		ENGINE_API auto RemoveSceneReference(FSceneInterface& Scene) -> void;

		// RenderThread only. Identifies a published opaque material with stable vertex positions. Never resolves a dirty material.
		ENGINE_API auto HasStableOpaqueDepth_RenderThread() -> bool;

		// Read-only during parallel mesh setup. The render thread publishes uniforms before dispatch.
		ENGINE_API auto GetMaterialNoFallback(ERHIFeatureLevel Level) const -> const FMaterial*;
		ENGINE_API auto GetFallback(ERHIFeatureLevel Level) const -> const FMaterialRenderBinding*;
		ENGINE_API auto GetDrawBinding(ERHIFeatureLevel Level) const -> std::optional<FMaterialDrawBinding>;
		ENGINE_API auto GetMaterialWithFallback(ERHIFeatureLevel Level) const -> FMaterialDrawBinding;
		ENGINE_API auto EvaluateUniformExpressions_RenderThread() const -> bool;
		auto GetUniformExpressionCache() const -> const FUniformExpressionCache& { return UniformExpressionCache; }

	private:
		friend class FMaterialRenderProxy;
		friend struct FPostProcessMaterialNode;
		void ReleaseRHI();
		friend class FMaterialUpdateContext;
		friend class DMaterialInterface;
		friend class FViewportClient;
		void InvalidateParameters_RenderThread(bool ResourcesOnly = false);
		void RefreshTextureBindings_GameThread();
		auto EvaluateUniformExpressions(const std::shared_ptr<const FMaterialShaderMap>& Map) const -> bool;
		void CancelCacheUniformExpressions();
		void RequestUniformExpressions() const;
		// Demand survives draining a request without a map. Installation queues it again.
		mutable bool bUniformsRequested = false;

		// Only attached scenes and persistent viewport slots request shader work.
		// Copied view settings never count as persistent bindings.
		void ChangeDemand(int Delta);
#if DURIN_WITH_EDITOR
		void SetDemand(std::shared_ptr<std::atomic<uint32>> Counter);
		std::mutex DemandMutex;
		std::shared_ptr<std::atomic<uint32>> Demand;
		uint32 ActiveBindings = 0;
#endif
		mutable FUniformExpressionCache UniformExpressionCache;
		std::shared_ptr<const FMaterial> MaterialResource;
		FMaterialDrawPolicy DrawPolicy;
		auto GetShaderMap_RenderThread() const -> const FMaterialShaderMap*;
		auto InvalidateStaticDrawLists_RenderThread() -> void;
		void NotifyScenes_RenderThread(bool RetireDraws);
		std::unordered_map<FSceneInterface*, uint32> SceneReferences;

		bool bHasValidatedOpaqueDepth = false;

	};

	// Parent links keep parameter data alive independently of the proxy and its bindings.
	struct FMaterialProxyParameters
	{
		std::unordered_map<FMaterialParameterKey, FMaterialParameterValue, FMaterialParameterKey::FHash> Local;
		std::shared_ptr<const FMaterialProxyParameters> Parent;
	};

	// One render resource per material interface, independent of the number of views.
	class FMaterialRenderProxy final : public FRenderResource
	{
	public:
		ENGINE_API static auto GetDefaultMaterial_RenderThread(ERHIFeatureLevel Level,
			EMaterialQualityLevel Quality) -> FMaterialRenderBinding*;
		ENGINE_API auto ReleaseRHI() -> void override;
		ENGINE_API static auto ReleaseRHIForAllResources() -> void;
		ENGINE_API static void UpdateDeferredCachedUniformExpressions(FRHICommandListImmediate& Commands,
			const std::function<void(const std::shared_ptr<const FMaterialShaderMap>&, FUniformExpressionCache&)>& Publish);
		auto GetFriendlyName() const -> std::string override { return "MaterialRenderProxy"; }

	private:
		friend struct FMaterialRenderProxyDeleter;
		friend class DMaterialInterface;
		friend class FMaterialRenderBinding;
		friend class FMaterialUpdateContext;
		friend struct FPostProcessMaterialNode;
		FMaterialRenderProxy() = default;
		~FMaterialRenderProxy() override = default;
		void ReleaseOwner();
		const std::shared_ptr<FMaterialProxyParameters> Parameters = std::make_shared<FMaterialProxyParameters>();
		using FWrite = std::pair<FMaterialParameterKey, std::optional<FMaterialParameterValue>>;
		void UpdateParameters(std::vector<FWrite> Writes, std::vector<FMaterialRenderProxy*> Dependents);
		void RebindParameters(FMaterialProxyParameters State);
		uint64 ViewBindingId = 0;
		std::map<FMaterialCompilationConfiguration, FMaterialRenderBinding> Bindings;
		// Render thread only. Never traverse the game thread's map during publication.
		std::vector<FMaterialRenderBinding*> PublishedBindings;
		bool bOwnerReleased = false;
	};
}
