#pragma once

#include "CoreMinimal.h"

#include "Shader/ShaderDiagnostics.h"

#include "Shader/ShaderCompilerCore.h"

namespace Durin { class FBinaryReader; }

namespace Durin::ShaderCompiledOutput
{
	inline constexpr uint32 PayloadMagic = 0x44485344;
	inline constexpr uint32 PayloadSchemaVersion = 16;
	inline constexpr uint32 MaximumEntryPoints = 32;
	inline constexpr uint64 MaximumValueBytes = 256ull * 1024ull * 1024ull;

	// Session options, shared outputs and cooked payloads share this field order.
	template<class TWriter>
	auto WriteTarget(TWriter& Writer, const FShaderTargetIdentity& Target) -> void
	{
		Writer.WriteU32(uint32(Target.Platform));
		Writer.WriteU32(uint32(Target.Backend));
		Writer.WriteU32(uint32(Target.IntermediateFormat));
		Writer.WriteU32(uint32(Target.OutputFormat));
		Writer.WriteU64(Target.SettingsDigest.HashLow);
		Writer.WriteU64(Target.SettingsDigest.HashHigh);
	}
	RENDERCORE_API auto WriteInterface(FBinaryWriter& Writer, const FShaderCode& Shader) -> void;
	RENDERCORE_API auto ReadInterface(FBinaryReader& Reader, FShaderStageBuilder& Shader)
		-> std::expected<FXxHash128, std::string>;
	RENDERCORE_API auto ReadTarget(FBinaryReader& Reader, FShaderTargetIdentity& Target) -> bool;

	enum class ECodeStorage : uint32 { Inline, Shared };
	RENDERCORE_API auto Encode(
		const FShaderCompileOptions& Options,
		const FShaderCompilerResult& Output,
		FByteBuffer& OutBytes, ECodeStorage Storage = ECodeStorage::Inline) -> FShaderOperationResult;
	RENDERCORE_API auto Decode(
		FByteView Bytes,
		const FShaderCompileOptions& Options,
		FShaderCompilerResult& OutOutput) -> FShaderOperationResult;
	RENDERCORE_API auto DecodeMetadata(FByteView Bytes, const FShaderCompileOptions& Options,
		std::vector<FShaderCode>& OutStages) -> FShaderOperationResult;
}
