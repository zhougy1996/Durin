#pragma once

#include "Shader/ShaderCookedLibrary.h"

namespace Durin::Private
{
	auto MakeShaderRuntimeRequestMember(const FShaderType& Type) -> std::expected<FShaderRuntimeRequestMember, std::string>;
}
