#pragma once

#include "CoreMinimal.h"

#include "DerivedDataBuildExecution.h"
#include "DerivedDataRequestOwner.h"
#include "Shader/IShaderBuildModule.h"
#include "ShaderDependencyManifestStore.h"
#include "ShaderBuildSession.h"
#include "ShaderOutputCache.h"
#include "SlangShaderDependencyResolver.h"

namespace Durin
{
	namespace ShaderBuildPrivate
	{
		auto GetInitialMetalLibraryBuildPolicy(bool bForceRecompile, bool bCacheOnly) -> DerivedData::FBuildPolicy;
		auto GetRejectedCacheHitRetryPolicy(const DerivedData::FBuildCompleteParams& Completion,
			DerivedData::FBuildPolicy Policy, const DerivedData::IRequestOwner& Owner)
			-> std::optional<DerivedData::FBuildPolicy>;
	}

	// Module-owned compiler/cache state. Callers drain all work before destruction.
	class FShaderBuilder
	{
	public:
		// Optional compile hook for isolated concurrency tests.
		explicit FShaderBuilder(std::function<void(std::string_view)> InBeforeGeneratedCompile = {});

		explicit FShaderBuilder(std::shared_ptr<FShaderBuildService> InBuildService);

		~FShaderBuilder();

		auto GetBuildVersion() const -> uint64;

		auto GetCompilerEnvironmentIdentity() const -> const std::string&;

		auto BuildSourceDependencyManifest(
			std::string_view VirtualShaderPath,
			const FShaderCompileOptions& Options,
			std::vector<FShaderSourceDependencyFingerprint>& OutDependencies) -> FShaderOperationResult;

		auto BuildSourceTreeFingerprint(
			std::string_view VirtualShaderPath,
			const FShaderCompileOptions& Options,
			FShaderSourceDependencyFingerprint& OutFingerprint) -> FShaderOperationResult;
		auto BuildSourceTree(std::string_view VirtualShaderPath, const FShaderCompileOptions& Options)
			-> std::expected<std::shared_ptr<const FShaderSourceTree>, std::string>;
		auto ApplySourceChanges(const FShaderSourceChangeBatch& Changes) -> void;

		auto GetOrCompile(std::string_view VirtualShaderPath, const FShaderCompileOptions& Options) -> FShaderCompilerOutput;
		auto CompileMounted(std::string_view VirtualShaderPath, const FShaderCompileOptions& CompileOptions,
			FShaderBuildRequestOptions Options, FShaderBuildCompletion Completion)
			-> FShaderBuildHandle;

		auto GetStats() const -> FShaderBuildStats;

		auto GetOrCompileGenerated(const FGeneratedShaderCompileRequest& Request)
			-> FShaderCompilerOutput;
		auto CompileGenerated(FGeneratedShaderCompileRequest Request, FShaderBuildRequestOptions Options,
			FShaderBuildCompletion Completion) -> FShaderBuildHandle;
		auto Close() -> void;

	private:
		enum class ESourceKind { Mounted, Generated };
		struct FPreparedShaderBuild
		{
			std::shared_ptr<const FShaderSessionRecipe> Recipe;
			FXxHash128 OutputKey;
		};
		auto PrepareBuild(const std::shared_ptr<const FGeneratedShaderCompileRequest>& Request, ESourceKind Kind)
			-> std::expected<FPreparedShaderBuild, std::string>;
		auto PrepareMounted(const FGeneratedShaderCompileRequest& Request, FShaderCompileOptions& Options,
			const std::vector<FShaderMacroDefinition>& NormalizedMacros) -> std::expected<FResolvedShaderSources, std::string>;
		auto PrepareGenerated(const std::shared_ptr<const FGeneratedShaderCompileRequest>& Request, FShaderCompileOptions& Options,
			const std::vector<FShaderMacroDefinition>& NormalizedMacros) -> std::expected<FResolvedShaderSources, std::string>;
		auto CompileRequest(FGeneratedShaderCompileRequest Request, FShaderBuildRequestOptions Options,
			FShaderBuildCompletion Completion, ESourceKind SourceKind) -> FShaderBuildHandle;
		struct FAsyncState;
		std::shared_ptr<FAsyncState> Async;
		auto InitializeAsync() -> void;

		static constexpr size_t GMaximumSourceTreeFingerprintEntries = 128;
		static constexpr uint64 GMaximumSourceTreeSnapshotBytes = 32ull * 1024 * 1024;
		enum class ESourceTreeValidation { Current, RecheckKnownFiles, Reparse };
		struct FCachedSourceTree
		{
			std::shared_ptr<const FShaderSourceTree> Source;
			std::shared_ptr<const FShaderSourceArtifacts> Artifacts;
			uint64 SnapshotBytes = 0;
			ESourceTreeValidation Validation = ESourceTreeValidation::Current;
			std::shared_ptr<const FShaderSourceChangeBatch> PendingChanges;
		};
		auto ResolveSourceTree(const FShaderDependencyKey& Key, const FShaderCompileOptions& Options,
			const std::vector<FShaderMacroDefinition>& Macros, const FCachedSourceTree& Previous, bool bFresh)
			-> std::expected<FCachedSourceTree, std::string>;
		auto TryRefreshSourceTree(std::string_view VirtualShaderPath, const FShaderDependencyKey& Key,
			const FShaderSourceChangeBatch& Changes, const FCachedSourceTree& Previous,
			std::span<const FShaderMacroDefinition> Macros, FShaderMetaData& OutMetaData)
			-> std::shared_ptr<const FShaderSourceArtifacts>;

		auto CaptureExpectedSourceTree(const FShaderSourceTreeDescription& Tree, const FShaderCompileOptions& Options,
			bool bUseSnapshot) -> std::expected<std::shared_ptr<const FShaderSourceArtifacts>, std::string>;

		static auto ValidateGeneratedImports(
			std::span<const std::string> DependencyPaths,
			std::span<const std::string> AllowedImportVirtualPrefixes) -> FShaderOperationResult;

		auto ResolveSourceMetaData(
			std::string_view VirtualShaderPath,
			std::string_view SourceFilePath,
			const FShaderCompileOptions& EffectiveOptions,
			const std::vector<FShaderMacroDefinition>& NormalizedMacros,
			FShaderMetaData& OutMetaData, bool Fresh = false) -> FShaderOperationResult;

		std::shared_ptr<FShaderBuildService> BuildService;
		FSlangShaderDependencyResolver DependencyResolver;
		const std::string CompilerEnvironmentIdentity;
		FShaderDependencyManifestStore ManifestStore;
		FFileFingerprintCache FileFingerprintCache;
		std::mutex SourcePreparationMutex;
		std::unordered_map<FXxHash128, std::weak_ptr<std::mutex>> SourcePreparationLocks;
		FShaderOutputCache OutputCache;
		std::mutex SourceTreeFingerprintCacheMutex;
		std::shared_ptr<const FShaderSourceChangeBatch> LastSourceChanges;
		uint64 SourceTreeSnapshotBytes = 0;
		std::unordered_map<FXxHash128, FCachedSourceTree> SourceTreeFingerprintCache;
		std::atomic_uint64_t DependencyResolutions = 0;
		std::atomic_uint64_t ManifestHits = 0;
		std::atomic_uint64_t MemoryHits = 0;
		std::atomic_uint64_t DdcHits = 0;
		std::atomic_uint64_t Compilations = 0;
		std::atomic_uint64_t SourceTreeFingerprintHits = 0;
	};
}
