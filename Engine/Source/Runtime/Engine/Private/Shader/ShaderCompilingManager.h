#pragma once

#include "CoreMinimal.h"

#include "EngineAPI.h"
#include "Asset/AssetCompilingManager.h"
#include "../Materials/MaterialCompileTypes.h"
#include "Shader/ShaderBuildRequest.h"

namespace Durin
{
	class FObjectCacheContext;
	// Owns shader-map compilation, shared Shader jobs and asset-framework integration.
	class ENGINE_API FShaderCompilingManager final : public IAssetCompilingManager
	{
	public:
		static auto Get() -> FShaderCompilingManager&;
		~FShaderCompilingManager();
		auto PrepareJobs(std::vector<FGeneratedShaderCompileRequest> Jobs, uint64 MaximumOutputBytes,
			FShaderBuildRequestOptions Options, FShaderBuildCompletion Completion)
			-> FShaderBuildHandle;
		auto PrepareJobs(std::string_view Path, const FShaderCompileOptions& CompileOptions,
			FShaderBuildRequestOptions Options, FShaderBuildCompletion Completion)
			-> FShaderBuildHandle;
		// Accepts a job group prepared by this manager; repeated submission is inert.
		auto SubmitJobs(const FShaderBuildHandle& Jobs) -> void;
		// Explicit blocking startup/tool operations; rendering-thread calls fail.
		auto CompileGeneratedSync(const FGeneratedShaderCompileRequest& Job) -> FShaderCompilerOutput;
		auto CompileMountedSync(std::string_view Path, const FShaderCompileOptions& Options) -> FShaderCompilerOutput;
		auto FinishCompilation(const FShaderBuildHandle& Handle) -> EShaderBuildWaitResult;
		auto CancelAllCompilation() -> void;
		auto GetPeakJobStats() const -> std::pair<uint64, uint64>;

#if DURIN_WITH_EDITOR
		// Detached cook resources report submission errors and completion through their compile status.
		static auto BeginMaterialCook(MIR::FCompilerInput Input, FMaterialShaderMapId Id,
			std::shared_ptr<const FMaterialShaderMapLayout> Layout) -> std::shared_ptr<FMaterialResource>;
#endif

		// Wait for the worker. Consumers keep the result registered until delivery or cancellation.
		auto FinishCompilation(uint64 CompilingId) -> void;
		auto IsCompiling(uint64 CompilingId) const -> bool;

		auto Start() -> FAssetCompilerStartResult override;
		auto GetNumRemainingAssets() const -> uint64 override;
		auto ProcessAsyncTasks(const FAssetCompileProcessParams& Params) -> void override;
		auto FinishCompilationForObjects(std::span<DObject* const> Objects) -> void override;
		auto MarkCompilationAsCanceled(std::span<DObject* const> Objects) -> void override;
		auto FinishAllCompilation() -> void override;
		auto Shutdown() -> void override;
	private:
		friend class FMaterialShaderMap;
		friend class DMaterialInterface;
		friend struct FMaterial;
		friend ENGINE_API auto IsMaterialCompilationAcceptingRequests() -> bool;
		friend ENGINE_API auto GetMaterialCompilationStatistics() -> FMaterialCompilationStatistics;
		FShaderCompilingManager();
		struct FJobGroup;
		auto FinishShaderJobs() -> void;
		auto GetNumRemainingShaderJobs() const -> uint64;
		mutable std::mutex JobMutex;
		std::vector<std::weak_ptr<FJobGroup>> Groups;
		std::atomic_uint64_t PeakActiveJobs = 0, PeakOutputBytes = 0;
		std::atomic_bool Accepting = true;
		mutable std::mutex MaterialMutex;
#if DURIN_WITH_EDITOR
		// Content lookup ends at publication. ID lookup survives until the last consumer detaches.
		std::unordered_map<uint64, std::shared_ptr<FMaterialShaderMap>> CompilingShaderMaps;
		uint64 NextCompilingId = 1;
		std::unordered_map<FMaterialShaderMapId, uint64> CompilingPrograms;
#endif
		std::deque<uint64> ShaderMapsToUpdate;
		uint32 OutstandingMaterialConsumers = 0;
		FMaterialCompilationStatistics MaterialStatistics;
		auto IsAcceptingMaterialRequests() const -> bool;
		auto GetMaterialStatistics() const -> FMaterialCompilationStatistics;
		auto ProcessMaterialResults(uint32 MaximumCompletions,
			std::optional<std::chrono::steady_clock::time_point> Deadline, std::vector<FWeakObjectPtr>& CompiledAssets,
			const FMaterial* Resource = nullptr, FObjectCacheContext* Context = nullptr) -> void;
		auto RemoveCompilingDependency(const std::shared_ptr<FMaterial>& Resource, bool bCountCancellation = false) -> uint64;
		auto GetPendingShaderMapId(uint64 CompilingId) const -> FMaterialShaderMapId;
		auto RecordResidentHit() -> void;
		auto FinishResourceCompilation(const std::shared_ptr<const FMaterial>& Resource) -> void;
		auto CancelIfUnused(const std::shared_ptr<FMaterialShaderMap>& Compilation) -> void;
		auto CleanupFinishedShaderMaps() -> void;
		auto FinishMaterialCompilation() -> void;
		auto CancelMaterialCompilation() -> void;
		auto GetNumRemainingMaterialShaderMaps() const -> uint64;
		static auto LaunchTask(std::shared_ptr<FMaterialShaderMap> Compilation, std::function<void()> Work) -> void;
		static auto SubmitCompileJobs(const std::shared_ptr<FMaterialShaderMap>& Map,
			std::shared_ptr<FMaterialTranslatedProgram> Translation, const FMaterialShaderMap* Previous) -> void;
	};
}
