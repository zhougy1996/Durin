#pragma once
#include "CoreMinimal.h"
#include "EngineAPI.h"
#include "Hash/XxHash.h"
#include "Materials/MaterialBindingSchema.h"
#include "Materials/MaterialCompiledLayout.h"
#include "Materials/MaterialProgramTypes.h"
#include "Materials/MaterialTypes.h"
#include "RHIFeatureLevel.h"
#include "ShaderCore.h"
#include "Shader/MaterialShaderIdentity.h"

namespace Durin
{
	class DMaterialInterface;
	class FShaderType;
	struct FMaterialShaders;
	struct FMaterialShaderQuery;
	struct FRenderResourceGeneration;
	struct FShaderMapQueryResult;
	class FVertexFactoryType;
	class FShaderCompilingManager;
	struct FMaterialCompileRequest;
	namespace MaterialBuildPrivate { class FMaterialCompilation; }

	struct FMaterialProgramTranslationData;

	struct FMaterialCompilerDependency
	{
		std::string VirtualPath;
		FXxHash128 ContentHash;

		auto operator==(const FMaterialCompilerDependency&) const
			-> bool = default;
	};

	struct FMaterialProgramRequirements
	{
		bool bMaterialView = false;
		bool bMaterialPrimitive = false;
		bool bCameraPosition = false;
		bool bViewport = false;
		bool bViewTransforms = false;
		bool bObjectTransforms = false;
		bool bBoundsCenter = false;
		bool bTangentFrame = false;
		bool bVertexNormal = false;
		auto operator==(const FMaterialProgramRequirements&) const -> bool = default;
	};

	// Logical renderer input only; Surface entries currently require none.
	struct FMaterialSceneTextureRequirement
	{
		EMaterialSceneTextureId InputId;
		EMaterialSceneTextureFilter Filter;
		bool bRequired = true;
		auto operator==(const FMaterialSceneTextureRequirement&) const -> bool = default;
	};
	// Conservative evaluation closure; reflection may remove, but never add, reads.
	struct FMaterialEntryRequirements
	{
		std::vector<FGuid> AttributeIDs;
		std::vector<FMaterialFieldKey> ParameterIDs;
		std::vector<uint16> ResourceIndices;
		std::vector<FGuid> CollectionIDs;
		std::vector<FMaterialSceneTextureRequirement> SceneTextures;
		std::vector<FMaterialValueSemantics> Interpolators;
		bool bUsesWPO = false;
		bool bUsesMask = false;
		FMaterialProgramRequirements Context;
		auto operator==(const FMaterialEntryRequirements&) const -> bool = default;
	};
	struct FMaterialMeshPermutation
	{
		std::string VertexFactoryType;
		uint32 MeshPassKey = 0;
		uint32 MeshPermutationId = 0;
		auto operator==(const FMaterialMeshPermutation&) const -> bool = default;
	};

