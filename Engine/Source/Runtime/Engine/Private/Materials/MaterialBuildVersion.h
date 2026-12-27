#pragma once

#include "CoreMinimal.h"

namespace Durin::MaterialBuildPrivate
{
	// Bump for changes to emission, entry analysis, identity or generated Slang, respectively.
	inline constexpr uint32 MaterialCompilerRevision = 31;
	inline constexpr uint32 GeneratorAlgorithmRevision = 42;
	// Request/result adaptation is independent of algorithms and cooked payloads.
	inline constexpr uint32 CompileAdapterVersion = 28;
}
