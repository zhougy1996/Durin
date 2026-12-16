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
		using FDefaultProxies = std::array<FMaterialRenderProxyRef, SupportedMaterialFeatureLevels.size()>;
		FDefaultProxies GDefaultMaterialProxies_RenderThread;

		auto CheckDefaultMaterialGameThread() -> void
		{
			if (GIsGameThreadIdInitialized) CheckGameThread();
		}

		auto PublishDefaultMaterials(FDefaultProxies Proxies) -> void
		{
			if (IsRenderingThreadRunning())
				EnqueueRenderCommand("PublishDefaultMaterials", [Proxies = std::move(Proxies)](FRHICommandListImmediate&) mutable {
					GDefaultMaterialProxies_RenderThread = std::move(Proxies);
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
			RecordMaterialFallbackReason(
				EMaterialFallbackReason::DefaultAssetUnavailable);
			DURIN_ERROR_CATEGORY(
				"Material",
				"DefaultAssetUnavailable: Engine default material path '{}' is invalid.",
				DefaultMaterialObjectPath);
			return false;
		}

		const auto Load = LoadObject<DMaterial>(Path, nullptr, &LoadError);
		DMaterial* Material = Load;
		if (Material == nullptr
			|| Material->GetClass() != DMaterial::StaticClass())
		{
			RecordMaterialFallbackReason(
				EMaterialFallbackReason::DefaultAssetUnavailable);
			DURIN_ERROR_CATEGORY(
				"Material",
				"DefaultAssetUnavailable: failed to load exact DMaterial '{}': {}.",
				DefaultMaterialObjectPath,
				bool(Load)
					? "asset type or object was invalid"
					: LoadError->ToString());
			return false;
		}

		(void)FAssetCompilingManager::Get().FinishCompilationForObject(*Material);
		FDefaultProxies Proxies;
		const auto Active = FSceneInterface::GetDefaultFeatureLevel();
		for (const auto Level : SupportedMaterialFeatureLevels)
		{
			if (Level > Active) continue;
			if (!Material->GetGameThreadShaderMap(Level))
				Material->CacheResourceShadersForRendering(Level, EMaterialShaderPrecompileMode::Synchronous);
			const auto Map = Material->GetGameThreadShaderMap(Level);
			if (!Map || !Map->IsCompleteDefaultSurface())
			{
				RecordMaterialFallbackReason(EMaterialFallbackReason::DefaultAssetUnavailable);
				DURIN_ERROR_CATEGORY("Material", "DefaultAssetUnavailable: '{}' requires a complete surface map for feature level {}. {}",
					DefaultMaterialObjectPath, static_cast<uint32>(Level), FormatMaterialProgramDiagnostics(Material->GetMaterialCompileDiagnostics()));
				return false;
			}
			auto& Proxy = Proxies[size_t(Level)];
			Proxy = Level == Active ? Material->GetRenderProxy() : Material->GetRenderProxy(Level);
			if (!Proxy)
			{
				RecordMaterialFallbackReason(EMaterialFallbackReason::DefaultAssetUnavailable);
				DURIN_ERROR_CATEGORY("Material", "DefaultAssetUnavailable: '{}' has no proxy for feature level {}.",
					DefaultMaterialObjectPath, static_cast<uint32>(Level));
				return false;
			}
		}

		AddToRoot(Material);
		GDefaultMaterial = Material;
		PublishDefaultMaterials(std::move(Proxies));
		return true;
	}

	auto DMaterial::ShutdownDefaultMaterials() -> void
	{
		CheckDefaultMaterialGameThread();
		if (!GDefaultMaterial) return;
		PublishDefaultMaterials({});
		RemoveFromRoot(std::exchange(GDefaultMaterial, nullptr));
	}

	auto DMaterial::GetDefaultMaterial() -> DMaterial*
	{
		CheckDefaultMaterialGameThread();
		return GDefaultMaterial;
	}

	auto FMaterialRenderProxy::GetDefaultMaterial_RenderThread(ERHIFeatureLevel Level) -> FMaterialRenderProxy*
	{
		CheckRenderingThread();
		return IsSupportedMaterialFeatureLevel(Level) ? GDefaultMaterialProxies_RenderThread[size_t(Level)].GetReference() : nullptr;
	}
}
