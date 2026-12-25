#pragma once

#include "CoreMinimal.h"

#include "RHI.h"

#include "VulkanPlatform.h"

#include "VulkanRHIAPI.h"

#include "VulkanCommon.h"
#include "VulkanDescriptorSets.h"
#include "VulkanShader.h"
#include "RHIPipelineCreation.h"
#include "Backend/RHIValidation.h"

namespace Durin::VulkanRHI
{
	class FVulkanDevice;
	class FVulkanCommandBuffer;
	class FVulkanRenderPass;
	class FVulkanCommandListContext;
	class FVulkanShader;
	class FVulkanBuffer;
	class FVulkanTexture;
	class FVulkanSampler;

	using FVulkanGraphicsPipelineInputs = FRHIGraphicsPipelineCreationInputs;
	using FVulkanComputePipelineInputs = FRHIComputePipelineCreationInputs;

	struct FVulkanPipelineDependencies
	{
		// Render-pass handles remain owned by the device's resident cache.
		const FVulkanRenderPass* RenderPass = nullptr;
		std::shared_ptr<FVulkanLayout> Layout;
	};

	// Owns one complete Vulkan compute pipeline and the layout used to bind it.
	class FVulkanComputePipelineState : public FRHIComputePipelineState
	{
		FVulkanComputePipelineState(FVulkanDevice& InDevice,
			const FVulkanComputePipelineInputs& Inputs, FComputePipelineStateKey InKey,
			FVulkanPipelineDependencies Dependencies, vk::Result& OutResult);
	public:
#if ENABLE_RHI_VALIDATION
		auto GetValidationLayout() const -> std::shared_ptr<const FPipelineLayoutDesc> override { return Key.PipelineLayout; }
		bool MatchesValidationShader(const FRHIShader& Shader) const override { return MatchesPipelineShaderIdentity(Shader, Key); }
#endif
		~FVulkanComputePipelineState() override;

		auto Bind(FVulkanCommandBuffer& InCmdBuffer) -> void;
		auto GetPipelineLayout() const -> vk::PipelineLayout { return PipelineLayout; }
		auto GetDescriptorSetsLayout() const -> const FVulkanDescriptorSetsLayout&;
		auto GetKey() const -> const FComputePipelineStateKey& { return Key; }
		auto PushConstants(FVulkanCommandListContext& InContext,
			EShaderStageFlags StageFlags, uint32 Offset, uint32 Size,
			const void* Values) const -> void;

	private:
		FVulkanDevice& Device;
		std::shared_ptr<FVulkanLayout> Layout;
		vk::PipelineLayout PipelineLayout{};
		vk::Pipeline Pipeline{};
		std::shared_ptr<void> MetadataReservation;
		FComputePipelineStateKey Key;
		friend class FVulkanPipelineManager;
	};

	// Owns one complete Vulkan graphics pipeline and the layout used to bind it.
	class FVulkanGraphicsPipelineState : public FRHIGraphicsPipelineState
	{
		FVulkanGraphicsPipelineState(FVulkanDevice& InDevice,
			const FVulkanGraphicsPipelineInputs& Inputs, FGraphicsPipelineStateKey InKey,
			FVulkanPipelineDependencies Dependencies, vk::Result& OutResult);

	public:
		~FVulkanGraphicsPipelineState() override;

		auto Bind(FVulkanCommandBuffer& InCmdBuffer) -> void;

		auto GetPipelineLayout() const -> vk::PipelineLayout { return PipelineLayout; }

		auto GetDescriptorSetsLayout() const -> const FVulkanDescriptorSetsLayout&;
		auto GetKey() const -> const FGraphicsPipelineStateKey& { return Key; }
#if ENABLE_RHI_VALIDATION
		auto GetValidationLayout() const -> std::shared_ptr<const FPipelineLayoutDesc> override { return Key.PipelineLayout; }
		bool MatchesValidationShader(const FRHIShader& Shader) const override { return MatchesPipelineShaderIdentity(Shader, Key); }
		auto GetValidationVertexElements() const -> FVertexDeclarationElementList override
		{
			FVertexDeclarationElementList Elements{};
			if (Key.VertexElements)
			{
				size_t Index = 0;
				for (const auto& E : *Key.VertexElements)
					Elements[Index++] = {E.StreamIndex, E.Offset, E.Type, E.AttributeIndex, E.Stride, E.InputRate};
			}
			return Elements;
		}
		auto IsCompatibleWithPass(const FRHIRenderTargetLayout& Targets) const -> bool override
		{
			const auto Samples = Targets.NumColorRenderTargets
				? Targets.ColorAttachments[0].RenderTarget.NumSamples : Targets.DepthStencilAttachment.NumSamples;
			return Key.RenderTargets == FGraphicsPipelineRenderTargets(Targets)
				&& Key.MultisampleState.RasterSamples == Samples;
		}
#endif
		auto PushConstants(FVulkanCommandListContext& InContext, EShaderStageFlags StageFlags, uint32 Offset, uint32 Size, const void* pValues) const -> void;

