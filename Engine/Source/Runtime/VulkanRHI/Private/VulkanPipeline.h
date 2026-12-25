#pragma once

#include "CoreMinimal.h"
#include "Hash/XxHash.h"

#include "RHI.h"

#include "VulkanPlatform.h"

#include "VulkanRHIAPI.h"

#include "VulkanCommon.h"
#include "VulkanDescriptorSets.h"
#include "VulkanShader.h"
#include "VulkanPipelineCache.h"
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

	class FVulkanComputePipelineState : public FRHIComputePipelineState
	{
		FVulkanComputePipelineState(FVulkanDevice& InDevice,
			FComputePipelineStateKey InKey,
			std::shared_ptr<const FVulkanLayout> InLayout, vk::Pipeline InPipeline);
	public:
#if ENABLE_RHI_VALIDATION
		auto GetValidationLayout() const -> std::shared_ptr<const FPipelineLayoutDesc> override { return Key.PipelineLayout; }
		bool MatchesValidationShader(const FRHIShader& Shader) const override { return MatchesPipelineShaderIdentity(Shader, Key); }
#endif
		~FVulkanComputePipelineState() override;

		auto Bind(FVulkanCommandBuffer& InCmdBuffer) -> void;
		auto GetPipelineLayout() const -> vk::PipelineLayout { return Layout->GetPipelineLayout(); }
		auto GetDescriptorSetsLayout() const -> const FVulkanDescriptorSetsLayout&;
		auto GetKey() const -> const FComputePipelineStateKey& { return Key; }
		auto PushConstants(FVulkanCommandListContext& InContext,
			EShaderStageFlags StageFlags, uint32 Offset, uint32 Size,
			const void* Values) const -> void;

	private:
		FVulkanDevice& Device;
		std::shared_ptr<const FVulkanLayout> Layout;
		vk::Pipeline Pipeline{};
		std::shared_ptr<void> MetadataReservation;
		FComputePipelineStateKey Key;
		friend class FVulkanPipelineManager;
	};

	struct FVulkanGraphicsIndex;
	struct FVulkanGraphicsGeneration
	{
		FVulkanGraphicsGeneration(FVulkanDevice& InDevice, std::shared_ptr<const FVulkanLayout> InLayout)
			: Device(InDevice), Layout(std::move(InLayout)) {}
		~FVulkanGraphicsGeneration();
		FVulkanDevice& Device;
		std::shared_ptr<const FVulkanLayout> Layout;
		std::shared_ptr<void> Metadata;
		vk::Pipeline Handle{};
	};

	class FVulkanGraphicsPipelineState : public FRHIGraphicsPipelineState
	{
		FVulkanGraphicsPipelineState(FVulkanDevice& InDevice,
			const FVulkanGraphicsPipelineInputs& Inputs, FGraphicsPipelineStateKey InKey,
			std::shared_ptr<const FVulkanLayout> InLayout, std::shared_ptr<FVulkanGraphicsIndex> InIndex);

	public:
		~FVulkanGraphicsPipelineState() override;

		// The recording owner must pin this exact handle through GPU completion.
		[[nodiscard]] auto Bind(FVulkanCommandBuffer& CmdBuffer) -> std::shared_ptr<FVulkanGraphicsGeneration>;

		auto GetPipelineLayout() const -> vk::PipelineLayout { return Layout->GetPipelineLayout(); }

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

	private:
		FVulkanDevice& Device;
		std::shared_ptr<const FVulkanLayout> Layout;
		const FVulkanGraphicsPipelineInputs Inputs;
		std::shared_ptr<FVulkanGraphicsIndex> Index;
		std::shared_ptr<FVulkanGraphicsGeneration> Generation;
		std::shared_ptr<void> MetadataReservation;
		FGraphicsPipelineStateKey Key;
		auto EvictNative() -> void { Generation.reset(); }
		template<typename, typename, typename> friend class TVulkanPipelineCache;
		friend struct FVulkanGraphicsIndex;
		friend struct FVulkanPipelineCacheTestAccess;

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

		// Frame maintenance never waits for an active native creator.
		auto TrimUnusedPipelineStates() -> void;
	private:
		// The creator lock serializes misses for both the PSO and its layout.
		auto CompileGraphicsPipeline(const FVulkanGraphicsPipelineInputs& Inputs, vk::PipelineLayout Layout)
			-> vk::ResultValue<vk::Pipeline>;
		auto CompileComputePipeline(const FVulkanComputePipelineInputs& Inputs, vk::PipelineLayout Layout)
			-> vk::ResultValue<vk::Pipeline>;
		struct FLayoutCacheEntry
		{
			std::shared_ptr<const FVulkanLayout> Layout;
			uint64 LastUsed = 0;
		};
		template<typename TCache, typename TInitializer>
		auto GetOrCreatePipeline(TCache& Cache, const typename TCache::FKey& Key, std::string_view DebugName,
			const TInitializer& Initializer, EGraphicsPipelinePurpose Purpose = EGraphicsPipelinePurpose::Runtime);
		auto LRUTouch(FVulkanGraphicsPipelineState& State) -> std::shared_ptr<FVulkanGraphicsGeneration>;
		friend class FVulkanGraphicsPipelineState;
		friend class FVulkanDevice;

		auto InitializeDriverPipelineCache() -> void;
		auto SaveDriverPipelineCache() -> void;

		FVulkanDevice& Device;

		// Both RHI key builders intern the full canonical description. Retain the
		// shared key so its identity stays valid even after the last PSO is evicted.
		std::unordered_map<std::shared_ptr<const FPipelineLayoutDesc>, FLayoutCacheEntry> LayoutMap;
		std::shared_ptr<FVulkanGraphicsIndex> GraphicsIndex;
		TVulkanPipelineCache<FGraphicsPipelineStateKey, FVulkanGraphicsPipelineState, FGraphicsPipelineStateKeyHasher> GraphicsPipelines;
		TVulkanPipelineCache<FComputePipelineStateKey, FVulkanComputePipelineState, FComputePipelineStateKeyHasher> ComputePipelines;
		vk::PipelineCache DriverPipelineCache{};
		std::optional<FXxHash128> LoadedPipelineCacheHash;
		std::mutex CreationMutex;
		const VULKAN_HPP_DEFAULT_DISPATCHER_TYPE* PipelineDispatch;
		friend struct FVulkanPipelineCacheTestAccess;
		uint64 LayoutAccessSerial = 0;
	};

}
