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
#include "PSOPrecacheMaterialOwner.h"
#include "RHIFeatureLevel.h"
#include "RHIGlobals.h"

#include "MaterialInterface.gen.h"

namespace Durin
{
	class DMaterialParameterCollection;
	class FMaterialShaderMap;
	namespace Private { struct FMaterialCompilationLifecycle; }
	namespace MIR { struct FCompilerInput; }
	struct FMaterialCompilerEnvironment;
	struct FMaterialCompileRequest;
	struct FMaterialCachedExpressionData;
	struct FMaterialCachedCompilerInput;
	struct FPSOPrecacheParams;
	struct FPSOPrecacheVertexFactoryData;
	enum class EPSOPrecachePriority : uint8;
	struct FResolvedMaterialShaders;
	class IRendererModule;
	class FObjectCacheContext;
	class FMaterialUpdateContext;
	struct FAssetCompileProcessParams;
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

	struct FMaterialCompilationInputStamp
	{
		uint64 ContentRevision = 0;
		uint64 ShaderRevision = 0;
		auto operator==(const FMaterialCompilationInputStamp&) const -> bool = default;
	};

	// Game-thread configuration owner. Accepted data is stored once; proxy updates
	// never carry request ownership or scheduling state.
	struct FMaterial : std::enable_shared_from_this<FMaterial>
	{
		explicit FMaterial(FMaterialCompilationConfiguration InConfiguration) : Configuration(InConfiguration) {}
		// Prepare this configuration on the game thread. Synchronous waits for installation.
		ENGINE_API auto BeginCacheShaders(EMaterialShaderPrecompileMode Mode = EMaterialShaderPrecompileMode::Default) -> void;
		// Wait for work already submitted for this configuration on the game thread.
		ENGINE_API auto FinishCompilation() const -> void;
		ENGINE_API auto GetCompileStatus() const -> FMaterialCompileStatus;
		ENGINE_API auto CancelCompilation() -> void;
		// Computes this configuration's ID from authored dependencies. Returns an invalid ID if they cannot be resolved.
		ENGINE_API auto BuildShaderMapId() const -> FMaterialShaderMapId;
		// Game-thread identity of the base material shared by this instance chain.
		ENGINE_API auto GetMaterialId() const -> FGuid;
		ENGINE_API auto GetGameThreadCompilingShaderMapId() const -> uint64;
		const FMaterialCompilationConfiguration Configuration;
		FWeakObjectPtr Material;
		FMaterialCollectionBindings CollectionBindings;
#if DURIN_WITH_EDITORONLY_DATA
		mutable std::shared_ptr<const FMaterialCachedCompilerInput> CachedCompilerInput;
#endif
		auto GetGameThreadShaderMap() const -> const std::shared_ptr<const FMaterialShaderMap>& { return ShaderMap; }
		std::shared_ptr<const MIR::FCompilerInput> AcceptedGraphInput;
		FXxHash128 AcceptedInputIdentity{};
		std::optional<FMaterialStaticProperties> AcceptedProperties;
		mutable FMaterialCompilationInputStamp RequestedInput;
		std::weak_ptr<const FMaterialCompileRequest> Compilation;
		auto HasPendingPreparation() const -> bool { return !Compilation.expired(); }
		uint64 CompiledRevision = 0;
		mutable uint64 CompiledDependencyRevision = 0;
		uint64 ShaderDependencyGeneration = 1;
		mutable uint64 LastShaderDependencyCheck = 0;
		uint64 RequestId = 0;
		EMaterialCompileState Outcome = EMaterialCompileState::NeverRequested;
		FMaterialCompileCacheInfo CacheInfo;
		// A resident map may defer resolving its expression locations until queried.
		std::optional<std::vector<MIR::FSource>> AcceptedExpressionSources{std::in_place};
		std::vector<FMaterialProgramDiagnostic> Diagnostics;
		bool bRequested = false;
		auto ClearAcceptedProgram() -> void
		{
			ShaderMap.reset();
			CollectionBindings.reset();
			AcceptedGraphInput.reset();
			AcceptedExpressionSources.emplace();
			AcceptedInputIdentity = {};
			AcceptedProperties.reset();
		}
	private:
		friend struct Private::FMaterialCompilationLifecycle;
		auto RefreshShaderDependencies() const -> void;
		std::shared_ptr<const FMaterialShaderMap> ShaderMap;
		auto RetireProgram(DMaterialInterface& Owner, FObjectCacheContext* Context) -> void;
		auto SetGameThreadShaderMap(DMaterialInterface& Owner, std::shared_ptr<const FMaterialShaderMap> ShaderMap,
			const FMaterialCompilerEnvironment& Environment, const FMaterialShaderEntrySet& RequiredEntries, std::span<const FMaterialParameterCollectionLayout> Collections,
			const FMaterialStaticProperties& StaticProperties, bool bFromMaterialGraph,
			std::optional<std::vector<MIR::FSource>> ExpressionSources, FObjectCacheContext* Context) -> bool;
		friend class DMaterialInterface;
		auto BeginCacheShaders(FMaterialShaderMapId Id, DMaterialInterface& Owner, FMaterialCompilerEnvironment Environment,
			std::shared_ptr<const FResolvedMaterialShaders> Selection, FObjectCacheContext* Context) -> bool;
	};

