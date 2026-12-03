#pragma once

#include "CoreMinimal.h"

#include "Materials/MaterialCompilationConfiguration.h"
#include "Materials/MaterialProgramCompiler.h"

namespace Durin::Testing
{
	struct FMaterialTestIdentity
	{
		FMaterialShaderMapId Map;
		FXxHash128 Content;
		auto operator==(const FMaterialTestIdentity&) const -> bool = default;
	};

	inline auto CaptureMaterialTestIdentity(const DMaterialInterface& Material) -> FMaterialTestIdentity
	{
		FMaterialCompilerEnvironment Environment;
		check(BuildDefaultMaterialCompilerEnvironment(Environment));
		auto Snapshot = SnapshotMaterialCompilerInput(Material, std::move(Environment));
		check(Snapshot);
		const auto Normalized = PrepareMaterialProgram(Snapshot.Snapshot->Input);
		check(Normalized);
		return {Normalized.Identity, Normalized.MaterialIdentity};
	}
}
