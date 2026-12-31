#pragma once

#include "CoreMinimal.h"

#if DURIN_WITH_EDITOR
#include "Modules/ModuleManager.h"
#include "RenderCoreAPI.h"
#include "Shader/ShaderCompilerCore.h"
#include "Shader/ShaderCookedLibrary.h"

namespace Durin
{
	class FShaderCompilingManager;
	// Invoked synchronously on the calling thread while each compiled map is alive.
	using FCompiledShaderMapSink = FShaderOperationResult (&)(const FShaderRuntimeRequest&, FXxHash128, const FShaderMapBase&);

	enum class EShaderBuildPriority : uint8 { High, Normal };
	struct FShaderBuildRequestOptions
	{
		EShaderBuildPriority Priority = EShaderBuildPriority::Normal;
		// Prepare on this thread. Shared work may still complete asynchronously.
		bool bInlineExecution = false;
		// Optional previously captured native producer provenance. This permits
		// exact native-action cache replay without probing an installed SDK.
		std::string NativeProducerIdentity;
		// Requires explicit provenance; a native miss/corrupt hit fails without tools.
		bool bNativeCacheOnly = false;
	};
	using FShaderBuildCompletion = std::function<void(FShaderCompilerResult)>;

	// Session adapter contracts, independent of producer algorithms and package codecs.
	struct FShaderCompileAdapterVersion
	{
		uint32 FunctionVersion = 0;
		uint32 ConstantsSchema = 0;
		uint32 OutputSchema = 0;
	};

	struct FShaderSourceChangeBatch
	{
		std::vector<std::string> Paths;
		bool bComplete = false;
		bool bContentOnly = false;
	};

	// The fingerprint and sorted, unique virtual dependency paths describe the same resolved closure.
	struct FShaderSourceTree
	{
		FShaderSourceDependencyFingerprint Fingerprint;
		std::vector<std::string> DependencyPaths;
	};

	// Owns every authoring-only Shader source, compiler, manifest, and DDC call.
	class IShaderBuildModule : public IModuleInterface
	{
	public:
		// Borrow the active implementation; consumers drain work before shutdown.
		RENDERCORE_API static auto Get() -> IShaderBuildModule*;
		// Nonzero opaque producer identity, stable until module shutdown; equality only.
		// Includes compiler dependencies and algorithms, independent of payload schemas.
		virtual auto GetBuildVersion() const -> uint64 = 0;
		virtual auto GetCompileAdapterVersion() const -> FShaderCompileAdapterVersion = 0;

	private:
		friend class FShaderCompilingManager;
		// Register the job before submission. Results may arrive inline.
		// Public callers submit through FShaderCompilingManager.
		virtual auto CompileMounted(const FShaderCompileOptions& CompileOptions, FShaderBuildRequestOptions Options,
			FShaderBuildCompletion Completion)
			-> void = 0;
		virtual auto CompileGenerated(FGeneratedShaderCompileRequest Request,
			FShaderBuildRequestOptions Options, FShaderBuildCompletion Completion)
			-> void = 0;
	public:
		virtual auto GetCompilerEnvironmentIdentity() -> std::string = 0;
		// Capture for exact native-library cache replay through request options.
		virtual auto GetNativeLibraryProducerIdentity() -> std::expected<std::string, std::string>
		{ return std::unexpected("Native shader producer identity is unavailable."); }
		// Target-specific producer provenance is captured before program/Cook reuse.
		// Source-only implementations explicitly reject native library production.
		virtual auto GetTargetProducerIdentity(const FShaderTargetIdentity& Target) -> std::expected<std::string, std::string>
		{
			if (Target == VulkanShaderTarget || Target == MetalShaderTarget) return GetCompilerEnvironmentIdentity();
			return std::unexpected("Native shader producer identity is unavailable.");
		}
		virtual auto BuildSourceTree(std::string_view VirtualShaderPath, const FShaderCompileOptions& Options)
			-> std::expected<std::shared_ptr<const FShaderSourceTree>, std::string> = 0;
		auto BuildSourceTreeFingerprint(
			std::string_view VirtualShaderPath,
			const FShaderCompileOptions& Options,
			FShaderSourceDependencyFingerprint& OutFingerprint) -> FShaderOperationResult
		{
			OutFingerprint = {};
			auto Tree = BuildSourceTree(VirtualShaderPath, Options);
			if (!Tree) return std::unexpected(std::move(Tree.error()));
			OutFingerprint = (*Tree)->Fingerprint;
			return {};
		}
		// Hashes stable mounted sources and compiler settings without retaining file bytes.
		virtual auto GetCookInputIdentity(std::string& OutIdentity, const std::function<bool()>& IsCancelled = {}) -> FShaderCompletion = 0;
		virtual auto CompileLibraryShaders(
			EShaderTargetPlatform Platform, EShaderTargetProfile Profile, FCompiledShaderMapSink OnCompiled,
			std::shared_ptr<const FShaderSourceArtifacts> Artifacts = {},
			const std::function<bool()>& IsCancelled = {}) -> FShaderCompletion = 0;
		// Game-thread reload consumer. An incomplete batch requires validating registered roots.
		// Drains the watcher and applies the batch to the source-tree cache before returning it.
		virtual auto TakeSourceChanges() -> FShaderSourceChangeBatch { return {}; }
		// Schedules one optional mounted-source query for startup.
		virtual auto StartSourceTreeWarmup(std::string_view VirtualShaderPath, FShaderCompileOptions Options) -> void {}
	};

	RENDERCORE_API auto GetShaderCookInputIdentity(
		std::string& OutIdentity,
		const std::function<bool()>& IsCancelled = {}) -> FShaderCompletion;

	RENDERCORE_API auto CompileCookedShaderMaps(EShaderTargetPlatform Platform, EShaderTargetProfile Profile,
		const std::function<bool()>& IsCancelled = {}) -> FShaderCompletion;
}
#endif
