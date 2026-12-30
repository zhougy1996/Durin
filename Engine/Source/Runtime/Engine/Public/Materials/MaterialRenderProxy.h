#pragma once

#include "CoreMinimal.h"

#include "EngineAPI.h"
#include "DObject/ObjectKey.h"
#include "RHIFeatureLevel.h"
#include "Materials/MaterialRenderTypes.h"
#include "Materials/MaterialCompilationConfiguration.h"
#include "Materials/MaterialParameters.h"
#include "Materials/MaterialProperties.h"

namespace Durin
{
	class DMaterialInterface;
	class FMaterialRenderProxy;
	class FSceneInterface;
	struct FMaterial;
	class FMaterialShaderMap;

	// Borrowed until the next publication. The proxy owns the uniform cache for the selected feature level.
	struct FMaterialDrawBinding
	{
		const FMaterialRenderProxy& Proxy;
		const FMaterial& Material;
		FMaterialStaticProperties Properties;
	};

	// Parent links keep parameter data alive independently of the proxy.
	struct FMaterialProxyParameters
	{
		std::unordered_map<FMaterialParameterKey, FMaterialParameterValue, FMaterialParameterKey::FHash> Local;
		std::shared_ptr<const FMaterialProxyParameters> Parent;
	};

	// One render resource per material interface, independent of the number of views.
	class FMaterialRenderProxy final : public FRenderResource
	{
	public:
		ENGINE_API auto AddSceneReference(FSceneInterface& Scene) -> void;
		ENGINE_API auto RemoveSceneReference(FSceneInterface& Scene) -> void;

		// RenderThread only. Identifies a published opaque material with stable vertex positions. May evaluate pending uniform inputs.
		ENGINE_API auto HasStableOpaqueDepth_RenderThread(ERHIFeatureLevel Level) const -> bool;

		// Read-only during parallel mesh setup. The render thread publishes uniforms before dispatch.
		ENGINE_API auto GetMaterialNoFallback(ERHIFeatureLevel Level) const -> const FMaterial*;
		ENGINE_API auto GetFallback() const -> const FMaterialRenderProxy*;
		ENGINE_API auto GetDrawBinding(ERHIFeatureLevel Level) const -> std::optional<FMaterialDrawBinding>;
		ENGINE_API auto GetMaterialWithFallback(ERHIFeatureLevel Level) const -> FMaterialDrawBinding;
		ENGINE_API auto EvaluateUniformExpressions_RenderThread(ERHIFeatureLevel Level) const -> bool;
		auto GetUniformExpressionCache(ERHIFeatureLevel Level) const -> const FUniformExpressionCache& { return Levels[size_t(Level)].Cache; }
		ENGINE_API static auto GetDefaultMaterial_RenderThread() -> FMaterialRenderProxy*;
		ENGINE_API auto ReleaseRHI() -> void override;
		ENGINE_API static auto ReleaseRHIForAllResources() -> void;
		ENGINE_API static void UpdateDeferredCachedUniformExpressions(FRHICommandListImmediate& Commands,
			const std::function<void(const std::shared_ptr<const FMaterialShaderMap>&, FUniformExpressionCache&)>& Publish);
		auto GetFriendlyName() const -> std::string override { return "MaterialRenderProxy"; }

	private:
		friend struct FMaterialRenderProxyDeleter;
		friend class DMaterialInterface;
		friend struct FMaterial;
		using FBindings = std::array<std::shared_ptr<const FMaterial>, SupportedMaterialFeatureLevels.size()>;
		struct FUpdate
		{
			FMaterialRenderProxy* Proxy;
			FObjectKey Owner;
			FMaterialProxyParameters Parameters;
			FBindings Bindings;
			FMaterialDrawPolicy Policy;
		};
		static void Update(FMaterialCompilationConfiguration Active, std::vector<FUpdate> Updates);
		static void ShaderMapChanged_RenderThread(FObjectKey Owner, const std::shared_ptr<FMaterial>& Resource);
		FObjectKey ShaderOwner;
		FMaterialCompilationConfiguration Configuration;
		FMaterialRenderProxy() = default;
		~FMaterialRenderProxy() override = default;
		void ReleaseOwner();
		const std::shared_ptr<FMaterialProxyParameters> Parameters = std::make_shared<FMaterialProxyParameters>();
		template<class F> void EditParameters(F Edit, std::vector<FMaterialRenderProxy*> Dependents);
		void UpdateParameter(FMaterialParameterKey Key, const FMaterialParameterValue* Value, std::vector<FMaterialRenderProxy*> Dependents);
		void RebindParameters(FMaterialProxyParameters State, std::vector<FMaterialRenderProxy*> Dependents = {});
		void RefreshTextureBindings();
		FMaterialDrawPolicy Policy;
		struct FLevel
		{
			std::shared_ptr<const FMaterial> Material;
			mutable FUniformExpressionCache Cache;
			bool bEvaluationFailed = false;
		};
		std::array<FLevel, SupportedMaterialFeatureLevels.size()> Levels;
		std::unordered_map<FSceneInterface*, uint32> SceneReferences;
		auto Evaluate(const FLevel& State) const -> bool;
		static void NotifyScenes(std::span<FMaterialRenderProxy* const> Proxies, bool RetireDraws,
			std::optional<ERHIFeatureLevel> Level = {});
		void InvalidateParameters();
		void RequestUniformExpressions() const;
		void CancelUniformExpressions();
		mutable bool bUniformsRequested = false;
		bool bPublished_GameThread = false;
		bool bOwnerReleased = false;
	};
}
