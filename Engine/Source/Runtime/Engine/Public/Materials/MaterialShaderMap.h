#pragma once
#include "CoreMinimal.h"
#include "EngineAPI.h"
#include "Materials/MaterialProgramCompiler.h"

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
		FMaterialShaderEntrySet RequiredEntries = GetDefaultMaterialShaderEntries();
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
