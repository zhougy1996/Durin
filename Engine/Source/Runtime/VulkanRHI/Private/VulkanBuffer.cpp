#include "Backend/RHIValidation.h"
#include "Backend/RHICompletionBackend.h"
#include "RHITransition.h"
#include "Backend/RHICreation.h"
#include "VulkanBuffer.h"

#include "RHICommandList.h"
#include "Profiling/Profiling.h"
#include "VulkanDynamicRHI.h"
#include "VulkanRHIPrivate.h"
#include "VulkanCommandBuffer.h"
#include "VulkanDevice.h"
#include "VulkanDiagnostics.h"
#include "VulkanContext.h"
#include "VulkanDynamicBufferPool.h"
#include "VulkanView.h"
#include "VulkanQueue.h"

namespace Durin::VulkanRHI
{
	namespace
	{
		auto GetCanonicalBufferAccess(EBufferUsageFlags Usage) -> ERHIAccess
		{
			if (EnumHasAnyFlags(Usage, EBufferUsageFlags::UnorderedAccess))
				return ERHIAccess::GraphicsShaderReadWrite;
			ERHIAccess Access = ERHIAccess::None;
			if (EnumHasAnyFlags(Usage, EBufferUsageFlags::VertexBuffer)) Access |= ERHIAccess::VertexBufferRead;
			if (EnumHasAnyFlags(Usage, EBufferUsageFlags::IndexBuffer)) Access |= ERHIAccess::IndexBufferRead;
			if (EnumHasAnyFlags(Usage, EBufferUsageFlags::UniformBuffer)) Access |= ERHIAccess::GraphicsUniformRead;
			if (EnumHasAnyFlags(Usage, EBufferUsageFlags::ShaderResource | EBufferUsageFlags::StructuredBuffer | EBufferUsageFlags::ByteAddressBuffer | EBufferUsageFlags::FormattedBuffer))
				Access |= ERHIAccess::GraphicsShaderRead;
			if (EnumHasAnyFlags(Usage, EBufferUsageFlags::SourceCopy)) Access |= ERHIAccess::TransferRead;
			if (EnumHasAnyFlags(Usage, EBufferUsageFlags::DrawIndirect)) Access |= ERHIAccess::IndirectArgumentRead;
			return Access;
		}
	}

