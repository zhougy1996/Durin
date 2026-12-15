#include "Backend/RHIShaderBufferBinding.h"
#include "VulkanPendingState.h"

#include "Backend/RHIValidation.h"

#include "VulkanBuffer.h"
#include "VulkanCommandBuffer.h"
#include "VulkanContext.h"
#include "VulkanDescriptorSets.h"
#include "VulkanDevice.h"
#include "VulkanViewport.h"
#include "VulkanPipeline.h"
#include "VulkanRHIPrivate.h"
#include "VulkanTexture.h"
#include "VulkanView.h"
#include "Backend/RHIShaderParameterValidationInternal.h"
#include "Profiling/Profiling.h"

namespace Durin::VulkanRHI
{
	struct FDescriptorImage
	{
		FVulkanTexture* Texture;
		vk::ImageView Handle;
		FRHITextureViewDesc Desc;
	};

	static auto GetDescriptorImage(const FRHIShaderParameterResource& Parameter) -> FDescriptorImage
	{
		if (Parameter.Resource->GetResourceType() == ERHIResourceType::Texture)
		{
			auto* Texture = static_cast<FVulkanTexture*>(Parameter.Resource);
			const auto Usage = Parameter.Type == ERHIBindingType::Texture
				? ERHITextureViewUsage::Sampled : ERHITextureViewUsage::Storage;
			return {Texture, Texture->GetDefaultView(), MakeDefaultTextureViewDesc(*Texture, Usage)};
		}
		check(Parameter.Resource->GetResourceType() == ERHIResourceType::TextureView);
		const auto* View = static_cast<const FVulkanTextureView*>(Parameter.Resource);
		return {static_cast<FVulkanTexture*>(View->GetTexture()), View->GetHandle(), View->GetDesc()};
	}

	static auto ResolveBackBufferBinding(FRHIShaderParameterResource& Parameter,
		std::vector<FTextureViewRHIRef>& ResolvedViews) -> void
	{
		if (!Parameter.Resource) return;
		const auto Type = Parameter.Resource->GetResourceType();
		if (Type == ERHIResourceType::Texture)
		{
			if (!static_cast<FVulkanTexture*>(Parameter.Resource)->HasExternalBacking()) return;
		}
		else if (Type != ERHIResourceType::TextureView || static_cast<FVulkanTextureView*>(Parameter.Resource)->GetHandle())
			return;
		const auto Image = GetDescriptorImage(Parameter);
		check(Image.Texture->HasExternalBacking());
		auto* BackBuffer = static_cast<FVulkanBackBuffer*>(Image.Texture);
		auto& View = ResolvedViews.emplace_back(BackBuffer->ResolveView(Image.Desc));
		Parameter.Resource = View.GetReference();
	}

	// Descriptor buffer identity is its retained backing and fixed range, not a view wrapper.
	static auto GetDescriptorResourceIdentity(const FRHIShaderParameterResource& Resource)
		-> std::tuple<const FRHIResource*, uint64, uint64>
	{
		if (Resource.Type == ERHIBindingType::UniformBuffer
			|| Resource.Type == ERHIBindingType::UniformBufferDynamic
			|| Resource.Type == ERHIBindingType::StorageBuffer)
		{
			const auto [Buffer, Range] = ResolveShaderBufferBinding(Resource);
			return {Buffer, Range.Offset, Range.Size};
		}
		return {Resource.Resource, Resource.Offset, Resource.Size};
	}

	static auto DescriptorResourcesEqual(const FRHIShaderParameterResource& A,
		const FRHIShaderParameterResource& B) -> bool
	{
		return A.BindingIndex == B.BindingIndex
			&& A.ArrayElement == B.ArrayElement && A.Type == B.Type
			&& GetDescriptorResourceIdentity(A) == GetDescriptorResourceIdentity(B);
	}

	static auto UpdateDescriptorSets(FVulkanDevice& Device, FVulkanDescriptorWriteScratch& Scratch,
		std::span<const FRHIShaderParameterResource> Resources,
		std::span<const vk::DescriptorSet> DescriptorSets, uint32 FirstSet = 0) -> void
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("Vulkan.Descriptors.Update");
		// Vulkan write descriptors store pointers into these arrays until updateDescriptorSets returns.
		auto& BufferInfos = Scratch.BufferInfos;
		auto& ImageInfos = Scratch.ImageInfos;
		auto& DescriptorWrites = Scratch.Writes;
		DescriptorWrites.clear();
		BufferInfos.clear();
		ImageInfos.clear();
		BufferInfos.reserve(Resources.size());
		ImageInfos.reserve(Resources.size());
		DescriptorWrites.reserve(Resources.size());

