#pragma once

#include "CoreMinimal.h"
#include "EngineAPI.h"
#include "Materials/MaterialRenderProxy.h"

namespace Durin
{
	class FObjectCacheContext;
	class DMaterialFunctionInterface;
	struct FMaterial;
	struct FMaterialResource;

	// Game thread only. Register edited interfaces explicitly and finish before GC.
	class FMaterialUpdateContext final
	{
	public:
		FMaterialUpdateContext() = default;
		ENGINE_API ~FMaterialUpdateContext();
		FMaterialUpdateContext(const FMaterialUpdateContext&) = delete;
		auto operator=(const FMaterialUpdateContext&) -> FMaterialUpdateContext& = delete;

		ENGINE_API auto AddMaterialInterface(DMaterialInterface* Interface) -> void;

		auto CommitEdit(FObjectCacheContext& Objects, DMaterialInterface& Root, bool Notify, bool ParentChanged = false) -> void;

	private:
		friend class DMaterialInterface;
#if DURIN_WITH_EDITOR
		friend ENGINE_API auto NotifyMaterialFunctionChanged(const DMaterialFunctionInterface&, bool) -> void;
#endif
		friend class FMaterialRenderProxy;
		auto Update(FObjectCacheContext& Objects, DMaterialInterface* Notify, bool ParentChanged) -> void;
		auto AddProxy(const DMaterialInterface& Owner, FMaterialRenderProxy& Proxy, const std::shared_ptr<FMaterialResource>& Resource) -> void;
		auto Submit() -> void;
		auto AddResource(const std::shared_ptr<FMaterial>& Resource) -> void;
		struct FPublication
		{
			std::shared_ptr<const FMaterialShaderMap> ShaderMap;
			FMaterialStaticProperties Properties;
			bool Preparing;
			auto operator==(const FPublication&) const -> bool = default;
		};
		std::unordered_set<DMaterialInterface*> UpdatedMaterials;
		using FResources = std::unordered_map<std::shared_ptr<FMaterial>, FPublication>;
		// Submit precedes GC. The owner transfers its entries to a later retirement command.
		using FProxy = std::tuple<FMaterialRenderProxy*, std::shared_ptr<const FMaterial>, FMaterialUniformInputs>;
		static void Apply_RenderThread(std::span<FProxy> Items, FResources& Updates);
		FResources Resources;
		std::vector<FProxy> Proxies;
	};
}
