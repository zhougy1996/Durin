#include "NativeRHIEnvironment.h"
#include "NativeTestEnvironmentVariable.h"
#include "NativeRHIExecutionTestSupport.h"
#include "RHITransition.h"
#include "Tasks/TaskScheduler.h"
#include "MetalShaderFixture.h"
#import <Metal/Metal.h>
#import <QuartzCore/CAMetalLayer.h>
#import <QuartzCore/CATransaction.h>

#include "DynamicRHI.h"
#include "RHICapabilities.h"
#include "MacOS/MacOSPresentationTarget.h"
#include "MetalBuffer.h"
#include "Backend/RHIValidation.h"
#include "RHIContext.h"
#include "MetalCppDevice.h"
#include "MetalDeviceProfile.h"
#include "MetalPipeline.h"
#include "MetalPrivateHeap.h"
#include <mach/mach.h>
#include "MetalResourceDescriptors.h"
#include "MetalAutoreleasePool.h"
#include "MetalGPUTiming.h"
#include "MetalSubmission.h"
#include "MetalCommandContext.h"
#include "MetalCommandEncoder.h"
#include "MetalStateCache.h"
#include "MetalReadback.h"
#include "CoreGlobals.h"
#include "HAL/PlatformLTS.h"
#include "MetalSampler.h"
#include "MetalTexture.h"
#include "RHICommandList.h"
#include "RHIGlobals.h"
#include "RHIGPUReadback.h"
#include "RHITextureReadback.h"
#include "Profiling/Profiling.h"

#include <gtest/gtest.h>

static_assert(!std::is_constructible_v<Durin::FMacOSPresentationTarget, void*, void*>);
static_assert(std::is_constructible_v<Durin::FMacOSPresentationTarget, void*, CA::MetalLayer*>);

@interface FMetalQualificationLayer : CAMetalLayer
@property(nonatomic) NSUInteger AcquisitionCount;
@property(nonatomic) NSUInteger SuccessfulAcquisitionCount;
@property(nonatomic) NSUInteger SyncChangeCount;
@property(nonatomic) NSUInteger DrawableCountChangeCount;
@end

@implementation FMetalQualificationLayer
- (void)setDisplaySyncEnabled:(BOOL)Enabled
{
	++self.SyncChangeCount;
	[super setDisplaySyncEnabled:Enabled];
}
- (void)setMaximumDrawableCount:(NSUInteger)Count
{
	++self.DrawableCountChangeCount;
	[super setMaximumDrawableCount:Count];
}
- (id<CAMetalDrawable>)nextDrawable
{
	++self.AcquisitionCount;
	id<CAMetalDrawable> Drawable = [super nextDrawable];
	if (Drawable) ++self.SuccessfulAcquisitionCount;
	return Drawable;
}
@end

namespace
{
	using Durin::Testing::FScopedEnvironmentVariable;

	void BindComputeValue(Durin::FRHICommandList& Commands, Durin::FRHIShader* Shader, uint32_t Set, uint32_t Value)
	{
		const std::array<uint32_t, 4> Data{Value};
		auto Uniform = Commands.CreateUniformBuffer({16}, Durin::ERHIBufferLifetimeUsage::MultiFrame, std::as_bytes(std::span{Data}));
		Commands.SetShaderParameters(Shader, std::array{Durin::FRHIShaderParameterResource{
			.Resource = Uniform.GetReference(), .SetIndex = Set, .BindingIndex = 1, .Type = Durin::ERHIBindingType::UniformBuffer, .Size = 16}});
	}

	void PrepareCopyDestination(Durin::FRHICommandList& Commands, Durin::FRHIBuffer* Buffer)
	{
		Commands.TransitionInternal({Buffer, Durin::ERHIAccess::Discard, Durin::ERHIAccess::TransferWrite});
	}

	void TransitionCopyTexture(Durin::FRHICommandList& Commands, Durin::FRHITexture* Texture,
		const Durin::FRHIBufferTextureCopyRegion& Region, Durin::ERHIAccess After)
	{
		using Durin::ERHIAccess;
		const auto Before = After == ERHIAccess::TransferWrite ? ERHIAccess::Discard : ERHIAccess::TransferWrite;
		Commands.TransitionInternal({Texture,
			{Region.TextureAspect, Region.TextureMip, 1, Region.TextureFirstArrayLayer, Region.TextureNumArrayLayers},
			Before, After});
	}
}

TEST(FMetalPrivateHeapTests, PlacementHandoffPreservesOutputAndRetiresAfterGPUCompletion)
{
	using namespace Durin;
	FScopedEnvironmentVariable Backend("DURIN_RHI_BACKEND", "metal");
	FScopedEnvironmentVariable Heaps("DURIN_METAL_HEAPS", "placement");
	for (const char* Mode : {"inline", "threaded"})
	{
		FScopedEnvironmentVariable Execution("DURIN_RHI_EXECUTION", Mode);
		Testing::FScopedRHIEnvironment DeviceScope(ERHIInitializationMode::Headless);
		Testing::RunOnRHIRenderingThreadForTests([] {
			const FMetalAutoreleasePool Pool;
			auto& Commands = FRHICommandListImmediate::Get();
			auto* Queue = GetMetalSubmissionQueue(*GDynamicRHI);
			using E = EBufferUsageFlags;
			auto Desc = FRHIBufferCreateDesc::Create("Placement", 32u << 20, 4, E::SourceCopy | E::DestinationCopy);
			Desc.Aliasing = ERHITransientAliasing::Enabled;
			auto Mapped = Desc;
			Mapped.Usage |= E::KeepCPUAccessible;
			EXPECT_FALSE(GDynamicRHI->RHITryCreateTransientBufferRoot(Commands, Mapped));
			const auto Before = Queue->device()->currentAllocatedSize();
			auto Root = GDynamicRHI->RHITryCreateTransientBufferRoot(Commands, Desc);
			ASSERT_TRUE(Root);
			auto Alias = GDynamicRHI->RHICreateAliasedBuffer(Desc, Root);
			auto* First = static_cast<FMetalBuffer*>(Root.GetReference());
			auto* Second = static_cast<FMetalBuffer*>(Alias.GetReference());
			ASSERT_NE(First->GetHandle(), Second->GetHandle());
			ASSERT_EQ(First->GetHandle()->heap(), Second->GetHandle()->heap());
			EXPECT_EQ(First->GetHandle()->heapOffset(), Second->GetHandle()->heapOffset());
			EXPECT_EQ(First->GetHandle()->heap()->type(), MTL::HeapTypePlacement);
			EXPECT_EQ(First->GetHandle()->heap()->hazardTrackingMode(), MTL::HazardTrackingModeTracked);
			std::weak_ptr<FMetalPlacement> Owner = First->GetPlacement();
			std::cout << "METAL_PLACEMENT logical=" << uint64(Desc.Size) * 2
				<< " reserved=" << First->GetHandle()->heap()->size()
				<< " deviceDelta=" << int64(Queue->device()->currentAllocatedSize()) - int64(Before) << '\n';
			auto Output = GDynamicRHI->RHICreateBuffer(Commands, FRHIBufferCreateDesc::Create(
				"Output", 8, 4, E::DestinationCopy | E::KeepCPUAccessible));
			auto Gate = NS::TransferPtr(Queue->device()->newSharedEvent());
			ASSERT_TRUE(Gate);
			struct FSignalOnExit
			{
				MTL::SharedEvent* Event;
				~FSignalOnExit() { Event->setSignaledValue(1); }
			} SignalOnExit{Gate.get()};
			auto* Block = Queue->commandBuffer();
			Block->encodeWait(Gate.get(), 1);
			Block->commit();
			const auto Signal = Commands.BeginGPUSubmission({.Queue = GDynamicRHI->RHIGetQueueCapabilities().Graphics});
			Commands.SwitchPipeline(ERHIPipeline::Graphics);
			PrepareCopyDestination(Commands, Output);
			auto WriteAndCopy = [&](FRHIBuffer* Buffer, uint32 Value, uint32 Offset) {
				Commands.WriteBuffer(Buffer, &Value, 4, 0);
				Commands.Transition({Buffer, ERHIAccess::TransferWrite, ERHIAccess::TransferRead});
				const FRHIBufferCopyRegion Copy{.DestinationOffset = Offset, .Size = 4};
				Commands.CopyBuffer(Buffer, Output, {&Copy, 1});
			};
			Commands.AliasingBarrier({nullptr, First});
			WriteAndCopy(First, 17, 0);
			Commands.AliasingBarrier({First, Second});
			WriteAndCopy(Second, 29, 4);
			Commands.AliasingBarrier({Second, nullptr});
			Commands.EndGPUSubmission();
			Root = nullptr;
			Alias = nullptr;
			Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread, ERHISubmitFlags::SubmitToGPU | ERHISubmitFlags::DeleteResources);
			EXPECT_EQ(GDynamicRHI->RHIWaitForCompletion(Signal, 1'000'000), ERHIGPUWaitResult::Timeout);
			EXPECT_FALSE(Owner.expired());
			EXPECT_FALSE(GDynamicRHI->RHITryCreateTransientBufferRoot(Commands, Desc));
			Gate->setSignaledValue(1);
			ASSERT_EQ(GDynamicRHI->RHIWaitForCompletion(Signal, 1'000'000'000), ERHIGPUWaitResult::Complete);
			const auto* Data = static_cast<const uint32*>(static_cast<FMetalBuffer*>(Output.GetReference())->GetHandle()->contents());
			ASSERT_NE(Data, nullptr);
			EXPECT_EQ(Data[0], 17u);
			EXPECT_EQ(Data[1], 29u);
			Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThreadFlushResources);
			EXPECT_TRUE(Owner.expired());
			EXPECT_TRUE(GDynamicRHI->RHITryCreateTransientBufferRoot(Commands, Desc));
		});
	}
}

TEST(FMetalPrivateHeapTests, AbandonedTextureChainReturnsPlacementWithoutSubmission)
{
	using namespace Durin;
	FScopedEnvironmentVariable Backend("DURIN_RHI_BACKEND", "metal");
	FScopedEnvironmentVariable Heaps("DURIN_METAL_HEAPS", "placement");
	Testing::FScopedRHIEnvironment DeviceScope(ERHIInitializationMode::Headless);
	Testing::RunOnRHIRenderingThreadForTests([] {
		auto& Commands = FRHICommandListImmediate::Get();
		auto Desc = FRHITextureCreateDesc::Create2D("Transient", 128, 128, EPixelFormat::RGBA8_UNORM)
			.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource);
		Desc.Aliasing = ERHITransientAliasing::Enabled;
		auto Multi = Desc;
		Multi.SetNumSamples(4);
		EXPECT_TRUE(GDynamicRHI->RHIIsTextureSupported(Desc));
		EXPECT_FALSE(GDynamicRHI->RHIIsTextureSupported(Multi));
		EXPECT_FALSE(GDynamicRHI->RHITryCreateTransientTextureRoot(Commands, Multi));
		std::weak_ptr<FMetalPlacement> Owner;
		FRHIGPUSyncPointRef Signal;
		{
			auto Root = GDynamicRHI->RHICreateTexture(Commands, Desc);
			auto Alias = GDynamicRHI->RHICreateAliasedTexture(Desc, Root);
			auto* A = static_cast<FMetalTexture*>(Root.GetReference());
			auto* B = static_cast<FMetalTexture*>(Alias.GetReference());
			Owner = A->GetPlacement();
			EXPECT_FALSE(Owner.expired());
			EXPECT_NE(A->GetHandle(), B->GetHandle());
			EXPECT_EQ(A->GetHandle()->heap(), B->GetHandle()->heap());
			EXPECT_EQ(A->GetHandle()->heapOffset(), B->GetHandle()->heapOffset());
			FRHICommandList Abandoned;
			Abandoned.SwitchPipeline(ERHIPipeline::Graphics);
			Signal = Abandoned.BeginGPUSubmission({.Queue = GDynamicRHI->RHIGetQueueCapabilities().Graphics});
			Abandoned.AliasingBarrier({nullptr, A});
			Abandoned.AliasingBarrier({A, B});
			Abandoned.AliasingBarrier({B, nullptr});
			Abandoned.EndGPUSubmission();
		}
		EXPECT_EQ(Signal.GetState(), ERHIGPUSubmissionState::Canceled);
		Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThreadFlushResources);
		EXPECT_TRUE(Owner.expired());
	});
}

TEST(FMetalPrivateHeapTests, SharedRangesWaitForNativeHandlesAndCoalesceUnderPressure)
{
	using namespace Durin;
	FScopedEnvironmentVariable Backend("DURIN_RHI_BACKEND", "metal");
	Testing::FScopedRHIEnvironment DeviceScope(ERHIInitializationMode::Headless);
	Testing::RunOnRHIRenderingThreadForTests([] {
		const FMetalAutoreleasePool Pool;
		auto& Device = *GetMetalSubmissionQueue(*GDynamicRHI)->device();
		constexpr uint32 Bytes = 64u << 10;
		FMetalPrivateHeapPool Heaps(Device, 4 * Bytes);
		auto Reserve = [&](uint32 Size) {
			return Heaps.TryPlacement(Device.heapBufferSizeAndAlign(Size, FMetalPrivateHeapPool::Options));
		};
		auto A = Reserve(Bytes);
		auto B = Reserve(Bytes);
		auto C = Reserve(Bytes);
		auto D = Reserve(Bytes);
		ASSERT_TRUE(A && B && C && D);
		auto Handle = B->NewBuffer(Bytes);
		ASSERT_TRUE(Handle);
		EXPECT_EQ(Handle->heapOffset(), Bytes);
		EXPECT_EQ(Handle->heap(), D->NewBuffer(Bytes)->heap());
		EXPECT_EQ(Heaps.Snapshot().ArenaCapacityBytes, 4 * Bytes);
		B.reset();
		C.reset();
		EXPECT_FALSE(Reserve(2 * Bytes));
		EXPECT_EQ(Heaps.Snapshot().ArenaLiveBytes, 3 * Bytes);
		Handle.reset();
		auto Joined = Reserve(2 * Bytes);
		ASSERT_TRUE(Joined);
		EXPECT_EQ(Joined->Offset, Bytes);
		EXPECT_EQ(Heaps.Snapshot().ArenaReuseCount, 4u);
		Joined.reset();
		A.reset();
		D.reset();
		EXPECT_EQ(Heaps.Snapshot().ArenaLiveBytes, 0u);
		Heaps.EndFrame();
		EXPECT_EQ(Heaps.Snapshot().ArenaCapacityBytes, 4 * Bytes);
		auto Reused = Reserve(Bytes);
		ASSERT_TRUE(Reused);
		auto Pinned = Reused->NewBuffer(Bytes);
		ASSERT_TRUE(Pinned);
		Reused.reset();
		Heaps.EndFrame();
		Heaps.EndFrame();
		EXPECT_EQ(Heaps.Snapshot().ArenaLiveBytes, Bytes);
		Pinned.reset();
		Heaps.EndFrame();
		EXPECT_EQ(Heaps.Snapshot().ArenaCapacityBytes, 4 * Bytes);
		Heaps.EndFrame();
		EXPECT_EQ(Heaps.Snapshot().ArenaCapacityBytes, 0u);
		ASSERT_TRUE(Reserve(4 * Bytes));
		// A different heap type must be able to reclaim the idle capacity.
		auto Ordinary = Heaps.TryBuffer(Bytes);
		ASSERT_TRUE(Ordinary);
		EXPECT_EQ(Ordinary->heap()->type(), MTL::HeapTypeAutomatic);
		for (uint32 Frame = 0; Frame < 60; ++Frame) Heaps.EndFrame();
		EXPECT_GT(Heaps.Snapshot().ArenaCapacityBytes, 0u);
		Ordinary.reset();
		for (uint32 Frame = 0; Frame < 60; ++Frame) Heaps.EndFrame();
		EXPECT_EQ(Heaps.Snapshot().ArenaCapacityBytes, 0u);
		EXPECT_EQ(Heaps.Snapshot().ArenaHighWaterBytes, 4 * Bytes);
	});
}

TEST(FMetalPrivateHeapTests, OptionalSmallBuffersDeclineAndTextureAliasesUseNonzeroOffsets)
{
	using namespace Durin;
	FScopedEnvironmentVariable Backend("DURIN_RHI_BACKEND", "metal");
	FScopedEnvironmentVariable Heaps("DURIN_METAL_HEAPS", "placement");
	Testing::FScopedRHIEnvironment DeviceScope(ERHIInitializationMode::Headless);
	Testing::RunOnRHIRenderingThreadForTests([] {
		auto& Commands = FRHICommandListImmediate::Get();
		auto Small = FRHIBufferCreateDesc::Create("Items", 144, 4, EBufferUsageFlags::SourceCopy);
		Small.Aliasing = ERHITransientAliasing::Enabled;
		EXPECT_FALSE(GDynamicRHI->RHITryCreateTransientBufferRoot(Commands, Small));
		auto Prefix = GDynamicRHI->RHICreateBuffer(Commands, Small);
		auto Desc = FRHITextureCreateDesc::Create2D("Placed", 128, 128, EPixelFormat::RGBA8_UNORM)
			.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource);
		Desc.Aliasing = ERHITransientAliasing::Enabled;
		auto Root = GDynamicRHI->RHITryCreateTransientTextureRoot(Commands, Desc);
		ASSERT_TRUE(Root);
		auto Alias = GDynamicRHI->RHICreateAliasedTexture(Desc, Root);
		auto* A = static_cast<FMetalTexture*>(Root.GetReference())->GetHandle();
		auto* B = static_cast<FMetalTexture*>(Alias.GetReference())->GetHandle();
		EXPECT_EQ(A->heap(), static_cast<FMetalBuffer*>(Prefix.GetReference())->GetHandle()->heap());
		EXPECT_NE(A, B);
		EXPECT_GT(A->heapOffset(), 0u);
		EXPECT_EQ(A->heapOffset(), B->heapOffset());
		EXPECT_EQ(A->heap(), B->heap());
	});
}

TEST(FMetalPrivateHeapTests, AutomaticPagesRespectNativeLifetimeAndPressure)
{
	using namespace Durin;
	FScopedEnvironmentVariable Backend("DURIN_RHI_BACKEND", "metal");
	Testing::FScopedRHIEnvironment DeviceScope(ERHIInitializationMode::Headless);
	Testing::RunOnRHIRenderingThreadForTests([] {
		const FMetalAutoreleasePool Pool;
		auto* Queue = GetMetalSubmissionQueue(*GDynamicRHI);
		auto& Device = *Queue->device();
		constexpr uint32 Bytes = 256u << 10;
		for (bool bHeap : {false, true})
		{
			FMetalPrivateHeapPool Heaps(Device, 4 * Bytes);
			std::array<NS::SharedPtr<MTL::Buffer>, 4> Buffers;
			const auto Before = Device.currentAllocatedSize();
			uint64 Live = 0;
			{
				const FMetalAutoreleasePool Commands;
				auto* Command = Queue->commandBuffer();
				auto* Blit = Command->blitCommandEncoder();
				for (auto& Buffer : Buffers)
				{
					Buffer = bHeap ? Heaps.TryBuffer(Bytes)
						: NS::TransferPtr(Device.newBuffer(Bytes, FMetalPrivateHeapPool::Options));
					ASSERT_TRUE(Buffer);
					EXPECT_EQ(Buffer->storageMode(), MTL::StorageModePrivate);
					EXPECT_EQ(Buffer->hazardTrackingMode(), MTL::HazardTrackingModeTracked);
					Live += Buffer->allocatedSize();
					Blit->fillBuffer(Buffer.get(), NS::Range::Make(0, Bytes), 7);
				}
				Blit->endEncoding();
				Command->commit();
				Command->waitUntilCompleted();
				ASSERT_EQ(Command->status(), MTL::CommandBufferStatusCompleted);
			}
			mach_task_basic_info_data_t Info{};
			mach_msg_type_number_t Count = MACH_TASK_BASIC_INFO_COUNT;
			ASSERT_EQ(task_info(mach_task_self(), MACH_TASK_BASIC_INFO, reinterpret_cast<task_info_t>(&Info), &Count), KERN_SUCCESS);
			std::cout << "METAL_HEAP pool=" << bHeap << " live=" << Live
				<< " deviceDelta=" << int64(Device.currentAllocatedSize()) - int64(Before)
				<< " processRSS=" << Info.resident_size << " peak=" << Heaps.Snapshot().ArenaHighWaterBytes << '\n';
			if (!bHeap) continue;
			auto* Page = Buffers.front()->heap();
			ASSERT_NE(Page, nullptr);
			EXPECT_EQ(Heaps.Snapshot().ArenaHighWaterBytes, Live);
			auto Owner = Buffers[0];
			Buffers[0].reset();
			EXPECT_FALSE(Heaps.TryBuffer(Bytes));
			Owner.reset();
			Buffers[2].reset();
			const auto Alignment = Device.heapBufferSizeAndAlign(Bytes, FMetalPrivateHeapPool::Options).align;
			std::cout << "METAL_HEAP free=" << Page->size() - Page->usedSize()
				<< " largest=" << Page->maxAvailableSize(Alignment) << '\n';
			EXPECT_TRUE(Heaps.TryBuffer(Bytes));
			EXPECT_FALSE(Heaps.TryBuffer(FMetalPrivateHeapPool::PageBytes + 1));
			Buffers = {};
			EXPECT_EQ(Heaps.Snapshot().ArenaLiveBytes, 0u);
			EXPECT_EQ(Heaps.Snapshot().ArenaOverflowCount, 1u);
			EXPECT_EQ(Heaps.Snapshot().ArenaOversizeCount, 1u);
		}
	});
}

TEST(FMetalRHISubmissionTests, NativeLabelsReopenAcrossEncoderChanges)
{
	using namespace Durin;
	FScopedEnvironmentVariable Backend("DURIN_RHI_BACKEND", "metal");
	Testing::FScopedRHIEnvironment DeviceScope(ERHIInitializationMode::Headless);
	Testing::RunOnRHIRenderingThreadForTests([] {
		const FMetalAutoreleasePool Pool;
		auto Command = NS::RetainPtr(GetMetalSubmissionQueue(*GDynamicRHI)->commandBuffer());
		FMetalDiagnostics Stats;
		FMetalEncoderLabels Labels(Stats);
		FMetalCommandEncoder Encoder(Labels);
		Labels.Push("Graph");
		Labels.Push("VisibleInstances");
		auto* Compute = Encoder.BeginCompute(*Command.get());
		if (Stats.bEnabled)
		{
			EXPECT_STREQ(Command->label()->utf8String(), "Compute: VisibleInstances");
			EXPECT_STREQ(Compute->label()->utf8String(), "Compute: VisibleInstances");
		}
		Encoder.EndEncoding();
		Labels.Pop();
		auto* Blit = Encoder.BeginBlit(*Command.get(), "CopyBuffer");
		if (Stats.bEnabled) EXPECT_STREQ(Blit->label()->utf8String(), "CopyBuffer: Graph");
		Labels.Push("Readback");
		Labels.Pop();
		Encoder.EndEncoding();
		Labels.Pop();
		EXPECT_EQ(Stats.Naming.LabelBegins > 0, Stats.bEnabled);
		EXPECT_EQ(Stats.Naming.LabelEnds, Stats.Naming.LabelBegins);
		EXPECT_EQ(Stats.Naming.ActiveRegionDepth, 0u);
		Command->commit();
		Command->waitUntilCompleted();
		EXPECT_EQ(Command->status(), MTL::CommandBufferStatusCompleted);
	});
}

TEST(FMetalRHITextureTests, RecycledTextureStagingDoesNotChargeBufferAdmission)
{
	using namespace Durin;
	const FMetalAutoreleasePool Pool;
	FMetalSubmissionState State(CreateMetalCppDeviceAndQueue().Queue);
	auto& Readbacks = State.ReadbackPool;
	constexpr uint64 MiB = 1024 * 1024;
	{
		auto Texture = Readbacks.AcquireTexture(16 * MiB);
	}
	auto Small = Readbacks.TryAcquireBuffer(4);
	ASSERT_TRUE(Small);
	auto Remaining = Readbacks.TryAcquireBuffer(64 * MiB - 4);
	ASSERT_TRUE(Remaining);
	EXPECT_FALSE(Readbacks.TryAcquireBuffer(4));

	// Texture copies still work at the buffer byte limit. Failed GPU data
	// must not return to the cache, even for a blocking read.
	NS::SharedPtr<MTL::Buffer> Failed;
	{
		auto Texture = Readbacks.AcquireTexture(16 * MiB);
		Failed = NS::RetainPtr(Texture.GetHandle());
		FByteBuffer Bytes;
		EXPECT_FALSE(Texture.Resolve(MTL::CommandBufferStatusError, Bytes));
		EXPECT_TRUE(Bytes.empty());
	}
	EXPECT_NE(Readbacks.AcquireTexture(16 * MiB).GetHandle(), Failed.get());
}

TEST(FMetalRHISubmissionTests, UploadStorageIsExclusiveUntilItsOwnSubmissionRetires)
{
	using namespace Durin;
	const FMetalAutoreleasePool Pool;
	FMetalSubmissionState State(CreateMetalCppDeviceAndQueue().Queue);
	auto& Uploads = State.UploadPool;
	FMetalSubmissionOwners Pending;
	auto* First = Uploads.Reserve(Pending.Uploads, 13);
	auto* Second = Uploads.Reserve(Pending.Uploads, 29);
	EXPECT_NE(First, Second);

	FMetalSubmissionOwners Later;
	auto Reusable = NS::RetainPtr(Uploads.Reserve(Later.Uploads, 32));
	EXPECT_NE(Reusable.get(), First);
	EXPECT_NE(Reusable.get(), Second);
	Later.Retire(Uploads, MTL::CommandBufferStatusCompleted, nullptr);

	FMetalSubmissionOwners Next;
	EXPECT_EQ(Uploads.Reserve(Next.Uploads, 32), Reusable.get());
	auto* Large = Uploads.Reserve(Next.Uploads, 1 << 20);
	EXPECT_GE(Large->length(), 1u << 20);
	EXPECT_NE(Uploads.Reserve(Next.Uploads, 4), Large);
}

TEST(FMetalRHISubmissionTests, NativeFailureReleasesOwnersAndClosesTimeline)
{
	using namespace Durin;
	const FMetalAutoreleasePool Pool;
	FMetalSubmissionState State(CreateMetalCppDeviceAndQueue().Queue);
	auto Signal = State.Timeline->CreateSyncPoint();
	ASSERT_TRUE(State.Timeline->MarkSubmitted(Signal));
	auto Later = State.Timeline->CreateSyncPoint();
	FMetalSubmissionOwners Owners;
	auto First = std::make_shared<int>(1);
	auto Second = std::make_shared<int>(2);
	std::weak_ptr<void> Payload = First;
	std::weak_ptr<void> Other = Second;
	Owners.RetainReplay(First);
	Owners.RetainReplay(Second);
	Owners.RetainReplay(First);
	EXPECT_EQ(First.use_count(), 2);
	First.reset();
	Second.reset();
	EXPECT_FALSE(Payload.expired());
	EXPECT_FALSE(Other.expired());
	auto Request = std::make_shared<RHIPrivate::FReadbackState>();
	Request->BeginCopy();
	auto Lease = State.ReadbackPool.TryAcquireBuffer(4);
	ASSERT_TRUE(Lease);
	auto FailedUpload = NS::RetainPtr(State.UploadPool.Reserve(Owners.Uploads, 4));
	auto FailedBuffer = NS::RetainPtr(Lease->GetHandle());
	Owners.Readbacks.push_back({std::move(*Lease), Request});
	State.PendingCallbacks = 1;
	State.Complete(Signal, Owners, MTL::CommandBufferStatusError);
	EXPECT_TRUE(Payload.expired());
	EXPECT_TRUE(Other.expired());
	FMetalSubmissionOwners Next;
	EXPECT_NE(State.UploadPool.Reserve(Next.Uploads, 4), FailedUpload.get());
	EXPECT_EQ(Request->GetState(), ERHIGPUReadbackState::Failed);
	EXPECT_FALSE(Request->IsInFlight());
	auto Replacement = State.ReadbackPool.TryAcquireBuffer(4);
	ASSERT_TRUE(Replacement);
	EXPECT_NE(Replacement->GetHandle(), FailedBuffer.get());
	EXPECT_TRUE(State.ReadbackPool.TryAcquireBuffer(64 * 1024 * 1024 - 4));
	EXPECT_EQ(State.PendingCallbacks, 0u);
	EXPECT_EQ(State.Diagnostics->Completion.FailedCommandBuffers, IsRHICommandDiagnosticsEnabled() ? 1u : 0u);
	EXPECT_EQ(Signal.GetState(), ERHIGPUSubmissionState::Failed);
	EXPECT_EQ(Later.GetState(), ERHIGPUSubmissionState::Failed);
	EXPECT_FALSE(Signal.IsRetirementEligible());
}

TEST(FMetalRHITimingTests, ResolvedMarkersAndEnclosedBuffersUseHostNanoseconds)
{
	using namespace Durin;
	FScopedEnvironmentVariable Backend("DURIN_RHI_BACKEND", "metal");
	Testing::FScopedRHIEnvironment DeviceScope(ERHIInitializationMode::Headless);
	Testing::RunOnRHIRenderingThreadForTests([] {
		const FMetalAutoreleasePool Pool;
		auto Queue = NS::RetainPtr(GetMetalSubmissionQueue(*GDynamicRHI));
		EXPECT_EQ(GDynamicRHI->RHIGetCapabilities()->GPUTimestampNanosecondsPerTick, 1.0);
		auto Handle = GDynamicRHI->RHICreateGPUTimingQuery();
		auto* Query = static_cast<FMetalGPUTimingQuery*>(Handle.GetReference());
		auto Buffer = NS::TransferPtr(Queue->device()->newBuffer(16 * 1024 * 1024, MTL::ResourceStorageModeShared));
		ASSERT_TRUE(Buffer);
		auto Marked = NS::RetainPtr(Queue->commandBuffer());
		auto Desc = NS::TransferPtr(MTL::BlitPassDescriptor::alloc()->init());
		auto* Attachment = Desc->sampleBufferAttachments()->object(0);
		Attachment->setSampleBuffer(Query->Pool->Buffer.get());
		Attachment->setStartOfEncoderSampleIndex(Query->Slot * 2);
		Attachment->setEndOfEncoderSampleIndex(Query->Slot * 2 + 1);
		auto* Encoder = Marked->blitCommandEncoder(Desc.get());
		Encoder->fillBuffer(Buffer.get(), NS::Range::Make(0, Buffer->length()), 1);
		Encoder->endEncoding();
		Marked->commit();
		Marked->waitUntilCompleted();
		ASSERT_EQ(Marked->status(), MTL::CommandBufferStatusCompleted);

		// Use one encoder for both samples so no other work can extend its span.
		ASSERT_TRUE(Query->TryReserveRecording());
		ASSERT_TRUE(Query->CommitRecording());
		Query->BeginInterval();
		Query->Complete(true);
		const auto Result = Query->GetResult();
		ASSERT_EQ(Result.State, ERHIGPUTimingResultState::Ready);
		const double Native = (Marked->GPUEndTime() - Marked->GPUStartTime()) * 1.e9;
		ASSERT_GT(Native, 0.);
		EXPECT_NEAR(double(Result.DurationNanoseconds), Native, std::max(1000., Native * .05));

		// Deliver the end marker before a late command buffer. Only the final
		// completion can publish the span, even when the marker pair is shorter.
		auto Later = NS::RetainPtr(Queue->commandBuffer());
		auto* Work = Later->blitCommandEncoder();
		Work->fillBuffer(Buffer.get(), NS::Range::Make(0, Buffer->length()), 2);
		Work->endEncoding();
		Later->commit();
		Later->waitUntilCompleted();
		ASSERT_EQ(Later->status(), MTL::CommandBufferStatusCompleted);
		ASSERT_TRUE(Query->TryReserveRecording());
		ASSERT_TRUE(Query->CommitRecording());
		Query->BeginInterval();
		Query->AddSubmission();
		Query->Complete(true);
		EXPECT_EQ(Query->GetResult().State, ERHIGPUTimingResultState::Pending);
		Query->Complete(true, Later.get());
		ASSERT_EQ(Query->GetResult().State, ERHIGPUTimingResultState::Ready);
		EXPECT_NEAR(double(Query->GetResult().DurationNanoseconds),
			(Later->GPUEndTime() - Marked->GPUStartTime()) * 1.e9, 1000.);

		ASSERT_TRUE(Query->TryReserveRecording());
		ASSERT_TRUE(Query->CommitRecording());
		Query->BeginInterval();
		Query->AddSubmission();
		Query->Complete(false);
		EXPECT_EQ(Query->GetResult().State, ERHIGPUTimingResultState::Pending);
		Query->Complete(true, Later.get());
		EXPECT_EQ(Query->GetResult().State, ERHIGPUTimingResultState::Invalid);
		const auto Stats = GDynamicRHI->RHIGetDiagnosticSnapshot().Timing;
		EXPECT_EQ(Stats.PendingIntervals, 0u);
		EXPECT_EQ(Stats.ReadyIntervals, 0u);
		EXPECT_EQ(Stats.InvalidResultCount, IsRHICommandDiagnosticsEnabled() ? 1u : 0u);

		// Reusing the slot must forget the failed contribution and the earlier extended span.
		ASSERT_TRUE(Query->TryReserveRecording());
		ASSERT_TRUE(Query->CommitRecording());
		Query->BeginInterval();
		Query->Complete(true);
		ASSERT_EQ(Query->GetResult().State, ERHIGPUTimingResultState::Ready);
		EXPECT_EQ(Query->GetResult().DurationNanoseconds, Result.DurationNanoseconds);
	});
}

