#pragma once

#include "CoreMinimal.h"
#include "Serialization/StructuredArchive.h"
#if DURIN_WITH_EDITOR
#include "DObject/CookLifecycle.h"
#endif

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
#if DURIN_WITH_EDITOR
#include "Materials/MaterialFunctionInterface.h"
#endif
#include "Delegates/Delegate.h"
#include "RHIFeatureLevel.h"
#include "RHIGlobals.h"
#include "Tasks/Task.h"

#include "MaterialInterface.gen.h"

namespace Durin
{
#if DURIN_WITH_EDITOR
	struct FCookedPlatformData;
	struct FShaderTargetIdentity;
	struct FMaterialCompilerEnvironment;
	struct FMaterialGraphCapture;
	struct FMaterialShaderMapLayout;
#endif
	struct FSceneView;
	class FSceneInterface;
#if DURIN_WITH_EDITORONLY_DATA
	struct FMaterialCachedExpressionData;
#endif
	class DMaterial;
	class DMaterialParameterCollection;
	class FMaterialShaderMap;
	class FVertexFactoryType;
	struct FMaterialShaderTypes;
	struct FMaterialShaders;
	struct FPSOPrecacheParams;
	struct FPSOPrecacheVertexFactoryData;
	enum class EPSOPrecachePriority : uint8;
	class FObjectCacheContext;
	class FMaterialUpdateContext;
	template<typename T> class TObjectCacheIterator;
	// Owning-thread invalidation of parameter definitions, values, ancestry or reachability.
	DECLARE_MULTICAST_DELEGATE(FMaterialParameterChangedEvent)

	class DMaterialInstance;
	class DAssetImportData;
	class DTexture;
	inline constexpr uint32 MaterialMaximumParentDepth = 64;

#if DURIN_WITH_EDITOR
	// Immutable editing query; an unsuccessful analysis is distinct from an empty graph.
	// Contains identities only and does not retain material or function objects.
	struct FMaterialParameterReachability
	{
		FMaterialProgramValidationResult Validation;
		std::unordered_set<FName> ParameterNames;
	};
#endif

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

#if DURIN_WITH_EDITOR
	ENGINE_API auto GetMaterialProgramStatistics(const DMaterialInterface& Material)
		-> std::optional<FMaterialProgramStatistics>;
#endif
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
		ENGINE_API virtual ~FMaterial();
		virtual auto GetMaterialInterface() const -> DMaterialInterface* = 0;
		// Prepare this configuration on the game thread. Synchronous waits for installation.
		ENGINE_API auto BeginCacheShaders(EMaterialShaderPrecompileMode Mode = EMaterialShaderPrecompileMode::Default,
			FObjectCacheContext* Context = nullptr) -> bool;
#if DURIN_WITH_EDITOR
		// Wait for work already submitted for this configuration on the game thread.
		ENGINE_API auto FinishCompilation() const -> void;
#endif
		ENGINE_API auto GetResourceStatus() const -> FMaterialResourceStatus;
#if DURIN_WITH_EDITOR
		ENGINE_API auto CancelCompilation() -> void;
#endif
		// Returns the installed cooked ID or computes the authored ID in Editor.
		ENGINE_API auto GetShaderMapId() const -> FMaterialShaderMapId;
		// Game-thread identity of the base material shared by this instance chain.
		virtual auto GetMaterialId() const -> FGuid = 0;
#if DURIN_WITH_EDITOR
		ENGINE_API auto GetGameThreadCompilingShaderMapId() const -> uint64;
#endif
		const FMaterialCompilationConfiguration Configuration;
		auto GetGameThreadShaderMap() const -> const std::shared_ptr<const FMaterialShaderMap>& { return ShaderMap; }
		// Render-thread state changes in command order, independently of the game-thread map.
		ENGINE_API auto GetRenderingThreadShaderMap() const -> const std::shared_ptr<const FMaterialShaderMap>&;
		ENGINE_API auto IsRenderingThreadShaderMapComplete() const -> bool;
		ENGINE_API auto SetRenderingThreadShaderMap(std::shared_ptr<const FMaterialShaderMap> Map,
			const FMaterialStaticProperties& Properties, bool Preparing) -> void;
		// Parallel draw tasks read the installed state until the render thread joins them.
		auto IsPreparing_RenderThread() const -> bool { return bRenderingThreadPreparing; }
		// GT reads accepted state. RT and its joined mesh workers borrow the render installation.
		// Compiler tasks consume captured inputs and must not query live materials.
		ENGINE_API auto GetShaderMapToUse() const -> const FMaterialShaderMap*;
		ENGINE_API auto TryGetShaders(const FMaterialShaderTypes& Types, const FVertexFactoryType* Factory,
			FMaterialShaders& Out) const -> bool;
		ENGINE_API auto GetEffectiveProperties() const -> const FMaterialStaticProperties&;
		virtual auto GetBlendMode() const -> EMaterialBlendMode = 0;
		virtual auto GetShadingModel() const -> EMaterialShadingModel = 0;
		virtual auto IsTwoSided() const -> bool = 0;
		virtual auto GetDepthWritePolicy() const -> EMaterialDepthWritePolicy = 0;
		virtual auto IsSky() const -> bool = 0;
		auto GetCollectionBindings() const -> const FMaterialCollectionBindings& { return CollectionBindings; }
#if DURIN_WITH_EDITOR
		// The association survives worker completion until delivery or cancellation.
		auto HasPendingPreparation() const -> bool { return GameThreadCompilingShaderMapId != 0; }
#endif
		// Borrowed until the next edit, request or result on the game thread.
		auto GetResourceDiagnostics() const -> const std::vector<FMaterialProgramDiagnostic>& { return Diagnostics; }

