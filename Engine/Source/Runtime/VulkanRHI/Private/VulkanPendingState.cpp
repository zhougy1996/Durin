#include "Backend/RHIShaderBufferBinding.h"
#include "VulkanPendingState.h"

#include "Backend/RHIValidation.h"

#include "VulkanBuffer.h"
#include "VulkanCommandBuffer.h"
#include "VulkanContext.h"
#include "VulkanDescriptorSets.h"
#include "VulkanDevice.h"
#include "VulkanDiagnostics.h"
#include "VulkanViewport.h"
#include "VulkanPipeline.h"
#include "VulkanRHIPrivate.h"
#include "VulkanTexture.h"
#include "VulkanView.h"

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
		require(MatchesShaderView(Parameter.Resource, Parameter.Type));
		const auto* View = static_cast<const FRHIView*>(Parameter.Resource);
		const auto Image = View->GetDesc().IsSRV()
			? static_cast<const TVulkanShaderView<FRHIShaderResourceView>*>(View)->GetHandle()
			: static_cast<const TVulkanShaderView<FRHIUnorderedAccessView>*>(View)->GetHandle();
		return {static_cast<FVulkanTexture*>(View->GetTexture()), Image, View->GetDesc().Texture};
	}

	static auto GetLinkedBufferView(const FRHIShaderParameterResource& Resource) -> const FVulkanLinkedView&
	{
		require(MatchesShaderView(Resource.Resource, Resource.Type));
		const auto& View = IsBufferUAVBinding(Resource.Type)
			? static_cast<const TVulkanShaderView<FRHIUnorderedAccessView>*>(Resource.Resource)->GetBufferView()
			: static_cast<const TVulkanShaderView<FRHIShaderResourceView>*>(Resource.Resource)->GetBufferView();
		requiref(View.HandleId || View.ViewId, "Buffer view initialization must replay before descriptor use.");
		return View;
	}

	static auto ResolveBackBufferBinding(FRHIShaderParameterResource& Parameter,
		std::vector<FShaderResourceViewRHIRef>& ResolvedViews) -> void
	{
		if (!Parameter.Resource) return;
		const auto Type = Parameter.Resource->GetResourceType();
		if (Type == ERHIResourceType::Texture)
		{
			if (!static_cast<FVulkanTexture*>(Parameter.Resource)->HasExternalBacking()) return;
		}
		else if (IsShaderView(Type))
		{
			const auto* View = static_cast<const FRHIView*>(Parameter.Resource);
			if (View->GetDesc().IsBuffer() || !View->GetTexture()->HasExternalBacking()) return;
		}
		else
			return;
		const auto Image = GetDescriptorImage(Parameter);
		check(Image.Texture->HasExternalBacking());
		auto* BackBuffer = static_cast<FVulkanBackBuffer*>(Image.Texture);
		auto& View = ResolvedViews.emplace_back(BackBuffer->ResolveView(Image.Desc));
		Parameter.Resource = View.GetReference();
	}

	void FVulkanDescriptorSetWriter::Initialize(const FPipelineLayoutDesc& Layout)
	{
		const char* Mode = std::getenv("DURIN_VULKAN_FULL_DESCRIPTOR_VALIDATION");
		FullValidation = Mode && std::string_view(Mode) == "on";
		Resources.clear();
		Slots.clear();
		Ranges.clear();
		Writes.clear();
		for (const auto& Set : Layout.BindingLayouts)
		{
			const auto First = Resources.size();
			for (const auto& Binding : Set.BindingLayouts)
				for (uint32 Element = 0; Element < Binding.ArraySize; ++Element)
					Resources.push_back({.SetIndex = static_cast<uint32>(Ranges.size()),
						.BindingIndex = Binding.Slot, .ArrayElement = Element, .Type = Binding.Type});
			Ranges.push_back({First, Resources.size() - First});
		}
		Missing = Resources.size();
		Slots.resize(Missing);
		Writes.resize(Missing);
		for (size_t Index = 0; Index < Missing; ++Index)
		{
			const auto& Resource = Resources[Index];
			auto& Slot = Slots[Index];
			auto& Write = Writes[Index];
			Write.setDstBinding(Resource.BindingIndex).setDstArrayElement(Resource.ArrayElement)
				.setDescriptorType(ToVulkan_RHIBindingType(Resource.Type)).setDescriptorCount(1);
			if (IsTexelBufferBinding(Resource.Type)) Write.setPTexelBufferView(&Slot.Texel);
			else if (Resource.Type == ERHIBindingType::Sampler || Resource.Type == ERHIBindingType::Texture
				|| Resource.Type == ERHIBindingType::StorageImage) Write.setImageInfo(Slot.Image);
			else Write.setBufferInfo(Slot.Buffer);
		}
	}

	void FVulkanDescriptorSetWriter::SetParameters(std::span<const FRHIShaderParameterResource> Parameters)
	{
		std::vector<FShaderResourceViewRHIRef> ResolvedViews;
		for (auto P : Parameters)
		{
			require(P.Resource && P.SetIndex < Ranges.size());
			const auto& Range = Ranges[P.SetIndex];
			auto Set = std::span(Resources).subspan(Range.First, Range.Count);
			const auto First = std::ranges::lower_bound(Set, P.BindingIndex, {}, &FRHIShaderParameterResource::BindingIndex);
			require(P.ArrayElement < static_cast<size_t>(Set.end() - First));
			auto& Current = First[P.ArrayElement];
			require(Current.BindingIndex == P.BindingIndex && Current.ArrayElement == P.ArrayElement && Current.Type == P.Type);
			auto& Slot = Slots[&Current - Resources.data()];
			ResolveBackBufferBinding(P, ResolvedViews);
			Slot.Uniform.Resolve(P);
			if (!Current.Resource) --Missing;
			if (Current.Resource != P.Resource || Current.Offset != P.Offset || Current.Size != P.Size)
			{
				if (Current.Resource != P.Resource) Slot.Owner = P.Resource;
				Current = P;
				Slot.Changed = true;
			}
		}
	}

	void FVulkanDescriptorSetWriter::Prepare(FVulkanCommandListContext& Context, FVulkanDevice& Device,
		const FPipelineLayoutDesc& Layout)
	{
		FVulkanDescriptorTimer Timer(FVulkanDescriptorTimings::Prepare);
		if (Missing || FullValidation)
		{
			const auto Result = ValidateShaderBindingCompleteness(Layout, Resources);
			requiref(Result, "Invalid shader binding snapshot: {}", ToString(Result.error()));
		}
		DynamicOffsets.clear();
		for (size_t Index = 0; Index < Resources.size(); ++Index)
		{
			const auto& Resource = Resources[Index];
			auto& Slot = Slots[Index];
			Slot.Uniform.Retain(Context);
			bool& Dirty = Ranges[Resource.SetIndex].Dirty;
			const bool Changed = std::exchange(Slot.Changed, false);
			auto Assign = [&Dirty](auto& Current, const auto& Value) {
				if (Current == Value) return;
				Current = Value;
				Dirty = true;
			};
			if (Resource.Type == ERHIBindingType::Texture || Resource.Type == ERHIBindingType::StorageImage)
			{
				const auto Image = GetDescriptorImage(Resource);
				Context.UseTextureRange(Image.Texture, Image.Desc.Range);
				if (Changed)
				{
					Assign(Slot.Image.imageView, Image.Handle);
					Assign(Slot.Image.imageLayout, ResolveDepthImageLayout(GetVulkanDescriptorImageLayout(Resource.Type),
						EnumHasAnyFlags(Image.Texture->GetFlags(), ETextureCreateFlags::DepthStencilTargetable)));
				}
				continue;
			}
			if (Resource.Type == ERHIBindingType::Sampler)
			{
				if (Changed)
				{
					require(Resource.Resource->GetResourceType() == ERHIResourceType::Sampler);
					Assign(Slot.Image.sampler, static_cast<const FVulkanSampler*>(Resource.Resource)->GetHandle());
				}
				continue;
			}
			const auto [Backing, Range] = ResolveShaderBufferBinding(Resource);
			auto* Buffer = FVulkanBuffer::Cast(Backing);
			uint64 Offset = Range.Offset;
			if (Resource.Type == ERHIBindingType::UniformBufferDynamic)
			{
				const auto Alignment = Device.GetGpuProperties().limits.minUniformBufferOffsetAlignment;
				checkf(!Alignment || Resource.Offset % Alignment == 0, "Dynamic uniform offset is not device-aligned.");
				Offset += Resource.Offset;
				DynamicOffsets.push_back(Resource.Offset);
			}
			Context.RetainWriteRange(Buffer->GetWriteRange());
			Context.UseBufferRange(Buffer, Offset, Range.Size);
			if (!Changed && !Buffer->CanRename()) continue;
			if (IsBufferBinding(Resource.Type))
			{
				const auto& View = GetLinkedBufferView(Resource);
				if (IsTexelBufferBinding(Resource.Type))
				{
					Assign(Slot.Id, View.ViewId);
					Assign(Slot.Texel, View.Handle);
				}
				else
				{
					Assign(Slot.Id, View.HandleId);
					Assign(Slot.Buffer, View.BufferInfo);
				}
			}
			else
			{
				Assign(Slot.Id, Buffer->GetHandleId());
				Assign(Slot.Buffer, vk::DescriptorBufferInfo(Buffer->GetHandle(),
					Buffer->GetBackingOffset() + Range.Offset, Range.Size));
			}
		}
	}

	void FVulkanDescriptorSetWriter::Write(FVulkanDevice& Device, std::span<const vk::DescriptorSet> Sets, uint32 FirstSet)
	{
		const auto First = Ranges[FirstSet].First;
		size_t Count = 0;
		for (const auto Set : Sets)
		{
			auto& Range = Ranges[FirstSet++];
			for (size_t i = 0; i < Range.Count; ++i) Writes[Range.First + i].setDstSet(Set);
			Count += Range.Count;
			Range.Dirty = false;
		}
		if (Count)
		{
			FVulkanDescriptorTimer Timer(FVulkanDescriptorTimings::Update);
			Device.GetHandle().updateDescriptorSets(static_cast<uint32>(Count), Writes.data() + First, 0, nullptr);
		}
	}

	auto FVulkanPendingComputeState::SetComputePipelineState(
		FVulkanComputePipelineState& InPipelineState,
		FVulkanCommandBuffer& InCmdBuffer) -> void
	{
		if (CurrentPipelineState != &InPipelineState)
		{
			Writer.Initialize(*InPipelineState.GetKey().PipelineLayout);
			Sets.resize(InPipelineState.GetDescriptorSetsLayout().GetLayoutHandles().size());
		}
		CurrentPipelineState = &InPipelineState;
		CurrentPipelineState->Bind(InCmdBuffer);
	}

	auto FVulkanPendingComputeState::SetShaderParameters(FRHIShader* InShader,
		std::span<const FRHIShaderParameterResource> InResourceParameters) -> void
	{
		check(CurrentPipelineState && InShader);
		const FComputePipelineStateKey& Key = CurrentPipelineState->GetKey();
		requiref(MatchesPipelineShaderIdentity(*InShader, Key),
			"Shader parameter update does not belong to the active compute pipeline.");
		Writer.SetParameters(InResourceParameters);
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

	auto FVulkanPendingComputeState::NotifyDeletedPipeline(
		FVulkanComputePipelineState* PipelineState) -> void
	{
		if (CurrentPipelineState == PipelineState)
		{
			CurrentPipelineState = nullptr;
			Writer.Initialize({});
		}
	}

	auto FVulkanPendingComputeState::PrepareDescriptors(
		FVulkanCommandListContext& InContext) -> void
	{
		check(CurrentPipelineState);
		Writer.Prepare(InContext, Device, *CurrentPipelineState->GetKey().PipelineLayout);
		const auto& Layout = CurrentPipelineState->GetDescriptorSetsLayout();
		const auto& Handles = Layout.GetLayoutHandles();
		if (Handles.empty()) return;

		// Desktop Vulkan writes fresh sets for every dispatch, including indirect dispatches.
		InContext.AllocateDescriptorSets(Layout.GetInfo().GetUsage(), Handles, Sets);
		Writer.Write(Device, Sets);
		Device.RecordComputeSets(Sets.size());
		auto* CmdBuffer = InContext.GetCommandBuffer();
		CmdBuffer->BindDescriptorSets(vk::PipelineBindPoint::eCompute,
			CurrentPipelineState->GetPipelineLayout(), Sets, Writer.DynamicOffsets);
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

	FVulkanPendingGraphicsState::FVulkanPendingGraphicsState(FVulkanDevice& InDevice)
		: Device(InDevice)
	{
	}

	auto FVulkanPendingGraphicsState::SetGraphicsPipelineState(FVulkanGraphicsPipelineState& InPipelineState, FVulkanCommandBuffer& InCmdBuffer) -> void
	{
		if (CurrentPipelineState != &InPipelineState)
		{
			InvalidateDescriptorSets();
			const auto [It, Inserted] = PipelineStates.try_emplace(&InPipelineState);
			if (Inserted) It->second.Initialize(*InPipelineState.GetKey().PipelineLayout);
			CurrentWriter = &It->second;
			CurrentPipelineState = &InPipelineState;
		}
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
		check(CurrentWriter);
		check(CurrentPipelineState);
		check(InShader);
		const FGraphicsPipelineStateKey& Key = CurrentPipelineState->GetKey();
		requiref(MatchesPipelineShaderIdentity(*InShader, Key),
			"Shader parameter update does not belong to the active graphics pipeline.");
		CurrentWriter->SetParameters(InResourceParameters);
	}

	auto FVulkanPendingGraphicsState::PrepareForDraw(FVulkanCommandListContext& InContext) -> void
	{
		check(CurrentPipelineState);
		check(CurrentWriter);
		FVulkanCommandBuffer* CmdBuffer = InContext.GetCommandBuffer();
		CmdBuffer->SetGraphicsDynamicState(Viewport, Scissor, DepthBiasConstantFactor,
			DepthBiasClamp, DepthBiasSlopeFactor);

		const auto& Layout = CurrentPipelineState->GetDescriptorSetsLayout();
		const auto& Handles = Layout.GetLayoutHandles();
		if (Handles.empty()) return;

		CurrentWriter->Prepare(InContext, Device, *CurrentPipelineState->GetKey().PipelineLayout);
		const bool Fresh = ResolvedDescriptorSets.empty();
		if (Fresh) ResolvedDescriptorSets.resize(Handles.size());
		uint32 Allocated = 0;
		for (uint32 Index = 0; Index < Handles.size(); ++Index)
		{
			if (!Fresh && !CurrentWriter->IsDirty(Index))
			{
				Device.RecordGraphicsSetHit();
				continue;
			}
			auto Set = std::span(ResolvedDescriptorSets).subspan(Index, 1);
			InContext.AllocateDescriptorSets(Layout.GetInfo().GetLayouts()[Index].Usage,
				std::span(Handles).subspan(Index, 1), Set);
			CurrentWriter->Write(Device, Set, Index);
			++Allocated;
		}
		if (Allocated)
		{
			auto StatsAccess = Device.AccessPipelineCacheStatistics();
			auto& Stats = StatsAccess.Get();
			Stats.DescriptorSnapshots.Misses += Allocated;
			Stats.DescriptorSnapshots.NativeCreations += Allocated;
			Stats.DescriptorAllocations += Allocated;
			if (Fresh)
			{
				Stats.DescriptorSnapshots.Occupancy += Allocated;
				Stats.DescriptorValueOccupancy += CurrentWriter->Count();
			}
		}
		CmdBuffer->BindDescriptorSets(vk::PipelineBindPoint::eGraphics,
			CurrentPipelineState->GetPipelineLayout(), ResolvedDescriptorSets, CurrentWriter->DynamicOffsets);
	}

	auto FVulkanPendingGraphicsState::InvalidateDescriptorSets() -> void
	{
		if (ResolvedDescriptorSets.empty()) return;
		auto StatsAccess = Device.AccessPipelineCacheStatistics();
		auto& Stats = StatsAccess.Get();
		Stats.DescriptorSnapshots.Occupancy -= ResolvedDescriptorSets.size();
		Stats.DescriptorValueOccupancy -= CurrentWriter->Count();
		ResolvedDescriptorSets.clear();
	}

	auto FVulkanPendingGraphicsState::NotifyDeletedPipeline(
		FVulkanGraphicsPipelineState* PipelineState) -> void
	{
		if (CurrentPipelineState == PipelineState)
		{
			InvalidateDescriptorSets();
			CurrentPipelineState = nullptr;
			CurrentWriter = nullptr;
		}
		PipelineStates.erase(PipelineState);
	}

	auto FVulkanPendingGraphicsState::Reset() -> void
	{
		InvalidateDescriptorSets();
		CurrentPipelineState = nullptr;
		CurrentWriter = nullptr;
		PipelineStates.clear();
	}

	auto FVulkanPendingGraphicsState::SetScissorRect(uint32 MinX, uint32 MinY, uint32 Width, uint32 Height) -> void
	{
		Scissor
			.setOffset({static_cast<int32>(MinX), static_cast<int32>(MinY)})
			.setExtent({Width, Height});
	}
} // namespace Durin::VulkanRHI