TEST(FMetalRHIBufferTests, CopyRejectsInvalidSourceAndDestination)
{
	using namespace Durin;
	GTEST_FLAG_SET(death_test_style, "threadsafe");
	FScopedEnvironmentVariable Backend("DURIN_RHI_BACKEND", "metal");
	FScopedEnvironmentVariable Execution("DURIN_RHI_EXECUTION", "inline");
	Testing::FScopedRHIEnvironment DeviceScope(ERHIInitializationMode::Headless);
	Testing::RunOnRHIRenderingThreadForTests([] {
		auto& Commands = FRHICommandListImmediate::Get();
		auto Source = GDynamicRHI->RHICreateBuffer(Commands,
			FRHIBufferCreateDesc::Create("CopySource", 32, 4, EBufferUsageFlags::SourceCopy | EBufferUsageFlags::DestinationCopy));
		auto Destination = GDynamicRHI->RHICreateBuffer(Commands,
			FRHIBufferCreateDesc::Create("CopyDestination", 32, 4, EBufferUsageFlags::SourceCopy | EBufferUsageFlags::DestinationCopy));
		const auto Copy = [&](uint32 SourceOffset, uint32 DestinationOffset) {
			const std::array Regions{FRHIBufferCopyRegion{0, 0, 16}, FRHIBufferCopyRegion{SourceOffset, DestinationOffset, 16}};
			Commands.CopyBuffer(Source, Destination, Regions);
		};
		EXPECT_DEATH(Copy(32, 16), "Invalid RHI buffer copy batch: .*index=1");
		EXPECT_DEATH(Copy(16, 32), "Invalid RHI buffer copy batch: .*index=1");
#if ENABLE_RHI_VALIDATION
		if (!RHIValidation::IsEnabled()) return;
		const auto Replay = [&](bool bWrongSource) {
			Commands.BeginGPUSubmission({.Queue = GDynamicRHI->RHIGetQueueCapabilities().Graphics});
			const auto Access = bWrongSource ? ERHIAccess::TransferWrite : ERHIAccess::TransferRead;
			Commands.Transition({Source, ERHIAccess::Discard, Access});
			Commands.Transition({Destination, ERHIAccess::Discard, Access});
			Copy(16, 16);
			Commands.EndGPUSubmission();
			Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
		};
		EXPECT_DEATH(Replay(true), "Copy source region 0");
		EXPECT_DEATH(Replay(false), "Copy destination region 0");
#endif
	});
}

