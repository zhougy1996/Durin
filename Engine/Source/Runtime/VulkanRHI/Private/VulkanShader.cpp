#include "ShaderCore.h"
#include "Backend/RHICreation.h"
#include "VulkanShader.h"

#include "RHICommandList.h"
#include "VulkanDynamicRHI.h"
#include "VulkanDevice.h"
#include "VulkanRHIPrivate.h"

namespace Durin::VulkanRHI
{
	namespace
	{
		constexpr uint32 GSpirvMagic = 0x07230203u;
		constexpr uint16 GSpirvOpEntryPoint = 15u;
		constexpr uint16 GSpirvOpVariable = 59u;
		constexpr uint16 GSpirvOpDecorate = 71u;
		constexpr uint32 GSpirvExecutionModelVertex = 0u;
		constexpr uint32 GSpirvStorageClassInput = 1u;
		constexpr uint32 GSpirvDecorationBuiltIn = 11u;
		constexpr uint32 GSpirvDecorationLocation = 30u;

		auto SpirvStringWordCount(std::span<const uint32> Words) -> size_t
		{
			for (size_t WordIndex = 0; WordIndex < Words.size(); ++WordIndex)
			{
				const uint32 Word = Words[WordIndex];
				for (size_t ByteIndex = 0; ByteIndex < sizeof(uint32); ++ByteIndex)
				{
					if (((Word >> (ByteIndex * 8u)) & 0xffu) == 0u)
						return WordIndex + 1u;
				}
			}
			return 0u;
		}

		auto ReflectVertexInputLocations(
			std::span<const uint32> Words,
			std::unordered_set<uint32>& OutLocations) -> bool
		{
			OutLocations.clear();
			if (Words.size() < 5u || Words[0] != GSpirvMagic) return false;

			std::unordered_set<uint32> EntryPointInterfaces;
			std::unordered_set<uint32> InputVariables;
			std::unordered_set<uint32> BuiltIns;
			std::unordered_map<uint32, uint32> Locations;
			bool bFoundVertexEntryPoint = false;
			for (size_t Offset = 5u; Offset < Words.size();)
			{
				const uint32 Instruction = Words[Offset];
				const uint16 WordCount = static_cast<uint16>(Instruction >> 16u);
				const uint16 Opcode = static_cast<uint16>(Instruction & 0xffffu);
				if (WordCount == 0u || Offset + WordCount > Words.size())
					return false;

				const std::span<const uint32> Operands = Words.subspan(
					Offset + 1u, WordCount - 1u);
				if (Opcode == GSpirvOpEntryPoint && Operands.size() >= 3u
					&& Operands[0] == GSpirvExecutionModelVertex)
				{
					const size_t NameWords = SpirvStringWordCount(Operands.subspan(2u));
					if (NameWords == 0u || 2u + NameWords > Operands.size())
						return false;
					bFoundVertexEntryPoint = true;
					for (const uint32 Id : Operands.subspan(2u + NameWords))
						EntryPointInterfaces.insert(Id);
				}
				else if (Opcode == GSpirvOpVariable && Operands.size() >= 3u
					&& Operands[2] == GSpirvStorageClassInput)
				{
					InputVariables.insert(Operands[1]);
				}
				else if (Opcode == GSpirvOpDecorate && Operands.size() >= 2u)
				{
					if (Operands[1] == GSpirvDecorationLocation
						&& Operands.size() >= 3u)
						Locations.insert_or_assign(Operands[0], Operands[2]);
					else if (Operands[1] == GSpirvDecorationBuiltIn)
						BuiltIns.insert(Operands[0]);
				}
				Offset += WordCount;
			}

			if (!bFoundVertexEntryPoint) return false;
			for (const uint32 Id : EntryPointInterfaces)
			{
				if (!InputVariables.contains(Id)) continue;
				if (const auto Location = Locations.find(Id);
					Location != Locations.end())
				{
					OutLocations.insert(Location->second);
				}
				else if (!BuiltIns.contains(Id))
				{
					OutLocations.clear();
					return false;
				}
			}
			return true;
		}
	}

	FVulkanShader::FVulkanShader(FVulkanDevice& InDevice, const FShaderCode& InCreateDesc, vk::Result& OutResult)
		: FRHIShader(InCreateDesc)
		, Device(InDevice)
	{
		const auto& Shader = InCreateDesc.GetMetadata();
		Bindings.reserve(Shader.Reflection.ResourceBindings.size());
		for (const auto& Resource : Shader.Reflection.ResourceBindings)
			Bindings.push_back({Resource.SetIndex, Resource.BindingIndex, Resource.ArraySize, Resource.Type, Resource.StageFlags});
		std::ranges::sort(Bindings, {}, &FDescriptorBinding::Address);
		vk::ShaderModuleCreateInfo createInfo;
		// The shader code is expected to be in SPIR-V bytecode format, which is a binary format where each instruction is 4 bytes (32 bits) long. Therefore, the size of the code should be a multiple of 4 bytes.
		check(InCreateDesc.GetCode().size() % sizeof(uint32) == 0);
		std::span Code = {
			reinterpret_cast<const uint32*>(InCreateDesc.GetCode().data()),
			InCreateDesc.GetCode().size() / sizeof(uint32)
		};
		if (Shader.Frequency == EShaderFrequency::Vertex)
		{
			bHasReflectedVertexInputs = ReflectVertexInputLocations(
				Code, VertexInputLocations);
		}
		createInfo.setCode(Code);
		OutResult = Device.GetHandle().createShaderModule(&createInfo, nullptr, &ShaderModule);
		if (OutResult != vk::Result::eSuccess) { ShaderModule = nullptr; return; }
		Device.GetRHI().GetDebugUtils().NameObjectLazy(ShaderModule,
			[&] { return !Shader.DebugName.empty() ? Shader.DebugName
					: Device.GetRHI().GetDebugUtils().MakeInternalName("ShaderModule"); });
	}

	FVulkanShader::~FVulkanShader()
	{
		CheckRHIExecutionThread();
		if (ShaderModule)
		{
			Device.GetDeferredDeletionQueue().EnqueueResource(
				FDeferredDeletionQueue::EType::ShaderModule, ShaderModule);
		}
	}

	auto FVulkanDynamicRHI::RHICreateShader(const FShaderCode& InCreateDesc) noexcept -> FShaderRHIRef
	{
		if (!InCreateDesc || InCreateDesc.GetCode().IsEmpty() || InCreateDesc.GetTarget() != VulkanShaderTarget)
			RHITerminateOnFailure("native resource creation", "invalid or unsupported creation request");
		auto& Cache = Device->GetShaderCache();
		if (auto Shader = Cache.Find(InCreateDesc.GetShaderIdentity())) return Shader;
		vk::Result CreationResult;
		FShaderRHIRef Shader = new FVulkanShader(*Device, InCreateDesc, CreationResult);
		if (CreationResult != vk::Result::eSuccess)
		{
			TerminateVulkanFailure(CreationResult, "Vulkan shader module creation");
		}
		return Cache.Publish(std::move(Shader));
	}
}
