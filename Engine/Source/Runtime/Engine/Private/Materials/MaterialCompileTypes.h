#pragma once
#include "CoreMinimal.h"
#include "Materials/MaterialProgramCompiler.h"
#include "Materials/MaterialShaderMap.h"
#include "Shader/ShaderCompilerCore.h"
#include "Materials/MaterialCompileLifecycle.h"

namespace Durin
{
	struct FMaterialTranslatedProgram;
	class FShaderBuildHandle;
}

namespace Durin::MaterialBuildPrivate
{
	inline auto MatchesDiagnosticOrigin(const MIR::FSource& Source, const FMaterialProgramDiagnostic& Diagnostic) -> bool
	{
		return Diagnostic.NodeId.IsValid() && Source.NodeId == Diagnostic.NodeId
			&& (!Diagnostic.PortId.IsValid() || Source.PortId == Diagnostic.PortId)
			&& Source.FunctionAssetPath == Diagnostic.FunctionAssetPath && Source.CallPath == Diagnostic.CallPath;
	}
}