TEST(FMetalRHIBufferTests, UploadThenCopyRetainsBuffersUntilGPUCompletion)
{
	@autoreleasepool
	{
		FScopedEnvironmentVariable Backend("DURIN_RHI_BACKEND", "metal");
		for (const char* Mode : {"inline", "threaded"})
		{
			SCOPED_TRACE(Mode);
			FScopedEnvironmentVariable Execution("DURIN_RHI_EXECUTION", Mode);
			Durin::Testing::FScopedRHIEnvironment DeviceScope(Durin::ERHIInitializationMode::Headless);
			::Durin::Testing::RunOnRHIRenderingThreadForTests([&] {
				auto& Commands = Durin::FRHICommandListImmediate::Get();
				constexpr uint32_t Size = 16;
				const uint8_t Initial[Size] = {17, 18, 19, 20, 21, 22, 23, 24,
					25, 26, 27, 28, 29, 30, 31, 32};
				auto SourceDesc = Durin::FRHIBufferCreateDesc::Create("Metal source", Size, 1,
					Durin::EBufferUsageFlags::SourceCopy | Durin::EBufferUsageFlags::DestinationCopy);
				SourceDesc.InitialData = {.Data = Initial, .Size = Size};
				const auto DestinationDesc = Durin::FRHIBufferCreateDesc::Create("Metal destination", Size, 1,
					Durin::EBufferUsageFlags::DestinationCopy | Durin::EBufferUsageFlags::KeepCPUAccessible);
				auto SourceResult = Durin::GDynamicRHI->RHICreateBuffer(Commands, SourceDesc);
				auto DestinationResult = Durin::GDynamicRHI->RHICreateBuffer(Commands, DestinationDesc);
				ASSERT_TRUE(SourceResult);
				ASSERT_TRUE(DestinationResult);
				auto Source = std::move(SourceResult);
				auto Destination = std::move(DestinationResult);
				const auto* InitialBytes = static_cast<const uint8_t*>(
					static_cast<Durin::FMetalBuffer*>(Source.GetReference())->GetHandle()->contents());
				ASSERT_NE(InitialBytes, nullptr);
				EXPECT_EQ(std::memcmp(InitialBytes, Initial, Size), 0);
				const uint8_t Pattern[Size] = {1, 3, 5, 7, 9, 11, 13, 15,
					2, 4, 6, 8, 10, 12, 14, 16};
				const auto Queue = Durin::GDynamicRHI->RHIGetQueueCapabilities().Graphics;
				Durin::FRHIGPUSyncPointRef Canceled;
				{
					Durin::FRHICommandList Abandoned;
					Abandoned.SwitchPipeline(Durin::ERHIPipeline::Graphics);
					Canceled = Abandoned.BeginGPUSubmission({.Queue = Queue});
					Abandoned.BeginDiagnosticRegion("Canceled");
					Abandoned.WriteBuffer(Source.GetReference(), Initial, Size, 0);
					Abandoned.EndDiagnosticRegion();
					Abandoned.EndGPUSubmission();
				}
				EXPECT_EQ(Canceled.GetState(), Durin::ERHIGPUSubmissionState::Canceled);
				Durin::FRHICommandList Upload;
				Upload.SwitchPipeline(Durin::ERHIPipeline::Graphics);
				const auto Uploaded = Upload.BeginGPUSubmission({.Queue = Queue});
				Upload.BeginDiagnosticRegion("Upload");
				Upload.WriteBuffer(Source.GetReference(), Pattern, Size, 0);
				Upload.EndDiagnosticRegion();
				Upload.EndGPUSubmission();
				Upload.FinishRecording();
				Commands.QueueCommandList(std::move(Upload));
				const auto Signal = Commands.BeginGPUSubmission({.Queue = Queue});
				// Retire the CPU segment containing Begin while the scope stays open.
				Commands.GetExecutor().Submit(Durin::ERHISubmitFlags::FlushRHIThread);
				EXPECT_EQ(Signal.GetState(), Durin::ERHIGPUSubmissionState::Pending);
				EXPECT_EQ(Durin::FRHIGPUSyncPointBackend::GetPoint(Signal).Value, 0u);
				Commands.Transition({Source.GetReference(),
					Durin::ERHIAccess::TransferWrite, Durin::ERHIAccess::TransferRead});
				const Durin::FRHIBufferCopyRegion Copy{.SourceOffset = 0,
					.DestinationOffset = 0, .Size = Size};
				PrepareCopyDestination(Commands, Destination.GetReference());
				Commands.CopyBuffer(Source.GetReference(), Destination.GetReference(), {&Copy, 1});
				Commands.EndGPUSubmission();
				Source = nullptr;
				Commands.GetExecutor().Submit(Durin::ERHISubmitFlags::FlushRHIThread);
				EXPECT_EQ(Signal.GetState(), Durin::ERHIGPUSubmissionState::Pending);
				EXPECT_EQ(Durin::FRHIGPUSyncPointBackend::GetPoint(Signal).Value, 0u);
				EXPECT_EQ(Durin::FRHIGPUSyncPointBackend::GetPoint(Uploaded).Value, 0u);
				Commands.ImmediateFlush(Durin::EImmediateFlushType::FlushRHIThread,
					Durin::ERHISubmitFlags::SubmitToGPU);
				ASSERT_EQ(Durin::GDynamicRHI->RHIWaitForCompletion(Signal, 1'000'000'000),
					Durin::ERHIGPUWaitResult::Complete);
				const auto* Bytes = static_cast<const uint8_t*>(
					static_cast<Durin::FMetalBuffer*>(Destination.GetReference())->GetHandle()->contents());
				ASSERT_NE(Bytes, nullptr);
				EXPECT_EQ(std::memcmp(Bytes, Pattern, Size), 0);
				EXPECT_TRUE(Uploaded.IsComplete());
				EXPECT_LT(Durin::FRHIGPUSyncPointBackend::GetPoint(Uploaded).Value,
					Durin::FRHIGPUSyncPointBackend::GetPoint(Signal).Value);
				const auto Stats = Durin::GDynamicRHI->RHIGetDiagnosticSnapshot();
				EXPECT_EQ(Stats.Memory.UploadBytes, Durin::IsRHICommandDiagnosticsEnabled() ? Size : 0u);
				const auto& Uploads = Stats.Memory.Classes[static_cast<uint32>(Durin::ERHIMemoryAllocationClass::TransferUpload)];
				EXPECT_EQ(Uploads.AllocationCount, Durin::IsRHICommandDiagnosticsEnabled() ? 1u : 0u);
				EXPECT_EQ(Stats.Naming.LabelBegins, Stats.Naming.LabelEnds);
				Destination = nullptr;
			});
		}
	}
}

TEST(FMetalRHIBufferTests, CppOwnersSurvivePoolDrainAndReleaseAtShutdown)
{
	FScopedEnvironmentVariable Backend("DURIN_RHI_BACKEND", "metal");
	for (const char* Mode : {"inline", "threaded"})
	{
		SCOPED_TRACE(Mode);
		FScopedEnvironmentVariable Execution("DURIN_RHI_EXECUTION", Mode);
		__weak id<MTLBuffer> SourceNative = nil;
		__weak id<MTLBuffer> DestinationNative = nil;
		@autoreleasepool
		{
			Durin::Testing::FScopedRHIEnvironment DeviceScope(Durin::ERHIInitializationMode::Headless);
			::Durin::Testing::RunOnRHIRenderingThreadForTests([&] {
				auto& Commands = Durin::FRHICommandListImmediate::Get();
				const std::array<uint32_t, 4> Pattern{7, 17, 29, 43};
				Durin::FBufferRHIRef Destination;
				Durin::FRHIGPUSyncPointRef Signal;
				@autoreleasepool
				{
					const auto Desc = Durin::FRHIBufferCreateDesc::Create(
						"Metal pool lifetime", sizeof(Pattern), sizeof(uint32_t),
						Durin::EBufferUsageFlags::SourceCopy
							| Durin::EBufferUsageFlags::DestinationCopy
							| Durin::EBufferUsageFlags::KeepCPUAccessible);
					auto SourceResult = Durin::GDynamicRHI->RHICreateBuffer(Commands, Desc);
					auto DestinationResult = Durin::GDynamicRHI->RHICreateBuffer(Commands, Desc);
					ASSERT_TRUE(SourceResult);
					ASSERT_TRUE(DestinationResult);
					auto Source = std::move(SourceResult);
					Destination = std::move(DestinationResult);
					SourceNative = (__bridge id<MTLBuffer>)static_cast<void*>(
						static_cast<Durin::FMetalBuffer*>(Source.GetReference())->GetHandle());
					DestinationNative = (__bridge id<MTLBuffer>)static_cast<void*>(
						static_cast<Durin::FMetalBuffer*>(Destination.GetReference())->GetHandle());
					Signal = Commands.BeginGPUSubmission(
						{.Queue = Durin::GDynamicRHI->RHIGetQueueCapabilities().Graphics});
					Commands.WriteBuffer(Source.GetReference(), Pattern.data(), sizeof(Pattern), 0);
					Commands.Transition({Source.GetReference(),
						Durin::ERHIAccess::TransferWrite, Durin::ERHIAccess::TransferRead});
					const Durin::FRHIBufferCopyRegion Copy{.Size = sizeof(Pattern)};
					PrepareCopyDestination(Commands, Destination.GetReference());
					Commands.CopyBuffer(Source.GetReference(), Destination.GetReference(), {&Copy, 1});
					Commands.EndGPUSubmission();
					Source = nullptr;
					Commands.GetExecutor().Submit(Durin::ERHISubmitFlags::FlushRHIThread);
				}
				// Pending replay has outlived its pool and caller's source reference.
				EXPECT_NE(SourceNative, nil);
				EXPECT_EQ(Signal.GetState(), Durin::ERHIGPUSubmissionState::Pending);
				Commands.ImmediateFlush(Durin::EImmediateFlushType::FlushRHIThread,
					Durin::ERHISubmitFlags::SubmitToGPU);
				ASSERT_EQ(Durin::GDynamicRHI->RHIWaitForCompletion(Signal, 1'000'000'000),
					Durin::ERHIGPUWaitResult::Complete);
				const auto* Bytes = static_cast<const uint32_t*>(
					static_cast<Durin::FMetalBuffer*>(Destination.GetReference())->GetHandle()->contents());
				ASSERT_NE(Bytes, nullptr);
				EXPECT_EQ(std::memcmp(Bytes, Pattern.data(), sizeof(Pattern)), 0);
				Destination = nullptr;
			});
		}
		EXPECT_EQ(SourceNative, nil);
		EXPECT_EQ(DestinationNative, nil);
	}
}

TEST(FMetalRHIBufferTests, DeferredUniformVersionsReachSeparateDispatches)
{
	@autoreleasepool
	{
		FScopedEnvironmentVariable Backend("DURIN_RHI_BACKEND", "metal");
		for (const char* Mode : {"inline", "threaded"})
		{
			SCOPED_TRACE(Mode);
			FScopedEnvironmentVariable Execution("DURIN_RHI_EXECUTION", Mode);
			Durin::Testing::FScopedRHIEnvironment DeviceScope(Durin::ERHIInitializationMode::Headless);
			::Durin::Testing::RunOnRHIRenderingThreadForTests([&] {
				auto& Commands = Durin::FRHICommandListImmediate::Get();
				const std::string Source = "#include <metal_stdlib>\nusing namespace metal;\n"
					"kernel void writeVersion(constant uint4& values [[buffer(0)]], "
					"device uint* output [[buffer(1)]]) { output[values.y] = values.x; }\n";
				Durin::FByteBuffer Code;
				for (char Character : Source) Code.push_back(std::byte(Character));
				auto ShaderDesc = Durin::FMetalShaderFixture::Create("MetalDeferredUniform",
					Durin::EShaderFrequency::Compute, Code);
				ShaderDesc.Target = Durin::MetalShaderTarget;
				ShaderDesc.CodeFormat = Durin::EShaderCodeFormat::MslSource;
				ShaderDesc.ComputeThreadGroupSize = {1, 1, 1};
				ShaderDesc.SetEntryPoint("writeVersion");
				ShaderDesc.Bindings = {
					{0, 0, Durin::ERHIBindingType::UniformBuffer, 0, 1},
					{0, 1, Durin::ERHIBindingType::BufferUAV, 1, 1}};
				ShaderDesc.RemapIdentity = Durin::ComputeMetalBindingRemapIdentity(
					Durin::EShaderFrequency::Compute, ShaderDesc.Bindings);
				auto Shader = Durin::GDynamicRHI->RHICreateShader(Durin::FinalizeMetalFixture(ShaderDesc).value());
				ASSERT_TRUE(Shader);
				Durin::FComputePipelineStateInitializer PipelineDesc;
				PipelineDesc.ComputeShader = Shader.GetReference();
				auto Pipeline = Durin::GDynamicRHI->RHICreateComputePipelineState(
					"MetalDeferredUniform", PipelineDesc);
				ASSERT_TRUE(Pipeline);
				const auto ResultDesc = Durin::FRHIBufferCreateDesc::Create(
					"Metal deferred uniform result", 8, 4,
					Durin::EBufferUsageFlags::StructuredBuffer
						| Durin::EBufferUsageFlags::UnorderedAccess
						| Durin::EBufferUsageFlags::KeepCPUAccessible);
				auto Result = Durin::GDynamicRHI->RHICreateBuffer(Commands, ResultDesc);
				ASSERT_TRUE(Result);
				auto View = Commands.CreateUnorderedAccessView(Result.GetReference(), Durin::FRHIViewDesc::CreateBufferUAV());
				ASSERT_TRUE(View);
				auto Unused = Durin::GDynamicRHI->RHICreateSampler(Durin::FRHISamplerDesc::PointClamp());
				ASSERT_TRUE(Unused);
				std::array<Durin::FRHIResource*, 2> Members{View.GetReference(), Unused.GetReference()};
				std::array<uint32_t, 4> Values{7, 0, 0, 0};
				auto Uniform = Commands.CreateUniformBuffer(
					{16, {{Durin::ERHIBindingType::BufferUAV}, {Durin::ERHIBindingType::Sampler}}},
					Durin::ERHIBufferLifetimeUsage::MultiFrame,
					std::as_bytes(std::span{Values}), Members);
				ASSERT_TRUE(Uniform);
				std::weak_ptr<Durin::FMetalUniformAllocation> Original =
					static_cast<Durin::FMetalUniformBuffer*>(Uniform.GetReference())->GetAllocation();
				const std::array<Durin::FRHIShaderParameterResource, 2> Parameters{{
					{.Resource = Uniform.GetReference(), .SetIndex = 0,
						.BindingIndex = 0, .Type = Durin::ERHIBindingType::UniformBuffer,
						.Size = 16},
					{.Resource = Uniform.GetReference(), .SetIndex = 0,
						.BindingIndex = 1, .Type = Durin::ERHIBindingType::BufferUAV, .ResourceIndex = 0}}};
				const auto Signal = Commands.BeginGPUSubmission(
					{.Queue = Durin::GDynamicRHI->RHIGetQueueCapabilities().Compute});
				Commands.SwitchPipeline(Durin::ERHIPipeline::Graphics);
				Commands.TransitionInternal({Result.GetReference(),
					Durin::ERHIAccess::Discard, Durin::ERHIAccess::ComputeShaderReadWrite});
				Commands.SetComputePipelineState(*Pipeline);
				Commands.SetShaderParameters(Shader.GetReference(), Parameters);
				Commands.BeginDiagnosticRegion("DispatchPair");
				Commands.Dispatch(1, 1, 1);
				Values[0] = 13;
				Values[1] = 1;
				// Clear both members before replay. Rebind only constants and keep the recorded UAV.
				Members = {};
				Commands.UpdateUniformBuffer(Uniform, std::as_bytes(std::span{Values}), Members);
				Commands.SetShaderParameters(Shader.GetReference(), std::span(Parameters).first(1));
				Commands.TransitionInternal({Result.GetReference(),
					Durin::ERHIAccess::ComputeShaderReadWrite, Durin::ERHIAccess::ComputeShaderReadWrite});
				Commands.Dispatch(1, 1, 1);
				Commands.EndDiagnosticRegion();
				Commands.EndGPUSubmission();
				Uniform = nullptr;
				View = nullptr;
				Commands.GetExecutor().Submit(Durin::ERHISubmitFlags::FlushRHIThread);
				EXPECT_FALSE(Original.expired());
				EXPECT_EQ(Unused->GetRefCount(), 1u);
				Commands.ImmediateFlush(Durin::EImmediateFlushType::FlushRHIThread,
					Durin::ERHISubmitFlags::SubmitToGPU);
				ASSERT_EQ(Durin::GDynamicRHI->RHIWaitForCompletion(Signal, 1'000'000'000),
					Durin::ERHIGPUWaitResult::Complete);
				EXPECT_TRUE(Original.expired());
				const auto* Output = static_cast<const uint32_t*>(
					static_cast<Durin::FMetalBuffer*>(Result.GetReference())->GetHandle()->contents());
				ASSERT_NE(Output, nullptr);
				EXPECT_EQ(Output[0], 7u);
				EXPECT_EQ(Output[1], 13u);
				const auto Stats = Durin::GDynamicRHI->RHIGetDiagnosticSnapshot();
				const auto& Versions = Stats.Memory.Classes[static_cast<uint32>(Durin::ERHIMemoryAllocationClass::DynamicUpload)];
				EXPECT_EQ(Versions.AllocationCount >= 2, Durin::IsRHICommandDiagnosticsEnabled());
				EXPECT_EQ(Stats.Naming.LabelBegins > 0, Durin::IsRHICommandDiagnosticsEnabled());
				EXPECT_EQ(Stats.Naming.LabelEnds, Stats.Naming.LabelBegins);
			});
		}
	}
}

TEST(FMetalRHIBufferTests, OpaqueSidecarsFollowCapturedUniformVersions)
{
	using namespace Durin;
	const FMetalAutoreleasePool Pool;
	FScopedEnvironmentVariable Backend("DURIN_RHI_BACKEND", "metal");
	Testing::FScopedRHIEnvironment DeviceScope(ERHIInitializationMode::Headless);
	Testing::RunOnRHIRenderingThreadForTests([] {
		auto& Commands = FRHICommandListImmediate::Get();
		auto Sampler = GDynamicRHI->RHICreateSampler(FRHISamplerDesc::PointClamp());
		ASSERT_TRUE(Sampler);
		const std::array<FRHIResource*, 1> Sidecars{Sampler.GetReference()};
		const FByteBuffer Data(16);
		auto Uniform = Commands.CreateUniformBuffer({16}, ERHIBufferLifetimeUsage::MultiFrame, Data, Sidecars);
		ASSERT_TRUE(Uniform);
		auto Version = static_cast<FMetalUniformBuffer*>(Uniform.GetReference())->GetAllocation();
		Commands.UpdateUniformBuffer(Uniform, Data);
		Commands.GetExecutor().Submit(ERHISubmitFlags::FlushRHIThread);
		EXPECT_GT(Sampler->GetRefCount(), 1u);
		Version.reset();
		EXPECT_EQ(Sampler->GetRefCount(), 1u);
	});
}

TEST(FMetalRHIBufferTests, ZeroSizeBufferTerminatesCreation)
{
	@autoreleasepool
	{
		FScopedEnvironmentVariable Backend("DURIN_RHI_BACKEND", "metal");
		Durin::Testing::FScopedRHIEnvironment DeviceScope(Durin::ERHIInitializationMode::Headless);
		::Durin::Testing::RunOnRHIRenderingThreadForTests([&] {
			auto& Commands = Durin::FRHICommandListImmediate::Get();
			const auto Empty = Durin::FRHIBufferCreateDesc::Create("Empty", 0, 1,
				Durin::EBufferUsageFlags::SourceCopy);
			EXPECT_DEATH((void)Durin::GDynamicRHI->RHICreateBuffer(Commands, Empty), "RHI terminal failure");
		});
	}
}

TEST(FMetalRHIBufferTests, SamplersCreateWithSupportedState)
{
	@autoreleasepool
	{
		FScopedEnvironmentVariable Backend("DURIN_RHI_BACKEND", "metal");
		Durin::Testing::FScopedRHIEnvironment DeviceScope(Durin::ERHIInitializationMode::Headless);
		::Durin::Testing::RunOnRHIRenderingThreadForTests([&] {
			for (auto Desc : {Durin::FRHISamplerDesc::PointClamp(),
				Durin::FRHISamplerDesc::LinearRepeat(),
				Durin::FRHISamplerDesc::AnisotropicClamp()})
			{
				auto Sampler = Durin::GDynamicRHI->RHICreateSampler(Desc);
				ASSERT_NE(Sampler.GetReference(), nullptr);
				EXPECT_TRUE(Sampler->IsImmutable());
				EXPECT_NE(static_cast<Durin::FMetalSampler*>(Sampler.GetReference())->GetHandle(), nullptr);
			}
			auto CompareDesc = Durin::FRHISamplerDesc::PointClamp();
			CompareDesc.bEnableCompare = true;
			CompareDesc.CompareOp = Durin::ESamplerCompareOp::LessOrEqual;
			CompareDesc.AddressU = Durin::ESamplerAddressMode::ClampToBorder;
			EXPECT_NE(Durin::GDynamicRHI->RHICreateSampler(CompareDesc).GetReference(), nullptr);
			auto InvalidDesc = Durin::FRHISamplerDesc::PointClamp();
			InvalidDesc.bUnnormalizedCoordinates = true;
			EXPECT_DEATH((void)(Durin::GDynamicRHI->RHICreateSampler(InvalidDesc).GetReference()), "RHI terminal failure");
		});
	}
}

TEST(FMetalRHIBufferTests, BufferViewsValidateRangesAndRetainParent)
{
	@autoreleasepool
	{
		FScopedEnvironmentVariable Backend("DURIN_RHI_BACKEND", "metal");
		Durin::Testing::FScopedRHIEnvironment DeviceScope(Durin::ERHIInitializationMode::Headless);
		::Durin::Testing::RunOnRHIRenderingThreadForTests([&] {
			auto& Commands = Durin::FRHICommandListImmediate::Get();
			const auto Desc = Durin::FRHIBufferCreateDesc::Create("Uniform", 64, 16,
				Durin::EBufferUsageFlags::UniformBuffer);
			auto BufferResult = Durin::GDynamicRHI->RHICreateBuffer(Commands, Desc);
			ASSERT_TRUE(BufferResult);
			auto Buffer = std::move(BufferResult);
			const Durin::FRHIBufferViewDesc ViewDesc{
				.Offset = 16, .Size = 32, .Type = Durin::ERHIBufferViewType::Uniform};
			auto View = Durin::GDynamicRHI->RHICreateUniformBufferView(Buffer.GetReference(), ViewDesc);
			ASSERT_NE(View.GetReference(), nullptr);
			EXPECT_EQ(View->GetDesc(), ViewDesc);
			const Durin::FRHIBufferViewDesc InvalidDesc{
				.Offset = 60, .Size = 16, .Type = Durin::ERHIBufferViewType::Uniform};
			EXPECT_DEATH((void)(Durin::GDynamicRHI->RHICreateUniformBufferView(Buffer.GetReference(), InvalidDesc)
				.GetReference()), "RHI terminal failure");
			Buffer = nullptr;
			ASSERT_NE(View->GetBuffer(), nullptr);
			EXPECT_NE(static_cast<Durin::FMetalBuffer*>(View->GetBuffer())->GetHandle(), nullptr);
			View = nullptr;
		});
	}
}

TEST(FMetalRHIViewTests, RejectsUnsupportedShaderViews)
{
	using namespace Durin;
	GTEST_FLAG_SET(death_test_style, "threadsafe");
	FScopedEnvironmentVariable Backend("DURIN_RHI_BACKEND", "metal");
	Testing::FScopedRHIEnvironment DeviceScope(ERHIInitializationMode::Headless);
	Testing::RunOnRHIRenderingThreadForTests([] {
		auto& Commands = FRHICommandListImmediate::Get();
		auto Buffer = GDynamicRHI->RHICreateBuffer(Commands, FRHIBufferCreateDesc::Create(
			"Formatted", 64, 4, EBufferUsageFlags::FormattedBuffer | EBufferUsageFlags::UnorderedAccess));
		const auto Read = FRHIViewDesc::CreateBufferSRV().SetType(FRHIViewDesc::EBufferType::Typed)
			.SetFormat(EPixelFormat::R32_UINT);
		const auto Write = FRHIViewDesc::CreateBufferUAV().SetType(FRHIViewDesc::EBufferType::Typed)
			.SetFormat(EPixelFormat::R32_UINT);
		ASSERT_TRUE(Read.GetViewInfo(Buffer.GetReference()));
		ASSERT_TRUE(Write.GetViewInfo(Buffer.GetReference()));
		EXPECT_TRUE(GDynamicRHI->RHIIsTypedBufferViewSupported(Buffer, Read));
		EXPECT_TRUE(GDynamicRHI->RHIIsTypedBufferViewSupported(Buffer, Write));
		EXPECT_FALSE(GDynamicRHI->RHIIsTypedBufferViewSupported(Buffer, FRHIViewDesc(Read).SetStride(8)));
		EXPECT_FALSE(GDynamicRHI->RHIIsTypedBufferViewSupported(Buffer, FRHIViewDesc(Read).SetNumElements(17)));
		EXPECT_FALSE(GDynamicRHI->RHIIsTypedBufferViewSupported(Buffer, FRHIViewDesc(Read).SetFormat(EPixelFormat::RGB32_FLOAT).SetNumElements(1)));
		const auto Resolved = Read.GetViewInfo(Buffer);
		ASSERT_TRUE(Resolved);
		EXPECT_FALSE(FMetalDeviceProfile{}.ResolveTypedBuffer(*Resolved, Buffer->GetSize()));
		FMetalDeviceProfile Aligned;
		Aligned.TypedBufferAlignments[size_t(EPixelFormat::R32_UINT)] = 16;
		const auto Misaligned = FRHIViewDesc(Read).SetOffsetInBytes(4).SetNumElements(1).GetViewInfo(Buffer);
		ASSERT_TRUE(Misaligned);
		EXPECT_FALSE(Aligned.ResolveTypedBuffer(*Misaligned, Buffer->GetSize()));
		const auto Partial = FRHIViewDesc(Read).SetOffsetInBytes(16).SetNumElements(3).GetViewInfo(Buffer);
		ASSERT_TRUE(Partial);
		const auto Padded = Aligned.ResolveTypedBuffer(*Partial, 32);
		ASSERT_TRUE(Padded);
		EXPECT_EQ(Padded->Width, 3u);
		EXPECT_EQ(Padded->RowBytes, 16u);
		EXPECT_FALSE(Aligned.ResolveTypedBuffer(*Partial, 28));
		ASSERT_TRUE(Commands.CreateShaderResourceView(Buffer, Read));
		ASSERT_TRUE(Commands.CreateUnorderedAccessView(Buffer, Write));

		const auto Unsupported = [](const FRHITextureCreateDesc& Desc) {
			ASSERT_TRUE(ValidateTextureCreateDesc(Desc));
			EXPECT_FALSE(GDynamicRHI->RHIIsTextureSupported(Desc));
		};
		Unsupported(FRHITextureCreateDesc::CreateCubeArray("Sampled cubes")
			.SetExtent(8, 8).SetArraySize(12).SetFormat(EPixelFormat::RG8_UNORM)
			.SetFlags(ETextureCreateFlags::ShaderResource));
		Unsupported(FRHITextureCreateDesc::Create3D("Storage volume")
			.SetExtent(8, 8).SetDepth(4).SetFormat(EPixelFormat::RG8_UNORM)
			.SetFlags(ETextureCreateFlags::Storage));
		Unsupported(FRHITextureCreateDesc::Create2DArray("Storage layers")
			.SetExtent(8).SetArraySize(4).SetFormat(EPixelFormat::RG8_UNORM)
			.SetFlags(ETextureCreateFlags::Storage));
		Unsupported(FRHITextureCreateDesc::Create2D("Stencil", 8, 8, EPixelFormat::D24S8)
			.SetFlags(ETextureCreateFlags::DepthStencilTargetable));
		for (const auto Samples : {2u, 4u})
		{
			SCOPED_TRACE(Samples);
			Unsupported(FRHITextureCreateDesc::Create2D("MSAA", 8, 8, EPixelFormat::RG32_UINT)
				.SetNumSamples(Samples).SetFlags(ETextureCreateFlags::ShaderResource | ETextureCreateFlags::RenderTargetable));
		}
	});
}

TEST(FMetalRHIComputeTests, RecordedDispatchWritesStructuredBufferInBothExecutionModes)
{
	@autoreleasepool
	{
		FScopedEnvironmentVariable Backend("DURIN_RHI_BACKEND", "metal");
		for (const char* Mode : {"inline", "threaded"})
		{
			SCOPED_TRACE(Mode);
			FScopedEnvironmentVariable Execution("DURIN_RHI_EXECUTION", Mode);
			Durin::Testing::FScopedRHIEnvironment DeviceScope(Durin::ERHIInitializationMode::Headless);
			::Durin::Testing::RunOnRHIRenderingThreadForTests([&] {
				auto& Commands = Durin::FRHICommandListImmediate::Get();
				const std::string Source = "#include <metal_stdlib>\n"
					"using namespace metal;\n"
					"kernel void computeMain(device uint* result [[buffer(0)]], "
					"constant uint& scale [[buffer(1)]], "
					"uint id [[thread_position_in_grid]]) { result[id] = id * scale + 3; }\n";
				Durin::FByteBuffer Code;
				for (char Character : Source) Code.push_back(std::byte(Character));
				auto ShaderDesc = Durin::FMetalShaderFixture::Create("ComputeMain",
					Durin::EShaderFrequency::Compute, Code);
				ShaderDesc.Target = Durin::MetalShaderTarget;
				ShaderDesc.CodeFormat = Durin::EShaderCodeFormat::MslSource;
				ShaderDesc.ComputeThreadGroupSize = {4, 1, 1};
				ShaderDesc.SetEntryPoint("computeMain");
				ShaderDesc.Bindings.push_back({0, 0,
					Durin::ERHIBindingType::BufferUAV, 0, 1});
				ShaderDesc.Bindings.push_back({0, 1, Durin::ERHIBindingType::UniformBuffer, 1, 1});
				ShaderDesc.RemapIdentity = Durin::ComputeMetalBindingRemapIdentity(
					Durin::EShaderFrequency::Compute, ShaderDesc.Bindings);
				auto Shader = Durin::GDynamicRHI->RHICreateShader(Durin::FinalizeMetalFixture(ShaderDesc).value());
				ASSERT_TRUE(Shader);
				Durin::FComputePipelineStateInitializer Initializer;
				Initializer.ComputeShader = Shader.GetReference();
				auto Pipeline = Durin::GDynamicRHI->RHICreateComputePipelineState(
					"MetalComputeDispatch", Initializer);
				ASSERT_TRUE(Pipeline);
				const auto BufferDesc = Durin::FRHIBufferCreateDesc::Create(
					"Metal compute result", 64, 4,
					Durin::EBufferUsageFlags::StructuredBuffer
						| Durin::EBufferUsageFlags::UnorderedAccess
						| Durin::EBufferUsageFlags::KeepCPUAccessible);
				auto BufferResult = Durin::GDynamicRHI->RHICreateBuffer(
					Commands, BufferDesc);
				ASSERT_TRUE(BufferResult);
				auto Buffer = std::move(BufferResult);
				auto View = Commands.CreateUnorderedAccessView(Buffer.GetReference(), Durin::FRHIViewDesc::CreateBufferUAV().SetOffsetInBytes(16).SetNumElements(8));
				ASSERT_TRUE(View);
				const Durin::FRHIShaderParameterResource Parameter{
					.Resource = View.GetReference(), .SetIndex = 0,
					.BindingIndex = 0, .Type = Durin::ERHIBindingType::BufferUAV};
				const auto Signal = Commands.BeginGPUSubmission(
					{.Queue = Durin::GDynamicRHI->RHIGetQueueCapabilities().Graphics});
				Commands.SwitchPipeline(Durin::ERHIPipeline::Graphics);
				Commands.TransitionInternal({Buffer.GetReference(),
					Durin::ERHIAccess::Discard, Durin::ERHIAccess::ComputeShaderReadWrite});
				Commands.SetComputePipelineState(*Pipeline);
				Commands.SetShaderParameters(Shader.GetReference(),
					std::span(&Parameter, 1));
				const uint32_t Scale = 7;
				BindComputeValue(Commands, Shader.GetReference(), 0, Scale);
				Commands.Dispatch(2, 1, 1);
				Commands.EndGPUSubmission();
				Commands.ImmediateFlush(Durin::EImmediateFlushType::FlushRHIThread,
					Durin::ERHISubmitFlags::SubmitToGPU);
				ASSERT_EQ(Durin::GDynamicRHI->RHIWaitForCompletion(Signal, 1'000'000'000),
					Durin::ERHIGPUWaitResult::Complete);
				const auto* Values = static_cast<const uint32_t*>(
					static_cast<Durin::FMetalBuffer*>(Buffer.GetReference())
						->GetHandle()->contents());
				ASSERT_NE(Values, nullptr);
				for (uint32_t Index = 0; Index < 8; ++Index)
					EXPECT_EQ(Values[4 + Index], Index * 7 + 3);
				const Durin::FRHIDispatchIndirectArguments DispatchArgs{2, 1, 1};
				auto ArgsDesc = Durin::FRHIBufferCreateDesc::Create(
					"Metal indirect compute arguments", sizeof(DispatchArgs),
					sizeof(uint32_t), Durin::EBufferUsageFlags::DrawIndirect);
				ArgsDesc.InitialData = {.Data = &DispatchArgs,
					.Size = sizeof(DispatchArgs)};
				auto ArgsResult = Durin::GDynamicRHI->RHICreateBuffer(
					Commands, ArgsDesc);
				ASSERT_TRUE(ArgsResult);
				auto ArgsBuffer = std::move(ArgsResult);
				const auto IndirectSignal = Commands.BeginGPUSubmission(
					{.Queue = Durin::GDynamicRHI->RHIGetQueueCapabilities().Compute});
				Commands.SwitchPipeline(Durin::ERHIPipeline::Graphics);
				Commands.SetComputePipelineState(*Pipeline);
				Commands.SetShaderParameters(Shader.GetReference(),
					std::span(&Parameter, 1));
				const uint32_t IndirectScale = 9;
				Commands.TransitionInternal({Buffer.GetReference(),
					Durin::ERHIAccess::ComputeShaderReadWrite, Durin::ERHIAccess::ComputeShaderReadWrite});
				BindComputeValue(Commands, Shader.GetReference(), 0, IndirectScale);
				Commands.DispatchIndirect(ArgsBuffer.GetReference(), 0);
				Commands.EndGPUSubmission();
				Commands.ImmediateFlush(Durin::EImmediateFlushType::FlushRHIThread,
					Durin::ERHISubmitFlags::SubmitToGPU);
				ASSERT_EQ(Durin::GDynamicRHI->RHIWaitForCompletion(
					IndirectSignal, 1'000'000'000), Durin::ERHIGPUWaitResult::Complete);
				for (uint32_t Index = 0; Index < 8; ++Index)
					EXPECT_EQ(Values[4 + Index], Index * 9 + 3);
			});
		}
	}
}

TEST(FMetalRHIComputeTests, SparseDynamicArraysSurviveEncoderRestartAndPipelineReplacement)
{
	for (const char* Mode : {"inline", "threaded"})
	{
		SCOPED_TRACE(Mode);
		const Durin::FMetalAutoreleasePool Pool;
		FScopedEnvironmentVariable Backend("DURIN_RHI_BACKEND", "metal");
		FScopedEnvironmentVariable Execution("DURIN_RHI_EXECUTION", Mode);
		Durin::Testing::FScopedRHIEnvironment DeviceScope(Durin::ERHIInitializationMode::Headless);
		::Durin::Testing::RunOnRHIRenderingThreadForTests([&] {
			auto& Commands = Durin::FRHICommandListImmediate::Get();
			const std::string Source = "#include <metal_stdlib>\nusing namespace metal;\n"
				"kernel void first(constant uint& a [[buffer(0)]], "
				"constant uint& b [[buffer(1)]], device uint* out [[buffer(2)]], "
				"constant uint& index [[buffer(3)]]) { out[index] = a + 2*b; }\n"
				"kernel void second(constant uint& a [[buffer(0)]], "
				"constant uint& b [[buffer(1)]], device uint* out [[buffer(2)]], "
				"constant uint& index [[buffer(3)]]) { out[index] = a + 3*b; }\n";
			Durin::FByteBuffer Code;
			for (char Character : Source) Code.push_back(std::byte(Character));
			auto MakeShader = [&](const char* Entry) {
				auto Desc = Durin::FMetalShaderFixture::Create(Entry,
					Durin::EShaderFrequency::Compute, Code);
				Desc.Target = Durin::MetalShaderTarget;
				Desc.CodeFormat = Durin::EShaderCodeFormat::MslSource;
				Desc.ComputeThreadGroupSize = {1, 1, 1};
				Desc.SetEntryPoint(Entry);
				Desc.Bindings = {
					{7, 65000, Durin::ERHIBindingType::UniformBuffer, 0, 2},
					{7, 65535, Durin::ERHIBindingType::BufferUAV, 2, 1},
					{8, 1, Durin::ERHIBindingType::UniformBuffer, 3, 1}};
				Desc.RemapIdentity = Durin::ComputeMetalBindingRemapIdentity(
					Durin::EShaderFrequency::Compute, Desc.Bindings);
				return Durin::GDynamicRHI->RHICreateShader(Durin::FinalizeMetalFixture(Desc).value());
			};
			auto First = MakeShader("first");
			auto Second = MakeShader("second");
			ASSERT_TRUE(First);
			ASSERT_TRUE(Second);
			Durin::FComputePipelineStateInitializer Initializer;
			Initializer.ComputeShader = First.GetReference();
			auto FirstPipeline = Durin::GDynamicRHI->RHICreateComputePipelineState("SparseFirst", Initializer);
			Initializer.ComputeShader = Second.GetReference();
			auto SecondPipeline = Durin::GDynamicRHI->RHICreateComputePipelineState("SparseSecond", Initializer);
			ASSERT_TRUE(FirstPipeline);
			ASSERT_TRUE(SecondPipeline);
			std::array<uint32_t, 256> UniformData{};
			UniformData[0] = 100;
			UniformData[64] = 7;
			UniformData[128] = 11;
			UniformData[192] = 19;
			auto UniformDesc = Durin::FRHIBufferCreateDesc::Create("Sparse uniform offsets",
				sizeof(UniformData), 0, Durin::EBufferUsageFlags::UniformBuffer);
			UniformDesc.InitialData = {.Data = UniformData.data(), .Size = sizeof(UniformData)};
			auto Uniform = Durin::GDynamicRHI->RHICreateBuffer(Commands, UniformDesc);
			ASSERT_TRUE(Uniform);
			auto UniformView = Durin::GDynamicRHI->RHICreateUniformBufferView(Uniform.GetReference(),
				{.Offset = 0, .Size = 16, .Type = Durin::ERHIBufferViewType::Uniform});
			ASSERT_TRUE(UniformView);
			const std::array<uint32_t, 4> Zeros{};
			auto OutputDesc = Durin::FRHIBufferCreateDesc::Create("Sparse binding output", sizeof(Zeros), 4,
				Durin::EBufferUsageFlags::StructuredBuffer | Durin::EBufferUsageFlags::UnorderedAccess
					| Durin::EBufferUsageFlags::KeepCPUAccessible);
			OutputDesc.InitialData = {.Data = Zeros.data(), .Size = sizeof(Zeros)};
			auto FirstOutput = Durin::GDynamicRHI->RHICreateBuffer(Commands, OutputDesc);
			auto SecondOutput = Durin::GDynamicRHI->RHICreateBuffer(Commands, OutputDesc);
			ASSERT_TRUE(FirstOutput && SecondOutput);
			auto FirstView = Commands.CreateUnorderedAccessView(FirstOutput.GetReference(), Durin::FRHIViewDesc::CreateBufferUAV());
			auto SecondView = Commands.CreateUnorderedAccessView(SecondOutput.GetReference(), Durin::FRHIViewDesc::CreateBufferUAV());
			ASSERT_TRUE(FirstView && SecondView);
			std::array<Durin::FRHIShaderParameterResource, 3> Parameters{{
				{.Resource = UniformView.GetReference(), .SetIndex = 7, .BindingIndex = 65000,
					.ArrayElement = 0, .Type = Durin::ERHIBindingType::UniformBuffer, .Offset = 256, .Size = 16},
				{.Resource = UniformView.GetReference(), .SetIndex = 7, .BindingIndex = 65000,
					.ArrayElement = 1, .Type = Durin::ERHIBindingType::UniformBuffer, .Offset = 512, .Size = 16},
				{.Resource = FirstView.GetReference(), .SetIndex = 7, .BindingIndex = 65535,
					.Type = Durin::ERHIBindingType::BufferUAV}}};
			const Durin::FRHIDispatchIndirectArguments Args{1, 1, 1};
			auto ArgsDesc = Durin::FRHIBufferCreateDesc::Create("Sparse indirect args", sizeof(Args), 4,
				Durin::EBufferUsageFlags::DrawIndirect);
			ArgsDesc.InitialData = {.Data = &Args, .Size = sizeof(Args)};
			auto Arguments = Durin::GDynamicRHI->RHICreateBuffer(Commands, ArgsDesc);
			ASSERT_TRUE(Arguments);
			const auto Signal = Commands.BeginGPUSubmission(
				{.Queue = Durin::GDynamicRHI->RHIGetQueueCapabilities().Compute});
			Commands.SwitchPipeline(Durin::ERHIPipeline::Graphics);
			Commands.TransitionInternal({Uniform.GetReference(),
				Durin::ERHIAccess::GraphicsUniformRead, Durin::ERHIAccess::ComputeUniformRead});
			for (auto* Target : {FirstOutput.GetReference(), SecondOutput.GetReference()})
				Commands.TransitionInternal({Target,
					Durin::ERHIAccess::GraphicsShaderReadWrite, Durin::ERHIAccess::ComputeShaderReadWrite});
			Commands.SetComputePipelineState(*FirstPipeline);
			Commands.SetShaderParameters(First.GetReference(), Parameters);
			constexpr auto Write = Durin::ERHIAccess::ComputeShaderReadWrite;
			BindComputeValue(Commands, First.GetReference(), 8, 0);
			Commands.Dispatch(1, 1, 1);
			// The indirect dispatch inherits every binding except the patched element and index.
			Commands.TransitionInternal({FirstOutput.GetReference(), Write, Write});
			Parameters[1].Offset = 768;
			Commands.SetShaderParameters(First.GetReference(), std::span(Parameters).subspan(1, 1));
			BindComputeValue(Commands, First.GetReference(), 8, 1);
			Commands.DispatchIndirect(Arguments.GetReference(), 0);
			// Independent output lets the indirect and direct dispatches switch PSOs without a barrier.
			Parameters[2].Resource = SecondView.GetReference();
			Commands.SetComputePipelineState(*SecondPipeline);
			Commands.SetShaderParameters(Second.GetReference(), Parameters);
			BindComputeValue(Commands, Second.GetReference(), 8, 2);
			Commands.Dispatch(1, 1, 1);
			Commands.TransitionInternal({SecondOutput.GetReference(), Write, Write});
			// Reselecting the same PSO preserves the output view.
			Commands.SetComputePipelineState(*SecondPipeline);
			Parameters[0].Offset = 512;
			Parameters[1].Offset = 256;
			Commands.SetShaderParameters(Second.GetReference(), std::span(Parameters).first(2));
			BindComputeValue(Commands, Second.GetReference(), 8, 3);
			Commands.DispatchIndirect(Arguments.GetReference(), 0);
			Commands.EndGPUSubmission();
			Commands.ImmediateFlush(Durin::EImmediateFlushType::FlushRHIThread, Durin::ERHISubmitFlags::SubmitToGPU);
			ASSERT_EQ(Durin::GDynamicRHI->RHIWaitForCompletion(Signal, 1'000'000'000),
				Durin::ERHIGPUWaitResult::Complete);
			const auto* FirstValues = static_cast<const uint32_t*>(
				static_cast<Durin::FMetalBuffer*>(FirstOutput.GetReference())->GetHandle()->contents());
			const auto* SecondValues = static_cast<const uint32_t*>(
				static_cast<Durin::FMetalBuffer*>(SecondOutput.GetReference())->GetHandle()->contents());
			ASSERT_TRUE(FirstValues && SecondValues);
			EXPECT_EQ(FirstValues[0], 29u);
			EXPECT_EQ(FirstValues[1], 45u);
			EXPECT_EQ(SecondValues[2], 64u);
			EXPECT_EQ(SecondValues[3], 32u);

			// Exercise rejection at the cache boundary. RHI replay treats invalid updates as fatal.
			using namespace Durin;
			const FMetalAutoreleasePool NativePool;
			FMetalDiagnostics Diagnostics;
			FMetalEncoderLabels Labels(Diagnostics);
			FMetalCommandEncoder Encoder(Labels);
			FMetalStateCache Cache(Encoder);
			FMetalUniformAllocations Uniforms;
			Cache.SetComputePipeline(*FirstPipeline);
			auto Index = Commands.CreateUniformBuffer({16}, ERHIBufferLifetimeUsage::MultiFrame, std::as_bytes(std::span{Zeros}));
			const FRHIShaderParameterResource IndexParameter{.Resource = Index.GetReference(), .SetIndex = 8,
				.BindingIndex = 1, .Type = ERHIBindingType::UniformBuffer, .Size = 16};
			// Interleaved slots share a version within each submission. Reverse the order for the next one.
			auto Other = Commands.CreateUniformBuffer({16}, ERHIBufferLifetimeUsage::MultiFrame, std::as_bytes(std::span{Zeros}));
			std::array Pair{Parameters[0], Parameters[1]};
			Pair[0].Resource = Index.GetReference();
			Pair[1].Resource = Other.GetReference();
			Pair[0].Offset = Pair[1].Offset = 0;
			FMetalUniformAllocations Previous;
			Pair[1].ArrayElement = 2;
			ASSERT_FALSE(Cache.TrySetShaderParameters(*First, Pair, Previous));
			EXPECT_TRUE(Previous.empty());
			Pair[1].ArrayElement = 1;
			ASSERT_TRUE(Cache.TrySetShaderParameters(*First, Pair, Previous));
			ASSERT_TRUE(Cache.TrySetShaderParameters(*First, {&IndexParameter, 1}, Previous));
			ASSERT_EQ(Previous.size(), 2u);
			Cache.ResetCompute();
			Cache.SetComputePipeline(*FirstPipeline);
			std::swap(Pair[0].Resource, Pair[1].Resource);
			ASSERT_TRUE(Cache.TrySetShaderParameters(*First, Pair, Uniforms));
			ASSERT_EQ(Uniforms.size(), 2u);
			EXPECT_TRUE(std::ranges::is_permutation(Uniforms, Previous));

			ASSERT_TRUE(Cache.TrySetShaderParameters(*First, Parameters, Uniforms));
			ASSERT_TRUE(Cache.TrySetShaderParameters(*First, {&IndexParameter, 1}, Uniforms));
			auto Invalid = Parameters;
			Invalid[0].Offset = 768;
			Invalid[1].ArrayElement = 2;
			ASSERT_FALSE(Cache.TrySetShaderParameters(*First, Invalid, Uniforms));
			EXPECT_EQ(Uniforms.size(), 2u);
			auto Command = NS::RetainPtr(GetMetalSubmissionQueue(*GDynamicRHI)->commandBuffer());
			auto* Compute = Encoder.BeginCompute(*Command.get());
			Compute->dispatchThreadgroups(MTL::Size::Make(1, 1, 1), Cache.CommitCompute());
			Encoder.EndEncoding();
			Command->commit();
			Command->waitUntilCompleted();
			ASSERT_EQ(Command->status(), MTL::CommandBufferStatusCompleted);
			EXPECT_EQ(SecondValues[0], 25u); // 11 + 2 * 7. A partial write would yield 33.
		});
	}
}

TEST(FMetalRHIComputeTests, StorageWriteThenSampleUsesNativeTextureAndSamplerViews)
{
	for (const char* Mode : {"inline", "threaded"})
	{
		SCOPED_TRACE(Mode);
		const Durin::FMetalAutoreleasePool Pool;
		FScopedEnvironmentVariable Backend("DURIN_RHI_BACKEND", "metal");
		FScopedEnvironmentVariable Execution("DURIN_RHI_EXECUTION", Mode);
		Durin::Testing::FScopedRHIEnvironment DeviceScope(Durin::ERHIInitializationMode::Headless);
		::Durin::Testing::RunOnRHIRenderingThreadForTests([&] {
			auto& Commands = Durin::FRHICommandListImmediate::Get();
			auto TextureDesc = Durin::FRHITextureCreateDesc::Create2D(
				"Metal compute image", 4, 4, Durin::EPixelFormat::RGBA8_UNORM);
			TextureDesc.SetFlags(Durin::ETextureCreateFlags::Storage
				| Durin::ETextureCreateFlags::ShaderResource
				| Durin::ETextureCreateFlags::CPUReadback);
			ASSERT_TRUE(Durin::GDynamicRHI->RHIIsTextureSupported(TextureDesc));
			auto TextureResult = Durin::GDynamicRHI->RHICreateTexture(
				Commands, TextureDesc);
			ASSERT_TRUE(TextureResult);
			auto Texture = std::move(TextureResult);
			auto StorageView = Commands.CreateUnorderedAccessView(Texture.GetReference(), Durin::FRHIViewDesc::CreateTextureUAV());
			ASSERT_TRUE(StorageView);
			auto SampledView = Commands.CreateShaderResourceView(Texture.GetReference(), Durin::FRHIViewDesc::CreateTextureSRV());
			ASSERT_TRUE(SampledView);
			auto Sampler = Durin::GDynamicRHI->RHICreateSampler(
				Durin::FRHISamplerDesc::PointClamp());
			ASSERT_TRUE(Sampler);
			const auto BufferDesc = Durin::FRHIBufferCreateDesc::Create(
				"Metal sampled result", 4, 4,
				Durin::EBufferUsageFlags::StructuredBuffer
					| Durin::EBufferUsageFlags::UnorderedAccess
					| Durin::EBufferUsageFlags::KeepCPUAccessible);
			auto BufferResult = Durin::GDynamicRHI->RHICreateBuffer(
				Commands, BufferDesc);
			ASSERT_TRUE(BufferResult);
			auto Buffer = std::move(BufferResult);
			auto BufferView = Commands.CreateUnorderedAccessView(Buffer.GetReference(), Durin::FRHIViewDesc::CreateBufferUAV());
			ASSERT_TRUE(BufferView);
			const std::string Source = "#include <metal_stdlib>\nusing namespace metal;\n"
				"kernel void writeMain(texture2d<float, access::write> image [[texture(0)]], "
				"uint2 id [[thread_position_in_grid]]) { image.write(float4(1, 0, 0, 1), id); }\n"
				"kernel void sampleMain(texture2d<float, access::sample> image [[texture(0)]], "
				"sampler pointSampler [[sampler(0)]], device uint* result [[buffer(0)]], "
				"uint id [[thread_position_in_grid]]) { result[id] = uint(image.sample(pointSampler, "
				"float2(0.5, 0.5)).r * 255.0f + 0.5f); }\n";
			Durin::FByteBuffer Code;
			for (char Character : Source) Code.push_back(std::byte(Character));
			auto MakeShader = [&](const char* Entry,
				std::vector<Durin::FMetalShaderBinding> Bindings,
				std::array<uint32_t, 3> Group) {
				auto Desc = Durin::FMetalShaderFixture::Create(Entry,
					Durin::EShaderFrequency::Compute, Code);
				Desc.Target = Durin::MetalShaderTarget;
				Desc.CodeFormat = Durin::EShaderCodeFormat::MslSource;
				Desc.ComputeThreadGroupSize = Group;
				Desc.SetEntryPoint(Entry);
				Desc.Bindings = std::move(Bindings);
				Desc.RemapIdentity = Durin::ComputeMetalBindingRemapIdentity(
					Durin::EShaderFrequency::Compute, Desc.Bindings);
				return Durin::GDynamicRHI->RHICreateShader(Durin::FinalizeMetalFixture(Desc).value());
			};
			auto WriteShader = MakeShader("writeMain",
				{{0, 0, Durin::ERHIBindingType::StorageImage, 0, 1}},
				{4, 4, 1});
			auto SampleShader = MakeShader("sampleMain",
				{{0, 0, Durin::ERHIBindingType::Texture, 0, 1},
					{0, 1, Durin::ERHIBindingType::Sampler, 0, 1},
					{0, 2, Durin::ERHIBindingType::BufferUAV, 0, 1}},
				{1, 1, 1});
			ASSERT_TRUE(WriteShader);
			ASSERT_TRUE(SampleShader);
			auto MakePipeline = [](Durin::FRHIShader* Shader) {
				Durin::FComputePipelineStateInitializer Initializer;
				Initializer.ComputeShader = Shader;
				return Durin::GDynamicRHI->RHICreateComputePipelineState(
					"MetalImageCompute", Initializer);
			};
			auto WritePipeline = MakePipeline(WriteShader.GetReference());
			auto SamplePipeline = MakePipeline(SampleShader.GetReference());
			ASSERT_TRUE(WritePipeline);
			ASSERT_TRUE(SamplePipeline);
			const Durin::FRHIShaderParameterResource WriteParameter{
				.Resource = StorageView.GetReference(), .SetIndex = 0,
				.BindingIndex = 0, .Type = Durin::ERHIBindingType::StorageImage};
			const std::array SampleParameters{
				Durin::FRHIShaderParameterResource{.Resource = SampledView.GetReference(),
					.SetIndex = 0, .BindingIndex = 0,
					.Type = Durin::ERHIBindingType::Texture},
				Durin::FRHIShaderParameterResource{.Resource = Sampler.GetReference(),
					.SetIndex = 0, .BindingIndex = 1,
					.Type = Durin::ERHIBindingType::Sampler},
				Durin::FRHIShaderParameterResource{.Resource = BufferView.GetReference(),
					.SetIndex = 0, .BindingIndex = 2,
					.Type = Durin::ERHIBindingType::BufferUAV}};
			const std::string DrawSource = "#include <metal_stdlib>\n"
				"using namespace metal;\n"
				"struct VertexOut { float4 position [[position]]; float2 uv; };\n"
				"vertex VertexOut vertexMain(uint id [[vertex_id]]) { "
				"float2 p[3] = {float2(-1,-1),float2(3,-1),float2(-1,3)}; "
				"VertexOut o; o.position=float4(p[id],0,1); "
				"o.uv=(p[id]+1)*0.5; return o; }\n"
				"fragment float4 fragmentMain(VertexOut input [[stage_in]], "
				"texture2d<float, access::sample> image [[texture(0)]], "
				"sampler pointSampler [[sampler(0)]], "
				"constant float4& factors [[buffer(0)]]) "
				"{ return float4(image.sample(pointSampler, input.uv).rgb * factors.x * factors.y, 1); }\n";
			Durin::FByteBuffer DrawCode;
			for (char Character : DrawSource) DrawCode.push_back(std::byte(Character));
			auto MakeDrawShader = [&](const char* Entry,
				Durin::EShaderFrequency Frequency,
				std::vector<Durin::FMetalShaderBinding> Bindings) {
				auto Desc = Durin::FMetalShaderFixture::Create(Entry,
					Frequency, DrawCode);
				Desc.Target = Durin::MetalShaderTarget;
				Desc.CodeFormat = Durin::EShaderCodeFormat::MslSource;
				Desc.SetEntryPoint(Entry);
				Desc.Bindings = std::move(Bindings);
				Desc.RemapIdentity = Durin::ComputeMetalBindingRemapIdentity(
					Frequency, Desc.Bindings);
				return Durin::GDynamicRHI->RHICreateShader(Durin::FinalizeMetalFixture(Desc).value());
			};
			auto DrawVertex = MakeDrawShader("vertexMain",
				Durin::EShaderFrequency::Vertex, {});
			auto DrawFragment = MakeDrawShader("fragmentMain",
				Durin::EShaderFrequency::Fragment,
				{{0, 0, Durin::ERHIBindingType::Texture, 0, 1},
					{0, 1, Durin::ERHIBindingType::Sampler, 0, 1},
					{0, 2, Durin::ERHIBindingType::UniformBuffer, 0, 1}});
			ASSERT_TRUE(DrawVertex);
			ASSERT_TRUE(DrawFragment);
			auto Declaration = Durin::GDynamicRHI->RHICreateVertexDeclaration({});
			ASSERT_TRUE(Declaration);
			auto ColorDesc = Durin::FRHITextureCreateDesc::Create2D(
				"Metal sampled color", 4, 4, Durin::EPixelFormat::RGBA8_UNORM);
			ColorDesc.SetFlags(Durin::ETextureCreateFlags::RenderTargetable
				| Durin::ETextureCreateFlags::CPUReadback);
			auto ColorResult = Durin::GDynamicRHI->RHICreateTexture(
				Commands, ColorDesc);
			ASSERT_TRUE(ColorResult);
			auto Color = std::move(ColorResult);
			Durin::FRHIRenderPassInfo Pass;
			Pass.RenderTargetLayout.NumColorRenderTargets = 1;
			Pass.RenderTargetLayout.ColorAttachments[0].RenderTarget.Format =
				Durin::EPixelFormat::RGBA8_UNORM;
			Pass.ColorRenderTargets[0] = Color.GetReference();
			Pass.ColorClearValues[0] = Durin::FClearValueBinding(0, 1, 0, 1);
			Durin::FGraphicsPipelineStateInitializer DrawInitializer;
			DrawInitializer.BoundShaders = {DrawVertex.GetReference(),
				DrawFragment.GetReference()};
			DrawInitializer.VertexDeclaration = Declaration.GetReference();
			DrawInitializer.RenderTargetLayout = Pass.RenderTargetLayout;
			DrawInitializer.RasterizerState = Durin::RHICreateRasterizerState({.CullMode = Durin::ERHICullMode::None});
			auto DrawPipeline = Durin::GDynamicRHI->RHICreateGraphicsPipelineState(
				"MetalSampledDraw", DrawInitializer);
			ASSERT_TRUE(DrawPipeline);
			const float Factor[4] = {0.5f, 0.5f, 0, 0};
			auto UniformDesc = Durin::FRHIBufferCreateDesc::Create(
				"Metal fragment uniform", sizeof(Factor), sizeof(Factor),
				Durin::EBufferUsageFlags::UniformBuffer);
			UniformDesc.InitialData = {.Data = Factor, .Size = sizeof(Factor)};
			auto UniformResult = Durin::GDynamicRHI->RHICreateBuffer(
				Commands, UniformDesc);
			ASSERT_TRUE(UniformResult);
			auto Uniform = std::move(UniformResult);
			const Durin::FRHIBufferViewDesc UniformViewDesc{.Offset = 0,
				.Size = sizeof(Factor), .Type = Durin::ERHIBufferViewType::Uniform};
			auto UniformView = Durin::GDynamicRHI->RHICreateUniformBufferView(
				Uniform.GetReference(), UniformViewDesc);
			ASSERT_TRUE(UniformView);
			const std::array DrawParameters{
				Durin::FRHIShaderParameterResource{
					.Resource = SampledView.GetReference(), .SetIndex = 0,
					.BindingIndex = 0, .Type = Durin::ERHIBindingType::Texture},
				Durin::FRHIShaderParameterResource{
					.Resource = Sampler.GetReference(), .SetIndex = 0,
					.BindingIndex = 1, .Type = Durin::ERHIBindingType::Sampler},
				Durin::FRHIShaderParameterResource{
					.Resource = UniformView.GetReference(), .SetIndex = 0,
					.BindingIndex = 2, .Type = Durin::ERHIBindingType::UniformBuffer}};
			const auto Signal = Commands.BeginGPUSubmission(
				{.Queue = Durin::GDynamicRHI->RHIGetQueueCapabilities().Graphics});
			Commands.SwitchPipeline(Durin::ERHIPipeline::Graphics);
			Commands.BeginDiagnosticRegion("WriteSampleDraw");
			Commands.TransitionInternal({Texture.GetReference(),
				Durin::ERHIAccess::Discard, Durin::ERHIAccess::ComputeShaderReadWrite});
			Commands.SetComputePipelineState(*WritePipeline);
			Commands.SetShaderParameters(WriteShader.GetReference(),
				std::span(&WriteParameter, 1));
			Commands.Dispatch(1, 1, 1);
			Commands.TransitionInternal({Texture.GetReference(),
				Durin::ERHIAccess::ComputeShaderReadWrite, Durin::ERHIAccess::ComputeShaderRead});
			Commands.TransitionInternal({Buffer.GetReference(),
				Durin::ERHIAccess::Discard, Durin::ERHIAccess::ComputeShaderReadWrite});
			Commands.SetComputePipelineState(*SamplePipeline);
			Commands.SetShaderParameters(SampleShader.GetReference(), SampleParameters);
			Commands.Dispatch(1, 1, 1);
			Commands.TransitionInternal({Texture.GetReference(),
				Durin::ERHIAccess::ComputeShaderRead, Durin::ERHIAccess::GraphicsShaderRead});
			Commands.Transition({Pass.ColorRenderTargets[0],
				Durin::ERHIAccess::Discard, Durin::ERHIAccess::ColorAttachmentReadWrite});
			Commands.BeginRenderPass(Pass, "MetalSampledDraw");
			Commands.SetGraphicsPipelineState(*DrawPipeline);
			Commands.SetShaderParameters(DrawFragment.GetReference(), DrawParameters);
			Commands.Draw({.VertexCount = 3});
			Commands.EndRenderPass();
			auto ColorRead = Commands.EnqueueTextureReadback(Color.GetReference());
			Commands.EndDiagnosticRegion();
			Commands.EndGPUSubmission();
			Commands.ImmediateFlush(Durin::EImmediateFlushType::FlushRHIThread,
				Durin::ERHISubmitFlags::SubmitToGPU);
			ASSERT_EQ(Durin::GDynamicRHI->RHIWaitForCompletion(
				Signal, 1'000'000'000), Durin::ERHIGPUWaitResult::Complete);
			const auto* Value = static_cast<const uint32_t*>(
				static_cast<Durin::FMetalBuffer*>(Buffer.GetReference())
					->GetHandle()->contents());
			ASSERT_NE(Value, nullptr);
			EXPECT_EQ(*Value, 255u);
			Durin::FByteBuffer Pixels;
			ASSERT_TRUE(Durin::GDynamicRHI->RHIReadTexture2D(
				Commands, Texture.GetReference(), 0, 0, Pixels));
			ASSERT_EQ(Pixels.size(), 64u);
			for (size_t Index = 0; Index < Pixels.size(); Index += 4)
			{
				EXPECT_EQ(Pixels[Index], std::byte{255});
				EXPECT_EQ(Pixels[Index + 1], std::byte{0});
				EXPECT_EQ(Pixels[Index + 2], std::byte{0});
				EXPECT_EQ(Pixels[Index + 3], std::byte{255});
			}
			ASSERT_TRUE(ColorRead->TakePixels(Pixels));
			ASSERT_EQ(Pixels.size(), 64u);
			for (size_t Index = 0; Index < Pixels.size(); Index += 4)
			{
				EXPECT_EQ(Pixels[Index], std::byte{64});
				EXPECT_EQ(Pixels[Index + 1], std::byte{0});
				EXPECT_EQ(Pixels[Index + 2], std::byte{0});
				EXPECT_EQ(Pixels[Index + 3], std::byte{255});
			}
		});
	}
}

TEST(FMetalRHITextureTests, CppViewAndSourceSurvivePoolDrainWithDelayedNativeWork)
{
	FScopedEnvironmentVariable Backend("DURIN_RHI_BACKEND", "metal");
	for (const char* Mode : {"inline", "threaded"})
	{
		SCOPED_TRACE(Mode);
		FScopedEnvironmentVariable Execution("DURIN_RHI_EXECUTION", Mode);
		__weak id<MTLTexture> SourceNative = nil;
		__weak id<MTLTexture> ViewNative = nil;
		@autoreleasepool
		{
			Durin::Testing::FScopedRHIEnvironment DeviceScope(Durin::ERHIInitializationMode::Headless);
			::Durin::Testing::RunOnRHIRenderingThreadForTests([&] {
				auto& Commands = Durin::FRHICommandListImmediate::Get();
				using FMetalSRV = Durin::TMetalShaderView<Durin::FRHIShaderResourceView>;
				auto Desc = Durin::FRHITextureCreateDesc::Create2D(
					"Metal retained source", 4, 4, Durin::EPixelFormat::RGBA8_UNORM);
				Desc.SetNumMips(2).SetFlags(Durin::ETextureCreateFlags::ShaderResource
					| Durin::ETextureCreateFlags::CPUReadback);
				const auto FirstMip = Durin::FRHIViewDesc::CreateTextureSRV().SetMipLevel(0);
				std::optional<Durin::FRHITextureViewCache> Cache(std::in_place);
				Durin::TRefCountPtr<Durin::FRHIView> View;
				NS::SharedPtr<MTL::CommandQueue> Queue;
				NS::SharedPtr<MTL::CommandBuffer> Command;
				NS::SharedPtr<MTL::SharedEvent> Event;
				NS::SharedPtr<MTL::Buffer> Readback;
				std::array<uint8_t, 64> Pattern;
				for (size_t Index = 0; Index < Pattern.size(); ++Index)
					Pattern[Index] = static_cast<uint8_t>(Index * 7 + 3);
				@autoreleasepool
				{
					auto Texture = Durin::GDynamicRHI->RHICreateTexture(Commands, Desc);
					ASSERT_TRUE(Texture);
					View = Cache->GetOrCreateShaderView(Commands, Texture.GetReference(), FirstMip);
					ASSERT_TRUE(View);
					EXPECT_EQ(View.GetReference(), Cache->GetOrCreateShaderView(Commands, Texture.GetReference(),
						Durin::FRHIViewDesc::CreateTextureSRV().SetMipRange(0, 1)).GetReference());
					auto Other = Cache->GetOrCreateShaderView(Commands, Texture.GetReference(),
						Durin::FRHIViewDesc::CreateTextureSRV().SetMipLevel(1));
					ASSERT_TRUE(Other);
					EXPECT_EQ(static_cast<FMetalSRV*>(Other.GetReference())->GetHandle()->width(), 2u);
					SourceNative = (__bridge id<MTLTexture>)static_cast<void*>(
						static_cast<Durin::FMetalTexture*>(Texture.GetReference())->GetHandle());
					auto* NativeView = static_cast<FMetalSRV*>(View.GetReference())->GetHandle();
					EXPECT_EQ(NativeView->width(), 4u);
					ViewNative = (__bridge id<MTLTexture>)static_cast<void*>(NativeView);
					Commands.UpdateTexture2D(Texture.GetReference(),
						0, 0, {0, 0, 0, 0, 4, 4}, 16, std::as_bytes(std::span{Pattern}));
					Commands.TransitionInternal({Texture.GetReference(), {Durin::ERHITextureAspect::Color, 0, 1, 0, 1},
						Durin::ERHIAccess::TransferWrite, Durin::ERHIAccess::GraphicsShaderRead});
					// Finish the public upload before using a separate native qualification queue.
					Commands.BlockUntilGPUIdle();
					Commands.ImmediateFlush(Durin::EImmediateFlushType::FlushRHIThread);
					auto* Device = NativeView->device();
					Queue = NS::TransferPtr(Device->newCommandQueue());
					Event = NS::TransferPtr(Device->newSharedEvent());
					Readback = NS::TransferPtr(Device->newBuffer(64, MTL::ResourceStorageModeShared));
					ASSERT_TRUE(Queue);
					ASSERT_TRUE(Event);
					ASSERT_TRUE(Readback);
					Command = NS::RetainPtr(Queue->commandBuffer());
					ASSERT_TRUE(Command);
					Command->encodeWait(Event.get(), 1);
					auto Encoder = NS::RetainPtr(Command->blitCommandEncoder());
					ASSERT_TRUE(Encoder);
					Encoder->copyFromTexture(NativeView, 0, 0, MTL::Origin::Make(0, 0, 0),
						MTL::Size::Make(4, 4, 1), Readback.get(), 0, 16, 64);
					Encoder->endEncoding();
					Texture = nullptr;
				}
				ASSERT_TRUE(View->GetTexture());
				EXPECT_NE(SourceNative, nil);
				EXPECT_NE(ViewNative, nil);
				struct FSignalOnExit
				{
					MTL::SharedEvent* Event;
					~FSignalOnExit() { Event->setSignaledValue(1); }
				} SignalOnExit{Event.get()};
				Command->commit();
				@autoreleasepool
				{
					auto Replacement = Durin::GDynamicRHI->RHICreateTexture(Commands, Desc);
					auto Fresh = Cache->GetOrCreateShaderView(Commands, Replacement.GetReference(), FirstMip);
					ASSERT_TRUE(Fresh);
					EXPECT_EQ(Fresh->GetTexture(), Replacement.GetReference());
					EXPECT_NE(static_cast<FMetalSRV*>(Fresh.GetReference())->GetHandle(),
						static_cast<FMetalSRV*>(View.GetReference())->GetHandle());
					Cache.reset();
					View = nullptr;
					Commands.ImmediateFlush(Durin::EImmediateFlushType::FlushRHIThread,
						Durin::ERHISubmitFlags::DeleteResources);
				}
				// The real GPU wait keeps work outstanding across both caller and pool release.
				EXPECT_NE(Command->status(), MTL::CommandBufferStatusCompleted);
				EXPECT_NE(SourceNative, nil);
				EXPECT_NE(ViewNative, nil);
				Event->setSignaledValue(1);
				Command->waitUntilCompleted();
				ASSERT_EQ(Command->status(), MTL::CommandBufferStatusCompleted);
				ASSERT_NE(Readback->contents(), nullptr);
				EXPECT_EQ(std::memcmp(Readback->contents(), Pattern.data(), Pattern.size()), 0);
				Command.reset();
				Queue.reset();
			});
		}
		EXPECT_EQ(SourceNative, nil);
		EXPECT_EQ(ViewNative, nil);
	}
}

TEST(FMetalRHITextureTests, RecordedBufferTextureRoundTripCompletesOnGPU)
{
	@autoreleasepool
	{
		FScopedEnvironmentVariable Backend("DURIN_RHI_BACKEND", "metal");
		for (const char* Mode : {"inline", "threaded"})
		{
			SCOPED_TRACE(Mode);
			FScopedEnvironmentVariable Execution("DURIN_RHI_EXECUTION", Mode);
			Durin::Testing::FScopedRHIEnvironment DeviceScope(Durin::ERHIInitializationMode::Headless);
			::Durin::Testing::RunOnRHIRenderingThreadForTests([&] {
				auto& Commands = Durin::FRHICommandListImmediate::Get();
				constexpr uint32_t Width = 16;
				constexpr uint32_t Height = 16;
				constexpr uint32_t ByteCount = Width * Height * 4;
				uint8_t Pattern[ByteCount];
				for (uint32_t Index = 0; Index < ByteCount; ++Index)
					Pattern[Index] = static_cast<uint8_t>(Index * 13 + 7);
				auto TextureDesc = Durin::FRHITextureCreateDesc::Create2D(
					"Metal transfer texture", Width, Height, Durin::EPixelFormat::RGBA8_UNORM);
				TextureDesc.SetFlags(Durin::ETextureCreateFlags::SourceCopy
					| Durin::ETextureCreateFlags::DestinationCopy
					| Durin::ETextureCreateFlags::CPUReadback);
				ASSERT_TRUE(Durin::GDynamicRHI->RHIIsTextureSupported(TextureDesc));
				auto UnsupportedDesc = TextureDesc;
				UnsupportedDesc.AddFlags(Durin::ETextureCreateFlags::DepthStencilTargetable);
				EXPECT_FALSE(Durin::GDynamicRHI->RHIIsTextureSupported(UnsupportedDesc));
				EXPECT_DEATH((void)Durin::GDynamicRHI->RHICreateTexture(Commands, UnsupportedDesc), "RHI terminal failure");
				auto FirstTextureResult = Durin::GDynamicRHI->RHICreateTexture(Commands, TextureDesc);
				auto SecondTextureResult = Durin::GDynamicRHI->RHICreateTexture(Commands, TextureDesc);
				ASSERT_TRUE(FirstTextureResult);
				ASSERT_TRUE(SecondTextureResult);
				auto FirstTexture = std::move(FirstTextureResult);
				auto SecondTexture = std::move(SecondTextureResult);
				const Durin::FRHITextureViewDesc ViewDesc{
					.Usage = Durin::ERHITextureViewUsage::TransferSource,
					.Dimension = Durin::ERHITextureViewDimension::Texture2D,
					.Format = Durin::EPixelFormat::RGBA8_UNORM,
					.Range = {Durin::ERHITextureAspect::Color, 0, 1, 0, 1}};
				ASSERT_TRUE(Durin::IsTextureViewDescValid(FirstTexture.GetReference(), ViewDesc));
				auto SampledViewDesc = ViewDesc;
				SampledViewDesc.Usage = Durin::ERHITextureViewUsage::Sampled;
				EXPECT_FALSE(Durin::IsTextureViewDescValid(FirstTexture.GetReference(), SampledViewDesc));
				auto SourceDesc = Durin::FRHIBufferCreateDesc::Create("Texture source", ByteCount, 1,
					Durin::EBufferUsageFlags::SourceCopy);
				SourceDesc.InitialData = {.Data = Pattern, .Size = ByteCount};
				const auto DestinationDesc = Durin::FRHIBufferCreateDesc::Create("Texture readback", ByteCount, 1,
					Durin::EBufferUsageFlags::DestinationCopy | Durin::EBufferUsageFlags::KeepCPUAccessible);
				auto SourceResult = Durin::GDynamicRHI->RHICreateBuffer(Commands, SourceDesc);
				auto DestinationResult = Durin::GDynamicRHI->RHICreateBuffer(Commands, DestinationDesc);
				ASSERT_TRUE(SourceResult);
				ASSERT_TRUE(DestinationResult);
				auto Source = std::move(SourceResult);
				auto Destination = std::move(DestinationResult);
				const Durin::FRHIBufferTextureCopyRegion BufferRegion{
					.TextureExtent = {.Width = Width, .Height = Height, .Depth = 1}};
				const Durin::FRHITextureCopyRegion TextureRegion{
					.Extent = {.Width = Width, .Height = Height, .Depth = 1}};
				const auto Signal = Commands.BeginGPUSubmission(
					{.Queue = Durin::GDynamicRHI->RHIGetQueueCapabilities().Graphics});
				Commands.InitializeTexture(FirstTexture.GetReference());
				Commands.InitializeTexture(SecondTexture.GetReference());
				TransitionCopyTexture(Commands, FirstTexture.GetReference(), BufferRegion, Durin::ERHIAccess::TransferWrite);
				Commands.CopyBufferToTexture(Source.GetReference(), FirstTexture.GetReference(),
					{&BufferRegion, 1});
				TransitionCopyTexture(Commands, SecondTexture.GetReference(), BufferRegion, Durin::ERHIAccess::TransferWrite);
				TransitionCopyTexture(Commands, FirstTexture.GetReference(), BufferRegion, Durin::ERHIAccess::TransferRead);
				Commands.CopyTexture(FirstTexture.GetReference(), SecondTexture.GetReference(),
					{&TextureRegion, 1});
				PrepareCopyDestination(Commands, Destination.GetReference());
				TransitionCopyTexture(Commands, SecondTexture.GetReference(), BufferRegion, Durin::ERHIAccess::TransferRead);
				Commands.CopyTextureToBuffer(SecondTexture.GetReference(), Destination.GetReference(),
					{&BufferRegion, 1});
				auto AsyncReadback = Commands.EnqueueTextureReadback(
					SecondTexture.GetReference());
				Commands.EndGPUSubmission();
				Source = nullptr;
				FirstTexture = nullptr;
				Commands.ImmediateFlush(Durin::EImmediateFlushType::FlushRHIThread,
					Durin::ERHISubmitFlags::SubmitToGPU);
				ASSERT_EQ(Durin::GDynamicRHI->RHIWaitForCompletion(Signal, 1'000'000'000),
					Durin::ERHIGPUWaitResult::Complete);
				ASSERT_EQ(AsyncReadback->GetState(), Durin::ERHITextureReadbackState::Ready);
				Durin::FByteBuffer AsyncPixels;
				ASSERT_TRUE(AsyncReadback->TakePixels(AsyncPixels));
				ASSERT_EQ(AsyncPixels.size(), ByteCount);
				EXPECT_EQ(std::memcmp(AsyncPixels.data(), Pattern, ByteCount), 0);
				const auto* Bytes = static_cast<const uint8_t*>(
					static_cast<Durin::FMetalBuffer*>(Destination.GetReference())->GetHandle()->contents());
				ASSERT_NE(Bytes, nullptr);
				EXPECT_EQ(std::memcmp(Bytes, Pattern, ByteCount), 0);
				auto ReadbackAllocations = [] {
					const auto Stats = Durin::GDynamicRHI->RHIGetDiagnosticSnapshot();
					return Stats.Memory.Classes[static_cast<uint32_t>(Durin::ERHIMemoryAllocationClass::TransferReadback)].AllocationCount;
				};
				const auto BeforeBlockingRead = ReadbackAllocations();
				Durin::FByteBuffer Readback;
				ASSERT_TRUE(Durin::GDynamicRHI->RHIReadTexture2D(
					Commands, SecondTexture.GetReference(), 0, 0, Readback));
				ASSERT_EQ(Readback.size(), ByteCount);
				EXPECT_EQ(std::memcmp(Readback.data(), Pattern, ByteCount), 0);
				EXPECT_EQ(ReadbackAllocations(), BeforeBlockingRead);
				SecondTexture = nullptr;
				Destination = nullptr;
			});
		}
	}
}

TEST(FMetalRHITextureTests, RecordedColorClearIsReadableAfterGPUCompletion)
{
	@autoreleasepool
	{
		FScopedEnvironmentVariable Backend("DURIN_RHI_BACKEND", "metal");
		FScopedEnvironmentVariable Execution("DURIN_RHI_EXECUTION", "threaded");
		Durin::Testing::FScopedRHIEnvironment DeviceScope(Durin::ERHIInitializationMode::Headless);
		::Durin::Testing::RunOnRHIRenderingThreadForTests([&] {
			auto& Commands = Durin::FRHICommandListImmediate::Get();
			constexpr uint32_t Width = 8;
			constexpr uint32_t Height = 8;
			auto Desc = Durin::FRHITextureCreateDesc::Create2D(
				"Metal color clear", Width, Height, Durin::EPixelFormat::RGBA8_UNORM);
			Desc.SetFlags(Durin::ETextureCreateFlags::RenderTargetable
				| Durin::ETextureCreateFlags::CPUReadback);
			ASSERT_TRUE(Durin::GDynamicRHI->RHIIsTextureSupported(Desc));
			auto Created = Durin::GDynamicRHI->RHICreateTexture(Commands, Desc);
			ASSERT_TRUE(Created);
			auto Texture = std::move(Created);
			Durin::FRHIRenderPassInfo Pass;
			Pass.RenderTargetLayout.NumColorRenderTargets = 1;
			Pass.RenderTargetLayout.ColorAttachments[0].RenderTarget.Format =
				Durin::EPixelFormat::RGBA8_UNORM;
			Pass.ColorRenderTargets[0] = Texture.GetReference();
			Pass.ColorClearValues[0] = Durin::FClearValueBinding(0.0f, 1.0f, 0.0f, 1.0f);
			ASSERT_TRUE(Pass.RenderTargetLayout.IsValid());
			const auto Signal = Commands.BeginGPUSubmission(
				{.Queue = Durin::GDynamicRHI->RHIGetQueueCapabilities().Graphics});
			Commands.SwitchPipeline(Durin::ERHIPipeline::Graphics);
			Commands.Transition({Pass.ColorRenderTargets[0],
				Durin::ERHIAccess::Discard, Durin::ERHIAccess::ColorAttachmentReadWrite});
			Commands.BeginRenderPass(Pass, "MetalColorClear");
			Commands.EndRenderPass();
			Commands.EndGPUSubmission();
			Commands.ImmediateFlush(Durin::EImmediateFlushType::FlushRHIThread,
				Durin::ERHISubmitFlags::SubmitToGPU);
			ASSERT_EQ(Durin::GDynamicRHI->RHIWaitForCompletion(Signal, 1'000'000'000),
				Durin::ERHIGPUWaitResult::Complete);
			Durin::FByteBuffer Pixels;
			ASSERT_TRUE(Durin::GDynamicRHI->RHIReadTexture2D(
				Commands, Texture.GetReference(), 0, 0, Pixels));
			ASSERT_EQ(Pixels.size(), Width * Height * 4);
			for (size_t Index = 0; Index < Pixels.size(); Index += 4)
			{
			EXPECT_EQ(Pixels[Index], std::byte{0});
			EXPECT_EQ(Pixels[Index + 1], std::byte{255});
			EXPECT_EQ(Pixels[Index + 2], std::byte{0});
			EXPECT_EQ(Pixels[Index + 3], std::byte{255});
			}
			Texture = nullptr;
		});
	}
}

TEST(FMetalRHITextureTests, CubeColorAttachmentsPreserveAllSixFaces)
{
	using namespace Durin;
	FScopedEnvironmentVariable Backend("DURIN_RHI_BACKEND", "metal");
	Testing::FScopedRHIEnvironment DeviceScope(ERHIInitializationMode::Headless);
	Testing::RunOnRHIRenderingThreadForTests([] {
		auto& Commands = FRHICommandListImmediate::Get();
		auto Desc = FRHITextureCreateDesc::CreateCube("Cube face clears").SetExtent(8)
			.SetFormat(EPixelFormat::RGBA8_UNORM)
			.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::CPUReadback);
		ASSERT_TRUE(GDynamicRHI->RHIIsTextureSupported(Desc));
		auto Cube = GDynamicRHI->RHICreateTexture(Commands, Desc);
		Desc.SetNumMips(2);
		EXPECT_FALSE(GDynamicRHI->RHIIsTextureSupported(Desc));

		FRHIRenderPassInfo Pass;
		Pass.RenderTargetLayout.NumColorRenderTargets = 1;
		Pass.RenderTargetLayout.ColorAttachments[0].RenderTarget.Format = Cube->GetFormat();
		Pass.ColorRenderTargets[0] = Cube;
		Commands.SwitchPipeline(ERHIPipeline::Graphics);
		Commands.BeginGPUSubmission({.Queue = GDynamicRHI->RHIGetQueueCapabilities().Graphics});
		Commands.Transition({FRHITransitionInfo::Whole(Cube, ERHIAccess::Discard, ERHIAccess::ColorAttachmentReadWrite)});
		for (uint32 Face = 0; Face < TextureCubeFaceCount; ++Face)
		{
			const FRHITextureSubresourceRange Range{ERHITextureAspect::Color, 0, 1, Face, 1};
			Pass.ColorRenderTargetRanges[0] = Range;
			Pass.ColorClearValues[0] = FClearValueBinding(float(Face & 1), float((Face >> 1) & 1), float(Face >> 2), 1.f);
			Commands.BeginRenderPass(Pass, "ClearCubeFace");
			Commands.EndRenderPass();
		}
		Commands.EndGPUSubmission();
		Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
		for (uint32 Face = 0; Face < TextureCubeFaceCount; ++Face)
		{
			SCOPED_TRACE(Face);
			FByteBuffer Pixels;
			ASSERT_TRUE(GDynamicRHI->RHIReadTexture2D(Commands, Cube, 0, Face, Pixels));
			ASSERT_EQ(Pixels.size(), 8u * 8u * 4u);
			for (size_t Offset = 0; Offset < Pixels.size(); Offset += 4)
			{
				for (uint32 Channel = 0; Channel < 3; ++Channel)
					EXPECT_EQ(int(Pixels[Offset + Channel]), (Face & (1u << Channel)) ? 255 : 0);
				EXPECT_EQ(Pixels[Offset + 3], std::byte{255});
			}
		}
	});
}

TEST(FMetalRHIViewportTests, FirstPresentUnblocksEditorOnlyAfterDrawableSubmission)
{
	@autoreleasepool
	{
		FScopedEnvironmentVariable Backend("DURIN_RHI_BACKEND", "metal");
		Durin::Testing::FScopedRHIEnvironment DeviceScope(Durin::ERHIInitializationMode::Headless);
		FMetalQualificationLayer* Layer = [FMetalQualificationLayer layer];
		void* Handle = (__bridge void*)Layer;
		const Durin::FRHIPresentationTarget Target{.PlatformTarget =
			std::make_shared<Durin::FMacOSPresentationTarget>(Handle,
				reinterpret_cast<CA::MetalLayer*>(Handle))};
		::Durin::Testing::RunOnRHIRenderingThreadForTests([&] {
			Durin::FRHIViewportCreateInfo Info;
			Info.PresentationTarget = Target;
			Info.SizeX = 8;
			Info.SizeY = 8;
			auto Viewport = Durin::GDynamicRHI->RHICreateViewport(Info);
			ASSERT_TRUE(Viewport);
			using Durin::Profiling::EStartupMilestone;
			ASSERT_LT(Durin::Profiling::GetStartupMilestoneMilliseconds(
				EStartupMilestone::FirstPresent), 0.0);
			Durin::Profiling::ArmEditorShellFirstPresent();
			auto& Commands = Durin::FRHICommandListImmediate::Get();
			auto Present = [&](bool bPresent) {
				Commands.BeginDrawingViewport(Viewport.GetReference(), nullptr);
				Commands.EndDrawingViewport(Viewport.GetReference(), bPresent, false);
				Commands.BlockUntilGPUIdle();
				Commands.ImmediateFlush(Durin::EImmediateFlushType::FlushRHIThread);
			};
			Present(false);
			EXPECT_LT(Durin::Profiling::GetStartupMilestoneMilliseconds(
				EStartupMilestone::FirstPresent), 0.0);
			Present(true);
			EXPECT_EQ(Layer.SuccessfulAcquisitionCount, 1u);
			EXPECT_GE(Durin::Profiling::GetStartupMilestoneMilliseconds(
				EStartupMilestone::FirstPresent), 0.0);
		});
	}
}

TEST(FMetalRHIViewportTests, PresentationPolicyAppliesAtDrawingBoundaries)
{
	using namespace Durin;
	FScopedEnvironmentVariable Backend("DURIN_RHI_BACKEND", "metal");
	for (const auto InitialPolicy : {EViewportPresentationPolicy::FramePaced,
		EViewportPresentationPolicy::Unsynchronized, EViewportPresentationPolicy::BestEffort})
	{
		SCOPED_TRACE(static_cast<int>(InitialPolicy));
		FScopedEnvironmentVariable Execution("DURIN_RHI_EXECUTION", "threaded");
		@autoreleasepool
		{
			Durin::Testing::FScopedRHIEnvironment DeviceScope(Durin::ERHIInitializationMode::Headless);
			FMetalQualificationLayer* Layer = [FMetalQualificationLayer layer];
			Layer.opaque = YES;
			void* Handle = (__bridge void*)Layer;
			const FRHIPresentationTarget Target{.PlatformTarget =
				std::make_shared<FMacOSPresentationTarget>(Handle,
					reinterpret_cast<CA::MetalLayer*>(Handle))};
			::Durin::Testing::RunOnRHIRenderingThreadForTests([&] {
				FRHIViewportCreateInfo Info;
				Info.PresentationTarget = Target;
				Info.SizeX = 8;
				Info.SizeY = 8;
				Info.PresentationPolicy = InitialPolicy;
				auto Viewport = GDynamicRHI->RHICreateViewport(Info);
				ASSERT_TRUE(Viewport);
				const bool bInitialSync = InitialPolicy == EViewportPresentationPolicy::FramePaced;
				EXPECT_EQ(bool(Layer.displaySyncEnabled), bInitialSync);
				EXPECT_EQ(Layer.maximumDrawableCount, 2u);
				EXPECT_TRUE(Layer.opaque);
				const NSUInteger DrawableCountChanges = Layer.DrawableCountChangeCount;
				const auto InitialMode = bInitialSync ? EViewportPresentMode::Fifo : EViewportPresentMode::Immediate;
				EXPECT_EQ(Viewport->GetPresentMode(), InitialMode);
				const auto NextPolicy = bInitialSync ? EViewportPresentationPolicy::Unsynchronized
					: EViewportPresentationPolicy::FramePaced;
				Viewport->RequestPresentationPolicy(NextPolicy);
				EXPECT_EQ(Viewport->GetPresentMode(), InitialMode);
				EXPECT_EQ(bool(Layer.displaySyncEnabled), bInitialSync);
				auto& Commands = FRHICommandListImmediate::Get();
				Commands.BeginDrawingViewport(Viewport.GetReference(), nullptr);
				Commands.EndDrawingViewport(Viewport.GetReference(), false, bInitialSync);
				Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
				EXPECT_EQ(bool(Layer.displaySyncEnabled), !bInitialSync);
				EXPECT_EQ(Layer.maximumDrawableCount, 2u);
				EXPECT_TRUE(Layer.opaque);
				EXPECT_EQ(Layer.DrawableCountChangeCount, DrawableCountChanges);
				EXPECT_EQ(Viewport->GetPresentMode(), bInitialSync ? EViewportPresentMode::Immediate : EViewportPresentMode::Fifo);
				const NSUInteger SyncChanges = Layer.SyncChangeCount;
				Viewport->RequestPresentationPolicy(NextPolicy);
				Commands.BeginDrawingViewport(Viewport.GetReference(), nullptr);
				Commands.EndDrawingViewport(Viewport.GetReference(), false, bInitialSync);
				Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
				EXPECT_EQ(Layer.SyncChangeCount, SyncChanges);
				GDynamicRHI->RHIResizeViewport(Viewport.GetReference(), 12, 10, false);
				EXPECT_EQ(Layer.maximumDrawableCount, 2u);
				EXPECT_TRUE(Layer.opaque);
				EXPECT_EQ(Layer.DrawableCountChangeCount, DrawableCountChanges);
				// Present-only commands must apply requests too, without the legacy bool overriding policy.
				Viewport->RequestPresentationPolicy(InitialPolicy);
				Commands.EndDrawingViewport(Viewport.GetReference(), true, !bInitialSync);
				Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
				EXPECT_EQ(bool(Layer.displaySyncEnabled), bInitialSync);
				EXPECT_EQ(Viewport->GetPresentMode(), InitialMode);
				EXPECT_EQ(Layer.SyncChangeCount, SyncChanges + 1);
				EXPECT_EQ(Layer.maximumDrawableCount, 2u);
				EXPECT_TRUE(Layer.opaque);
				EXPECT_EQ(Layer.DrawableCountChangeCount, DrawableCountChanges);
				Viewport = nullptr;
			});
		}
	}
}

TEST(FMetalRHIViewportTests, LayerViewportClearsAndPresentsInBothExecutionModes)
{
	@autoreleasepool
	{
		FScopedEnvironmentVariable Backend("DURIN_RHI_BACKEND", "metal");
		for (const char* Mode : {"inline", "threaded"})
		{
			SCOPED_TRACE(Mode);
			FScopedEnvironmentVariable Execution("DURIN_RHI_EXECUTION", Mode);
			Durin::Testing::FScopedRHIEnvironment DeviceScope(Durin::ERHIInitializationMode::Headless);
			CAMetalLayer* Layer = [CAMetalLayer layer];
			Layer.opaque = YES;
			void* LayerHandle = (__bridge void*)Layer;
			const auto Target = Durin::FRHIPresentationTarget{.PlatformTarget =
				std::make_shared<Durin::FMacOSPresentationTarget>(LayerHandle,
					reinterpret_cast<CA::MetalLayer*>(LayerHandle))};
			::Durin::Testing::RunOnRHIRenderingThreadForTests([&] {
				Durin::FRHIViewportCreateInfo Info;
				Info.PresentationTarget = Target;
				Info.SizeX = 8;
				Info.SizeY = 8;
				Info.PreferredPixelFormat = Durin::EPixelFormat::SBGRA8_UNORM;
				auto MissingLayerInfo = Info;
				MissingLayerInfo.PresentationTarget.PlatformTarget =
					std::make_shared<Durin::FMacOSPresentationTarget>(LayerHandle, nullptr);
				EXPECT_FALSE(Durin::GDynamicRHI->RHICreateViewport(MissingLayerInfo));
				MissingLayerInfo.PresentationTarget.PlatformTarget =
					std::make_shared<Durin::FNativePresentationTarget>(LayerHandle);
				EXPECT_FALSE(Durin::GDynamicRHI->RHICreateViewport(MissingLayerInfo));
				auto Viewport = Durin::GDynamicRHI->RHICreateViewport(Info);
				ASSERT_TRUE(Viewport);
				EXPECT_EQ(Layer.maximumDrawableCount, 2u);
				EXPECT_TRUE(Layer.opaque);
				id<CAMetalDrawable> Probe = [Layer nextDrawable];
				ASSERT_NE(Probe, nil);
				Probe = nil;
				auto BackBuffer = Durin::GDynamicRHI->RHIGetViewportBackBuffer(
					Viewport.GetReference());
				ASSERT_TRUE(BackBuffer);
				EXPECT_EQ(BackBuffer->GetFormat(), Durin::EPixelFormat::SBGRA8_UNORM);
				auto& Commands = Durin::FRHICommandListImmediate::Get();
				Durin::FRHIRenderPassInfo Pass;
				Pass.RenderTargetLayout.NumColorRenderTargets = 1;
				Pass.RenderTargetLayout.ColorAttachments[0].RenderTarget.Format =
					BackBuffer->GetFormat();
				Pass.ColorRenderTargets[0] = BackBuffer.GetReference();
				Pass.ColorClearValues[0] = Durin::FClearValueBinding(1, 0, 0, 1);
				Commands.SwitchPipeline(Durin::ERHIPipeline::Graphics);
				Commands.BeginDrawingViewport(Viewport.GetReference(), nullptr);
				Commands.Transition({Pass.ColorRenderTargets[0],
					Durin::ERHIAccess::Discard, Durin::ERHIAccess::ColorAttachmentReadWrite});
				Commands.BeginRenderPass(Pass, "MetalViewportClear");
				Commands.EndRenderPass();
				Commands.Transition({Pass.ColorRenderTargets[0],
					Durin::ERHIAccess::ColorAttachmentReadWrite, Durin::ERHIAccess::Present});
				Commands.EndDrawingViewport(Viewport.GetReference(), true, false);
				Commands.ImmediateFlush(Durin::EImmediateFlushType::FlushRHIThread,
					Durin::ERHISubmitFlags::SubmitToGPU);
				Durin::FByteBuffer Pixels;
				ASSERT_TRUE(Durin::GDynamicRHI->RHIReadTexture2D(
					Commands, BackBuffer.GetReference(), 0, 0, Pixels));
				ASSERT_EQ(Pixels.size(), 8u * 8u * 4u);
				for (size_t Index = 0; Index < Pixels.size(); Index += 4)
				{
					EXPECT_EQ(Pixels[Index], std::byte{0});
					EXPECT_EQ(Pixels[Index + 1], std::byte{0});
					EXPECT_EQ(Pixels[Index + 2], std::byte{255});
					EXPECT_EQ(Pixels[Index + 3], std::byte{255});
				}
				Durin::GDynamicRHI->RHIResizeViewport(Viewport.GetReference(), 12, 10, false);
				EXPECT_EQ(Layer.maximumDrawableCount, 2u);
				EXPECT_TRUE(Layer.opaque);
				auto Resized = Durin::GDynamicRHI->RHIGetViewportBackBuffer(
					Viewport.GetReference());
				ASSERT_TRUE(Resized);
				EXPECT_EQ(Resized->GetSizeX(), 12u);
				EXPECT_EQ(Resized->GetSizeY(), 10u);
				Pass.ColorRenderTargets[0] = Resized.GetReference();
				Pass.ColorClearValues[0] = Durin::FClearValueBinding(0, 1, 0, 1);
				const auto ResizedSignal = Commands.BeginGPUSubmission(
					{.Queue = Durin::GDynamicRHI->RHIGetQueueCapabilities().Graphics});
				Commands.Transition({Pass.ColorRenderTargets[0],
					Durin::ERHIAccess::Discard, Durin::ERHIAccess::ColorAttachmentReadWrite});
				Commands.BeginRenderPass(Pass, "MetalResizedViewportClear");
				Commands.EndRenderPass();
				Commands.Transition({Pass.ColorRenderTargets[0],
					Durin::ERHIAccess::ColorAttachmentReadWrite, Durin::ERHIAccess::Present});
				Commands.EndGPUSubmission();
				Commands.BeginDrawingViewport(Viewport.GetReference(), nullptr);
				Commands.EndDrawingViewport(Viewport.GetReference(), true, false);
				Commands.ImmediateFlush(Durin::EImmediateFlushType::FlushRHIThread,
					Durin::ERHISubmitFlags::SubmitToGPU);
				ASSERT_EQ(Durin::GDynamicRHI->RHIWaitForCompletion(
					ResizedSignal, 1'000'000'000), Durin::ERHIGPUWaitResult::Complete);
				Pixels.clear();
				ASSERT_TRUE(Durin::GDynamicRHI->RHIReadTexture2D(
					Commands, Resized.GetReference(), 0, 0, Pixels));
				ASSERT_EQ(Pixels.size(), 12u * 10u * 4u);
				for (size_t Index = 0; Index < Pixels.size(); Index += 4)
				{
					EXPECT_EQ(Pixels[Index], std::byte{0});
					EXPECT_EQ(Pixels[Index + 1], std::byte{255});
					EXPECT_EQ(Pixels[Index + 2], std::byte{0});
					EXPECT_EQ(Pixels[Index + 3], std::byte{255});
				}
				Durin::GDynamicRHI->RHIResizeViewport(Viewport.GetReference(), 0, 0, false);
				EXPECT_EQ(Durin::GDynamicRHI->RHIGetViewportBackBuffer(
					Viewport.GetReference())->GetSizeX(), 12u);
				Resized = nullptr;
				BackBuffer = nullptr;
				Viewport = nullptr;
				auto RecreatedViewport = Durin::GDynamicRHI->RHICreateViewport(Info);
				ASSERT_TRUE(RecreatedViewport);
				EXPECT_EQ(Layer.maximumDrawableCount, 2u);
				EXPECT_TRUE(Layer.opaque);
				RecreatedViewport = nullptr;
			});
		}
	}
}

TEST(FMetalRHITextureTests, ProductionFallbackDescriptorsAdmitShaderOnlyUsage)
{
	@autoreleasepool
	{
		FScopedEnvironmentVariable Backend("DURIN_RHI_BACKEND", "metal");
		Durin::Testing::FScopedRHIEnvironment DeviceScope(Durin::ERHIInitializationMode::Headless);
		::Durin::Testing::RunOnRHIRenderingThreadForTests([&] {
			auto& Commands = Durin::FRHICommandListImmediate::Get();
			auto CubeDesc = Durin::FRHITextureCreateDesc::CreateCube("Metal fallback cube")
				.SetExtent(1)
				.SetFormat(Durin::EPixelFormat::RGBA8_UNORM)
				.SetFlags(Durin::ETextureCreateFlags::ShaderResource);
			ASSERT_TRUE(Durin::GDynamicRHI->RHIIsTextureSupported(CubeDesc));
			auto CubeResult = Durin::GDynamicRHI->RHICreateTexture(Commands, CubeDesc);
			ASSERT_TRUE(CubeResult);
			auto Cube = std::move(CubeResult);
			auto CubeView = Commands.CreateShaderResourceView(Cube.GetReference(), Durin::FRHIViewDesc::CreateTextureSRV());
			ASSERT_TRUE(CubeView);
			EXPECT_EQ(static_cast<Durin::TMetalShaderView<Durin::FRHIShaderResourceView>*>(CubeView.GetReference())
				->GetHandle()->textureType(), MTL::TextureTypeCube);
			const std::array<uint8_t, 4> Red{255, 0, 0, 255};
			const Durin::FUpdateTextureRegion2D Region(0, 0, 0, 0, 1, 1);
			const std::array<uint8_t, 4> Black{0, 0, 0, 255};
			for (uint32_t Face = 0; Face < 6; ++Face)
				Commands.UpdateTexture2D(Cube.GetReference(),
					0, Face, Region, 4, std::as_bytes(std::span(Face == 0 ? Red : Black)));
			Commands.TransitionInternal({Cube.GetReference(),
				Durin::ERHIAccess::TransferWrite, Durin::ERHIAccess::GraphicsShaderRead});
			auto ShadowDesc = Durin::FRHITextureCreateDesc::Create2DArray(
				"Metal fallback shadow")
				.SetExtent(1)
				.SetArraySize(3)
				.SetFormat(Durin::EPixelFormat::D32)
				.SetFlags(Durin::ETextureCreateFlags::ShaderResource);
			ASSERT_TRUE(Durin::GDynamicRHI->RHIIsTextureSupported(ShadowDesc));
			auto ShadowResult = Durin::GDynamicRHI->RHICreateTexture(
				Commands, ShadowDesc);
			ASSERT_TRUE(ShadowResult);
			auto Shadow = std::move(ShadowResult);
			auto ShadowView = Commands.CreateShaderResourceView(Shadow.GetReference(), Durin::FRHIViewDesc::CreateTextureSRV());
			ASSERT_TRUE(ShadowView);
			EXPECT_EQ(static_cast<Durin::TMetalShaderView<Durin::FRHIShaderResourceView>*>(ShadowView.GetReference())
				->GetHandle()->textureType(), MTL::TextureType2DArray);
			const std::string Source = "#include <metal_stdlib>\nusing namespace metal;\n"
				"kernel void sampleCube(texturecube<float, access::sample> cube [[texture(0)]], "
				"device float4* result [[buffer(0)]]) { "
				"constexpr sampler nearest(coord::normalized, filter::nearest); "
				"result[0] = cube.sample(nearest, float3(1,0,0)); }\n"
				"kernel void writeCubeFace(texture2d<float, access::write> face [[texture(0)]]) { "
				"face.write(float4(1,0,0,1), uint2(0,0)); }\n";
			Durin::FByteBuffer Code;
			for (char Character : Source) Code.push_back(std::byte(Character));
			auto ShaderDesc = Durin::FMetalShaderFixture::Create("MetalCubeSample",
				Durin::EShaderFrequency::Compute, Code);
			ShaderDesc.Target = Durin::MetalShaderTarget;
			ShaderDesc.CodeFormat = Durin::EShaderCodeFormat::MslSource;
			ShaderDesc.ComputeThreadGroupSize = {1, 1, 1};
			ShaderDesc.SetEntryPoint("sampleCube");
			ShaderDesc.Bindings = {
				{0, 0, Durin::ERHIBindingType::Texture, 0, 1},
				{0, 1, Durin::ERHIBindingType::BufferUAV, 0, 1}};
			ShaderDesc.RemapIdentity = Durin::ComputeMetalBindingRemapIdentity(
				Durin::EShaderFrequency::Compute, ShaderDesc.Bindings);
			auto Shader = Durin::GDynamicRHI->RHICreateShader(Durin::FinalizeMetalFixture(ShaderDesc).value());
			ASSERT_TRUE(Shader);
			Durin::FComputePipelineStateInitializer PipelineDesc;
			PipelineDesc.ComputeShader = Shader.GetReference();
			auto Pipeline = Durin::GDynamicRHI->RHICreateComputePipelineState(
				"MetalCubeSample", PipelineDesc);
			ASSERT_TRUE(Pipeline);
			auto ResultDesc = Durin::FRHIBufferCreateDesc::Create("Metal cube result",
				16, 16, Durin::EBufferUsageFlags::StructuredBuffer
					| Durin::EBufferUsageFlags::UnorderedAccess
					| Durin::EBufferUsageFlags::KeepCPUAccessible);
			auto ResultBuffer = Durin::GDynamicRHI->RHICreateBuffer(
				Commands, ResultDesc);
			ASSERT_TRUE(ResultBuffer);
			auto ResultView = Commands.CreateUnorderedAccessView(ResultBuffer.GetReference(), Durin::FRHIViewDesc::CreateBufferUAV());
			ASSERT_TRUE(ResultView);
			const std::array<Durin::FRHIShaderParameterResource, 2> Parameters{{
				{.Resource = CubeView.GetReference(), .SetIndex = 0,
					.BindingIndex = 0, .Type = Durin::ERHIBindingType::Texture},
				{.Resource = ResultView.GetReference(), .SetIndex = 0,
					.BindingIndex = 1, .Type = Durin::ERHIBindingType::BufferUAV}}};
			const auto Signal = Commands.BeginGPUSubmission(
				{.Queue = Durin::GDynamicRHI->RHIGetQueueCapabilities().Compute});
			Commands.SwitchPipeline(Durin::ERHIPipeline::Graphics);
			Commands.TransitionInternal({Cube.GetReference(),
				Durin::ERHIAccess::GraphicsShaderRead, Durin::ERHIAccess::ComputeShaderRead});
			Commands.TransitionInternal({ResultBuffer.GetReference(),
				Durin::ERHIAccess::Discard, Durin::ERHIAccess::ComputeShaderReadWrite});
			Commands.SetComputePipelineState(*Pipeline);
			Commands.SetShaderParameters(Shader.GetReference(), Parameters);
			Commands.Dispatch(1, 1, 1);
			Commands.EndGPUSubmission();
			Commands.ImmediateFlush(Durin::EImmediateFlushType::FlushRHIThread,
				Durin::ERHISubmitFlags::SubmitToGPU);
			ASSERT_EQ(Durin::GDynamicRHI->RHIWaitForCompletion(
				Signal, 1'000'000'000), Durin::ERHIGPUWaitResult::Complete);
			const auto* Result = static_cast<const float*>(
				static_cast<Durin::FMetalBuffer*>(ResultBuffer.GetReference())
					->GetHandle()->contents());
			ASSERT_NE(Result, nullptr);
			EXPECT_FLOAT_EQ(Result[0], 1.0f);
			EXPECT_FLOAT_EQ(Result[1], 0.0f);
			EXPECT_FLOAT_EQ(Result[2], 0.0f);
			EXPECT_FLOAT_EQ(Result[3], 1.0f);
			auto RadianceDesc = Durin::FRHITextureCreateDesc::CreateCube(
				"Metal writable radiance cube")
				.SetExtent(1)
				.SetFormat(Durin::EPixelFormat::RGBA16_FLOAT)
				.SetFlags(Durin::ETextureCreateFlags::ShaderResource
					| Durin::ETextureCreateFlags::Storage
					| Durin::ETextureCreateFlags::CPUReadback);
			ASSERT_TRUE(Durin::GDynamicRHI->RHIIsTextureSupported(RadianceDesc));
			auto RadianceResult = Durin::GDynamicRHI->RHICreateTexture(
				Commands, RadianceDesc);
			ASSERT_TRUE(RadianceResult);
			auto Radiance = std::move(RadianceResult);
			auto FaceView = Commands.CreateUnorderedAccessView(Radiance.GetReference(),
				Durin::FRHIViewDesc::CreateTextureUAV().SetDimension(Durin::ERHITextureViewDimension::Texture2D).SetArrayRange(0, 1));
			ASSERT_TRUE(FaceView);
			EXPECT_EQ(static_cast<Durin::TMetalShaderView<Durin::FRHIUnorderedAccessView>*>(FaceView.GetReference())
				->GetHandle()->textureType(), MTL::TextureType2D);
			auto WriteDesc = Durin::FMetalShaderFixture::Create("MetalCubeFaceWrite",
				Durin::EShaderFrequency::Compute, Code);
			WriteDesc.Target = Durin::MetalShaderTarget;
			WriteDesc.CodeFormat = Durin::EShaderCodeFormat::MslSource;
			WriteDesc.ComputeThreadGroupSize = {1, 1, 1};
			WriteDesc.SetEntryPoint("writeCubeFace");
			WriteDesc.Bindings = {
				{0, 0, Durin::ERHIBindingType::StorageImage, 0, 1}};
			WriteDesc.RemapIdentity = Durin::ComputeMetalBindingRemapIdentity(
				Durin::EShaderFrequency::Compute, WriteDesc.Bindings);
			auto WriteShader = Durin::GDynamicRHI->RHICreateShader(Durin::FinalizeMetalFixture(WriteDesc).value());
			ASSERT_TRUE(WriteShader);
			Durin::FComputePipelineStateInitializer WritePipelineDesc;
			WritePipelineDesc.ComputeShader = WriteShader.GetReference();
			auto WritePipeline = Durin::GDynamicRHI->RHICreateComputePipelineState(
				"MetalCubeFaceWrite", WritePipelineDesc);
			ASSERT_TRUE(WritePipeline);
			const Durin::FRHIShaderParameterResource FaceParameter{
				.Resource = FaceView.GetReference(), .SetIndex = 0,
				.BindingIndex = 0, .Type = Durin::ERHIBindingType::StorageImage};
			const auto WriteSignal = Commands.BeginGPUSubmission(
				{.Queue = Durin::GDynamicRHI->RHIGetQueueCapabilities().Compute});
			Commands.SwitchPipeline(Durin::ERHIPipeline::Graphics);
			Commands.TransitionInternal({Radiance.GetReference(), FaceView->GetDesc().Texture.Range,
				Durin::ERHIAccess::Discard, Durin::ERHIAccess::ComputeShaderReadWrite});
			Commands.SetComputePipelineState(*WritePipeline);
			Commands.SetShaderParameters(WriteShader.GetReference(),
				std::span(&FaceParameter, 1));
			Commands.Dispatch(1, 1, 1);
			Commands.EndGPUSubmission();
			Commands.ImmediateFlush(Durin::EImmediateFlushType::FlushRHIThread,
				Durin::ERHISubmitFlags::SubmitToGPU);
			ASSERT_EQ(Durin::GDynamicRHI->RHIWaitForCompletion(
				WriteSignal, 1'000'000'000), Durin::ERHIGPUWaitResult::Complete);
			Durin::FByteBuffer RadiancePixels;
			ASSERT_TRUE(Durin::GDynamicRHI->RHIReadTexture2D(
				Commands, Radiance.GetReference(), 0, 0, RadiancePixels));
			const std::array<std::byte, 8> ExpectedRadiance{
				std::byte{0}, std::byte{0x3c}, std::byte{0}, std::byte{0},
				std::byte{0}, std::byte{0}, std::byte{0}, std::byte{0x3c}};
			EXPECT_EQ(RadiancePixels, Durin::FByteBuffer(
				ExpectedRadiance.begin(), ExpectedRadiance.end()));
		});
	}
}

TEST(FMetalRHITextureTests, BC1SrgbCubeUploadsAndReadsBlockRowsAndMipTail)
{
	@autoreleasepool
	{
		FScopedEnvironmentVariable Backend("DURIN_RHI_BACKEND", "metal");
		FScopedEnvironmentVariable Execution("DURIN_RHI_EXECUTION", "threaded");
		Durin::Testing::FScopedRHIEnvironment DeviceScope(Durin::ERHIInitializationMode::Headless);
		::Durin::Testing::RunOnRHIRenderingThreadForTests([&] {
			auto& Commands = Durin::FRHICommandListImmediate::Get();
			const auto Desc = Durin::FRHITextureCreateDesc::CreateCube("Metal BC1 sky cube")
				.SetExtent(8)
				.SetFormat(Durin::EPixelFormat::BC1_UNORM_SRGB)
				.SetNumMips(4)
				.SetFlags(Durin::ETextureCreateFlags::ShaderResource
					| Durin::ETextureCreateFlags::CPUReadback);
			ASSERT_TRUE(Durin::GDynamicRHI->RHIIsTextureSupported(Desc));
			auto UnsupportedCopy = Desc;
			UnsupportedCopy.SetFlags(Durin::ETextureCreateFlags::ShaderResource
				| Durin::ETextureCreateFlags::SourceCopy);
			EXPECT_FALSE(Durin::GDynamicRHI->RHIIsTextureSupported(UnsupportedCopy));
			auto Created = Durin::GDynamicRHI->RHICreateTexture(Commands, Desc);
			ASSERT_TRUE(Created);
			auto Cube = std::move(Created);
			const std::array<std::byte, 8> GrayBlock{
				std::byte{0x10}, std::byte{0x84}, std::byte{0x10}, std::byte{0x84},
				std::byte{0}, std::byte{0}, std::byte{0}, std::byte{0}};
			std::array<std::byte, 40> Pitched{};
			for (uint32_t Block = 0; Block < 2; ++Block)
			{
				std::memcpy(Pitched.data() + Block * 8, GrayBlock.data(), 8);
				std::memcpy(Pitched.data() + 24 + Block * 8, GrayBlock.data(), 8);
			}
			const auto Signal = Commands.BeginGPUSubmission(
				{.Queue = Durin::GDynamicRHI->RHIGetQueueCapabilities().Graphics});
			for (uint32_t Face = 0; Face < 6; ++Face)
			{
				Commands.UpdateTexture2D(Cube.GetReference(),
					0, Face, {0, 0, 0, 0, 8, 8}, 24, std::span(Pitched));
				Commands.TransitionInternal({Cube.GetReference(), {Durin::ERHITextureAspect::Color, 0, 1, Face, 1},
					Durin::ERHIAccess::TransferWrite, Durin::ERHIAccess::GraphicsShaderRead});
				for (uint32_t Mip = 1; Mip < 4; ++Mip)
				{
					const uint32_t Extent = 8u >> Mip;
					Commands.UpdateTexture2D(Cube.GetReference(),
						Mip, Face, {0, 0, 0, 0, Extent, Extent}, 8, std::span(GrayBlock));
					Commands.TransitionInternal({Cube.GetReference(), {Durin::ERHITextureAspect::Color, Mip, 1, Face, 1},
						Durin::ERHIAccess::TransferWrite, Durin::ERHIAccess::GraphicsShaderRead});
				}
			}
			Commands.EndGPUSubmission();
			Commands.ImmediateFlush(Durin::EImmediateFlushType::FlushRHIThread,
				Durin::ERHISubmitFlags::SubmitToGPU);
			ASSERT_EQ(Durin::GDynamicRHI->RHIWaitForCompletion(Signal, 1'000'000'000),
				Durin::ERHIGPUWaitResult::Complete);
			Durin::FByteBuffer Readback;
			ASSERT_TRUE(Durin::GDynamicRHI->RHIReadTexture2D(
				Commands, Cube.GetReference(), 0, 0, Readback));
			ASSERT_EQ(Readback.size(), 32u);
			for (size_t Block = 0; Block < 4; ++Block)
				EXPECT_EQ(std::memcmp(Readback.data() + Block * 8,
					GrayBlock.data(), 8), 0);
			Readback.clear();
			ASSERT_TRUE(Durin::GDynamicRHI->RHIReadTexture2D(
				Commands, Cube.GetReference(), 3, 5, Readback));
			EXPECT_EQ(Readback, (Durin::FByteBuffer(GrayBlock.begin(), GrayBlock.end())));
			auto CubeView = Commands.CreateShaderResourceView(Cube.GetReference(), Durin::FRHIViewDesc::CreateTextureSRV());
			ASSERT_TRUE(CubeView);
			const std::string Source = "#include <metal_stdlib>\nusing namespace metal;\n"
				"kernel void sampleBC1(texturecube<float, access::sample> cube [[texture(0)]], "
				"device float4* output [[buffer(0)]]) { "
				"constexpr sampler nearest(coord::normalized, filter::nearest); "
				"output[0] = cube.sample(nearest, float3(1,0,0)); }\n";
			Durin::FByteBuffer Code;
			for (char Character : Source) Code.push_back(std::byte(Character));
			auto ShaderDesc = Durin::FMetalShaderFixture::Create("MetalBC1CubeSample",
				Durin::EShaderFrequency::Compute, Code);
			ShaderDesc.Target = Durin::MetalShaderTarget;
			ShaderDesc.CodeFormat = Durin::EShaderCodeFormat::MslSource;
			ShaderDesc.ComputeThreadGroupSize = {1, 1, 1};
			ShaderDesc.SetEntryPoint("sampleBC1");
			ShaderDesc.Bindings = {
				{0, 0, Durin::ERHIBindingType::Texture, 0, 1},
				{0, 1, Durin::ERHIBindingType::BufferUAV, 0, 1}};
			ShaderDesc.RemapIdentity = Durin::ComputeMetalBindingRemapIdentity(
				Durin::EShaderFrequency::Compute, ShaderDesc.Bindings);
			auto Shader = Durin::GDynamicRHI->RHICreateShader(Durin::FinalizeMetalFixture(ShaderDesc).value());
			ASSERT_TRUE(Shader);
			Durin::FComputePipelineStateInitializer PipelineDesc;
			PipelineDesc.ComputeShader = Shader.GetReference();
			auto Pipeline = Durin::GDynamicRHI->RHICreateComputePipelineState(
				"MetalBC1CubeSample", PipelineDesc);
			ASSERT_TRUE(Pipeline);
			const auto ResultDesc = Durin::FRHIBufferCreateDesc::Create(
				"Metal BC1 sampled color", 16, 16,
				Durin::EBufferUsageFlags::StructuredBuffer
					| Durin::EBufferUsageFlags::UnorderedAccess
					| Durin::EBufferUsageFlags::KeepCPUAccessible);
			auto Result = Durin::GDynamicRHI->RHICreateBuffer(Commands, ResultDesc);
			ASSERT_TRUE(Result);
			auto ResultView = Commands.CreateUnorderedAccessView(Result.GetReference(), Durin::FRHIViewDesc::CreateBufferUAV());
			ASSERT_TRUE(ResultView);
			const std::array<Durin::FRHIShaderParameterResource, 2> Parameters{{
				{.Resource = CubeView.GetReference(), .SetIndex = 0,
					.BindingIndex = 0, .Type = Durin::ERHIBindingType::Texture},
				{.Resource = ResultView.GetReference(), .SetIndex = 0,
					.BindingIndex = 1, .Type = Durin::ERHIBindingType::BufferUAV}}};
			const auto SampleSignal = Commands.BeginGPUSubmission(
				{.Queue = Durin::GDynamicRHI->RHIGetQueueCapabilities().Compute});
			Commands.SwitchPipeline(Durin::ERHIPipeline::Graphics);
			Commands.TransitionInternal({Cube.GetReference(),
				Durin::ERHIAccess::GraphicsShaderRead, Durin::ERHIAccess::ComputeShaderRead});
			Commands.TransitionInternal({Result.GetReference(),
				Durin::ERHIAccess::Discard, Durin::ERHIAccess::ComputeShaderReadWrite});
			Commands.SetComputePipelineState(*Pipeline);
			Commands.SetShaderParameters(Shader.GetReference(), Parameters);
			Commands.Dispatch(1, 1, 1);
			Commands.EndGPUSubmission();
			Commands.ImmediateFlush(Durin::EImmediateFlushType::FlushRHIThread,
				Durin::ERHISubmitFlags::SubmitToGPU);
			ASSERT_EQ(Durin::GDynamicRHI->RHIWaitForCompletion(SampleSignal, 1'000'000'000),
				Durin::ERHIGPUWaitResult::Complete);
			const auto* Color = static_cast<const float*>(
				static_cast<Durin::FMetalBuffer*>(Result.GetReference())->GetHandle()->contents());
			ASSERT_NE(Color, nullptr);
			// BC1 expands 0x8410 to (16/31, 32/63, 16/31) in sRGB space.
			EXPECT_NEAR(Color[0], 0.2307f, 0.01f);
			EXPECT_NEAR(Color[1], 0.2233f, 0.01f);
			EXPECT_NEAR(Color[2], 0.2307f, 0.01f);
			EXPECT_FLOAT_EQ(Color[3], 1.0f);
		});
	}
}

TEST(FMetalRHITextureTests, BC3BC5AndBC7UploadPitchedBlockRowsAndMipTails)
{
	@autoreleasepool
	{
		FScopedEnvironmentVariable Backend("DURIN_RHI_BACKEND", "metal");
		const auto Candidate = Durin::CreateMetalCppDeviceAndQueue();
		ASSERT_TRUE(Candidate.Device);
		const bool bSupportsBC = Candidate.Device->supportsBCTextureCompression();
		const std::array Formats{
			std::pair{Durin::EPixelFormat::BC3_UNORM, MTL::PixelFormatBC3_RGBA},
			std::pair{Durin::EPixelFormat::BC3_UNORM_SRGB, MTL::PixelFormatBC3_RGBA_sRGB},
			std::pair{Durin::EPixelFormat::BC5_UNORM, MTL::PixelFormatBC5_RGUnorm},
			std::pair{Durin::EPixelFormat::BC5_SNORM, MTL::PixelFormatBC5_RGSnorm},
			std::pair{Durin::EPixelFormat::BC7_UNORM, MTL::PixelFormatBC7_RGBAUnorm},
			std::pair{Durin::EPixelFormat::BC7_UNORM_SRGB, MTL::PixelFormatBC7_RGBAUnorm_sRGB}};
		FScopedEnvironmentVariable Execution("DURIN_RHI_EXECUTION", "threaded");
		Durin::Testing::FScopedRHIEnvironment DeviceScope(Durin::ERHIInitializationMode::Headless);
		::Durin::Testing::RunOnRHIRenderingThreadForTests([&] {
			auto& Commands = Durin::FRHICommandListImmediate::Get();
			for (const auto& [Format, NativeFormat] : Formats)
			{
				SCOPED_TRACE(static_cast<uint32_t>(Format));
				EXPECT_EQ(Durin::ToMetalPixelFormat(Format), NativeFormat);
				for (bool bCube : {false, true})
				{
					SCOPED_TRACE(bCube);
					const auto Desc = (bCube
						? Durin::FRHITextureCreateDesc::CreateCube("Metal BC cube")
						: Durin::FRHITextureCreateDesc::Create2D("Metal BC material"))
						.SetExtent(8).SetFormat(Format).SetNumMips(4)
						.SetFlags(Durin::ETextureCreateFlags::ShaderResource
							| Durin::ETextureCreateFlags::CPUReadback);
					EXPECT_EQ(Durin::GDynamicRHI->RHIIsTextureSupported(Desc), bSupportsBC);
					for (auto Flag : {Durin::ETextureCreateFlags::Storage,
						Durin::ETextureCreateFlags::RenderTargetable,
						Durin::ETextureCreateFlags::DepthStencilTargetable,
						Durin::ETextureCreateFlags::SourceCopy,
						Durin::ETextureCreateFlags::DestinationCopy})
					{
						auto Unsupported = Desc;
						Unsupported.SetFlags(Desc.Flags | Flag);
						EXPECT_FALSE(Durin::GDynamicRHI->RHIIsTextureSupported(Unsupported));
						EXPECT_DEATH((void)(Durin::GDynamicRHI->RHICreateTexture(Commands,
							Unsupported)), "RHI terminal failure");
					}
					if (!bSupportsBC)
					{
						EXPECT_DEATH((void)Durin::GDynamicRHI->RHICreateTexture(Commands, Desc), "RHI terminal failure");
						continue;
					}
					auto Created = Durin::GDynamicRHI->RHICreateTexture(Commands, Desc);
					ASSERT_TRUE(Created);
					auto Texture = std::move(Created);
					EXPECT_EQ(static_cast<Durin::FMetalTexture*>(Texture.GetReference())
						->GetHandle()->pixelFormat(), NativeFormat);
					auto View = Commands.CreateShaderResourceView(Texture.GetReference(), Durin::FRHIViewDesc::CreateTextureSRV());
					ASSERT_TRUE(View);
					// Sixteen bytes per 4x4 block, with one skipped block and row in the source.
					constexpr uint32_t SourcePitch = 64;
					const uint32_t NumLayers = bCube ? Durin::TextureCubeFaceCount : 1;
					for (bool bExplicitSubmission : {false, true})
					{
						SCOPED_TRACE(bExplicitSubmission);
						Durin::FRHIGPUSyncPointRef Signal;
						if (bExplicitSubmission)
							Signal = Commands.BeginGPUSubmission(
								{.Queue = Durin::GDynamicRHI->RHIGetQueueCapabilities().Graphics});
						std::array<std::array<Durin::FByteBuffer, 4>, Durin::TextureCubeFaceCount> Expected;
						for (uint32_t Layer = 0; Layer < NumLayers; ++Layer)
							for (uint32_t Mip = 0; Mip < 4; ++Mip)
							{
								const uint32_t Extent = 8u >> Mip;
								const auto Layout = Durin::GetPixelFormatLayout(Format, Extent, Extent);
								std::array<std::byte, SourcePitch * 3> Source;
								for (size_t Index = 0; Index < Source.size(); ++Index)
									Source[Index] = std::byte((Index * 3 + Layer * 17 + Mip * 11
										+ (bExplicitSubmission ? 5 : 0)) & 0xff);
								auto& Bytes = Expected[Layer][Mip];
								Bytes.resize(Layout.DataSize);
								for (uint32_t Row = 0; Row < Layout.BlocksHigh; ++Row)
									std::memcpy(Bytes.data() + Row * Layout.RowPitch,
										Source.data() + (Row + 1) * SourcePitch + 16, Layout.RowPitch);
								if (bExplicitSubmission)
									Commands.TransitionInternal({Texture.GetReference(), {Durin::ERHITextureAspect::Color, Mip, 1, Layer, 1},
										Durin::ERHIAccess::GraphicsShaderRead, Durin::ERHIAccess::TransferWrite});
								Commands.UpdateTexture2D(Texture.GetReference(),
									Mip, Layer, {0, 0, 4, 4, Extent, Extent}, SourcePitch, std::span(Source));
								Commands.TransitionInternal({Texture.GetReference(), {Durin::ERHITextureAspect::Color, Mip, 1, Layer, 1},
									Durin::ERHIAccess::TransferWrite, Durin::ERHIAccess::GraphicsShaderRead});
							}
						if (bExplicitSubmission)
						{
							Commands.EndGPUSubmission();
							Commands.ImmediateFlush(Durin::EImmediateFlushType::FlushRHIThread,
								Durin::ERHISubmitFlags::SubmitToGPU);
							ASSERT_EQ(Durin::GDynamicRHI->RHIWaitForCompletion(Signal, 1'000'000'000),
								Durin::ERHIGPUWaitResult::Complete);
						}
						for (uint32_t Layer = 0; Layer < NumLayers; ++Layer)
							for (uint32_t Mip = 0; Mip < 4; ++Mip)
							{
								SCOPED_TRACE(Layer);
								SCOPED_TRACE(Mip);
								Durin::FByteBuffer Actual;
								ASSERT_TRUE(Durin::GDynamicRHI->RHIReadTexture2D(
									Commands, Texture.GetReference(), Mip, Layer, Actual));
								EXPECT_EQ(Actual, Expected[Layer][Mip]);
							}
					}
				}
			}
		});
	}
}

TEST(FMetalRHITextureTests, DepthArrayLayersDrawIndependently)
{
	@autoreleasepool
	{
		FScopedEnvironmentVariable Backend("DURIN_RHI_BACKEND", "metal");
		FScopedEnvironmentVariable Execution("DURIN_RHI_EXECUTION", "threaded");
		Durin::Testing::FScopedRHIEnvironment DeviceScope(Durin::ERHIInitializationMode::Headless);
		::Durin::Testing::RunOnRHIRenderingThreadForTests([&] {
			auto& Commands = Durin::FRHICommandListImmediate::Get();
			auto Desc = Durin::FRHITextureCreateDesc::Create2DArray(
				"Metal layered depth target")
				.SetExtent(4)
				.SetArraySize(3)
				.SetFormat(Durin::EPixelFormat::D32)
				.SetFlags(Durin::ETextureCreateFlags::DepthStencilTargetable
					| Durin::ETextureCreateFlags::ShaderResource
					| Durin::ETextureCreateFlags::CPUReadback);
			ASSERT_TRUE(Durin::GDynamicRHI->RHIIsTextureSupported(Desc));
			auto TargetResult = Durin::GDynamicRHI->RHICreateTexture(Commands, Desc);
			ASSERT_TRUE(TargetResult);
			auto Target = std::move(TargetResult);
			const std::string Source = "#include <metal_stdlib>\nusing namespace metal;\n"
				"vertex float4 depthMain(uint id [[vertex_id]]) { "
				"float2 p[3]={float2(-1,-1),float2(3,-1),float2(-1,3)}; "
				"return float4(p[id],0.125,1); }\n"
				"fragment void emptyMain() {}\n";
			Durin::FByteBuffer Code;
			for (char Character : Source) Code.push_back(std::byte(Character));
			auto MakeShader = [&](const char* Entry,
				Durin::EShaderFrequency Frequency) {
				auto ShaderDesc = Durin::FMetalShaderFixture::Create(Entry,
					Frequency, Code);
				ShaderDesc.Target = Durin::MetalShaderTarget;
				ShaderDesc.CodeFormat = Durin::EShaderCodeFormat::MslSource;
				ShaderDesc.SetEntryPoint(Entry);
				ShaderDesc.RemapIdentity = Durin::ComputeMetalBindingRemapIdentity(
					Frequency, ShaderDesc.Bindings);
				return Durin::GDynamicRHI->RHICreateShader(Durin::FinalizeMetalFixture(ShaderDesc).value());
			};
			auto Vertex = MakeShader("depthMain", Durin::EShaderFrequency::Vertex);
			auto Fragment = MakeShader("emptyMain", Durin::EShaderFrequency::Fragment);
			auto Declaration = Durin::GDynamicRHI->RHICreateVertexDeclaration({});
			ASSERT_TRUE(Vertex);
			ASSERT_TRUE(Fragment);
			ASSERT_TRUE(Declaration);
			const std::array<float, 3> ClearDepths{0.25f, 0.5f, 0.75f};
			for (uint32_t Layer = 0; Layer < 3; ++Layer)
			{
				auto ViewDesc = Durin::MakeDefaultTextureViewDesc(
					*Target, Durin::ERHITextureViewUsage::DepthStencilAttachment);
				ViewDesc.Dimension = Durin::ERHITextureViewDimension::Texture2D;
				ViewDesc.Range.FirstArrayLayer = Layer;
				ViewDesc.Range.NumArrayLayers = 1;
				ASSERT_TRUE(Durin::IsTextureViewDescValid(Target.GetReference(), ViewDesc));
				Durin::FRHIRenderPassInfo Pass;
				Pass.RenderTargetLayout.bHasDepthStencil = true;
				Pass.RenderTargetLayout.DepthStencilAttachment.Format =
					Durin::EPixelFormat::D32;
				Pass.DepthStencilRenderTarget = Target.GetReference();
				Pass.DepthStencilRange = ViewDesc.Range;
				Pass.DepthStencilClearValue = Durin::FClearValueBinding(
					ClearDepths[Layer], 0);
				ASSERT_TRUE(Pass.RenderTargetLayout.IsValid());
				Durin::FGraphicsPipelineStateInitializer Initializer;
				Initializer.VertexDeclaration = Declaration.GetReference();
				Initializer.RenderTargetLayout = Pass.RenderTargetLayout;
				// A cached depth pipeline may have been created for a different cascade load action.
				Initializer.RenderTargetLayout.DepthStencilAttachment.LoadAction = Durin::ERHIRenderTargetLoadAction::Load;
				{
					auto StateDesc = Initializer.RasterizerState->GetInitializer();
					StateDesc.CullMode = Durin::ERHICullMode::None;
					StateDesc.bEnableDepthBias = true;
					Initializer.RasterizerState = Durin::RHICreateRasterizerState(StateDesc);
				}
				{
					auto StateDesc = Initializer.DepthStencilState->GetInitializer();
					StateDesc.bEnableTest = true;
					StateDesc.bEnableWrite = true;
					StateDesc.CompareOp = Durin::ERHIDepthCompareOp::Less;
					Initializer.DepthStencilState = Durin::RHICreateDepthStencilState(StateDesc);
				}
				Initializer.BoundShaders = {Vertex.GetReference(), Fragment.GetReference()};
				auto Pipeline = Durin::GDynamicRHI->RHICreateGraphicsPipelineState(
					"MetalLayeredDepthOnly", Initializer);
				ASSERT_TRUE(Pipeline);
				const auto Signal = Commands.BeginGPUSubmission(
					{.Queue = Durin::GDynamicRHI->RHIGetQueueCapabilities().Graphics});
				Commands.SwitchPipeline(Durin::ERHIPipeline::Graphics);
				Commands.TransitionInternal({Target.GetReference(), ViewDesc.Range, Durin::ERHIAccess::Discard, Durin::ERHIAccess::DepthStencilReadWrite});
				Commands.BeginRenderPass(Pass, "MetalLayeredDepthClear");
				Commands.SetGraphicsPipelineState(*Pipeline);
				Commands.SetDepthBias(0.0f, 0.0f, 0.0f);
				Commands.Draw({.VertexCount = 3});
				Commands.EndRenderPass();
				Commands.EndGPUSubmission();
				Commands.ImmediateFlush(Durin::EImmediateFlushType::FlushRHIThread,
					Durin::ERHISubmitFlags::SubmitToGPU);
				ASSERT_EQ(Durin::GDynamicRHI->RHIWaitForCompletion(
					Signal, 1'000'000'000), Durin::ERHIGPUWaitResult::Complete);
			}
			for (uint32_t Layer = 0; Layer < 3; ++Layer)
			{
				Durin::FByteBuffer Pixels;
				ASSERT_TRUE(Durin::GDynamicRHI->RHIReadTexture2D(
					Commands, Target.GetReference(), 0, Layer, Pixels));
				ASSERT_EQ(Pixels.size(), 4u * 4u * sizeof(float));
				for (size_t Offset = 0; Offset < Pixels.size(); Offset += sizeof(float))
				{
					float Value = 0;
					std::memcpy(&Value, Pixels.data() + Offset, sizeof(Value));
					EXPECT_FLOAT_EQ(Value, 0.125f);
				}
			}
		});
	}
}

TEST(FMetalRHITextureTests, PitchedUploadWorksInsideAndOutsideSubmission)
{
	for (const char* Mode : {"inline", "threaded"})
	{
		SCOPED_TRACE(Mode);
		const Durin::FMetalAutoreleasePool Pool;
		FScopedEnvironmentVariable Backend("DURIN_RHI_BACKEND", "metal");
		FScopedEnvironmentVariable Execution("DURIN_RHI_EXECUTION", Mode);
		Durin::Testing::FScopedRHIEnvironment DeviceScope(Durin::ERHIInitializationMode::Headless);
		::Durin::Testing::RunOnRHIRenderingThreadForTests([&] {
			auto& Commands = Durin::FRHICommandListImmediate::Get();
			auto Desc = Durin::FRHITextureCreateDesc::Create2D(
				"Pitched upload", 5, 3, Durin::EPixelFormat::RGBA8_UNORM);
			Desc.SetFlags(Durin::ETextureCreateFlags::DestinationCopy
				| Durin::ETextureCreateFlags::CPUReadback);
			auto TextureResult = Durin::GDynamicRHI->RHICreateTexture(Commands, Desc);
			ASSERT_TRUE(TextureResult);
			auto Texture = std::move(TextureResult);
			constexpr uint32_t SourcePitch = 8 * 4;
			uint8_t Source[SourcePitch * 5];
			const Durin::FUpdateTextureRegion2D Region(0, 0, 2, 1, 5, 3);
			for (bool bExplicitSubmission : {false, true})
			{
				SCOPED_TRACE(bExplicitSubmission);
				for (uint32_t Index = 0; Index < sizeof(Source); ++Index)
					Source[Index] = static_cast<uint8_t>(Index * 3 + (bExplicitSubmission ? 11 : 5));
				Durin::FByteBuffer Expected(5 * 3 * 4);
				for (uint32_t Row = 0; Row < 3; ++Row)
					std::memcpy(Expected.data() + Row * 5 * 4,
						Source + (Row + 1) * SourcePitch + 2 * 4, 5 * 4);
				Durin::FRHIGPUSyncPointRef Signal;
				if (bExplicitSubmission)
					Signal = Commands.BeginGPUSubmission(
						{.Queue = Durin::GDynamicRHI->RHIGetQueueCapabilities().Graphics});
				Commands.UpdateTexture2D(Texture.GetReference(),
					0, 0, Region, SourcePitch, std::as_bytes(std::span{Source}));
				if (bExplicitSubmission) Commands.EndGPUSubmission();
				auto AsyncReadback = Commands.EnqueueTextureReadback(Texture.GetReference());
				Durin::FByteBuffer Actual;
				ASSERT_TRUE(Durin::GDynamicRHI->RHIReadTexture2D(
					Commands, Texture.GetReference(), 0, 0, Actual));
				EXPECT_EQ(Actual, Expected);
				// A later synchronous copy need not have delivered earlier completion callbacks yet.
				if (bExplicitSubmission)
				{
					ASSERT_EQ(Durin::GDynamicRHI->RHIWaitForCompletion(Signal, 1'000'000'000),
						Durin::ERHIGPUWaitResult::Complete);
				}
				const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
				while (AsyncReadback->IsInFlight() && std::chrono::steady_clock::now() < Deadline)
					std::this_thread::yield();
				ASSERT_EQ(AsyncReadback->GetState(), Durin::ERHITextureReadbackState::Ready);
				Durin::FByteBuffer AsyncPixels;
				ASSERT_TRUE(AsyncReadback->TakePixels(AsyncPixels));
				EXPECT_EQ(AsyncPixels, Expected);
			}
			Texture = nullptr;
		});
	}
}

TEST(FMetalRHITextureTests, ShutdownDrainsReplayedReadback)
{
	@autoreleasepool
	{
		FScopedEnvironmentVariable Backend("DURIN_RHI_BACKEND", "metal");
		std::optional<Durin::Testing::FScopedRHIEnvironment> DeviceScope(std::in_place, Durin::ERHIInitializationMode::Headless);
		Durin::FRHIGPUSyncPointRef Signal;
		Durin::FRHIGPUBufferReadback BufferRequest;
		std::shared_ptr<Durin::FRHITextureReadback> Request;
		::Durin::Testing::RunOnRHIRenderingThreadForTests([&] {
			auto& Commands = Durin::FRHICommandListImmediate::Get();
			auto Desc = Durin::FRHITextureCreateDesc::Create2D(
				"Shutdown readback", 4, 4, Durin::EPixelFormat::RGBA8_UNORM);
			Desc.SetFlags(Durin::ETextureCreateFlags::DestinationCopy
				| Durin::ETextureCreateFlags::CPUReadback);
			auto TextureResult = Durin::GDynamicRHI->RHICreateTexture(Commands, Desc);
			ASSERT_TRUE(TextureResult);
			auto Texture = std::move(TextureResult);
			auto Buffer = Durin::GDynamicRHI->RHICreateBuffer(Commands, Durin::FRHIBufferCreateDesc::Create(
				"Shutdown buffer", 4, 4, Durin::EBufferUsageFlags::SourceCopy));
			ASSERT_TRUE(Buffer);
			Signal = Commands.BeginGPUSubmission(
				{.Queue = Durin::GDynamicRHI->RHIGetQueueCapabilities().Graphics});
			Request = Commands.EnqueueTextureReadback(Texture.GetReference());
			BufferRequest.EnqueueCopy(Commands, Buffer);
			Commands.EndGPUSubmission();
			Texture = nullptr;
			Commands.GetExecutor().Submit(Durin::ERHISubmitFlags::FlushRHIThread);
			EXPECT_TRUE(BufferRequest.IsInFlight());
			EXPECT_EQ(Request->GetState(), Durin::ERHITextureReadbackState::Pending);
		});
		DeviceScope.reset();
		EXPECT_FALSE(BufferRequest.IsInFlight());
		EXPECT_EQ(BufferRequest.GetState(), Durin::ERHIGPUReadbackState::Ready);
		EXPECT_EQ(Signal.GetState(), Durin::ERHIGPUSubmissionState::Complete);
		EXPECT_EQ(Request->GetState(), Durin::ERHITextureReadbackState::Ready);
	}
}

TEST(FMetalRHITextureTests, BufferTextureCopiesRespectOffsetAndRowPitch)
{
	@autoreleasepool
	{
		FScopedEnvironmentVariable Backend("DURIN_RHI_BACKEND", "metal");
		Durin::Testing::FScopedRHIEnvironment DeviceScope(Durin::ERHIInitializationMode::Headless);
		::Durin::Testing::RunOnRHIRenderingThreadForTests([&] {
			auto& Commands = Durin::FRHICommandListImmediate::Get();
			constexpr uint32_t RowLength = 7;
			constexpr uint32_t RowPitch = RowLength * 4;
			constexpr uint32_t BufferSize = 4 + RowPitch * 5;
			uint8_t Input[BufferSize]{};
			for (uint32_t Row = 0; Row < 3; ++Row)
				for (uint32_t Byte = 0; Byte < 5 * 4; ++Byte)
					Input[4 + Row * RowPitch + Byte] = static_cast<uint8_t>(Row * 41 + Byte);
			auto SourceDesc = Durin::FRHIBufferCreateDesc::Create("Pitched source", BufferSize, 1,
				Durin::EBufferUsageFlags::SourceCopy);
			SourceDesc.InitialData = {.Data = Input, .Size = BufferSize};
			const auto DestinationDesc = Durin::FRHIBufferCreateDesc::Create("Pitched destination", BufferSize, 1,
				Durin::EBufferUsageFlags::DestinationCopy | Durin::EBufferUsageFlags::KeepCPUAccessible);
			auto TextureDesc = Durin::FRHITextureCreateDesc::Create2D(
				"Pitched buffer texture", 5, 3, Durin::EPixelFormat::RGBA8_UNORM);
			TextureDesc.SetFlags(Durin::ETextureCreateFlags::SourceCopy
				| Durin::ETextureCreateFlags::DestinationCopy);
			auto SourceResult = Durin::GDynamicRHI->RHICreateBuffer(Commands, SourceDesc);
			auto DestinationResult = Durin::GDynamicRHI->RHICreateBuffer(Commands, DestinationDesc);
			auto TextureResult = Durin::GDynamicRHI->RHICreateTexture(Commands, TextureDesc);
			ASSERT_TRUE(SourceResult);
			ASSERT_TRUE(DestinationResult);
			ASSERT_TRUE(TextureResult);
			auto Source = std::move(SourceResult);
			auto Destination = std::move(DestinationResult);
			auto Texture = std::move(TextureResult);
			const Durin::FRHIBufferTextureCopyRegion Region{
				.BufferOffset = 4, .BufferRowLength = RowLength, .BufferImageHeight = 5,
				.TextureExtent = {.Width = 5, .Height = 3, .Depth = 1}};
			const auto Signal = Commands.BeginGPUSubmission(
				{.Queue = Durin::GDynamicRHI->RHIGetQueueCapabilities().Graphics});
			TransitionCopyTexture(Commands, Texture.GetReference(), Region, Durin::ERHIAccess::TransferWrite);
			Commands.CopyBufferToTexture(Source.GetReference(), Texture.GetReference(), {&Region, 1});
			PrepareCopyDestination(Commands, Destination.GetReference());
			TransitionCopyTexture(Commands, Texture.GetReference(), Region, Durin::ERHIAccess::TransferRead);
			Commands.CopyTextureToBuffer(Texture.GetReference(), Destination.GetReference(), {&Region, 1});
			Commands.EndGPUSubmission();
			Source = nullptr;
			Texture = nullptr;
			Commands.ImmediateFlush(Durin::EImmediateFlushType::FlushRHIThread,
				Durin::ERHISubmitFlags::SubmitToGPU);
			ASSERT_EQ(Durin::GDynamicRHI->RHIWaitForCompletion(Signal, 1'000'000'000),
				Durin::ERHIGPUWaitResult::Complete);
			const auto* Output = static_cast<const uint8_t*>(
				static_cast<Durin::FMetalBuffer*>(Destination.GetReference())->GetHandle()->contents());
			ASSERT_NE(Output, nullptr);
			for (uint32_t Row = 0; Row < 3; ++Row)
				EXPECT_EQ(std::memcmp(Output + 4 + Row * RowPitch,
					Input + 4 + Row * RowPitch, 5 * 4), 0);
			Destination = nullptr;
		});
	}
}

TEST(FMetalRHITextureTests, DeviceProfileSeparatesFilteringFromTextureUsage)
{
	using namespace Durin;
	using Usage = ETextureCreateFlags;
	const FMetalDeviceProfile Limited{};
	const auto Water = FRHITextureCreateDesc::Create2D("Water.DeviceZ", 8, 8, EPixelFormat::R32_FLOAT)
		.SetFlags(Usage::RenderTargetable | Usage::ShaderResource);
	EXPECT_FALSE(Limited.Capabilities().bSupportsSkyLighting);
	EXPECT_FALSE(Limited.SupportsLinearFiltering(Water.Format));
	const auto Plan = Limited.ResolveTexture(Water);
	ASSERT_TRUE(Plan);
	EXPECT_EQ(Plan->Format, MTL::PixelFormatR32Float);
	EXPECT_EQ(Plan->Usage, MTL::TextureUsageShaderRead | MTL::TextureUsageRenderTarget);
	EXPECT_FALSE(GetMetalFormatInfo(EPixelFormat::RG32_UINT).bBlendable);

	const auto BC = FRHITextureCreateDesc::Create2D("BC", 8, 8, EPixelFormat::BC7_UNORM)
		.SetFlags(Usage::ShaderResource);
	EXPECT_FALSE(Limited.ResolveTexture(BC));
	const FMetalDeviceProfile Full{.bBC = true, .bFloat32Filtering = true};
	EXPECT_TRUE(Full.Capabilities().bSupportsSkyLighting);
	EXPECT_TRUE(Full.SupportsLinearFiltering(Water.Format));
	EXPECT_FALSE(Full.SupportsLinearFiltering(EPixelFormat::RG32_UINT));
	EXPECT_TRUE(Full.ResolveTexture(BC));
	const auto Capture = FRHITextureCreateDesc::Create2D("Material.DisplayInput", 8, 8, EPixelFormat::RGBA32_FLOAT)
		.SetFlags(Usage::RenderTargetable | Usage::ShaderResource | Usage::SourceCopy);
	EXPECT_TRUE(Full.SupportsLinearFiltering(Capture.Format));
	EXPECT_FALSE(Full.ResolveTexture(Capture));
	EXPECT_TRUE(Full.ResolveTexture(FRHITextureCreateDesc(Capture).SetFormat(EPixelFormat::RGBA16_FLOAT)));
	auto Invalid = Water;
	Invalid.SetExtent(0, 8);
	ASSERT_FALSE(ValidateTextureCreateDesc(Invalid));
	const auto Rejected = Full.ResolveTexture(Invalid);
	ASSERT_FALSE(Rejected);
	EXPECT_EQ(Rejected.error(), ToString(ERHITextureCreateError::EmptyExtent));
}

TEST(FMetalRHITextureTests, PublishedLimitsAndExactTextureAdmissionAgree)
{
	using namespace Durin;
	using Usage = ETextureCreateFlags;
	FScopedEnvironmentVariable Backend("DURIN_RHI_BACKEND", "metal");
	Testing::FScopedRHIEnvironment DeviceScope(ERHIInitializationMode::Headless);
	Testing::RunOnRHIRenderingThreadForTests([] {
		const auto* Caps = GDynamicRHI->RHIGetCapabilities();
		ASSERT_NE(Caps, nullptr);
		EXPECT_EQ(Caps->MaxTextureDimension2D, 16384u);
		EXPECT_EQ(Caps->MaxTextureDimensionCube, 16384u);
		EXPECT_EQ(Caps->MaxTextureDimension3D, 2048u);
		EXPECT_EQ(Caps->MaxTextureArrayLayers, 2048u);
		EXPECT_TRUE(EnumHasAllFlags(Caps->ColorSampleCounts, ERHISampleCountFlags::Samples1));
		EXPECT_EQ(Caps->DepthSampleCounts, Caps->ColorSampleCounts);
		EXPECT_TRUE(Caps->bSupportsNonSolidFill);
		EXPECT_TRUE(Caps->bSupportsDepthClamp);
		EXPECT_FALSE(Caps->bSupportsWideLines);
		auto Layers = FRHITextureCreateDesc::Create2DArray("Shadow layers").SetExtent(8)
			.SetFormat(EPixelFormat::D32).SetFlags(Usage::DepthStencilTargetable | Usage::ShaderResource);
		auto Volume = FRHITextureCreateDesc::Create3D("Cloud volume").SetExtent(8)
			.SetFormat(EPixelFormat::R8_UNORM).SetFlags(Usage::ShaderResource);
		auto Cube = FRHITextureCreateDesc::CreateCube("Sky cube").SetExtent(8)
			.SetFormat(EPixelFormat::RGBA16_FLOAT).SetFlags(Usage::ShaderResource | Usage::Storage);
		auto Cubes = FRHITextureCreateDesc::CreateCubeArray("Copy cubes").SetExtent(8)
			.SetFormat(EPixelFormat::RGBA8_UNORM).SetFlags(Usage::SourceCopy | Usage::DestinationCopy);
		auto CheckLimit = [](const FRHITextureCreateDesc& AtLimit, const FRHITextureCreateDesc& Above) {
			ASSERT_TRUE(ValidateTextureCreateDesc(AtLimit));
			ASSERT_TRUE(ValidateTextureCreateDesc(Above));
			EXPECT_TRUE(GDynamicRHI->RHIIsTextureSupported(AtLimit));
			EXPECT_FALSE(GDynamicRHI->RHIIsTextureSupported(Above));
		};
		const auto Faces = Caps->MaxTextureArrayLayers / TextureCubeFaceCount * TextureCubeFaceCount;
		id<MTLDevice> Device = MTLCreateSystemDefaultDevice();
		ASSERT_TRUE(Device);
		const auto Before = Device.currentAllocatedSize;
		CheckLimit(FRHITextureCreateDesc(Layers).SetArraySize(Caps->MaxTextureArrayLayers),
			FRHITextureCreateDesc(Layers).SetArraySize(Caps->MaxTextureArrayLayers + 1));
		CheckLimit(FRHITextureCreateDesc(Volume).SetDepth(Caps->MaxTextureDimension3D),
			FRHITextureCreateDesc(Volume).SetDepth(Caps->MaxTextureDimension3D + 1));
		CheckLimit(FRHITextureCreateDesc(Cube).SetExtent(Caps->MaxTextureDimensionCube),
			FRHITextureCreateDesc(Cube).SetExtent(Caps->MaxTextureDimensionCube + 1));
		CheckLimit(FRHITextureCreateDesc(Cubes).SetArraySize(Faces),
			FRHITextureCreateDesc(Cubes).SetArraySize(Faces + TextureCubeFaceCount));
		EXPECT_EQ(Device.currentAllocatedSize, Before);

		auto& Commands = FRHICommandListImmediate::Get();
		const auto CheckNative = [&](const FRHITextureCreateDesc& Desc, ERHITextureDimensionFlags Shape,
			MTL::TextureType Type, MTL::PixelFormat Format, uint32 Length) {
			EXPECT_TRUE(EnumHasAnyFlags(Caps->SupportedTextureDimensions, Shape));
			ASSERT_TRUE(GDynamicRHI->RHIIsTextureSupported(Desc));
			const auto Texture = GDynamicRHI->RHICreateTexture(Commands, Desc);
			ASSERT_TRUE(Texture);
			const auto* Native = static_cast<FMetalTexture*>(Texture.GetReference())->GetHandle();
			EXPECT_EQ(Native->textureType(), Type);
			EXPECT_EQ(Native->pixelFormat(), Format);
			EXPECT_EQ(Native->arrayLength(), Length);
			EXPECT_EQ(Native->depth(), Desc.Depth);
		};
		CheckNative(Layers.SetArraySize(2), ERHITextureDimensionFlags::Texture2DArray,
			MTL::TextureType2DArray, MTL::PixelFormatDepth32Float, 2);
		CheckNative(Volume.SetDepth(4), ERHITextureDimensionFlags::Texture3D,
			MTL::TextureType3D, MTL::PixelFormatR8Unorm, 1);
		CheckNative(Cube, ERHITextureDimensionFlags::TextureCube,
			MTL::TextureTypeCube, MTL::PixelFormatRGBA16Float, 1);
		CheckNative(Cubes.SetArraySize(12), ERHITextureDimensionFlags::TextureCubeArray,
			MTL::TextureTypeCubeArray, MTL::PixelFormatRGBA8Unorm, 2);
		Cube.SetFormat(EPixelFormat::RGBA32_FLOAT);
		ASSERT_TRUE(ValidateTextureCreateDesc(Cube));
		EXPECT_FALSE(GDynamicRHI->RHIIsTextureSupported(Cube));
	});
}

TEST(FMetalRHITextureTests, ShadowAtlasSupportCoversPublishedResolution)
{
	using namespace Durin;
	FScopedEnvironmentVariable Backend("DURIN_RHI_BACKEND", "metal");
	Testing::FScopedRHIEnvironment DeviceScope(ERHIInitializationMode::Headless);
	Testing::RunOnRHIRenderingThreadForTests([] {
		const auto* Caps = GDynamicRHI->RHIGetCapabilities();
		ASSERT_NE(Caps, nullptr);
		auto Shadow = FRHITextureCreateDesc::Create2D("DirectionalShadowDepthAtlas",
			Caps->MaxTextureDimension2D, Caps->MaxTextureDimension2D, EPixelFormat::D32)
			.SetFlags(ETextureCreateFlags::DepthStencilTargetable | ETextureCreateFlags::ShaderResource);
		ASSERT_TRUE(ValidateTextureCreateDesc(Shadow));
		EXPECT_TRUE(GDynamicRHI->RHIIsTextureSupported(Shadow));

		Shadow.SetNumMips(2);
		ASSERT_TRUE(ValidateTextureCreateDesc(Shadow));
		EXPECT_FALSE(GDynamicRHI->RHIIsTextureSupported(Shadow));
	});
}

TEST(FMetalRHITextureTests, R32FloatSupportsSampledColorTargets)
{
	FScopedEnvironmentVariable Backend("DURIN_RHI_BACKEND", "metal");
	Durin::Testing::FScopedRHIEnvironment DeviceScope(Durin::ERHIInitializationMode::Headless);
	Durin::Testing::RunOnRHIRenderingThreadForTests([] {
		auto& Commands = Durin::FRHICommandListImmediate::Get();
		auto Desc = Durin::FRHITextureCreateDesc::Create2D("Water.BackgroundDeviceZ", 16, 16, Durin::EPixelFormat::R32_FLOAT);
		Desc.SetFlags(Durin::ETextureCreateFlags::RenderTargetable | Durin::ETextureCreateFlags::ShaderResource);
		ASSERT_TRUE(Durin::GDynamicRHI->RHIIsTextureSupported(Desc));
		auto Target = Durin::GDynamicRHI->RHICreateTexture(Commands, Desc);
		ASSERT_TRUE(Target);
		EXPECT_EQ(Durin::ToMetalPixelFormat(Desc.Format), MTL::PixelFormatR32Float);
		EXPECT_TRUE(Commands.CreateShaderResourceView(Target.GetReference(), Durin::FRHIViewDesc::CreateTextureSRV()));
	});
}

TEST(FMetalRHITextureTests, RequiredColorFormatsPreserveTransferBytes)
{
	@autoreleasepool
	{
		FScopedEnvironmentVariable Backend("DURIN_RHI_BACKEND", "metal");
		constexpr Durin::EPixelFormat Formats[] = {
			Durin::EPixelFormat::R8_UNORM,
			Durin::EPixelFormat::RG8_UNORM,
			Durin::EPixelFormat::R16_UNORM,
			Durin::EPixelFormat::R16_FLOAT,
			Durin::EPixelFormat::R32_FLOAT,
			Durin::EPixelFormat::RGBA8_UNORM,
			Durin::EPixelFormat::BGRA8_UNORM,
			Durin::EPixelFormat::SRGBA8_UNORM,
			Durin::EPixelFormat::SBGRA8_UNORM,
			Durin::EPixelFormat::R11G11B10_FLOAT,
			Durin::EPixelFormat::RGBA16_FLOAT,
			Durin::EPixelFormat::RGBA32_FLOAT,
			Durin::EPixelFormat::RG32_UINT};
		FScopedEnvironmentVariable Execution("DURIN_RHI_EXECUTION", "threaded");
		Durin::Testing::FScopedRHIEnvironment DeviceScope(Durin::ERHIInitializationMode::Headless);
		::Durin::Testing::RunOnRHIRenderingThreadForTests([&] {
			auto& Commands = Durin::FRHICommandListImmediate::Get();
			for (auto Format : Formats)
			{
				SCOPED_TRACE(static_cast<uint32_t>(Format));
				constexpr uint32_t Width = 16;
				constexpr uint32_t Height = 4;
				const uint32_t ByteCount = Width * Height
					* Durin::GetPixelFormatInfo(Format).BytesPerBlock;
				std::vector<uint8_t> Pattern(ByteCount);
				for (uint32_t Index = 0; Index < ByteCount; ++Index)
					Pattern[Index] = static_cast<uint8_t>(Index * 17 + 3);
				auto TextureDesc = Durin::FRHITextureCreateDesc::Create2D(
					"Color format transfer", Width, Height, Format);
				TextureDesc.SetFlags(Durin::ETextureCreateFlags::SourceCopy
					| Durin::ETextureCreateFlags::DestinationCopy
					| Durin::ETextureCreateFlags::CPUReadback);
				ASSERT_TRUE(Durin::GDynamicRHI->RHIIsTextureSupported(TextureDesc));
				auto TextureResult = Durin::GDynamicRHI->RHICreateTexture(Commands, TextureDesc);
				ASSERT_TRUE(TextureResult);
				auto Texture = std::move(TextureResult);
				auto SourceDesc = Durin::FRHIBufferCreateDesc::Create("Color source", ByteCount,
					1, Durin::EBufferUsageFlags::SourceCopy);
				SourceDesc.InitialData = {.Data = Pattern.data(), .Size = ByteCount};
				const auto DestinationDesc = Durin::FRHIBufferCreateDesc::Create(
					"Color destination", ByteCount, 1,
					Durin::EBufferUsageFlags::DestinationCopy
						| Durin::EBufferUsageFlags::KeepCPUAccessible);
				auto SourceResult = Durin::GDynamicRHI->RHICreateBuffer(Commands, SourceDesc);
				auto DestinationResult = Durin::GDynamicRHI->RHICreateBuffer(Commands, DestinationDesc);
				ASSERT_TRUE(SourceResult);
				ASSERT_TRUE(DestinationResult);
				auto Source = std::move(SourceResult);
				auto Destination = std::move(DestinationResult);
				const Durin::FRHIBufferTextureCopyRegion Region{
					.TextureExtent = {.Width = Width, .Height = Height, .Depth = 1}};
				const auto Signal = Commands.BeginGPUSubmission(
					{.Queue = Durin::GDynamicRHI->RHIGetQueueCapabilities().Graphics});
				TransitionCopyTexture(Commands, Texture.GetReference(), Region, Durin::ERHIAccess::TransferWrite);
				Commands.CopyBufferToTexture(Source.GetReference(), Texture.GetReference(),
					{&Region, 1});
				PrepareCopyDestination(Commands, Destination.GetReference());
				TransitionCopyTexture(Commands, Texture.GetReference(), Region, Durin::ERHIAccess::TransferRead);
				Commands.CopyTextureToBuffer(Texture.GetReference(), Destination.GetReference(),
					{&Region, 1});
				Commands.EndGPUSubmission();
				Commands.ImmediateFlush(Durin::EImmediateFlushType::FlushRHIThread,
					Durin::ERHISubmitFlags::SubmitToGPU);
				ASSERT_EQ(Durin::GDynamicRHI->RHIWaitForCompletion(Signal, 1'000'000'000),
					Durin::ERHIGPUWaitResult::Complete);
				const auto* Bytes = static_cast<const uint8_t*>(
					static_cast<Durin::FMetalBuffer*>(Destination.GetReference())->GetHandle()->contents());
				ASSERT_NE(Bytes, nullptr);
				EXPECT_EQ(std::memcmp(Bytes, Pattern.data(), ByteCount), 0);
				Durin::FByteBuffer Readback;
				ASSERT_TRUE(Durin::GDynamicRHI->RHIReadTexture2D(
					Commands, Texture.GetReference(), 0, 0, Readback));
				ASSERT_EQ(Readback.size(), ByteCount);
				EXPECT_EQ(std::memcmp(Readback.data(), Pattern.data(), ByteCount), 0);
				Source = nullptr;
				Destination = nullptr;
				Texture = nullptr;
			}
		});
	}
}

TEST(FMetalRHITextureTests, CubeFaceMipCopiesPreserveTwoLayers)
{
	@autoreleasepool
	{
		FScopedEnvironmentVariable Backend("DURIN_RHI_BACKEND", "metal");
		for (const auto Format : {Durin::EPixelFormat::RGBA8_UNORM,
			Durin::EPixelFormat::RGBA16_FLOAT})
		{
			SCOPED_TRACE(Format == Durin::EPixelFormat::RGBA16_FLOAT ? "RGBA16F" : "RGBA8");
			FScopedEnvironmentVariable Execution("DURIN_RHI_EXECUTION", "threaded");
			Durin::Testing::FScopedRHIEnvironment DeviceScope(Durin::ERHIInitializationMode::Headless);
			::Durin::Testing::RunOnRHIRenderingThreadForTests([&] {
				auto& Commands = Durin::FRHICommandListImmediate::Get();
				auto Desc = Durin::FRHITextureCreateDesc::CreateCube("Cube transfer")
					.SetExtent(8).SetNumMips(2).SetFormat(Format)
					.SetFlags(Durin::ETextureCreateFlags::SourceCopy
						| Durin::ETextureCreateFlags::DestinationCopy
						| Durin::ETextureCreateFlags::CPUReadback);
				ASSERT_TRUE(Durin::GDynamicRHI->RHIIsTextureSupported(Desc));
				auto FirstResult = Durin::GDynamicRHI->RHICreateTexture(Commands, Desc);
				auto SecondResult = Durin::GDynamicRHI->RHICreateTexture(Commands, Desc);
				ASSERT_TRUE(FirstResult);
				ASSERT_TRUE(SecondResult);
				auto First = std::move(FirstResult);
				auto Second = std::move(SecondResult);
				const Durin::FRHITextureViewDesc CubeViewDesc{
					.Usage = Durin::ERHITextureViewUsage::TransferSource,
					.Dimension = Durin::ERHITextureViewDimension::TextureCube,
					.Format = Format,
					.Range = {Durin::ERHITextureAspect::Color, 1, 1, 0, 6}};
				EXPECT_TRUE(Durin::IsTextureViewDescValid(First.GetReference(), CubeViewDesc));
				const uint32_t FaceBytes = 4 * 4 * Durin::GetPixelFormatInfo(Format).BytesPerBlock;
				std::vector<uint8_t> Pattern(FaceBytes * 2);
				for (uint32_t Index = 0; Index < Pattern.size(); ++Index)
					Pattern[Index] = static_cast<uint8_t>(Index * 7 + 9);
				auto SourceDesc = Durin::FRHIBufferCreateDesc::Create("Cube source", Pattern.size(), 1,
					Durin::EBufferUsageFlags::SourceCopy);
				SourceDesc.InitialData = {.Data = Pattern.data(),
					.Size = static_cast<uint32>(Pattern.size())};
				const auto DestinationDesc = Durin::FRHIBufferCreateDesc::Create(
					"Cube destination", Pattern.size(), 1,
					Durin::EBufferUsageFlags::DestinationCopy
						| Durin::EBufferUsageFlags::KeepCPUAccessible);
				auto SourceResult = Durin::GDynamicRHI->RHICreateBuffer(Commands, SourceDesc);
				auto DestinationResult = Durin::GDynamicRHI->RHICreateBuffer(Commands, DestinationDesc);
				ASSERT_TRUE(SourceResult);
				ASSERT_TRUE(DestinationResult);
				auto Source = std::move(SourceResult);
				auto Destination = std::move(DestinationResult);
				const Durin::FRHIBufferTextureCopyRegion Upload{
					.TextureMip = 1, .TextureFirstArrayLayer = 2, .TextureNumArrayLayers = 2,
					.TextureExtent = {.Width = 4, .Height = 4, .Depth = 1}};
				const Durin::FRHITextureCopyRegion Copy{
					.SourceMip = 1, .SourceFirstArrayLayer = 2,
					.DestinationMip = 1, .DestinationFirstArrayLayer = 4,
					.NumArrayLayers = 2,
					.Extent = {.Width = 4, .Height = 4, .Depth = 1}};
				const Durin::FRHIBufferTextureCopyRegion Download{
					.TextureMip = 1, .TextureFirstArrayLayer = 4, .TextureNumArrayLayers = 2,
					.TextureExtent = {.Width = 4, .Height = 4, .Depth = 1}};
				const auto Signal = Commands.BeginGPUSubmission(
					{.Queue = Durin::GDynamicRHI->RHIGetQueueCapabilities().Graphics});
				TransitionCopyTexture(Commands, First.GetReference(), Upload, Durin::ERHIAccess::TransferWrite);
				Commands.CopyBufferToTexture(Source.GetReference(), First.GetReference(), {&Upload, 1});
				TransitionCopyTexture(Commands, Second.GetReference(), Download, Durin::ERHIAccess::TransferWrite);
				TransitionCopyTexture(Commands, First.GetReference(), Upload, Durin::ERHIAccess::TransferRead);
				Commands.CopyTexture(First.GetReference(), Second.GetReference(), {&Copy, 1});
				PrepareCopyDestination(Commands, Destination.GetReference());
				TransitionCopyTexture(Commands, Second.GetReference(), Download, Durin::ERHIAccess::TransferRead);
				Commands.CopyTextureToBuffer(Second.GetReference(), Destination.GetReference(),
					{&Download, 1});
				Commands.EndGPUSubmission();
				Source = nullptr;
				First = nullptr;
				Commands.ImmediateFlush(Durin::EImmediateFlushType::FlushRHIThread,
					Durin::ERHISubmitFlags::SubmitToGPU);
				ASSERT_EQ(Durin::GDynamicRHI->RHIWaitForCompletion(Signal, 1'000'000'000),
					Durin::ERHIGPUWaitResult::Complete);
				const auto* Bytes = static_cast<const uint8_t*>(
					static_cast<Durin::FMetalBuffer*>(Destination.GetReference())->GetHandle()->contents());
				ASSERT_NE(Bytes, nullptr);
				EXPECT_EQ(std::memcmp(Bytes, Pattern.data(), Pattern.size()), 0);
				for (uint32_t Face = 0; Face < 2; ++Face)
				{
					Durin::FByteBuffer Readback;
					ASSERT_TRUE(Durin::GDynamicRHI->RHIReadTexture2D(
						Commands, Second.GetReference(), 1, 4 + Face, Readback));
					ASSERT_EQ(Readback.size(), FaceBytes);
					EXPECT_EQ(std::memcmp(Readback.data(), Pattern.data() + Face * FaceBytes, FaceBytes), 0);
				}
				Destination = nullptr;
				Second = nullptr;
			});
		}
	}
}

TEST(FMetalRHITextureTests, ArrayLayersCopyAcrossCubeBoundary)
{
	@autoreleasepool
	{
		FScopedEnvironmentVariable Backend("DURIN_RHI_BACKEND", "metal");
		for (const bool bCubeArray : {false, true})
		{
			SCOPED_TRACE(bCubeArray ? "cube array" : "2D array");
			FScopedEnvironmentVariable Execution("DURIN_RHI_EXECUTION", "threaded");
			Durin::Testing::FScopedRHIEnvironment DeviceScope(Durin::ERHIInitializationMode::Headless);
			::Durin::Testing::RunOnRHIRenderingThreadForTests([&] {
				auto& Commands = Durin::FRHICommandListImmediate::Get();
				auto Desc = bCubeArray
				? Durin::FRHITextureCreateDesc::CreateCubeArray("Array transfer")
				: Durin::FRHITextureCreateDesc::Create2DArray("Array transfer");
				Desc.SetExtent(8, 8).SetArraySize(bCubeArray ? 12 : 4)
					.SetFormat(Durin::EPixelFormat::RGBA8_UNORM)
					.SetFlags(Durin::ETextureCreateFlags::SourceCopy
						| Durin::ETextureCreateFlags::DestinationCopy
						| Durin::ETextureCreateFlags::CPUReadback);
				ASSERT_TRUE(Durin::GDynamicRHI->RHIIsTextureSupported(Desc));
				auto FirstResult = Durin::GDynamicRHI->RHICreateTexture(Commands, Desc);
				auto SecondResult = Durin::GDynamicRHI->RHICreateTexture(Commands, Desc);
				ASSERT_TRUE(FirstResult);
				ASSERT_TRUE(SecondResult);
				auto First = std::move(FirstResult);
				auto Second = std::move(SecondResult);
				const auto View = Durin::MakeDefaultTextureViewDesc(
					*First, Durin::ERHITextureViewUsage::TransferSource);
				EXPECT_EQ(View.Dimension, bCubeArray
					? Durin::ERHITextureViewDimension::TextureCubeArray
					: Durin::ERHITextureViewDimension::Texture2DArray);
				EXPECT_TRUE(Durin::IsTextureViewDescValid(First.GetReference(), View));
				constexpr uint32_t LayerBytes = 4 * 4 * 4;
				uint8_t Pattern[LayerBytes * 2];
				for (uint32_t Index = 0; Index < sizeof(Pattern); ++Index)
					Pattern[Index] = static_cast<uint8_t>(Index * 11 + 3);
				auto SourceDesc = Durin::FRHIBufferCreateDesc::Create("Array source",
					sizeof(Pattern), 1, Durin::EBufferUsageFlags::SourceCopy);
				SourceDesc.InitialData = {.Data = Pattern, .Size = sizeof(Pattern)};
				const auto DestinationDesc = Durin::FRHIBufferCreateDesc::Create(
					"Array destination", sizeof(Pattern), 1,
					Durin::EBufferUsageFlags::DestinationCopy
						| Durin::EBufferUsageFlags::KeepCPUAccessible);
				auto SourceResult = Durin::GDynamicRHI->RHICreateBuffer(Commands, SourceDesc);
				auto DestinationResult = Durin::GDynamicRHI->RHICreateBuffer(Commands, DestinationDesc);
				ASSERT_TRUE(SourceResult);
				ASSERT_TRUE(DestinationResult);
				auto Source = std::move(SourceResult);
				auto Destination = std::move(DestinationResult);
				const uint32_t FirstLayer = bCubeArray ? 5 : 1;
				const uint32_t LastLayer = bCubeArray ? 8 : 2;
				const Durin::FRHIBufferTextureCopyRegion Upload{
					.TextureFirstArrayLayer = FirstLayer, .TextureNumArrayLayers = 2,
					.TextureExtent = {4, 4, 1}};
				const Durin::FRHITextureCopyRegion Copy{
					.SourceFirstArrayLayer = FirstLayer,
					.DestinationFirstArrayLayer = LastLayer,
					.NumArrayLayers = 2, .Extent = {4, 4, 1}};
				const Durin::FRHIBufferTextureCopyRegion Download{
					.TextureFirstArrayLayer = LastLayer, .TextureNumArrayLayers = 2,
					.TextureExtent = {4, 4, 1}};
				const auto Signal = Commands.BeginGPUSubmission(
					{.Queue = Durin::GDynamicRHI->RHIGetQueueCapabilities().Graphics});
				TransitionCopyTexture(Commands, First.GetReference(), Upload, Durin::ERHIAccess::TransferWrite);
				Commands.CopyBufferToTexture(Source.GetReference(), First.GetReference(), {&Upload, 1});
				TransitionCopyTexture(Commands, Second.GetReference(), Download, Durin::ERHIAccess::TransferWrite);
				TransitionCopyTexture(Commands, First.GetReference(), Upload, Durin::ERHIAccess::TransferRead);
				Commands.CopyTexture(First.GetReference(), Second.GetReference(), {&Copy, 1});
				PrepareCopyDestination(Commands, Destination.GetReference());
				TransitionCopyTexture(Commands, Second.GetReference(), Download, Durin::ERHIAccess::TransferRead);
				Commands.CopyTextureToBuffer(Second.GetReference(), Destination.GetReference(),
					{&Download, 1});
				Commands.EndGPUSubmission();
				Commands.ImmediateFlush(Durin::EImmediateFlushType::FlushRHIThread,
					Durin::ERHISubmitFlags::SubmitToGPU);
				ASSERT_EQ(Durin::GDynamicRHI->RHIWaitForCompletion(Signal, 1'000'000'000),
					Durin::ERHIGPUWaitResult::Complete);
				const auto* Bytes = static_cast<const uint8_t*>(
					static_cast<Durin::FMetalBuffer*>(Destination.GetReference())->GetHandle()->contents());
				ASSERT_NE(Bytes, nullptr);
				EXPECT_EQ(std::memcmp(Bytes, Pattern, sizeof(Pattern)), 0);
				for (uint32_t Layer = 0; Layer < 2; ++Layer)
				{
					Durin::FByteBuffer Readback;
					ASSERT_TRUE(Durin::GDynamicRHI->RHIReadTexture2D(
						Commands, Second.GetReference(), 0, LastLayer + Layer, Readback));
					ASSERT_EQ(Readback.size(), 8u * 8u * 4u);
					for (uint32_t Row = 0; Row < 4; ++Row)
						EXPECT_EQ(std::memcmp(Readback.data() + Row * 8 * 4,
							Pattern + Layer * LayerBytes + Row * 4 * 4, 4 * 4), 0);
				}
				auto PlaneDesc = Durin::FRHITextureCreateDesc::Create2D(
					"Array layer source", 4, 4, Durin::EPixelFormat::RGBA8_UNORM)
					.SetFlags(Durin::ETextureCreateFlags::SourceCopy
						| Durin::ETextureCreateFlags::DestinationCopy);
				auto PlaneResult = Durin::GDynamicRHI->RHICreateTexture(Commands, PlaneDesc);
				ASSERT_TRUE(PlaneResult);
				auto Plane = std::move(PlaneResult);
				const Durin::FRHIBufferTextureCopyRegion PlaneUpload{
					.TextureExtent = {4, 4, 1}};
				const Durin::FRHITextureCopyRegion CrossDimensionCopy{
					.DestinationFirstArrayLayer = 0,
					.Extent = {4, 4, 1}};
				const Durin::FRHIBufferTextureCopyRegion PlaneDownload{
					.TextureExtent = {4, 4, 1}};
				const auto PlaneSignal = Commands.BeginGPUSubmission(
					{.Queue = Durin::GDynamicRHI->RHIGetQueueCapabilities().Graphics});
				TransitionCopyTexture(Commands, Plane.GetReference(), PlaneUpload, Durin::ERHIAccess::TransferWrite);
				Commands.CopyBufferToTexture(Source.GetReference(), Plane.GetReference(),
					{&PlaneUpload, 1});
				TransitionCopyTexture(Commands, Second.GetReference(), PlaneDownload, Durin::ERHIAccess::TransferWrite);
				TransitionCopyTexture(Commands, Plane.GetReference(), PlaneUpload, Durin::ERHIAccess::TransferRead);
				Commands.CopyTexture(Plane.GetReference(), Second.GetReference(),
					{&CrossDimensionCopy, 1});
				TransitionCopyTexture(Commands, Second.GetReference(), PlaneDownload, Durin::ERHIAccess::TransferRead);
				Commands.CopyTextureToBuffer(Second.GetReference(), Destination.GetReference(),
					{&PlaneDownload, 1});
				Commands.EndGPUSubmission();
				Commands.ImmediateFlush(Durin::EImmediateFlushType::FlushRHIThread,
					Durin::ERHISubmitFlags::SubmitToGPU);
				ASSERT_EQ(Durin::GDynamicRHI->RHIWaitForCompletion(PlaneSignal, 1'000'000'000),
					Durin::ERHIGPUWaitResult::Complete);
				EXPECT_EQ(std::memcmp(Bytes, Pattern, LayerBytes), 0);
			});
		}
	}
}

TEST(FMetalRHITextureTests, VolumeMipCopiesPreserveDepthSlices)
{
	@autoreleasepool
	{
		FScopedEnvironmentVariable Backend("DURIN_RHI_BACKEND", "metal");
		FScopedEnvironmentVariable Execution("DURIN_RHI_EXECUTION", "threaded");
		Durin::Testing::FScopedRHIEnvironment DeviceScope(Durin::ERHIInitializationMode::Headless);
		::Durin::Testing::RunOnRHIRenderingThreadForTests([&] {
			auto& Commands = Durin::FRHICommandListImmediate::Get();
			auto Desc = Durin::FRHITextureCreateDesc::Create3D("Volume transfer")
				.SetExtent(4, 4).SetDepth(4).SetNumMips(2)
				.SetFormat(Durin::EPixelFormat::RGBA8_UNORM)
				.SetFlags(Durin::ETextureCreateFlags::SourceCopy
					| Durin::ETextureCreateFlags::DestinationCopy
					| Durin::ETextureCreateFlags::ShaderResource);
			ASSERT_TRUE(Durin::GDynamicRHI->RHIIsTextureSupported(Desc));
			auto FirstResult = Durin::GDynamicRHI->RHICreateTexture(Commands, Desc);
			auto SecondResult = Durin::GDynamicRHI->RHICreateTexture(Commands, Desc);
			ASSERT_TRUE(FirstResult);
			ASSERT_TRUE(SecondResult);
			auto First = std::move(FirstResult);
			auto Second = std::move(SecondResult);
			const Durin::FRHITextureViewDesc VolumeViewDesc{
				.Usage = Durin::ERHITextureViewUsage::TransferSource,
				.Dimension = Durin::ERHITextureViewDimension::Texture3D,
				.Format = Durin::EPixelFormat::RGBA8_UNORM,
				.Range = {Durin::ERHITextureAspect::Color, 1, 1, 0, 1}};
			EXPECT_TRUE(Durin::IsTextureViewDescValid(First.GetReference(), VolumeViewDesc));
			auto SampledView = Commands.CreateShaderResourceView(First.GetReference(),
				Durin::FRHIViewDesc::CreateTextureSRV().SetMipLevel(1));
			ASSERT_TRUE(SampledView);
			EXPECT_EQ(static_cast<Durin::TMetalShaderView<Durin::FRHIShaderResourceView>*>(SampledView.GetReference())
				->GetHandle()->textureType(), MTL::TextureType3D);
			constexpr uint32_t ByteCount = 2 * 2 * 2 * 4;
			uint8_t Pattern[ByteCount];
			for (uint32_t Index = 0; Index < ByteCount; ++Index)
				Pattern[Index] = static_cast<uint8_t>(Index * 11 + 4);
			auto SourceDesc = Durin::FRHIBufferCreateDesc::Create("Volume source", ByteCount, 1,
				Durin::EBufferUsageFlags::SourceCopy);
			SourceDesc.InitialData = {.Data = Pattern, .Size = ByteCount};
			const auto DestinationDesc = Durin::FRHIBufferCreateDesc::Create("Volume destination",
				ByteCount, 1, Durin::EBufferUsageFlags::DestinationCopy
					| Durin::EBufferUsageFlags::KeepCPUAccessible);
			auto SourceResult = Durin::GDynamicRHI->RHICreateBuffer(Commands, SourceDesc);
			auto DestinationResult = Durin::GDynamicRHI->RHICreateBuffer(Commands, DestinationDesc);
			ASSERT_TRUE(SourceResult);
			ASSERT_TRUE(DestinationResult);
			auto Source = std::move(SourceResult);
			auto Destination = std::move(DestinationResult);
			const std::string ShaderSource =
				"#include <metal_stdlib>\nusing namespace metal;\n"
				"kernel void sampleVolume(texture3d<float, access::sample> volume [[texture(0)]], "
				"device uint* result [[buffer(0)]]) { "
				"constexpr sampler nearest(coord::normalized, filter::nearest); "
				"result[0] = uint(volume.sample(nearest, float3(0.25)).r * 255.0f + 0.5f); "
				"result[1] = uint(volume.sample(nearest, float3(0.25, 0.25, 0.75)).r * 255.0f + 0.5f); }\n";
			Durin::FByteBuffer ShaderCode;
			for (char Character : ShaderSource) ShaderCode.push_back(std::byte(Character));
			auto ShaderDesc = Durin::FMetalShaderFixture::Create("MetalVolumeSample",
				Durin::EShaderFrequency::Compute, ShaderCode);
			ShaderDesc.Target = Durin::MetalShaderTarget;
			ShaderDesc.CodeFormat = Durin::EShaderCodeFormat::MslSource;
			ShaderDesc.ComputeThreadGroupSize = {1, 1, 1};
			ShaderDesc.SetEntryPoint("sampleVolume");
			ShaderDesc.Bindings = {
				{0, 0, Durin::ERHIBindingType::Texture, 0, 1},
				{0, 1, Durin::ERHIBindingType::BufferUAV, 0, 1}};
			ShaderDesc.RemapIdentity = Durin::ComputeMetalBindingRemapIdentity(
				Durin::EShaderFrequency::Compute, ShaderDesc.Bindings);
			auto Shader = Durin::GDynamicRHI->RHICreateShader(Durin::FinalizeMetalFixture(ShaderDesc).value());
			ASSERT_TRUE(Shader);
			Durin::FComputePipelineStateInitializer PipelineDesc;
			PipelineDesc.ComputeShader = Shader.GetReference();
			auto Pipeline = Durin::GDynamicRHI->RHICreateComputePipelineState(
				"MetalVolumeSample", PipelineDesc);
			ASSERT_TRUE(Pipeline);
			auto ResultDesc = Durin::FRHIBufferCreateDesc::Create("Volume sample result",
				8, 4, Durin::EBufferUsageFlags::StructuredBuffer
					| Durin::EBufferUsageFlags::UnorderedAccess
					| Durin::EBufferUsageFlags::KeepCPUAccessible);
			auto ResultBuffer = Durin::GDynamicRHI->RHICreateBuffer(Commands, ResultDesc);
			ASSERT_TRUE(ResultBuffer);
			auto ResultView = Commands.CreateUnorderedAccessView(ResultBuffer.GetReference(), Durin::FRHIViewDesc::CreateBufferUAV());
			ASSERT_TRUE(ResultView);
			const std::array<Durin::FRHIShaderParameterResource, 2> Parameters{{
				{.Resource = SampledView.GetReference(), .SetIndex = 0,
					.BindingIndex = 0, .Type = Durin::ERHIBindingType::Texture},
				{.Resource = ResultView.GetReference(), .SetIndex = 0,
					.BindingIndex = 1, .Type = Durin::ERHIBindingType::BufferUAV}}};
			const Durin::FRHIBufferTextureCopyRegion Region{
				.TextureMip = 1,
				.TextureExtent = {.Width = 2, .Height = 2, .Depth = 2}};
			const Durin::FRHITextureCopyRegion Copy{
				.SourceMip = 1, .DestinationMip = 1,
				.Extent = {.Width = 2, .Height = 2, .Depth = 2}};
			const auto Signal = Commands.BeginGPUSubmission(
				{.Queue = Durin::GDynamicRHI->RHIGetQueueCapabilities().Graphics});
			TransitionCopyTexture(Commands, First.GetReference(), Region, Durin::ERHIAccess::TransferWrite);
			Commands.CopyBufferToTexture(Source.GetReference(), First.GetReference(), {&Region, 1});
			TransitionCopyTexture(Commands, Second.GetReference(), Region, Durin::ERHIAccess::TransferWrite);
			TransitionCopyTexture(Commands, First.GetReference(), Region, Durin::ERHIAccess::TransferRead);
			Commands.CopyTexture(First.GetReference(), Second.GetReference(), {&Copy, 1});
			PrepareCopyDestination(Commands, Destination.GetReference());
			TransitionCopyTexture(Commands, Second.GetReference(), Region, Durin::ERHIAccess::TransferRead);
			Commands.CopyTextureToBuffer(Second.GetReference(), Destination.GetReference(),
				{&Region, 1});
			Commands.SwitchPipeline(Durin::ERHIPipeline::Graphics);
			Commands.TransitionInternal({First.GetReference(), SampledView->GetDesc().Texture.Range,
				Durin::ERHIAccess::TransferRead, Durin::ERHIAccess::ComputeShaderRead});
			Commands.TransitionInternal({ResultBuffer.GetReference(),
				Durin::ERHIAccess::Discard, Durin::ERHIAccess::ComputeShaderReadWrite});
			Commands.SetComputePipelineState(*Pipeline);
			Commands.SetShaderParameters(Shader.GetReference(), Parameters);
			Commands.Dispatch(1, 1, 1);
			Commands.EndGPUSubmission();
			Source = nullptr;
			SampledView = nullptr;
			First = nullptr;
			Second = nullptr;
			Commands.ImmediateFlush(Durin::EImmediateFlushType::FlushRHIThread,
				Durin::ERHISubmitFlags::SubmitToGPU);
			ASSERT_EQ(Durin::GDynamicRHI->RHIWaitForCompletion(Signal, 1'000'000'000),
				Durin::ERHIGPUWaitResult::Complete);
			const auto* Bytes = static_cast<const uint8_t*>(
				static_cast<Durin::FMetalBuffer*>(Destination.GetReference())->GetHandle()->contents());
			ASSERT_NE(Bytes, nullptr);
			EXPECT_EQ(std::memcmp(Bytes, Pattern, ByteCount), 0);
			const auto* SampledValue = static_cast<const uint32_t*>(
				static_cast<Durin::FMetalBuffer*>(ResultBuffer.GetReference())
					->GetHandle()->contents());
			ASSERT_NE(SampledValue, nullptr);
			EXPECT_EQ(SampledValue[0], Pattern[0]);
			EXPECT_EQ(SampledValue[1], Pattern[ByteCount / 2]);
			Destination = nullptr;
		});
	}
}

TEST(FMetalRHITextureTests, PitchedVolumeUploadPreservesVoxelBox)
{
	@autoreleasepool
	{
		FScopedEnvironmentVariable Backend("DURIN_RHI_BACKEND", "metal");
		FScopedEnvironmentVariable Execution("DURIN_RHI_EXECUTION", "threaded");
		Durin::Testing::FScopedRHIEnvironment DeviceScope(Durin::ERHIInitializationMode::Headless);
		::Durin::Testing::RunOnRHIRenderingThreadForTests([&] {
			auto& Commands = Durin::FRHICommandListImmediate::Get();
			auto Desc = Durin::FRHITextureCreateDesc::Create3D("Pitched volume")
				.SetExtent(4, 4).SetDepth(4).SetFormat(Durin::EPixelFormat::RGBA8_UNORM)
				.SetFlags(Durin::ETextureCreateFlags::SourceCopy
					| Durin::ETextureCreateFlags::DestinationCopy);
			auto TextureResult = Durin::GDynamicRHI->RHICreateTexture(Commands, Desc);
			ASSERT_TRUE(TextureResult);
			auto Texture = std::move(TextureResult);
			constexpr uint32_t RowPitch = 4 * 4;
			constexpr uint32_t DepthPitch = RowPitch * 4;
			constexpr uint32_t OutputSize = 2 * 2 * 2 * 4;
			uint8_t Source[DepthPitch * 4];
			const Durin::FUpdateTextureRegion3D Update(
				1, 1, 1, 1, 1, 1, 2, 2, 2);
			const Durin::FRHIBufferTextureCopyRegion Copy{
				.TextureOffset = {1, 1, 1},
				.TextureExtent = {.Width = 2, .Height = 2, .Depth = 2}};
			for (bool bExplicitSubmission : {false, true})
			{
				SCOPED_TRACE(bExplicitSubmission);
				for (uint32_t Index = 0; Index < sizeof(Source); ++Index)
					Source[Index] = static_cast<uint8_t>(Index * 5 + (bExplicitSubmission ? 17 : 3));
				uint8_t Expected[OutputSize];
				for (uint32_t Z = 0; Z < 2; ++Z)
					for (uint32_t Y = 0; Y < 2; ++Y)
						std::memcpy(Expected + Z * 2 * 2 * 4 + Y * 2 * 4,
							Source + (Z + 1) * DepthPitch + (Y + 1) * RowPitch + 4,
							2 * 4);
				const auto BufferDesc = Durin::FRHIBufferCreateDesc::Create(
					"Volume upload readback", OutputSize, 1,
					Durin::EBufferUsageFlags::DestinationCopy
						| Durin::EBufferUsageFlags::KeepCPUAccessible);
				auto BufferResult = Durin::GDynamicRHI->RHICreateBuffer(Commands, BufferDesc);
				ASSERT_TRUE(BufferResult);
				auto Buffer = std::move(BufferResult);
				Durin::FRHIGPUSyncPointRef Signal;
				if (bExplicitSubmission)
					Signal = Commands.BeginGPUSubmission(
						{.Queue = Durin::GDynamicRHI->RHIGetQueueCapabilities().Graphics});
				Commands.UpdateTexture3D(Texture.GetReference(),
					0, Update, RowPitch, DepthPitch, std::as_bytes(std::span{Source}));
				if (!bExplicitSubmission)
					Signal = Commands.BeginGPUSubmission(
						{.Queue = Durin::GDynamicRHI->RHIGetQueueCapabilities().Graphics});
				Commands.Transition({Texture.GetReference(), {Durin::ERHITextureAspect::Color, 0, 1, 0, 1},
					Durin::ERHIAccess::TransferWrite, Durin::ERHIAccess::TransferRead});
				PrepareCopyDestination(Commands, Buffer.GetReference());
				Commands.CopyTextureToBuffer(Texture.GetReference(), Buffer.GetReference(),
					{&Copy, 1});
				Commands.EndGPUSubmission();
				Commands.ImmediateFlush(Durin::EImmediateFlushType::FlushRHIThread,
					Durin::ERHISubmitFlags::SubmitToGPU);
				ASSERT_EQ(Durin::GDynamicRHI->RHIWaitForCompletion(Signal, 1'000'000'000),
					Durin::ERHIGPUWaitResult::Complete);
				const auto* Output = static_cast<const uint8_t*>(
					static_cast<Durin::FMetalBuffer*>(Buffer.GetReference())->GetHandle()->contents());
				ASSERT_NE(Output, nullptr);
				EXPECT_EQ(std::memcmp(Output, Expected, OutputSize), 0);
				Buffer = nullptr;
			}
			Texture = nullptr;
		});
	}
}

TEST(FMetalRHIPipelineTests, CppPipelineOwnersSurvivePoolsAndAsyncCacheTeardown)
{
	FScopedEnvironmentVariable Backend("DURIN_RHI_BACKEND", "metal");
	for (const char* Mode : {"inline", "threaded"})
	{
		SCOPED_TRACE(Mode);
		FScopedEnvironmentVariable Execution("DURIN_RHI_EXECUTION", Mode);
		std::optional<Durin::Testing::FScopedRHIEnvironment> DeviceScope(std::in_place, Durin::ERHIInitializationMode::Headless);
		__weak id<MTLFunction> WeakFunction;
		__weak id<MTLComputePipelineState> WeakPipeline;
		Durin::FComputePipelineStateRef First;
		Durin::FComputePipelineStateRef Replacement;
		::Durin::Testing::RunOnRHIRenderingThreadForTests([&] {
			@autoreleasepool
			{
				const std::string Source = "#include <metal_stdlib>\nusing namespace metal;\nkernel void mainA() {}\nkernel void mainB() {}\nkernel void mainC() {}\n";
				Durin::FByteBuffer Code;
				for (char Character : Source) Code.push_back(std::byte(Character));
				auto Desc = Durin::FMetalShaderFixture::Create("pool pipeline",
					Durin::EShaderFrequency::Compute, Code);
				Desc.Target = Durin::MetalShaderTarget;
				Desc.CodeFormat = Durin::EShaderCodeFormat::MslSource;
				Desc.ComputeThreadGroupSize = {1, 1, 1};
				Desc.RemapIdentity = Durin::ComputeMetalBindingRemapIdentity(
					Desc.Frequency, Desc.Bindings);
				Desc.SetEntryPoint("mainA");
				auto Shader = Durin::GDynamicRHI->RHICreateShader(Durin::FinalizeMetalFixture(Desc).value());
				ASSERT_TRUE(Shader);
				WeakFunction = (__bridge id<MTLFunction>)static_cast<void*>(
					static_cast<Durin::FMetalShader*>(Shader.GetReference())->GetFunction());
				Durin::FComputePipelineStateInitializer Initializer;
				Initializer.ComputeShader = Shader.GetReference();
				auto* Cache = Durin::GDynamicRHI->RHIGetPipelineStateCache();
				ASSERT_NE(Cache, nullptr);
				auto Requested = Cache->GetCompute(Initializer, "first");
				ASSERT_TRUE(Requested);
				First = Requested;
				Desc.SetEntryPoint("mainB");
				auto OtherShader = Durin::GDynamicRHI->RHICreateShader(Durin::FinalizeMetalFixture(Desc).value());
				ASSERT_TRUE(OtherShader);
				Initializer.ComputeShader = OtherShader.GetReference();
				auto Other = Cache->GetCompute(Initializer, "replacement");
				ASSERT_TRUE(Other);
				Replacement = Other;
				Shader = nullptr;
				OtherShader = nullptr;
				ASSERT_EQ(First->Wait(), Durin::ERHIPipelineState::Ready);
				ASSERT_EQ(Replacement->Wait(), Durin::ERHIPipelineState::Ready);
				Desc.SetEntryPoint("mainC");
				auto LateShader = Durin::GDynamicRHI->RHICreateShader(Durin::FinalizeMetalFixture(Desc).value());
				ASSERT_TRUE(LateShader);
				Initializer.ComputeShader = LateShader.GetReference();
				auto Late = Cache->GetCompute(Initializer, "close outstanding");
				ASSERT_TRUE(Late);
				LateShader = nullptr;
				Cache->Shutdown();
				EXPECT_NE(Late->GetState(), Durin::ERHIPipelineState::Pending);
				EXPECT_TRUE(Late->GetState() == Durin::ERHIPipelineState::Ready
					|| Late->GetState() == Durin::ERHIPipelineState::Canceled);
				if (Late->GetState() == Durin::ERHIPipelineState::Canceled)
					EXPECT_FALSE(Late->GetRHIPipeline());
				auto Native = First->GetRHIPipeline();
				ASSERT_TRUE(Native);
				EXPECT_NE(Native.GetReference(), Replacement->GetRHIPipeline().GetReference());
				WeakPipeline = (__bridge id<MTLComputePipelineState>)static_cast<void*>(
					static_cast<Durin::FMetalComputePipelineState*>(Native.GetReference())->GetPipeline());
			}
			EXPECT_NE(WeakFunction, nil);
			EXPECT_NE(WeakPipeline, nil);
		});
		@autoreleasepool
		{
			const auto Outcome = First->GetStateObservation();
			First.reset();
			Replacement.reset();
			DeviceScope.reset();
			EXPECT_EQ(Outcome.GetState(), Durin::ERHIPipelineState::Ready);
		}
		EXPECT_EQ(WeakFunction, nil);
		EXPECT_EQ(WeakPipeline, nil);
	}
}

TEST(FMetalRHISubmissionTests, DelayedGPUCompletionRetainsPayloadAndShutdownDrainsCallbacks)
{
	FScopedEnvironmentVariable Backend("DURIN_RHI_BACKEND", "metal");
	for (const char* Mode : {"inline", "threaded"})
	for (bool bShutdownWhilePending : {false, true})
	{
		SCOPED_TRACE(Mode);
		SCOPED_TRACE(bShutdownWhilePending);
		FScopedEnvironmentVariable Execution("DURIN_RHI_EXECUTION", Mode);
		std::optional<Durin::Testing::FScopedRHIEnvironment> DeviceScope(std::in_place, Durin::ERHIInitializationMode::Headless);
		auto& Commands = Durin::FRHICommandListImmediate::Get();
		__weak id<MTLBuffer> WeakOutput;
		__weak id<MTLComputePipelineState> WeakPipeline;
		auto Queue = NS::RetainPtr(Durin::GetMetalSubmissionQueue(*Durin::GDynamicRHI));
		ASSERT_TRUE(Queue);
		auto Event = NS::TransferPtr(Queue->device()->newSharedEvent());
		ASSERT_TRUE(Event);
		auto WaitCommand = NS::RetainPtr(Queue->commandBuffer());
		ASSERT_TRUE(WaitCommand);
		struct FOpenGate
		{
			MTL::SharedEvent* Event;
			auto Open() const -> void { if (Event) Event->setSignaledValue(1); }
			~FOpenGate() { Open(); }
		} OpenGate{Event.get()};
		Durin::FBufferRHIRef Destination;
		Durin::FRHIGPUSyncPointRef Signal;
		std::shared_ptr<Durin::FRHITextureReadback> Readback;
		::Durin::Testing::RunOnRHIRenderingThreadForTests([&] {
			@autoreleasepool
			{
				const std::string Source = "#include <metal_stdlib>\nusing namespace metal;\n"
					"kernel void delayed("
					"device uint* result [[buffer(0)]]) { "
					"result[0] = 0x12345678u; }\n";
				Durin::FByteBuffer Code;
				for (char Character : Source) Code.push_back(std::byte(Character));
				auto ShaderDesc = Durin::FMetalShaderFixture::Create("delayed payload",
					Durin::EShaderFrequency::Compute, Code);
				ShaderDesc.Target = Durin::MetalShaderTarget;
				ShaderDesc.CodeFormat = Durin::EShaderCodeFormat::MslSource;
				ShaderDesc.ComputeThreadGroupSize = {1, 1, 1};
				ShaderDesc.SetEntryPoint("delayed");
				ShaderDesc.Bindings = {{0, 0, Durin::ERHIBindingType::BufferUAV, 0, 1}};
				ShaderDesc.RemapIdentity = Durin::ComputeMetalBindingRemapIdentity(
					ShaderDesc.Frequency, ShaderDesc.Bindings);
				auto Shader = Durin::GDynamicRHI->RHICreateShader(Durin::FinalizeMetalFixture(ShaderDesc).value());
				ASSERT_TRUE(Shader);
				Durin::FComputePipelineStateInitializer Initializer;
				Initializer.ComputeShader = Shader.GetReference();
				auto Pipeline = Durin::GDynamicRHI->RHICreateComputePipelineState("delayed", Initializer);
				ASSERT_TRUE(Pipeline);
				WeakPipeline = (__bridge id<MTLComputePipelineState>)static_cast<void*>(
					static_cast<Durin::FMetalComputePipelineState*>(Pipeline.GetReference())->GetPipeline());
				const uint32_t Zero = 0;
				auto BufferDesc = Durin::FRHIBufferCreateDesc::Create("gate", 4, 4,
					Durin::EBufferUsageFlags::StructuredBuffer | Durin::EBufferUsageFlags::UnorderedAccess
						| Durin::EBufferUsageFlags::KeepCPUAccessible | Durin::EBufferUsageFlags::SourceCopy);
				BufferDesc.InitialData = {.Data = &Zero, .Size = sizeof(Zero)};
				auto OutputResult = Durin::GDynamicRHI->RHICreateBuffer(Commands, BufferDesc);
				ASSERT_TRUE(OutputResult);
				auto Output = std::move(OutputResult);
				WeakOutput = (__bridge id<MTLBuffer>)static_cast<void*>(
					static_cast<Durin::FMetalBuffer*>(Output.GetReference())->GetHandle());
				const auto DestinationDesc = Durin::FRHIBufferCreateDesc::Create("delayed result", 4, 4,
					Durin::EBufferUsageFlags::DestinationCopy | Durin::EBufferUsageFlags::KeepCPUAccessible);
				auto DestinationResult = Durin::GDynamicRHI->RHICreateBuffer(Commands, DestinationDesc);
				ASSERT_TRUE(DestinationResult);
				Destination = std::move(DestinationResult);
				auto OutputView = Commands.CreateUnorderedAccessView(Output.GetReference(), Durin::FRHIViewDesc::CreateBufferUAV());
				ASSERT_TRUE(OutputView);
				const Durin::FRHIShaderParameterResource Parameter{
					.Resource = OutputView.GetReference(), .SetIndex = 0, .BindingIndex = 0,
					.Type = Durin::ERHIBindingType::BufferUAV};
				auto TextureDesc = Durin::FRHITextureCreateDesc::Create2D("delayed readback", 1, 1,
					Durin::EPixelFormat::RGBA8_UNORM);
				TextureDesc.SetFlags(Durin::ETextureCreateFlags::DestinationCopy
					| Durin::ETextureCreateFlags::CPUReadback);
				auto TextureResult = Durin::GDynamicRHI->RHICreateTexture(Commands, TextureDesc);
				ASSERT_TRUE(TextureResult);
				auto Texture = std::move(TextureResult);
				const Durin::FByteBuffer Pixels{std::byte{1}, std::byte{2}, std::byte{3}, std::byte{4}};
				Commands.UpdateTexture2D(Texture.GetReference(), 0, 0, {0, 0, 0, 0, 1, 1}, 4, Pixels);
				Commands.BlockUntilGPUIdle();
				WaitCommand->encodeWait(Event.get(), 1);
				WaitCommand->commit();
				Signal = Commands.BeginGPUSubmission(
					{.Queue = Durin::GDynamicRHI->RHIGetQueueCapabilities().Compute});
				Commands.SwitchPipeline(Durin::ERHIPipeline::Graphics);
				Commands.TransitionInternal({Output.GetReference(),
					Durin::ERHIAccess::GraphicsShaderReadWrite, Durin::ERHIAccess::ComputeShaderReadWrite});
				Commands.SetComputePipelineState(*Pipeline);
				Commands.SetShaderParameters(Shader.GetReference(), {&Parameter, 1});
				Commands.Dispatch(1, 1, 1);
				const Durin::FRHIBufferCopyRegion Copy{.Size = 4};
				Commands.TransitionInternal({Output.GetReference(),
					Durin::ERHIAccess::ComputeShaderReadWrite, Durin::ERHIAccess::TransferRead});
				PrepareCopyDestination(Commands, Destination.GetReference());
				Commands.CopyBuffer(Output.GetReference(), Destination.GetReference(), {&Copy, 1});
				Readback = Commands.EnqueueTextureReadback(Texture.GetReference());
				Commands.EndGPUSubmission();
				Shader = nullptr;
				Pipeline = nullptr;
				OutputView = nullptr;
				Output = nullptr;
				Texture = nullptr;
				Commands.ImmediateFlush(Durin::EImmediateFlushType::FlushRHIThread,
					Durin::ERHISubmitFlags::SubmitToGPU | Durin::ERHISubmitFlags::DeleteResources);
			}
			EXPECT_NE(WeakOutput, nil);
			EXPECT_NE(WeakPipeline, nil);
			EXPECT_EQ(Readback->GetState(), Durin::ERHITextureReadbackState::Pending);
			EXPECT_EQ(Durin::GDynamicRHI->RHIWaitForCompletion(Signal, 1'000'000),
				Durin::ERHIGPUWaitResult::Timeout);
			const auto Stats = Durin::GDynamicRHI->RHIGetDiagnosticSnapshot();
			EXPECT_EQ(Stats.Completion.PendingSubmissions > 0, Durin::IsRHICommandDiagnosticsEnabled());
			EXPECT_EQ(Stats.Memory.GPUWaitNanoseconds > 0, Durin::IsRHICommandDiagnosticsEnabled());
		});
		if (bShutdownWhilePending)
		{
			std::jthread Release([&] {
				std::this_thread::sleep_for(std::chrono::milliseconds(20));
				OpenGate.Open();
			});
			DeviceScope.reset();
		}
		else
		{
			OpenGate.Open();
			ASSERT_EQ(Durin::GDynamicRHI->RHIWaitForCompletion(Signal, 1'000'000'000),
				Durin::ERHIGPUWaitResult::Complete);
			DeviceScope.reset();
		}
		EXPECT_EQ(Readback->GetState(), Durin::ERHITextureReadbackState::Ready);
		Durin::FByteBuffer Actual;
		ASSERT_TRUE(Readback->TakePixels(Actual));
		EXPECT_EQ(Actual, (Durin::FByteBuffer{std::byte{1}, std::byte{2}, std::byte{3}, std::byte{4}}));
		EXPECT_EQ(*static_cast<const uint32_t*>(
			static_cast<Durin::FMetalBuffer*>(Destination.GetReference())->GetHandle()->contents()), 0x12345678u);
		OpenGate.Event = nullptr;
		@autoreleasepool { WaitCommand.reset(); Queue.reset(); Event.reset(); Destination = nullptr; }
		EXPECT_EQ(WeakOutput, nil);
		EXPECT_EQ(WeakPipeline, nil);
	}
}

TEST(FMetalRHISubmissionTests, EmptySubmissionsCompleteInBothExecutionModes)
{
	FScopedEnvironmentVariable Backend("DURIN_RHI_BACKEND", "metal");
	for (const char* Mode : {"inline", "threaded"})
	{
		SCOPED_TRACE(Mode);
		FScopedEnvironmentVariable Execution("DURIN_RHI_EXECUTION", Mode);
		Durin::Testing::FScopedRHIEnvironment DeviceScope(Durin::ERHIInitializationMode::Headless);
		::Durin::Testing::RunOnRHIRenderingThreadForTests([&] {
			auto& Commands = Durin::FRHICommandListImmediate::Get();
			for (int Round = 0; Round < 16; ++Round)
			{
				const auto Signal = Commands.BeginGPUSubmission(
					{.Queue = Durin::GDynamicRHI->RHIGetQueueCapabilities().Graphics});
				Commands.EndGPUSubmission();
				Commands.ImmediateFlush(Durin::EImmediateFlushType::FlushRHIThread,
					Durin::ERHISubmitFlags::SubmitToGPU);
				EXPECT_EQ(Durin::GDynamicRHI->RHIWaitForCompletion(Signal, 1'000'000'000),
					Durin::ERHIGPUWaitResult::Complete);
			}
		});
	}
}

TEST(FMetalRHIViewportTests, CppLayerOwnershipSurvivesPresentationUntilTeardown)
{
	FScopedEnvironmentVariable Backend("DURIN_RHI_BACKEND", "metal");
	for (const char* Mode : {"inline", "threaded"})
	{
		SCOPED_TRACE(Mode);
		FScopedEnvironmentVariable Execution("DURIN_RHI_EXECUTION", Mode);
		__weak FMetalQualificationLayer* WeakLayer;
		@autoreleasepool
		{
			std::optional<Durin::Testing::FScopedRHIEnvironment> DeviceScope(std::in_place, Durin::ERHIInitializationMode::Headless);
			FMetalQualificationLayer* Layer = [FMetalQualificationLayer layer];
			WeakLayer = Layer;
			void* Handle = (__bridge void*)Layer;
			const Durin::FRHIPresentationTarget Target{.PlatformTarget =
				std::make_shared<Durin::FMacOSPresentationTarget>(Handle,
					reinterpret_cast<CA::MetalLayer*>(Handle))};
			::Durin::Testing::RunOnRHIRenderingThreadForTests([&] {
				Durin::FRHIViewportCreateInfo Info;
				Info.PresentationTarget = Target;
				Info.SizeX = 8;
				Info.SizeY = 8;
				auto Viewport = Durin::GDynamicRHI->RHICreateViewport(Info);
				ASSERT_TRUE(Viewport);
				Layer = nil;
				// The platform handle is borrowed; the viewport owns a separate layer reference.
				auto& Commands = Durin::FRHICommandListImmediate::Get();
				Commands.BeginDrawingViewport(Viewport.GetReference(), nullptr);
				Commands.EndDrawingViewport(Viewport.GetReference(), true, true);
				Commands.BlockUntilGPUIdle();
				Commands.ImmediateFlush(Durin::EImmediateFlushType::FlushRHIThread);
				ASSERT_NE(WeakLayer, nil);
				EXPECT_EQ(WeakLayer.AcquisitionCount, 1u);
				EXPECT_EQ(WeakLayer.SuccessfulAcquisitionCount, 1u);
				EXPECT_TRUE(WeakLayer.displaySyncEnabled);
				Viewport = nullptr;
			});
			DeviceScope.reset();
			[CATransaction flush];
		}
		for (int Attempt = 0; WeakLayer && Attempt < 20; ++Attempt)
		{
			@autoreleasepool
			{
				[[NSRunLoop currentRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.01]];
				[CATransaction flush];
			}
		}
		EXPECT_EQ(WeakLayer, nil);
	}
}


TEST(FMetalRHITransitionTests, RejectsForeignResourcesAtReplay)
{
	using namespace Durin;
	FScopedEnvironmentVariable Backend("DURIN_RHI_BACKEND", "metal");
	FScopedEnvironmentVariable Execution("DURIN_RHI_EXECUTION", "inline");
	Testing::FScopedRHIEnvironment DeviceScope(ERHIInitializationMode::Headless);
	Testing::RunOnRHIRenderingThreadForTests([] {
		auto Buffer = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create("Foreign", 64, 4, EBufferUsageFlags::SourceCopy));
		auto Texture = MakeRefCount<FRHITexture>(FRHITextureCreateDesc::Create2D("Foreign", 4, 4, EPixelFormat::RGBA8_UNORM)
			.SetFlags(ETextureCreateFlags::SourceCopy));
		auto Replay = [](const FRHITransitionInfo& Info) {
			auto& Commands = FRHICommandListImmediate::Get();
			Commands.BeginGPUSubmission({.Queue = GDynamicRHI->RHIGetQueueCapabilities().Graphics});
			Commands.TransitionInternal(Info);
			Commands.EndGPUSubmission();
			Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
		};
		EXPECT_DEATH(Replay(FRHITransitionInfo::Whole(Buffer, ERHIAccess::Discard, ERHIAccess::TransferRead)), "native buffer");
		EXPECT_DEATH(Replay(FRHITransitionInfo::Whole(Texture, ERHIAccess::Discard, ERHIAccess::TransferRead)), "native texture");
	});
}

TEST(FMetalRHIBufferTests, TextureReadsDoNotConsumeBufferReadbackBudget)
{
	using namespace Durin;
	FScopedEnvironmentVariable Backend("DURIN_RHI_BACKEND", "metal");
	for (const char* Mode : {"inline", "threaded"})
	{
		SCOPED_TRACE(Mode);
		FScopedEnvironmentVariable Execution("DURIN_RHI_EXECUTION", Mode);
		Testing::FScopedRHIEnvironment DeviceScope(ERHIInitializationMode::Headless);
		Testing::RunOnRHIRenderingThreadForTests([] {
			auto& Commands = FRHICommandListImmediate::Get();
			const uint32 Word = 0x12345678;
			auto Desc = FRHIBufferCreateDesc::Create("Readback word", 4, 4, EBufferUsageFlags::SourceCopy);
			Desc.InitialData = {.Data = &Word, .Size = sizeof(Word)};
			auto Buffer = GDynamicRHI->RHICreateBuffer(Commands, Desc);
			ASSERT_TRUE(Buffer);
			auto Texture = GDynamicRHI->RHICreateTexture(Commands,
				FRHITextureCreateDesc::Create2D("Readback pixel", 1, 1, EPixelFormat::RGBA8_UNORM)
					.SetFlags(ETextureCreateFlags::DestinationCopy | ETextureCreateFlags::CPUReadback));
			ASSERT_TRUE(Texture);
			const uint8 Pixel[] = {1, 2, 3, 4};
			Commands.UpdateTexture2D(Texture, 0, 0, {0, 0, 0, 0, 1, 1}, sizeof(Pixel), std::as_bytes(std::span{Pixel}));

			struct FCase { const char* Name; int Before; int Textures; int After; };
			for (const auto& Case : {FCase{"textures first", 0, 8, 1}, FCase{"buffer first", 1, 8, 0},
				FCase{"buffer limit", 9, 0, 0}})
			{
				SCOPED_TRACE(Case.Name);
				std::vector<FRHIGPUBufferReadback> Reads(Case.Before + Case.After);
				std::vector<std::shared_ptr<FRHITextureReadback>> Pixels;
				auto Signal = Commands.BeginGPUSubmission({.Queue = GDynamicRHI->RHIGetQueueCapabilities().Graphics});
				for (auto& Read : std::span(Reads).first(Case.Before)) Read.EnqueueCopy(Commands, Buffer);
				for (int i = 0; i < Case.Textures; ++i) Pixels.push_back(Commands.EnqueueTextureReadback(Texture));
				for (auto& Read : std::span(Reads).last(Case.After)) Read.EnqueueCopy(Commands, Buffer);
				Commands.EndGPUSubmission();
				Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread, ERHISubmitFlags::SubmitToGPU);
				ASSERT_EQ(GDynamicRHI->RHIWaitForCompletion(Signal, 5'000'000'000), ERHIGPUWaitResult::Complete);
				for (auto& Request : Pixels)
				{
					FByteBuffer Bytes;
					ASSERT_TRUE(Request->TakePixels(Bytes));
					ASSERT_EQ(Bytes.size(), sizeof(Pixel));
					EXPECT_EQ(std::memcmp(Bytes.data(), Pixel, sizeof(Pixel)), 0);
				}
				if (Reads.size() > 8)
				{
					EXPECT_EQ(Reads.back().GetState(), ERHIGPUReadbackState::Failed);
					EXPECT_EQ(Reads.back().GetDataSize(), 0u);
				}
				for (auto& Read : std::span(Reads).first(std::min<size_t>(8, Reads.size())))
				{
					ASSERT_EQ(Read.GetState(), ERHIGPUReadbackState::Ready);
					ASSERT_EQ(Read.GetDataSize(), sizeof(Word));
					const auto* Data = Read.Lock(sizeof(Word));
					ASSERT_NE(Data, nullptr);
					EXPECT_EQ(std::memcmp(Data, &Word, sizeof(Word)), 0);
					Read.Unlock();
				}
			}
		});
	}
}

TEST(FMetalRHIBufferTests, ReadbackBudgetChargesReusedCapacityAndRecoversAfterBatchCancellation)
{
	using namespace Durin;
	FScopedEnvironmentVariable Backend("DURIN_RHI_BACKEND", "metal");
	FScopedEnvironmentVariable Execution("DURIN_RHI_EXECUTION", "inline");
	Testing::FScopedRHIEnvironment DeviceScope(ERHIInitializationMode::Headless);
	Testing::RunOnRHIRenderingThreadForTests([] {
		const FMetalAutoreleasePool Pool;
		auto State = std::make_shared<FMetalSubmissionState>(NS::RetainPtr(GetMetalSubmissionQueue(*GDynamicRHI)));
		auto Context = CreateMetalCommandContext(State);
		auto Buffer = GDynamicRHI->RHICreateBuffer(FRHICommandListImmediate::Get(),
			FRHIBufferCreateDesc::Create("Cancellation", 4, 4, EBufferUsageFlags::SourceCopy));
		ASSERT_TRUE(Buffer);
		constexpr uint64 MiB = 1024 * 1024;
		auto& Budget = State->ReadbackPool;
		auto Large = Budget.TryAcquireBuffer(16 * MiB);
		ASSERT_TRUE(Large);
		auto Original = NS::RetainPtr(Large->GetHandle());
		Large.reset();

		auto Signal = FRHIGPUSyncPoint::Create();
		auto StateAtRelease = std::make_shared<std::optional<ERHIGPUSubmissionState>>();
		Context->RHISetReplayStorageOwner(std::shared_ptr<void>(Buffer.GetReference(), [Signal, StateAtRelease](void*) {
			*StateAtRelease = Signal.GetState();
		}));
		Context->RHIBeginGPUSubmission({.Queue = FRHIQueueId{0}});
		auto Request = std::make_shared<RHIPrivate::FReadbackState>();
		Request->BeginCopy();
		Context->RHIEnqueueBufferReadback(Buffer, 0, 4, Request);
		auto Remaining = Budget.TryAcquireBuffer(48 * MiB);
		ASSERT_TRUE(Remaining);
		auto Excess = std::make_shared<RHIPrivate::FReadbackState>();
		Excess->BeginCopy();
		Context->RHIEnqueueBufferReadback(Buffer, 0, 4, Excess);
		EXPECT_EQ(Excess->GetState(), ERHIGPUReadbackState::Failed);
		EXPECT_FALSE(Excess->IsInFlight());
		Context->RHIEndGPUSubmission(Signal);
		// The same replay segment can still be attached to the next open recording.
		Context->RHIBeginGPUSubmission({.Queue = FRHIQueueId{0}});
		EXPECT_FALSE(StateAtRelease->has_value());
		EXPECT_TRUE(Request->IsInFlight());
		Context.reset();
		EXPECT_EQ(*StateAtRelease, ERHIGPUSubmissionState::Pending);
		EXPECT_EQ(Signal.GetState(), ERHIGPUSubmissionState::Canceled);
		EXPECT_EQ(Request->GetState(), ERHIGPUReadbackState::Canceled);
		EXPECT_FALSE(Request->IsInFlight());
		auto Recovered = Budget.TryAcquireBuffer(4);
		ASSERT_TRUE(Recovered);
		EXPECT_EQ(Recovered->GetHandle(), Original.get());
		EXPECT_EQ(Recovered->GetSize(), 4u);
		EXPECT_FALSE(Budget.TryAcquireBuffer(4));
	});
}
