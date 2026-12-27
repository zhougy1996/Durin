#pragma once

#include "CoreMinimal.h"
#include "Shader/ShaderParameterSchema.h"

namespace Durin::Private
{
	auto RegisterShaderParameters(const FShaderParametersMetadata& Metadata,
		FResolveShaderStaticUniform ResolveStaticUniform = nullptr)
		-> std::expected<FRegisteredShaderParameters, std::string>;
}
