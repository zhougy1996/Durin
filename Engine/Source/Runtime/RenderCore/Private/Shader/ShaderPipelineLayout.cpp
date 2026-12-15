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
		return MakeShaderCreateDesc(ShareShaderCode(Shader));
	}

	auto MakeShaderCreateDesc(std::shared_ptr<const FShaderCode> Code) -> FRHIShaderCreateDesc
	{
		requiref(Code && !Code->Code.IsEmpty(), "Shader code owner must be valid");
		auto Desc = FRHIShaderCreateDesc::Create(Code->DebugName.empty() ? nullptr : Code->DebugName.c_str(),
			Code->Frequency, Code->Code.GetBytes(), Code->CodeHash);
		Desc.SetEntryPoint(Code->BinaryEntryPoint.c_str());
		Desc.Target = Code->Target; Desc.CodeFormat = Code->CodeFormat;
		Desc.ComputeThreadGroupSize = Code->ComputeThreadGroupSize;
		Desc.ShaderIdentity = Code->ShaderIdentity;
		Desc.CodeOwner = std::move(Code);
		return Desc;
	}

	auto BuildPipelineLayoutFromShaders(
		std::span<const FShaderCode> CompiledShaders,
		FPipelineLayoutDesc& OutPipelineLayout) -> FShaderOperationResult
	{
		std::vector<FShaderReflectionData> ReflectionData;
		ReflectionData.reserve(CompiledShaders.size());
		for (const FShaderCode& CompiledShader : CompiledShaders)
		{
			ReflectionData.push_back(CompiledShader.Reflection);
		}

		return BuildPipelineLayoutFromReflection(ReflectionData, OutPipelineLayout);
	}

}
