#include "MetalShaderFormat.h"
#include "Backend/RHIShaderCache.h"
#include "Backend/RHICreation.h"
#include "DynamicRHI.h"
#include "Backend/RHIValidation.h"
#include "RHIContext.h"
#include "MacOS/MacOSPresentationTarget.h"
#include "Backend/RHICompletionBackend.h"
#include "MetalAutoreleasePool.h"
#include "MetalBuffer.h"
#include "MetalCommandContext.h"
#include "MetalCppDevice.h"
#include "MetalDeviceProfile.h"
#include "MetalPipeline.h"
#include "MetalPrivateHeap.h"
#include "MetalSubmission.h"
#include "MetalSampler.h"
#include "MetalTexture.h"
#include "MetalViewport.h"
#include "MetalResourceDescriptors.h"
#include "MetalResourceState.h"
#include "RHICommandList.h"
#include "RHIThread.h"
#include "CoreGlobals.h"
#include "RHIPipelineCreation.h"

namespace Durin
{

	FMetalBuffer::FMetalBuffer(const FRHIBufferCreateDesc& Desc, NS::SharedPtr<MTL::Buffer> InBuffer,
		std::shared_ptr<FMetalPlacement> InPlacement)
		: FRHIBuffer(Desc), Buffer(std::move(InBuffer)), Placement(std::move(InPlacement))
	{
		if (Desc.InitialData.Data && Desc.InitialData.Size)
		{
			const auto CanonicalAccess = GetMetalCanonicalBufferAccess(Desc.Usage);
			const auto Access = CanonicalAccess == ERHIAccess::None ? ERHIAccess::HostWrite : CanonicalAccess;
			RHIValidation::SetAccess({this}, Access);
			if (Desc.InitialData.Size == Desc.Size) SetTrackedAccess({Access, ERHIPipeline::Graphics});
		}
	}

	auto FMetalSharedBuffers::Allocate(ERHIMemoryAllocationClass Intent, uint64 Bytes, const void* Data) const
		-> NS::SharedPtr<MTL::Buffer>
	{
		require(Intent == ERHIMemoryAllocationClass::DynamicUpload || Intent == ERHIMemoryAllocationClass::TransferUpload
			|| Intent == ERHIMemoryAllocationClass::TransferReadback);
		auto Buffer = NS::TransferPtr(Data ? Device->newBuffer(Data, Bytes, MTL::ResourceStorageModeShared)
			: Device->newBuffer(Bytes, MTL::ResourceStorageModeShared));
		if (Diagnostics->bEnabled)
		{
			std::lock_guard Lock(Diagnostics->Mutex);
			auto& Stats = Diagnostics->Memory.Classes[static_cast<uint32>(Intent)];
			if (Buffer)
			{
				++Stats.AllocationCount;
				Stats.AllocationBytes += Buffer->allocatedSize();
				Stats.PeakAllocationBytes = std::max<uint64>(Stats.PeakAllocationBytes, Buffer->allocatedSize());
			}
			else ++Stats.AllocationFailureCount;
		}
		return Buffer;
	}

	FMetalUniformBuffer::FMetalUniformBuffer(std::shared_ptr<FMetalSharedBuffers> InBuffers, const FRHIUniformBufferLayout& Layout,
		ERHIBufferLifetimeUsage Usage, FByteView Data, std::span<FRHIResource* const> References)
		: FRHIUniformBuffer(Layout, Usage, References), Buffers(std::move(InBuffers))
	{
		Allocate(Data, References);
	}

	auto FMetalUniformBuffer::UpdateContents(FByteView Data, std::span<FRHIResource* const> References) -> void
	{
		CheckRHIExecutionThread();
		require(IsExecutingRHICommands());
		Allocate(Data, References);
	}

	auto FMetalUniformBuffer::Allocate(FByteView Data, std::span<FRHIResource* const> References) -> void
	{
		require(Data.size() == GetSize());
		const FMetalAutoreleasePool Pool;
		auto Next = std::make_shared<FMetalUniformAllocation>();
		Next->Handle = Buffers->Allocate(ERHIMemoryAllocationClass::DynamicUpload, Data.size(), Data.data());
		requiref(static_cast<bool>(Next->Handle), "Metal uniform allocation failed.");
		for (auto* Reference : References) Next->References.emplace_back(Reference);
		Allocation = std::move(Next);
	}

	namespace
	{
		// The RHI compile queue coalesces in-flight requests. Keep completed native
		// pipelines available after the last command list releases its request.
		template<class TKey, class THash, class TRef>
		class TMetalPipelineCache
		{
			struct FEntry { TRef Pipeline; uint64 LastUse; };
			std::unordered_map<TKey, FEntry, THash> Entries;
			mutable std::mutex Mutex;
			FRHICacheStatistics Stats;
			uint64 Serial = 0;

