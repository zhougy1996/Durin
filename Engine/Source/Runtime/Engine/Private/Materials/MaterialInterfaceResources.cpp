#include "Materials/MaterialInterface.h"

#include "Materials/MaterialShared.h"
#include "Materials/MaterialRenderProxy.h"
#include "Materials/MaterialUpdateContext.h"
#include "Materials/MaterialShaderMap.h"
#include "DObject/DObjectArray.h"
#include "DObject/DObjectGlobals.h"
#include "Shader/ShaderData.h"
#include "PSOPrecacheMaterial.h"
#include "CoreGlobals.h"
#include "DynamicRHI.h"
#include "RHIGlobals.h"
#include "Threading/RunnableThread.h"
#include "DObject/ObjectLifecycle.h"
#include "RenderingThread.h"

namespace Durin
{
	namespace
	{
		std::atomic<EMaterialQualityLevel> GMaterialQualityLevel{
			EMaterialQualityLevel::High};
	}

	auto GetMaterialQualityLevel() -> EMaterialQualityLevel
	{
		return GMaterialQualityLevel.load(std::memory_order_acquire);
	}

	auto SetMaterialQualityLevel(EMaterialQualityLevel Quality) -> bool
	{
		if (!IsSupportedMaterialQualityLevel(Quality)) return false;
		if (GIsGameThreadIdInitialized) CheckGameThread();
		const auto Previous = GMaterialQualityLevel.exchange(Quality, std::memory_order_acq_rel);
		if (Previous == Quality) return true;

		// Prepare each level already used by the owner. Proxy reads never start work.
		std::vector<DMaterialInterface*> Affected;
		for (auto* Material : GDObjectArray.GetObjectsOfClass<DMaterialInterface>(EObjectQueryScope::LiveOnly))
		{
			if (!IsValid(Material) || Material->IsTemplateObject()) continue;
			// An inherited binding can be waiting on a PSO without a proxy or a local resource.
			Affected.push_back(Material);
			if (Material->MaterialResources.empty() || Material->ResolveShaderResourceOwner() != Material) continue;
#if DURIN_WITH_EDITOR
			if (Material->HasUnsubmittedEdits()) continue;
#endif
			const auto Active = DMaterialInterface::GetRenderingConfiguration();
			for (const auto Level : SupportedMaterialFeatureLevels)
			{
				if (Level > Active.FeatureLevel) continue;
				if (std::ranges::none_of(Material->MaterialResources, [&](const auto& Existing) {
					return Existing->Configuration.FeatureLevel == Level && Existing->Configuration.Backend == Active.Backend;
				})) continue;
				auto Resource = Material->GetCompilationResource({Level, Quality, Active.Backend}, true);
				if (Resource->GetGameThreadShaderMap()) continue;
#if DURIN_WITH_EDITOR
				if (Resource->HasPendingCompilation()) continue;
#endif
				Resource->BeginCacheShaders();
			}
		}
		FMaterialUpdateContext::Refresh(Affected);
		return true;
	}

	static auto GetMaterialShaderBackend() -> ERHIBackend
	{
		return GetRuntimeShaderTarget().Backend == EShaderRuntimeBackend::Metal
			? ERHIBackend::Metal : ERHIBackend::Vulkan;
	}

	auto DMaterialInterface::GetCompilationResource(ERHIFeatureLevel Level, EMaterialQualityLevel Quality, bool Create) const
		-> std::shared_ptr<FMaterialResource>
	{
		return GetCompilationResource({Level, Quality, GetMaterialShaderBackend()}, Create);
	}

	auto DMaterialInterface::GetCompilationResource(const FMaterialCompilationConfiguration& Key, bool Create) const
		-> std::shared_ptr<FMaterialResource>
	{
		for (const auto& Resource : MaterialResources)
			if (Resource->Configuration == Key) return Resource;
		if (!Create) return {};
		auto Resource = AcquireResource(Key);
		MaterialResources.push_back(Resource);
		return Resource;
	}

