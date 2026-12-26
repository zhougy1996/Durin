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
#include "MetalPipeline.h"
#include "MetalSubmission.h"
#include "MetalSampler.h"
#include "MetalTexture.h"
#include "MetalViewport.h"
#include "MetalResourceDescriptors.h"
#include "MetalResourceState.h"
#include <mach/mach_time.h>
#include "RHICommandList.h"
#include "RHIThread.h"
#include "CoreGlobals.h"
#include "RHIPipelineCreation.h"

namespace Durin
{

	FMetalBuffer::FMetalBuffer(const FRHIBufferCreateDesc& Desc, NS::SharedPtr<MTL::Buffer> InBuffer)
		: FRHIBuffer(Desc), Buffer(std::move(InBuffer))
	{
		if (Desc.InitialData.Data && Desc.InitialData.Size)
		{
			const auto CanonicalAccess = GetMetalCanonicalBufferAccess(Desc.Usage);
			const auto Access = CanonicalAccess == ERHIAccess::None ? ERHIAccess::HostWrite : CanonicalAccess;
			RHIValidation::SetAccess({this}, Access);
			if (Desc.InitialData.Size == Desc.Size) SetTrackedAccess({Access, ERHIPipeline::Graphics});
		}
	}

	FMetalUniformBuffer::FMetalUniformBuffer(MTL::Device* InDevice, const FRHIUniformBufferLayout& Layout,
		ERHIBufferLifetimeUsage Usage, FByteView Data, std::span<FRHIResource* const> References)
		: FRHIUniformBuffer(Layout, Usage, References), Device(NS::RetainPtr(InDevice))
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
		Next->Handle = NS::TransferPtr(Device->newBuffer(Data.data(), Data.size(), MTL::ResourceStorageModeShared));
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
				return new FMetalUniformBuffer(Device.get(), Layout, Usage, Data, References);
			}
			~FMetalDynamicRHI() override
			{
				// Also cover partially initialized instances after factory exceptions.
				const FMetalAutoreleasePool Pool;
				CommandContext.reset();
				State.reset();
				Queue.reset();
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
				State->Timeline = std::make_unique<FRHIGPUQueueTimeline>(FRHIQueueId{0});
				QueueCapabilities.Queues = {{.Id = {0}, .OwnershipDomain = 0,
					.bGraphics = true, .bCompute = true, .bCopy = true}};
				QueueCapabilities.Graphics = {0};
				QueueCapabilities.Compute = {0};
				// Both roles use the same queue and serial encoders.
				QueueCapabilities.bExecutionTransitions = true;
				CommandContext->Configure(State);
				FRHICapabilities Supported;
				Supported.SupportedTextureDimensions =
					ERHITextureDimensionFlags::Texture2D | ERHITextureDimensionFlags::TextureCube;
				Supported.MaxTextureDimension2D = 8192;
				Supported.MaxTextureDimensionCube = 16384;
				Supported.MaxTextureArrayLayers = TextureCubeFaceCount;
				Supported.ColorSampleCounts = ERHISampleCountFlags::Samples1;
				Supported.DepthSampleCounts = ERHISampleCountFlags::Samples1;
				Supported.MaxColorAttachments = MaxSimultaneousRenderTargets;
				Supported.MinStorageBufferOffsetAlignment = 16;
				Supported.MaxStorageBufferRange = 1u << 27;
				Supported.MaxFragmentSampledImages = 16;
				Supported.MaxFragmentSamplers = 16;
				Supported.MaxFragmentUniformBuffers = 16;
				Supported.MaxFragmentResources = 31;
				Supported.MaxUniformBufferRange = 65536;
				Supported.MinUniformBufferOffsetAlignment = 16;
				Supported.MaxComputeWorkGroupCount = {65535, 65535, 65535};
				Supported.bSupportsIndirectDraw = true;
				Supported.bSupportsIndirectDispatch = true;
				Supported.bSupportsSkyLighting = Device->supports32BitFloatFiltering();
				if (Device->supportsCounterSampling(MTL::CounterSamplingPointAtStageBoundary))
				{
					auto* Sets = Device->counterSets();
					for (NS::UInteger Index = 0; Sets && Index < Sets->count(); ++Index)
					{
						auto* Set = Sets->object<MTL::CounterSet>(Index);
						if (!Set->name()->isEqualToString(MTL::CommonCounterSetTimestamp)) continue;
						auto Desc = NS::TransferPtr(MTL::CounterSampleBufferDescriptor::alloc()->init());
						Desc->setCounterSet(Set);
						Desc->setSampleCount(FMetalGPUTimingPool::Capacity * 2);
						Desc->setStorageMode(MTL::StorageModeShared);
						NS::Error* Error = nullptr;
						auto Buffer = NS::TransferPtr(Device->newCounterSampleBuffer(Desc.get(), &Error));
						auto Marker = NS::TransferPtr(Device->newBuffer(4, MTL::ResourceStorageModeShared));
						mach_timebase_info_data_t Timebase{};
						if (!Buffer || !Marker) RHITerminateOnFailure("Metal timestamp pool", "native allocation failed");
						if (mach_timebase_info(&Timebase) != KERN_SUCCESS || !Timebase.denom)
							RHITerminateOnFailure("Metal timestamps", "invalid timebase");
						State->TimingPool = std::make_shared<FMetalGPUTimingPool>();
						State->TimingPool->Buffer = std::move(Buffer);
						State->TimingPool->Marker = std::move(Marker);
						// The admitted Apple GPUs use the mach_absolute_time clock for counters.
						State->TimingPool->NanosecondsPerTick = double(Timebase.numer) / Timebase.denom;
						Supported.bSupportsGPUTimestamps = true;
						Supported.GPUTimestampNanosecondsPerTick = State->TimingPool->NanosecondsPerTick;
						break;
					}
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
						auto Next = std::make_shared<FMetalGPUTimingPool>();
						auto* Sets = Device->counterSets();
						for (NS::UInteger Index = 0; Sets && Index < Sets->count(); ++Index)
						{
							auto* Set = Sets->object<MTL::CounterSet>(Index);
							if (!Set->name()->isEqualToString(MTL::CommonCounterSetTimestamp)) continue;
							auto Desc = NS::TransferPtr(MTL::CounterSampleBufferDescriptor::alloc()->init());
							Desc->setCounterSet(Set);
							Desc->setSampleCount(FMetalGPUTimingPool::Capacity * 2);
							Desc->setStorageMode(MTL::StorageModeShared);
							NS::Error* Error = nullptr;
							Next->Buffer = NS::TransferPtr(Device->newCounterSampleBuffer(Desc.get(), &Error));
							break;
						}
						Next->Marker = NS::TransferPtr(Device->newBuffer(4, MTL::ResourceStorageModeShared));
						if (!Next->Buffer || !Next->Marker)
							RHITerminateOnFailure("Metal timestamp pool growth", "native allocation failed");
						Next->NanosecondsPerTick = Pool->NanosecondsPerTick;
						Pool->Next = std::move(Next);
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
			{ CommandContext->RHIEndFrame(); }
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
					Device, std::move(Layer), Info.SizeX, Info.SizeY, Format, Info.PresentationPolicy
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
				return CreateMetalGraphicsPipeline(Device.get(), Initializer);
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
					if (bTail || Element.StreamIndex >= 16
						|| Element.AttributeIndex >= 31
						|| ToMetalVertexFormat(Element.Type)
							   == MTL::VertexFormatInvalid)
						RHITerminateOnFailure("native resource creation", "invalid or unsupported creation request");
				}
				return new FMetalVertexDeclaration(Elements);
			}
			auto RHIIsTextureSupported(const FRHITextureCreateDesc& Desc) const -> bool override
			{
				const FMetalAutoreleasePool Pool;
				constexpr ETextureCreateFlags SupportedFlags = ETextureCreateFlags::SourceCopy
					| ETextureCreateFlags::DestinationCopy | ETextureCreateFlags::CPUReadback
					| ETextureCreateFlags::RenderTargetable
					| ETextureCreateFlags::DepthStencilTargetable
					| ETextureCreateFlags::ShaderResource | ETextureCreateFlags::Storage;
				const bool b2D = Desc.Dimension == ETextureDimension::Texture2D;
				const bool b2DArray = Desc.Dimension == ETextureDimension::Texture2DArray;
				const bool bCube = Desc.Dimension == ETextureDimension::TextureCube;
				const bool bCubeArray = Desc.Dimension == ETextureDimension::TextureCubeArray;
				const bool b3D = Desc.Dimension == ETextureDimension::Texture3D;
				const bool bBC = Desc.Format == EPixelFormat::BC1_UNORM
					|| Desc.Format == EPixelFormat::BC1_UNORM_SRGB
					|| Desc.Format == EPixelFormat::BC3_UNORM
					|| Desc.Format == EPixelFormat::BC3_UNORM_SRGB
					|| Desc.Format == EPixelFormat::BC5_UNORM
					|| Desc.Format == EPixelFormat::BC5_SNORM
					|| Desc.Format == EPixelFormat::BC7_UNORM
					|| Desc.Format == EPixelFormat::BC7_UNORM_SRGB;
				return Device && ValidateTextureCreateDesc(Desc)
					&& (b2D || b2DArray || bCube || bCubeArray || b3D)
					&& ToMetalPixelFormat(Desc.Format) != MTL::PixelFormatInvalid
					&& (!bBC || (Device->supportsBCTextureCompression()
						&& (static_cast<uint64>(Desc.Flags)
							& ~static_cast<uint64>(ETextureCreateFlags::ShaderResource
								| ETextureCreateFlags::CPUReadback)) == 0))
					&& (b2D || Desc.Format == EPixelFormat::RGBA8_UNORM
						|| (b3D && Desc.Format == EPixelFormat::R8_UNORM)
						|| (b2DArray && Desc.Format == EPixelFormat::D32)
						|| (bCube && (Desc.Format == EPixelFormat::RGBA16_FLOAT
						|| Desc.Format == EPixelFormat::RGBA32_FLOAT
						|| bBC)))
					&& Desc.NumSamples == 1
					&& Desc.Extent.x <= (b3D ? 2048 : 16384)
					&& Desc.Extent.y <= (b3D ? 2048 : 16384)
					&& (!b3D || Desc.Depth <= 2048)
					&& (!b2DArray || Desc.ArraySize <= 2048)
					&& (!bCubeArray || Desc.ArraySize <= 2048 * TextureCubeFaceCount)
					&& EnumHasAnyFlags(Desc.Flags, SupportedFlags)
					&& (!EnumHasAnyFlags(Desc.Flags,
						ETextureCreateFlags::ShaderResource)
						|| b2D || bCube || b2DArray || b3D)
					&& (!EnumHasAnyFlags(Desc.Flags, ETextureCreateFlags::Storage)
						|| (bCube && Desc.Format == EPixelFormat::RGBA16_FLOAT)
						|| (b2D && (Desc.Format == EPixelFormat::R8_UNORM
							|| Desc.Format == EPixelFormat::RGBA8_UNORM
							|| Desc.Format == EPixelFormat::RGBA16_FLOAT)))
					&& (!EnumHasAnyFlags(Desc.Flags, ETextureCreateFlags::RenderTargetable)
						|| ((b2D || bCube) && Desc.NumMips == 1
						&& IsMetalColorRenderFormat(Desc.Format)))
					&& (!EnumHasAnyFlags(Desc.Flags,
						ETextureCreateFlags::DepthStencilTargetable)
						|| ((b2D || b2DArray) && Desc.NumMips == 1
							&& Desc.Format == EPixelFormat::D32))
					&& (Desc.Format != EPixelFormat::D32
						|| !EnumHasAnyFlags(Desc.Flags,
							ETextureCreateFlags::RenderTargetable
								| ETextureCreateFlags::Storage))
					&& (static_cast<uint64>(Desc.Flags)
						& ~static_cast<uint64>(SupportedFlags)) == 0;
			}
			auto RHICreateTexture(FRHICommandListBase&, const FRHITextureCreateDesc& Desc) noexcept -> FTextureRHIRef override
			{
				const FMetalAutoreleasePool Pool;
				if (!RHIIsTextureSupported(Desc))
				{
					DURIN_ERROR("Failed to create Metal texture '{}': unsupported description", Desc.DebugName ? Desc.DebugName : "<unnamed>");
					RHITerminateOnFailure("native resource creation", "invalid or unsupported creation request");
				}
				auto Native = MakeMetalTextureDescriptor(Desc);
				auto Texture = Native ? NS::TransferPtr(Device->newTexture(Native.get())) : NS::SharedPtr<MTL::Texture>{};
				if (!Texture)
				{
					DURIN_ERROR("Failed to create Metal texture '{}': native allocation failed", Desc.DebugName ? Desc.DebugName : "<unnamed>");
					RHITerminateOnFailure("native resource creation", "invalid or unsupported creation request");
				}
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
			auto RHICreateShader(const FRHIShaderCreateDesc& Desc) noexcept -> TRefCountPtr<FRHIShader> override
			{
				return CreateMetalShader(Device.get(), Desc);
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
				auto Buffer = NS::TransferPtr(Device->newBuffer(
					Desc.Size, MTL::ResourceStorageModeShared
				));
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
				return new TMetalShaderView<FRHIShaderResourceView>(Resource, Desc);
			}

			auto RHICreateUnorderedAccessView(FRHICommandListBase&, FRHIViewableResource* Resource, const FRHIViewDesc& Desc) noexcept -> FUnorderedAccessViewRHIRef override
			{
				const FMetalAutoreleasePool Pool;
				return new TMetalShaderView<FRHIUnorderedAccessView>(Resource, Desc);
			}

		private:
			auto ResetDeviceState() -> void
			{
				CommandContext->Configure({});
				State.reset();
				ClearCapabilities();
				QueueCapabilities = {};
				Queue.reset();
				Device.reset();
			}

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
