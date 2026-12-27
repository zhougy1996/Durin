#pragma once

#include "CoreMinimal.h"
#include "Shader/ShaderParameterMap.h"
#include "Shader/ShaderParameterSchema.h"

namespace Durin::Private
{
	auto BuildRegisteredShaderParameterSchema(const FShaderParametersMetadata& Metadata,
		std::vector<FShaderParameterHostBinding>& HostBindings) -> std::expected<FShaderParameterSchema, std::string>;

	auto BuildShaderParameterMapFromCanonicalSchema(const FShaderParameterSchema& Schema,
		EShaderFrequency Frequency, const FShaderReflectionData& Reflection)
		-> std::expected<FShaderParameterMap, std::string>;
}
