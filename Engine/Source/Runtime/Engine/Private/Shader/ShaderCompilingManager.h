#pragma once

#include "CoreMinimal.h"

#if DURIN_WITH_EDITOR
#include "EngineAPI.h"
#include "Asset/AssetCompilingManager.h"
#include "Materials/MaterialShaderMap.h"
#include "Materials/MaterialDiagnostic.h"
#include "Materials/MaterialCompileLifecycle.h"
#include "Shader/ShaderCompilerCore.h"
#include "Shader/ShaderParameterSchema.h"
#include "Shader/IShaderBuildModule.h"

namespace Durin
{
	class DMaterial;
	class DMaterialInterface;
	struct FShaderRuntimeRequest;
	struct FMaterialShaderMapInputs;
	struct FMaterialShaderMapLayout;
	struct FMaterialShaderEntryDescriptor;
	namespace MIR { struct FBuildResult; }
	struct FMaterialCachedExpressionData;
	class FShaderType;
	// Coordinates Engine requests and delivers completed maps to their consumers.
	class ENGINE_API FShaderCompilingManager final : public IAssetCompilingManager
	{
	public:
		static auto Get() -> FShaderCompilingManager&;
		~FShaderCompilingManager();
		void CancelAndDrainShaderMaps();
		void CompileGlobalShaders(std::span<const FShaderRuntimeRequest> Requests);
		// Startup and tool hosts join synchronous calls before unloading ShaderBuild.
		auto CompileGeneratedSync(const FGeneratedShaderCompileRequest& Job) -> FShaderCompilerResult;
		auto CompileMountedSync(const FShaderCompileOptions& Options) -> FShaderCompilerResult;

		auto Start() -> FAssetCompilerStartResult override;
		auto GetNumRemainingAssets() const -> uint64 override;
		auto ProcessAsyncTasks(const FAssetCompileProcessParams& Params) -> void override;
		auto FinishCompilationForObjects(std::span<DObject* const> Objects) -> void override;
		auto MarkCompilationAsCanceled(std::span<DObject* const> Objects) -> void override;
		auto FinishAllCompilation() -> void override;
		auto Shutdown() -> void override;
	private:
		friend class DMaterialInterface;
		friend struct FMaterial;
		// Waiting for a worker leaves its result available to consumers until delivery or cancellation.
		auto FinishCompilation(uint64 CompilingId) -> void;
		auto IsCompiling(uint64 CompilingId) const -> bool;
		FShaderCompilingManager() = default;
		struct FGlobalShaderJobs
		{
			struct FSection
			{
				std::string Name;
				std::vector<const FShaderType*> Types;
				FShaderCompilerResult Output;
			};
			FShaderTargetIdentity Target;
			std::vector<FSection> Jobs;
			uint64 Revision = 0;
		};
		struct FMaterialJobs
		{
			// The immutable layout owns the keys and descriptors until delivery.
			struct FJob
			{
				const FMaterialShaderEntryDescriptor* Descriptor;
				FShaderMapKey Key;
				FXxHash128 Signature;
				bool bUsesMaterialTime;
				FShaderCompilerResult Output;
			};
			std::unique_ptr<FMaterialShaderMap> Map;
			std::shared_ptr<const FMaterialShaderMapLayout> Layout;
			std::vector<FShaderParameterField> Fields;
			std::vector<FJob> Jobs;
		};
		struct FDependency
		{
			std::shared_ptr<FMaterial> Resource;
			std::weak_ptr<const FMaterialCachedExpressionData> Preview;
		};
		struct FShaderMapJobs
		{
			std::variant<FMaterialJobs, FGlobalShaderJobs> Owner;
			std::vector<FDependency> Consumers;
			std::vector<FMaterialProgramDiagnostic> Diagnostics;
			// Translation owns the batch until its complete set of jobs is registered.
			std::optional<size_t> NumPendingJobs;
			EShaderBuildPriority Priority = EShaderBuildPriority::Normal;
			bool Discard = false;
			bool IsComplete() const { return NumPendingJobs == 0; }
			bool IsGlobal() const { return std::holds_alternative<FGlobalShaderJobs>(Owner); }
		};
		struct FCompileJob
		{
			uint64 Id;
			size_t Index;
			std::variant<FGeneratedShaderCompileRequest, FShaderCompileOptions> Input;
		};
		mutable std::mutex CompileQueueMutex;
		std::condition_variable CompilationChanged;
		std::map<uint64, FShaderMapJobs> ShaderMapJobs;
		std::unordered_map<FMaterialShaderMapId, uint64> CompilingMaterials;
		std::list<FCompileJob> UrgentJobs, NormalJobs;
		size_t ActiveJobs = 0;
		uint64 NextCompilingId = 1;
		bool bShuttingDown = false;

		static auto TranslateMaterialJobs(uint64 Id, FMaterialJobs& Material, const MIR::FBuildResult& Graph,
			FMaterialShaderMapInputs&& Inputs) -> std::expected<std::list<FCompileJob>, std::string>;
		static auto FinalizeMaterial(FMaterialJobs& Material,
			std::vector<FMaterialProgramDiagnostic>& Diagnostics) -> EShaderBuildStatus;
		void StartMaterialCompilation(uint64 Id, FMaterialJobs& Material, const DMaterial& Source, FMaterialShaderMapInputs&& Inputs);
		void FailMaterialTranslation(uint64 Id, std::vector<FMaterialProgramDiagnostic> Diagnostics);
		void SubmitMaterialJobs(uint64 Id, std::list<FCompileJob> Jobs);
		void RunPendingJobs();
		void ProcessFinishedJob(uint64 Id, size_t Index, FShaderCompilerResult Output);
		void CancelJobsLocked(uint64 Id);
		void RetireIfCompleteLocked(uint64 Id);
		void BlockOnAllShaderMapCompletion();
		static void PublishGlobal(FShaderMapJobs Batch);
		auto FindOrBeginShaderMap(const std::shared_ptr<FMaterial>& Resource,
			const DMaterial& Source, FMaterialShaderMapInputs&& Inputs)
			-> std::shared_ptr<const FMaterialShaderMap>;
		struct FResults
		{
			std::vector<FWeakObjectPtr> CompiledAssets;
			std::unordered_set<DMaterialInterface*> Changed;
			void Publish();
		};
		auto ProcessAsyncResults(uint32 MaximumCompletions,
			std::optional<std::chrono::steady_clock::time_point> Deadline, FResults& Results,
			const FMaterial* Resource = nullptr) -> void;
		auto RemoveCompilingDependency(const std::shared_ptr<FMaterial>& Resource) -> uint64;
		auto IsCompilingMap(uint64 CompilingId, FMaterialShaderMapId MapId) const -> bool;
		auto FinishResourceCompilation(const FMaterial& Resource, FResults& Results) -> void;
	};
}
#endif
