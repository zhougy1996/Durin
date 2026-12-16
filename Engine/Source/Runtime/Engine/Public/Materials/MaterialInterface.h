#pragma once

#include "CoreMinimal.h"
#include "DObject/CookLifecycle.h"

#include "DObject/Object.h"
#include "DObject/ObjectKey.h"
#include "DObject/WeakObjectPtr.h"
#include "Hash/XxHash.h"
#include "Asset/BulkData.h"
#include "EngineAPI.h"
#include "Materials/MaterialParameterValues.h"
#include "Materials/MaterialTypes.h"
#include "Asset/AssetBuildTaskContext.h"
#include "Materials/MaterialCompileLifecycle.h"
#include "Materials/MaterialProgramTypes.h"
#include "Materials/MaterialFunctionInterface.h"
#include "Materials/MaterialFunctionTypes.h"
#include "Delegates/Delegate.h"
#include "RHIFeatureLevel.h"
#include "RHIGlobals.h"

#include "MaterialInterface.gen.h"

namespace Durin
{
	struct FCookedPlatformData;
	class DMaterial;
	class DMaterialParameterCollection;
	class FMaterialShaderMap;
	namespace MIR { struct FCompilerInput; struct FGraphSnapshot; }
	struct FMaterialCompilerEnvironment;
	struct FShaderTargetIdentity;
	struct FMaterialCachedExpressionData;
	struct FMaterialGraphCapture;
	class FMaterialPSOPrecacheRequestID;
	struct FMaterialPSOPrecacheWork;
	struct FPSOPrecacheParams;
	struct FPSOPrecacheVertexFactoryData;
	enum class EPSOPrecachePriority : uint8;
	struct FMaterialShaderMapLayout;
	class IRendererModule;
	class FObjectCacheContext;
	class FMaterialUpdateContext;
	template<typename T> class TObjectCacheIterator;
	// Owning-thread invalidation of parameter definitions, values, ancestry or reachability.
	DECLARE_MULTICAST_DELEGATE(FMaterialParameterChangedEvent)

	class DMaterialInstance;
	class DAssetImportData;
	class DTexture;
	inline constexpr uint32 MaterialMaximumParentDepth = 64;

	// Immutable editing query; an unsuccessful analysis is distinct from an empty graph.
	// Contains identities only and does not retain material or function objects.
	struct FMaterialParameterReachability
	{
		FMaterialProgramValidationResult Validation;
		std::unordered_set<FName> ParameterNames;
	};

	// GameThread resolution reports source owners without retaining their lifetimes.
	struct FResolvedMaterialProperties
	{
		FObjectKey Root;
		FMaterialStaticProperties Properties;
		FMaterialStaticProperties ShaderProperties;
		// Blend, shading, cutoff, culling, depth, in that order.
		std::array<FObjectKey, 5> Sources{};
	};

	[[nodiscard]] ENGINE_API auto ResolveMaterialProperties(const DMaterialInterface& Material,
		FResolvedMaterialProperties& OutProperties) -> std::expected<void, std::string>;

	enum class EMaterialLoadedQueryOperation : uint8
	{
		None,
		DirectChildren,
		Dependents,
	};

	struct FMaterialLoadedQueryDiagnostics
	{
		EMaterialLoadedQueryOperation LastOperation = EMaterialLoadedQueryOperation::None;
		uint64 QueryCount = 0;
		uint64 SnapshotCount = 0;
		uint64 ParentTableBuildCount = 0;
		uint64 ScannedObjectCount = 0;
		uint64 ScannedMaterialCount = 0;
		uint64 LastResultCount = 0;
	};

	// Current loaded authored family only. Dynamic instances are deliberately
	// excluded, and the query never loads a package.
	struct FLoadedMaterialFamilyStatistics
	{
		uint64 LoadedOwnerCount = 0;
		uint64 AcceptedOwnerCount = 0;
		uint64 DistinctProgramCount = 0;
		uint64 DistinctStaticConfigurationCount = 0;
		uint64 PendingOwnerCount = 0;
		uint64 FailedOwnerCount = 0;
	};

