#pragma once

#include "CoreMinimal.h"
#include "../../Source/Runtime/Engine/Private/Shader/ShaderCompilingManager.h"
#include "Materials/MaterialInterface.h"
#include "../../Source/Runtime/Engine/Private/Materials/MaterialTranslatedProgram.h"

namespace Durin::Testing
{
	// Synthetic graphs have no asset state ID.
	inline auto BeginCompileMaterial(MIR::FCompilerInput Input, std::vector<FMaterialProgramDiagnostic>* Diagnostics = nullptr)
		-> std::shared_ptr<FMaterialResource>
	{
		auto Prepared = PrepareMaterialProgram(Input);
		if (!Prepared)
		{
			if (Diagnostics) *Diagnostics = std::move(Prepared.Diagnostics);
			return {};
		}
		auto Layout = AcquireMaterialShaderMapLayout(Input.StaticProperties, Input.Environment, Input.IR.Domain);
		return FShaderCompilingManager::BeginMaterialCook(std::move(Input), Prepared.Identity, std::move(Layout));
	}

	inline auto CompileMaterial(const MIR::FCompilerInput& Input, std::vector<FMaterialProgramDiagnostic>* Diagnostics = nullptr)
		-> std::shared_ptr<const FMaterialShaderMap>
	{
		auto Resource = BeginCompileMaterial(Input, Diagnostics);
		if (!Resource) return {};
		Resource->FinishCompilation();
		if (Diagnostics)
		{
			const auto Errors = Resource->GetCompileDiagnostics();
			Diagnostics->assign(Errors.begin(), Errors.end());
		}
		return Resource->GetGameThreadShaderMap();
	}
}