		public:
			explicit TMetalPipelineCache(uint64 Capacity) { Stats.Capacity = Capacity; }

			auto Find(const TKey& Key) -> TRef
			{
				std::lock_guard Lock(Mutex);
				if (auto It = Entries.find(Key); It != Entries.end())
				{
					++Stats.Hits;
					It->second.LastUse = ++Serial;
					return It->second.Pipeline;
				}
				++Stats.Misses;
				return {};
			}

			auto Publish(const TKey& Key, TRef Pipeline) -> TRef
			{
				std::lock_guard Lock(Mutex);
				if (!Pipeline) { ++Stats.FailedCandidates; return {}; }
				++Stats.NativeCreations;
				Entries.insert_or_assign(Key, FEntry{Pipeline, ++Serial});
				if (Entries.size() > Stats.Capacity)
				{
					Entries.erase(std::ranges::min_element(Entries, {}, [](const auto& Pair) { return Pair.second.LastUse; }));
					++Stats.Evictions;
				}
				Stats.Occupancy = Entries.size();
				return Pipeline;
			}

			auto GetStatistics() const -> FRHICacheStatistics
			{
				std::lock_guard Lock(Mutex);
				return Stats;
			}
			void ResetStatistics()
			{
				std::lock_guard Lock(Mutex);
				Stats = {.Capacity = Stats.Capacity, .Occupancy = Entries.size()};
			}
			void Clear()
			{
				std::lock_guard Lock(Mutex);
				Entries.clear();
				Stats.Occupancy = 0;
			}
		};

		class FMetalDynamicRHI final : public FDynamicRHI
		{
		public:
			auto RHICreateUniformBuffer(const FRHIUniformBufferLayout& Layout, ERHIBufferLifetimeUsage Usage, FByteView Data, std::span<FRHIResource* const> References)
				-> TRefCountPtr<FRHIUniformBuffer> override
			{
				return new FMetalUniformBuffer(State->SharedBuffers, Layout, Usage, Data, References);
			}
			~FMetalDynamicRHI() override
			{
				// Also cover partially initialized instances after factory exceptions.
				const FMetalAutoreleasePool Pool;
				CommandContext.reset();
				State.reset();
				Queue.reset();
				PrivateHeaps.reset();
				Device.reset();
			}
			auto GetSubmissionQueue() const -> MTL::CommandQueue* { return Queue.get(); }
			auto Init(ERHIInitializationMode) -> void override
			{
				CheckRHIExecutionThread();
				const FMetalAutoreleasePool Pool;
				auto Native = CreateMetalCppDeviceAndQueue();
				Device = std::move(Native.Device);
				Queue = std::move(Native.Queue);
				State = std::make_shared<FMetalSubmissionState>();
				State->Queue = Queue;
				State->SharedBuffers = std::make_shared<FMetalSharedBuffers>(Device.get(), State->Diagnostics);
				State->Timeline = std::make_unique<FRHIGPUQueueTimeline>(FRHIQueueId{0});
				QueueCapabilities.Queues = {{.Id = {0}, .OwnershipDomain = 0,
					.bGraphics = true, .bCompute = true, .bCopy = true}};
				QueueCapabilities.Graphics = {0};
				QueueCapabilities.Compute = {0};
				// Both roles use the same queue and serial encoders.
				QueueCapabilities.bExecutionTransitions = true;
				CommandContext->Configure(State);
				Profile = FMetalDeviceProfile::Probe(*Device.get());
#if !DURIN_BUILD_SHIPPING
				const char* Mode = std::getenv("DURIN_METAL_HEAPS");
				bPlacement = Mode && std::string_view(Mode) == "placement";
				if (bPlacement || (Mode && std::string_view(Mode) == "pool"))
					PrivateHeaps = std::make_unique<FMetalPrivateHeapPool>(*Device.get());
#endif
				auto Supported = Profile.Capabilities();
				if (bPlacement) Supported.MinTransientBufferAliasingBytes = 16u << 10;
				State->TimingPool = FMetalGPUTimingPool::Create(*Device.get(), State->Diagnostics);
				if (State->TimingPool)
				{
					Supported.bSupportsGPUTimestamps = true;
					// Resolved Apple GPU counter timestamps are already in nanoseconds.
					Supported.GPUTimestampNanosecondsPerTick = 1.0;
				}
				PublishCapabilities(std::move(Supported));
				InitializePipelineStateCache(*RHIGetCapabilities(), CreatePipelineCompileBackend());
			}
			auto RHICreateGPUTimingQuery() noexcept -> FGPUTimingQueryRHIRef override
			{
				const FMetalAutoreleasePool AutoreleasePool;
				if (!State || !State->TimingPool)
					RHITerminateOnFailure("Metal timing query", "GPU timestamps are unsupported");
				auto Pool = State->TimingPool;
				for (;;)
				{
					std::unique_lock Lock(Pool->Mutex);
					for (uint32 Slot = 0; Slot < FMetalGPUTimingPool::Capacity; ++Slot)
						if (!Pool->Used[Slot])
						{
							auto Query = MakeRefCount<FMetalGPUTimingQuery>(Pool, Slot);
							Pool->Used[Slot] = true;
							return Query;
						}
					if (!Pool->Next)
					{
						Pool->Next = FMetalGPUTimingPool::Create(*Device.get(), State->Diagnostics);
						if (!Pool->Next) RHITerminateOnFailure("Metal timestamp pool growth", "counter set unavailable");
					}
					auto Next = Pool->Next;
					Lock.unlock();
					Pool = std::move(Next);
				}
			}
			auto CreatePipelineCompileBackend() -> FRHIPipelineCompileBackend
			{
				FRHIPipelineCompileBackend Backend;
				Backend.FindGraphics = [this](const FGraphicsPipelineStateKey& Key) { return Graphics.Find(Key); };
				Backend.FindCompute = [this](const FComputePipelineStateKey& Key) { return Compute.Find(Key); };
				Backend.CreateGraphics = [this](const FRHIGraphicsPipelineCreationInputs& Inputs,
					const FGraphicsPipelineStateKey& Key) -> FGraphicsPipelineStateRHIRef {
					const FMetalAutoreleasePool Pool;
					return Graphics.Publish(Key, RHICreateGraphicsPipelineState(FName(Inputs.DebugName), Inputs.Initializer));
				};
				Backend.CreateCompute = [this](const FRHIComputePipelineCreationInputs& Inputs, const FComputePipelineStateKey& Key) -> FComputePipelineStateRHIRef {
					const FMetalAutoreleasePool Pool;
					return Compute.Publish(Key, RHICreateComputePipelineState(FName(Inputs.DebugName), Inputs.Initializer));
				};
				return Backend;
			}