	ENGINE_API auto GetMaterialLoadedQueryDiagnostics()
		-> FMaterialLoadedQueryDiagnostics;
	ENGINE_API auto ResetMaterialLoadedQueryDiagnostics() -> void;
	ENGINE_API auto GetMaterialProgramStatistics(const DMaterialInterface& Material)
		-> FMaterialProgramStatistics;
	ENGINE_API auto GetLoadedMaterialFamilyStatistics(const DMaterialInterface& Material)
		-> FLoadedMaterialFamilyStatistics;

	struct FMaterialCompilationConfiguration
	{
		ERHIFeatureLevel FeatureLevel = ERHIFeatureLevel::SM5;
		EMaterialQualityLevel Quality = EMaterialQualityLevel::High;
		ERHIBackend Backend = ERHIBackend::Vulkan;
		auto operator<=>(const FMaterialCompilationConfiguration&) const = default;
	};

	// Game-thread configuration owner. Accepted data is stored once; proxy updates
	// never carry request ownership or scheduling state.
	struct FMaterial : std::enable_shared_from_this<FMaterial>
	{
		explicit FMaterial(FMaterialCompilationConfiguration InConfiguration) : Configuration(InConfiguration) {}
		virtual ~FMaterial() = default;
		virtual auto GetMaterialInterface() const -> DMaterialInterface* = 0;
		// Prepare this configuration on the game thread. Synchronous waits for installation.
		ENGINE_API auto BeginCacheShaders(EMaterialShaderPrecompileMode Mode = EMaterialShaderPrecompileMode::Default,
			FObjectCacheContext* Context = nullptr) -> bool;
		// Wait for work already submitted for this configuration on the game thread.
		ENGINE_API auto FinishCompilation() const -> void;
		ENGINE_API auto GetCompileStatus() const -> FMaterialCompileStatus;
		ENGINE_API auto CancelCompilation() -> void;
		// Computes this configuration's ID from authored dependencies. Returns an invalid ID if they cannot be resolved.
		ENGINE_API auto GetShaderMapId() const -> FMaterialShaderMapId;
		// Game-thread identity of the base material shared by this instance chain.
		virtual auto GetMaterialId() const -> FGuid = 0;
		ENGINE_API auto GetGameThreadCompilingShaderMapId() const -> uint64;
		const FMaterialCompilationConfiguration Configuration;
		auto GetGameThreadShaderMap() const -> const std::shared_ptr<const FMaterialShaderMap>& { return ShaderMap; }
		// Render-thread state changes in command order, independently of the game-thread map.
		ENGINE_API auto GetRenderingThreadShaderMap() const -> const std::shared_ptr<const FMaterialShaderMap>&;
		ENGINE_API auto IsRenderingThreadShaderMapComplete() const -> bool;
		ENGINE_API auto SetRenderingThreadShaderMap(std::shared_ptr<const FMaterialShaderMap> Map,
			const FMaterialStaticProperties& Properties, bool Compiling, uint64 Revision) -> void;
		auto GetPSORevision() const -> uint64 { return PSORevision.load(); }
		auto IsPSORevisionInstalled() const -> bool { return RenderingThreadPSORevision == GetPSORevision(); }
		// Parallel draw tasks read the installed state until the render thread joins them.
		auto GetRenderingThreadProperties() const -> const FMaterialStaticProperties& { return RenderingThreadProperties; }
		auto IsCompiling_RenderThread() const -> bool { return bRenderingThreadCompiling; }
		// Each thread observes properties from its own map installation.
		ENGINE_API auto GetEffectiveProperties() const -> const FMaterialStaticProperties&;
		virtual auto GetBlendMode() const -> EMaterialBlendMode = 0;
		virtual auto GetShadingModel() const -> EMaterialShadingModel = 0;
		virtual auto IsTwoSided() const -> bool = 0;
		virtual auto GetDepthWritePolicy() const -> EMaterialDepthWritePolicy = 0;
		virtual auto IsSky() const -> bool = 0;
		auto GetCollectionBindings() const -> const FMaterialCollectionBindings& { return CollectionBindings; }
		// The association survives worker completion until delivery or cancellation.
		auto HasPendingPreparation() const -> bool { return GameThreadCompilingShaderMapId != 0; }
		// Borrowed until the next edit, request or result on the game thread.
		auto GetCompileDiagnostics() const -> std::span<const FMaterialProgramDiagnostic> { return Diagnostics; }

