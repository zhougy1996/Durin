#include "Shader/Shader.h"
#include "ShaderFormat.h"
#include "RHIResources.h"
#include "ShaderCore.h"

namespace Durin
{
	auto ShareShaderCode(const FShaderCode& Shader) -> std::shared_ptr<const FShaderCode>
	{
		if (!ShaderFormat::ValidateShaderCode(Shader)) return {};
		auto Published = Shader;
		Published.ShaderIdentity = ShaderFormat::ComputeShaderIdentity(Published);
		return std::make_shared<const FShaderCode>(std::move(Published));
	}

	auto MakeShaderCreateDesc(const FShaderCode& Shader) -> FRHIShaderCreateDesc
	{
		auto Code = ShareShaderCode(Shader);
		requiref(Code, "Invalid compiled shader '{}' entry '{}'", Shader.DebugName, Shader.SourceEntryPoint);
		return FRHIShaderCreateDesc{std::move(Code)};
	}

	auto MakeShaderCreateDesc(std::shared_ptr<const FShaderCode> Code) -> FRHIShaderCreateDesc
	{
		requiref(Code && !Code->Code.IsEmpty(), "Shader code owner must be valid");
		return FRHIShaderCreateDesc{std::move(Code)};
	}
}