	auto DMaterialInterface::AcquireResource(const FMaterialCompilationConfiguration& Key) const
		-> std::shared_ptr<FMaterialResource>
	{
		auto& Slot = UnpreparedBindings[size_t(Key.FeatureLevel)];
		if (auto Existing = Slot.lock(); Existing && Existing->Configuration == Key) return Existing;
		return std::shared_ptr<FMaterialResource>(new FMaterialResource(Key, FObjectKey(this)), FMaterial::DeferredDelete);
	}

	auto DMaterialInterface::GetRenderingConfiguration() -> FMaterialCompilationConfiguration
	{
		FMaterialCompilationConfiguration Config;
		Config.Backend = GetMaterialShaderBackend();
		Config.Quality = GetMaterialQualityLevel();
		if (GDynamicRHI) Config.FeatureLevel = GDynamicRHI->RHIGetCapabilities()->FeatureLevel;
		return Config;
	}

	auto DMaterialInterface::CacheResourceShadersForRendering(EMaterialShaderPrecompileMode Mode) -> void
	{
		CheckGameThread();
		if (Mode == EMaterialShaderPrecompileMode::None || IsPendingKill()) return;
		auto* Owner = ResolveShaderResourceOwner();
		if (!Owner || Owner->IsPendingKill()) return;
		Owner->GetDefaultCompilationResource(true)->BeginCacheShaders(Mode);
	}

	auto DMaterialInterface::CacheResourceShadersForRendering(ERHIFeatureLevel Level, EMaterialShaderPrecompileMode Mode) -> void
	{ CacheResourceShadersForRendering(Level, GetMaterialQualityLevel(), Mode); }

	auto DMaterialInterface::CacheResourceShadersForRendering(ERHIFeatureLevel Level, EMaterialQualityLevel Quality, EMaterialShaderPrecompileMode Mode) -> void
	{
		CheckGameThread();
		if (Mode == EMaterialShaderPrecompileMode::None || IsPendingKill()
			|| !IsSupportedMaterialFeatureLevel(Level) || !IsSupportedMaterialQualityLevel(Quality)) return;
		auto* Owner = ResolveShaderResourceOwner();
		if (Owner && !Owner->IsPendingKill()) Owner->GetCompilationResource(Level, Quality, true)->BeginCacheShaders(Mode);
	}

	auto DMaterialInterface::GetGameThreadShaderMap() const
		-> std::shared_ptr<const FMaterialShaderMap>
	{
		const auto* Resource = GetMaterialResource();
		return Resource ? Resource->GetGameThreadShaderMap() : nullptr;
	}

	auto DMaterialInterface::GetGameThreadShaderMap(ERHIFeatureLevel Level, EMaterialQualityLevel Quality) const -> std::shared_ptr<const FMaterialShaderMap>
	{
		const auto* Resource = GetMaterialResource(Level, Quality);
		return Resource ? Resource->GetGameThreadShaderMap() : nullptr;
	}

	auto DMaterialInterface::GetMaterialResource() const -> const FMaterialResource*
	{
		if (GIsGameThreadIdInitialized) CheckGameThread();
		const auto Config = GetRenderingConfiguration();
		return GetMaterialResource(Config.FeatureLevel, Config.Quality);
	}

	auto DMaterialInterface::GetMaterialResource(ERHIFeatureLevel Level, EMaterialQualityLevel Quality) const -> const FMaterialResource*
	{
		return FindMaterialResource({Level, Quality, GetMaterialShaderBackend()}).get();
	}

	static auto MatchesShaderProperties(const FMaterialStaticProperties& Properties, const FMaterial& Resource) -> bool
	{
		const auto& Map = Resource.GetGameThreadShaderMap();
		return Map && Map->GetCompilationOutput().StaticProperties == CanonicalizeMaterialShaderProperties(Properties);
	}

	auto FMaterialPSOPrecacheParams::FromMaterial(const DMaterialInterface& Owner, ERHIFeatureLevel Level)
		-> std::optional<FMaterialPSOPrecacheParams>
	{
		CheckGameThread();
		FMaterialPSOPrecacheParams Params;
		auto Resource = Owner.FindMaterialResource({Level, GetMaterialQualityLevel(), GetMaterialShaderBackend()});
		if (!Resource) return {};
		const auto& Properties = Owner.GetStaticProperties();
		if (!MatchesShaderProperties(Properties, *Resource)) return {};
		Params.DrawPolicy = {Properties.DepthWritePolicy, Properties.bIsSky};
		Params.Material = std::move(Resource);
		Params.FeatureLevel = Level;
		return Params;
	}

