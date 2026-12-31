#pragma once

#include "CoreMinimal.h"
#include "Serialization/StructuredArchive.h"
#if DURIN_WITH_EDITOR
#include "DObject/CookLifecycle.h"
#endif

#include "DObject/Object.h"
#include "DObject/ObjectKey.h"
#include "Asset/BulkData.h"
#include "EngineAPI.h"
#include "Materials/MaterialFwd.h"
#include "Materials/MaterialParameterTypes.h"
#include "Materials/MaterialProperties.h"
#include "Materials/MaterialCompilationConfiguration.h"
#include "Materials/MaterialCompileLifecycle.h"
#include "Materials/MaterialDiagnostic.h"
#include "RHIFeatureLevel.h"
#include "Tasks/Task.h"

#include "MaterialInterface.gen.h"

namespace Durin
{
#if DURIN_WITH_EDITOR
	struct FCookedPlatformData;
	struct FMaterialShaderMapSource;
	class DMaterialFunctionInterface;
	enum class EMaterialFunctionChange : uint8;
#endif
	struct FSceneView;
	class FSceneInterface;
	class DMaterial;
	class DMaterialParameterCollection;
	struct FMaterialProxyParameters;
	struct FPSOPrecacheParams;
	struct FPSOPrecacheVertexFactoryData;
	enum class EPSOPrecachePriority : uint8;
	class FMaterialUpdateContext;
	class DMaterialInstance;
	class DAssetImportData;
	// Borrowed for the current query. Only the editor needs persistent property source keys.
	struct FResolvedMaterialProperties
	{
		const DMaterial* Root;
		const DMaterialInterface* ShaderOwner;
		FMaterialStaticProperties Properties;
		FMaterialStaticProperties ShaderProperties;
	};

	// Blend, shading, cutoff, culling, depth, in that order.
	using FMaterialPropertySources = std::array<FObjectKey, 5>;
	[[nodiscard]] ENGINE_API auto ResolveMaterialProperties(const DMaterialInterface& Material,
		FMaterialPropertySources* Sources = nullptr) -> std::expected<FResolvedMaterialProperties, std::string>;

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
		friend ENGINE_API auto NotifyMaterialFunctionChanged(const DMaterialFunctionInterface&, EMaterialFunctionChange) -> void;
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

		ENGINE_API virtual auto GetParameterDefinitions() const -> std::span<const FMaterialParameterMetadata>;
		ENGINE_API auto FindParameterDefinition(const FGuid& Id) const -> const FMaterialParameterMetadata*;
		ENGINE_API auto FindParameterDefinition(EMaterialParameterType Type, FName Name) const -> const FMaterialParameterMetadata*;
		ENGINE_API auto FindParameterDefinitionByInfo(EMaterialParameterType Type, const FMaterialParameterInfo& Info) const -> const FMaterialParameterMetadata*;
		ENGINE_API virtual auto ResolveParameterValueByInfo(EMaterialParameterType Type, const FMaterialParameterInfo& Info, FMaterialParameterMetadata& OutParameter) const -> bool;
		ENGINE_API auto GetScalarParameterValue(FName Name, float& OutValue) const -> bool;
		ENGINE_API auto GetVector2ParameterValue(FName Name, FVector2& OutValue) const -> bool;
		ENGINE_API auto GetVectorParameterValue(FName Name, FVector3& OutValue) const -> bool;
		ENGINE_API auto GetTextureParameterValue(FName Name, DTexture*& OutValue) const -> bool;
		ENGINE_API virtual auto GetParent() const -> DMaterialInterface*;
		ENGINE_API auto OverrideBlendableSettings(FSceneView& View, float Weight) -> void;
		ENGINE_API auto GetMaterial() const -> const DMaterial*;
		ENGINE_API virtual auto GetStaticProperties() const -> FMaterialStaticProperties;
		// Returns the accepted program without initiating loading or compilation.
		ENGINE_API auto GetGameThreadShaderMap() const
			-> std::shared_ptr<const FMaterialShaderMap>;
#if DURIN_WITH_EDITOR
		// Pending work across all configurations of the effective shader owner.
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

		ENGINE_API auto GetMaterialResourceDiagnostics() const -> std::span<const FMaterialProgramDiagnostic>;

		// Local edit compilation uses the default configuration. Preview handles have their own lifetime.
#if DURIN_WITH_EDITOR
		ENGINE_API auto CancelEditCompilation() -> void;
		ENGINE_API auto GetMaterialContentRevision() const -> uint64;
#endif

		ENGINE_API auto SerializeCooked(FStructuredArchive::FRecord& Record) -> void override;
#if DURIN_WITH_EDITOR
		ENGINE_API auto OnCookEvent(ECookEvent Event, FObjectCookContext& Context) const -> void override;
		ENGINE_API auto BeginCacheForCookedPlatformData(const ITargetPlatform* TargetPlatform) -> void override;
#endif

