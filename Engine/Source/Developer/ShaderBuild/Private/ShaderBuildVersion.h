#pragma once

#include "CoreMinimal.h"
#include "ShaderBuildAPI.h"

namespace Durin::ShaderBuildPrivate
{
	// Output-affecting revisions belong to the producer, not the runtime codecs.
	inline constexpr uint32 CompileAlgorithmRevision = 8;
	inline constexpr uint32 ReflectionAlgorithmRevision = 11;
	inline constexpr uint32 MetalTranslationAlgorithmRevision = 8;
	inline constexpr uint32 LibraryProductionRevision = 5;

	SHADERBUILD_API auto BuildVersion(std::string_view CompilerEnvironment) -> uint64;
}
