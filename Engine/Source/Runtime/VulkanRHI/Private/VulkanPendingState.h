#pragma once

#include "CoreMinimal.h"

#include "RHI.h"

#include "VulkanPlatform.h"

#include "RHIShaderParameters.h"
#include "VulkanUniformBufferBindings.h"
#include "VulkanDescriptorSets.h"

namespace Durin::VulkanRHI
{
	class FVulkanCommandListContext;
	class FVulkanCommandBuffer;
	class FVulkanDevice;
	class FVulkanGraphicsPipelineState;
	class FVulkanPendingGraphicsState;
	class FVulkanComputePipelineState;

	// One dense slot per array element. Native writes borrow the stable payloads.
	class FVulkanDescriptorSetWriter
	{
	public:
		void Initialize(const FPipelineLayoutDesc& Layout);
		void SetParameters(std::span<const FRHIShaderParameterResource> Parameters);
		void Prepare(FVulkanCommandListContext& Context, FVulkanDevice& Device, const FPipelineLayoutDesc& Layout);
		void Write(FVulkanDevice& Device, std::span<const vk::DescriptorSet> Sets, uint32 FirstSet = 0);
		bool IsDirty(uint32 Set) const { return Ranges[Set].Dirty; }
		size_t Count() const { return Resources.size(); }
		std::vector<uint32> DynamicOffsets;
	private:
		struct FSlot
		{
			TRefCountPtr<FRHIResource> Owner;
			FVulkanUniformBufferBinding Uniform;
			vk::DescriptorBufferInfo Buffer{};
			vk::DescriptorImageInfo Image{};
			vk::BufferView Texel{};
			uint64 Id = 0;
			bool Changed = false;
		};
		struct FRange
		{
			size_t First = 0;
			size_t Count = 0;
			bool Dirty = false;
		};
		std::vector<FRange> Ranges;
		std::vector<FSlot> Slots;
		std::vector<FRHIShaderParameterResource> Resources;
		std::vector<vk::WriteDescriptorSet> Writes;
		size_t Missing = 0;
		bool FullValidation = false;
	};

	class FVulkanPendingComputeState
	{
	public:
		explicit FVulkanPendingComputeState(FVulkanDevice& InDevice)
			: Device(InDevice) {}

		auto SetComputePipelineState(FVulkanComputePipelineState& InPipelineState,
			FVulkanCommandBuffer& InCmdBuffer) -> void;
		auto SetShaderParameters(FRHIShader* InShader,
			std::span<const FRHIShaderParameterResource> InResourceParameters) -> void;
		auto PushConstants(FVulkanCommandListContext& InContext,
			EShaderStageFlags StageFlags, uint32 Offset, uint32 Size,
			const void* Data) -> void;
		auto Dispatch(FVulkanCommandListContext& InContext,
			uint32 GroupCountX, uint32 GroupCountY, uint32 GroupCountZ) -> void;
		auto DispatchIndirect(FVulkanCommandListContext& InContext,
			vk::Buffer ArgumentBuffer, uint64 Offset) -> void;
		auto NotifyDeletedPipeline(FVulkanComputePipelineState* PipelineState) -> void;
		auto GetPipelineState() const -> FVulkanComputePipelineState*
		{
			return CurrentPipelineState;
		}

	private:
		auto PrepareDescriptors(FVulkanCommandListContext& InContext) -> void;

		FVulkanDevice& Device;
		FVulkanDescriptorSetWriter Writer;
		std::vector<vk::DescriptorSet> Sets;
		FVulkanComputePipelineState* CurrentPipelineState = nullptr;
	};

	// Accumulates graphics bindings and applies only dirty state before a draw.
	class FVulkanPendingGraphicsState
	{
	public:
		explicit FVulkanPendingGraphicsState(FVulkanDevice& InDevice);

		~FVulkanPendingGraphicsState() { Reset(); }

		// Switches the active PSO and descriptor state, then binds the Vulkan pipeline.
		auto SetGraphicsPipelineState(FVulkanGraphicsPipelineState& InPipelineState, FVulkanCommandBuffer& InCmdBuffer) -> void;

		auto SetViewport(float MinX, float MinY, float MinZ, float MaxX, float MaxY, float MaxZ) -> void;

		auto SetScissor(float MinX, float MinY, float Width, float Height) -> void;

		auto SetDepthBias(float ConstantFactor, float Clamp,
			float SlopeFactor) -> void;

		auto SetShaderParameters(FRHIShader* InShader, const std::span<const FRHIShaderParameterResource>& InResourceParameters) -> void;

		auto PrepareForDraw(FVulkanCommandListContext& InContext) -> void;

		auto InvalidateDescriptorSets() -> void;

		// Removes non-owning state before a graphics PSO can be deleted or its
		// address reused by a later pipeline.
		auto NotifyDeletedPipeline(
			FVulkanGraphicsPipelineState* PipelineState) -> void;

		auto Reset() -> void;

		auto GetPipelineState() const -> FVulkanGraphicsPipelineState* { return CurrentPipelineState; }

	private:
		auto SetScissorRect(uint32 MinX, uint32 MinY, uint32 Width, uint32 Height) -> void;

		FVulkanDevice& Device;

		FVulkanGraphicsPipelineState* CurrentPipelineState = nullptr;

		FVulkanDescriptorSetWriter* CurrentWriter = nullptr;
		// Native handles belong only to the current pipeline in this recording.
		std::vector<vk::DescriptorSet> ResolvedDescriptorSets;

		vk::Viewport Viewport;

		vk::Rect2D Scissor;
		float DepthBiasConstantFactor = 0.0f;
		float DepthBiasClamp = 0.0f;
		float DepthBiasSlopeFactor = 0.0f;

		// Owns descriptor states; pipeline keys are non-owning.
		std::unordered_map<FVulkanGraphicsPipelineState*, FVulkanDescriptorSetWriter> PipelineStates;
	};
} // namespace Durin::VulkanRHI