			auto RHIGetGPUTimingResult(const FRHIGPUTimingQuery* Query) const -> FRHIGPUTimingResult override
			{
				const auto Result = FDynamicRHI::RHIGetGPUTimingResult(Query);
				if (State && State->Diagnostics->bEnabled)
				{
					auto& Stats = *State->Diagnostics;
					std::lock_guard Lock(Stats.Mutex);
					++Stats.Timing.ResultPollCount;
					if (Result.State == ERHIGPUTimingResultState::Ready) ++Stats.Timing.ReadyResultCount;
				}
				return Result;
			}

			auto CaptureMemoryLocked() const -> FRHIMemoryStatistics
			{
				auto Result = State->Diagnostics->Memory;
				Result.RetirementPendingCount = State->PendingCallbacks;
				if (PrivateHeaps)
					Result.Classes[static_cast<uint32>(ERHIMemoryAllocationClass::DeviceLocal)] = PrivateHeaps->Snapshot();
				Result.HeapCount = 1;
				Result.Heaps[0] = {Device->currentAllocatedSize(), Device->recommendedMaxWorkingSetSize()};
				return Result;
			}

			auto RHIGetMemoryStatistics() const -> FRHIMemoryStatistics override
			{
				if (!State || !State->Diagnostics->bEnabled) return {};
				std::lock_guard Lock(State->Mutex);
				std::lock_guard StatsLock(State->Diagnostics->Mutex);
				return CaptureMemoryLocked();
			}

			void RHIResetMemoryStatistics() override
			{
				if (!State) return;
				std::lock_guard Lock(State->Mutex);
				std::lock_guard StatsLock(State->Diagnostics->Mutex);
				if (PrivateHeaps) PrivateHeaps->ResetStatistics();
				State->Diagnostics->Memory = {};
				State->Diagnostics->Memory.RetirementHighWater = State->PendingCallbacks;
			}