	// Owned execution identity and analyzed requirements, independent of worker order.
	struct FMaterialShaderEntryRequest
	{
		FMaterialShaderPermutationIdentity Shader;
		std::optional<FMaterialMeshPermutation> Mesh;
		FMaterialEntryRequirements Requirements;
		std::vector<FMaterialShaderBinding> Bindings;
		FXxHash128 ParameterSchemaIdentity{};
		FXxHash128 ParameterMapIdentity{};
		auto MatchesVariant(const FMaterialShaderVariant& Variant) const -> bool
		{
			return Shader.ShaderType == Variant.ShaderType && Shader.PermutationId == Variant.PermutationId
				&& (Mesh ? Mesh->VertexFactoryType == Variant.VertexFactoryType : Variant.VertexFactoryType.empty());
		}
		auto GetVariant() const -> FMaterialShaderVariant
		{ return {Shader.ShaderType, Shader.PermutationId, Mesh ? Mesh->VertexFactoryType : std::string{}}; }
		auto operator==(const FMaterialShaderEntryRequest&) const -> bool = default;
	};
	// Shared uniform binding contract produced by material translation.
	struct FUniformExpressionSet
	{
		std::vector<FMaterialCompilerParameterDeclaration> ActiveParameters;
		FMaterialRenderLayout Layout;
		// Schemas only; paths and defaults belong to each requesting material.
		std::vector<FMaterialParameterCollectionLayout> CollectionLayouts;
	};
	// Immutable analyzed module shared by translation and runtime artifacts.
	struct FMaterialCompilationOutput
	{
		FUniformExpressionSet UniformExpressionSet;
		uint32 BindingSchemaVersion = MaterialBindingSchemaVersion;
		EMaterialQualityLevel Quality = EMaterialQualityLevel::High;
		ERHIFeatureLevel FeatureLevel = ERHIFeatureLevel::SM5;
		bool bIncludeEditorPasses = true;
		EMaterialDomain Domain = EMaterialDomain::Surface;
		FMaterialStaticProperties StaticProperties;
		FMaterialProgramRequirements Requirements;
		std::vector<FMaterialShaderEntryRequest> Entries;
	};
	struct FMaterialCompiledShader : FShaderCode
	{
		FMaterialShaderVariant Variant;
		FXxHash128 DependencyHash{};
		FXxHash128 InputHash{};
	};

	ENGINE_API auto ValidateMaterialCompilationOutput(const FMaterialCompilationOutput& Output,
		FMaterialShaderMapId Identity, std::string_view Target, std::span<const FShaderCode> Stages)
		-> FMaterialLayoutValidationResult;
	ENGINE_API auto ValidateMaterialCompilationOutput(const FMaterialCompilationOutput& Output,
		FMaterialShaderMapId Identity, std::string_view Target, std::span<const FMaterialCompiledShader> Stages)
		-> FMaterialLayoutValidationResult;

	struct FMaterialTranslationSourceIndex { uint32 SourceOrdinal, ExpressionIndex; };
	using FMaterialTranslationSourceMap = std::vector<FMaterialTranslationSourceIndex>;

	// Owns finalized material program content, shared as const after publication.
	class FMaterialShaderMap final
	{
	public:
		ENGINE_API FMaterialShaderMap();
		ENGINE_API ~FMaterialShaderMap();
		// Copies finalized program content.
		ENGINE_API FMaterialShaderMap(const FMaterialShaderMap& Other);
		auto operator=(const FMaterialShaderMap&) -> FMaterialShaderMap& = delete;

		FMaterialCompilationOutput CompilationOutput;
		auto GetCompilationOutput() const -> const FMaterialCompilationOutput& { return CompilationOutput; }
		std::vector<FMaterialCompilerDependency> Dependencies;
		std::vector<FMaterialCompiledShader> CompiledShaders;
		FMaterialShaderMapId ShaderMapId;
		std::string CompilerIdentity;
		std::string Target;
		uint32 PassContractVersion = MaterialProgramFormatVersion;
		FMaterialShaderEntrySet RequiredEntries;
		std::shared_ptr<const FMaterialProgramTranslationData> TranslationData;
		std::shared_ptr<const FMaterialTranslationSourceMap> SourceMap;
		auto HasAuthoredTranslation() const -> bool { return TranslationData && SourceMap; }
		FXxHash128 MaterialIdentity{};
		// Elapsed seconds for this map's shader-job stage; retained hits reuse this value.
		float CompileTime = 0;