	FVulkanBuffer::FVulkanBuffer(FVulkanDevice& InDevice, const FRHIBufferCreateDesc& InCreateDesc,
		bool bUniformPage, vk::Result* OutResult, FVulkanBuffer* AliasSource)
		: FRHIBuffer(InCreateDesc)
		, Device(InDevice)
		, DebugName(Device.GetRHI().GetDebugUtils().CanNameObjects()
			? (InCreateDesc.DebugName ? std::string(InCreateDesc.DebugName)
				: Device.GetRHI().GetDebugUtils().MakeInternalName("Buffer")) : std::string{})
		, bUniformBacking(bUniformPage)
	{
		vk::BufferCreateInfo BufferInfo;
		BufferInfo.setSize(InCreateDesc.Size);
		BufferInfo.setUsage(ToVulkan_BufferUsageFlags(InCreateDesc.Usage));
		BufferInfo.setSharingMode(vk::SharingMode::eExclusive);
		std::vector<uint32> QueueFamilies;
		if (bUniformPage)
		{
			// Flushed writes to fresh slots become visible on queue submission.
			// Both pipelines only read published slots, including on separate queues.
			const auto Access = ERHIAccess::GraphicsUniformRead | ERHIAccess::ComputeUniformRead;
			SetTrackedAccess({Access, ERHIPipeline::All});
			RHIValidation::SetAccess({this, 0, InCreateDesc.Size}, Access, ERHIPipeline::All);
			for (const auto& Queue : Device.GetQueueCapabilities().Queues)
				if (std::ranges::find(QueueFamilies, Queue.OwnershipDomain) == QueueFamilies.end())
					QueueFamilies.push_back(Queue.OwnershipDomain);
			if (QueueFamilies.size() > 1)
				BufferInfo.setSharingMode(vk::SharingMode::eConcurrent).setQueueFamilyIndices(QueueFamilies);
		}

		EVulkanAllocationClassCandidate AllocationCandidate =
			EVulkanAllocationClassCandidate::DeviceLocal;
		if (EnumHasAnyFlags(InCreateDesc.Usage, EBufferUsageFlags::Dynamic))
		{
			AllocationCandidate = EVulkanAllocationClassCandidate::DynamicUpload;
			if (EnumHasAllFlags(InCreateDesc.Usage,
				EBufferUsageFlags::DestinationCopy | EBufferUsageFlags::KeepCPUAccessible))
			{
				AllocationCandidate = EVulkanAllocationClassCandidate::TransferReadback;
			}
			else if (EnumHasAnyFlags(InCreateDesc.Usage, EBufferUsageFlags::SourceCopy)
				&& !EnumHasAnyFlags(InCreateDesc.Usage,
					EBufferUsageFlags::UniformBuffer | EBufferUsageFlags::VertexBuffer
						| EBufferUsageFlags::IndexBuffer))
			{
				AllocationCandidate = EVulkanAllocationClassCandidate::TransferUpload;
			}
		}

		const FVulkanMemoryManager& MemoryManager = Device.GetMemoryManager();
		bAllowAliasing = InCreateDesc.Aliasing == ERHITransientAliasing::Enabled || AliasSource != nullptr;
		vk::Result Result;
		if (AliasSource)
		{
			require(AliasSource->bAllowAliasing && !bUniformPage
				&& AllocationCandidate == EVulkanAllocationClassCandidate::DeviceLocal && &AliasSource->Device == &Device);
			AliasOwner = AliasSource->AliasOwner ? AliasSource->AliasOwner.GetReference() : AliasSource;
			Allocation = AliasSource->Allocation;
			Result = MemoryManager.CreateAliasingBuffer(Allocation, BufferInfo, Buffer);
		}
		else Result = MemoryManager.CreateBuffer(Allocation, Buffer, AllocationCandidate,
			BufferInfo, DebugName.c_str(), bAllowAliasing);
		static std::atomic<uint64> NextHandleId{1};
		if (Result == vk::Result::eSuccess) HandleId = NextHandleId.fetch_add(1, std::memory_order_relaxed);
		if (OutResult) *OutResult = Result;
		if (Result != vk::Result::eSuccess)
		{
			Buffer = nullptr;
			Allocation = {};
			if (!OutResult) TerminateVulkanFailure(Result, "Vulkan buffer allocation");
		}
		Device.GetRHI().GetDebugUtils().NameObjectLazy(Buffer, [&] { return std::string_view(DebugName); });
	}

	FVulkanBuffer::FVulkanBuffer(FVulkanDevice& InDevice, const FRHIBufferCreateDesc& InDesc,
		TRefCountPtr<FVulkanBuffer> Page, uint32 Offset, uint32 MappedSize)
		: FRHIBuffer(InDesc), Device(InDevice),
		PageBuffer(std::move(Page)), PageOffset(Offset), PageSize(MappedSize)
	{
		require(PageBuffer && MappedSize == InDesc.Size && uint64(Offset) + MappedSize <= PageBuffer->GetSize());
	}

	namespace
	{
		using FMappedBufferOwner = TRefCountPtr<FVulkanBuffer>;
		class FVulkanMappedBufferWrite final : public FRHIBufferMappedWrite
		{
		public:
			FVulkanMappedBufferWrite(std::shared_ptr<FRHIDynamicBufferWriteRange> InRange, uint32 InOffset)
				: Range(std::move(InRange)), Offset(InOffset) {}
			auto GetData() const -> void* override
			{ return static_cast<std::byte*>(Range->GetData()) + Offset; }
			auto Commit(IRHICommandContext& Context, FRHIBuffer* Buffer,
				uint32 WriteOffset, uint32 Size) -> void override
			{
				FVulkanBuffer::Cast(Buffer)->CommitMappedWrite(
					FVulkanCommandListContext::FromContext(Context), Range, WriteOffset, Size);
			}
		private:
			std::shared_ptr<FRHIDynamicBufferWriteRange> Range;
			uint32 Offset;
		};
	}

