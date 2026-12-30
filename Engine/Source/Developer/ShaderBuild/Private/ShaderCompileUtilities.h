#pragma once

#include "CoreMinimal.h"

#include "ShaderDependencyManifestStore.h"
#include "Shader/ShaderCompilerCore.h"

namespace Durin
{
	class FFileFingerprintCache;

	namespace ShaderCompileUtilities
	{
		auto CaptureSourceArtifacts(const FShaderMetaData& MetaData)
			-> std::expected<std::shared_ptr<const FShaderSourceArtifacts>, std::string>;

		auto NormalizeMacros(const FShaderCompileOptions& Options, std::vector<FShaderMacroDefinition>& OutMacros) -> FShaderOperationResult;

		auto SourceTreeSignature(std::span<const FShaderPortableDependency> Dependencies) -> FXxHash128;

		auto BuildShaderMetaData(
			const std::vector<std::string>& InDependencyPaths,
			FFileFingerprintCache& FileFingerprintCache,
			FShaderMetaData& OutMetaData) -> FShaderOperationResult;

		auto BuildDependencyKey(const FShaderCompileOptions& Options, std::string_view SourceHint = {},
			std::string_view Generated = {}) -> FShaderDependencyKey;
	} // namespace ShaderCompileUtilities
} // namespace Durin