	private:
		FMaterialCollectionBindings CollectionBindings;
		bool bForCooking = false;
		uint64 GameThreadCompilingShaderMapId = 0;
		// Each consumer keeps its own input during compilation, then may retain it for graph reuse.
		std::shared_ptr<const FMaterialGraphCapture> GraphCapture;
		std::shared_ptr<const FMaterialShaderMapLayout> PendingShaderMapLayout;
		EMaterialCompileState Outcome = EMaterialCompileState::NeverRequested;
		FMaterialCompileCacheInfo CacheInfo;
		std::vector<FMaterialProgramDiagnostic> Diagnostics;
		uint64 RequestId = 0;
		// A resident map may defer resolving its expression locations until queried.
		std::optional<std::vector<MIR::FSource>> AcceptedExpressionSources{std::in_place};
		auto ClearAcceptedProgram() -> void
		{
			const bool HadProgram = bool(ShaderMap);
			ShaderMap.reset();
			CollectionBindings.reset();
			if (!HasPendingPreparation()) GraphCapture.reset();
			AcceptedExpressionSources.emplace();
			EffectiveProperties = {};
			if (HadProgram) ReleasePSOPrecacheData();
		}
		friend struct FMaterialResource;
		friend struct FMaterialProxyTestAccess;
		friend struct FMaterialPSOPrecacheParams;
		friend class FShaderCompilingManager;
		std::shared_ptr<const FMaterialShaderMap> ShaderMap;
		std::shared_ptr<const FMaterialShaderMap> RenderingThreadShaderMap;
		friend class FMaterialPSORequestManager;
		mutable std::vector<std::weak_ptr<FMaterialPSOPrecacheWork>> PrecachedPSORequests;
		ENGINE_API auto ReleasePSOPrecacheData() -> void;
		// Only the render-thread collector needs to wait for installation.
		std::atomic<uint64> PSORevision = 1;
		std::atomic<uint64> RenderingThreadPSORevision = 0;
		FMaterialStaticProperties RenderingThreadProperties;
		bool bRenderingThreadCompiling = false;
		bool bRenderingThreadShaderMapIsComplete = false;
		auto PublishShaderMap() -> void;
		static auto DeferredDelete(FMaterial* Material) -> void;
		friend class DMaterialInterface;
		friend class FMaterialUpdateContext;
		FMaterialStaticProperties EffectiveProperties;
		auto RefreshEffectiveProperties(bool MapChanged) -> void;
		ENGINE_API auto BeginRequest(DMaterialInterface& Owner) -> void;
		auto CacheAuthoredShaders(DMaterialInterface& Owner, FObjectCacheContext* Context) -> bool;
		ENGINE_API auto BeginCompileShaderMap(std::shared_ptr<const FMaterialGraphCapture> Capture,
			FMaterialCompilerEnvironment Environment, FObjectCacheContext* Context,
			std::shared_ptr<const FMaterialShaderMapLayout> Layout, FMaterialShaderMapId Id = {}) -> bool;
#if DURIN_WITH_EDITOR
		auto SetCompilingShaderMap(FMaterialShaderMap& Map, std::shared_ptr<const FMaterialGraphCapture> Capture,
			std::shared_ptr<const FMaterialShaderMapLayout> Layout) -> void;
		auto ApplyCompilationResult(DMaterialInterface* Owner, const FMaterialShaderMap& CompilingMap, FObjectCacheContext* Context) -> bool;
#endif
		auto RetireProgram(FObjectCacheContext* Context) -> void;
		auto SetGameThreadShaderMap(DMaterialInterface* Owner, std::shared_ptr<const FMaterialShaderMap> ShaderMap,
			const FShaderTargetIdentity& Target, const FMaterialShaderEntrySet& RequiredEntries, std::span<const FMaterialParameterCollectionLayout> Collections,
			bool bFromMaterialGraph, FObjectCacheContext* Context) -> bool;
		virtual auto CaptureGraph(const DMaterialInterface& Owner, FMaterialShaderMapId Id, FXxHash128 GraphKey,
			FMaterialCompilerEnvironment& Environment, std::shared_ptr<const FMaterialShaderMapLayout>& Selection,
			std::vector<FMaterialProgramDiagnostic>& Errors) const -> std::shared_ptr<const FMaterialGraphCapture> = 0;
	};