	auto FVulkanBuffer::GetBackingBuffer() -> FVulkanBuffer*
	{
		return ActiveWriteRange
			? static_cast<FMappedBufferOwner*>(ActiveWriteRange->GetOwner().get())->GetReference() : this;
	}
	auto FVulkanBuffer::GetBackingBuffer() const -> const FVulkanBuffer*
	{
		return ActiveWriteRange
			? static_cast<const FMappedBufferOwner*>(ActiveWriteRange->GetOwner().get())->GetReference() : this;
	}

	auto FVulkanBuffer::InitializeMappedWrites() -> void
	{
		const auto Required = EBufferUsageFlags::Dynamic | EBufferUsageFlags::CPUWriteDiscard;
		const auto Bindings = EBufferUsageFlags::VertexBuffer | EBufferUsageFlags::IndexBuffer
			| EBufferUsageFlags::StructuredBuffer | EBufferUsageFlags::ByteAddressBuffer
			| EBufferUsageFlags::FormattedBuffer | EBufferUsageFlags::ShaderResource | EBufferUsageFlags::UnorderedAccess;
		const auto Allowed = Required | Bindings | EBufferUsageFlags::DestinationCopy
			| EBufferUsageFlags::SourceCopy | EBufferUsageFlags::DrawIndirect;
		if (!EnumHasAllFlags(GetUsage(), Required) || EnumHasAnyFlags(GetUsage(), ~Allowed)
			|| !EnumHasAnyFlags(GetUsage(), Bindings)
			|| !GetMappedPointer()) return;
		bSupportsMappedWrites = true;
		Device.GetDynamicBufferPool().EnsureInitialPage();
	}

	auto FVulkanBuffer::TryAcquireMappedWrite(uint32 Offset, uint32 Size)
		-> std::shared_ptr<FRHIBufferMappedWrite>
	{
		require(Size && Offset <= GetSize() && Size <= GetSize() - Offset);
		auto Range = bSupportsMappedWrites
			? Device.GetDynamicBufferPool().TryAcquire(GetSize(), nullptr)
			: std::shared_ptr<FRHIDynamicBufferWriteRange>{};
		if (Range)
		{
			auto Desc = FRHIBufferCreateDesc::Create(DebugName.c_str(), GetDesc());
			Desc.Usage &= ~EBufferUsageFlags::CPUWriteDiscard;
			auto Page = static_cast<FMappedBufferOwner*>(Range->GetOwner().get())->GetReference();
			auto Owner = std::make_shared<FMappedBufferOwner>(new FVulkanBuffer(Device, Desc, Page, Range->GetOffset(), Range->GetSize()));
			Range->SetOwner(std::move(Owner));
			return std::make_shared<FVulkanMappedBufferWrite>(std::move(Range), Offset);
		}
		return {};
	}

	void FVulkanViewableResource::LinkHead(FVulkanLinkedView& View)
	{
		View.PreviousLink = &LinkedViews;
		View.Next = LinkedViews;
		if (LinkedViews) LinkedViews->PreviousLink = &View.Next;
		LinkedViews = &View;
	}

	void FVulkanViewableResource::Unlink(FVulkanLinkedView& View)
	{
		*View.PreviousLink = View.Next;
		if (View.Next) View.Next->PreviousLink = View.PreviousLink;
	}

	auto FVulkanBuffer::LinkView(FVulkanLinkedView& View) -> void
	{
		UpdateView(View);
		if (CanRename()) LinkHead(View);
	}

	auto FVulkanBuffer::UnlinkView(FVulkanLinkedView& View) -> void
	{
		if (View.PreviousLink) Unlink(View);
		if (View.Handle)
			Device.GetDeferredDeletionQueue().EnqueueResource(FDeferredDeletionQueue::EType::BufferView, View.Handle);
	}

