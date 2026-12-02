#pragma once

#include "CoreMinimal.h"
#include "Materials/MaterialCompileRequestKey.h"

#include "EngineAPI.h"
#include "Asset/AssetCompilingManager.h"
#include "Materials/MaterialCompileTypes.h"
#include "Shader/ShaderBuildRequest.h"

namespace Durin
{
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

		// Rejection returns a reason and never calls Completion. Accepted requests deliver one
		// bound result, including errors and cancellation. Completion may run on a worker
		// or inline before this function returns; prepare callback state before submission.
		auto CompileMaterial(std::shared_ptr<const MIR::FCompilerInput> Input, MaterialBuildPrivate::FMaterialProgramCompileOptions Options,
			std::function<void(FMaterialCompilerResult)> Completion)
			-> std::expected<MaterialBuildPrivate::FMaterialProgramCompileHandle, std::string>;
		auto CompileMaterial(const MIR::FCompilerInput& Input, MaterialBuildPrivate::FMaterialProgramCompileOptions Options,
			std::function<void(FMaterialCompilerResult)> Completion)
			-> std::expected<MaterialBuildPrivate::FMaterialProgramCompileHandle, std::string>;
		// Waits through this request's callback. Asset result application is a separate step.
		auto FinishCompilation(const MaterialBuildPrivate::FMaterialProgramCompileHandle& Handle) -> void;
		auto CancelCompilation(const MaterialBuildPrivate::FMaterialProgramCompileHandle& Handle) -> void;
		auto PrioritizeCompilation(const MaterialBuildPrivate::FMaterialProgramCompileHandle& Handle) -> void;
		// False for a completed request once its callback has returned.
		auto IsCompiling(const MaterialBuildPrivate::FMaterialProgramCompileHandle& Handle) const -> bool;