	// One weak owner per configuration. Resolve the base on demand so reparenting cannot leave a stale root.
	struct FMaterialResource final : FMaterial
	{
		// Cook resources use detached inputs and never publish to a render proxy.
		ENGINE_API explicit FMaterialResource(FMaterialCompilationConfiguration Key);
		FMaterialResource(FMaterialCompilationConfiguration Key, FObjectKey Owner) : FMaterial(Key) { Material.SetKey(Owner); }
		ENGINE_API auto GetMaterialInterface() const -> DMaterialInterface* override;
		ENGINE_API auto GetMaterial() const -> const DMaterial*;
		ENGINE_API auto GetMaterialInstance() const -> const DMaterialInstance*;
		ENGINE_API auto GetMaterialId() const -> FGuid override;
		auto GetBlendMode() const -> EMaterialBlendMode override { return GetEffectiveProperties().BlendMode; }
		auto GetShadingModel() const -> EMaterialShadingModel override { return GetEffectiveProperties().ShadingModel; }
		auto IsTwoSided() const -> bool override { return GetEffectiveProperties().bTwoSided; }
		auto GetDepthWritePolicy() const -> EMaterialDepthWritePolicy override { return GetEffectiveProperties().DepthWritePolicy; }
		auto IsSky() const -> bool override { return GetEffectiveProperties().bIsSky; }
	private:
		friend class DMaterialInterface;
		FWeakObjectPtr Material;
		auto CaptureGraph(const DMaterialInterface& Owner, FMaterialShaderMapId Id, FXxHash128 GraphKey,
			FMaterialCompilerEnvironment& Environment, std::shared_ptr<const FMaterialShaderMapLayout>& Selection,
			std::vector<FMaterialProgramDiagnostic>& Errors) const -> std::shared_ptr<const FMaterialGraphCapture> override;
	};

	struct FMaterialCompilationState
	{
		auto AdvanceAuthoredRevision() -> void
		{
			if (!++AuthoredRevision) ++AuthoredRevision;
		}

		uint64 AuthoredRevision = 1;
		uint64 SubmittedRevision = 1;
		uint64 NextRequestId = 0;
		mutable std::vector<std::shared_ptr<FMaterialResource>> Resources;
		FMaterialStaticProperties LastObservedShaderProperties;
		std::optional<std::chrono::steady_clock::time_point> EditCompileDeadline;
	};

	DCLASS()
	class DMaterialInterfaceEditorOnlyData : public DObject
	{
		GENERATED_BODY()
	public:
		explicit DMaterialInterfaceEditorOnlyData(const FObjectInitializer& Initializer) : Super(Initializer) {}
		auto IsEditorOnly() const -> bool override { return true; }
	};

	// Defines the shared parameter-resolution and render-update contract for materials.
	DCLASS(Abstract)
	class DMaterialInterface : public DObject
	{
		GENERATED_BODY()
		friend class DMaterial;
		friend ENGINE_API auto NotifyMaterialFunctionChanged(const DMaterialFunctionInterface& Function, bool bRefreshCalls) -> void;
		friend ENGINE_API auto NotifyMaterialParameterCollectionChanged(
			DMaterialParameterCollection& Collection, bool bSchemaChanged) -> void;
	public:
		ENGINE_API explicit DMaterialInterface(const FObjectInitializer& ObjectInitializer);
		ENGINE_API ~DMaterialInterface() override;
		ENGINE_API auto PostInitProperties() -> void override;
		virtual auto IsDynamicInstance() const -> bool { return false; }
#if DURIN_WITH_EDITORONLY_DATA
		ENGINE_API auto GetAssetRegistryTags(FAssetRegistryTagsContext Context) const -> void override;
		virtual auto GetEditorOnlyData() -> DMaterialInterfaceEditorOnlyData* { return EditorOnlyData.Get(); }
		virtual auto GetEditorOnlyData() const -> const DMaterialInterfaceEditorOnlyData* { return EditorOnlyData.Get(); }
		auto GetAssetImportData() const -> DAssetImportData* { return AssetImportData.Get(); }
		// Changes only persisted editor metadata, without invalidating compiled material state.
		ENGINE_API auto SetAssetImportData(DAssetImportData& Data) -> bool;
#endif