		ENGINE_API auto PrecachePSOs(ERHIFeatureLevel FeatureLevel,
			std::span<const FPSOPrecacheVertexFactoryData> VertexFactoryDataList, const FPSOPrecacheParams& PrecacheParams,
			EPSOPrecachePriority Priority, std::vector<FMaterialPSOPrecacheRequestID>& OutMaterialPSORequests) -> std::vector<Tasks::FTask>;
		// The static permutation owner can have scheduled edits before it has a resource.
		ENGINE_API auto ResolveShaderResourceOwner() const -> const DMaterialInterface*;
		ENGINE_API auto ResolveShaderResourceOwner() -> DMaterialInterface*;
		// Borrowed GameThread resource; querying never prepares or creates a configuration.
		ENGINE_API auto GetMaterialResource() const -> const FMaterialResource*;
		ENGINE_API auto GetMaterialResource(ERHIFeatureLevel Level,
			EMaterialQualityLevel Quality = GetMaterialQualityLevel()) const -> const FMaterialResource*;
		ENGINE_API auto GetGameThreadShaderMap(ERHIFeatureLevel FeatureLevel,
			EMaterialQualityLevel Quality = GetMaterialQualityLevel()) const -> std::shared_ptr<const FMaterialShaderMap>;
		ENGINE_API auto CacheResourceShadersForRendering(ERHIFeatureLevel FeatureLevel,
			EMaterialShaderPrecompileMode PrecompileMode = EMaterialShaderPrecompileMode::Default) -> void;
		ENGINE_API auto CacheResourceShadersForRendering(ERHIFeatureLevel FeatureLevel,
			EMaterialQualityLevel Quality, EMaterialShaderPrecompileMode Mode = EMaterialShaderPrecompileMode::Default) -> void;
		ENGINE_API auto GetMaterialResourceDiagnostics(ERHIFeatureLevel FeatureLevel,
			EMaterialQualityLevel Quality = GetMaterialQualityLevel()) const -> std::span<const FMaterialProgramDiagnostic>;
		// Proxy bindings may precede shader preparation. Only explicit requests start compilation.
		ENGINE_API auto GetRenderProxy() const -> FMaterialRenderProxy*;
		auto RefreshTextureBindings() const -> void;
		ENGINE_API auto BeginDestroy() -> void override;

	protected:
#if DURIN_WITH_EDITORONLY_DATA
		virtual auto GetEditorOnlyDataClass() const -> DClass* = 0;
#endif
		// Only shader-affecting overrides require a local shader permutation and Cook payload.
		FBulkData CookedProgramData;
#if DURIN_WITH_EDITOR
		// Invalidates authored dependencies before requesting detached replacements.
		void InvalidateMaterialCompilation(bool OnlyIfShaderChanged);
		struct FEditState
		{
			auto AdvanceAuthoredRevision() -> void
			{
				if (!++AuthoredRevision) ++AuthoredRevision;
			}

			uint64 AuthoredRevision = 1;
			uint64 SubmittedRevision = 1;
			std::optional<FMaterialStaticProperties> LastObservedShaderProperties;
			std::optional<std::chrono::steady_clock::time_point> EditCompileDeadline;
		} CompilationState;
#endif
		mutable std::vector<std::shared_ptr<FMaterialResource>> MaterialResources;
		// Proxy-only bindings are not preparation requests. Reuse them on first preparation.
		mutable std::array<std::weak_ptr<FMaterialResource>, SupportedMaterialFeatureLevels.size()> UnpreparedBindings;

#if DURIN_WITH_EDITOR
		void RebindMaterialParameters();
#endif
		void UpdateMaterialParameters(std::optional<FMaterialParameterKey> Key = {}, const FMaterialParameterValue* Value = nullptr);

	private:
		auto CaptureProxyParameters(bool HasRoot) const -> FMaterialProxyParameters;
		friend ENGINE_API auto SetMaterialQualityLevel(EMaterialQualityLevel Quality) -> bool;
		static void RefreshRenderProxies(std::span<const DMaterialInterface* const> Materials);
		auto ReleaseCompilationResources() -> void;
#if DURIN_WITH_EDITOR
		auto ReloadResourceShaders(const std::shared_ptr<FMaterial>& Resource, EMaterialShaderReloadScope Scope) -> void;
		auto BeginMaterialCookPreparation(FCookedPlatformData& Preparation, const FMaterialShaderMapSource& Source) -> void;

		friend class FShaderCompilingManager;
		auto UnscheduleMaterialEdit() -> void;
		auto MarkEditSubmitted() -> void;
		auto CancelResourceCompilation() -> void;
#endif
		friend class FMaterialUpdateContext;
		static auto GetRenderingConfiguration() -> FMaterialCompilationConfiguration;
		auto GetDefaultCompilationResource(bool Create = false) const -> std::shared_ptr<FMaterialResource>
		{ return GetCompilationResource(GetRenderingConfiguration(), Create); }
		friend struct FMaterialPSOPrecacheParams;
		auto AcquireResource(const FMaterialCompilationConfiguration& Key) const -> std::shared_ptr<FMaterialResource>;
		auto GetCompilationResource(const FMaterialCompilationConfiguration& Key, bool Create) const -> std::shared_ptr<FMaterialResource>;
		auto GetCompilationResource(ERHIFeatureLevel Level, EMaterialQualityLevel Quality, bool Create = false) const -> std::shared_ptr<FMaterialResource>;
		friend struct FMaterial;
#if DURIN_WITH_EDITOR
		friend ENGINE_API auto RequestMaterialRecompile(DMaterialInterface& Material) -> bool;
		auto ScheduleMaterialEdit(const FResolvedMaterialProperties* Resolved) -> void;
		auto RescheduleMaterialEdit(const FResolvedMaterialProperties* Resolved) -> void;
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

		mutable FMaterialRenderProxyOwner RenderProxy;
		static void RefreshEliminatedReferences(std::span<DObject* const> Owners);
	};
}
