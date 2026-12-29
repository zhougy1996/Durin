#pragma once

#include "CoreMinimal.h"
#include "EngineAPI.h"
#include "Materials/MaterialRenderProxy.h"

namespace Durin
{
	class FObjectCacheContext;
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
		static void BindDemand(FMaterialRenderBinding& Binding, const DMaterialInterface* Source);
#endif
		friend class FMaterialRenderBinding;
		auto Update(FObjectCacheContext& Objects, DMaterialInterface* Notify, bool ParentChanged) -> void;
		auto AddBinding(const DMaterialInterface& Owner, FMaterialRenderBinding& Binding, const std::shared_ptr<FMaterialResource>& Resource) -> void;
		auto Submit() -> void;
		auto AddResource(const std::shared_ptr<FMaterial>& Resource) -> void;
		struct FPublication
		{
			std::shared_ptr<const FMaterialShaderMap> ShaderMap;
			bool Preparing;
			auto operator==(const FPublication&) const -> bool = default;
		};
		std::unordered_set<DMaterialInterface*> UpdatedMaterials;
		using FResources = std::unordered_map<std::shared_ptr<FMaterial>, FPublication>;
		// Submit precedes GC. The owner transfers its entries to a later retirement command.
		using FBinding = std::tuple<FMaterialRenderBinding*, std::shared_ptr<const FMaterial>, FMaterialDrawPolicy>;
		using FParameters = std::pair<FMaterialRenderProxy*, FMaterialProxyParameters>;
		static void Apply_RenderThread(std::span<FBinding> Items, FResources& Updates, std::span<FParameters> States);
		std::vector<FParameters> Parameters;
		FResources Resources;
		std::vector<FBinding> Bindings;
	};
}