		ENGINE_API virtual auto GetParameterDefinitions() const -> std::span<const FMaterialParameterDefinition>;
		ENGINE_API auto FindParameterDefinition(const FGuid& Id) const -> const FMaterialParameterDefinition*;
		ENGINE_API auto FindParameterDefinition(FName Name) const -> const FMaterialParameterDefinition*;
		ENGINE_API auto FindParameterDefinitionByInfo(const FMaterialParameterInfo& Info) const -> const FMaterialParameterDefinition*;
		ENGINE_API virtual auto ResolveParameterValueByInfo(const FMaterialParameterInfo& Info, FResolvedMaterialParameter& OutParameter) const -> bool;
		// GameThread only. Share one result across a batch. Authored queries follow the
		// current graph, including transitive function revisions, independently of compilation.
		// Dynamic instances query the accepted program. Failed analyses are not cached.
		ENGINE_API auto GetParameterReachability() const -> std::shared_ptr<const FMaterialParameterReachability>;

		ENGINE_API auto GetScalarParameterValue(FName Name, float& OutValue) const -> bool;
		ENGINE_API auto GetVector2ParameterValue(FName Name, FVector2& OutValue) const -> bool;
		ENGINE_API auto GetVectorParameterValue(FName Name, FVector3& OutValue) const -> bool;
		ENGINE_API auto GetTextureParameterValue(FName Name, DTexture*& OutValue) const -> bool;
		ENGINE_API virtual auto GetParent() const -> DMaterialInterface*;
		ENGINE_API virtual auto GetStaticProperties() const -> const FMaterialStaticProperties&;
		// Returns the accepted program without initiating loading or compilation.
		ENGINE_API virtual auto GetGameThreadShaderMap() const
			-> std::shared_ptr<const FMaterialShaderMap>;
		// Nonblocking GameThread queries. Completeness covers the current material
		// program, independently of texture residency and component PSOs.
		ENGINE_API virtual auto IsCompiling() const -> bool;
		ENGINE_API virtual auto IsComplete() const -> bool;
		// Asset completion covers all requested configurations; installed validity is independent.
		auto IsCompilationFinished() const -> bool { return !IsCompiling(); }
		ENGINE_API auto HasValidGameThreadShaderMap() const -> bool;
		// Background preparation publishes through the existing compiler manager.
		// Synchronous also installs the program before returning; None starts no work.
		ENGINE_API auto CacheResourceShadersForRendering(
			EMaterialShaderPrecompileMode PrecompileMode = EMaterialShaderPrecompileMode::Default) -> void;
		// Effective textures of the accepted program; replaces OutTextures.
		ENGINE_API virtual auto GetUsedTextures(std::vector<DTexture*>& OutTextures) const -> void;
		// Returns the local configuration resource for status, completion and cancellation.
		// Unsupported preview configurations return an empty handle.
		ENGINE_API auto RequestPreviewProgramCompile(
			EMaterialQualityLevel Quality, ERHIFeatureLevel FeatureLevel) -> std::shared_ptr<FMaterialResource>;
		ENGINE_API auto GetAcceptedExpressionSources() const -> std::span<const MIR::FSource>;