	private:
		FMaterialCollectionBindings CollectionBindings;
#if DURIN_WITH_EDITOR
		friend class FShaderCompilingManager;
		bool bForCooking = false;
		uint64 GameThreadCompilingShaderMapId = 0;
		// Each pending consumer keeps its input until delivery or cancellation.
		std::shared_ptr<const FMaterialGraphCapture> PendingGraphCapture;
		std::shared_ptr<const FMaterialShaderMapLayout> PendingShaderMapLayout;
#endif
		EMaterialResourceFailure Failure = EMaterialResourceFailure::None;
		std::vector<FMaterialProgramDiagnostic> Diagnostics;
#if DURIN_WITH_EDITOR
		FMaterialCompileCacheInfo CacheInfo;
		uint64 RequestId = 0;
#endif
		auto ClearAcceptedProgram() -> void
		{
			Failure = EMaterialResourceFailure::None;
			ShaderMap.reset();
			CollectionBindings.reset();
			EffectiveProperties = {};
			ReleasePSOPrecacheData();
		}
		friend struct FMaterialResource;
		friend struct FMaterialPSOPrecacheParams;
		std::shared_ptr<const FMaterialShaderMap> ShaderMap;
		std::shared_ptr<const FMaterialShaderMap> RenderingThreadShaderMap;
		friend class FMaterialPSORequestManager;
		mutable std::vector<FMaterialPSOPrecacheRequestID> PrecachedPSORequestIDs;
		ENGINE_API auto ReleasePSOPrecacheData() -> void;
		FMaterialStaticProperties RenderingThreadProperties;
		bool bRenderingThreadPreparing = false;
		bool bRenderingThreadShaderMapIsComplete = false;
#if DURIN_WITH_EDITOR
		auto PublishShaderMap() -> void;
#endif
		static auto DeferredDelete(FMaterial* Material) -> void;
		friend class DMaterialInterface;
		FMaterialStaticProperties EffectiveProperties;
		auto RefreshEffectiveProperties(bool MapChanged) -> void;
#if DURIN_WITH_EDITOR
		auto BeginRequest(DMaterialInterface& Owner) -> void;
		auto PrepareAuthoredShaders(DMaterialInterface& Owner, EMaterialShaderPrecompileMode Mode, FObjectCacheContext* Context) -> bool;
		auto CacheAuthoredShaders(DMaterialInterface& Owner, FObjectCacheContext* Context) -> bool;
		auto BeginCompileShaderMap(std::shared_ptr<const FMaterialGraphCapture> Capture,
			FMaterialCompilerEnvironment Environment, FObjectCacheContext* Context,
			std::shared_ptr<const FMaterialShaderMapLayout> Layout, FMaterialShaderMapId Id) -> bool;
		auto SetCompilingShaderMap(FMaterialShaderMap& Map, std::shared_ptr<const FMaterialGraphCapture> Capture,
			std::shared_ptr<const FMaterialShaderMapLayout> Layout) -> void;
		auto ApplyCompilationResult(DMaterialInterface* Owner, const FMaterialShaderMap& CompilingMap, FObjectCacheContext* Context) -> bool;
#endif
		auto LoadCookedShaders(DMaterialInterface& Owner, FObjectCacheContext* Context) -> bool;
		auto SetGameThreadShaderMap(DMaterialInterface* Owner, std::shared_ptr<const FMaterialShaderMap> Map,
			std::vector<FMaterialParameterCollectionLayout> Bound, FObjectCacheContext* Context) -> void;
		auto RetireProgram(EMaterialResourceFailure Reason, FObjectCacheContext* Context) -> void;
#if DURIN_WITH_EDITOR
		auto InstallCompiledShaderMap(DMaterialInterface* Owner, std::shared_ptr<const FMaterialShaderMap> Map,
			const FShaderTargetIdentity& Target, const FMaterialShaderEntrySet& RequiredEntries,
			std::span<const FMaterialParameterCollectionLayout> Collections, FObjectCacheContext* Context) -> bool;
		virtual auto CaptureGraph(const DMaterialInterface& Owner, FXxHash128 MapKey,
			FMaterialCompilerEnvironment& Environment, std::shared_ptr<const FMaterialShaderMapLayout>& Selection,
			std::vector<FMaterialProgramDiagnostic>& Errors) const -> std::shared_ptr<const FMaterialGraphCapture> = 0;
#endif
	};

	// One weak owner per configuration. Resolve the base on demand so reparenting cannot leave a stale root.
	struct FMaterialResource final : FMaterial
	{
#if DURIN_WITH_EDITOR
		// Cook resources use detached inputs and never publish to a render proxy.
		ENGINE_API explicit FMaterialResource(FMaterialCompilationConfiguration Key);
#endif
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
#if DURIN_WITH_EDITOR
		auto CaptureGraph(const DMaterialInterface& Owner, FXxHash128 MapKey,
			FMaterialCompilerEnvironment& Environment, std::shared_ptr<const FMaterialShaderMapLayout>& Selection,
			std::vector<FMaterialProgramDiagnostic>& Errors) const -> std::shared_ptr<const FMaterialGraphCapture> override;
#endif
	};

