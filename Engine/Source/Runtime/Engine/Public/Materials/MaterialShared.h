#pragma once

#include "CoreMinimal.h"
#include "DObject/ObjectKey.h"
#include "DObject/WeakObjectPtr.h"
#include "EngineAPI.h"
#include "Materials/MaterialCompilationConfiguration.h"
#include "Materials/MaterialCompileLifecycle.h"
#include "Materials/MaterialDiagnostic.h"
#include "Materials/MaterialFwd.h"

namespace Durin
{
	class FVertexFactoryType;
	struct FMaterialShaderTypes;
	struct FMaterialShaders;
#if DURIN_WITH_EDITOR
	struct FMaterialShaderMapId;
	class DMaterial;
	struct FMaterialShaderMapInputs;
#endif

	// One configuration owns its compile request and game/render thread shader maps.
	struct FMaterial : std::enable_shared_from_this<FMaterial>
	{
		explicit FMaterial(FMaterialCompilationConfiguration InConfiguration) : Configuration(InConfiguration) {}
		ENGINE_API virtual ~FMaterial();
		virtual auto GetMaterialInterface() const -> DMaterialInterface* = 0;
		// Prepare this configuration on the game thread. Synchronous waits for installation.
		ENGINE_API auto BeginCacheShaders(EMaterialShaderPrecompileMode Mode = EMaterialShaderPrecompileMode::Default) -> bool;
#if DURIN_WITH_EDITOR
		// Wait for work already submitted for this configuration on the game thread.
		ENGINE_API auto FinishCompilation() const -> void;
		ENGINE_API auto CancelCompilation() -> void;
#endif
		const FMaterialCompilationConfiguration Configuration;
		auto GetGameThreadShaderMap() const -> const std::shared_ptr<const FMaterialShaderMap>& { return ShaderMap; }
		// Render-thread state changes in command order, independently of the game-thread map.
		ENGINE_API auto GetRenderingThreadShaderMap() const -> const std::shared_ptr<const FMaterialShaderMap>&;
		// GT reads accepted state. RT and its joined mesh workers borrow the render installation.
		// Compiler tasks consume captured inputs and must not query live materials.
		ENGINE_API auto GetShaderMapToUse() const -> const FMaterialShaderMap*;
		ENGINE_API auto TryGetShaders(const FMaterialShaderTypes& Types, const FVertexFactoryType* Factory,
			FMaterialShaders& Out) const -> bool;
#if DURIN_WITH_EDITOR
		// The association survives worker completion until delivery or cancellation.
		auto HasPendingCompilation() const -> bool { return GameThreadCompilingShaderMapId != 0; }
#endif
		// Borrowed until the next edit, request or result on the game thread.
		auto GetResourceDiagnostics() const -> const std::vector<FMaterialProgramDiagnostic>& { return Diagnostics; }

	private:
#if DURIN_WITH_EDITOR
		friend class FShaderCompilingManager;
		bool bForCooking = false;
		auto GetGameThreadCompilingShaderMapId() const -> uint64;
		uint64 GameThreadCompilingShaderMapId = 0;
#endif
		std::vector<FMaterialProgramDiagnostic> Diagnostics;
		auto InvalidateShaders() -> void;
		auto ClearShaderMap() -> void;
		auto RejectShaderMap(std::string Error) -> void;
		friend struct FMaterialResource;
		friend class FMaterialRenderProxy;
		// Render thread only. A proxy retains each resource until it unbinds.
		std::unordered_set<FMaterialRenderProxy*> BoundProxies;
		std::shared_ptr<const FMaterialShaderMap> ShaderMap;
		std::shared_ptr<const FMaterialShaderMap> RenderingThreadShaderMap;
		friend class FMaterialPSORequestManager;
		mutable std::vector<FMaterialPSOPrecacheRequestID> PrecachedPSORequestIDs;
		static auto DeferredDelete(FMaterial* Material) -> void;
		friend class DMaterialInterface;
#if DURIN_WITH_EDITOR
		auto BeginRequest(DMaterialInterface& Owner) -> void;
		auto CacheAuthoredShaders(DMaterialInterface& Owner) -> bool;
		auto BeginCompileShaderMap(DMaterialInterface& Source, const DMaterial& Base, FMaterialShaderMapInputs Inputs) -> bool;
#endif
		auto LoadCookedShaders(DMaterialInterface& Owner) -> bool;
		static void PropagateShaderChanges(const std::unordered_set<DMaterialInterface*>& Owners);
		auto SetGameThreadShaderMap(std::shared_ptr<const FMaterialShaderMap> Map) -> void;
#if DURIN_WITH_EDITOR
		auto InstallCompiledShaderMap(DMaterialInterface* Owner, std::shared_ptr<const FMaterialShaderMap> Map,
			const FMaterialShaderMapId& ExpectedId) -> bool;
#endif
	};

	// One weak shader owner per configuration.
	struct FMaterialResource final : FMaterial
	{
#if DURIN_WITH_EDITOR
		// Cook resources use detached inputs and never publish to a render proxy.
		ENGINE_API explicit FMaterialResource(FMaterialCompilationConfiguration Key);
#endif
		FMaterialResource(FMaterialCompilationConfiguration Key, FObjectKey Owner) : FMaterial(Key) { Material.SetKey(Owner); }
		ENGINE_API auto GetMaterialInterface() const -> DMaterialInterface* override;
	private:
		friend class DMaterialInterface;
		FWeakObjectPtr Material;
	};
}