	auto FVulkanBuffer::UpdateView(FVulkanLinkedView& View) -> void
	{
		const uint64 Offset = GetBackingOffset() + View.Desc.Offset;
		if (View.Desc.Type != ERHIBufferViewType::Formatted)
		{
			View.BufferInfo = vk::DescriptorBufferInfo(GetHandle(), Offset, View.Desc.Size);
			View.HandleId = GetHandleId();
			return;
		}
		vk::BufferViewCreateInfo Info;
		Info.setBuffer(GetHandle()).setFormat(ToVulkan_PixelFormat(View.Desc.Format))
			.setOffset(Offset).setRange(View.Desc.Size);
		vk::BufferView Handle;
		const auto Status = Device.GetHandle().createBufferView(&Info, nullptr, &Handle);
		if (Status != vk::Result::eSuccess) TerminateVulkanFailure(Status, "Vulkan texel view creation");
		Device.GetRHI().GetDebugUtils().NameObjectLazy(Handle,
			[&] { return std::format("{}.BufferView", GetDebugName()); });
		if (View.Handle)
			Device.GetDeferredDeletionQueue().EnqueueResource(FDeferredDeletionQueue::EType::BufferView, View.Handle);
		static std::atomic<uint64> NextViewId{1};
		View.Handle = Handle;
		View.ViewId = NextViewId.fetch_add(1, std::memory_order_relaxed);
	}

	auto FVulkanBuffer::Rename(std::shared_ptr<FRHIDynamicBufferWriteRange> Range) -> void
	{
		if (ActiveWriteRange == Range) return;
		ActiveWriteRange = std::move(Range);
		for (auto* View = LinkedViews; View; View = View->Next) UpdateView(*View);
	}

	auto FVulkanBuffer::PrepareDiscardWrite(IRHICommandContext& Context) -> void
	{
		CheckRHIExecutionThread();
		Rename({});
		SetTrackedAccess({});
		Context.RecordValidationAccess({this, 0, GetSize()}, ERHIAccess::None);
		FVulkanCommandListContext::FromContext(Context).RefreshBufferBindings(this);
		if (bSupportsMappedWrites) Device.GetDynamicBufferPool().ProcessGrowthRequest();
	}

	auto FVulkanBuffer::CommitMappedWrite(FVulkanCommandListContext& Context,
		std::shared_ptr<FRHIDynamicBufferWriteRange> Range, uint32 Offset, uint32 Size) -> void
	{
		CheckRHIExecutionThread();
		Rename(std::move(Range));
		SetTrackedAccess({});
		auto* Backing = GetBackingBuffer();
		Backing->FlushMappedMemory(Offset, Size);
		Context.RecordValidationAccess({Backing, Offset, Size}, ERHIAccess::HostWrite);
		Context.RefreshBufferBindings(this);
		const std::array Transition{FRHITransitionInfo{
			this, Offset, Size, ERHIAccess::HostWrite, ERHIAccess::TransferWrite}};
		Context.GetHighestLevelContext().RHITransition(Transition);
	}

	FVulkanBuffer::~FVulkanBuffer()
	{
		check(!LinkedViews);
		CheckRHIExecutionThread();
		if (Buffer && AliasOwner)
		{
			Device.GetDeferredDeletionQueue().EnqueueResource(FDeferredDeletionQueue::EType::Buffer, Buffer);
		}
		else if (Buffer && Allocation.IsValid())
		{
			Device.GetDeferredDeletionQueue().EnqueueResource(
				FDeferredDeletionQueue::EType::Buffer, Buffer, Allocation);
		}
	}

