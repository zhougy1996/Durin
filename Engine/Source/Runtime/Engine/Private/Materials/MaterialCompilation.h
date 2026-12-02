#pragma once

#include "CoreMinimal.h"
#include "Materials/MaterialCompileRequestKey.h"
#include "Materials/MaterialCompileTypes.h"
#include "Threading/TaskRuntime.h"
#if DURIN_WITH_EDITOR
#include "DerivedDataRequestOwner.h"
#endif

namespace Durin::MaterialBuildPrivate
{
	// Request lifetime and scheduling state never become part of the published map.
	class FMaterialCompilation final
	{
	public:
		ENGINE_API FMaterialCompilation();
		ENGINE_API ~FMaterialCompilation();
		FMaterialShaderMapId ShaderMapId;
		auto GetShaderMapId() const -> FMaterialShaderMapId
		{
#if DURIN_WITH_EDITOR
			std::lock_guard Lock(Mutex);
#endif
			return ShaderMapId;
		}
		Tasks::FCancellationToken Cancellation;
		std::function<bool()> IsCancellationRequested;
		std::mutex CancellationMutex;

		std::shared_ptr<const FMaterialShaderMap> PreviousShaderMap;
		std::shared_ptr<const FMaterialShaderMap> ResidentShaderMap;
		bool bReusePreviousTranslation = false;
		std::shared_ptr<const FResolvedMaterialShaders> Selection;
		std::shared_ptr<const FMaterialTranslationInput> EncodedInput;
		FMaterialCompileRequestKey RequestKey;
		// Mutable working map. The shader jobs produce a separate immutable rendering result.
		std::shared_ptr<FMaterialShaderMap> CompilingShaderMap;
		std::shared_ptr<const MIR::FCompilerInput> DiagnosticInput;
#if DURIN_WITH_EDITOR
		static auto Start(std::shared_ptr<FMaterialCompilation> Compilation) -> void;
		static auto ProcessTranslation(std::shared_ptr<FMaterialCompilation> Compilation, FMaterialTranslatedProgram Translation) -> void;
		static auto CompleteCompilation(std::shared_ptr<FMaterialCompilation> Compilation, FMaterialBuildResult Build) -> void;
		// Protected by the manager's MaterialMutex. Shared by all subscribers to this build.
		ENGINE_API auto GetCompilingId() const -> uint64;
		mutable std::mutex Mutex;
		std::shared_ptr<DerivedData::FRequestOwner> Owner;
		std::shared_ptr<DerivedData::FRequestOwner> BuildOwner;
		Tasks::FCancellationToken BuildCancellation;
		std::vector<std::shared_ptr<FMaterialCompilation>> CompileDependencies;
		std::shared_ptr<FShaderBuildHandle> ShaderJobs;
		std::shared_ptr<const MIR::FCompilerInput> Input;
		std::vector<FMaterialTranslationSource> Sources;
		std::function<void(FMaterialBuildResult)> Completion;
		std::unique_ptr<FMaterialTranslatedProgram> Translation;
		std::chrono::steady_clock::time_point CompilationBegin;
		bool ResultReady = false, Inline = false;
#endif
	};
}
