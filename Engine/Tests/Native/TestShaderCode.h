#pragma once

#include "ShaderFormat.h"
#include "RHIResources.h"
#include "ShaderCore.h"

namespace Durin::Testing
{
	// Recording tests use a SPIR-V header with a distinct fixture seed. No native submission.
	inline auto MakeTestShaderCode(EShaderFrequency Frequency, FXxHash128 Seed,
		FShaderReflectionData Reflection = {}) -> FShaderCode
	{
		const std::array<uint32, 5> Words{0x07230203u, 0x00010500u, uint32(Seed.HashHigh), uint32(Seed.HashLow) + 1u, 0};
		FShaderCodeBuilder Input;
		Input.Frequency = Frequency;
		Input.SourceEntryPoint = "main";
		Input.Code = FSharedByteBuffer::Copy(std::as_bytes(std::span(Words)));
		if (Frequency == EShaderFrequency::Compute) Input.ComputeThreadGroupSize = {1, 1, 1};
		Input.Reflection = std::move(Reflection);
		const auto Stage = Frequency == EShaderFrequency::Vertex ? EShaderStageFlags::Vertex
			: Frequency == EShaderFrequency::Fragment ? EShaderStageFlags::Fragment : EShaderStageFlags::Compute;
		for (auto& Binding : Input.Reflection.ResourceBindings)
			Binding.StageFlags = Stage;
		Input.Reflection.StaticSlotLayoutId = FRHIShaderStaticSlotLayout::ExpectedIdForReflection(Input.Reflection);
		return ShaderFormat::FinalizeShaderCode(std::move(Input)).value();
	}
}