			auto RHIGetDiagnosticSnapshot() const -> FRHIDiagnosticSnapshot override
			{
				if (!State || !State->Diagnostics->bEnabled)
				{
					auto Result = FDynamicRHI::RHIGetDiagnosticSnapshot();
					Result.Availability.bDebugUtilsSupported = true;
					return Result;
				}
				FRHIDiagnosticSnapshot Result;
				Result.Availability = {.bRequested = true, .bDebugUtilsSupported = true, .bDebugUtilsActive = true};
				Result.Executor = GCommandListExecutor.GetStats();
				Result.PipelineCache = RHIGetPipelineCacheStatistics();
				auto& Stats = *State->Diagnostics;
				std::lock_guard Lock(State->Mutex);
				std::lock_guard StatsLock(Stats.Mutex);
				Result.Memory = CaptureMemoryLocked();
				Result.Naming = Stats.Naming;
				Result.Naming.InvalidRegionCount = FRHICommandListBase::GetInvalidDiagnosticRegionCount();
				Result.Timing = Stats.Timing;
				Result.Timing.InvalidRecordingCount = FRHIGPUTimingQuery::GetInvalidRecordingCount();
				Result.Completion = Stats.Completion;
				Result.Completion.CompletedToken = State->Timeline->GetCompletedValue();
				Result.Completion.PendingSubmissions = State->PendingCallbacks;
				return Result;
			}

			void RHIResetDiagnosticStatistics() override
			{
				FDynamicRHI::RHIResetDiagnosticStatistics();
				FRHIGPUTimingQuery::ResetInvalidRecordingCount();
				if (!State) return;
				auto& Stats = *State->Diagnostics;
				std::lock_guard Lock(Stats.Mutex);
				const auto Depth = Stats.Naming.ActiveRegionDepth;
				Stats.Naming = {.LabelBegins = Depth, .ActiveRegionDepth = Depth, .RegionHighWater = Depth};
				const auto& T = Stats.Timing;
				Stats.Timing = {.IntervalCapacity = T.IntervalCapacity, .AllocatedPages = T.AllocatedPages,
					.LiveIntervals = T.LiveIntervals, .PendingIntervals = T.PendingIntervals,
					.ReadyIntervals = T.ReadyIntervals, .IntervalHighWater = T.LiveIntervals};
				Stats.Completion = {.LastSubmittedToken = Stats.Completion.LastSubmittedToken};
			}

