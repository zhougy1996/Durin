#pragma once

#include "CoreMinimal.h"
#include "Shader/ShaderParameterMap.h"
#include "Shader/ShaderParameterSchema.h"

namespace Durin::Private
{
	auto BuildRegisteredShaderParameterSchema(const FShaderParametersMetadata& Metadata,
		std::vector<FShaderParameterHostBinding>& HostBindings) -> std::expected<FShaderParameterSchema, std::string>;
}
