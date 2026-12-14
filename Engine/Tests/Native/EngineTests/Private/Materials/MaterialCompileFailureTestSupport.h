#pragma once
#include "CoreMinimal.h"
#include "Asset/OfflinePreparation.h"
#include "Materials/MaterialInterface.h"
#include "MaterialProxyTestAccess.h"
#include "Materials/MaterialCompileTypes.h"
#include "Shader/ShaderCompilerCore.h"

namespace Durin::Testing
{
	inline auto FailMaterialCompilation(DMaterialInterface& Material) -> bool
	{
		MIR::FCompilerInput Invalid;
		Invalid.IR.Version = 0;
		Invalid.StaticProperties = Material.GetStaticProperties();
		if (!BuildDefaultMaterialCompilerEnvironment(Invalid.Environment)) return false;
		FScopedOfflinePreparation Offline;
		return !FMaterialProxyTestAccess::Submit(Material, std::move(Invalid))
			&& Material.GetMaterialCompileStatus().State == EMaterialCompileState::Failed;
	}
}