	auto DMaterialInterface::FindMaterialResource(const FMaterialCompilationConfiguration& Key) const
		-> std::shared_ptr<FMaterialResource>
	{
		if (!IsSupportedMaterialFeatureLevel(Key.FeatureLevel) || !IsSupportedMaterialQualityLevel(Key.Quality)) return {};
		const auto* Source = ResolveShaderResourceOwner();
		if (!Source)
		{
			// A broken chain can expose its local failure, never a detached preview map.
			const auto Local = GetCompilationResource(Key, false);
			return Local && !Local->GetGameThreadShaderMap() ? Local : nullptr;
		}
		return Source->GetCompilationResource(Key, false);
	}

	auto DMaterialInterface::GetMaterialResourceDiagnostics() const -> std::span<const FMaterialProgramDiagnostic>
	{
		const auto Config = GetRenderingConfiguration();
		return GetMaterialResourceDiagnostics(Config.FeatureLevel, Config.Quality);
	}

	auto DMaterialInterface::GetMaterialResourceDiagnostics(ERHIFeatureLevel Level, EMaterialQualityLevel Quality) const
		-> std::span<const FMaterialProgramDiagnostic>
	{
		if (!IsSupportedMaterialFeatureLevel(Level) || !IsSupportedMaterialQualityLevel(Quality))
		{
			static const std::array Diagnostics{FMaterialProgramDiagnostic{.Message = "Unsupported material configuration."}};
			return Diagnostics;
		}
		const auto* Resource = GetMaterialResource(Level, Quality);
		return Resource ? Resource->GetResourceDiagnostics() : std::span<const FMaterialProgramDiagnostic>{};
	}

	void DMaterialInterface::RefreshRenderProxies(std::span<const DMaterialInterface* const> Materials)
	{
		std::vector<FMaterialRenderProxy::FUpdate> Updates;
		std::optional<FMaterialCompilationConfiguration> Active;
		for (const auto* Material : Materials)
		{
			if (!Material->RenderProxy || Material->HasAnyInternalFlags(EObjectInternalFlags::BeginDestroyed)) continue;
			auto* Proxy = Material->RenderProxy.get();
			auto Parameters = Material->CaptureProxyParameters();
			if (!IsRenderingThreadRunning())
			{
				*Proxy->Parameters = std::move(Parameters);
				continue;
			}
			if (!Active) Active = GetRenderingConfiguration();
			const auto* Owner = Material->ResolveShaderResourceOwner();
			const auto& Properties = Material->GetStaticProperties();
			auto& Update = Updates.emplace_back();
			Update.Proxy = Proxy;
			Update.Parameters = std::move(Parameters);
			Update.Policy = {Properties.DepthWritePolicy, Properties.bIsSky};
			Proxy->bPublished_GameThread = true;
			if (!Owner) continue;
			for (const auto Level : SupportedMaterialFeatureLevels)
			{
				if (Level > Active->FeatureLevel) continue;
				const FMaterialCompilationConfiguration Key{Level, Active->Quality, Active->Backend};
				auto Resource = Owner->GetCompilationResource(Key, false);
				if (!Resource)
				{
					Resource = Owner->AcquireResource(Key);
					Owner->UnpreparedBindings[size_t(Level)] = Resource;
				}
				if (!Resource->GetGameThreadShaderMap() || MatchesShaderProperties(Properties, *Resource))
					Update.Bindings[size_t(Level)] = std::move(Resource);
			}
		}
		if (!Updates.empty()) FMaterialRenderProxy::Update(std::move(Updates));
	}

	auto DMaterialInterface::ReleaseCompilationResources() -> void
	{
#if DURIN_WITH_EDITOR
		UnscheduleMaterialEdit();
#endif
		for (const auto& Resource : MaterialResources)
		{
			Resource->InvalidateShaders();
			Resource->Material.Reset();
		}
		MaterialResources.clear();
		UnpreparedBindings = {};
	}
}