		for (const FRHIShaderParameterResource& Resource : Resources)
		{
			if (Resource.Resource == nullptr)
			{
				continue;
			}
			check(Resource.SetIndex >= FirstSet && Resource.SetIndex - FirstSet < DescriptorSets.size());

			vk::WriteDescriptorSet DescriptorWrite{};
			DescriptorWrite
				.setDstSet(DescriptorSets[Resource.SetIndex - FirstSet])
				.setDstBinding(Resource.BindingIndex)
				.setDstArrayElement(Resource.ArrayElement)
				.setDescriptorType(ToVulkan_RHIBindingType(Resource.Type))
				.setDescriptorCount(1);

			switch (Resource.Type)
			{
			case ERHIBindingType::UniformBuffer:
			case ERHIBindingType::UniformBufferDynamic:
			case ERHIBindingType::StorageBuffer:
				{
					const auto [Backing, Range] = ResolveShaderBufferBinding(Resource);
					const auto* Buffer = FVulkanBuffer::Cast(Backing);
					if (Resource.Type == ERHIBindingType::StorageBuffer)
					{
						checkf(
							EnumHasAnyFlags(Buffer->GetUsage(), EBufferUsageFlags::UnorderedAccess | EBufferUsageFlags::StructuredBuffer | EBufferUsageFlags::ByteAddressBuffer | EBufferUsageFlags::ShaderResource),
							"A storage buffer descriptor requires a buffer created with shader-storage usage");
					}
					vk::DescriptorBufferInfo& BufferInfo = BufferInfos.emplace_back();
					BufferInfo
						.setBuffer(Buffer->GetHandle())
						.setOffset(Range.Offset)
						.setRange(Range.Size);
					DescriptorWrite.setBufferInfo(BufferInfo);
					break;
				}
			case ERHIBindingType::Texture:
			case ERHIBindingType::StorageImage:
				{
					const auto Image = GetDescriptorImage(Resource);
					if (Resource.Type == ERHIBindingType::StorageImage)
					{
						const auto* Texture = Image.Texture;
						checkf(EnumHasAnyFlags(Texture->CreateFlags, ETextureCreateFlags::Storage),
							"A storage image descriptor requires a texture created with ETextureCreateFlags::Storage");
					}
					vk::DescriptorImageInfo& ImageInfo = ImageInfos.emplace_back();
					ImageInfo
						.setImageView(Image.Handle)
						.setImageLayout(ResolveDepthImageLayout(GetVulkanDescriptorImageLayout(Resource.Type),
							EnumHasAnyFlags(Image.Texture->GetFlags(), ETextureCreateFlags::DepthStencilTargetable)));
					DescriptorWrite.setImageInfo(ImageInfo);
					break;
				}
			case ERHIBindingType::Sampler:
				{
					const FVulkanSampler* Sampler = static_cast<const FVulkanSampler*>(Resource.Resource);
					vk::DescriptorImageInfo& ImageInfo = ImageInfos.emplace_back();
					ImageInfo.setSampler(Sampler->GetHandle());
					DescriptorWrite.setImageInfo(ImageInfo);
					break;
				}
			default:
				checkf(false, "Unsupported shader parameter resource type: {}", static_cast<uint32>(Resource.Type));
				break;
			}

			DescriptorWrites.push_back(DescriptorWrite);
		}

