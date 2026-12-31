#pragma once

#include "ShaderFormat.h"
#include "CoreMinimal.h"
#include "RHIResources.h"
#include "ShaderCore.h"
#include "MetalShaderFormat.h"

namespace Durin
{
	// Test authoring state is finalized into owned generic bytes at each admission call.
	// Keeping it separate permits malformed-map tests without adding native fields to RHI.
	struct FMetalShaderFixture
	{
		const char* DebugName;
		EShaderFrequency Frequency;
		FByteView Code;
		FShaderTargetIdentity Target = MetalShaderTarget;
		EShaderCodeFormat CodeFormat = EShaderCodeFormat::MslSource;
		std::array<uint32, 3> ComputeThreadGroupSize{};
		const char* EntryPoint = "main";
		void SetEntryPoint(const char* Entry) { EntryPoint = Entry; }
		static auto Create(const char* Name, EShaderFrequency Stage, FByteView Code)
			-> FMetalShaderFixture { return {Name, Stage, Code}; }
		std::vector<FMetalShaderBinding> Bindings;
		FXxHash128 RemapIdentity{};
	};

	inline auto FinalizeMetalFixture(const FMetalShaderFixture& Fixture) -> std::expected<FShaderCode, std::string>
	{
		const auto& Desc = Fixture;
		FShaderStageBuilder Value;
		Value.Target = Desc.Target; Value.CodeFormat = Desc.CodeFormat;
		Value.Frequency = Desc.Frequency; Value.ComputeThreadGroupSize = Desc.ComputeThreadGroupSize;
		Value.BinaryEntryPoint = Desc.EntryPoint ? Desc.EntryPoint : "";
		Value.DebugName = Desc.DebugName ? Desc.DebugName : "";
		Value.Code = FSharedByteBuffer::Copy(Desc.Code);
		const auto Bytes = ShaderFormat::EncodeMetalMetadata(Desc.Frequency,
			{Fixture.Bindings, Fixture.RemapIdentity});
		if (Bytes) Value.PlatformData = *Bytes;
		const auto Stage = Desc.Frequency == EShaderFrequency::Vertex ? EShaderStageFlags::Vertex
			: Desc.Frequency == EShaderFrequency::Fragment ? EShaderStageFlags::Fragment : EShaderStageFlags::Compute;
		for (const auto& Binding : Fixture.Bindings)
		{
			if (Binding.SetIndex > 65535) continue;
			const auto Shape = Binding.Type == ERHIBindingType::Texture ? EShaderResourceShape::Texture2D
				: IsBufferBinding(Binding.Type) ? EShaderResourceShape::Buffer : EShaderResourceShape::Unknown;
			Value.Descriptors.push_back({Stage, Binding.SetIndex, Binding.BindingIndex, Binding.Type, Binding.Count, Shape});
		}
		return ShaderFormat::FinalizeShaderCode(std::move(Value));
	}
}
