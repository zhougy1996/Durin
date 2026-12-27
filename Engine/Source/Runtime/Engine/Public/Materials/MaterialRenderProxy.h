#pragma once

#include "CoreMinimal.h"

#include "EngineAPI.h"
#include "RHIFeatureLevel.h"
#include "Materials/MaterialRenderTypes.h"
#include "Materials/MaterialTypes.h"
#include "Materials/MaterialParameterValues.h"

namespace Durin
{
	class DMaterialInterface;
	class FSceneInterface;
	struct FMaterial;
	class FMaterialShaderMap;

	// The material or a standalone fixture owns storage. Render commands borrow it in order.
	class FMaterialRenderProxy final : public FRenderResource
	{
	public:
		static auto Create(std::optional<ERHIFeatureLevel> Level = {}) -> FMaterialRenderProxyOwner
		{
			return FMaterialRenderProxyOwner(new FMaterialRenderProxy(Level));
		}
		ENGINE_API static auto GetDefaultMaterial_RenderThread(ERHIFeatureLevel Level) -> FMaterialRenderProxy*;
		ENGINE_API auto AddSceneReference(FSceneInterface& Scene) -> void;
		ENGINE_API auto RemoveSceneReference(FSceneInterface& Scene) -> void;
		ENGINE_API auto ReleaseRHI() -> void override;
		ENGINE_API static auto ReleaseRHIForAllResources() -> void;
		ENGINE_API static void UpdateDeferredCachedUniformExpressions(FRHICommandListImmediate& Commands,
			const std::function<void(const std::shared_ptr<const FMaterialShaderMap>&, FUniformExpressionCache&)>& Publish);
		auto GetFriendlyName() const -> std::string override { return "MaterialRenderProxy"; }

		ENGINE_API auto SetMaterial_GameThread(std::shared_ptr<const FMaterial> Material, FMaterialUniformInputs Parameters) -> void;
		ENGINE_API auto SetMaterial_RenderThread(std::shared_ptr<const FMaterial> Material, FMaterialUniformInputs Parameters) -> void;
		ENGINE_API auto UpdateParameter_RenderThread(const FMaterialInputIndex& Input, FMaterialParameterValue Value) -> void;
		ENGINE_API auto InvalidateUniformExpressionCache_GameThread() -> void;
		ENGINE_API auto InvalidateUniformExpressionCache_RenderThread() -> void;

		// RenderThread only. Identifies a published opaque material with stable vertex positions. Never resolves a dirty material.
		ENGINE_API auto HasStableOpaqueDepth_RenderThread() -> bool;

		// Read-only during parallel mesh setup. The render thread publishes uniforms before dispatch.
		ENGINE_API auto GetMaterialNoFallback(ERHIFeatureLevel Level) const -> const FMaterial*;
		ENGINE_API auto GetFallback(ERHIFeatureLevel Level) const -> const FMaterialRenderProxy*;
		// The output proxy owns the parameters and uniform cache of the selected material.
		ENGINE_API auto GetMaterialWithFallback(ERHIFeatureLevel Level,
			const FMaterialRenderProxy*& OutProxy) const -> const FMaterial&;
		ENGINE_API auto EvaluateUniformExpressions_RenderThread() const -> bool;
		auto GetUniformExpressionCache() const -> const FUniformExpressionCache& { return UniformExpressionCache; }
		ENGINE_API auto GetFeatureLevel() const -> ERHIFeatureLevel;

	private:
		friend struct FMaterialRenderProxyDeleter;
		explicit FMaterialRenderProxy(std::optional<ERHIFeatureLevel> Level = {}) : FeatureLevel(Level) {}
		friend class FMaterialUpdateContext;
		friend class DMaterialInterface;
		friend class FViewportClient;
		template<class F> void ReplaceParameters(FMaterialUniformInputs Parameters, F&& Notify);
		auto UpdateParameters_GameThread(FMaterialUniformInputs Parameters) -> void;
		using FInputWrite = FMaterialUniformInputs::FWrite;
		void UpdateInputs_GameThread(std::shared_ptr<const FUniformExpressionSet> Program, std::vector<FInputWrite> Writes);
		void ApplyInputs_RenderThread(const FUniformExpressionSet& Program, std::span<FInputWrite> Writes);
		enum class EParameterChange { Resources, Numeric, DepthSafeNumeric };
		template<class F> bool ChangeParameters(EParameterChange Change, F&& Write);
		void InvalidateParameters_RenderThread(EParameterChange Change);
		void RefreshTextureBindings_GameThread();
		auto EvaluateUniformExpressions(const std::shared_ptr<const FMaterialShaderMap>& Map) const -> bool;
		void CancelCacheUniformExpressions();
		void ReleaseOwner();
		bool bOwnerReleased = false;
		~FMaterialRenderProxy() override = default;
		void RequestUniformExpressions() const;
		// Demand survives draining a request without a map. Installation queues it again.
		mutable bool bUniformsRequested = false;

		// Only attached scenes and persistent viewport slots request shader work.
		// Copied view settings never count as persistent bindings.
		std::atomic<uint32> ActiveBindings = 0;
		mutable FUniformExpressionCache UniformExpressionCache;
		std::shared_ptr<const FMaterial> MaterialResource;
		auto GetShaderMap_RenderThread() const -> const FMaterialShaderMap*;
		FMaterialUniformInputs ParameterValues;
		auto InvalidateStaticDrawLists_RenderThread() -> void;
		void NotifyScenes_RenderThread(bool RetireDraws);
		std::unordered_map<FSceneInterface*, uint32> SceneReferences;

		const std::optional<ERHIFeatureLevel> FeatureLevel;
		bool bHasValidatedOpaqueDepth = false;

	};
}
