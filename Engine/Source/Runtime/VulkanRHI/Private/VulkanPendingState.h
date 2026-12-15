#pragma once

#include "CoreMinimal.h"

#include "RHI.h"

#include "VulkanPlatform.h"

#include "RHIShaderParameters.h"
#include "VulkanUniformBufferBindings.h"
#include "VulkanDescriptorSets.h"

namespace Durin::VulkanRHI
{
	struct FVulkanDescriptorRequirements;
	class FVulkanCommandListContext;
	class FVulkanCommandBuffer;
	class FVulkanDevice;
	class FVulkanGraphicsPipelineState;
	class FVulkanPendingGraphicsState;
	class FVulkanComputePipelineState;

	// Context-owned scratch storage; native descriptor writes borrow these arrays only
	// until updateDescriptorSets returns. Capacity survives subsequent updates.
	struct FVulkanDescriptorWriteScratch
	{
		std::vector<vk::DescriptorBufferInfo> BufferInfos;
		std::vector<vk::DescriptorImageInfo> ImageInfos;
		std::vector<vk::WriteDescriptorSet> Writes;
	};

	// Accumulates compute bindings and materializes one complete descriptor snapshot.
	class FVulkanPendingComputeState
	{
	public:
		explicit FVulkanPendingComputeState(FVulkanDevice& InDevice)
			: Device(InDevice) {}

		auto SetComputePipelineState(FVulkanComputePipelineState& InPipelineState,
			FVulkanCommandBuffer& InCmdBuffer) -> void;
		auto SetShaderParameters(FRHIShader* InShader,
			std::span<const FRHIShaderParameterResource> InResourceParameters, bool bResolvingUniforms = false) -> void;
		auto ResolveUniformBuffers() -> void;
		auto PushConstants(FVulkanCommandListContext& InContext,
			EShaderStageFlags StageFlags, uint32 Offset, uint32 Size,
			const void* Data) -> void;
		auto Dispatch(FVulkanCommandListContext& InContext,
			uint32 GroupCountX, uint32 GroupCountY, uint32 GroupCountZ) -> void;
		auto DispatchIndirect(FVulkanCommandListContext& InContext,
			vk::Buffer ArgumentBuffer, uint64 Offset) -> void;
		auto ClearDescriptorSetCache() -> void;
		auto NotifyDeletedPipeline(FVulkanComputePipelineState* PipelineState) -> void;
		auto GetPipelineState() const -> FVulkanComputePipelineState*
		{
			return CurrentPipelineState;
		}

	private:
		auto PrepareDescriptors(FVulkanCommandListContext& InContext) -> void;

		FVulkanDevice& Device;
		FVulkanDescriptorWriteScratch DescriptorWriteScratch;
		FVulkanComputePipelineState* CurrentPipelineState = nullptr;
		std::vector<FRHIShaderParameterResource> PendingResources;
		FVulkanUniformBufferBindings UniformBindings;
		std::vector<TRefCountPtr<FRHIResource>> PendingOwners;
		std::vector<FRHIShaderParameterResource> CachedResources;
		std::vector<TRefCountPtr<FRHIResource>> CachedOwners;
		std::vector<vk::DescriptorSet> CachedDescriptorSets;
		std::vector<uint32> DynamicOffsets;
		uint64 DescriptorPoolGeneration = 0;
	};

	// Descriptor state owned by one graphics PSO within a command context.
	class FVulkanGraphicsPipelineDescriptorState
	{
	public:
		explicit FVulkanGraphicsPipelineDescriptorState(FVulkanPendingGraphicsState& InOwner) : Owner(InOwner) {}
		// Borrows persistent descriptor handles and offsets until the next preparation.
		struct FDescriptorSetsForDraw
		{
			const std::vector<vk::DescriptorSet>* DescriptorSets = nullptr;
			std::span<const uint32> DynamicOffsets;
		};

		~FVulkanGraphicsPipelineDescriptorState() { Reset(); }

		auto SetShaderParameters(FRHIShader* InShader, const std::span<const FRHIShaderParameterResource>& InResourceParameters, bool bResolvingUniforms = false) -> void;
		auto ResolveUniformBuffers(bool bPrepared) -> void;

		auto GetOrCreateDescriptorSetsForDraw(FVulkanDevice& Device, FVulkanGraphicsPipelineState& PipelineState) -> FDescriptorSetsForDraw;

		auto Reset() -> void;

	private:
		// Caches descriptor-set identity alongside the resolved Vulkan handle.
		struct FVulkanDescriptorSetCacheEntry
		{
			uint64 Hash = 0;
			std::vector<FRHIShaderParameterResource> Resources;
			std::vector<TRefCountPtr<FRHIResource>> ResourceOwners;
			vk::DescriptorSetLayout Layout{};
			vk::DescriptorSet DescriptorSet{};
			uint64 LastUsed = 0;
		};

		struct FPendingSet
		{
			std::weak_ptr<FVulkanDescriptorSetCacheEntry> Selected;
			std::vector<TRefCountPtr<FRHIResource>> ResourceOwners;
			bool bOwnersDirty = false;
			size_t FirstResource = 0;
			size_t ResourceCount = 0;
		};

