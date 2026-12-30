#pragma once

#include "CoreMinimal.h"

#if DURIN_WITH_EDITOR
#include "EngineAPI.h"
#include "Asset/AssetCompilingManager.h"
#include "Materials/MaterialProgramCompiler.h"
#include "Materials/MaterialShaderMap.h"
#include "Materials/MaterialCompileLifecycle.h"
#include "Shader/ShaderBuildRequest.h"

namespace Durin
{
	class DMaterial;
	struct FMaterialShaderMapInputs;
	class FObjectCacheContext;
	struct FMaterialShaderMapCompilation;
	namespace DerivedData { class FRequestOwner; }
	// Coordinates Engine requests and delivers completed maps to their consumers.
	class ENGINE_API FShaderCompilingManager final : public IAssetCompilingManager
	{
	public:
		static auto Get() -> FShaderCompilingManager&;
		~FShaderCompilingManager();
		auto SubmitMounted(std::string_view Path, const FShaderCompileOptions& CompileOptions,
			EShaderBuildPriority Priority, FShaderBuildCompletion Completion) -> FShaderBuildHandle;
		// Explicit blocking startup/tool operations; rendering-thread calls fail.
		auto CompileGeneratedSync(const FGeneratedShaderCompileRequest& Job) -> FShaderCompilerResult;
		auto CompileMountedSync(std::string_view Path, const FShaderCompileOptions& Options) -> FShaderCompilerResult;

		auto Start() -> FAssetCompilerStartResult override;
		auto GetNumRemainingAssets() const -> uint64 override;
		auto ProcessAsyncTasks(const FAssetCompileProcessParams& Params) -> void override;
		auto FinishCompilationForObjects(std::span<DObject* const> Objects) -> void override;
		auto MarkCompilationAsCanceled(std::span<DObject* const> Objects) -> void override;
		auto FinishAllCompilation() -> void override;
		auto Shutdown() -> void override;
	private:
		struct FMaterialShaderJobs;
		friend struct FMaterialShaderMapCompilation;
		friend class DMaterialInterface;
		friend struct FMaterial;
		friend ENGINE_API auto IsMaterialCompilationAcceptingRequests() -> bool;
		// Waiting for a worker leaves its result available to consumers until delivery or cancellation.
		auto FinishCompilation(uint64 CompilingId) -> void;
		auto IsCompiling(uint64 CompilingId) const -> bool;
		FShaderCompilingManager();
		std::unique_ptr<DerivedData::FRequestOwner> Submissions;
		auto FinishShaderJobs() -> void;
		auto PendingShaderJobs() const -> std::vector<std::shared_ptr<IShaderBuildRequest>>;
		mutable std::mutex JobMutex;
		std::vector<std::weak_ptr<IShaderBuildRequest>> Jobs;
		std::atomic_bool Accepting = true;
		// Transactions outlive publication until the last consumer detaches.
		std::unordered_map<uint64, std::shared_ptr<FMaterialShaderMapCompilation>> CompilingShaderMaps;
		uint64 NextCompilingId = 1;
		std::deque<uint64> ShaderMapsToUpdate;
		auto FindOrBeginShaderMap(const std::shared_ptr<FMaterial>& Resource,
			const DMaterial& Source, FMaterialShaderMapInputs&& Inputs)
			-> std::shared_ptr<const FMaterialShaderMap>;
		auto IsAcceptingMaterialRequests() const -> bool;
		auto ProcessMaterialResults(uint32 MaximumCompletions,
			std::optional<std::chrono::steady_clock::time_point> Deadline, std::vector<FWeakObjectPtr>& CompiledAssets,
			const FMaterial* Resource = nullptr, FObjectCacheContext* Context = nullptr) -> void;
		auto RemoveCompilingDependency(const std::shared_ptr<FMaterial>& Resource) -> uint64;
		auto GetPendingShaderMapId(uint64 CompilingId) const -> FMaterialShaderMapId;
		auto FinishResourceCompilation(const std::shared_ptr<const FMaterial>& Resource) -> void;
		auto CleanupFinishedShaderMaps() -> void;
		auto FinishMaterialCompilation() -> void;
		auto GetNumRemainingMaterialCompilations() const -> uint64;
	};
}
#endif