			auto RHIGetPipelineCacheStatistics() const -> FRHIPipelineCacheStatistics override
			{
				return {.GraphicsPipelines = Graphics.GetStatistics(), .ComputePipelines = Compute.GetStatistics()};
			}
			void RHIResetPipelineCacheStatistics() override
			{
				Graphics.ResetStatistics();
				Compute.ResetStatistics();
			}
			auto Shutdown() -> void override
			{
				CheckRHIExecutionThread();
				const FMetalAutoreleasePool Pool;
				CommandContext->CancelPending();
				if (State)
				{
					std::unique_lock Lock(State->Mutex);
					State->Completion.wait(Lock,
						[this] { return State->PendingCallbacks == 0; });
					State->Timeline->Fail();
				}
				Graphics.Clear();
				Compute.Clear();
				// Callback/context releases may enqueue RHI deletes during backend shutdown.
				RHIFlushDeferredResources();
				ResetDeviceState();
			}
			auto RHIGetQueueCapabilities() const -> const FRHIQueueCapabilities& override
			{ return QueueCapabilities; }
			auto RHIGetCompletionStatus(const FRHIGPUSyncPointRef& Signal) const
			-> ERHIGPUSubmissionState override
			{
				if (!State || !State->Timeline->Owns(Signal)) return ERHIGPUSubmissionState::Invalid;
				return Signal.GetState();
			}
			auto RHIWaitForCompletion(const FRHIGPUSyncPointRef& Signal,
			uint64 TimeoutNanoseconds) -> ERHIGPUWaitResult override
			{
				if (Signal.GetState() == ERHIGPUSubmissionState::Pending)
					return ERHIGPUWaitResult::Pending;
				if (RHIGetCompletionStatus(Signal) == ERHIGPUSubmissionState::Invalid)
					return ERHIGPUWaitResult::Invalid;
				std::unique_lock Lock(State->Mutex);
				if (Signal.GetState() == ERHIGPUSubmissionState::Submitted)
				{
					const FMetalDiagnostics::FWait Wait(*State->Diagnostics);
					const auto Done = [&] {
						return Signal.GetState() != ERHIGPUSubmissionState::Submitted;
					};
					if (TimeoutNanoseconds == UINT64_MAX)
						State->Completion.wait(Lock, Done);
					else
						State->Completion.wait_for(Lock, std::chrono::nanoseconds(
							std::min<uint64>(TimeoutNanoseconds, INT64_MAX)), Done);
				}
				switch (Signal.GetState())
				{
				case ERHIGPUSubmissionState::Complete: return ERHIGPUWaitResult::Complete;
				case ERHIGPUSubmissionState::Canceled: return ERHIGPUWaitResult::Canceled;
				case ERHIGPUSubmissionState::Failed: return ERHIGPUWaitResult::Failed;
				case ERHIGPUSubmissionState::DeviceLost: return ERHIGPUWaitResult::DeviceLost;
				case ERHIGPUSubmissionState::Submitted: return ERHIGPUWaitResult::Timeout;
				case ERHIGPUSubmissionState::Pending: return ERHIGPUWaitResult::Pending;
				case ERHIGPUSubmissionState::Invalid: return ERHIGPUWaitResult::Invalid;
				}
				return ERHIGPUWaitResult::Invalid;
			}
			auto RHIBeginFrame(const FRHIBeginFrameArgs& Args) -> void override
			{ CommandContext->RHIBeginFrame(Args); }
			auto RHIEndFrame() -> void override
			{
				CommandContext->RHIEndFrame();
				if (PrivateHeaps) PrivateHeaps->EndFrame();
			}
			auto RHICreateViewport(const FRHIViewportCreateInfo& Info)
				-> TRefCountPtr<FRHIViewport> override
			{
				if (!GRHIThread) CheckRHIExecutionThread();
				const FMetalAutoreleasePool Pool;
				if (!Device || !Info.PresentationTarget.IsValid() || !Info.SizeX || !Info.SizeY) return nullptr;
				const auto* NativeTarget = dynamic_cast<const FMacOSPresentationTarget*>(Info.PresentationTarget.PlatformTarget.get());
				if (!NativeTarget) return nullptr;
				auto Layer = NS::RetainPtr(NativeTarget->GetMetalLayer());
				if (!Layer) return nullptr;
				const auto Format = Info.PreferredPixelFormat
											== EPixelFormat::RGBA16_FLOAT ?
										EPixelFormat::RGBA16_FLOAT :
									Info.PreferredPixelFormat == EPixelFormat::RGBA8_UNORM
											|| Info.PreferredPixelFormat == EPixelFormat::BGRA8_UNORM ?
										EPixelFormat::BGRA8_UNORM :
										EPixelFormat::SBGRA8_UNORM;
				auto Viewport = MakeRefCount<FMetalViewport>(
					Device, Profile, std::move(Layer), Info.SizeX, Info.SizeY, Format, Info.PresentationPolicy
				);
				if (!Viewport->SnapshotBackBuffer()) return nullptr;
				return Viewport;
			}
			auto RHIResizeViewport(FRHIViewport* Viewport,
				uint32 Width, uint32 Height, bool) -> void override
			{
				if (!GRHIThread) CheckRHIExecutionThread();
				auto* MetalViewport = dynamic_cast<FMetalViewport*>(Viewport);
				requiref(MetalViewport, "Metal viewport resize requires a Metal viewport.");
				if (Width && Height)
					requiref(MetalViewport->Resize(Width, Height),
						"Metal viewport back buffer recreation failed.");
			}
			auto RHICreateGraphicsPipelineState(FName, const FGraphicsPipelineStateInitializer& Initializer) noexcept -> TRefCountPtr<FRHIGraphicsPipelineState> override
			{
				return CreateMetalGraphicsPipeline(Device.get(), *RHIGetCapabilities(), Initializer);
			}
			auto RHICreateComputePipelineState(FName, const FComputePipelineStateInitializer& Initializer) noexcept -> TRefCountPtr<FRHIComputePipelineState> override
			{
				return CreateMetalComputePipeline(Device.get(), Initializer);
			}
		private:
			auto RHIGetDefaultContext() -> IRHICommandContext* override
			{ return CommandContext.get(); }
		public:
			auto RHIGetViewportBackBuffer(FRHIViewport* Viewport)
			-> TRefCountPtr<FRHITexture> override
			{
				auto* MetalViewport = dynamic_cast<FMetalViewport*>(Viewport);
				return MetalViewport ? MetalViewport->SnapshotBackBuffer() : nullptr;
			}
			auto RHICreateVertexDeclaration(const FVertexDeclarationElementList& Elements) noexcept -> TRefCountPtr<FRHIVertexDeclaration> override
			{
				bool bTail = false;
				for (const auto& Element : Elements)
				{
					if (Element.Type == EVertexElementType::None)
					{
						bTail = true;
						continue;
					}
					if (bTail || Element.StreamIndex >= ShaderFormat::FirstMetalVertexResourceBuffer
						|| Element.AttributeIndex >= FMetalDeviceProfile::MaxVertexAttributes
						|| ToMetalVertexFormat(Element.Type)
							   == MTL::VertexFormatInvalid)
						RHITerminateOnFailure("native resource creation", "invalid or unsupported creation request");
				}
				return new FMetalVertexDeclaration(Elements);
			}
			auto RHIIsTypedBufferViewSupported(const FRHIBuffer* Buffer, const FRHIViewDesc& Desc) const -> bool override
			{
				const auto Info = Desc.GetViewInfo(Buffer);
				return Device && Info && Profile.ResolveTypedBuffer(*Info, Buffer->GetSize()).has_value();
			}
			auto RHIIsTextureSupported(const FRHITextureCreateDesc& Desc) const -> bool override
			{
				return Device && (Desc.Aliasing == ERHITransientAliasing::Disabled || CanPlaceTexture(Desc))
					&& Profile.ResolveTexture(Desc).has_value();
			}
			auto RHISupportsTransientAliasing() const -> bool override
			{
				return bPlacement && PrivateHeaps;
			}

