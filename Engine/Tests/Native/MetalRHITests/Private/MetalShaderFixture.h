#pragma once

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
		FXxHash128 Hash;
		FShaderTargetIdentity Target = MetalShaderTarget;
		EShaderCodeFormat CodeFormat = EShaderCodeFormat::Msl20Source;
		std::array<uint32, 3> ComputeThreadGroupSize{};
		const char* EntryPoint = "main";
		void SetEntryPoint(const char* Entry) { EntryPoint = Entry; }
		static auto Create(const char* Name, EShaderFrequency Stage, FByteView Code, FXxHash128 Hash)
			-> FMetalShaderFixture { return {Name, Stage, Code, Hash}; }
		std::vector<FMetalShaderBinding> Bindings;
		FXxHash128 RemapIdentity{};
	};

	inline auto FinalizeMetalFixture(const FRHIShaderCreateDesc& Desc) -> FRHIShaderCreateDesc { return Desc; }
	inline auto FinalizeMetalFixture(const FMetalShaderFixture& Fixture) -> FRHIShaderCreateDesc
	{
		const auto& Desc = Fixture;
		FShaderCode Value;
		Value.Target = Desc.Target; Value.CodeFormat = Desc.CodeFormat;
		Value.Frequency = Desc.Frequency; Value.ComputeThreadGroupSize = Desc.ComputeThreadGroupSize;
		Value.BinaryEntryPoint = Desc.EntryPoint ? Desc.EntryPoint : "";
		Value.DebugName = Desc.DebugName ? Desc.DebugName : "";
		Value.Code = FSharedByteBuffer::Copy(Desc.Code);
		Value.CodeHash = Desc.Hash;
		const auto Bytes = ShaderFormat::EncodeMetalMetadata(Desc.Frequency,
			{Fixture.Bindings, Fixture.RemapIdentity});
		if (Bytes) Value.PlatformData = *Bytes;
		const auto Stage = Desc.Frequency == EShaderFrequency::Vertex ? EShaderStageFlags::Vertex
			: Desc.Frequency == EShaderFrequency::Fragment ? EShaderStageFlags::Fragment : EShaderStageFlags::Compute;
		for (const auto& Binding : Fixture.Bindings)
		{
			if (Binding.SetIndex > 65535) continue;
			Value.Reflection.ResourceBindings.push_back({"", Stage, Binding.SetIndex, Binding.BindingIndex, Binding.Type, Binding.Count});
		}
		Value.ShaderIdentity = ShaderFormat::ComputeShaderIdentity(Value);
		return FRHIShaderCreateDesc{std::make_shared<const FShaderCode>(std::move(Value))};
	}
}
