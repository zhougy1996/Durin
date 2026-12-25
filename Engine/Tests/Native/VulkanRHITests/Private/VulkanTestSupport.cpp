#include "../../RHISubmissionTestAccess.h"
#include "VulkanTestSupport.h"
#include "RHITransition.h"

#include "VulkanRHIPrivate.h"
#include "Threading/RunnableThread.h"
#include "Backend/RHICompletionBackend.h"
#include "VulkanGPUTiming.h"

#include "RHICommandList.h"

#include "VulkanDevice.h"
#include "VulkanBuffer.h"
#include "VulkanUniformBufferPool.h"
#include "VulkanDescriptorSets.h"
#include "VulkanSubmission.h"
#include "VulkanSubmissionTestSupport.h"
#include "VulkanCommandBuffer.h"
#include "VulkanContext.h"
#include "VulkanDynamicRHI.h"
#include "VulkanQueue.h"
#include "VulkanTransition.h"
#include "VulkanTexture.h"
#include "VulkanTransferArena.h"

namespace Durin::VulkanRHI
{
	namespace
	{
		auto GetTestDevice(FVulkanDynamicRHI& RHI = FVulkanDynamicRHI::Get()) -> FVulkanDevice*
		{
			return GetVulkanDeviceForTest(RHI);
		}
	}

	auto TestVulkanUniformBufferAdmission() -> bool
	{
		constexpr uint64 PageSize = 4ull * 1024 * 1024;
		auto Admission = std::make_shared<FVulkanUniformBufferAdmission>(256);
		auto A = Admission->Reserve(1), B = Admission->Reserve(1), Tail = Admission->Reserve(PageSize - 512);
		if (!A || !B || !Tail) return false;
		if (A->Slot.Offset != 0 || B->Slot.Offset != 256
			|| Tail->Slot.Offset != 512) return false;
		// Fragmented pages grow without waiting; released adjacent intervals are reused.
		B.reset();
		auto Grown = Admission->Reserve(512);
		if (!Grown || Grown->Slot.Page == A->Slot.Page) return false;
		A.reset();
		auto Reused = Admission->Reserve(512);
		if (!Reused || Reused->Slot.Page != 0 || Reused->Slot.Offset != 0) return false;
		Reused.reset(); Tail.reset(); Grown.reset();

		// Release the middle last to bridge two holes. A retained reference pins the right edge.
		auto Left = Admission->Reserve(256), Middle = Admission->Reserve(257);
		auto Right = Admission->Reserve(256), Pin = Admission->Reserve(1);
		if (Middle->Slot.Size != 512 || Pin->Slot.Offset != 1024) return false;
		auto Reader = Pin;
		Left.reset(); Right.reset(); Middle.reset(); Pin.reset();
		auto Prefix = Admission->Reserve(768), Rest = Admission->Reserve(256);
		if (Prefix->Slot.Page != 0 || Prefix->Slot.Offset != 0 || Rest->Slot.Offset != 768) return false;
		auto After = Admission->Reserve(256);
		if (After->Slot.Offset != 1280) return false;
		Reader.reset(); After.reset(); Rest.reset(); Prefix.reset();
		auto Whole = Admission->Reserve(PageSize);
		if (Whole->Slot.Page != 0 || Whole->Slot.Offset != 0) return false;
		Whole.reset();
		std::vector<std::shared_ptr<FVulkanUniformBufferAdmission::FReservation>> Concurrent(16);
		std::vector<std::thread> Threads;
		for (size_t Index = 0; Index < Concurrent.size(); ++Index)
			Threads.emplace_back([&, Index] { Concurrent[Index] = Admission->Reserve(PageSize / 8); });
		for (auto& Thread : Threads) Thread.join();
		std::array<bool, 16> Occupied{};
		for (const auto& Item : Concurrent)
		{
			const auto& Slot = Item->Slot;
			constexpr auto Chunk = PageSize / 8;
			if (Slot.Page >= 2 || Slot.Offset >= PageSize || Slot.Offset % Chunk || Slot.Size != Chunk) return false;
			if (std::exchange(Occupied[Slot.Page * 8 + Slot.Offset / Chunk], true)) return false;
		}
		return true;
	}