	protected:
		const FVulkanRenderPass* RenderPass = nullptr;

		FVulkanDevice& Device;

		std::shared_ptr<FVulkanLayout> Layout;

		vk::PipelineLayout PipelineLayout{};

		vk::Pipeline Pipeline{};
		std::shared_ptr<void> MetadataReservation;

		FGraphicsPipelineStateKey Key;

		friend class FVulkanPipelineManager;
	};

	// Owns cache lookup/publication and acquires candidate dependencies explicitly.
	class FVulkanPipelineManager
	{
	public:
		FVulkanPipelineManager(FVulkanDevice& InDevice);
		~FVulkanPipelineManager();

		auto FindGraphicsPipelineState(const FGraphicsPipelineStateKey& Key) -> FGraphicsPipelineStateRHIRef;
		auto FindComputePipelineState(const FComputePipelineStateKey& Key) -> FComputePipelineStateRHIRef;
		VULKANRHI_API auto GetOrCreateGraphicsPipelineState(const FGraphicsPipelineStateInitializer& Initializer,
			FGraphicsPipelineStateKey Key, std::string_view DebugName)
			-> TRefCountPtr<FVulkanGraphicsPipelineState>;
		VULKANRHI_API auto GetOrCreateComputePipelineState(const FComputePipelineStateInitializer& Initializer,
			FComputePipelineStateKey Key, std::string_view DebugName)
			-> TRefCountPtr<FVulkanComputePipelineState>;

		auto FindOrAddLayout(const FVulkanDescriptorSetsLayoutInfo& LayoutInfo) -> std::shared_ptr<FVulkanLayout>;
		// Frame maintenance never waits for an active native creator.
		auto TrimUnusedPipelineStates() -> void;
	private:
		// Candidate constructors are called only by this manager under CreationMutex.
		// Initialization precedes creation; saving/destruction follow creator shutdown.
		// The cache-table lock is released before compiling.
		// Native failures return their result and output handle without exception translation.
		auto CompileGraphicsPipeline(const vk::GraphicsPipelineCreateInfo& Info)
			-> vk::ResultValue<vk::Pipeline>;
		auto CompileComputePipeline(const vk::ComputePipelineCreateInfo& Info)
			-> vk::ResultValue<vk::Pipeline>;
		friend class FVulkanGraphicsPipelineState;
		friend class FVulkanComputePipelineState;
		auto AcquireGraphicsDependencies(const FVulkanGraphicsPipelineInputs& Inputs)
			-> FVulkanPipelineDependencies;
		auto AcquireComputeDependencies(const FVulkanComputePipelineInputs& Inputs)
			-> FVulkanPipelineDependencies;
		struct FLayoutCacheEntry
		{
			std::shared_ptr<FVulkanLayout> Layout;
			uint64 LastUsed = 0;
		};
		template<typename TPipeline>
		struct TPipelineCacheEntry
		{
			TRefCountPtr<TPipeline> Pipeline;
			uint64 LastUsed = 0;
		};
		template<typename TMap, typename TCreate>
		auto GetOrCreatePipeline(TMap& Map, typename TMap::key_type Key, std::string_view DebugName, TCreate&& Create);

		auto InitializeDriverPipelineCache() -> void;
		auto SaveDriverPipelineCache() -> void;
		auto EvictLayoutIfNeeded() -> bool;

		FVulkanDevice& Device;

		std::unordered_map<FVulkanDescriptorSetsLayoutInfo, FLayoutCacheEntry> LayoutMap;
		std::unordered_map<FGraphicsPipelineStateKey, TPipelineCacheEntry<FVulkanGraphicsPipelineState>, FGraphicsPipelineStateKeyHasher> GraphicsPipelineMap;
		std::unordered_map<FComputePipelineStateKey, TPipelineCacheEntry<FVulkanComputePipelineState>,
			FComputePipelineStateKeyHasher> ComputePipelineMap;
		vk::PipelineCache DriverPipelineCache{};
		std::mutex CreationMutex;
		std::mutex LayoutMutex;
		uint64 AccessSerial = 0;
	};

}
