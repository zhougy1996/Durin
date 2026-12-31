#pragma once

#include "CoreMinimal.h"
#include "Shader/ShaderParameterSchema.h"

namespace Durin::Private
{
	auto RegisterShaderParameters(const FShaderParametersMetadata& Metadata)
		-> std::expected<FRegisteredShaderParameters, std::string>;
}
