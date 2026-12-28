#pragma once

#include "CoreMinimal.h"

#include "RHI.h"

#include "VulkanPlatform.h"

namespace Durin::VulkanRHI
{
	class FVulkanDevice;

	// Owns a Vulkan shader module for one compiled RHI shader stage.
	class FVulkanShader : public FRHIShader
	{
	public:
		FVulkanShader(FVulkanDevice& InDevice, const FShaderCode& InCreateDesc, vk::Result& OutResult);

		~FVulkanShader() override;

		auto GetShaderModule() const -> vk::ShaderModule { return ShaderModule; }

		struct FDescriptorBinding
		{
			uint32 Set, Slot, Count;
			ERHIBindingType Type;
			EShaderStageFlags Stage;
			auto Address() const { return std::pair{Set, Slot}; }
		};
		auto GetBindings() const -> const std::vector<FDescriptorBinding>& { return Bindings; }

		auto HasReflectedVertexInputs() const -> bool
		{
			return bHasReflectedVertexInputs;
		}
		auto ConsumesVertexAttribute(uint32 Location) const -> bool
		{
			return VertexInputLocations.contains(Location);
		}

	private:
		std::vector<FDescriptorBinding> Bindings;
		FVulkanDevice& Device;

		bool bHasReflectedVertexInputs = false;
		std::unordered_set<uint32> VertexInputLocations;

		vk::ShaderModule ShaderModule{};
	};

}