		auto GetMaterialCompileDiagnostics() const
			-> std::span<const FMaterialProgramDiagnostic>
		{
			const auto& Config = GetRenderingConfiguration();
			return GetMaterialCompileDiagnostics(Config.FeatureLevel, Config.Quality);
		}
		// Local edit compilation uses the default configuration. Preview handles have their own lifetime.
		ENGINE_API auto CancelEditCompilation() -> void;
		ENGINE_API auto GetMaterialCompileStatus() const -> FMaterialCompileStatus;
		ENGINE_API auto GetMaterialCompileDebugInfo() const -> FMaterialCompileDebugInfo;
		ENGINE_API auto GetMaterialCompileDebugInfo(ERHIFeatureLevel FeatureLevel,
			EMaterialQualityLevel Quality = GetMaterialQualityLevel()) const -> FMaterialCompileDebugInfo;
		ENGINE_API auto GetMaterialContentRevision() const -> uint64;

		ENGINE_API auto SerializeCooked(FArchive& Ar) -> void override;
		ENGINE_API auto OnCookEvent(ECookEvent Event, FObjectCookContext& Context) const -> void override;
		ENGINE_API auto BeginCacheForCookedPlatformData(const ITargetPlatform* TargetPlatform) -> void override;

		// Tests the canonical Parent chain without relying on reverse registration state.
		ENGINE_API auto IsDependent(const DMaterialInterface* TestDependency) const -> bool;
		ENGINE_API auto PrecachePSOs(ERHIFeatureLevel FeatureLevel,
			std::span<const FPSOPrecacheVertexFactoryData> VertexFactoryDataList, const FPSOPrecacheParams& PrecacheParams,
			EPSOPrecachePriority Priority, std::vector<FMaterialPSOPrecacheRequestID>& OutMaterialPSORequestIDs) -> std::expected<void, std::string>;
		// The static permutation owner can have scheduled edits before it has a resource.
		// The optional drawing owner can differ when only pipeline state changes.
		ENGINE_API auto ResolveShaderResourceOwner(const DMaterialInterface** DrawingOwner = nullptr) const -> const DMaterialInterface*;
		ENGINE_API auto ResolveShaderResourceOwner() -> DMaterialInterface*;
		// Borrowed GameThread resource; querying never prepares or creates a configuration.
		ENGINE_API auto GetMaterialResource() const -> const FMaterialResource*;
		ENGINE_API auto GetMaterialResource(ERHIFeatureLevel Level,
			EMaterialQualityLevel Quality = GetMaterialQualityLevel()) const -> const FMaterialResource*;
		ENGINE_API auto GetMaterialRenderParameters() const -> FMaterialInstanceParameterSet;
		ENGINE_API auto GetMaterialRenderParameters(ERHIFeatureLevel Level,
			EMaterialQualityLevel Quality = GetMaterialQualityLevel()) const -> FMaterialInstanceParameterSet;
		ENGINE_API auto GetGameThreadShaderMap(ERHIFeatureLevel FeatureLevel,
			EMaterialQualityLevel Quality = GetMaterialQualityLevel()) const -> std::shared_ptr<const FMaterialShaderMap>;
		ENGINE_API auto CacheResourceShadersForRendering(ERHIFeatureLevel FeatureLevel,
			EMaterialShaderPrecompileMode PrecompileMode = EMaterialShaderPrecompileMode::Default) -> void;
		ENGINE_API auto CacheResourceShadersForRendering(ERHIFeatureLevel FeatureLevel,
			EMaterialQualityLevel Quality, EMaterialShaderPrecompileMode Mode = EMaterialShaderPrecompileMode::Default) -> void;
		ENGINE_API auto GetMaterialCompileStatus(ERHIFeatureLevel FeatureLevel,
			EMaterialQualityLevel Quality = GetMaterialQualityLevel()) const -> FMaterialCompileStatus;
		ENGINE_API auto GetMaterialCompileDiagnostics(ERHIFeatureLevel FeatureLevel,
			EMaterialQualityLevel Quality = GetMaterialQualityLevel()) const -> std::span<const FMaterialProgramDiagnostic>;
		ENGINE_API auto GetRenderProxy(ERHIFeatureLevel FeatureLevel,
			EMaterialQualityLevel Quality = GetMaterialQualityLevel()) const -> FMaterialRenderProxyRef;
		ENGINE_API auto PrecachePSOs(IRendererModule& Renderer, ERHIFeatureLevel FeatureLevel,
			std::span<const FPSOPrecacheVertexFactoryData> VertexFactoryDataList, const FPSOPrecacheParams& PrecacheParams,
			EPSOPrecachePriority Priority, std::vector<FMaterialPSOPrecacheRequestID>& OutMaterialPSORequestIDs,
			EMaterialQualityLevel Quality = GetMaterialQualityLevel()) -> std::expected<void, std::string>;
		ENGINE_API auto GetRenderProxy() const
			-> FMaterialRenderProxyRef;
		// Refreshes native texture bindings after a referenced texture package was
		// atomically replaced. Authored material state and dirty flags are unchanged.
		ENGINE_API auto RefreshReloadedAssetBindings() -> void;
		// Includes inherited changes; callbacks should invalidate snapshots, not edit owners.
		auto GetParameterChanges() -> FMaterialParameterChangedEvent& { return ParameterChanges; }
		// GameThread observation revision for prepared previews, including inherited
		// changes. This is not a shader identity or a compilation request lifetime.
		auto GetRenderChangeCount() const -> uint64 { return RenderChangeCount; }
		ENGINE_API auto BeginDestroy() -> void override;
		ENGINE_API auto PostEditChangeProperty(const FPropertyChangedEvent& Event) -> void override;