	struct FMaterialCompilationState
	{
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
			DMaterialParameterCollection& Collection) -> void;
	public:
		ENGINE_API explicit DMaterialInterface(const FObjectInitializer& ObjectInitializer);
		ENGINE_API ~DMaterialInterface() override;
		ENGINE_API auto PostInitProperties() -> void override;
		virtual auto IsDynamicInstance() const -> bool { return false; }
#if DURIN_WITH_EDITORONLY_DATA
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
		ENGINE_API auto ResolveShaderResourceOwner() const -> const DMaterialInterface*;
		ENGINE_API auto ResolveShaderResourceOwner() -> DMaterialInterface*;
		// Borrowed GameThread resource; querying never prepares or creates a configuration.
		ENGINE_API auto GetMaterialResource() const -> const FMaterialResource*;
		ENGINE_API auto GetMaterialResource(ERHIFeatureLevel Level,
			EMaterialQualityLevel Quality = GetMaterialQualityLevel()) const -> const FMaterialResource*;
		ENGINE_API auto GetMaterialResourceProperties() const -> FMaterialStaticProperties;
		ENGINE_API auto GetMaterialResourceProperties(ERHIFeatureLevel Level,
			EMaterialQualityLevel Quality = GetMaterialQualityLevel()) const -> FMaterialStaticProperties;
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
		// The local static overrides survive Cook and determine who supplies the program.
		auto OwnsCookedShaderResource() const -> bool;
		FBulkData CookedProgramData;
		ENGINE_API auto RequestProgramCompile(
			FObjectCacheContext* Context = nullptr,
			std::shared_ptr<FMaterialResource> Resource = {}) -> bool;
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
		auto ResolveResourceProperties(const FMaterialResource& Resource) const -> FMaterialStaticProperties;
		auto BuildMaterialRenderParameters(const FMaterialResource& Resource) const -> FMaterialInstanceParameterSet;
		auto PublishCompilationResources(EMaterialRenderDirtyFlags Flags = EMaterialRenderDirtyFlags::AllRenderState, std::span<const FMaterialParameterInfo> ChangedParameters = {}, FMaterialUpdateContext* Updates = nullptr) const -> void;
		auto ReleaseCompilationResources() -> void;
		auto PumpResourcePreparations(const FAssetCompileProcessParams& Params) -> bool;
		auto CancelResourceCompilation() -> void;
		auto ReloadResourceShaders(const std::shared_ptr<FMaterialResource>& Resource, EMaterialShaderReloadScope Scope, FObjectCacheContext& Objects) -> void;
		friend class FMaterialUpdateContext;
		friend class FShaderCompilingManager;
		friend ENGINE_API auto HasPendingMaterialCompilation(const DMaterialInterface&) -> bool;
		ENGINE_API static auto GetRenderingConfiguration() -> FMaterialCompilationConfiguration;
		auto GetDefaultCompilationResource(bool Create = false) const -> std::shared_ptr<FMaterialResource>
		{ return GetCompilationResource(GetRenderingConfiguration(), Create); }
		auto CaptureCompilationInputStamp(const FMaterialResource& Resource) const -> FMaterialCompilationInputStamp;
		friend struct FMaterialProxyTestAccess;
		auto GetCompilationResource(const FMaterialCompilationConfiguration& Key, bool Create) const -> std::shared_ptr<FMaterialResource>;
		auto GetCompilationResource(ERHIFeatureLevel Level, EMaterialQualityLevel Quality, bool Create = false) const -> std::shared_ptr<FMaterialResource>;
		friend struct FMaterial;
		auto BroadcastParameterChanges(const TObjectCacheIterator<DMaterialInterface>& Dependents) -> void;
	private:
		friend struct Private::FMaterialCompilationLifecycle;
#if DURIN_WITH_EDITORONLY_DATA
		DPROPERTY(EditorOnly, AlwaysSerialize)
		TObjectPtr<DMaterialInterfaceEditorOnlyData> EditorOnlyData;
		DPROPERTY(EditorOnly)
		TObjectPtr<DAssetImportData> AssetImportData;
#endif
		// Retires the failed owner's complete renderable generation and publishes ErrorMaterial.
		auto RetireFailedMaterialGeneration(FObjectCacheContext* Context = nullptr) -> void;

		auto SubmitMaterialRenderProxyState(EMaterialRenderDirtyFlags Flags = EMaterialRenderDirtyFlags::AllRenderState, std::span<const FMaterialParameterInfo> ChangedParameters = {}, FMaterialUpdateContext* Updates = nullptr) const -> void;
		auto SubmitMaterialProxyUpdates(FMaterialRenderProxy& Proxy, const FMaterialResource* Resource, EMaterialRenderDirtyFlags Flags, std::span<const FMaterialParameterInfo> ChangedParameters = {}, FMaterialUpdateContext* Updates = nullptr) const -> void;

		FMaterialParameterChangedEvent ParameterChanges;
		uint64 RenderChangeCount = 1;
		FMaterialPSOPrecacheOwner PSOPrecacheOwner;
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
