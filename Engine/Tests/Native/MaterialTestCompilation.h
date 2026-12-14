#pragma once

#include "CoreMinimal.h"
#include "../../Source/Runtime/Engine/Private/Shader/ShaderCompilingManager.h"
#include "EngineTests/Private/Materials/MaterialProxyTestAccess.h"

namespace Durin::Testing
{
	// Synthetic graphs have no asset state ID.
	inline auto CompileMaterial(const MIR::FCompilerInput& Input, std::vector<FMaterialProgramDiagnostic>* Diagnostics = nullptr)
		-> std::shared_ptr<const FMaterialShaderMap>
	{
		auto Prepared = PrepareMaterialProgram(Input);
		if (!Prepared)
		{
			if (Diagnostics) *Diagnostics = std::move(Prepared.Diagnostics);
			return {};
		}
		auto Resource = FMaterialProxyTestAccess::SubmitForCook(Input, Prepared.Identity);
		Resource->FinishCompilation();
		if (Diagnostics)
		{
			const auto Errors = Resource->GetCompileDiagnostics();
			Diagnostics->assign(Errors.begin(), Errors.end());
		}
		return Resource->GetGameThreadShaderMap();
	}
}