			auto RHITryCreateTransientTextureRoot(FRHICommandListBase&, const FRHITextureCreateDesc& Desc) noexcept -> FTextureRHIRef override
			{
				return CreatePlacedTexture(Desc, nullptr);
			}

			auto RHITryCreateTransientBufferRoot(FRHICommandListImmediate&, const FRHIBufferCreateDesc& Desc) noexcept -> FBufferRHIRef override
			{
				// The ordinary descriptor pool already reuses tiny culling buffers.
				// Keep mandatory explicit placement independent of this admission policy.
				if (!RHISupportsTransientAliasing() || Desc.Size < RHIGetCapabilities()->MinTransientBufferAliasingBytes) return {};
				return CreatePlacedBuffer(Desc, nullptr);
			}

			auto RHICreateAliasedTexture(const FRHITextureCreateDesc& Desc, FRHITexture* Source) noexcept -> FTextureRHIRef override
			{
				auto* Texture = dynamic_cast<FMetalTexture*>(Source);
				if (Texture)
					if (auto Alias = CreatePlacedTexture(Desc, Texture)) return Alias;
				RHITerminateOnFailure("Metal texture alias", "incompatible or unavailable placement");
			}

			auto RHICreateAliasedBuffer(const FRHIBufferCreateDesc& Desc, FRHIBuffer* Source) noexcept -> FBufferRHIRef override
			{
				auto* Buffer = dynamic_cast<FMetalBuffer*>(Source);
				if (Buffer)
					if (auto Alias = CreatePlacedBuffer(Desc, Buffer)) return Alias;
				RHITerminateOnFailure("Metal buffer alias", "incompatible or unavailable placement");
			}