#if DURIN_WITH_EDITOR
	struct FMaterialCompilationState
	{
		auto AdvanceAuthoredRevision() -> void
		{
			if (!++AuthoredRevision) ++AuthoredRevision;
		}

		uint64 AuthoredRevision = 1;
		uint64 SubmittedRevision = 1;
		uint64 NextRequestId = 0;
		FMaterialStaticProperties LastObservedShaderProperties;
		std::optional<std::chrono::steady_clock::time_point> EditCompileDeadline;
	};
#endif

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
#if DURIN_WITH_EDITOR
		friend ENGINE_API auto NotifyMaterialFunctionChanged(const DMaterialFunctionInterface& Function, bool bRefreshCalls) -> void;
#endif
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
#if DURIN_WITH_EDITOR
		// GameThread only. Share one result across a batch. Authored queries follow the
		// current graph, including transitive function revisions, independently of compilation.
		ENGINE_API auto GetAuthoredParameterReachability() const -> std::shared_ptr<const FMaterialParameterReachability>;
#endif

		ENGINE_API auto GetScalarParameterValue(FName Name, float& OutValue) const -> bool;
		ENGINE_API auto GetVector2ParameterValue(FName Name, FVector2& OutValue) const -> bool;
		ENGINE_API auto GetVectorParameterValue(FName Name, FVector3& OutValue) const -> bool;
		ENGINE_API auto GetTextureParameterValue(FName Name, DTexture*& OutValue) const -> bool;
		ENGINE_API virtual auto GetParent() const -> DMaterialInterface*;
		ENGINE_API auto OverrideBlendableSettings(FSceneView& View, float Weight) -> void;
		ENGINE_API auto GetMaterial() const -> const DMaterial*;
		ENGINE_API virtual auto GetStaticProperties() const -> const FMaterialStaticProperties&;
		// Returns the accepted program without initiating loading or compilation.
		ENGINE_API virtual auto GetGameThreadShaderMap() const
			-> std::shared_ptr<const FMaterialShaderMap>;
