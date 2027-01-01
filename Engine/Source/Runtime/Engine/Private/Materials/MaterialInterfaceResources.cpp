#include "Materials/MaterialInterface.h"

#include "Materials/MaterialShared.h"
#include "Materials/MaterialRenderProxy.h"
#include "MaterialRenderResources.h"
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
			const auto Active = DMaterialInterface::GetRenderingConfiguration();
			for (const auto Level : SupportedMaterialFeatureLevels)
			{
				if (Level > Active.FeatureLevel) continue;
				if (std::ranges::none_of(Material->MaterialResources, [&](const auto& Existing) {
					return Existing->Configuration.FeatureLevel == Level && Existing->Configuration.Backend == Active.Backend;
				})) continue;
				auto Resource = Material->FindOrCreateCompilationResource({Level, Quality, Active.Backend});
				if (Resource->GetGameThreadShaderMap()) continue;
#if DURIN_WITH_EDITOR
				if (Resource->HasPendingCompilation()) continue;
#endif
				Resource->CacheShaders(nullptr);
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

	auto DMaterialInterface::FindCompilationResource(const FMaterialCompilationConfiguration& Key) const
		-> std::shared_ptr<FMaterialResource>
	{
		for (const auto& Resource : MaterialResources)
			if (Resource->Configuration == Key) return Resource;
		return {};
	}

	auto DMaterialInterface::FindOrCreateCompilationResource(const FMaterialCompilationConfiguration& Key)
		-> std::shared_ptr<FMaterialResource>
	{
		if (auto Existing = FindCompilationResource(Key)) return Existing;
		return MaterialResources.emplace_back(new FMaterialResource(Key, FObjectKey(this)), FMaterial::DeferredDelete);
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
		Owner->FindOrCreateCompilationResource(GetRenderingConfiguration())->BeginCacheShaders(Mode);
	}

	auto DMaterialInterface::CacheResourceShadersForRendering(ERHIFeatureLevel Level, EMaterialShaderPrecompileMode Mode) -> void
	{ CacheResourceShadersForRendering(Level, GetMaterialQualityLevel(), Mode); }

	auto DMaterialInterface::CacheResourceShadersForRendering(ERHIFeatureLevel Level, EMaterialQualityLevel Quality, EMaterialShaderPrecompileMode Mode) -> void
	{
		CheckGameThread();
		if (Mode == EMaterialShaderPrecompileMode::None || IsPendingKill()
			|| !IsSupportedMaterialFeatureLevel(Level) || !IsSupportedMaterialQualityLevel(Quality)) return;
		auto* Owner = ResolveShaderResourceOwner();
		if (Owner && !Owner->IsPendingKill()) Owner->FindOrCreateCompilationResource({Level, Quality, GetMaterialShaderBackend()})->BeginCacheShaders(Mode);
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
		if (!IsSupportedMaterialFeatureLevel(Level) || !IsSupportedMaterialQualityLevel(Quality)) return nullptr;
		if (const auto* Owner = ResolveShaderResourceOwner())
			return Owner->FindCompilationResource({Level, Quality, GetMaterialShaderBackend()}).get();
		// A broken chain can expose its local failure, never a detached preview map.
		const auto Local = FindCompilationResource({Level, Quality, GetMaterialShaderBackend()});
		return Local && !Local->GetGameThreadShaderMap() ? Local.get() : nullptr;
	}

	auto FMaterialPSOPrecacheParams::FromMaterial(const DMaterialInterface& Owner, ERHIFeatureLevel Level)
		-> std::optional<FMaterialPSOPrecacheParams>
	{
		CheckGameThread();
		FMaterialPSOPrecacheParams Params;
		const auto Resolved = ResolveMaterialProperties(Owner);
		if (!Resolved || !IsSupportedMaterialFeatureLevel(Level)) return {};
		auto Resource = Resolved->ShaderOwner->FindCompilationResource({Level, GetMaterialQualityLevel(), GetMaterialShaderBackend()});
		if (!Resource) return {};
		const auto& Map = Resource->GetGameThreadShaderMap();
		if (!Map || Map->GetCompilationOutput().StaticProperties != Resolved->ShaderProperties) return {};
		const auto& Properties = Resolved->Properties;
		Params.DrawPolicy = {Properties.DepthWritePolicy, Properties.bIsSky};
		Params.Material = std::move(Resource);
		Params.FeatureLevel = Level;
		return Params;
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
			const auto Resolved = ResolveMaterialProperties(*Material);
			auto Parameters = Material->CaptureProxyParameters(Resolved.has_value());
			if (!IsRenderingThreadRunning())
			{
				*Proxy->Parameters = std::move(Parameters);
				continue;
			}
			if (!Active) Active = GetRenderingConfiguration();
			auto& Update = Updates.emplace_back();
			Update.Proxy = Proxy;
			Update.Parameters = std::move(Parameters);
			Proxy->bPublished_GameThread = true;
			if (!Resolved) continue;
			const auto* Owner = Resolved->ShaderOwner;
			Update.Policy = {Resolved->Properties.DepthWritePolicy, Resolved->Properties.bIsSky};
			auto& State = Owner->RenderResources;
			if (!State || State->Configuration != *Active || State->ShaderProperties != Resolved->ShaderProperties)
			{
				State = std::make_shared<FMaterialRenderResources>(*Active, Resolved->ShaderProperties);
				for (const auto& Resource : Owner->MaterialResources)
					if (State->Accepts(*Resource, Resource->GetGameThreadShaderMap().get()))
						State->Resources[size_t(Resource->Configuration.FeatureLevel)] = Resource;
			}
			Update.ShaderOwner = State;
		}
		if (!Updates.empty()) FMaterialRenderProxy::Update(std::move(Updates));
	}

	auto DMaterialInterface::ReleaseCompilationResources() -> void
	{
		for (const auto& Resource : MaterialResources)
		{
			Resource->InvalidateShaders();
			Resource->Material.Reset();
		}
		MaterialResources.clear();
		RenderResources.reset();
	}
}