	protected:
#if DURIN_WITH_EDITORONLY_DATA
		virtual auto GetEditorOnlyDataClass() const -> DClass* = 0;
#endif
		ENGINE_API auto PostEditChangePropertyWithContext(const FPropertyChangedEvent& Event, FObjectCacheContext& Context) -> void;
		// Only shader-affecting overrides require a local shader permutation and Cook payload.
		auto OwnsShaderPermutation() const -> bool;
		auto OverridesPipelineState() const -> bool;
		FBulkData CookedProgramData;
		// Invalidates authored dependencies before requesting detached replacements.
		ENGINE_API auto InvalidateMaterialCompilation(bool bIncludeSelf = true,
			bool bOnlyIfShaderChanged = false, FObjectCacheContext* Context = nullptr) -> void;
		FMaterialCompilationState CompilationState;

		ENGINE_API auto PublishMaterialRenderProxyState(EMaterialRenderDirtyFlags Flags = EMaterialRenderDirtyFlags::AllRenderState, std::span<const FMaterialParameterInfo> ChangedParameters = {}) -> void;
		ENGINE_API auto NotifyParameterChanges() -> void;
		// Optional parameter notifications run only after every affected owner's
		// render state has been updated.
		ENGINE_API auto MarkRenderDataDirty(EMaterialRenderDirtyFlags DirtyFlags,
			bool bNotifyParameterChanges = false, FObjectCacheContext* Context = nullptr, std::span<const FMaterialParameterInfo> ChangedParameters = {}) -> void;