			auto RHICreateTexture(FRHICommandListBase&, const FRHITextureCreateDesc& Desc) noexcept -> FTextureRHIRef override
			{
				const FMetalAutoreleasePool Pool;
				const auto Fail = [&](std::string_view Reason) {
					DURIN_ERROR("Metal texture '{}' rejected on {}: {} (format={}, dimension={}, size={}x{}x{}, layers={}, mips={}, samples={}, flags={:#x})",
						Desc.DebugName ? Desc.DebugName : "<unnamed>", Device ? Device->name()->utf8String() : "<no device>",
						Reason, GetPixelFormatInfo(Desc.Format).Name, static_cast<uint32>(Desc.Dimension),
						Desc.Extent.x, Desc.Extent.y, Desc.Depth, Desc.ArraySize, Desc.NumMips, Desc.NumSamples, static_cast<uint64>(Desc.Flags));
					RHITerminateOnFailure("native resource creation", "invalid or unsupported creation request");
				};
				if (!Device) Fail("device unavailable");
				if (Desc.Aliasing == ERHITransientAliasing::Enabled)
				{
					if (auto Root = CreatePlacedTexture(Desc, nullptr)) return Root;
					Fail("required alias placement unavailable");
				}
				const auto Plan = Profile.ResolveTexture(Desc);
				if (!Plan) Fail(Plan.error());
				auto Native = MakeMetalTextureDescriptor(*Plan);
				if (!Native) Fail("native descriptor allocation failed");
				NS::SharedPtr<MTL::Texture> Texture;
				if (PrivateHeaps) Texture = PrivateHeaps->TryTexture(*Native.get());
				if (!Texture) Texture = NS::TransferPtr(Device->newTexture(Native.get()));
				if (!Texture) Fail("native texture allocation failed");
				return FTextureRHIRef(new FMetalTexture(Desc, std::move(Texture)));
			}
			auto RHICreateSampler(const FRHISamplerDesc& Desc) noexcept -> TRefCountPtr<FRHISampler> override
			{
				const FMetalAutoreleasePool Pool;
				if (!Device) RHITerminateOnFailure("native resource creation", "invalid or unsupported creation request");
				auto Native = MakeMetalSamplerDescriptor(Desc);
				if (!Native) RHITerminateOnFailure("native resource creation", "invalid or unsupported creation request");
				auto Sampler = NS::TransferPtr(Device->newSamplerState(Native.get()));
				if (!Sampler) RHITerminateOnFailure("Metal sampler", "native allocation failed");
				return TRefCountPtr<FRHISampler>(new FMetalSampler(std::move(Sampler)));
			}
			auto RHICreateShader(const FShaderCode& Desc) noexcept -> TRefCountPtr<FRHIShader> override
			{
				return CreateMetalShader(Device.get(), ShaderCache, Desc);
			}
			auto RHICreateBuffer(FRHICommandListImmediate&, const FRHIBufferCreateDesc& Desc) noexcept -> FBufferRHIRef override
			{
				const FMetalAutoreleasePool Pool;
				if (!Device || Desc.Size == 0 || Desc.Usage == EBufferUsageFlags::None
					|| EnumHasAnyFlags(Desc.Usage, EBufferUsageFlags::NullResource)
					|| (Desc.InitialData.Size != 0 && !Desc.InitialData.Data)
					|| Desc.InitialData.Size > Desc.Size)
				{
					DURIN_ERROR("Failed to create Metal buffer '{}': unsupported description", Desc.DebugName ? Desc.DebugName : "<unnamed>");
					RHITerminateOnFailure("native resource creation", "invalid or unsupported creation request");
				}
				if (Desc.Size > Device->maxBufferLength())
				{
					DURIN_ERROR("Failed to create Metal buffer '{}': size exceeds device limit", Desc.DebugName ? Desc.DebugName : "<unnamed>");
					RHITerminateOnFailure("native resource creation", "invalid or unsupported creation request");
				}
				if (Desc.Aliasing == ERHITransientAliasing::Enabled)
				{
					if (auto Root = CreatePlacedBuffer(Desc, nullptr)) return Root;
					RHITerminateOnFailure("Metal buffer", "required alias placement unavailable");
				}
				NS::SharedPtr<MTL::Buffer> Buffer;
				if (!FMetalPrivateHeapPool::IsPrivateBuffer(Desc))
					Buffer = State->SharedBuffers->Allocate(ERHIMemoryAllocationClass::DynamicUpload, Desc.Size);
				else if (PrivateHeaps)
				{
					Buffer = PrivateHeaps->TryBuffer(Desc.Size);
					if (!Buffer) Buffer = NS::TransferPtr(Device->newBuffer(Desc.Size, FMetalPrivateHeapPool::Options));
				}
				else Buffer = NS::TransferPtr(Device->newBuffer(Desc.Size, MTL::ResourceStorageModeShared));
				if (!Buffer)
				{
					DURIN_ERROR("Failed to create Metal buffer '{}': native allocation failed", Desc.DebugName ? Desc.DebugName : "<unnamed>");
					RHITerminateOnFailure("native resource creation", "invalid or unsupported creation request");
				}
				if (Desc.InitialData.Data && Desc.InitialData.Size)
					std::memcpy(Buffer->contents(), Desc.InitialData.Data, Desc.InitialData.Size);
				return FBufferRHIRef(new FMetalBuffer(Desc, std::move(Buffer)));
			}
			auto RHICreateShaderResourceView(FRHICommandListBase&, FRHIViewableResource* Resource, const FRHIViewDesc& Desc) noexcept -> FShaderResourceViewRHIRef override
			{
				const FMetalAutoreleasePool Pool;
				return new TMetalShaderView<FRHIShaderResourceView>(Resource, Desc, Profile);
			}

			auto RHICreateUnorderedAccessView(FRHICommandListBase&, FRHIViewableResource* Resource, const FRHIViewDesc& Desc) noexcept -> FUnorderedAccessViewRHIRef override
			{
				const FMetalAutoreleasePool Pool;
				return new TMetalShaderView<FRHIUnorderedAccessView>(Resource, Desc, Profile);
			}

		private:
			auto CanPlaceTexture(const FRHITextureCreateDesc& Desc) const -> bool
			{
				return RHISupportsTransientAliasing() && Desc.Aliasing == ERHITransientAliasing::Enabled && !Desc.IsMultisample();
			}

