#pragma once

#include "CoreMinimal.h"
#include "EngineAPI.h"
#include "Materials/MaterialRenderProxy.h"
#include "DObject/WeakObjectPtr.h"
#include "RHIGlobals.h"

namespace Durin
{
	class DMaterial;
	class DMaterialInstance;
	class FComponentReregisterContext;
	class FObjectCacheContext;
	struct FMaterial;
	struct FMaterialResource;

	// Game thread only. Register edited interfaces explicitly and finish before GC.
	class FMaterialUpdateContext final
	{
	public:
		struct EOptions
		{
			enum Type : uint32
			{
				ReregisterComponents = 0x01,
				SyncWithRenderingThread = 0x02,
				RecreateRenderStates = 0x04,
				SkipRecacheStaticPermutations = 0x08,
				// Only valid when no cached draw lists reference these materials.
				SkipUpdateStaticDrawLists = 0x10,
				Default = RecreateRenderStates | SyncWithRenderingThread
			};
		};

		ENGINE_API explicit FMaterialUpdateContext(uint32 Options = EOptions::Default,
			std::optional<ERHIBackend> ShaderPlatform = {});
		ENGINE_API ~FMaterialUpdateContext();
		FMaterialUpdateContext(const FMaterialUpdateContext&) = delete;
		auto operator=(const FMaterialUpdateContext&) -> FMaterialUpdateContext& = delete;

		ENGINE_API auto AddMaterial(DMaterial* Material) -> void;
		ENGINE_API auto AddMaterialInstance(DMaterialInstance* Instance) -> void;
		ENGINE_API auto AddMaterialInterface(DMaterialInterface* Interface) -> void;
		auto GetUpdatedMaterials() const -> const std::unordered_set<DMaterialInterface*>& { return UpdatedMaterials; }

	private:
		friend class DMaterialInterface;
		auto Update(FObjectCacheContext& Objects, DMaterialInterface* Notify, bool ParentChanged) -> void;
		auto AddProxy(const DMaterialInterface& Owner, FMaterialRenderProxy& Proxy, const std::shared_ptr<FMaterialResource>& Resource) -> void;
		auto Submit() -> void;
		auto AddResource(const std::shared_ptr<FMaterial>& Resource) -> void;
		struct FPublication
		{
			std::shared_ptr<const FMaterialShaderMap> ShaderMap;
			FMaterialStaticProperties Properties;
			bool Compiling;
			uint64 Revision;
		};
		uint32 Options;
		bool Active;
		std::unordered_set<DMaterialInterface*> UpdatedMaterials;
		std::unordered_map<std::shared_ptr<FMaterial>, FPublication> Resources;
		std::vector<std::tuple<FMaterialRenderProxyRef, std::shared_ptr<const FMaterial>, FMaterialInstanceParameterSet>> Proxies;
		std::vector<FWeakObjectPtr> RenderStates;
		std::vector<std::unique_ptr<FComponentReregisterContext>> Registrations;
	};
}
