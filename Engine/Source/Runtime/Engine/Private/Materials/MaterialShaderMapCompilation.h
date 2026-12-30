#pragma once

#if DURIN_WITH_EDITOR
#include "DerivedDataRequestOwner.h"
#include "MaterialShaderMapCompileData.h"
#include "Materials/MaterialDiagnostic.h"
#include "Materials/MaterialShaderMap.h"
#include "Shader/ShaderCompilerCore.h"

namespace Durin
{
	class DMaterial;
	struct FMaterialShaderMapInputs;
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
		FMaterialShaderMapCompileData Translation;
		std::vector<FShaderCode> Code;
		std::vector<FMaterialProgramDiagnostic> Diagnostics;
		std::atomic_bool Canceled = false;

		FMaterialShaderMapCompilation(FMaterialShaderMapId Id, uint64 Serial) : ShaderMapId(Id), CompilingId(Serial) {}
		auto Start(const DMaterial& Source, FMaterialShaderMapInputs&& Inputs) -> void;
		auto Accept(size_t Index, FShaderCompilerResult Output) -> void;
		auto Complete() -> void;
		auto Assemble() -> std::shared_ptr<const FMaterialShaderMap>;
	private:
		auto Submit(std::vector<FGeneratedShaderCompileRequest> Jobs) -> void;
		auto Fail(std::string Error) -> void;
	};
}
#endif