	auto FVulkanBuffer::Write(
		FVulkanCommandListContext& Context,
		uint32 Offset,
		FByteView Data) -> void
	{
		CheckRHIExecutionThread();
		check(!Data.empty() && Offset <= Desc.Size && Data.size() <= Desc.Size - Offset);
		require(!bUniformBacking);
		// A patch can overlap a draw already recorded against the same slice.
		// Order it on the GPU, including writes after a pool miss.
		if (void* MappedData = GetMappedPointer(); MappedData && !bSupportsMappedWrites)
		{
			std::memcpy(static_cast<std::byte*>(MappedData) + Offset, Data.data(), Data.size());
			FlushMappedMemory(Offset, static_cast<uint32>(Data.size()));
			Context.RecordValidationAccess({this, Offset, Data.size()}, ERHIAccess::HostWrite);
			const std::array Transition{FRHITransitionInfo{
				this, Offset, Data.size(), ERHIAccess::HostWrite, ERHIAccess::TransferWrite}};
			Context.GetHighestLevelContext().RHITransition(Transition);
			return;
		}

		const uint64 Alignment = std::max<uint64>(16,
			Device.GetGpuProperties().limits.nonCoherentAtomSize);
		FVulkanTransferRange Staging = Context.AcquireUploadRange(Data.size(), Alignment);
		FVulkanBuffer* StagingBuffer = Staging.GetBuffer();
		GVulkanMemoryBaselineTracker.RecordUpload(Data.size());
		std::memcpy(Staging.GetMappedPointer(), Data.data(), Data.size());
		Staging.Flush();
		Context.RecordValidationAccess({StagingBuffer, Staging.GetOffset(), Data.size()}, ERHIAccess::HostWrite);
		const std::array StagingTransition{FRHITransitionInfo{
			StagingBuffer, Staging.GetOffset(), Data.size(),
			ERHIAccess::HostWrite, ERHIAccess::TransferRead}};
		Context.GetHighestLevelContext().RHITransition(StagingTransition);
		const std::array PreCopyTransition{FRHITransitionInfo{
			this, Offset, Data.size(), ERHIAccess::Discard, ERHIAccess::TransferWrite}};
		Context.GetHighestLevelContext().RHITransition(PreCopyTransition);
		const std::array CopyRegions{FRHIBufferCopyRegion{
			Staging.GetOffset(), Offset, Data.size()}};
		Context.GetHighestLevelContext().RHICopyBuffer(StagingBuffer, this, CopyRegions);
		Staging.Retire();
	}

	auto FVulkanBuffer::GetMappedPointer() const -> void*
	{
		const auto* Backing = GetBackingBuffer();
		return Backing->PageBuffer
			? static_cast<std::byte*>(Backing->PageBuffer->GetMappedPointer()) + Backing->PageOffset
			: Backing->Allocation.GetMappedData();
	}

	auto FVulkanBuffer::GetMemoryPropertyFlags() const
		-> vk::MemoryPropertyFlags
	{
		const auto* Backing = GetBackingBuffer();
		return Backing->PageBuffer ? Backing->PageBuffer->GetMemoryPropertyFlags()
			: Device.GetMemoryManager().GetMemoryType(Backing->Allocation).propertyFlags;
	}

	auto FVulkanBuffer::FlushMappedMemory(uint32 Offset, uint32 Size) -> void
	{
		auto* Backing = GetBackingBuffer();
		if (Backing->PageBuffer)
		{
			require(Offset <= Backing->PageSize && (!Size || Size <= Backing->PageSize - Offset));
			Backing->PageBuffer->FlushMappedMemory(Backing->PageOffset + Offset, Size ? Size : Backing->PageSize - Offset);
			return;
		}
		const vk::DeviceSize FlushSize = Size != 0 ? Size : VK_WHOLE_SIZE;
		Device.GetMemoryManager().Flush(GetBackingBuffer()->Allocation, Offset, FlushSize);
	}

	auto FVulkanBuffer::InvalidateMappedMemory(uint32 Offset, uint32 Size) -> void
	{
		auto* Backing = GetBackingBuffer();
		if (Backing->PageBuffer)
		{
			require(Offset <= Backing->PageSize && (!Size || Size <= Backing->PageSize - Offset));
			Backing->PageBuffer->InvalidateMappedMemory(Backing->PageOffset + Offset, Size ? Size : Backing->PageSize - Offset);
			return;
		}
		const vk::DeviceSize InvalidateSize = Size != 0 ? Size : VK_WHOLE_SIZE;
		Device.GetMemoryManager().Invalidate(GetBackingBuffer()->Allocation, Offset, InvalidateSize);
	}

