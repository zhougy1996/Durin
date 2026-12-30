#pragma once

#if DURIN_WITH_EDITOR
#include "DerivedDataRequestOwner.h"
#include "MaterialTranslatedProgram.h"
#include "Materials/MaterialShaderMap.h"
#include "Shader/ShaderCompilerCore.h"

namespace Durin
{
	struct FMaterialCachedExpressionData;

	// One authored identity may have several independent game-thread consumers.
	struct FMaterialShaderMapCompilation : std::enable_shared_from_this<FMaterialShaderMapCompilation>
	{
		const FMaterialShaderMapId ShaderMapId;
		const uint64 CompilingId;
		DerivedData::FRequestOwner Owner;
		struct FDependency
		{
			std::shared_ptr<FMaterial> Resource;
			std::weak_ptr<const FMaterialCachedExpressionData> Preview;
		};
		std::vector<FDependency> Consumers;
		// Only the game thread replaces the published snapshot.
		std::shared_ptr<const FMaterialShaderMap> Result;
		FMaterialTranslatedProgram Translation;
		std::vector<FShaderCode> Code;
		std::vector<FMaterialProgramDiagnostic> Diagnostics;
		std::atomic_bool Canceled = false;
		bool Finished = false;
		bool Queued = false;

		FMaterialShaderMapCompilation(FMaterialShaderMapId Id, uint64 Serial) : ShaderMapId(Id), CompilingId(Serial) {}
		auto Start(const DMaterial& Source, FMaterialShaderMapInputs&& Inputs) -> void;
		auto Accept(size_t Index, FShaderCompilerResult Output, bool MoreJobs) -> void;
		auto Complete() -> void;
		auto Assemble(std::span<const FShaderCode> Available, bool Final)
			-> std::shared_ptr<const FMaterialShaderMap>;
	private:
		auto QueueUpdate() -> void;
		auto Compile(const MIR::FBuildResult& Graph, FMaterialShaderMapInputs& Inputs) -> void;
		auto Fail(std::string Error) -> void;
	};
}
#endif
