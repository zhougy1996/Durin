#pragma once

#include "ShaderFormat.h"
#include "RHIResources.h"
#include "ShaderCore.h"

namespace Durin
{
	// Named synthetic inputs used by compiler and recording fixtures.
	struct FTestShaderParameter
	{
		std::string Name;
		EShaderStageFlags StageFlags = EShaderStageFlags::None;
		uint32 SetIndex = 0;
		uint32 BindingIndex = 0;
		ERHIBindingType Type = ERHIBindingType::UniformBuffer;
		uint32 ArraySize = 1;
		EShaderResourceShape ResourceShape = EShaderResourceShape::Unknown;
		uint32 ConstantBufferSize = 0;
		uint64 LayoutHash = 0;
		FShaderStaticUniformMember StaticUniform;
	};
	using FTestShaderParameters = std::vector<FTestShaderParameter>;
}

namespace Durin::Testing
{
	inline void SetTestParameters(FShaderCodeBuilder& Input, const FTestShaderParameters& Parameters)
	{
		const auto Stage = Input.Frequency == EShaderFrequency::Vertex ? EShaderStageFlags::Vertex
			: Input.Frequency == EShaderFrequency::Fragment ? EShaderStageFlags::Fragment : EShaderStageFlags::Compute;
		for (const auto& P : Parameters)
		{
			Input.ParameterNames.push_back(P.Name);
			Input.Descriptors.push_back({Stage, P.SetIndex, P.BindingIndex, P.Type, P.ArraySize,
				P.ResourceShape, P.ConstantBufferSize, P.LayoutHash, P.StaticUniform});
		}
	}

	// Recording tests use a SPIR-V header with a distinct fixture seed. No native submission.
	inline auto MakeTestShaderInput(EShaderFrequency Frequency, FXxHash128 Seed,
		FTestShaderParameters Parameters = {}) -> FShaderCodeBuilder
	{
		const std::array<uint32, 5> Words{0x07230203u, 0x00010500u, uint32(Seed.HashHigh), uint32(Seed.HashLow) + 1u, 0};
		FShaderCodeBuilder Input;
		Input.Frequency = Frequency;
		Input.SourceEntryPoint = "main";
		Input.Code = FSharedByteBuffer::Copy(std::as_bytes(std::span(Words)));
		if (Frequency == EShaderFrequency::Compute) Input.ComputeThreadGroupSize = {1, 1, 1};
		SetTestParameters(Input, Parameters);
		return Input;
	}

	inline auto MakeTestShaderCode(EShaderFrequency Frequency, FXxHash128 Seed,
		FTestShaderParameters Parameters = {}) -> FShaderCode
	{
		return ShaderFormat::FinalizeShaderCode(MakeTestShaderInput(Frequency, Seed, std::move(Parameters))).value();
	}
}