#if DURIN_WITH_EDITOR
		// Owner-wide scheduling query across all local configurations.
		ENGINE_API auto HasPendingCompilation() const -> bool;
		auto HasUnsubmittedEdits() const -> bool { return CompilationState.AuthoredRevision != CompilationState.SubmittedRevision; }
		auto HasScheduledEdits() const -> bool { return CompilationState.EditCompileDeadline.has_value(); }
#endif
		// Background preparation publishes through the existing compiler manager.
		// Synchronous also installs the program before returning; None starts no work.
		ENGINE_API auto CacheResourceShadersForRendering(
			EMaterialShaderPrecompileMode PrecompileMode = EMaterialShaderPrecompileMode::Default) -> void;
		// Effective textures of the accepted program; replaces OutTextures.
		ENGINE_API virtual auto GetUsedTextures(std::vector<DTexture*>& OutTextures) const -> void;
#if DURIN_WITH_EDITOR
		// Returns the local configuration resource for status, completion and cancellation.
		// Unsupported preview configurations return an empty handle.
		ENGINE_API auto RequestPreviewProgramCompile(
			EMaterialQualityLevel Quality, ERHIFeatureLevel FeatureLevel) -> std::shared_ptr<FMaterialResource>;
#endif

		auto GetMaterialResourceDiagnostics() const
			-> std::span<const FMaterialProgramDiagnostic>
		{
			const auto& Config = GetRenderingConfiguration();
			return GetMaterialResourceDiagnostics(Config.FeatureLevel, Config.Quality);
		}
		// Local edit compilation uses the default configuration. Preview handles have their own lifetime.
#if DURIN_WITH_EDITOR
		ENGINE_API auto CancelEditCompilation() -> void;
#endif
		ENGINE_API auto GetMaterialResourceStatus() const -> FMaterialResourceStatus;
#if DURIN_WITH_EDITOR
		ENGINE_API auto GetMaterialCompileDebugInfo() const -> FMaterialCompileDebugInfo;
		ENGINE_API auto GetMaterialContentRevision() const -> uint64;
#endif

		ENGINE_API auto SerializeCooked(FStructuredArchive::FRecord& Record) -> void override;
#if DURIN_WITH_EDITOR
		ENGINE_API auto OnCookEvent(ECookEvent Event, FObjectCookContext& Context) const -> void override;
		ENGINE_API auto BeginCacheForCookedPlatformData(const ITargetPlatform* TargetPlatform) -> void override;