		auto Start() -> FAssetCompilerStartResult override;
		auto StopAdmission() -> void override;
		auto GetNumRemainingAssets() const -> uint64 override;
		auto ProcessAsyncTasks(const FAssetCompileProcessParams& Params) -> void override;
		auto FinishCompilationForObjects(std::span<DObject* const> Objects) -> void override;
		auto MarkCompilationAsCanceled(std::span<DObject* const> Objects) -> void override;
		auto FinishAllCompilation() -> void override;
		auto Shutdown() -> void override;
		auto CancelCompilation(FWeakObjectPtr Owner) -> bool;
	private:
		auto CacheMaterialShaders(std::shared_ptr<FMaterialCompileRequest> Request) -> void;
		friend class MaterialBuildPrivate::FMaterialCompilation;
		friend struct FMaterialCompileTestAccess;
		friend auto MaterialBuildPrivate::CompileMaterialInput(const MIR::FCompilerInput&) -> MaterialBuildPrivate::FMaterialBuildResult;
		friend auto MaterialBuildPrivate::GetMaterialProgramCompileStatsForTests() -> MaterialBuildPrivate::FMaterialProgramCompileStats;
		friend struct Private::FMaterialCompilationLifecycle;
		friend class DMaterialInterface;
		friend struct FMaterial;
		friend auto IsMaterialCompilationAcceptingRequests() -> bool;
		friend auto GetMaterialCompilationStatistics() -> FMaterialCompilationStatistics;
		FShaderCompilingManager();
		struct FJobGroup;
		auto FinishShaderJobs() -> void;
		auto GetNumRemainingShaderJobs() const -> uint64;
		mutable std::mutex JobMutex;
		std::vector<std::weak_ptr<FJobGroup>> Groups;
		std::atomic_uint64_t PeakActiveJobs = 0, PeakOutputBytes = 0;
		std::atomic_bool Accepting = true;
		std::atomic_uint64_t ProgramJoins = 0;
		mutable std::mutex MaterialMutex;
		std::vector<MaterialBuildPrivate::FMaterialProgramCompileHandle> CompilingShaderMaps;
#if DURIN_WITH_EDITOR
		uint64 NextCompilingId = 1;
		std::unordered_map<FMaterialShaderMapId, uint64> CompilingPrograms;
		std::unordered_map<uint64, MaterialBuildPrivate::FMaterialProgramCompileHandle> ActiveCompilations;
#endif
		std::unordered_map<FMaterialCompileRequestKey, MaterialBuildPrivate::FMaterialProgramCompileHandle> InFlightMaterialRequests;
		std::deque<FMaterialCompileResult> MaterialResults;
		struct FMaterialRequestAssociation { MaterialBuildPrivate::FMaterialProgramCompileHandle Request; std::shared_ptr<const FMaterialCompileRequest> Association; };
		std::unordered_map<std::shared_ptr<FMaterialResource>, FMaterialRequestAssociation> MaterialRequests;
		uint32 OutstandingMaterialConsumers = 0;
		FMaterialCompilationStatistics MaterialStatistics;
		auto IsAcceptingMaterialRequests() const -> bool;
		auto GetMaterialStatistics() const -> FMaterialCompilationStatistics;
		auto RaiseMaterialPriority(std::span<const FWeakObjectPtr> Owners = {}) -> void;
		auto PollMaterialCancellation() -> void;
		auto ProcessMaterialResults(uint32 MaximumCompletions,
			std::optional<std::chrono::steady_clock::time_point> Deadline, std::vector<FWeakObjectPtr>& CompiledAssets,
			const std::shared_ptr<FMaterialResource>& Resource = {}) -> void;
		auto CompleteMaterialRequests(const MaterialBuildPrivate::FMaterialProgramCompileHandle& Compilation, MaterialBuildPrivate::FMaterialBuildResult Build) -> void;
		auto CancelCompilation(FWeakObjectPtr Owner, bool bCountCancellation) -> bool;
		auto CancelCompilation(const std::shared_ptr<FMaterialResource>& Resource) -> void;
		auto RegisterMaterialRequest(const std::shared_ptr<FMaterialCompileRequest>& Request) -> void;
		auto RecordResidentHit() -> void;
		auto QueueMaterialResult(FMaterialCompileResult Result) -> void;
		auto FinishResourceCompilation(const std::shared_ptr<FMaterialResource>& Resource) -> void;
		auto DetachMaterialResourceLocked(const std::shared_ptr<FMaterialResource>& Resource, std::vector<MaterialBuildPrivate::FMaterialProgramCompileHandle>& CanceledRequests, bool bCountCancellation) -> bool;
		static auto MakeMaterialResult(const std::shared_ptr<FMaterialCompileRequest>& Request,
			const MaterialBuildPrivate::FMaterialBuildResult& Build,
			const MIR::FCompilerInput* DiagnosticInput = nullptr, bool Canceled = false) -> FMaterialCompileResult;
		auto FindProducerLocked(MaterialBuildPrivate::FMaterialProgramCompileHandle Request) const -> MaterialBuildPrivate::FMaterialProgramCompileHandle;
		enum class ECompileAction { UseRetained, Joined, Compile };
		struct FCompileAdmission
		{
			ECompileAction Action;
			std::shared_ptr<const FMaterialShaderMap> Retained;
		};
		auto AdmitShaderMap(MaterialBuildPrivate::FMaterialProgramCompileHandle Compilation) -> FCompileAdmission;
		auto FinalizeCompilation(MaterialBuildPrivate::FMaterialProgramCompileHandle Compilation, MaterialBuildPrivate::FMaterialBuildResult& Build,
			std::vector<MaterialBuildPrivate::FMaterialProgramCompileHandle>& Subscribers,
			std::function<void(MaterialBuildPrivate::FMaterialBuildResult)>& Completion) -> void;
		auto Submit(std::shared_ptr<const MIR::FCompilerInput> Input, MaterialBuildPrivate::FMaterialProgramCompileOptions Options,
			std::function<void(MaterialBuildPrivate::FMaterialBuildResult)> Completion,
			MaterialBuildPrivate::FMaterialProgramCompileHandle Compilation = {})
			-> std::expected<MaterialBuildPrivate::FMaterialProgramCompileHandle, std::string>;
		auto CleanupFinishedShaderMaps() -> void;
		auto FinishMaterialCompilation() -> void;
		auto CancelMaterialCompilation() -> void;
		auto GetNumRemainingMaterialShaderMaps() const -> uint64;
		static auto LaunchTask(MaterialBuildPrivate::FMaterialProgramCompileHandle Compilation, std::function<void()> Work) -> void;
		static auto SubmitCompileJobs(MaterialBuildPrivate::FMaterialProgramCompileHandle Compilation) -> void;
		static auto PollCancellation(MaterialBuildPrivate::FMaterialProgramCompileHandle Request) -> bool;
		static auto PollBuildCancellation(MaterialBuildPrivate::FMaterialProgramCompileHandle Compilation) -> bool;
	};
}
