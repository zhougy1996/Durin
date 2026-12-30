#pragma once

#include "CoreMinimal.h"

#include "Shader/ShaderDiagnostics.h"

#include "ShaderCore.h"
#include "RenderCoreAPI.h"

namespace Durin { class FMemoryReader; class FMemoryWriter; struct FShaderStageBuilder; }

namespace Durin::ShaderCompiledOutput
{
	inline constexpr uint32 PayloadMagic = 0x44485344;
	inline constexpr uint32 PayloadSchemaVersion = 16;
	inline constexpr uint32 MaximumEntryPoints = 32;
	inline constexpr uint64 MaximumValueBytes = 256ull * 1024ull * 1024ull;

#if DURIN_WITH_EDITOR
	RENDERCORE_API auto WriteTarget(FMemoryWriter& Writer, const FShaderTargetIdentity& Target) -> void;
#endif
	RENDERCORE_API auto WriteInterface(FMemoryWriter& Writer, const FShaderCode& Shader) -> void;
	RENDERCORE_API auto ReadInterface(FMemoryReader& Reader, FShaderStageBuilder& Shader)
		-> std::expected<FXxHash128, std::string>;
	RENDERCORE_API auto ReadTarget(FMemoryReader& Reader, FShaderTargetIdentity& Target) -> bool;
}