#endif

		// Tests the canonical Parent chain without relying on reverse registration state.
		ENGINE_API auto IsDependent(const DMaterialInterface* TestDependency) const -> bool;
		ENGINE_API auto PrecachePSOs(ERHIFeatureLevel FeatureLevel,
			std::span<const FPSOPrecacheVertexFactoryData> VertexFactoryDataList, const FPSOPrecacheParams& PrecacheParams,
			EPSOPrecachePriority Priority, std::vector<FMaterialPSOPrecacheRequestID>& OutMaterialPSORequests,
			EMaterialQualityLevel Quality = GetMaterialQualityLevel()) -> std::vector<Tasks::FTask>;
		// The static permutation owner can have scheduled edits before it has a resource.
		// The optional drawing owner can differ when only pipeline state changes.
		ENGINE_API auto ResolveShaderResourceOwner(const DMaterialInterface** DrawingOwner = nullptr) const -> const DMaterialInterface*;
		ENGINE_API auto ResolveShaderResourceOwner() -> DMaterialInterface*;
		// Borrowed GameThread resource; querying never prepares or creates a configuration.
		ENGINE_API auto GetMaterialResource() const -> const FMaterialResource*;
		ENGINE_API auto GetMaterialResource(ERHIFeatureLevel Level,
			EMaterialQualityLevel Quality = GetMaterialQualityLevel()) const -> const FMaterialResource*;
		ENGINE_API auto GetMaterialRenderParameters() const -> FMaterialUniformInputs;
		ENGINE_API auto GetMaterialRenderParameters(ERHIFeatureLevel Level,
			EMaterialQualityLevel Quality = GetMaterialQualityLevel()) const -> FMaterialUniformInputs;
		ENGINE_API auto GetGameThreadShaderMap(ERHIFeatureLevel FeatureLevel,
			EMaterialQualityLevel Quality = GetMaterialQualityLevel()) const -> std::shared_ptr<const FMaterialShaderMap>;
		ENGINE_API auto CacheResourceShadersForRendering(ERHIFeatureLevel FeatureLevel,
			EMaterialShaderPrecompileMode PrecompileMode = EMaterialShaderPrecompileMode::Default) -> void;
		ENGINE_API auto CacheResourceShadersForRendering(ERHIFeatureLevel FeatureLevel,
			EMaterialQualityLevel Quality, EMaterialShaderPrecompileMode Mode = EMaterialShaderPrecompileMode::Default) -> void;
		ENGINE_API auto GetMaterialResourceStatus(ERHIFeatureLevel FeatureLevel,
			EMaterialQualityLevel Quality = GetMaterialQualityLevel()) const -> FMaterialResourceStatus;
		ENGINE_API auto GetMaterialResourceDiagnostics(ERHIFeatureLevel FeatureLevel,
			EMaterialQualityLevel Quality = GetMaterialQualityLevel()) const -> std::span<const FMaterialProgramDiagnostic>;
		// Scene bindings request missing programs. Plain proxy lookups remain passive.
		// All proxies are borrowed until owner destruction.
		ENGINE_API auto GetRenderProxyForScene(const FSceneInterface& Scene) -> FMaterialRenderProxy*;
		ENGINE_API auto GetRenderProxy(ERHIFeatureLevel FeatureLevel,
			EMaterialQualityLevel Quality = GetMaterialQualityLevel()) const -> FMaterialRenderProxy*;
		ENGINE_API auto GetRenderProxy() const
			-> FMaterialRenderProxy*;
		// Refreshes native texture bindings after a referenced texture package was
		// atomically replaced. Authored material state and dirty flags are unchanged.
		ENGINE_API auto RefreshReloadedAssetBindings() -> void;
		auto RefreshTextureBindings() const -> void;
		// Includes inherited changes; callbacks should invalidate snapshots, not edit owners.
		auto GetParameterChanges() -> FMaterialParameterChangedEvent& { return ParameterChanges; }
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
#if DURIN_WITH_EDITOR
		// Invalidates authored dependencies before requesting detached replacements.
		ENGINE_API auto InvalidateMaterialCompilation(bool bIncludeSelf = true,
			bool bOnlyIfShaderChanged = false, FObjectCacheContext* Context = nullptr) -> void;
		FMaterialCompilationState CompilationState;
#endif
		mutable std::vector<std::shared_ptr<FMaterialResource>> MaterialResources;

		void InstallMaterialResources() const;
		void UpdateMaterialStructure(FObjectCacheContext* Context = nullptr);
#if DURIN_WITH_EDITOR
		void RebindMaterialParameters(FObjectCacheContext& Context);