		// Pass processors supply their selected shader type. Shared vertex entries serve multiple passes.
		auto FindCompiledShader(const FMaterialShaderVariant& Variant) const -> const FMaterialCompiledShader*
		{
			const auto It = std::ranges::find(CompiledShaders, Variant, &FMaterialCompiledShader::Variant);
			return It == CompiledShaders.end() ? nullptr : &*It;
		}
		// Render-thread lookup. Pass a factory for mesh material stages.
		ENGINE_API static auto TryGetShaders(const std::shared_ptr<const FMaterialShaderMap>& Program,
			const FMaterialShaderQuery& Query, const FRenderResourceGeneration& Generation, FMaterialShaders& Out) -> FShaderMapQueryResult;
		ENGINE_API static auto ReleaseRHIForAllResources() -> void;
		ENGINE_API auto FindShaderIndex(const FShaderType& Type, const FVertexFactoryType* Factory,
			uint32 PermutationId) const -> std::optional<size_t>;
		auto GetUniformExpressionSet() const -> const FUniformExpressionSet& { return CompilationOutput.UniformExpressionSet; }
		ENGINE_API auto HasCompatibleParameters(const DMaterialInterface& Owner) const -> bool;
		ENGINE_API auto IsComplete(const FMaterialShaderEntrySet& Required) const -> bool;
		ENGINE_API auto FindParameterField(const FMaterialParameterInfo& Info) const -> std::optional<uint32>;
		ENGINE_API auto GetShaderMapId() const -> FMaterialShaderMapId;
		// Zero for finalized maps. A compiling map is discoverable only while its build is active.
		auto GetCompilingId() const -> uint64 { return CompilingId.load(std::memory_order_relaxed); }
		ENGINE_API static auto FindCompilingShaderMap(uint64 Id) -> std::shared_ptr<const FMaterialShaderMap>;
		// Looks up a resident map. An invalid or evicted ID returns null.
		ENGINE_API static auto FindId(FMaterialShaderMapId Identity) -> std::shared_ptr<const FMaterialShaderMap>;
		// Returns the map to use, including when residency limits prevent retention.
		// An absent map or invalid ID returns null.
		ENGINE_API static auto Register(std::shared_ptr<const FMaterialShaderMap> ShaderMap, bool Replace = false)
			-> std::shared_ptr<const FMaterialShaderMap>;
		ENGINE_API static auto ClearCache() -> void;
		ENGINE_API static auto GetCacheStats() -> std::pair<uint32, uint64>;
		ENGINE_API auto GetRetainedBytes() const -> uint64;
		// Called on an unpublished map during assembly.
		ENGINE_API auto SetCollectionLayouts(std::span<const FMaterialParameterCollectionLayout> Collections) -> void;

	private:
		friend class FShaderCompilingManager;
		std::atomic_uint64_t CompilingId = 0;
		// The manager serializes membership. Inputs that converge after translation retain
		// their own completion callback and diagnostic source ordinals.
		using FDependencies = std::vector<std::shared_ptr<FMaterialCompileRequest>>;
		using FCompilation = MaterialBuildPrivate::FMaterialCompilation;
		// The caller holds MaterialMutex across the cache lookup or publication and the ID change.
		auto AcquireCompilingId(const std::shared_ptr<FCompilation>& Producer) -> uint64;
		void ReleaseCompilingId(const FCompilation& CompletingRequest);
		void AddCompilingDependency(const FCompilation& Compilation, std::shared_ptr<FMaterialCompileRequest> Request);
		// Returns true when removing this request emptied its compilation group.
		bool RemoveCompilingDependency(const FCompilation& Compilation, const std::shared_ptr<const FMaterialCompileRequest>& Request);
		void TransferCompilingDependenciesTo(FMaterialShaderMap& Destination);
		auto GetCompilingDependencies(const FCompilation& Compilation) const -> FDependencies;
		auto TakeCompilingDependencies(const FCompilation& Compilation) -> FDependencies;
		std::map<const FCompilation*, FDependencies> CompilingMaterialDependencies;
	};
}

template<>
struct std::hash<Durin::FMaterialShaderMapId>
{
	auto operator()(const Durin::FMaterialShaderMapId& Identity) const
		noexcept -> size_t
	{
		return std::hash<Durin::FXxHash128>{}(Identity.Digest);
	}
};
