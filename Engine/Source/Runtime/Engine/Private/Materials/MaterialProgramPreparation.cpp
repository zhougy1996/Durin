#include "Shader/ShaderCompilerCore.h"
#if DURIN_WITH_EDITOR
#include "MaterialEditCompileQueue.h"
#include "Materials/MaterialProgramCompiler.h"
#endif
#include "PSOPrecacheMaterial.h"
#include "Rendering/SceneInterface.h"
#include "Shader/ShaderData.h"
#include "Materials/MaterialInterface.h"
#include "Materials/MaterialRenderProxy.h"
#include "Materials/MaterialUpdateContext.h"
#include "Materials/MaterialParameterCollection.h"
#include "Materials/ObjectCacheContext.h"
#include "Materials/MaterialCompilationConfiguration.h"
#include "MaterialShaderReload.h"
#include "MaterialTranslatedProgram.h"
#include "MaterialCookedProgram.h"
#include "MaterialCollectionBinding.h"
#include "Materials/Material.h"
#include "Asset/Asset.h"
#include "Asset/Load.h"
#include "DObject/WeakObjectPtr.h"
#include "CoreGlobals.h"
#include "DynamicRHI.h"
#include "RHIGlobals.h"
#include "Threading/RunnableThread.h"
#include "Materials/MaterialShaderMap.h"
#include "Shader/MaterialShader.h"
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
		GMaterialQualityLevel.store(Quality, std::memory_order_release);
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
		auto Resource = std::shared_ptr<FMaterialResource>(new FMaterialResource(Key, FObjectKey(this)), FMaterial::DeferredDelete);
		MaterialResources.push_back(Resource);
		return Resource;
	}

	auto DMaterialInterface::GetRenderingConfiguration() -> FMaterialCompilationConfiguration
	{
		FMaterialCompilationConfiguration Config;
		Config.Backend = GetMaterialShaderBackend();
		Config.Quality = GetMaterialQualityLevel();
		if (GDynamicRHI) Config.FeatureLevel = GDynamicRHI->RHIGetCapabilities()->FeatureLevel;
		return Config;
	}

	auto FMaterial::RetireProgram(EMaterialResourceFailure Reason, FObjectCacheContext* Context) -> void
	{
#if DURIN_WITH_EDITOR
		CacheInfo.bRetainedHit = false;
#endif
		ClearAcceptedProgram();
		Failure = Reason;
		if (auto* Owner = GetMaterialInterface()) Owner->UpdateMaterialStructure(Context);
	}

	auto FMaterial::SetGameThreadShaderMap(DMaterialInterface* Owner,
		std::shared_ptr<const FMaterialShaderMap> ShaderMap, const FShaderTargetIdentity& Target,
		const FMaterialShaderEntrySet& RequiredEntries, std::span<const FMaterialParameterCollectionLayout> Collections,
		bool bFromMaterialGraph, FObjectCacheContext* Context) -> bool
	{
		std::vector<FMaterialParameterCollectionLayout> Bound;
		using MaterialBuildPrivate::EMaterialCollectionSource;
		const auto Source = !Owner ? EMaterialCollectionSource::RequestSnapshot : EMaterialCollectionSource::LiveObjects;
		if (!MaterialBuildPrivate::BindMaterialCollections(Bound, ShaderMap, Collections, Source, Diagnostics,
			bFromMaterialGraph ? Owner : nullptr))
		{
			RetireProgram(EMaterialResourceFailure::IncompatibleAsset, Context);
			return false;
		}
		if ((bFromMaterialGraph && ShaderMap->GetCompilationOutput().Quality != Configuration.Quality)
			|| ShaderMap->GetCompilationOutput().FeatureLevel != Configuration.FeatureLevel || ShaderMap->Target != Target
			|| !ShaderMap->IsComplete(RequiredEntries) || (Owner && !ShaderMap->HasCompatibleParameters(*Owner)))
		{
			Diagnostics.push_back({.Message = "Material parameters or compilation configuration differ from the shader map."});
			RetireProgram(EMaterialResourceFailure::IncompatibleAsset, Context);
			return false;
		}
		if (!bFromMaterialGraph) ShaderMap = FMaterialShaderMap::Register(std::move(ShaderMap));
		const bool MapChanged = this->ShaderMap != ShaderMap;
		if (MapChanged)
		{
			EffectiveProperties = ShaderMap->GetCompilationOutput().StaticProperties;
			this->ShaderMap = std::move(ShaderMap);
		}
		CollectionBindings = Bound.empty() ? nullptr : std::make_shared<const std::vector<FMaterialParameterCollectionLayout>>(std::move(Bound));
		Failure = EMaterialResourceFailure::None;
		if (!Owner) return true;

		// Batched proxy publication may run after callers observe the new map.
		RefreshEffectiveProperties(MapChanged);
#if DURIN_WITH_EDITOR
		if (bFromMaterialGraph) MaterialReload::Track(shared_from_this());
#endif
		Owner->UpdateMaterialStructure(Context);
		return true;
	}

	auto FMaterial::GetResourceStatus() const -> FMaterialResourceStatus
	{
		CheckGameThread();
#if DURIN_WITH_EDITOR
		if (HasPendingPreparation()) return {EMaterialResourceState::Preparing};
#endif
		if (Failure != EMaterialResourceFailure::None) return {EMaterialResourceState::Failed, Failure};
		if (!ShaderMap) return {};
#if DURIN_WITH_EDITOR
		if (!bForCooking && !GetAssetRuntimeConfiguration().RequiresCookedPayload()
			&& !MaterialReload::AreCurrent(ShaderMap->Target, ShaderMap->Dependencies)) return {};
#endif
		return {EMaterialResourceState::Ready};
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

	auto FMaterial::GetShaderMapId() const -> FMaterialShaderMapId
	{
		CheckGameThread();
#if DURIN_WITH_EDITOR
		if (!GetAssetRuntimeConfiguration().RequiresCookedPayload())
		{
			const auto* Owner = GetMaterialInterface();
			if (!IsValid(Owner)) return {};
			FMaterialCompilerEnvironment Environment;
			FMaterialShaderMapLayoutPtr Selection;
			return BuildMaterialShaderMapId(Environment, *Owner, Configuration, Selection).value_or(FMaterialShaderMapId{});
		}
#endif
		return ShaderMap ? ShaderMap->ShaderMapId : FMaterialShaderMapId{};
	}

	auto FMaterial::BeginCacheShaders(EMaterialShaderPrecompileMode Mode, FObjectCacheContext* Context) -> bool
	{
		if (Mode == EMaterialShaderPrecompileMode::None) return true;
		if (GIsGameThreadIdInitialized) CheckGameThread();
		auto* Owner = GetMaterialInterface();
		if (!IsValid(Owner) || Owner->IsDynamicInstance()) return false;
		const auto FailPreparation = [&](EMaterialResourceFailure Reason, std::string Message) {
#if DURIN_WITH_EDITOR
			CancelCompilation();
#endif
			Diagnostics = {{.Message = std::move(Message)}};
			RetireProgram(Reason, Context);
			return false;
		};
		if (Configuration.FeatureLevel > DMaterialInterface::GetRenderingConfiguration().FeatureLevel)
			return FailPreparation(EMaterialResourceFailure::UnsupportedConfiguration, "Material feature level exceeds RHI capability.");
#if DURIN_WITH_EDITOR
		if (!GetAssetRuntimeConfiguration().RequiresCookedPayload())
			return PrepareAuthoredShaders(*Owner, Mode, Context);
#endif
		if (ShaderMap) return true;
		if (!Owner->CookedProgramData.HasData()) return FailPreparation(EMaterialResourceFailure::MissingPayload, "Cooked material programs are unavailable.");
		auto Read = Owner->CookedProgramData.AcquireRead();
		if (!Read) return FailPreparation(EMaterialResourceFailure::PayloadRead, Read.error().Message);
		auto Program = FMaterialCookedMapCodec::Open(Read->GetBytes(), GetAssetRuntimeConfiguration().GetCookTargetPlatform());
		if (!Program) return FailPreparation(EMaterialResourceFailure::InvalidPayload, std::move(Program.error()));
		auto Decoded = Program->Decode(Configuration.FeatureLevel, Configuration.Quality);
		if (!Decoded) return FailPreparation(EMaterialResourceFailure::InvalidPayload, std::move(Decoded.error()));
		const auto& Map = *Decoded->Map;
		const auto& Collections = Decoded->Collections;
		const auto& Output = Map.GetCompilationOutput();
		FResolvedMaterialProperties Resolved;
		if (!ResolveMaterialProperties(*Owner, Resolved)) return FailPreparation(EMaterialResourceFailure::IncompatibleAsset, "Missing cooked material owner.");
		const auto* Root = Cast<DMaterial>(Resolved.Root.ResolveObjectPtr());
		if (!Root || Root->GetDomain() != Output.Domain || Output.StaticProperties != CanonicalizeMaterialShaderProperties(Resolved.Properties))
			return FailPreparation(EMaterialResourceFailure::IncompatibleAsset, "Cooked material properties do not match the asset.");
		for (const auto& Collection : Collections)
		{
			FSoftObjectPath Path;
			auto* Asset = FSoftObjectPath::TryCreate(Collection.AssetPath, Path) ? LoadObject<DMaterialParameterCollection>(Path) : nullptr;
			if (!Asset || Asset->GetCollectionId() != Collection.CollectionId)
				return FailPreparation(EMaterialResourceFailure::MissingCollection, "Missing cooked material parameter collection.");
			if (std::ranges::none_of(Owner->CookedCollections, [Asset](const auto& Item) { return Item.Get() == Asset; }))
				Owner->CookedCollections.emplace_back(Asset);
		}
		Diagnostics.clear();
		return SetGameThreadShaderMap(Owner, Decoded->Map, Map.Target, Map.RequiredEntries,
			Collections, false, Context);
	}

	auto DMaterialInterface::GetGameThreadShaderMap(ERHIFeatureLevel Level, EMaterialQualityLevel Quality) const -> std::shared_ptr<const FMaterialShaderMap>
	{
		const auto* Resource = GetMaterialResource(Level, Quality);
		return Resource ? Resource->ShaderMap : nullptr;
	}

	auto DMaterialInterface::GetMaterialResource(ERHIFeatureLevel Level, EMaterialQualityLevel Quality) const -> const FMaterialResource*
	{
		return FindMaterialResource({Level, Quality, GetMaterialShaderBackend()}).get();
	}

	auto FMaterialPSOPrecacheParams::FromMaterial(const DMaterialInterface& Owner, ERHIFeatureLevel Level, EMaterialQualityLevel Quality)
		-> std::optional<FMaterialPSOPrecacheParams>
	{
		CheckGameThread();
		FMaterialPSOPrecacheParams Params;
		auto Resource = Owner.FindMaterialResource({Level, Quality, GetMaterialShaderBackend()});
		if (!Resource || !Resource->GetGameThreadShaderMap()) return {};
		Params.Material = std::move(Resource);
		Params.FeatureLevel = Level;
		return Params;
	}

	auto DMaterialInterface::FindMaterialResource(const FMaterialCompilationConfiguration& Key) const
		-> std::shared_ptr<FMaterialResource>
	{
		if (!IsSupportedMaterialFeatureLevel(Key.FeatureLevel) || !IsSupportedMaterialQualityLevel(Key.Quality)) return {};
		const DMaterialInterface* DrawingOwner = nullptr;
		const auto* Source = ResolveShaderResourceOwner(&DrawingOwner);
		if (!Source)
		{
			// A broken chain can expose its local failure, never a detached preview map.
			const auto Local = GetCompilationResource(Key, false);
			return Local && Local->Failure != EMaterialResourceFailure::None ? Local : nullptr;
		}
		const auto Program = Source->GetCompilationResource(Key, false);
		// Pending work and failure diagnostics belong to the shader permutation.
		if (Source == DrawingOwner || !Program || !Program->ShaderMap) return Program;
		const auto Resource = DrawingOwner->GetCompilationResource(Key, false);
		return Resource && Resource->ShaderMap == Program->ShaderMap ? Resource : nullptr;
	}
	auto DMaterialInterface::GetMaterialRenderParameters(ERHIFeatureLevel Level, EMaterialQualityLevel Quality) const -> FMaterialUniformInputs
	{
		const auto* Resource = GetMaterialResource(Level, Quality);
		return Resource ? BuildMaterialRenderParameters(*Resource) : FMaterialUniformInputs{};
	}

	auto DMaterialInterface::GetMaterialResourceStatus(ERHIFeatureLevel Level, EMaterialQualityLevel Quality) const -> FMaterialResourceStatus
	{
		if (!IsSupportedMaterialFeatureLevel(Level) || !IsSupportedMaterialQualityLevel(Quality))
			return {EMaterialResourceState::Failed, EMaterialResourceFailure::UnsupportedConfiguration};
		const auto* Resource = GetMaterialResource(Level, Quality);
		return Resource ? Resource->GetResourceStatus() : FMaterialResourceStatus{};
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

	auto DMaterialInterface::GetRenderProxy(ERHIFeatureLevel Level, EMaterialQualityLevel Quality) const -> FMaterialRenderProxy*
	{
		CheckGameThread();
		if (!IsSupportedMaterialFeatureLevel(Level) || !IsSupportedMaterialQualityLevel(Quality)) return {};
		return AcquireRenderProxy(FMaterialCompilationConfiguration{Level, Quality});
	}

	auto DMaterialInterface::GetRenderProxyForScene(const FSceneInterface& Scene) -> FMaterialRenderProxy*
	{
		CheckGameThread();
		const auto Level = Scene.GetFeatureLevel();
		const auto Quality = Scene.GetMaterialQuality();
		if (!IsSupportedMaterialFeatureLevel(Level) || !IsSupportedMaterialQualityLevel(Quality)) return {};
		// Detached proxy snapshots create no demand. Bind the exact scene permutation
		// here, before acquiring the proxy, since a resident hit can publish inline.
		auto* Source = ResolveShaderResourceOwner();
#if DURIN_WITH_EDITOR
		if (Source && Source->HasUnsubmittedEdits()) Source = nullptr;
#endif
		if (Source && !Source->IsPendingKill())
		{
			const auto Resource = Source->GetCompilationResource(Level, Quality, true);
			if (Resource->GetResourceStatus().State == EMaterialResourceState::Unrequested)
				Resource->BeginCacheShaders(EMaterialShaderPrecompileMode::Default);
		}
		return AcquireRenderProxy(FMaterialCompilationConfiguration{Level, Quality});
	}

	auto DMaterialInterface::AcquireRenderProxy(std::optional<FMaterialCompilationConfiguration> Pinned) const
		-> FMaterialRenderProxy*
	{
		if (IsTemplateObject() || HasAnyInternalFlags(EObjectInternalFlags::BeginDestroyed)) return {};
		if (Pinned) Pinned->Backend = GetMaterialShaderBackend();
		auto& Entry = RenderProxies[Pinned];
		if (!Entry.Proxy)
			Entry.Proxy = Pinned ? FMaterialRenderProxy::Create(Pinned->FeatureLevel) : FMaterialRenderProxy::Create();
		if (IsRenderingThreadRunning())
		{
			const auto Key = Pinned ? *Pinned : GetRenderingConfiguration();
			if (Entry.Published != Key) InitializeProxy(Entry, Key);
		}
		return Entry.Proxy.get();
	}

	auto FMaterial::GetRenderingThreadShaderMap() const -> const std::shared_ptr<const FMaterialShaderMap>&
	{
		check(!IsInGameThread());
		return RenderingThreadShaderMap;
	}

	auto FMaterial::IsRenderingThreadShaderMapComplete() const -> bool
	{
		check(!IsInGameThread());
		return bRenderingThreadShaderMapIsComplete;
	}

	static auto UsesGameThreadMaterialState() -> bool
	{
		if (IsInGameThread()) return true;
		check(IsInRenderingThread() || IsInWorkerThread());
		return false;
	}

	auto FMaterial::GetShaderMapToUse() const -> const FMaterialShaderMap*
	{
		return UsesGameThreadMaterialState() ? ShaderMap.get() : RenderingThreadShaderMap.get();
	}

	auto FMaterial::TryGetShaders(const FMaterialShaderTypes& Types, const FVertexFactoryType* Factory,
		FMaterialShaders& Out) const -> bool
	{
		if (const auto* Map = GetShaderMapToUse()) return Map->TryGetShaders(Types, Factory, Out);
		Out = {};
		return false;
	}

	auto FMaterial::GetEffectiveProperties() const -> const FMaterialStaticProperties&
	{
		return UsesGameThreadMaterialState() ? EffectiveProperties : RenderingThreadProperties;
	}

	auto FMaterial::SetRenderingThreadShaderMap(std::shared_ptr<const FMaterialShaderMap> Map,
		const FMaterialStaticProperties& Properties, bool Preparing) -> void
	{
		CheckRenderingThread();
		RenderingThreadProperties = Properties;
		bRenderingThreadPreparing = Preparing;
		if (RenderingThreadShaderMap == Map) return;
		RenderingThreadShaderMap = std::move(Map);
		bRenderingThreadShaderMapIsComplete = RenderingThreadShaderMap
			&& RenderingThreadShaderMap->IsComplete(RenderingThreadShaderMap->RequiredEntries);
	}

#if DURIN_WITH_EDITOR
	auto FMaterial::PublishShaderMap() -> void
	{
		EnqueueRenderCommand("PublishMaterialShaderMap", [Material = shared_from_this(), Map = ShaderMap,
			Properties = EffectiveProperties, Preparing = HasPendingPreparation()](FRHICommandListImmediate&) mutable {
			Material->SetRenderingThreadShaderMap(std::move(Map), Properties, Preparing);
		});
	}
#endif
	auto FMaterial::DeferredDelete(FMaterial* Material) -> void
	{
		// The last reference can belong to a proxy, a queued update or a game-thread owner.
		if (IsRenderingThreadRunning() && !IsInRenderingThread())
			EnqueueRenderCommandDeferred("DeleteMaterial", [Owned = std::unique_ptr<FMaterial>(Material)](FRHICommandListImmediate&) mutable { Owned.reset(); });
		else
			delete Material;
	}

	auto FMaterial::RefreshEffectiveProperties(bool MapChanged) -> void
	{
		const auto* Owner = GetMaterialInterface();
		if (Owner)
		{
			const auto& Authored = Owner->GetStaticProperties();
			const auto Compiled = CanonicalizeMaterialShaderProperties(Authored);
			// Edits for another permutation must not change an installed map's state.
			if (!ShaderMap || ShaderMap->GetCompilationOutput().StaticProperties == Compiled)
			{
				MapChanged |= EffectiveProperties.bIsSky != Authored.bIsSky || EffectiveProperties.DepthWritePolicy != Authored.DepthWritePolicy;
				if (!ShaderMap) EffectiveProperties = Compiled;
				EffectiveProperties.bIsSky = Authored.bIsSky;
				EffectiveProperties.DepthWritePolicy = Authored.DepthWritePolicy;
			}
		}
		if (MapChanged) ReleasePSOPrecacheData();
	}

	void DMaterialInterface::CollectMaterialResources(FMaterialUpdateContext& Updates) const
	{
		if (HasAnyInternalFlags(EObjectInternalFlags::BeginDestroyed)) return;
		const auto* Source = OverridesPipelineState() ? ResolveShaderResourceOwner() : nullptr;
		if (Source && Source != this)
		{
			for (const auto& Program : Source->MaterialResources)
				if (Program->ShaderMap) GetCompilationResource(Program->Configuration, true);
		}
		const auto Backend = IsRenderingThreadRunning() ? std::optional(GetMaterialShaderBackend()) : std::nullopt;
		for (const auto& Resource : MaterialResources)
		{
			bool MapChanged = false;
			if (Source && Source != this)
			{
				const auto Program = Source->GetCompilationResource(Resource->Configuration, false);
				if (!Program || !Program->ShaderMap)
				{
					Resource->ClearAcceptedProgram();
				}
				else
				{
					if (Resource->ShaderMap != Program->ShaderMap)
					{
						MapChanged = true;
						Resource->EffectiveProperties = Program->ShaderMap->GetCompilationOutput().StaticProperties;
					}
					Resource->ShaderMap = Program->ShaderMap;
					Resource->CollectionBindings = Program->CollectionBindings;
					Resource->Failure = EMaterialResourceFailure::None;
					Resource->Diagnostics.clear();
				}
			}
			if (Resource->ShaderMap && !Resource->ShaderMap->HasCompatibleParameters(*this))
			{
				Resource->ClearAcceptedProgram();
				Resource->Failure = EMaterialResourceFailure::IncompatibleAsset;
				Resource->Diagnostics = {{.Message = "Material parameters no longer match the compiled shader map."}};
			}
			Resource->RefreshEffectiveProperties(MapChanged);
			if (Backend == Resource->Configuration.Backend) Updates.AddResource(Resource);
		}
		CollectRenderProxies(Updates);
	}

	auto DMaterialInterface::ReleaseCompilationResources() -> void
	{
#if DURIN_WITH_EDITOR
		CancelResourceCompilation();
#endif
		for (const auto& Resource : MaterialResources)
		{
#if DURIN_WITH_EDITOR
			MaterialReload::Forget(*Resource);
#endif
			// A retained proxy still owns the render-thread installation after asset detachment.
			Resource->ClearAcceptedProgram();
			Resource->Diagnostics.clear();
			Resource->Material.Reset();
		}
		MaterialResources.clear();
	}

#if DURIN_WITH_EDITOR
	auto DMaterialInterface::GetActiveRenderConfigurations() const -> std::vector<FMaterialCompilationConfiguration>
	{
		std::vector<FMaterialCompilationConfiguration> Result;
		if (ResolveShaderResourceOwner() != this) return Result;
		const auto Active = GetRenderingConfiguration();
		// An instance can bind a parent's program without acquiring a proxy on the parent.
		FObjectCacheContext Objects;
		for (auto* Owner : Objects.GetMaterialsAffectedByMaterial(this))
		{
			if (Owner->RenderProxies.empty() || Owner->ResolveShaderResourceOwner() != this) continue;
			for (const auto& [Pinned, Entry] : Owner->RenderProxies)
			{
				if (!Entry.Proxy->ActiveBindings.load(std::memory_order_relaxed)) continue;
				const auto Key = Pinned.value_or(Active);
				if (Key.Backend == Active.Backend && !std::ranges::contains(Result, Key)) Result.push_back(Key);
			}
		}
		return Result;
	}

	auto DMaterialInterface::ReloadResourceShaders(const std::shared_ptr<FMaterial>& Resource,
		EMaterialShaderReloadScope Scope, FObjectCacheContext& Objects) -> void
	{
		if (IsTemplateObject() || GetAssetRuntimeConfiguration().RequiresCookedPayload()) return;
		if (Scope == EMaterialShaderReloadScope::Changed)
		{
			if (!Resource->HasPendingPreparation()
				&& !std::ranges::contains(GetActiveRenderConfigurations(), Resource->Configuration)) return;
		}
		Resource->BeginCacheShaders(EMaterialShaderPrecompileMode::Background, &Objects);
	}

	auto DMaterialInterface::CancelResourceCompilation() -> void
	{
		for (const auto& Resource : MaterialResources)
			Resource->CancelCompilation();
		Private::GetMaterialEditCompileQueue().Remove(FWeakObjectPtr(this));
		CompilationState.EditCompileDeadline.reset();
	}
#endif

}