			auto CreatePlacedTexture(const FRHITextureCreateDesc& Desc, FMetalTexture* Source) -> FTextureRHIRef
			{
				const FMetalAutoreleasePool Pool;
				if (!CanPlaceTexture(Desc)) return {};
				const auto Plan = Profile.ResolveTexture(Desc);
				if (!Plan) return {};
				if (Source && (!PrivateHeaps->Owns(Source->GetPlacement())
					|| Source->GetDimension() != Desc.Dimension || Source->GetFlags() != Desc.Flags
					|| Source->GetFormat() != Desc.Format || Source->GetSizeX() != Plan->Width
					|| Source->GetSizeY() != Plan->Height || Source->GetSizeZ() != Desc.Depth
					|| Source->GetArraySize() != Desc.ArraySize || Source->GetNumMips() != Desc.NumMips
					|| Source->GetNumSamples() != Desc.NumSamples)) return {};
				auto Native = MakeMetalTextureDescriptor(*Plan);
				if (!Native) return {};
				Native->setHazardTrackingMode(MTL::HazardTrackingModeTracked);
				const auto Layout = Device->heapTextureSizeAndAlign(Native.get());
				auto Owner = Source ? Source->GetPlacement() : PrivateHeaps->TryPlacement(Layout);
				if (!Owner || Layout.size > Owner->Size || !Layout.align || Owner->Offset % Layout.align) return {};
				auto Handle = Owner->NewTexture(*Native.get());
				if (!Handle) return {};
				return new FMetalTexture(Desc, std::move(Handle), std::move(Owner));
			}

			auto CreatePlacedBuffer(const FRHIBufferCreateDesc& Desc, FMetalBuffer* Source) -> FBufferRHIRef
			{
				const FMetalAutoreleasePool Pool;
				if (!RHISupportsTransientAliasing() || Desc.Aliasing != ERHITransientAliasing::Enabled
					|| !FMetalPrivateHeapPool::IsPrivateBuffer(Desc) || !Desc.Size || Desc.Size > Device->maxBufferLength()
					|| Desc.Usage == EBufferUsageFlags::None || EnumHasAnyFlags(Desc.Usage, EBufferUsageFlags::NullResource)) return {};
				if (Source && (!PrivateHeaps->Owns(Source->GetPlacement()) || Source->GetSize() != Desc.Size
					|| Source->GetStride() != Desc.Stride || Source->GetUsage() != Desc.Usage)) return {};
				const auto Layout = Device->heapBufferSizeAndAlign(Desc.Size, FMetalPrivateHeapPool::Options);
				auto Owner = Source ? Source->GetPlacement() : PrivateHeaps->TryPlacement(Layout);
				if (!Owner || Layout.size > Owner->Size || !Layout.align || Owner->Offset % Layout.align) return {};
				auto Handle = Owner->NewBuffer(Desc.Size);
				if (!Handle) return {};
				return new FMetalBuffer(Desc, std::move(Handle), std::move(Owner));
			}

			auto ResetDeviceState() -> void
			{
				CommandContext->Configure({});
				State.reset();
				ClearCapabilities();
				QueueCapabilities = {};
				Queue.reset();
				PrivateHeaps.reset();
				Device.reset();
			}

			bool bPlacement = false;
			std::unique_ptr<FMetalPrivateHeapPool> PrivateHeaps;
			FMetalDeviceProfile Profile;
			FRHIShaderCache ShaderCache;
			NS::SharedPtr<MTL::Device> Device;
			NS::SharedPtr<MTL::CommandQueue> Queue;
			std::shared_ptr<FMetalSubmissionState> State;
			TMetalPipelineCache<FGraphicsPipelineStateKey, FGraphicsPipelineStateKeyHasher, FGraphicsPipelineStateRHIRef> Graphics{512};
			TMetalPipelineCache<FComputePipelineStateKey, FComputePipelineStateKeyHasher, FComputePipelineStateRHIRef> Compute{128};
			FRHIQueueCapabilities QueueCapabilities;
			std::unique_ptr<FMetalCommandContext> CommandContext = CreateMetalCommandContext();
		};

		class FMetalDynamicRHIModule final : public IDynamicRHIModule
		{
		public:
			auto CreateRHI() -> FDynamicRHI* override
			{ return new FMetalDynamicRHI(); }
		};
	}

	auto GetMetalSubmissionQueue(FDynamicRHI& RHI) -> MTL::CommandQueue*
	{
		auto* Metal = CastDynamicRHI<FMetalDynamicRHI>(&RHI);
		return Metal ? Metal->GetSubmissionQueue() : nullptr;
	}

	IMPLEMENT_MODULE(FMetalDynamicRHIModule, MetalRHI)
}