#endif
		void UpdateMaterialParameters(std::span<const FMaterialParameterInfo> Changed);
		ENGINE_API auto NotifyParameterChanges() -> void;

	private:
		auto BuildMaterialRenderParameters(const FMaterialResource& Resource) const -> FMaterialUniformInputs;
		void CollectMaterialResources(FMaterialUpdateContext& Updates) const;
		void CollectRenderProxies(FMaterialUpdateContext& Updates) const;
		template<class F> void PublishParameterChanges(FObjectCacheContext& Context, F&& Publish);
		template<class F> void VisitRenderProxies(F&& Visit) const;
		template<class F> void UpdatePublishedParameters(F&& Write) const;
		void RebindProxyParameters() const;
		auto ReleaseCompilationResources() -> void;
#if DURIN_WITH_EDITOR
		auto ReloadResourceShaders(const std::shared_ptr<FMaterial>& Resource, EMaterialShaderReloadScope Scope, FObjectCacheContext& Objects) -> void;
		auto BeginMaterialCookPreparation(FCookedPlatformData& Preparation) -> void;

		friend class FShaderCompilingManager;
		auto CancelResourceCompilation() -> void;
#endif
		friend class FMaterialUpdateContext;
		ENGINE_API static auto GetRenderingConfiguration() -> FMaterialCompilationConfiguration;
		auto GetDefaultCompilationResource(bool Create = false) const -> std::shared_ptr<FMaterialResource>
		{ return GetCompilationResource(GetRenderingConfiguration(), Create); }
		friend struct FMaterialPSOPrecacheParams;
		auto GetCompilationResource(const FMaterialCompilationConfiguration& Key, bool Create) const -> std::shared_ptr<FMaterialResource>;
		auto GetCompilationResource(ERHIFeatureLevel Level, EMaterialQualityLevel Quality, bool Create = false) const -> std::shared_ptr<FMaterialResource>;
		friend struct FMaterial;
		friend struct FMaterialResource;
		auto BroadcastParameterChanges(const TObjectCacheIterator<DMaterialInterface>& Dependents) -> void;
#if DURIN_WITH_EDITOR
		friend ENGINE_API auto RequestMaterialRecompile(DMaterialInterface& Material, FObjectCacheContext* Context) -> bool;
		auto ScheduleMaterialEdit(FObjectCacheContext* Context = nullptr) -> void;
		auto RescheduleMaterialEdit(FObjectCacheContext* Context) -> void;
#endif
		// Cooked materials have no editor expression graph to retain collection assets.
		DPROPERTY(Transient)
		std::vector<TObjectPtr<DMaterialParameterCollection>> CookedCollections;
#if DURIN_WITH_EDITORONLY_DATA
		DPROPERTY(EditorOnly, AlwaysSerialize)
		TObjectPtr<DMaterialInterfaceEditorOnlyData> EditorOnlyData;
		DPROPERTY(EditorOnly)
		TObjectPtr<DAssetImportData> AssetImportData;
#endif
		auto AcquireRenderProxy(std::optional<FMaterialCompilationConfiguration> Pinned) const -> FMaterialRenderProxy*;
#if DURIN_WITH_EDITOR
		auto GetActiveRenderConfigurations() const -> std::vector<FMaterialCompilationConfiguration>;
#endif
		auto FindMaterialResource(const FMaterialCompilationConfiguration& Key) const -> std::shared_ptr<FMaterialResource>;

		FMaterialParameterChangedEvent ParameterChanges;
		friend struct FPostProcessMaterialNode;
		struct FRenderProxyEntry
		{
			FMaterialRenderProxyOwner Proxy;
			uint64 ViewBindingId = 0;
			std::optional<FMaterialCompilationConfiguration> Published;
		};
		void InitializeProxy(FRenderProxyEntry& Entry, const FMaterialCompilationConfiguration& Key) const;
		// An unpinned proxy follows the active quality even when a preview pins today's default.
		mutable std::map<std::optional<FMaterialCompilationConfiguration>, FRenderProxyEntry> RenderProxies;
		static void RefreshEliminatedReferences(std::span<DObject* const> Owners);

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
