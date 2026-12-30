#pragma once

#include "CoreMinimal.h"
#include "Shader/IShaderBuildModule.h"
#include "ShaderDependencyManifestStore.h"
#include "SlangShaderDependencyResolver.h"

namespace Durin
{
	// Owns discovery, reload and snapshot verification. Only portable dependencies
	// and the captured or deferred source data cross into the build session.
	class FShaderSourceResolver
	{
	public:
		explicit FShaderSourceResolver(std::string Environment) : CompilerEnvironmentIdentity(std::move(Environment)) {}
		auto Resolve(FShaderCompileOptions& Options, const FGeneratedShaderCompileRequest* Generated)
			-> std::expected<FShaderMetaData, std::string>;
		auto BuildSourceTreeFingerprint(
			std::string_view VirtualShaderPath,
			const FShaderCompileOptions& Options,
			FShaderSourceDependencyFingerprint& OutFingerprint) -> FShaderOperationResult;
		auto BuildSourceTree(std::string_view VirtualShaderPath, const FShaderCompileOptions& Options)
			-> std::expected<std::shared_ptr<const FShaderSourceTree>, std::string>;
		auto ApplySourceChanges(const FShaderSourceChangeBatch& Changes) -> void;

	private:
		static constexpr size_t GMaximumSourceTreeFingerprintEntries = 128;
		static constexpr uint64 GMaximumSourceTreeSnapshotBytes = 32ull * 1024 * 1024;
		struct FCachedSourceTree
		{
			std::shared_ptr<const FShaderSourceTree> Source;
			std::shared_ptr<const FShaderSourceArtifacts> Artifacts;
			uint64 SnapshotBytes = 0;
		};
		auto ResolveSourceTree(const FShaderCompileOptions& Options) -> std::expected<FCachedSourceTree, std::string>;
		auto ResolveRoot(const FShaderCompileOptions& Options) -> std::expected<FShaderMetaData, std::string>;
		auto Discover(const FShaderCompileOptions& Options, std::string_view Source = {}, std::string_view Hint = {})
			-> std::expected<FShaderMetaData, std::string>;
		auto ResolveGenerated(const FGeneratedShaderCompileRequest& Request, FShaderCompileOptions& Options)
			-> std::expected<FShaderMetaData, std::string>;
		auto CaptureExpectedSourceTree(const FShaderSourceTreeDescription& Tree, const FShaderCompileOptions& Options)
			-> std::expected<std::shared_ptr<const FShaderSourceArtifacts>, std::string>;

		FSlangShaderDependencyResolver DependencyResolver;
		const std::string CompilerEnvironmentIdentity;
		std::mutex SourcePreparationMutex;
		std::unordered_map<FXxHash128, std::weak_ptr<std::mutex>> SourcePreparationLocks;
		std::mutex SourceTreeFingerprintCacheMutex;
		std::shared_ptr<FShaderDependencyManifestStore> ManifestStore = std::make_shared<FShaderDependencyManifestStore>();
		uint64 SourceTreeSnapshotBytes = 0;
		std::unordered_map<FXxHash128, FCachedSourceTree> SourceTreeFingerprintCache;
	};
}