	private:
		auto BuildMaterialRenderParameters(const FMaterialResource& Resource) const -> FMaterialInstanceParameterSet;
		auto PublishCompilationResources(EMaterialRenderDirtyFlags Flags = EMaterialRenderDirtyFlags::AllRenderState, std::span<const FMaterialParameterInfo> ChangedParameters = {}, FMaterialUpdateContext* Updates = nullptr) const -> void;
		auto ReleaseCompilationResources() -> void;
#if DURIN_WITH_EDITOR
		auto BeginMaterialCookPreparation(FCookedPlatformData& Preparation) -> void;
#endif
		auto CancelResourceCompilation() -> void;
		auto ReloadResourceShaders(const std::shared_ptr<FMaterial>& Resource, EMaterialShaderReloadScope Scope, FObjectCacheContext& Objects) -> void;
		friend class FMaterialUpdateContext;
		friend class FShaderCompilingManager;
		friend ENGINE_API auto HasPendingMaterialCompilation(const DMaterialInterface&) -> bool;
		ENGINE_API static auto GetRenderingConfiguration() -> FMaterialCompilationConfiguration;
		auto GetDefaultCompilationResource(bool Create = false) const -> std::shared_ptr<FMaterialResource>
		{ return GetCompilationResource(GetRenderingConfiguration(), Create); }
		friend struct FMaterialProxyTestAccess;
		friend struct FMaterialPSOPrecacheParams;
		auto GetCompilationResource(const FMaterialCompilationConfiguration& Key, bool Create) const -> std::shared_ptr<FMaterialResource>;
		ENGINE_API auto GetCompilationResource(ERHIFeatureLevel Level, EMaterialQualityLevel Quality, bool Create = false) const -> std::shared_ptr<FMaterialResource>;
		friend struct FMaterial;
		friend struct FMaterialResource;
		auto BroadcastParameterChanges(const TObjectCacheIterator<DMaterialInterface>& Dependents) -> void;
		friend ENGINE_API auto RequestMaterialRecompile(DMaterialInterface& Material, FObjectCacheContext* Context) -> bool;
		auto ScheduleMaterialEdit(FObjectCacheContext* Context = nullptr) -> void;
		auto RescheduleMaterialEdit(FObjectCacheContext* Context) -> void;
		// Cooked materials have no editor expression graph to retain collection assets.
		DPROPERTY(Transient)
		std::vector<TObjectPtr<DMaterialParameterCollection>> CookedCollections;
#if DURIN_WITH_EDITORONLY_DATA
		DPROPERTY(EditorOnly, AlwaysSerialize)
		TObjectPtr<DMaterialInterfaceEditorOnlyData> EditorOnlyData;
		DPROPERTY(EditorOnly)
		TObjectPtr<DAssetImportData> AssetImportData;
#endif
		// Retires the failed owner's complete renderable generation and publishes ErrorMaterial.

		auto SubmitMaterialRenderProxyState(EMaterialRenderDirtyFlags Flags = EMaterialRenderDirtyFlags::AllRenderState, std::span<const FMaterialParameterInfo> ChangedParameters = {}, FMaterialUpdateContext* Updates = nullptr) const -> void;
		auto FindMaterialResource(const FMaterialCompilationConfiguration& Key) const -> std::shared_ptr<FMaterialResource>;
		auto SubmitMaterialProxyUpdates(FMaterialRenderProxy& Proxy, const std::shared_ptr<FMaterialResource>& Resource, EMaterialRenderDirtyFlags Flags, std::span<const FMaterialParameterInfo> ChangedParameters = {}, FMaterialUpdateContext* Updates = nullptr) const -> void;

		FMaterialParameterChangedEvent ParameterChanges;
		uint64 RenderChangeCount = 1;
		mutable std::shared_ptr<const FMaterialParameterReachability> ParameterReachability;
		mutable uint64 ParameterReachabilityProgramRevision = 0;
		mutable std::vector<FMaterialFunctionOwnerStamp> ParameterReachabilityFunctionOwners;
		mutable std::weak_ptr<const FMaterialShaderMap> ParameterReachabilityProgram;
		struct FConfiguredRenderProxy
		{
			FMaterialRenderProxyRef Proxy;
			bool bInitialized = false;
		};
		mutable std::map<FMaterialCompilationConfiguration, FConfiguredRenderProxy> ConfiguredRenderProxies;
		auto HasReferencedRenderProxy(const FMaterialCompilationConfiguration& Key) const -> bool;
		mutable FMaterialRenderProxyRef MaterialRenderProxy;
		mutable bool bMaterialProxyPublicationDirty = true;
		bool bAcceptingMaterialProxyPublications = true;

	};

	// Returns loaded material instances whose canonical Parent is exactly Parent.
	ENGINE_API auto GetLoadedDirectMaterialChildren(
		const DMaterialInterface* Parent
	) -> std::vector<FObjectKey>;

	// Returns loaded materials whose canonical Parent chain contains Dependency, including itself.
	ENGINE_API auto GetLoadedMaterialDependents(
		const DMaterialInterface* Dependency
	) -> std::vector<FObjectKey>;
}