		{
			DURIN_PROFILE_CPU_ZONE_NAMED("Vulkan.Descriptors.UpdateNative");
			Device.GetHandle().updateDescriptorSets(DescriptorWrites, {});
		}
	}

	auto FVulkanPendingComputeState::SetComputePipelineState(
		FVulkanComputePipelineState& InPipelineState,
		FVulkanCommandBuffer& InCmdBuffer) -> void
	{
		if (CurrentPipelineState != &InPipelineState)
		{
			PendingResources.clear();
			UniformBindings.Clear();
			PendingOwners.clear();
			ClearDescriptorSetCache();
		}
		CurrentPipelineState = &InPipelineState;
		CurrentPipelineState->Bind(InCmdBuffer);
	}

	auto FVulkanPendingComputeState::SetShaderParameters(FRHIShader* InShader,
		std::span<const FRHIShaderParameterResource> InResourceParameters, bool bResolvingUniforms) -> void
	{
		check(CurrentPipelineState && (InShader || bResolvingUniforms));
		if (!bResolvingUniforms)
		{
			const FComputePipelineStateKey& Key = CurrentPipelineState->GetKey();
			requiref(MatchesPipelineShaderIdentity(*InShader, Key),
				"Shader parameter update does not belong to the active compute pipeline.");
#if DO_CHECK
			const auto ValidationResult = ValidateShaderParameterUpdate(*Key.PipelineLayout,
				EShaderStageFlags::Compute, InResourceParameters);
			checkf(ValidationResult,
				"Invalid compute shader parameter update: {}", ToString(ValidationResult.error()));
#endif
			UniformBindings.Update(InResourceParameters);
		}
		std::vector<FTextureViewRHIRef> ResolvedViews;
		for (auto Parameter : InResourceParameters)
		{
			ResolveBackBufferBinding(Parameter, ResolvedViews);
			if (!bResolvingUniforms && IsUniformBufferResource(Parameter.Resource)) continue;
			const auto It = std::ranges::find_if(PendingResources,
				[&](const FRHIShaderParameterResource& Existing) {
					return Existing.SetIndex == Parameter.SetIndex
						&& Existing.BindingIndex == Parameter.BindingIndex
						&& Existing.ArrayElement == Parameter.ArrayElement;
				});
			if (It == PendingResources.end()) PendingResources.push_back(Parameter);
			else *It = Parameter;
		}
		// Unchanged bindings may have no owner outside the pending state.
		// Acquire the replacement owners before releasing the previous snapshot.
		std::vector<TRefCountPtr<FRHIResource>> NewOwners;
		NewOwners.reserve(PendingResources.size());
		for (FRHIShaderParameterResource& Resource : PendingResources)
		{
			NewOwners.emplace_back(Resource.Resource);
		}
		PendingOwners = std::move(NewOwners);
	}

	auto FVulkanPendingComputeState::PushConstants(
		FVulkanCommandListContext& InContext, EShaderStageFlags StageFlags,
		uint32 Offset, uint32 Size, const void* Data) -> void
	{
		check(CurrentPipelineState);
		checkf(StageFlags == EShaderStageFlags::Compute,
			"Compute push constants require compute stage visibility.");
		checkf(Data && Size > 0 && Offset <= std::numeric_limits<uint32>::max() - Size,
			"Compute push constants require one nonempty valid byte range.");
		const auto& Ranges = CurrentPipelineState->GetKey()
			.PipelineLayout->PushConstantRanges;
		checkf(std::ranges::any_of(Ranges,
			[&](const FPushConstantRange& Range) {
				return Range.StageFlags == EShaderStageFlags::Compute
					&& Offset >= Range.Offset
					&& Offset + Size <= Range.Offset + Range.Size;
			}), "Compute push constants are outside the active pipeline layout.");
		CurrentPipelineState->PushConstants(InContext, StageFlags, Offset, Size, Data);
	}

	auto FVulkanPendingComputeState::ClearDescriptorSetCache() -> void
	{
		if (!CachedDescriptorSets.empty())
		{
			auto StatsAccess = Device.AccessPipelineCacheStatistics();
			auto& Stats = StatsAccess.Get();
			check(Stats.DescriptorSnapshots.Occupancy > 0);
			--Stats.DescriptorSnapshots.Occupancy;
			check(Stats.DescriptorValueOccupancy >= CachedResources.size());
			Stats.DescriptorValueOccupancy -= CachedResources.size();
		}
		CachedResources.clear();
		CachedOwners.clear();
		CachedDescriptorSets.clear();
	}

	auto FVulkanPendingComputeState::NotifyDeletedPipeline(
		FVulkanComputePipelineState* PipelineState) -> void
	{
		if (CurrentPipelineState == PipelineState)
		{
			CurrentPipelineState = nullptr;
			PendingResources.clear();
			UniformBindings.Clear();
			PendingOwners.clear();
			ClearDescriptorSetCache();
		}
	}

	auto FVulkanPendingComputeState::ResolveUniformBuffers() -> void
	{
		const auto Resolved = UniformBindings.Resolve();
		if (!Resolved.empty()) SetShaderParameters(nullptr, Resolved, true);
	}

	auto FVulkanPendingComputeState::PrepareDescriptors(
		FVulkanCommandListContext& InContext) -> void
	{
		check(CurrentPipelineState);
		UniformBindings.PrepareForUse(InContext, ERHIAccess::ComputeUniformRead);
		const uint64 Generation = Device.GetGlobalDescriptorPool().GetGeneration();
		if (DescriptorPoolGeneration != Generation)
		{
			ClearDescriptorSetCache();
			DescriptorPoolGeneration = Generation;
		}
		std::ranges::sort(PendingResources,
			[](const FRHIShaderParameterResource& A,
				const FRHIShaderParameterResource& B) {
				return std::tie(A.SetIndex, A.BindingIndex, A.ArrayElement)
					< std::tie(B.SetIndex, B.BindingIndex, B.ArrayElement);
			});
#if DO_CHECK
		const auto ValidationResult = ValidateShaderBindingCompleteness(
			*CurrentPipelineState->GetKey().PipelineLayout, PendingResources);
		checkf(ValidationResult,
			"Invalid compute shader binding snapshot: {}", ToString(ValidationResult.error()));
#endif
		const auto ResourcesEqual = [](const auto& A, const auto& B) {
			if (A.size() != B.size()) return false;
			for (size_t Index = 0; Index < A.size(); ++Index)
			{
				if (A[Index].SetIndex != B[Index].SetIndex
					|| !DescriptorResourcesEqual(A[Index], B[Index])) return false;
			}
			return true;
		};
		DynamicOffsets.clear();
		for (const FRHIShaderParameterResource& Resource : PendingResources)
		{
			if (Resource.Type == ERHIBindingType::UniformBuffer
				|| Resource.Type == ERHIBindingType::UniformBufferDynamic
				|| Resource.Type == ERHIBindingType::StorageBuffer)
			{
				const auto [Backing, Range] = ResolveShaderBufferBinding(Resource);
				const auto* Buffer = FVulkanBuffer::Cast(Backing);
				const ERHIAccess Expected = Resource.Type == ERHIBindingType::StorageBuffer
					? (EnumHasAnyFlags(Buffer->GetUsage(), EBufferUsageFlags::UnorderedAccess)
						? ERHIAccess::ComputeShaderReadWrite : ERHIAccess::ComputeShaderRead)
					: ERHIAccess::ComputeUniformRead;
				ERHIAccess Tracked = ERHIAccess::None;
				const uint64 Offset = Range.Offset
					+ (Resource.Type == ERHIBindingType::UniformBufferDynamic ? Resource.Offset : 0);
				checkf(Offset <= Buffer->GetSize() && Range.Size <= Buffer->GetSize() - Offset,
					"Compute buffer descriptor range exceeds its buffer.");
				checkf(Buffer->GetStateTracker().Validate(Offset,
					Range.Size, Expected, Tracked, EVulkanAccessCheck::Binding),
					"Compute buffer descriptor binding state mismatch.");
				if (Resource.Type == ERHIBindingType::UniformBufferDynamic)
					DynamicOffsets.push_back(Resource.Offset);
			}
			else if (Resource.Type == ERHIBindingType::Texture
				|| Resource.Type == ERHIBindingType::StorageImage)
			{
				const auto Image = GetDescriptorImage(Resource);
				const auto* Texture = Image.Texture;
				const ERHIAccess Expected = Resource.Type == ERHIBindingType::Texture
					? ERHIAccess::ComputeShaderRead : ERHIAccess::ComputeShaderReadWrite;
				ERHIAccess Tracked = ERHIAccess::None;
				checkf(Texture->GetStateTracker().Validate(
					Image.Desc.Range, Expected, Tracked, EVulkanAccessCheck::Binding),
					"Compute image descriptor binding state mismatch.");
			}
		}

		auto StatsAccess = Device.AccessPipelineCacheStatistics();
		auto& Stats = StatsAccess.Get();
		if (ResourcesEqual(CachedResources, PendingResources)
			&& !CachedDescriptorSets.empty())
		{
			++Stats.DescriptorSnapshots.Hits;
		}
		else
		{
			ClearDescriptorSetCache();
			++Stats.DescriptorSnapshots.Misses;
			const FVulkanDescriptorSetsLayout& Layout =
				CurrentPipelineState->GetDescriptorSetsLayout();
			const auto& Handles = Layout.GetLayoutHandles();
			if (!Handles.empty())
			{
				CachedDescriptorSets = Device.GetGlobalDescriptorPool().AllocateDescriptorSets(
					Handles, Layout.GetInfo().GetDescriptorRequirements());
				UpdateDescriptorSets(Device, DescriptorWriteScratch, PendingResources, CachedDescriptorSets);
				CachedResources = PendingResources;
				CachedOwners.clear();
				for (FRHIShaderParameterResource& Resource : CachedResources)
				{
					CachedOwners.emplace_back(Resource.Resource);
					Resource.Resource = CachedOwners.back().GetReference();
				}
				++Stats.DescriptorSnapshots.NativeCreations;
				++Stats.DescriptorAllocations;
				++Stats.DescriptorSnapshots.Occupancy;
				Stats.DescriptorValueOccupancy += CachedResources.size();
			}
		}
		if (!CachedDescriptorSets.empty())
		{
			InContext.GetCommandBuffer();
			InContext.RetainAllocation(Device.GetGlobalDescriptorPool().GetAllocationOwner());
			InContext.GetCommandBuffer()->BindDescriptorSets(
				vk::PipelineBindPoint::eCompute,
				CurrentPipelineState->GetPipelineLayout(),
				CachedDescriptorSets, DynamicOffsets);
		}
	}

	auto FVulkanPendingComputeState::Dispatch(FVulkanCommandListContext& InContext,
		uint32 GroupCountX, uint32 GroupCountY, uint32 GroupCountZ) -> void
	{
		PrepareDescriptors(InContext);
		InContext.GetCommandBuffer()->GetHandle().dispatch(
			GroupCountX, GroupCountY, GroupCountZ);
	}

	auto FVulkanPendingComputeState::DispatchIndirect(
		FVulkanCommandListContext& InContext, vk::Buffer ArgumentBuffer,
		uint64 Offset) -> void
	{
		PrepareDescriptors(InContext);
		InContext.GetCommandBuffer()->GetHandle().dispatchIndirect(
			ArgumentBuffer, Offset);
	}

	FVulkanPendingGraphicsState::FVulkanPendingGraphicsState(FVulkanDevice& InDevice, bool bInIndependent)
		: Device(InDevice), bIndependent(bInIndependent)
	{
		const char* Validation = std::getenv("DURIN_VULKAN_FULL_DESCRIPTOR_VALIDATION");
		bFullDescriptorValidation = Validation && std::string_view(Validation) == "on";
	}

	auto FVulkanPendingGraphicsState::SetGraphicsPipelineState(FVulkanGraphicsPipelineState& InPipelineState, FVulkanCommandBuffer& InCmdBuffer) -> void
	{
		CurrentPipelineState = &InPipelineState;
		CurrentDescriptorState = &FindOrAddDescriptorState(InPipelineState);
		CurrentPipelineState->Bind(InCmdBuffer);
	}

	auto FVulkanPendingGraphicsState::SetViewport(float MinX, float MinY, float MinZ, float MaxX, float MaxY, float MaxZ) -> void
	{
		Viewport
			.setX(MinX)
			.setY(MinY)
			.setWidth(MaxX - MinX)
			.setHeight(MaxY - MinY)
			.setMinDepth(MinZ)
			.setMaxDepth(MaxZ);

		// Match the common RHI behavior where setting viewport also restores a full-viewport scissor.
		SetScissorRect(static_cast<uint32>(MinX), static_cast<uint32>(MinY), static_cast<uint32>(MaxX - MinX), static_cast<uint32>(MaxY - MinY));
	}

	auto FVulkanPendingGraphicsState::SetScissor(float MinX, float MinY, float Width, float Height) -> void
	{
		SetScissorRect(static_cast<uint32>(MinX), static_cast<uint32>(MinY), static_cast<uint32>(Width), static_cast<uint32>(Height));
	}

	auto FVulkanPendingGraphicsState::SetDepthBias(float ConstantFactor,
		float Clamp, float SlopeFactor) -> void
	{
		DepthBiasConstantFactor = ConstantFactor;
		DepthBiasClamp = Clamp;
		DepthBiasSlopeFactor = SlopeFactor;
	}

	auto FVulkanPendingGraphicsState::SetShaderParameters(FRHIShader* InShader, const std::span<const FRHIShaderParameterResource>& InResourceParameters) -> void
	{
		// Shader resource state is scoped to the currently bound PSO descriptor state.
		check(CurrentDescriptorState);
		check(CurrentPipelineState);
		check(InShader);
		const FGraphicsPipelineStateKey& Key = CurrentPipelineState->GetKey();
		requiref(MatchesPipelineShaderIdentity(*InShader, Key),
			"Shader parameter update does not belong to the active graphics pipeline.");
#if DO_CHECK
		const auto ShaderStage = InShader->GetFrequency() == EShaderFrequency::Vertex
			? EShaderStageFlags::Vertex : EShaderStageFlags::Fragment;
		const auto ValidationResult = ValidateShaderParameterUpdate(*Key.PipelineLayout, ShaderStage,
			InResourceParameters);
		checkf(ValidationResult,
			"Invalid shader parameter update: {}", ToString(ValidationResult.error()));
#endif
		CurrentDescriptorState->SetShaderParameters(InShader, InResourceParameters);
	}

	auto FVulkanGraphicsPipelineDescriptorState::SetShaderParameters(FRHIShader* InShader, const std::span<const FRHIShaderParameterResource>& InResourceParameters, bool bResolvingUniforms) -> void
	{
		if (!bResolvingUniforms) UniformBindings.Update(InResourceParameters);
		std::vector<FTextureViewRHIRef> ResolvedViews;
		for (auto ResourceParameter : InResourceParameters)
		{
			ResolveBackBufferBinding(ResourceParameter, ResolvedViews);
			// Resolve logical updates before deciding whether native descriptor contents changed.
			if (!bResolvingUniforms && IsUniformBufferResource(ResourceParameter.Resource)) continue;
			if (PendingSets.size() <= ResourceParameter.SetIndex)
				PendingSets.resize(static_cast<size_t>(ResourceParameter.SetIndex) + 1);
			auto& Set = PendingSets[ResourceParameter.SetIndex];
			const auto FoundIt = std::ranges::find_if(PendingShaderResources, [&ResourceParameter](const FRHIShaderParameterResource& ExistingParameter) {
				return ExistingParameter.SetIndex == ResourceParameter.SetIndex
					&& ExistingParameter.BindingIndex == ResourceParameter.BindingIndex
					&& ExistingParameter.ArrayElement == ResourceParameter.ArrayElement;
			});

			if (FoundIt == PendingShaderResources.end())
			{
				PendingShaderResources.push_back(ResourceParameter);
				bPendingResourcesSorted = false;
				bStructureValidated = false;
				Set.Selected.reset();
				Set.bOwnersDirty = true;
			}
			else
			{
				Set.bOwnersDirty |= FoundIt->Resource != ResourceParameter.Resource;
				if (FoundIt->Resource != ResourceParameter.Resource
					|| !DescriptorResourcesEqual(*FoundIt, ResourceParameter))
				{
					bStructureValidated = false;
				}
				if (!DescriptorResourcesEqual(*FoundIt, ResourceParameter)) Set.Selected.reset();
				*FoundIt = ResourceParameter;
			}
		}
		for (uint32 SetIndex = 0; SetIndex < PendingSets.size(); ++SetIndex)
		{
			auto& Set = PendingSets[SetIndex];
			if (!Set.bOwnersDirty) continue;
			std::vector<TRefCountPtr<FRHIResource>> NewOwners;
			for (const auto& Resource : PendingShaderResources)
				if (Resource.SetIndex == SetIndex) NewOwners.emplace_back(Resource.Resource);
			Set.ResourceOwners = std::move(NewOwners);
			Set.bOwnersDirty = false;
		}
	}

	auto FVulkanGraphicsPipelineDescriptorState::ResolveUniformBuffers(
		bool bPrepared) -> void
	{
		const auto Resolved = UniformBindings.Resolve(bPrepared);
		if (!Resolved.empty()) SetShaderParameters(nullptr, Resolved, true);
	}

	auto FVulkanPendingGraphicsState::ResolveUniformBuffers() -> void
	{
		check(CurrentDescriptorState);
		CurrentDescriptorState->ResolveUniformBuffers(bIndependent);
	}

	auto FVulkanPendingGraphicsState::PrepareForDraw(FVulkanCommandListContext& InContext) -> void
	{
		check(CurrentPipelineState);
		check(CurrentDescriptorState);
		CurrentDescriptorState->UniformBindings.PrepareForUse(InContext, ERHIAccess::GraphicsUniformRead, bIndependent);
		const uint64 Generation = bIndependent ? 0 : Device.GetGlobalDescriptorPool().GetGeneration();
		if (DescriptorPoolGeneration != Generation)
		{
			ClearDescriptorSetCache();
			DescriptorPoolGeneration = Generation;
		}

		FVulkanCommandBuffer* CmdBuffer = InContext.GetCommandBuffer();
		CmdBuffer->SetGraphicsDynamicState(Viewport, Scissor, DepthBiasConstantFactor,
			DepthBiasClamp, DepthBiasSlopeFactor);

		FVulkanGraphicsPipelineDescriptorState::FDescriptorSetsForDraw DescriptorSetsForDraw = CurrentDescriptorState->GetOrCreateDescriptorSetsForDraw(Device, *CurrentPipelineState);
		if (DescriptorSetsForDraw.DescriptorSets && !DescriptorSetsForDraw.DescriptorSets->empty())
		{
			if (!bIndependent) InContext.RetainAllocation(Device.GetGlobalDescriptorPool().GetAllocationOwner());
			CmdBuffer->BindDescriptorSets(
				vk::PipelineBindPoint::eGraphics,
				CurrentPipelineState->GetPipelineLayout(),
				*DescriptorSetsForDraw.DescriptorSets,
				DescriptorSetsForDraw.DynamicOffsets
			);
		}
	}

	auto FVulkanPendingGraphicsState::ExchangeDescriptorCache(FVulkanPendingGraphicsState& Other) -> void
	{
		require(!bIndependent && !Other.bIndependent && &Device == &Other.Device);
		DescriptorSetCache.swap(Other.DescriptorSetCache);
		DescriptorSetCacheIndex.swap(Other.DescriptorSetCacheIndex);
		std::swap(DescriptorPoolGeneration, Other.DescriptorPoolGeneration);
		std::swap(DescriptorAccessSerial, Other.DescriptorAccessSerial);
		std::swap(DescriptorEntryOccupancy, Other.DescriptorEntryOccupancy);
		std::swap(DescriptorValueOccupancy, Other.DescriptorValueOccupancy);
	}

	auto FVulkanPendingGraphicsState::ClearDescriptorSetCache() -> void
	{
		RemoveDescriptorCacheOccupancy(DescriptorEntryOccupancy, DescriptorValueOccupancy);
		DescriptorSetCache.clear();
		DescriptorSetCacheIndex.clear();
		VerifyDescriptorCacheOccupancy();
	}

	auto FVulkanPendingGraphicsState::NotifyDeletedPipeline(
		FVulkanGraphicsPipelineState* PipelineState) -> void
	{
		if (CurrentPipelineState == PipelineState)
		{
			CurrentPipelineState = nullptr;
			CurrentDescriptorState = nullptr;
		}
		if (const auto It = PipelineStates.find(PipelineState);
			It != PipelineStates.end())
		{
			PipelineStates.erase(It);
			VerifyDescriptorCacheOccupancy();
		}
	}

	auto FVulkanPendingGraphicsState::Reset() -> void
	{
		CurrentPipelineState = nullptr;
		CurrentDescriptorState = nullptr;
		PipelineStates.clear();
		ClearDescriptorSetCache();
	}

	auto FVulkanGraphicsPipelineDescriptorState::Reset() -> void
	{
		PendingShaderResources.clear();
		UniformBindings.Clear();
		bPendingResourcesSorted = true;
		bStructureValidated = false;
		DrawValidationResourceIndices.clear();
		PendingSets.clear();
		ResolvedDescriptorSets.clear();
		DynamicOffsets.clear();
	}

	auto FVulkanPendingGraphicsState::SetScissorRect(uint32 MinX, uint32 MinY, uint32 Width, uint32 Height) -> void
	{
		Scissor
			.setOffset({static_cast<int32>(MinX), static_cast<int32>(MinY)})
			.setExtent({Width, Height});
	}

	auto FVulkanPendingGraphicsState::FindOrAddDescriptorState(FVulkanGraphicsPipelineState& InPipelineState) -> FVulkanGraphicsPipelineDescriptorState&
	{
		if (const auto FoundIt = PipelineStates.find(&InPipelineState); FoundIt != PipelineStates.end())
		{
			return *FoundIt->second;
		}

		const auto [It, bInserted] = PipelineStates.emplace(
			&InPipelineState, std::make_unique<FVulkanGraphicsPipelineDescriptorState>(*this));
		return *It->second;
	}

	static auto SortDescriptorResources(std::vector<FRHIShaderParameterResource>& Resources) -> void
	{
		// Deterministic ordering makes descriptor hashes independent of shader parameter update order.
		std::ranges::sort(Resources, [](const FRHIShaderParameterResource& A, const FRHIShaderParameterResource& B) {
			if (A.SetIndex != B.SetIndex)
			{
				return A.SetIndex < B.SetIndex;
			}
			if (A.BindingIndex != B.BindingIndex)
				return A.BindingIndex < B.BindingIndex;
			return A.ArrayElement < B.ArrayElement;
		});
	}

	auto FVulkanGraphicsPipelineDescriptorState::GetOrCreateDescriptorSetsForDraw(FVulkanDevice& Device, FVulkanGraphicsPipelineState& PipelineState) -> FDescriptorSetsForDraw
	{
		const FVulkanDescriptorSetsLayout& DescriptorSetsLayout = PipelineState.GetDescriptorSetsLayout();
		const std::vector<vk::DescriptorSetLayout>& LayoutHandles = DescriptorSetsLayout.GetLayoutHandles();
		if (LayoutHandles.empty())
		{
			return {};
		}

		if (!bPendingResourcesSorted)
		{
			SortDescriptorResources(PendingShaderResources);
			bPendingResourcesSorted = true;
		}
		if (!bStructureValidated || Owner.bFullDescriptorValidation)
		{
			PendingSets.resize(LayoutHandles.size());
			size_t NextResource = 0;
			for (uint32 SetIndex = 0; SetIndex < PendingSets.size(); ++SetIndex)
			{
				auto& Set = PendingSets[SetIndex];
				Set.FirstResource = NextResource;
				while (NextResource < PendingShaderResources.size()
					&& PendingShaderResources[NextResource].SetIndex == SetIndex) ++NextResource;
				Set.ResourceCount = NextResource - Set.FirstResource;
			}
			DrawValidationResourceIndices.clear();
			uint64 BindingValidationVisits = 0;
			RHIShaderParameterValidationInternal::VisitOrderedBindingsChecked(
				*PipelineState.GetKey().PipelineLayout, PendingShaderResources,
				[&](const RHIShaderParameterValidationInternal::FBindingElement& Element,
					const FRHIShaderParameterResource& ResourceRecord) {
						const FBindingLayoutItem& Binding = *Element.Binding;
						const FRHIResource* Resource = ResourceRecord.Resource;
						if (Binding.Type == ERHIBindingType::UniformBufferDynamic
							|| Binding.Type == ERHIBindingType::Texture || Binding.Type == ERHIBindingType::StorageImage)
							DrawValidationResourceIndices.push_back(static_cast<size_t>(&ResourceRecord - PendingShaderResources.data()));
						if (Binding.Type == ERHIBindingType::UniformBuffer
							|| Binding.Type == ERHIBindingType::UniformBufferDynamic
							|| Binding.Type == ERHIBindingType::StorageBuffer)
						{
							const auto Range = ResolveShaderBufferBinding(ResourceRecord).Range;
							checkf(Binding.Type == ERHIBindingType::StorageBuffer
									? Range.Type == ERHIBufferViewType::StructuredStorage || Range.Type == ERHIBufferViewType::ByteAddressStorage
									: Range.Type == ERHIBufferViewType::Uniform,
								"Buffer descriptor range is incompatible with its binding type.");
						}
						else if (Binding.Type == ERHIBindingType::Texture || Binding.Type == ERHIBindingType::StorageImage)
						{
							const auto Image = GetDescriptorImage(ResourceRecord);
							checkf(Binding.Type == ERHIBindingType::Texture
									? Image.Desc.Usage == ERHITextureViewUsage::Sampled
									: Image.Desc.Usage == ERHITextureViewUsage::Storage,
								"Image descriptor view usage is incompatible with its binding type.");
						}
						else
							checkf(Resource->GetResourceType() == ERHIResourceType::Sampler,
								"Sampler descriptor requires a sampler resource.");
					}, &BindingValidationVisits);
			bStructureValidated = true;
		}
		DynamicOffsets.clear();
		DynamicOffsets.reserve(DrawValidationResourceIndices.size());
		for (const size_t Index : DrawValidationResourceIndices)
		{
			const auto& Record = PendingShaderResources[Index];
			if (Record.Type == ERHIBindingType::UniformBufferDynamic)
			{
				const auto [Backing, Range] = ResolveShaderBufferBinding(Record);
				const uint64 Alignment = Device.GetGpuProperties().limits.minUniformBufferOffsetAlignment;
				checkf(Alignment == 0 || (Record.Offset % Alignment) == 0,
					"Dynamic uniform offset is not device-aligned.");
				const uint64 BufferSize = Backing->GetSize();
				const uint64 Offset = Range.Offset + static_cast<uint64>(Record.Offset);
				checkf(Offset <= BufferSize && Range.Size <= BufferSize - Offset,
					"Dynamic uniform descriptor range exceeds its buffer.");
				DynamicOffsets.push_back(Record.Offset);
			}
			else
			{
				const auto Image = GetDescriptorImage(Record);
				const auto* Texture = Image.Texture;
				const ERHIAccess ExpectedAccess = Record.Type == ERHIBindingType::Texture
					? ERHIAccess::GraphicsShaderRead : ERHIAccess::GraphicsShaderReadWrite;
				ERHIAccess TrackedAccess = ERHIAccess::None;
				checkf(ValidateVulkanTextureDescriptorState(Texture->GetStateTracker(), Image.Desc.Range,
					Record.Type, TrackedAccess),
					"Image descriptor binding state mismatch: texture='{}', set={}, binding={}, element={}, type={}, expectedAccess={}, trackedAccess={}.",
					Texture->GetDebugName(), Record.SetIndex, Record.BindingIndex, Record.ArrayElement,
					static_cast<uint32>(Record.Type), static_cast<uint32>(ExpectedAccess), static_cast<uint32>(TrackedAccess));
			}
		}
		ResolvedDescriptorSets.resize(LayoutHandles.size());
		for (uint32 SetIndex = 0; SetIndex < PendingSets.size(); ++SetIndex)
		{
			auto& Set = PendingSets[SetIndex];
			auto Entry = Set.Selected.lock();
			if (Entry)
			{
				++Device.AccessPipelineCacheStatistics().Get().DescriptorSnapshots.Hits;
				Owner.TouchDescriptorCacheEntry(*Entry);
			}
			else
			{
				FVulkanDescriptorRequirements Requirements;
				Requirements.MaxSets = 1;
				for (const auto& Binding : DescriptorSetsLayout.GetInfo().GetLayouts()[SetIndex].LayoutBindings)
					Requirements.DescriptorCounts[Binding.descriptorType] += Binding.descriptorCount;
				Entry = Owner.ResolveDescriptorSet(LayoutHandles[SetIndex],
					std::span<const FRHIShaderParameterResource>(PendingShaderResources).subspan(Set.FirstResource, Set.ResourceCount),
					Requirements, SetIndex);
				Set.Selected = Entry;
			}
			ResolvedDescriptorSets[SetIndex] = Entry->DescriptorSet;
		}
		return {&ResolvedDescriptorSets, DynamicOffsets};
	}

	auto FVulkanPendingGraphicsState::AllocateDescriptorSet(vk::DescriptorSetLayout Layout,
		const FVulkanDescriptorRequirements& Requirements) -> vk::DescriptorSet
	{
		if (!bIndependent)
			return Device.GetGlobalDescriptorPool().AllocateDescriptorSets(std::span(&Layout, 1), Requirements).front();
		// Each independent encoder uses private pools retained through GPU completion.
		// Match UE's typed pool growth, in sets per private pool.
		constexpr uint32 InitialCapacity = 32;
		constexpr uint32 MaxCapacity = 128;
		uint32 Capacity = InitialCapacity;
		for (const auto& Pool : LocalDescriptorPools)
		{
			if (Pool->CanAllocate(Requirements))
				return Pool->AllocateSets(std::span(&Layout, 1), Requirements).front();
			// Grow only when the previous pool filled up with compatible sets.
			if (Pool->GetAllocatedSets() == Pool->GetMaxSets()
				&& std::ranges::all_of(Requirements.DescriptorCounts, [&](const auto& Entry) {
					return Pool->GetDescriptorCapacity(Entry.first) / Pool->GetMaxSets() >= Entry.second;
				}))
				Capacity = std::max(Capacity, std::min(MaxCapacity, Pool->GetMaxSets() * 2));
		}
		auto& Pool = LocalDescriptorPools.emplace_back(
			std::make_unique<FVulkanDescriptorPool>(&Device, Requirements.ScaleToSetCapacity(Capacity)));
		return Pool->AllocateSets(std::span(&Layout, 1), Requirements).front();
	}

	auto FVulkanPendingGraphicsState::ResolveDescriptorSet(vk::DescriptorSetLayout Layout,
		std::span<const FRHIShaderParameterResource> Resources,
		const FVulkanDescriptorRequirements& Requirements, uint32 SetIndex) -> std::shared_ptr<FDescriptorEntry>
	{
		uint64 Hash = 0;
		auto Entry = [&]() -> std::shared_ptr<FDescriptorEntry> {
			FXxHash64Builder HashBuilder;
			HashBuilder.UpdateValue(Layout);
			for (const auto& Resource : Resources)
			{
				HashBuilder.UpdateValue(Resource.BindingIndex);
				HashBuilder.UpdateValue(Resource.ArrayElement);
				HashBuilder.UpdateValue(Resource.Type);
				const auto [Backing, Offset, Range] = GetDescriptorResourceIdentity(Resource);
				HashBuilder.UpdateValue(reinterpret_cast<uintptr_t>(Backing));
				HashBuilder.UpdateValue(Offset);
				HashBuilder.UpdateValue(Range);
			}
			Hash = HashBuilder.Finalize().HashValue;
			const auto [First, Last] = DescriptorSetCacheIndex.equal_range(Hash);
			for (auto Candidate = First; Candidate != Last; ++Candidate)
			{
				auto& Entry = DescriptorSetCache[Candidate->second];
				// The device layout cache interns complete structural layouts. Set index
				// is external to descriptor-set compatibility.
				if (Entry->Layout == Layout && std::ranges::equal(Entry->Resources, Resources,
					DescriptorResourcesEqual))
				{
					return Entry;
				}
			}
			return {};
		}();
		if (Entry)
		{
			++Device.AccessPipelineCacheStatistics().Get().DescriptorSnapshots.Hits;
			TouchDescriptorCacheEntry(*Entry);
			return Entry;
		}
		{
			DURIN_PROFILE_CPU_ZONE_NAMED("Vulkan.Descriptors.CacheMiss");
			++Device.AccessPipelineCacheStatistics().Get().DescriptorSnapshots.Misses;
			Entry = std::make_shared<FDescriptorEntry>();
			Entry->Hash = Hash;
			Entry->Layout = Layout;
			Entry->Resources.assign(Resources.begin(), Resources.end());
			Entry->ResourceOwners.reserve(Resources.size());
			for (const auto& Resource : Resources) Entry->ResourceOwners.emplace_back(Resource.Resource);
			Entry->DescriptorSet = AllocateDescriptorSet(Layout, Requirements);
			UpdateDescriptorSets(Device, DescriptorWriteScratch, Resources, std::span<const vk::DescriptorSet>(&Entry->DescriptorSet, 1), SetIndex);
			++Device.AccessPipelineCacheStatistics().Get().DescriptorSnapshots.NativeCreations;
			++Device.AccessPipelineCacheStatistics().Get().DescriptorAllocations;
			DescriptorSetCache.push_back(Entry);
			DescriptorSetCacheIndex.emplace(Hash, DescriptorSetCache.size() - 1);
			AddDescriptorCacheOccupancy(1, Resources.size());
			TouchDescriptorCacheEntry(*Entry);
			EnforceDescriptorCacheBudget();
			return Entry;
		}
	}

	auto FVulkanPendingGraphicsState::TouchDescriptorCacheEntry(
		FVulkanGraphicsPipelineDescriptorState::FVulkanDescriptorSetCacheEntry& Entry) -> void
	{
		Entry.LastUsed = ++DescriptorAccessSerial;
	}

	auto FVulkanPendingGraphicsState::AddDescriptorCacheOccupancy(
		uint64 EntryCount, uint64 ValueCount) -> void
	{
		check(DescriptorEntryOccupancy <= std::numeric_limits<uint64>::max() - EntryCount);
		check(DescriptorValueOccupancy <= std::numeric_limits<uint64>::max() - ValueCount);
		DescriptorEntryOccupancy += EntryCount;
		DescriptorValueOccupancy += ValueCount;
		auto StatsAccess = Device.AccessPipelineCacheStatistics();
		auto& Stats = StatsAccess.Get();
		check(Stats.DescriptorSnapshots.Occupancy
			<= std::numeric_limits<uint64>::max() - EntryCount);
		check(Stats.DescriptorValueOccupancy
			<= std::numeric_limits<uint64>::max() - ValueCount);
		Stats.DescriptorSnapshots.Occupancy += EntryCount;
		Stats.DescriptorValueOccupancy += ValueCount;
	}

	auto FVulkanPendingGraphicsState::RemoveDescriptorCacheOccupancy(
		uint64 EntryCount, uint64 ValueCount) -> void
	{
		check(EntryCount <= DescriptorEntryOccupancy);
		check(ValueCount <= DescriptorValueOccupancy);
		DescriptorEntryOccupancy -= EntryCount;
		DescriptorValueOccupancy -= ValueCount;
		auto StatsAccess = Device.AccessPipelineCacheStatistics();
		auto& Stats = StatsAccess.Get();
		check(EntryCount <= Stats.DescriptorSnapshots.Occupancy);
		check(ValueCount <= Stats.DescriptorValueOccupancy);
		Stats.DescriptorSnapshots.Occupancy -= EntryCount;
		Stats.DescriptorValueOccupancy -= ValueCount;
	}

	auto FVulkanPendingGraphicsState::VerifyDescriptorCacheOccupancy() const -> void
	{
	}

	auto FVulkanPendingGraphicsState::EnforceDescriptorCacheBudget() -> void
	{
		while (DescriptorEntryOccupancy > 512 || DescriptorValueOccupancy > 8192)
		{
			const auto Victim = std::ranges::min_element(DescriptorSetCache, {},
				[](const auto& Entry) { return Entry->LastUsed; });
			check(Victim != DescriptorSetCache.end());
			RemoveDescriptorCacheOccupancy(1, (*Victim)->Resources.size());
			DescriptorSetCache.erase(Victim);
			RebuildDescriptorCacheIndex();
			++Device.AccessPipelineCacheStatistics().Get().DescriptorSnapshots.Evictions;
		}
	}

	auto FVulkanPendingGraphicsState::RebuildDescriptorCacheIndex() -> void
	{
		DescriptorSetCacheIndex.clear();
		for (size_t Index = 0; Index < DescriptorSetCache.size(); ++Index)
			DescriptorSetCacheIndex.emplace(DescriptorSetCache[Index]->Hash, Index);
	}
} // namespace Durin::VulkanRHI