	auto PollVulkanGPUTimingForTest(FVulkanDynamicRHI& RHI) -> void
	{
		auto& Device = *GetTestDevice(RHI);
		Device.PollQueues();
	}
	auto ReserveVulkanUniformBufferBackingForTest(uint32 Size) -> std::shared_ptr<void>
	{
		auto* Device = GetTestDevice();
		require(Device);
		return Device->GetUniformBufferPool().Reserve(Size);
	}
	auto RunVulkanQueueHandoffForTesting(bool bSynchronization2) -> FVulkanQueueHandoffTestResult
	{
		CheckRHIExecutionThread();
		auto& RHI = FVulkanDynamicRHI::Get();
		auto& Device = *GetTestDevice(RHI);
		auto& Graphics = *Device.GetImmediateContext();
		auto& SourceQueue = *Device.GetGraphicsQueue();
		require(Device.GetComputeQueue());
		auto& DestinationQueue = *Device.GetComputeQueue();
		require(&SourceQueue != &DestinationQueue);
		const auto Usage = EBufferUsageFlags::Static | EBufferUsageFlags::SourceCopy | EBufferUsageFlags::DestinationCopy;
		TRefCountPtr<FVulkanBuffer> Page = new FVulkanBuffer(Device,
			FRHIBufferCreateDesc::Create("QueueHandoffPage", 128, 4, Usage));
		const auto Slice = FRHIBufferCreateDesc::Create("QueueHandoffBuffer", 64, 4, Usage);
		TRefCountPtr<FVulkanBuffer> Neighbor = new FVulkanBuffer(Device, Slice, Page, 0, 64);
		TRefCountPtr<FVulkanBuffer> Shared = new FVulkanBuffer(Device, Slice, Page, 64, 64);
		require(Neighbor->GetStateTracker().Claim(SourceQueue.GetFamilyIndex()));
		TRefCountPtr<FVulkanBuffer> Readback = new FVulkanBuffer(Device,
			FRHIBufferCreateDesc::Create("QueueHandoffReadback", 80, 4,
				EBufferUsageFlags::Dynamic | EBufferUsageFlags::DestinationCopy | EBufferUsageFlags::KeepCPUAccessible));
		TRefCountPtr<FVulkanTexture> Texture = new FVulkanTexture(Device,
			FRHITextureCreateDesc::Create2D("QueueHandoffTexture", 4, 4, EPixelFormat::RGBA8_UNORM)
				.SetNumMips(2).SetFlags(ETextureCreateFlags::SourceCopy | ETextureCreateFlags::DestinationCopy));
		auto& Compute = *Device.GetQueueContext(DestinationQueue.GetId());
		struct FDrainBeforePoolDestruction
		{
			FVulkanDevice& Device;
			~FDrainBeforePoolDestruction() { try { Device.WaitUtilIdle(); } catch (const vk::SystemError&) {} }
		} Drain{Device};
		const FRHITextureSubresourceRange Range{ERHITextureAspect::Color, 1, 1, 0, 1};
		const std::array InitializeBuffer{FRHITransitionInfo{Shared.GetReference(), ERHIAccess::None, ERHIAccess::TransferWrite}};
		const std::array InitializeTexture{FRHITransitionInfo{Texture.GetReference(), Range, ERHIAccess::None, ERHIAccess::TransferWrite}};
		Graphics.GetHighestLevelContext().RHITransition(InitializeBuffer);
		Graphics.GetHighestLevelContext().RHITransition(InitializeTexture);
		Graphics.GetCommandBuffer()->GetHandle().fillBuffer(Shared->GetHandle(), Shared->GetBackingOffset(), 64, 0x12345678, GetVulkanTestDispatcher());
		Graphics.GetCommandBuffer()->GetHandle().clearColorImage(Texture->Image, vk::ImageLayout::eTransferDstOptimal,
			vk::ClearColorValue(std::array<float, 4>{1, 0, 0, 1}), vk::ImageSubresourceRange(vk::ImageAspectFlagBits::eColor, 1, 1, 0, 1), GetVulkanTestDispatcher());
		const std::array BufferTransitions{FRHITransitionInfo::Whole(Shared.GetReference(), ERHIAccess::TransferWrite, ERHIAccess::TransferRead)};
		const std::array TextureTransitions{FRHITransitionInfo{Texture.GetReference(), Range, ERHIAccess::TransferWrite, ERHIAccess::TransferRead}};
		auto Transfer = FVulkanTransition::Create(Device,
			{ERHIPipeline::Graphics, ERHIPipeline::AsyncCompute, {BufferTransitions.front(), TextureTransitions.front()}},
			bSynchronization2);
		require(Transfer);
		// A canceled later recording must not replace the release's producer sync point.
		auto LaterGraphics = std::make_unique<FVulkanPayload>(SourceQueue,
			SourceQueue.CreateSyncPoint());
		Graphics.GetHighestLevelContext().RHIBeginTransition(Transfer);
		LaterGraphics.reset();
		Device.GetSubmissionCoordinator().EnqueueContext(Graphics);
		Graphics.GetHighestLevelContext().RHIGetQueueContext(DestinationQueue.GetId());
		Compute.GetHighestLevelContext().RHIEndTransition(Transfer);
		const std::array InitializeReadback{FRHITransitionInfo{Readback.GetReference(), ERHIAccess::None, ERHIAccess::TransferWrite}};
		Compute.GetHighestLevelContext().RHITransition(InitializeReadback);
		Compute.GetCommandBuffer()->GetHandle().copyBuffer(Shared->GetHandle(), Readback->GetHandle(), vk::BufferCopy(Shared->GetBackingOffset(), 0, 64), GetVulkanTestDispatcher());
		const vk::BufferImageCopy ImageCopy(64, 0, 0, {vk::ImageAspectFlagBits::eColor, 1, 0, 1}, {0, 0, 0}, {2, 2, 1});
		Compute.GetCommandBuffer()->GetHandle().copyImageToBuffer(Texture->Image, vk::ImageLayout::eTransferSrcOptimal, Readback->GetHandle(), ImageCopy, GetVulkanTestDispatcher());
		const std::array HostRead{FRHITransitionInfo{Readback.GetReference(), ERHIAccess::TransferWrite, ERHIAccess::HostRead}};
		Compute.GetHighestLevelContext().RHITransition(HostRead);
		// Seal consumer first; the coordinator orders its still-unsubmitted release.
		Device.GetSubmissionCoordinator().SubmitPendingContexts(&Compute);
		const auto Completion = DestinationQueue.GetLastAssignedSyncPoint();
		std::weak_ptr<FVulkanTransition> Observer = Transfer;
		Transfer.reset();
		FVulkanQueueHandoffTestResult Result;
		Result.bRetainedUntilCompletion = !Observer.expired();
		require(DestinationQueue.WaitForSyncPoint(Completion, 1'000'000'000) == ERHIGPUWaitResult::Complete);
		Device.PollQueues();
		Result.bReleasedAfterCompletion = Observer.expired();
		Readback->InvalidateMappedMemory(0, 80);
		const auto* Words = static_cast<const uint32*>(Readback->GetMappedPointer());
		Result.bBufferMatched = std::ranges::all_of(std::span{Words, 16}, [](uint32 Value) { return Value == 0x12345678; });
		Result.bTextureMatched = std::ranges::all_of(std::span{Words + 16, 4}, [](uint32 Value) { return Value == 0xff0000ff; });
		Result.bOwnershipMatched = Shared->GetStateTracker().CanUse(DestinationQueue.GetFamilyIndex())
			&& (SourceQueue.GetFamilyIndex() == DestinationQueue.GetFamilyIndex()
				|| !Shared->GetStateTracker().CanUse(SourceQueue.GetFamilyIndex()))
			&& Neighbor->GetStateTracker().CanUse(SourceQueue.GetFamilyIndex())
			&& Texture->GetStateTracker().CanUseOwnership({ERHITextureAspect::Color, 0, 1, 0, 1}, SourceQueue.GetFamilyIndex());
		return Result;
	}

	auto RunVulkanCrossQueueWaitForTesting() -> FVulkanCrossQueueWaitTestResult
	{
		CheckRHIExecutionThread();
		auto& Device = *GetTestDevice();
		require(Device.GetComputeQueue());
		auto& Compute = *Device.GetComputeQueue();
		auto& Graphics = *Device.GetGraphicsQueue();
		require(&Compute != &Graphics && Device.SupportsTimelineSemaphores());
		vk::SemaphoreTypeCreateInfo GateType(vk::SemaphoreType::eTimeline, 0);
		vk::SemaphoreCreateInfo GateInfo;
		GateInfo.setPNext(&GateType);
		const auto Gate = Device.GetHandle().createSemaphore(GateInfo, nullptr, GetVulkanTestDispatcher());
		bool bGateReleased = false;
		auto ReleaseGate = [&] {
			if (bGateReleased) return;
			const vk::SemaphoreSignalInfo Signal(Gate, 1);
			if (Device.GetGpuProperties().apiVersion >= VK_API_VERSION_1_2)
				Device.GetHandle().signalSemaphore(Signal, GetVulkanTestDispatcher());
			else Device.GetHandle().signalSemaphoreKHR(Signal, GetVulkanTestDispatcher());
			bGateReleased = true;
		};
		FVulkanTransferArena TestTransfers(Device, {
			.AllocationClass = EVulkanAllocationClassCandidate::TransferUpload,
			.PageSize = 256, .MaxPageCount = 1, .DebugName = "DelayedComputeTransfer"});
		constexpr uint64 AdmissionPage = 4ull * 1024 * 1024;
		auto TestUniforms = std::make_shared<FVulkanUniformBufferAdmission>(256);
		auto UniformOwner = TestUniforms->Reserve(AdmissionPage);
		require(UniformOwner);
		const auto UniformSlot = UniformOwner->Slot;
		auto Submit = [&](FVulkanQueue& Queue, FVulkanGPUTimingQuery* Timing = nullptr) {
			auto& Context = *Device.GetQueueContext(Queue.GetId());
			if (Timing)
			{
				require(Timing->TryReserveRecording());
				static_cast<IRHICommandContext&>(Context).RHIBeginGPUTimingQuery(Timing);
				static_cast<IRHICommandContext&>(Context).RHIEndGPUTimingQuery(Timing);
			}
			auto Payload = Context.Finalize();
			if (&Queue == &Compute)
			{
				auto Allocation = TestTransfers.Acquire(256, 16, Payload->GetSyncPoint());
				require(Allocation.Range);
				Payload->RetainAllocation(Allocation.Range.GetAllocationOwner());
				// Destruction before submission must preserve the payload's interval.
			}
			if (UniformOwner) Payload->RetainAllocation(UniformOwner);
			return SubmitTestPayload(Device.GetSubmissionCoordinator(), std::move(Payload));
		};
		FVulkanCrossQueueWaitTestResult Result;
		Result.bTimingSupported = Device.GetQueueFamilyProperties(Compute.GetFamilyIndex()).timestampValidBits != 0;
		DURIN_DEBUG("Compute timestamp validation: family={}, supported={}", Compute.GetFamilyIndex(), Result.bTimingSupported);
		auto Timing = Result.bTimingSupported ? Device.GetGPUTimingManager().CreateQuery() : nullptr;
		require(!Result.bTimingSupported || Timing);
		try
		{
			const vk::DescriptorSetLayoutBinding Binding(0, vk::DescriptorType::eSampler, 1, vk::ShaderStageFlagBits::eCompute);
			const auto Layout = Device.GetHandle().createDescriptorSetLayout(vk::DescriptorSetLayoutCreateInfo().setBindings(Binding), nullptr, GetVulkanTestDispatcher());
			struct FLayoutOwner
			{
				FVulkanDevice& Device;
				vk::DescriptorSetLayout Layout;
				~FLayoutOwner() { Device.GetHandle().destroyDescriptorSetLayout(Layout, nullptr, GetVulkanTestDispatcher()); }
			} LayoutOwner{Device, Layout};
			const std::array Layouts{Layout};
			std::array<vk::DescriptorSet, 1> Sets;
			FVulkanDescriptorRequirements Requirements;
			Requirements.MaxSets = 1;
			Requirements[vk::DescriptorType::eSampler] = 1;
			const FVulkanDescriptorPoolUsage Usage(Requirements);
			auto& ComputeContext = *Device.GetQueueContext(Compute.GetId());
			auto& ComputePools = ComputeContext.GetDescriptorPoolSetContainer();
			// Cross both growth boundaries before delaying this payload on the GPU.
			for (uint32 Index = 0; Index < 97; ++Index)
			{
				ComputeContext.AllocateDescriptorSets(Usage, Layouts, Sets);
				require(Sets.front());
			}
			const uint64 GateValue = 1;
			const vk::PipelineStageFlags Stage = vk::PipelineStageFlagBits::eAllCommands;
			vk::TimelineSemaphoreSubmitInfo GateTimeline;
			GateTimeline.setWaitSemaphoreValues(GateValue);
			vk::SubmitInfo GateSubmit;
			GateSubmit.setPNext(&GateTimeline).setWaitSemaphores(Gate).setWaitDstStageMask(Stage);
			Compute.GetHandle().submit(GateSubmit, {}, GetVulkanTestDispatcher());
			const auto Producer = Submit(Compute, Timing.GetReference());
			// A graphics frame can pace independently while compute still owns resources.
			auto& FrameContext = *static_cast<IRHICommandContext*>(Device.GetImmediateContext());
			FRHISubmissionTestAccess::SubmitFrame(FrameContext);
			FrameContext.RHIEndFrame();
			Device.GetCurrentFrame().Prepare();
			Result.bFramePacingIndependent = Producer.GetState() == ERHIGPUSubmissionState::Submitted;
			// While compute is blocked, graphics must use a separate container.
			auto& GraphicsPools = Device.GetImmediateContext()->GetDescriptorPoolSetContainer();
			require(&GraphicsPools != &ComputePools);
			Device.GetImmediateContext()->AllocateDescriptorSets(Usage, Layouts, Sets);
			auto& Manager = Device.GetDescriptorPoolsManager();
			// Both containers are still held, even past the idle age.
			for (int Index = 0; Index < 3; ++Index) require(!Manager.GC());
			const auto Independent = Submit(Graphics);
			require(Graphics.WaitForSyncPoint(Independent, 1'000'000'000) == ERHIGPUWaitResult::Complete);
			Device.PollQueues();
			Result.bTimingBlocked = Timing && Timing->GetResult().State == ERHIGPUTimingResultState::Pending;
			Result.bTransferReuseBlocked = !TestTransfers.Acquire(256, 16, Producer).Range;
			UniformOwner.reset();
			const auto ConcurrentUniform = TestUniforms->Reserve(AdmissionPage);
			Result.bUniformReuseBlocked = ConcurrentUniform->Slot.Page != UniformSlot.Page;
			require(&Device.GetImmediateContext()->GetDescriptorPoolSetContainer() == &GraphicsPools);
			// Two submit infos, one native submit. The second cannot finish until Gate opens.
			auto Early = Device.GetImmediateContext()->Finalize();
			const auto EarlySignal = Early->GetSyncPoint();
			auto EarlyOwner = std::make_shared<int>(42);
			std::weak_ptr<int> EarlyObserver = EarlyOwner;
			Early->RetainAllocation(EarlyOwner);
			EarlyOwner.reset();
			auto Late = Device.GetImmediateContext()->Finalize();
			const auto Consumer = Late->GetSyncPoint();
			Late->AddCompletionWait(Producer);
			Late->AddCompletionWait(Producer); // Deduplicate native waits on the same semaphore.
			std::vector<std::unique_ptr<FVulkanPayload>> Pair;
			Pair.push_back(std::move(Early));
			Pair.push_back(std::move(Late));
			SubmitTestPayloads(Device.GetSubmissionCoordinator(), std::move(Pair));
			require(Graphics.WaitForSyncPoint(EarlySignal, 1'000'000'000) == ERHIGPUWaitResult::Complete);
			require(EarlyObserver.expired() && Consumer.GetState() == ERHIGPUSubmissionState::Submitted);
			require(&Device.GetImmediateContext()->GetDescriptorPoolSetContainer() == &GraphicsPools);
			Device.GetImmediateContext()->Finalize().reset();
			auto Retired = std::make_shared<std::atomic<bool>>(false);
			Device.GetSubmissionCoordinator().EnqueueEndOfPipeTask(
				[Retired](bool Completed) { *Retired = Completed; });
			Result.Producer = FRHIGPUSyncPointBackend::GetPoint(Producer);
			Result.Consumer = FRHIGPUSyncPointBackend::GetPoint(Consumer);
			Result.bConsumerBlocked = Graphics.WaitForSyncPoint(Consumer, 0) == ERHIGPUWaitResult::Timeout;
			Result.bRetirementBlocked = !Retired->load();
			ReleaseGate();
			require(Compute.WaitForSyncPoint(Producer, 1'000'000'000) == ERHIGPUWaitResult::Complete);
			Result.bTimingCompleted = Timing && Timing->GetResult().State == ERHIGPUTimingResultState::Ready;
			Result.bTransferReusedAfterCompletion = bool(TestTransfers.Acquire(256, 16, Producer).Range);
			Result.bCompleted = Graphics.WaitForSyncPoint(Consumer, 1'000'000'000) == ERHIGPUWaitResult::Complete
				&& Compute.WaitForSyncPoint(Producer, 1'000'000'000) == ERHIGPUWaitResult::Complete;
			Device.WaitUtilIdle();
			Result.bCompleted &= Retired->load();
			auto ReusedUniform = TestUniforms->Reserve(AdmissionPage);
			Result.bUniformReusedAfterCompletion = ReusedUniform
				&& ReusedUniform->Slot.Page == UniformSlot.Page
				&& ReusedUniform->Slot.Offset == 0;
			require(&ComputeContext.GetDescriptorPoolSetContainer() == &ComputePools);
			ComputeContext.AllocateDescriptorSets(Usage, Layouts, Sets);
			require(Sets.front());
			ComputeContext.Finalize().reset();
			Device.WaitUtilIdle();
			// Both containers were reacquired after the busy interval.
			require(!Manager.GC());
			require(!Manager.GC());
			require(Manager.GC());
			auto MakePayload = [](FVulkanQueue& Queue) {
				return std::make_unique<FVulkanPayload>(Queue, Queue.CreateSyncPoint());
			};
			auto ProducerPayload = MakePayload(Compute);
			const auto BatchProducer = ProducerPayload->GetSyncPoint();
			auto ConsumerPayload = MakePayload(Graphics);
			const auto BatchConsumer = ConsumerPayload->GetSyncPoint();
			ConsumerPayload->AddCompletionWait(BatchProducer);
			std::vector<std::unique_ptr<FVulkanPayload>> Batch;
			Batch.push_back(std::move(ConsumerPayload)); // Admission order is deliberately reversed.
			Batch.push_back(std::move(ProducerPayload));
			SubmitTestPayloads(Device.GetSubmissionCoordinator(), std::move(Batch));
			Result.bBatchOrdered = Graphics.WaitForSyncPoint(BatchConsumer,
				1'000'000'000) == ERHIGPUWaitResult::Complete;
			Device.PollQueues();
			Result.bBatchOrdered &= BatchProducer.GetState() == ERHIGPUSubmissionState::Complete;
			Result.bBatchCycleRejected = true;
			for (bool bSameQueue : {false, true})
			{
				auto First = MakePayload(Graphics);
				auto Second = MakePayload(bSameQueue ? Graphics : Compute);
				const auto FirstSyncPoint = First->GetSyncPoint(), SecondSyncPoint = Second->GetSyncPoint();
				First->AddCompletionWait(SecondSyncPoint);
				if (!bSameQueue) Second->AddCompletionWait(FirstSyncPoint);
				const auto Before = Graphics.GetLastSubmittedTimelineSemaphoreValue();
				std::vector<std::unique_ptr<FVulkanPayload>> Cycle;
				Cycle.push_back(std::move(First)); Cycle.push_back(std::move(Second));
				bool bRejected = false;
				try { SubmitTestPayloads(Device.GetSubmissionCoordinator(), std::move(Cycle)); }
				catch (const std::runtime_error&) { bRejected = true; }
				Result.bBatchCycleRejected &= bRejected && FirstSyncPoint.GetState() == ERHIGPUSubmissionState::Canceled
					&& SecondSyncPoint.GetState() == ERHIGPUSubmissionState::Canceled
					&& FRHIGPUSyncPointBackend::GetPoint(FirstSyncPoint).Value == 0
					&& FRHIGPUSyncPointBackend::GetPoint(SecondSyncPoint).Value == 0
					&& Graphics.GetLastSubmittedTimelineSemaphoreValue() == Before;
			}
			{
				auto Last = MakePayload(Graphics);
				auto Unrelated = MakePayload(Graphics);
				auto First = MakePayload(Graphics);
				auto Independent = MakePayload(Compute);
				const auto FirstSyncPoint = First->GetSyncPoint(), LastSyncPoint = Last->GetSyncPoint();
				const auto IndependentSyncPoint = Independent->GetSyncPoint();
				const auto Alias = FRHIGPUSyncPoint::Create();
				require(First->AddSyncPoint(Alias));
				Last->AddCompletionWait(Alias);
				const auto Pending = Graphics.GetPendingSubmissionCount();
				const auto BeforeGraphics = Graphics.GetLastSubmittedTimelineSemaphoreValue();
				const auto BeforeCompute = Compute.GetLastSubmittedTimelineSemaphoreValue();
				std::vector<std::unique_ptr<FVulkanPayload>> Batch;
				Batch.push_back(std::move(Independent));
				Batch.push_back(std::move(First));
				Batch.push_back(std::move(Last));
				SubmitTestPayloads(Device.GetSubmissionCoordinator(), std::move(Batch));
				Result.bBatchIgnoresUnassignedRecording =
					FRHIGPUSyncPointBackend::GetPoint(FirstSyncPoint).Value == BeforeGraphics + 1
					&& FRHIGPUSyncPointBackend::GetPoint(LastSyncPoint).Value == BeforeGraphics + 2
					&& Graphics.GetPendingSubmissionCount() == Pending + 2
					&& FRHIGPUSyncPointBackend::GetPoint(IndependentSyncPoint).Value == BeforeCompute + 1
					&& FRHIGPUSyncPointBackend::GetPoint(Unrelated->GetSyncPoint()).Value == 0
					&& Unrelated->GetSyncPoint().GetState() == ERHIGPUSubmissionState::Pending;
				Device.WaitUtilIdle();
			}
			auto Missing = MakePayload(Compute);
			auto Dependent = MakePayload(Graphics);
			const auto DependentSyncPoint = Dependent->GetSyncPoint();
			Dependent->AddCompletionWait(Missing->GetSyncPoint());
			try { SubmitTestPayload(Device.GetSubmissionCoordinator(), std::move(Dependent)); }
			catch (const std::runtime_error&) { Result.bBatchMissingProducerRejected = true; }
			Result.bBatchMissingProducerRejected &= DependentSyncPoint.GetState() == ERHIGPUSubmissionState::Canceled
				&& FRHIGPUSyncPointBackend::GetPoint(DependentSyncPoint).Value == 0
				&& Missing->GetSyncPoint().GetState() == ERHIGPUSubmissionState::Pending;
		}
		catch (...)
		{
			ReleaseGate();
			Device.WaitUtilIdle();
			Device.GetHandle().destroySemaphore(Gate, nullptr, GetVulkanTestDispatcher());
			throw;
		}
		Device.GetHandle().destroySemaphore(Gate, nullptr, GetVulkanTestDispatcher());
		return Result;
	}

	auto TestVulkanSubmissionBoundary() -> FVulkanSubmissionBoundaryTestResult
	{
		CheckRHIExecutionThread();
		auto& Device = *GetTestDevice();
		auto& Context = *Device.GetImmediateContext();
		auto& Queue = *Context.GetQueue();
		FVulkanSubmissionBoundaryTestResult Result;
		{
			// A recording can finish before an older one without retiring its resources.
			const auto LaterSyncPoint = Queue.CreateSyncPoint();
			const auto EarlierSyncPoint = Queue.CreateSyncPoint();
			auto Later = std::make_unique<FVulkanPayload>(Queue, LaterSyncPoint);
			auto Earlier = std::make_unique<FVulkanPayload>(Queue, EarlierSyncPoint);
			Result.bPayloadUsesExplicitSyncPoint = Earlier->GetSyncPoint() == EarlierSyncPoint
				&& Later->GetSyncPoint() == LaterSyncPoint
				&& FRHIGPUSyncPointBackend::GetPoint(EarlierSyncPoint).Value == 0;
			const auto Base = Queue.GetLastSubmittedTimelineSemaphoreValue();
			SubmitTestPayload(Device.GetSubmissionCoordinator(), std::move(Earlier));
			Queue.WaitForAll();
			Result.bPayloadUsesExplicitSyncPoint &= EarlierSyncPoint.IsComplete()
				&& FRHIGPUSyncPointBackend::GetPoint(EarlierSyncPoint).Value == Base + 1
				&& LaterSyncPoint.GetState() == ERHIGPUSubmissionState::Pending;
			SubmitTestPayload(Device.GetSubmissionCoordinator(), std::move(Later));
			Queue.WaitForAll();
			Result.bPayloadUsesExplicitSyncPoint &= LaterSyncPoint.IsComplete()
				&& FRHIGPUSyncPointBackend::GetPoint(LaterSyncPoint).Value == Base + 2;
		}
		const auto Before = Queue.GetLastSubmittedTimelineSemaphoreValue();
		{
			// Later recordings must not replace the current recording sync point.
			// Publishing the earlier recording must not capture the later recording.
			static_cast<IRHICommandContext&>(Context).RHIBeginGPUSubmission({Context.GetQueue()->GetId()});
			auto Later = std::make_unique<FVulkanPayload>(Queue, Queue.CreateSyncPoint());
			const auto LogicalSignal = FRHIGPUSyncPoint::Create();
			static_cast<IRHICommandContext&>(Context).RHIEndGPUSubmission(LogicalSignal);
			auto Earlier = Context.Finalize();
			Result.bLogicalSignalUsesRecordingSyncPoint = Earlier->HasSyncPoint(LogicalSignal)
				&& !Later->HasSyncPoint(LogicalSignal);
			Later.reset();
			Earlier.reset();
			Result.bLogicalSignalUsesRecordingSyncPoint &= LogicalSignal.GetState() == ERHIGPUSubmissionState::Canceled;
		}
		auto First = Context.Finalize();
		const auto FirstSyncPoint = First->GetSyncPoint();
		auto Storage = std::make_shared<int>(1);
		auto* SealedPools = &Context.GetDescriptorPoolSetContainer();
		std::weak_ptr<int> Weak = Storage;
		static_cast<IRHICommandContext&>(Context).RHISetReplayStorageOwner(Storage);
		auto Timing = Device.GetGPUTimingManager().CreateQuery();
		require(Timing && Timing->TryReserveRecording());
		static_cast<IRHICommandContext&>(Context).RHIBeginGPUTimingQuery(Timing);
		static_cast<IRHICommandContext&>(Context).RHIEndGPUTimingQuery(Timing);
		auto Second = Context.Finalize();
		const auto SecondSyncPoint = Second->GetSyncPoint();
		static_cast<IRHICommandContext&>(Context).RHISetReplayStorageOwner({});
		Storage.reset();
		Result.bAllocationRetained = &Context.GetDescriptorPoolSetContainer() != SealedPools;
		Result.bSealDidNotSubmit = Queue.GetLastSubmittedTimelineSemaphoreValue() == Before
			&& FirstSyncPoint.GetState() == ERHIGPUSubmissionState::Pending
			&& SecondSyncPoint.GetState() == ERHIGPUSubmissionState::Pending;
		Result.bStorageRetained = !Weak.expired();
		SubmitTestPayload(Device.GetSubmissionCoordinator(), std::move(First));
		Result.bEarlierSyncPointSubmitted = FirstSyncPoint.GetState() == ERHIGPUSubmissionState::Submitted
			&& SecondSyncPoint.GetState() == ERHIGPUSubmissionState::Pending;
		Second.reset();
		Result.bDiscardCanceled = SecondSyncPoint.GetState() == ERHIGPUSubmissionState::Canceled;
		Result.bTimingDiscarded = Timing->GetResult().State == ERHIGPUTimingResultState::Invalid
			&& Timing->TryReserveRecording();
		Timing->CancelRecording();
		Result.bStorageReleased = Weak.expired();
		Context.Finalize().reset();
		Result.bAllocationReturned = &Context.GetDescriptorPoolSetContainer() == SealedPools;
		Context.Finalize().reset();
		require(Queue.WaitForSyncPoint(FirstSyncPoint, 1'000'000'000) == ERHIGPUWaitResult::Complete);
		for (bool bDiscard : {false, true})
		{
			auto Owner = std::make_shared<int>(42);
			std::weak_ptr<int> Observer = Owner;
			static_cast<IRHICommandContext&>(Context).RHISetReplayStorageOwner(Owner);
			Context.RetainAllocation(Owner);
			const auto RetainedCount = Owner.use_count();
			for (uint32 Repeat = 0; Repeat < 64; ++Repeat) Context.RetainAllocation(Owner);
			const bool bDeduplicated = Owner.use_count() == RetainedCount;
			const auto Queued = Device.GetSubmissionCoordinator().EnqueueContext(Context);
			static_cast<IRHICommandContext&>(Context).RHISetReplayStorageOwner({});
			Owner.reset();
			bool bPassed = bDeduplicated && !Observer.expired() && Queued.GetState() == ERHIGPUSubmissionState::Pending;
			if (bDiscard)
			{
				Device.GetSubmissionCoordinator().DiscardPending();
				Result.bQueuedStorageDiscarded = bPassed && Observer.expired()
					&& Queued.GetState() == ERHIGPUSubmissionState::Canceled;
			}
			else
			{
				// Submitting a new context recording drains its sealed predecessor too.
				auto& Coordinator = Device.GetSubmissionCoordinator();
				const auto Last = Coordinator.EnqueueContext(Context);
				const auto Pending = Queue.GetPendingSubmissionCount();
				Coordinator.SubmitPendingContexts();
				bPassed &= Queue.GetPendingSubmissionCount() == Pending + 2;
				bPassed &= FRHIGPUSyncPointBackend::GetPoint(Last).Value > FRHIGPUSyncPointBackend::GetPoint(Queued).Value;
				// Each reservation is independently waitable.
				bPassed &= Queue.WaitForSyncPoint(Queued, 1'000'000'000) == ERHIGPUWaitResult::Complete;
				bPassed &= Queue.WaitForSyncPoint(Last, 1'000'000'000) == ERHIGPUWaitResult::Complete;
				Result.bQueuedStorageRetired = bPassed && Observer.expired()
					&& Queued.GetState() == ERHIGPUSubmissionState::Complete;
			}
		}
		return Result;
	}

	// Force a recording through the ordinary command-buffer entry point.
	static auto GetRecordingSyncPoint(FVulkanCommandListContext& Context) -> FRHIGPUSyncPointRef
	{
		Context.GetCommandBuffer();
		return Context.GetRecordingSyncPoint();
	}

	auto TestVulkanSealedPressure() -> FVulkanSealedPressureTestResult
	{
		CheckRHIExecutionThread();
		auto& RHI = FVulkanDynamicRHI::Get();
		auto& Device = *GetTestDevice(RHI);
		auto& Coordinator = Device.GetSubmissionCoordinator();
		auto& Queue = *Device.GetGraphicsQueue();
		auto& Context = *Device.GetImmediateContext();
		FVulkanSealedPressureTestResult Result;
		{
			auto Gap = Context.Finalize();
			const auto Prefix = Coordinator.EnqueueContext(Context);
			FVulkanTransferArena Arena(Device, {
				.AllocationClass = EVulkanAllocationClassCandidate::DynamicUpload,
				.PageSize = 256, .MaxPageCount = 1, .DebugName = "SealedPressurePage",
				.MaxCapacity = 256, .BindingUsage = EBufferUsageFlags::UniformBuffer});
			auto Allocation = Arena.Acquire(256, 256, GetRecordingSyncPoint(Context));
			require(Allocation.Range);
			auto Owner = Allocation.Range.GetAllocationOwner();
			auto* Buffer = Allocation.Range.GetBuffer();
			std::weak_ptr<void> Weak = Owner;
			Context.RetainAllocation(Owner);
			Allocation.Range.Retire();
			const auto Target = Coordinator.EnqueueContext(Context);
			const auto Unrelated = Coordinator.EnqueueContext(Context);
			const auto Active = GetRecordingSyncPoint(Context);
			Owner.reset();
			const auto Pressure = Arena.Acquire(256, 256, Active);
			require(!Pressure.Range && Pressure.WaitOwner.lock() == Weak.lock()
				&& Pressure.WaitSyncPoint == Target);
			const auto Before = Queue.GetLastSubmittedTimelineSemaphoreValue();
			Result.bOnlyRequiredPrefixSubmitted = Coordinator.TrySubmitPending(Target)
				&& Prefix.GetState() == ERHIGPUSubmissionState::Submitted
				&& Target.GetState() == ERHIGPUSubmissionState::Submitted
				&& Unrelated.GetState() == ERHIGPUSubmissionState::Pending
				&& Active.GetState() == ERHIGPUSubmissionState::Pending && Context.HasPendingCommands();
			Result.bUnqueuedRecordingPreserved = Gap->GetSyncPoint().GetState() == ERHIGPUSubmissionState::Pending
				&& FRHIGPUSyncPointBackend::GetPoint(Gap->GetSyncPoint()).Value == 0
				&& FRHIGPUSyncPointBackend::GetPoint(Prefix).Value == Before + 1
				&& FRHIGPUSyncPointBackend::GetPoint(Target).Value == Before + 2;
			Gap.reset();
			Result.bLeaseReleasedAfterWait = !Weak.expired();
			Coordinator.WaitForUpload(Target);
			auto Reused = Arena.Acquire(256, 256, Active);
			Result.bLeaseReleasedAfterWait &= Weak.expired() && Target.GetState() == ERHIGPUSubmissionState::Complete
				&& Reused.Range && Reused.Range.GetBuffer() == Buffer && Arena.GetCapacity() == 256;
			Coordinator.DiscardPending();
			Context.Finalize().reset();
		}
		{
			auto Owner = std::make_shared<int>(42);
			Context.RetainAllocation(Owner);
			const auto Sealed = Coordinator.EnqueueContext(Context);
			Context.RetainAllocation(Owner);
			const auto Active = GetRecordingSyncPoint(Context);
			Result.bActiveUsePreserved = !Coordinator.TrySubmitPending(Active)
				&& Sealed.GetState() == ERHIGPUSubmissionState::Pending
				&& Active.GetState() == ERHIGPUSubmissionState::Pending && Context.HasPendingCommands();
			Context.Finalize().reset();
			Coordinator.DiscardPending();
		}

		return Result;
	}

	auto TestVulkanSealedPressureDependency() -> bool
	{
		CheckRHIExecutionThread();
		auto& RHI = FVulkanDynamicRHI::Get();
		auto& Device = *GetTestDevice(RHI);
		auto& Coordinator = Device.GetSubmissionCoordinator();
		require(Device.GetComputeQueue());
		auto& Producer = *Device.GetQueueContext(Device.GetComputeQueue()->GetId());
		auto& Consumer = *Device.GetImmediateContext();
		const auto RecordDependency = [&] {
			auto Edge = FVulkanTransition::Create(Device, {ERHIPipeline::AsyncCompute, ERHIPipeline::Graphics, {}});
			require(Edge);
			const auto Point = GetRecordingSyncPoint(Producer);
			static_cast<IRHICommandContext&>(Producer).RHIBeginTransition(Edge);
			auto& Commands = static_cast<IRHICommandContext&>(Consumer);
			Commands.RHIBeginGPUSubmission({Consumer.GetQueue()->GetId()});
			Commands.RHIEndTransition(Edge);
			return Point;
		};
		const auto Dependency = RecordDependency();
		auto Owner = std::make_shared<int>(42);
		std::weak_ptr<void> Weak = Owner;
		Consumer.RetainAllocation(Owner);
		auto& Commands = static_cast<IRHICommandContext&>(Consumer);
		const auto Target = FRHIGPUSyncPoint::Create();
		Commands.RHIEndGPUSubmission(Target);
		Owner.reset();
		bool bPassed = !Coordinator.TrySubmitPending(Target)
			&& Dependency.GetState() == ERHIGPUSubmissionState::Pending
			&& Target.GetState() == ERHIGPUSubmissionState::Pending && Producer.HasPendingCommands();
		Coordinator.EnqueueContext(Producer);
		// An unrelated suffix depends on a still-open compute recording.
		const auto Open = RecordDependency();
		const auto Suffix = FRHIGPUSyncPoint::Create();
		Commands.RHIEndGPUSubmission(Suffix);
		bPassed &= Coordinator.TrySubmitPending(Target)
			&& Suffix.GetState() == ERHIGPUSubmissionState::Pending
			&& Open.GetState() == ERHIGPUSubmissionState::Pending
			&& Dependency.GetState() == ERHIGPUSubmissionState::Submitted
			&& Target.GetState() == ERHIGPUSubmissionState::Submitted;
		Coordinator.WaitForUpload(Target);
		// The producer does not own the allocation; wait for its completion separately.
		bPassed &= Device.GetComputeQueue()->WaitForSyncPoint(Dependency,
			1'000'000'000) == ERHIGPUWaitResult::Complete;
		Coordinator.DiscardPending();
		Producer.Finalize().reset();
		return bPassed && Weak.expired() && Target.GetState() == ERHIGPUSubmissionState::Complete
			&& Suffix.GetState() == ERHIGPUSubmissionState::Canceled && Open.GetState() == ERHIGPUSubmissionState::Canceled;
	}

	auto GetLastVulkanSyncPointForTesting() -> FRHIGPUSyncPointRef
	{
		CheckRHIExecutionThread();
		auto* Device = GetTestDevice();
		if (!Device) return {};
		auto* Context = Device->GetImmediateContext();
		return Context->HasPendingCommands() ? Context->GetRecordingSyncPoint()
			: Device->GetGraphicsQueue()->GetLastAssignedSyncPoint();
	}

	bool TestVulkanInterruptFailure()
	{
		// Isolate failure from the live queue. No native submission can complete this reservation.
		auto& Graphics = *GetTestDevice()->GetGraphicsQueue();
		for (bool Lost : {false, true})
		{
			FVulkanQueue Queue(&Graphics.GetDevice(), Graphics.GetFamilyIndex(), Graphics.GetIndex(), Graphics.GetId());
			const auto Signal = Queue.CreateSyncPoint();
			const auto Alias = Queue.CreateSyncPoint();
			// Simulate an interrupt failure between preflight and dispatch.
			// Neither the failed queue nor the untouched tail may reach the driver.
			std::vector<std::unique_ptr<FVulkanPayload>> Batch;
			Batch.push_back(std::make_unique<FVulkanPayload>(Queue, Queue.CreateSyncPoint()));
			const auto Tail = Graphics.CreateSyncPoint();
			Batch.push_back(std::make_unique<FVulkanPayload>(Graphics, Tail));
			if (!Queue.Timeline.MarkSubmittedInOrder(Signal, 1, std::array{Alias})) return false;
			// Matching physical coordinates must not confer ownership of a foreign reservation.
			if (Graphics.WaitForSyncPoint(Signal, 0) != ERHIGPUWaitResult::Invalid) return false;
			if (Queue.WaitForSyncPoint(Signal, 0) != ERHIGPUWaitResult::Timeout) return false;
			std::jthread Failure([&] {
				std::this_thread::sleep_for(std::chrono::milliseconds(5));
				Queue.FailSubmission(Lost);
			});
			const auto Expected = Lost ? ERHIGPUWaitResult::DeviceLost : ERHIGPUWaitResult::Failed;
			if (Queue.WaitForSyncPoint(Signal, 1'000'000'000) != Expected
				|| Queue.WaitForSyncPoint(Alias, 0) != Expected
				|| Signal.IsRetirementEligible() || Alias.IsRetirementEligible()
				|| Queue.GetCompletedTimelineSemaphoreValue()) return false;
			auto& Coordinator = Graphics.GetDevice().GetSubmissionCoordinator();
			Coordinator.DrainSubmissions();
			bool Rejected = false;
			try { Coordinator.Dispatch(std::move(Batch), FVulkanSubmissionCoordinator::EDispatch::Preordered); }
			catch (const std::runtime_error&) { Rejected = true; }
			Batch.clear();
			if (!Rejected || Tail.GetState() != ERHIGPUSubmissionState::Canceled
				|| FRHIGPUSyncPointBackend::GetPoint(Tail).Value) return false;
		}
		return true;
	}

	auto TestVulkanInterruptProgress(bool Enabled) -> bool
	{
		CheckRHIExecutionThread();
		auto& Device = *GetTestDevice();
		if (Device.UsesInterruptThread() != Enabled) return false;
		if (Enabled && !TestVulkanInterruptFailure()) return false;
		auto& Context = *Device.GetImmediateContext();
		auto& Queue = *Device.GetGraphicsQueue();
		auto Timing = Device.GetGPUTimingManager().CreateQuery();
		auto& Commands = static_cast<IRHICommandContext&>(Context);
		if (!Timing || !Timing->TryReserveRecording()) return false;
		Commands.RHIBeginGPUTimingQuery(Timing);
		Commands.RHIEndGPUTimingQuery(Timing);
		auto* Pools = &Context.GetDescriptorPoolSetContainer();
		auto Owner = std::make_shared<int>(42);
		std::weak_ptr<int> Observer = Owner;
		Context.RetainAllocation(Owner);
		Owner.reset();
		const auto Signal = SubmitTestPayload(Device.GetSubmissionCoordinator(), Context.Finalize());
		if (Enabled)
		{
			// Keep the RHI executor here. No polling, exact wait or additional submission can drive progress.
			const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
			while (!Signal.IsComplete() && std::chrono::steady_clock::now() < Deadline)
				std::this_thread::sleep_for(std::chrono::milliseconds(1));
			if (!Observer.expired() || !Signal.IsComplete()) return false;
		}
		else if (Observer.expired() || Signal.GetState() != ERHIGPUSubmissionState::Submitted) return false;
		if (Queue.WaitForSyncPoint(Signal, 1'000'000'000) != ERHIGPUWaitResult::Complete) return false;
		if (!Observer.expired() || Timing->GetResult().State != ERHIGPUTimingResultState::Ready) return false;
		const bool Reused = &Context.GetDescriptorPoolSetContainer() == Pools;
		// A full upload page waits on its sealed recording, leaving newer work untouched.
		{
			auto& Coordinator = Device.GetSubmissionCoordinator();
			FVulkanTransferArena Arena(Device, {.PageSize = 256, .MaxPageCount = 1, .DebugName = "ExactUploadWait"});
			auto Upload = Arena.Acquire(256, 16, GetRecordingSyncPoint(Context));
			Context.RetainAllocation(Upload.Range.GetAllocationOwner());
			Upload.Range.Retire();
			const auto Target = Coordinator.EnqueueContext(Context);
			const auto Suffix = Coordinator.EnqueueContext(Context);
			const auto Active = GetRecordingSyncPoint(Context);
			const auto Pressure = Arena.Acquire(256, 16, Active);
			if (Pressure.WaitSyncPoint != Target) return false;
			Coordinator.WaitForUpload(Pressure.WaitSyncPoint);
			if (!Pressure.WaitOwner.expired() || !Target.IsComplete() || !Arena.Acquire(256, 16, Active).Range
				|| Suffix.GetState() != ERHIGPUSubmissionState::Pending || Active.GetState() != ERHIGPUSubmissionState::Pending)
				return false;
			Coordinator.DiscardPending();
		}

		// Exercise repeated empty-to-nonempty transitions and append while the consumer drains.
		std::vector<FRHIGPUSyncPointRef> Signals;
		for (uint32 Index = 0; Index < 128; ++Index)
		{
			auto Payload = std::make_unique<FVulkanPayload>(Queue, Queue.CreateSyncPoint());
			Signals.push_back(SubmitTestPayload(Device.GetSubmissionCoordinator(), std::move(Payload)));
			if ((Index + 1) % 16 == 0)
			{
				if (Queue.WaitForSyncPoint(Signals.back(), 3'000'000'000) != ERHIGPUWaitResult::Complete
					|| Queue.GetPendingSubmissionCount() != 0
					|| Queue.GetCompletedTimelineSemaphoreValue() != Queue.GetLastSubmittedTimelineSemaphoreValue())
					return false;
			}
		}
		if (!std::ranges::all_of(Signals, [](const auto& Point) { return Point.IsComplete(); })) return false;
		// Leave the final submission to shutdown.
		SubmitTestPayload(Device.GetSubmissionCoordinator(), Context.Finalize());
		return Reused;
	}

	auto TestVulkanSyncPointStorage() -> bool
	{
		CheckRHIExecutionThread();
		auto& Device = *GetTestDevice();
		auto& Queue = *Device.GetGraphicsQueue();
		auto& Coordinator = Device.GetSubmissionCoordinator();
		Coordinator.SubmitPendingContexts();
		Queue.WaitForAll();
		std::vector<FRHIGPUSyncPointRef> Observers;
		bool bPassed = true;
		for (int Index = 0; Index != 128; ++Index)
		{
			auto Payload = std::make_unique<FVulkanPayload>(Queue, Queue.CreateSyncPoint());
			const auto First = FRHIGPUSyncPoint::Create(), Second = FRHIGPUSyncPoint::Create();
			require(Payload->AddSyncPoint(First) && Payload->AddSyncPoint(Second));
			Observers.push_back(First);
			Observers.push_back(Second);
			if (Index % 2)
			{
				Payload.reset();
				bPassed &= First.GetState() == ERHIGPUSubmissionState::Canceled && !Second->IsComplete();
			}
			else
			{
				SubmitTestPayload(Coordinator, std::move(Payload));
				bPassed &= Queue.WaitForSyncPoint(First, 1'000'000'000) == ERHIGPUWaitResult::Complete;
				bPassed &= First->IsComplete() && Second->IsComplete();
			}
			bPassed &= Queue.GetPendingSubmissionCount() == 0;
		}
		// Neither the queue nor a retired payload retains these logical signals.
		return bPassed && std::ranges::all_of(Observers, [](const auto& Point) { return Point->GetRefCount() == 1; });
	}

	auto GetVulkanCompletionTestStats() -> FVulkanCompletionTestStats
	{
		CheckRHIExecutionThread();
		FVulkanDevice* Device = GetTestDevice();
		if (!Device)
		{
			return {};
		}
		auto& Queue = *Device->GetGraphicsQueue();
		return {
			.LastSubmittedToken = Queue.GetLastSubmittedTimelineSemaphoreValue(),
			.CompletedToken = Queue.GetCompletedTimelineSemaphoreValue(),
			.PendingSubmissionCount = Queue.GetPendingSubmissionCount()};
	}

	auto SubmitImmediateContextForTesting() -> uint64
	{
		CheckRHIExecutionThread();
		FVulkanDevice* Device = GetTestDevice();
		auto& Coordinator = Device->GetSubmissionCoordinator();
		const auto Signal = Coordinator.EnqueueContext(*Device->GetImmediateContext());
		Coordinator.SubmitPendingContexts();
		return FRHIGPUSyncPointBackend::GetPoint(Signal).Value;
	}

	auto WaitForAllVulkanSubmissionsForTesting() -> void
	{
		CheckRHIExecutionThread();
		for (auto* Queue : GetTestDevice()->GetPhysicalQueues()) Queue->WaitForAll();
	}

	auto ReleaseCompletedVulkanResourcesForTesting() -> void
	{
		CheckRHIExecutionThread();
		GetTestDevice()
			->GetDeferredDeletionQueue().ReleaseResources();
	}

} // namespace Durin::VulkanRHI