		std::vector<FRHIShaderParameterResource> PendingShaderResources;
		FVulkanUniformBufferBindings UniformBindings;
		bool bPendingResourcesSorted = true;
		bool bStructureValidated = false;
		std::vector<size_t> DrawValidationResourceIndices;
		std::vector<FPendingSet> PendingSets;
		std::vector<vk::DescriptorSet> ResolvedDescriptorSets;
		std::vector<uint32> DynamicOffsets;
		FVulkanPendingGraphicsState& Owner;

		friend class FVulkanPendingGraphicsState;
	};

	// Accumulates graphics bindings and applies only dirty state before a draw.
	class FVulkanPendingGraphicsState
	{
	public:
		explicit FVulkanPendingGraphicsState(FVulkanDevice& InDevice, bool bInIndependent = false);

		~FVulkanPendingGraphicsState() { Reset(); }

		// Switches the active PSO and descriptor state, then binds the Vulkan pipeline.
		auto SetGraphicsPipelineState(FVulkanGraphicsPipelineState& InPipelineState, FVulkanCommandBuffer& InCmdBuffer) -> void;
		auto ResolveUniformBuffers() -> void;

		auto SetViewport(float MinX, float MinY, float MinZ, float MaxX, float MaxY, float MaxZ) -> void;

		auto SetScissor(float MinX, float MinY, float Width, float Height) -> void;

		auto SetDepthBias(float ConstantFactor, float Clamp,
			float SlopeFactor) -> void;

		auto SetShaderParameters(FRHIShader* InShader, const std::span<const FRHIShaderParameterResource>& InResourceParameters) -> void;

		auto PrepareForDraw(FVulkanCommandListContext& InContext) -> void;

		// Independent primaries release their CPU binding cache at the join.
		// Only the native descriptor pools follow the sealed payload.
		auto TakeDescriptorPools() -> std::shared_ptr<void>
		{
			if (LocalDescriptorPools.empty()) return {};
			return std::make_shared<decltype(LocalDescriptorPools)>(std::move(LocalDescriptorPools));
		}

		auto ClearDescriptorSetCache() -> void;

		// Transfer only reusable native descriptor snapshots between serial primary encoders.
		auto ExchangeDescriptorCache(FVulkanPendingGraphicsState& Other) -> void;

		// Removes non-owning state before a graphics PSO can be deleted or its
		// address reused by a later pipeline.
		auto NotifyDeletedPipeline(
			FVulkanGraphicsPipelineState* PipelineState) -> void;

		auto Reset() -> void;

		auto GetPipelineState() const -> FVulkanGraphicsPipelineState* { return CurrentPipelineState; }

	private:
		friend class FVulkanGraphicsPipelineDescriptorState;
		auto SetScissorRect(uint32 MinX, uint32 MinY, uint32 Width, uint32 Height) -> void;

		auto FindOrAddDescriptorState(FVulkanGraphicsPipelineState& InPipelineState) -> FVulkanGraphicsPipelineDescriptorState&;
		auto TouchDescriptorCacheEntry(FVulkanGraphicsPipelineDescriptorState::FVulkanDescriptorSetCacheEntry& Entry) -> void;
		using FDescriptorEntry = FVulkanGraphicsPipelineDescriptorState::FVulkanDescriptorSetCacheEntry;
		auto ResolveDescriptorSet(vk::DescriptorSetLayout Layout,
			std::span<const FRHIShaderParameterResource> Resources,
			const FVulkanDescriptorRequirements& Requirements, uint32 SetIndex) -> std::shared_ptr<FDescriptorEntry>;
		auto RebuildDescriptorCacheIndex() -> void;
		auto EnforceDescriptorCacheBudget() -> void;
		auto AddDescriptorCacheOccupancy(uint64 EntryCount, uint64 ValueCount) -> void;
		auto RemoveDescriptorCacheOccupancy(uint64 EntryCount, uint64 ValueCount) -> void;
		auto VerifyDescriptorCacheOccupancy() const -> void;

		FVulkanDevice& Device;
		bool bIndependent;
		std::vector<std::unique_ptr<FVulkanDescriptorPool>> LocalDescriptorPools;
		auto AllocateDescriptorSet(vk::DescriptorSetLayout Layout, const FVulkanDescriptorRequirements& Requirements) -> vk::DescriptorSet;
		FVulkanDescriptorWriteScratch DescriptorWriteScratch;

		FVulkanGraphicsPipelineState* CurrentPipelineState = nullptr;

		FVulkanGraphicsPipelineDescriptorState* CurrentDescriptorState = nullptr;

		vk::Viewport Viewport;

		vk::Rect2D Scissor;
		float DepthBiasConstantFactor = 0.0f;
		float DepthBiasClamp = 0.0f;
		float DepthBiasSlopeFactor = 0.0f;

		// Owns descriptor states; pipeline keys are non-owning.
		std::unordered_map<FVulkanGraphicsPipelineState*, std::unique_ptr<FVulkanGraphicsPipelineDescriptorState>> PipelineStates;
		std::vector<std::shared_ptr<FDescriptorEntry>> DescriptorSetCache;
		uint64 DescriptorPoolGeneration = 0;
		std::unordered_multimap<uint64, size_t> DescriptorSetCacheIndex;
		uint64 DescriptorAccessSerial = 0;
		uint64 DescriptorEntryOccupancy = 0;
		uint64 DescriptorValueOccupancy = 0;
		bool bFullDescriptorValidation = false;
	};
} // namespace Durin::VulkanRHI
