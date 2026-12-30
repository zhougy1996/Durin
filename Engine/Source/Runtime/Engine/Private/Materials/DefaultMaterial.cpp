#include "Materials/Material.h"
#include "Materials/MaterialRenderProxy.h"
#include "Misc/UnifiedError.h"

#include "Asset/AssetCompilingManager.h"
#include "Asset/Load.h"
#include "Asset/Asset.h"
#include "CoreGlobals.h"
#include "DObject/DObjectGlobals.h"
#include "Materials/MaterialShaderMap.h"
#include "Materials/MaterialCompilationConfiguration.h"
#include "Rendering/SceneInterface.h"
#include "RenderingThread.h"
#include "Threading/RunnableThread.h"

namespace Durin
{
	namespace
	{
		DMaterial* GDefaultMaterial = nullptr;
		// The root spans publication through the enqueue of the ordered clear.
		FMaterialRenderProxy* GDefaultProxy = nullptr;

		auto CheckDefaultMaterialGameThread() -> void
		{
			if (GIsGameThreadIdInitialized) CheckGameThread();
		}

		auto PublishDefaultMaterial(FMaterialRenderProxy* Proxy) -> void
		{
			EnqueueRenderCommand("PublishDefaultMaterials", [Proxy](FRHICommandListImmediate&) {
				GDefaultProxy = Proxy;
			});
		}

	}

	auto DMaterial::InitDefaultMaterials() -> bool
	{
		std::optional<Durin::UnifiedError::FError> LoadError;
		CheckDefaultMaterialGameThread();
		if (GDefaultMaterial) return true;

		FSoftObjectPath Path;
		if (!FSoftObjectPath::TryCreate(DefaultMaterialObjectPath, Path))
		{
			DURIN_ERROR("[Material] DefaultAssetUnavailable: Engine default material path '{}' is invalid.",
				DefaultMaterialObjectPath);
			return false;
		}

		const auto Load = LoadObject<DMaterial>(Path, &LoadError);
		DMaterial* Material = Load;
		if (Material == nullptr
			|| Material->GetClass() != DMaterial::StaticClass())
		{
			DURIN_ERROR("[Material] DefaultAssetUnavailable: failed to load exact DMaterial '{}': {}.",
				DefaultMaterialObjectPath,
				bool(Load)
					? "asset type or object was invalid"
					: LoadError->ToString());
			return false;
		}

		(void)FAssetCompilingManager::Get().FinishCompilationForObject(*Material);
		const auto Active = FSceneInterface::GetDefaultFeatureLevel();
		for (const auto Level : SupportedMaterialFeatureLevels)
		{
			if (Level > Active) continue;
			for (const auto Quality : SupportedMaterialQualityLevels)
			{
				if (!Material->GetGameThreadShaderMap(Level, Quality))
					Material->CacheResourceShadersForRendering(Level, Quality, EMaterialShaderPrecompileMode::Synchronous);
				const auto Map = Material->GetGameThreadShaderMap(Level, Quality);
				if (!Map || !Map->IsCompleteDefaultSurface())
				{
					DURIN_ERROR("[Material] DefaultAssetUnavailable: '{}' requires a complete surface map for feature level {}. {}",
						DefaultMaterialObjectPath, static_cast<uint32>(Level), FormatMaterialProgramDiagnostics(Material->GetMaterialResourceDiagnostics()));
					return false;
				}
			}
		}

		AddToRoot(Material);
		GDefaultMaterial = Material;
		if (IsRenderingThreadRunning()) PublishDefaultMaterial(Material->GetRenderProxy());
		return true;
	}

	auto DMaterial::ShutdownDefaultMaterials() -> void
	{
		CheckDefaultMaterialGameThread();
		if (!GDefaultMaterial) return;
		if (IsRenderingThreadRunning()) PublishDefaultMaterial(nullptr);
		else GDefaultProxy = nullptr;
		RemoveFromRoot(std::exchange(GDefaultMaterial, nullptr));
	}

	auto DMaterial::GetDefaultMaterial() -> DMaterial*
	{
		CheckDefaultMaterialGameThread();
		return GDefaultMaterial;
	}

	auto FMaterialRenderProxy::GetDefaultMaterial_RenderThread() -> FMaterialRenderProxy*
	{
		check(IsInRenderingThread() || IsInWorkerThread());
		return GDefaultProxy;
	}
}