	auto FVulkanDynamicRHI::RHICreateAliasedBuffer(const FRHIBufferCreateDesc& Desc, FRHIBuffer* Source) noexcept -> FBufferRHIRef
	{
		if (!Source || !FVulkanBuffer::Cast(Source)->IsAliasable()
			|| EnumHasAnyFlags(Desc.Usage, EBufferUsageFlags::Dynamic | EBufferUsageFlags::KeepCPUAccessible)
			|| Desc.InitialData.Data) RHITerminateOnFailure("native resource creation", "invalid or unsupported creation request");
		FRHIBufferCreateDesc Normalized = Desc;
		if (EnumHasAnyFlags(Normalized.Usage, EBufferUsageFlags::Static)) Normalized.Usage |= EBufferUsageFlags::DestinationCopy;
		if (Source->GetSize() != Normalized.Size || Source->GetStride() != Normalized.Stride
			|| Source->GetUsage() != Normalized.Usage) RHITerminateOnFailure("native resource creation", "invalid or unsupported creation request");
		vk::Result Result;
		FBufferRHIRef Buffer = new FVulkanBuffer(*Device, Normalized, false, &Result, FVulkanBuffer::Cast(Source));
		if (Result != vk::Result::eSuccess)
		{
			TerminateVulkanFailure(Result, "Vulkan aliased buffer allocation");
		}
		return Buffer;
	}

	auto FVulkanDynamicRHI::RHICreateBuffer(FRHICommandListImmediate& RHICmdList, const FRHIBufferCreateDesc& CreateDesc) noexcept -> FBufferRHIRef
	{
		if (CreateDesc.Aliasing == ERHITransientAliasing::Enabled && (CreateDesc.InitialData.Data ||
			EnumHasAnyFlags(CreateDesc.Usage, EBufferUsageFlags::Dynamic | EBufferUsageFlags::KeepCPUAccessible)))
			RHITerminateOnFailure("transient buffer creation", "alias roots require device-local storage and ordered initialization");
		FRHIBufferCreateDesc NormalizedDesc = CreateDesc;
		if (EnumHasAnyFlags(NormalizedDesc.Usage, EBufferUsageFlags::Static | EBufferUsageFlags::CPUWriteDiscard)
			|| NormalizedDesc.InitialData.Data != nullptr)
		{
			NormalizedDesc.Usage |= EBufferUsageFlags::DestinationCopy;
		}
		vk::Result CreationResult;
		FBufferRHIRef Result = new FVulkanBuffer(*Device, NormalizedDesc, false, &CreationResult);
		if (CreationResult != vk::Result::eSuccess)
		{
			TerminateVulkanFailure(CreationResult, "Vulkan buffer allocation");
		}
		auto* CreatedBuffer = FVulkanBuffer::Cast(Result.GetReference());
		CreatedBuffer->InitializeMappedWrites();
		auto& InitialData = CreateDesc.InitialData;
		if (InitialData.Data)
		{
			RHICmdList.WriteBuffer(CreatedBuffer, InitialData.Data, InitialData.Size, 0);
			const ERHIAccess InitialAccess = GetCanonicalBufferAccess(CreateDesc.Usage);
			if (InitialAccess != ERHIAccess::None)
			{
				if (InitialData.Size == CreatedBuffer->GetSize())
					RHICmdList.Transition(std::array{FRHITransitionInfo::Whole(CreatedBuffer, ERHIAccess::TransferWrite, InitialAccess)});
				else
					RHICmdList.TransitionInternal(std::array{FRHITransitionInfo{
						CreatedBuffer, 0, InitialData.Size, ERHIAccess::TransferWrite, InitialAccess}});
			}
		}
		return Result;
	}

} // namespace Durin::VulkanRHI
