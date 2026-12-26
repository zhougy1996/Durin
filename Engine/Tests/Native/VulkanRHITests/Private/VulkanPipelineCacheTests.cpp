#include "../../RHISubmissionTestAccess.h"
#include "NativeRHIExecutionTestSupport.h"
#include "VulkanIntegrationTestFixture.h"
#include "PipelineStateCache.h"
#include "VulkanTestSupport.h"
#include "VulkanRHITestEnvironment.h"
#include "Backend/RHIValidation.h"
#include "Backend/RHICreation.h"
#include "CoreGlobals.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "HAL/PlatformLTS.h"
#include "RHICommandList.h"
#include "SlangShaderCompiler.h"
#include "Templates/GuardValue.h"
#include "VulkanDynamicRHI.h"
#include "VulkanDevice.h"
#include "VulkanPipeline.h"
#include "VulkanContext.h"
#include "VulkanSubmission.h"
#include <gtest/gtest.h>

namespace Durin::VulkanRHI
{
	using FVulkanPipelineExecutionModeTests = FVulkanIntegrationTest;
	using FVulkanPipelineCacheTests = TFreshVulkanRHITest<ERHIExecutionMode::Threaded>;

	TEST_F(FVulkanPipelineExecutionModeTests, PublicAsyncPipelinesShareCreationAndRetainOwnedInputs)
	{
		GGameThreadId = FPlatformLTS::GetCurrentThreadId();
		GIsGameThreadIdInitialized = true;
		FShaderCompileOptions Options(VulkanShaderTarget);
		Options.EntryPoints = {"VertexMain", "FragmentMain", "ComputeMain"};
		Options.Frequencies = {EShaderFrequency::Vertex, EShaderFrequency::Fragment, EShaderFrequency::Compute};
		FSlangShaderCompiler Compiler;
		const auto Compiled = Compiler.Compile((std::filesystem::path(DURIN_TEST_DATA_DIR)
			/ "CreationQualification.slang").string(), Options);
		ASSERT_TRUE(Compiled) << FormatShaderCompilerErrors(Compiled.Errors);
		for (const char* Mode : {"threaded", "inline"})
		{
			SCOPED_TRACE(Mode);
			FRHIPipelineStateObservation Outcome;
			std::shared_ptr<const FPipelineLayoutDesc> SurvivingLayout;
			{
				Testing::FScopedRHIEnvironment Environment(ERHIBackend::Vulkan, ResolveRHIExecutionMode(Mode));
				::Durin::Testing::RunOnRHIRenderingThreadForTests([&] {
					FPSOPrecacheRequestResult LastPipeline;
					std::array<FShaderRHIRef, 3> Shaders;
					for (size_t Index = 0; Index < Shaders.size(); ++Index)
					{
						const auto& Shader = Compiled.CompiledShaders[Index];
						auto Desc = FRHIShaderCreateDesc::Create(Shader.DebugName.c_str(), Shader.Frequency, Shader.Code, Shader.CodeHash);
						std::string TemporaryEntryPoint = Shader.BinaryEntryPoint;
						Desc.SetEntryPoint(TemporaryEntryPoint.c_str());
						Shaders[Index] = GDynamicRHI->RHICreateShader(Desc);
						TemporaryEntryPoint.assign(TemporaryEntryPoint.size(), 'x');
						ASSERT_TRUE(Shaders[Index]);
					}
					auto Declaration = GDynamicRHI->RHICreateVertexDeclaration({});
					FGraphicsPipelineStateInitializer Graphics;
					Graphics.BoundShaders = {Shaders[0], Shaders[1]};
					Graphics.VertexDeclaration = Declaration;
					Graphics.RenderTargetLayout.NumColorRenderTargets = 1;
					Graphics.RenderTargetLayout.ColorAttachments[0].RenderTarget.Format = EPixelFormat::RGBA8_UNORM;
					FComputePipelineStateInitializer Compute;
					Compute.ComputeShader = Shaders[2];
					for (bool IsCompute : {false, true})
					{
						SCOPED_TRACE(IsCompute);
						const auto Request = [&] { return IsCompute
							? PipelineStateCache::PrecacheComputePipelineState(Compute, "async", EPSOPrecachePriority::Medium, EPSOPrecacheRetention::UntilFirstUse)
							: PipelineStateCache::PrecacheGraphicsPipelineState(Graphics, "async"); };
						auto Warm = Request();
						ASSERT_EQ(Warm.Wait(), ERHIPipelineState::Ready);
						const auto WarmCompute = IsCompute ? GDynamicRHI->RHICreateComputePipelineState("warm", Compute) : FComputePipelineStateRHIRef{};
						const auto WarmGraphics = IsCompute ? FGraphicsPipelineStateRHIRef{} : GDynamicRHI->RHICreateGraphicsPipelineState("warm", Graphics);
						auto& Layout = IsCompute ? Compute.PipelineLayout : Graphics.PipelineLayout;
						Layout.PushConstantRanges.push_back({
							IsCompute ? EShaderStageFlags::Compute : EShaderStageFlags::Vertex, 0, 4});
						const auto Before = GDynamicRHI->RHIGetPipelineCacheStatistics();
						std::vector<FPSOPrecacheRequestResult> Requests;
						Requests.push_back(Request());
						std::vector<std::future<FPSOPrecacheRequestResult>> Producers;
						for (uint32 Index = 1; Index < 16; ++Index)
							Producers.push_back(std::async(std::launch::async, Request));
						for (auto& Producer : Producers) Requests.push_back(Producer.get());
						Requests[0] = {}; // Releasing one precache owner does not cancel shared compilation.
						std::promise<void> Marker;
						auto MarkerFuture = Marker.get_future();
						auto& Immediate = FRHICommandListImmediate::Get();
						const auto MarkerSerial = GCommandListExecutor.GetLastSubmittedSerial();
						Immediate.EnqueueLambda([&] { Marker.set_value(); });
						GCommandListExecutor.Submit(ERHISubmitFlags::None);
						EXPECT_EQ(GCommandListExecutor.GetLastSubmittedSerial(), MarkerSerial);
						EXPECT_EQ(MarkerFuture.wait_for(std::chrono::seconds(5)), std::future_status::ready);
						if (IsCompute) SurvivingLayout = PipelineStateCache::TryGetOrCreateComputePipelineState(Compute)->GetPipelineLayout();
						Layout.PushConstantRanges.clear();
						const auto Serial = GCommandListExecutor.GetLastSubmittedSerial();
						if (IsCompute) EXPECT_EQ(GDynamicRHI->RHICreateComputePipelineState("ready", Compute), WarmCompute);
						else EXPECT_EQ(GDynamicRHI->RHICreateGraphicsPipelineState("ready", Graphics), WarmGraphics);
						EXPECT_EQ(GCommandListExecutor.GetLastSubmittedSerial(), Serial);
						EXPECT_NE(Requests[1].RequestID, Warm.RequestID);
						for (size_t Index = 1; Index < Requests.size(); ++Index) EXPECT_EQ(Requests[Index].Wait(), ERHIPipelineState::Ready);
						const auto After = GDynamicRHI->RHIGetPipelineCacheStatistics();
						EXPECT_EQ((IsCompute ? After.ComputePipelines.NativeCreations : After.GraphicsPipelines.NativeCreations)
							- (IsCompute ? Before.ComputePipelines.NativeCreations : Before.GraphicsPipelines.NativeCreations), 1u);
						LastPipeline = Requests.back();
					}
					auto* Device = GetVulkanDeviceForTest(*Durin::GetDynamicRHI<FVulkanDynamicRHI>());
					const auto Used = Device->GetCacheMetadataBytes();
					EXPECT_GT(Used, 0u);
					auto Reservation = Device->ReserveCacheMetadata(128ull * 1024 * 1024);
					EXPECT_EQ(Device->GetCacheMetadataBytes(), Used + 128ull * 1024 * 1024);
					Reservation.reset();
					EXPECT_EQ(Device->GetCacheMetadataBytes(), Used);
					Shaders = {};
					Declaration = nullptr;
					ASSERT_TRUE(SurvivingLayout);
					EXPECT_EQ(LastPipeline.GetState(), ERHIPipelineState::Ready);
					Outcome = LastPipeline.Observation;
				});
			}
			EXPECT_EQ(SurvivingLayout->PushConstantRanges.size(), 1u);
			EXPECT_EQ(Outcome.GetState(), ERHIPipelineState::Ready);
		}
	}

	template<typename TTest>
	static auto WithPipelineInitializers(TTest&& Test) -> void
	{
		FShaderCompileOptions Options(VulkanShaderTarget);
		Options.EntryPoints = {"VertexMain", "FragmentMain", "ComputeMain"};
		Options.Frequencies = {EShaderFrequency::Vertex, EShaderFrequency::Fragment,
			EShaderFrequency::Compute};
		FSlangShaderCompiler Compiler;
		const auto Compiled = Compiler.Compile((std::filesystem::path(DURIN_TEST_DATA_DIR)
			/ "CreationQualification.slang").string(), Options);
		ASSERT_TRUE(Compiled) << FormatShaderCompilerErrors(Compiled.Errors);
		ASSERT_EQ(Compiled.CompiledShaders.size(), 3u);
		::Durin::Testing::RunOnRHIRenderingThreadForTests([&] {
			ASSERT_NE(GRHIThread, nullptr);
			std::array<FShaderRHIRef, 3> Shaders;
			for (size_t Index = 0; Index < Shaders.size(); ++Index)
			{
				const auto& Shader = Compiled.CompiledShaders[Index];
				auto Desc = FRHIShaderCreateDesc::Create(Shader.DebugName.c_str(), Shader.Frequency,
					Shader.Code, Shader.CodeHash);
				Desc.SetEntryPoint(Shader.BinaryEntryPoint.c_str());
				Shaders[Index] = GDynamicRHI->RHICreateShader(Desc);
				ASSERT_TRUE(Shaders[Index]);
			}
			auto Declaration = GDynamicRHI->RHICreateVertexDeclaration({});
			ASSERT_TRUE(Declaration);
			auto* Device = GetVulkanDeviceForTest(*Durin::GetDynamicRHI<FVulkanDynamicRHI>());
			FGraphicsPipelineStateInitializer Graphics;
			Graphics.BoundShaders.VertexShader = Shaders[0];
			Graphics.BoundShaders.FragmentShader = Shaders[1];
			Graphics.VertexDeclaration = Declaration;
			Graphics.RenderTargetLayout.NumColorRenderTargets = 1;
			Graphics.RenderTargetLayout.ColorAttachments[0].RenderTarget.Format = EPixelFormat::RGBA8_UNORM;
			FComputePipelineStateInitializer Compute;
			Compute.ComputeShader = Shaders[2];
			Test(*Device, Graphics, Compute);
		});
	}

	TEST_F(FVulkanPipelineCacheTests, ConcurrentDistinctPipelinesShareOneNativeLayout)
	{
		WithPipelineInitializers([](FVulkanDevice& Device, auto Graphics, auto Compute) {
			auto& Manager = Device.GetPipelineStateCache();
			const auto& Caps = GDynamicRHI->RHIGetCapabilities();
			auto GraphicsKey = BuildGraphicsPipelineStateKey(Graphics, Caps);
			auto ComputeKey = BuildComputePipelineStateKey(Compute, Caps);
			ASSERT_TRUE(GraphicsKey && ComputeKey);
			std::promise<void> Start;
			auto Gate = Start.get_future().share();
			auto Background = std::async(std::launch::async, [&] {
				Gate.wait();
				return Manager.GetOrCreateComputePipelineState(Compute, *ComputeKey, "Compute");
			});
			Start.set_value();
			auto A = Manager.GetOrCreateGraphicsPipelineState(Graphics, *GraphicsKey, "First");
			auto B = Background.get();
			ASSERT_TRUE(A && B);
			ASSERT_TRUE(A->GetPipelineLayout());
			EXPECT_EQ(A->GetPipelineLayout(), B->GetPipelineLayout());

			Graphics.RasterizerState = RHICreateRasterizerState({.CullMode = ERHICullMode::Front});
			auto OtherKey = BuildGraphicsPipelineStateKey(Graphics, Caps);
			ASSERT_TRUE(OtherKey);
			auto C = Manager.GetOrCreateGraphicsPipelineState(Graphics, *OtherKey, "Other");
			ASSERT_TRUE(C);
			EXPECT_NE(A, C);
			EXPECT_EQ(A->GetPipelineLayout(), C->GetPipelineLayout());
			const auto Stats = Device.GetPipelineCacheStatistics().StructuralLayouts;
			EXPECT_EQ(Stats.NativeCreations, 1u);
			EXPECT_EQ(Stats.Hits, 2u);
		});
	}

	struct FVulkanPipelineCacheTestAccess
	{
		static auto TrackMetadata(FVulkanDevice& Device)
		{
			return std::pair{Device.CacheMetadata, Device.NativeMetadata};
		}

		static auto PauseCreation(FVulkanDevice& Device)
		{
			return std::unique_lock(Device.GetPipelineStateCache().CreationMutex);
		}

		static auto Handle(FVulkanDevice& Device, const FGraphicsPipelineStateRHIRef& State) -> VkPipeline
		{
			auto Lock = Device.AccessPipelineCacheStatistics();
			return static_cast<const FVulkanGraphicsPipelineState&>(*State).Pipeline;
		}

		static auto Handle(const FComputePipelineStateRHIRef& State) -> VkPipeline
		{
			return static_cast<const FVulkanComputePipelineState&>(*State).Pipeline;
		}

		static auto RecordingCount(FVulkanDevice& Device, VkPipeline Pipeline) -> uint32
		{
			auto& Queue = Device.GetDeferredDeletionQueue();
			std::lock_guard Lock(Queue.Mutex);
			auto It = Queue.RecordedPipelines.find(Pipeline);
			return It == Queue.RecordedPipelines.end() ? 0 : It->second.Count;
		}

		static bool QueuedForDeletion(FVulkanDevice& Device, VkPipeline Pipeline)
		{
			auto& Queue = Device.GetDeferredDeletionQueue();
			std::lock_guard Lock(Queue.Mutex);
			return std::ranges::any_of(Queue.Incoming.Entries, [Pipeline](const auto& Entry) {
				return Entry.Type == FDeferredDeletionQueue::EType::Pipeline && Entry.Handle == reinterpret_cast<uint64>(Pipeline);
			});
		}

		static auto RejectGraphics(FVulkanPipelineStateCacheManager& Manager, const FGraphicsPipelineStateInitializer& Input,
			const FGraphicsPipelineStateKey& Key) -> TRefCountPtr<FVulkanGraphicsPipelineState>
		{
			auto Dispatch = *Manager.PipelineDispatch;
			Dispatch.vkCreateGraphicsPipelines = [](VkDevice, VkPipelineCache, uint32_t,
				const VkGraphicsPipelineCreateInfo*, const VkAllocationCallbacks*, VkPipeline*) -> VkResult {
				return VK_ERROR_INVALID_SHADER_NV;
			};
			const TGuardValue<const VULKAN_HPP_DEFAULT_DISPATCHER_TYPE*> Override(Manager.PipelineDispatch, &Dispatch);
			return Manager.GetOrCreateGraphicsPipelineState(Input, Key, "Reject");
		}

		// Substitute only this fresh manager's compiler. Leave device-wide Vulkan dispatch intact.
		static auto RejectCompute(FVulkanPipelineStateCacheManager& Manager, const FComputePipelineStateInitializer& Input,
			const FComputePipelineStateKey& Key) -> TRefCountPtr<FVulkanComputePipelineState>
		{
			auto Dispatch = *Manager.PipelineDispatch;
			Dispatch.vkCreateComputePipelines = [](VkDevice, VkPipelineCache, uint32_t,
				const VkComputePipelineCreateInfo*, const VkAllocationCallbacks*, VkPipeline*) -> VkResult {
				return VK_ERROR_INVALID_SHADER_NV;
			};
			const TGuardValue<const VULKAN_HPP_DEFAULT_DISPATCHER_TYPE*> Override(Manager.PipelineDispatch, &Dispatch);
			return Manager.GetOrCreateComputePipelineState(Input, Key, "Reject");
		}
	};

	TEST_F(FVulkanPipelineCacheTests, PushRangesDistinguishLayoutsAndOutliveGraphicsObjects)
	{
		WithPipelineInitializers([](FVulkanDevice& Device, auto Graphics, auto) {
			{
				auto Access = Device.AccessPipelineCacheStatistics();
				Access.Get().GraphicsPipelines.Capacity = 1;
			}
			auto Create = [&](FPushConstantRange Range) {
				Graphics.PipelineLayout.PushConstantRanges = {Range};
				return GDynamicRHI->RHICreateGraphicsPipelineState("Range", Graphics);
			};
			const auto Handle = [](const FGraphicsPipelineStateRHIRef& Pipeline) {
				return static_cast<FVulkanGraphicsPipelineState*>(Pipeline.GetReference())->GetPipelineLayout();
			};
			auto First = Create({EShaderStageFlags::Vertex, 0, 4});
			ASSERT_TRUE(First);
			const auto Pinned = Handle(First);
			for (const auto Range : {FPushConstantRange{EShaderStageFlags::Vertex, 4, 4},
				FPushConstantRange{EShaderStageFlags::Vertex, 0, 8},
				FPushConstantRange{EShaderStageFlags::Fragment, 0, 4}})
			{
				auto Other = Create(Range);
				ASSERT_TRUE(Other);
				EXPECT_NE(Handle(Other), Pinned);
			}
			const auto Stats = Device.GetPipelineCacheStatistics().StructuralLayouts;
			EXPECT_EQ(Stats.NativeCreations, 4u);
			EXPECT_EQ(Stats.Capacity, 0u);
			EXPECT_EQ(Stats.Occupancy, 4u);
			EXPECT_EQ(Stats.Evictions, 0u);
			auto& Commands = GCommandListExecutor.GetImmediateCommandList();
			Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThreadFlushResources);
			EXPECT_EQ(Handle(First), Pinned);
			First = nullptr;
			Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThreadFlushResources);
			auto Recreated = Create({EShaderStageFlags::Vertex, 0, 4});
			ASSERT_TRUE(Recreated);
			EXPECT_EQ(Handle(Recreated), Pinned);
			const auto After = Device.GetPipelineCacheStatistics();
			EXPECT_EQ(After.GraphicsPipelines.NativeCreations, 5u);
			EXPECT_EQ(After.StructuralLayouts.NativeCreations, 4u);
			EXPECT_EQ(After.StructuralLayouts.Hits, 1u);
		});
	}

	TEST_F(FVulkanPipelineCacheTests, RejectedComputeShaderKeepsNewLayoutForRetry)
	{
		WithPipelineInitializers([](FVulkanDevice& Device, auto, auto Compute) {
			auto First = GDynamicRHI->RHICreateComputePipelineState("Warm", Compute);
			ASSERT_TRUE(First);
			auto Changed = Compute;
			Changed.PipelineLayout.PushConstantRanges.push_back({EShaderStageFlags::Compute, 0, 4});
			auto Key = BuildComputePipelineStateKey(Changed, GDynamicRHI->RHIGetCapabilities());
			ASSERT_TRUE(Key);
			EXPECT_FALSE(FVulkanPipelineCacheTestAccess::RejectCompute(Device.GetPipelineStateCache(), Changed, *Key));
			EXPECT_EQ(GDynamicRHI->RHICreateComputePipelineState("Warm", Compute), First);
			const auto Before = Device.GetPipelineCacheStatistics();
			EXPECT_EQ(Before.ComputePipelines.FailedCandidates, 1u);
			EXPECT_EQ(Before.ComputePipelines.Evictions, 0u);
			EXPECT_EQ(Before.StructuralLayouts.Evictions, 0u);
			EXPECT_EQ(Before.StructuralLayouts.Occupancy, 2u);
			EXPECT_EQ(Before.StructuralLayouts.NativeCreations, 2u);
			EXPECT_EQ(Before.StructuralLayouts.Misses, 2u);
			EXPECT_TRUE(GDynamicRHI->RHICreateComputePipelineState("Retry", Changed));
			const auto After = Device.GetPipelineCacheStatistics();
			EXPECT_EQ(After.ComputePipelines.Evictions, 0u);
			EXPECT_EQ(After.ComputePipelines.NativeCreations, 2u);
			EXPECT_EQ(After.StructuralLayouts.Evictions, 0u);
			EXPECT_EQ(After.StructuralLayouts.NativeCreations, Before.StructuralLayouts.NativeCreations);
			EXPECT_EQ(After.StructuralLayouts.Hits, Before.StructuralLayouts.Hits + 1);
		});
	}

	TEST_F(FVulkanPipelineCacheTests, DeferredComputeDestructorCannotEraseReplacement)
	{
		WithPipelineInitializers([](FVulkanDevice& Device, auto, auto Compute) {
			auto Old = GDynamicRHI->RHICreateComputePipelineState("old", Compute);
			ASSERT_TRUE(Old);
			Old = nullptr;
			auto Replacement = GDynamicRHI->RHICreateComputePipelineState("replacement", Compute);
			ASSERT_TRUE(Replacement);
			auto& Cmd = FRHICommandListImmediate::Get();
			Cmd.ImmediateFlush(EImmediateFlushType::FlushRHIThreadFlushResources);
			EXPECT_EQ(GDynamicRHI->RHICreateComputePipelineState("live", Compute), Replacement);
			const auto Stats = Device.GetPipelineCacheStatistics().ComputePipelines;
			EXPECT_EQ(Stats.NativeCreations, 2u);
			EXPECT_EQ(Stats.Occupancy, 1u);
			Replacement = nullptr;
			Cmd.ImmediateFlush(EImmediateFlushType::FlushRHIThreadFlushResources);
			EXPECT_EQ(Device.GetPipelineCacheStatistics().ComputePipelines.Occupancy, 0u);
		});
	}

	TEST_F(FVulkanPipelineCacheTests, SealedComputeRecordingProtectsHandleAfterLastObjectRelease)
	{
		WithPipelineInitializers([](FVulkanDevice& Device, auto, auto Compute) {
			auto State = GDynamicRHI->RHICreateComputePipelineState("record", Compute);
			ASSERT_TRUE(State);
			const auto Handle = FVulkanPipelineCacheTestAccess::Handle(State);
			std::unique_ptr<FVulkanPayload> Sealed;
			GCommandListExecutor.ExecuteSynchronousOperation(false, [&] {
				auto* Context = Device.GetImmediateContext();
				static_cast<IRHICommandContext&>(*Context).RHISetComputePipelineState(*State);
				Sealed = Context->Finalize();
			});
			State = nullptr;
			FRHICommandListImmediate::Get().ImmediateFlush(EImmediateFlushType::FlushRHIThreadFlushResources);
			EXPECT_EQ(Device.GetPipelineCacheStatistics().ComputePipelines.Occupancy, 0u);
			GCommandListExecutor.ExecuteSynchronousOperation(false, [&] {
				EXPECT_EQ(FVulkanPipelineCacheTestAccess::RecordingCount(Device, Handle), 1u);
				EXPECT_FALSE(FVulkanPipelineCacheTestAccess::QueuedForDeletion(Device, Handle));
				Sealed.reset();
				EXPECT_EQ(FVulkanPipelineCacheTestAccess::RecordingCount(Device, Handle), 0u);
				EXPECT_TRUE(FVulkanPipelineCacheTestAccess::QueuedForDeletion(Device, Handle));
			});
		});
	}

	static void AdvancePipelineFrame()
	{
		auto& Commands = FRHICommandListImmediate::Get();
		Commands.GetExecutor().SubmitBeginFrame();
		Commands.GetExecutor().SubmitEndFrame();
		Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
	}

	TEST_F(FVulkanPipelineCacheTests, SubmittedFramesRotateRuntimeStatesAndKeepPrecacheHistory)
	{
		WithPipelineInitializers([](FVulkanDevice&, auto Graphics, auto Compute) {
			auto Warm = PipelineStateCache::PrecacheGraphicsPipelineState(Graphics, "frame warmup");
			ASSERT_TRUE(Warm);
			ASSERT_EQ(Warm.Wait(), ERHIPipelineState::Ready);
			auto Draw = PipelineStateCache::TryGetOrCreateGraphicsPipelineState(Graphics);
			auto Dispatch = PipelineStateCache::TryGetOrCreateComputePipelineState(Compute);
			ASSERT_TRUE(Draw);
			ASSERT_TRUE(Dispatch);
			ASSERT_EQ(Draw->Wait(), ERHIPipelineState::Ready);
			ASSERT_EQ(Dispatch->Wait(), ERHIPipelineState::Ready);
			std::weak_ptr<FGraphicsPipelineState> PreviousDraw = Draw;
			std::weak_ptr<FComputePipelineState> PreviousDispatch = Dispatch;
			Draw.reset();
			Dispatch.reset();
			AdvancePipelineFrame();
			EXPECT_FALSE(PreviousDraw.expired());
			EXPECT_FALSE(PreviousDispatch.expired());
			EXPECT_EQ(PipelineStateCache::TryGetOrCreateGraphicsPipelineState(Graphics), PreviousDraw.lock());
			AdvancePipelineFrame();
			EXPECT_FALSE(PreviousDraw.expired());
			EXPECT_TRUE(PreviousDispatch.expired());
			AdvancePipelineFrame();
			EXPECT_TRUE(PreviousDraw.expired());
			EXPECT_EQ(PipelineStateCache::PrecacheGraphicsPipelineState(Graphics).RequestID, Warm.RequestID);
			EXPECT_EQ(PipelineStateCache::GetPrecacheStatus(Warm.RequestID)->FirstUse, EPSOPrecacheFirstUse::Ready);
		});
	}

	struct FScopedGraphicsCapacity
	{
		FVulkanDevice& Device;
		uint64 Previous;
		explicit FScopedGraphicsCapacity(FVulkanDevice& InDevice, uint32 Capacity = 1) : Device(InDevice)
		{
			auto Access = Device.AccessPipelineCacheStatistics();
			Previous = std::exchange(Access.Get().GraphicsPipelines.Capacity, Capacity);
		}
		~FScopedGraphicsCapacity() { Device.AccessPipelineCacheStatistics().Get().GraphicsPipelines.Capacity = Previous; }
	};

	TEST_F(FVulkanPipelineCacheTests, DiscardReleasesEvictedRecordingWithoutSubmission)
	{
		WithPipelineInitializers([](FVulkanDevice& Device, auto Graphics, auto) {
			FScopedGraphicsCapacity Capacity(Device);
			auto State = GDynamicRHI->RHICreateGraphicsPipelineState("record", Graphics);
			ASSERT_TRUE(State);
			const auto Old = FVulkanPipelineCacheTestAccess::Handle(Device, State);
			auto Other = Graphics;
			Other.PipelineLayout.PushConstantRanges.push_back({EShaderStageFlags::Vertex, 0, 4});
			auto Key = BuildGraphicsPipelineStateKey(Other, GDynamicRHI->RHIGetCapabilities());
			ASSERT_TRUE(Key);
			GCommandListExecutor.ExecuteSynchronousOperation(false, [&] {
				auto& Context = *static_cast<IRHICommandContext*>(Device.GetImmediateContext());
				Context.RHISetGraphicsPipelineState(*State);
				ASSERT_TRUE(Device.GetPipelineStateCache().GetOrCreateGraphicsPipelineState(Other, *Key, "replace"));
				EXPECT_EQ(FVulkanPipelineCacheTestAccess::RecordingCount(Device, Old), 1u);
				FRHISubmissionTestAccess::Discard(Context);
				EXPECT_EQ(FVulkanPipelineCacheTestAccess::RecordingCount(Device, Old), 0u);
			});
		});
	}

	TEST_F(FVulkanPipelineCacheTests, SealedRecordingsDelayDeletionUntilLastDiscard)
	{
		WithPipelineInitializers([](FVulkanDevice& Device, auto Graphics, auto) {
			FScopedGraphicsCapacity Capacity(Device);
			auto State = GDynamicRHI->RHICreateGraphicsPipelineState("shared", Graphics);
			ASSERT_TRUE(State);
			const auto Old = FVulkanPipelineCacheTestAccess::Handle(Device, State);
			ASSERT_TRUE(Old);
			auto Other = Graphics;
			Other.PipelineLayout.PushConstantRanges.push_back({EShaderStageFlags::Vertex, 0, 4});
			auto Key = BuildGraphicsPipelineStateKey(Other, GDynamicRHI->RHIGetCapabilities());
			ASSERT_TRUE(Key);
			GCommandListExecutor.ExecuteSynchronousOperation(false, [&] {
				auto* Context = Device.GetImmediateContext();
				auto Record = [&] {
					auto& Commands = static_cast<IRHICommandContext&>(*Context);
					Commands.RHISetGraphicsPipelineState(*State);
					Commands.RHISetGraphicsPipelineState(*State);
					return Context->Finalize();
				};
				auto First = Record();
				auto Second = Record();
				EXPECT_EQ(FVulkanPipelineCacheTestAccess::RecordingCount(Device, Old), 2u);
				ASSERT_TRUE(Device.GetPipelineStateCache().GetOrCreateGraphicsPipelineState(Other, *Key, "evict"));
				EXPECT_FALSE(FVulkanPipelineCacheTestAccess::Handle(Device, State));
				EXPECT_FALSE(FVulkanPipelineCacheTestAccess::QueuedForDeletion(Device, Old));
				Second.reset();
				EXPECT_EQ(FVulkanPipelineCacheTestAccess::RecordingCount(Device, Old), 1u);
				EXPECT_FALSE(FVulkanPipelineCacheTestAccess::QueuedForDeletion(Device, Old));
				First.reset();
				EXPECT_EQ(FVulkanPipelineCacheTestAccess::RecordingCount(Device, Old), 0u);
				EXPECT_TRUE(FVulkanPipelineCacheTestAccess::QueuedForDeletion(Device, Old));
			});
		});
	}

	TEST_F(FVulkanPipelineCacheTests, GraphicsFrameTrimPreservesLiveStatesAcrossRehash)
	{
		WithPipelineInitializers([](FVulkanDevice& Device, auto Graphics, auto) {
			FGraphicsPipelineStateRHIRef Pinned;
			for (uint32 Slot = 0; Slot < 70; ++Slot)
			{
				auto Other = Graphics;
				Other.PipelineLayout.BindingLayouts.emplace_back().BindingLayouts.emplace_back(
					EShaderStageFlags::Vertex, Slot, ERHIBindingType::UniformBuffer);
				auto State = GDynamicRHI->RHICreateGraphicsPipelineState("variant", Other);
				ASSERT_TRUE(State);
				if (!Slot) Pinned = State;
			}
			GCommandListExecutor.ExecuteSynchronousOperation(false, [&] {
				static_cast<IRHICommandContext*>(Device.GetImmediateContext())->RHIBeginFrame({});
			});
			const auto Stats = Device.GetPipelineCacheStatistics().GraphicsPipelines;
			EXPECT_EQ(Stats.Occupancy, 65u);
			EXPECT_EQ(Stats.Evictions, 5u);
			EXPECT_TRUE(FVulkanPipelineCacheTestAccess::Handle(Device, Pinned));
		});
	}

	TEST_F(FVulkanPipelineCacheTests, DeferredDeletionCannotUnlinkReplacementWithSameKey)
	{
		WithPipelineInitializers([](FVulkanDevice& Device, auto Graphics, auto) {
			FScopedGraphicsCapacity Capacity(Device);
			auto Other = Graphics;
			Other.PipelineLayout.PushConstantRanges.push_back({EShaderStageFlags::Vertex, 0, 4});
			auto Old = GDynamicRHI->RHICreateGraphicsPipelineState("old", Graphics);
			ASSERT_TRUE(Old);
			ASSERT_TRUE(GDynamicRHI->RHICreateGraphicsPipelineState("displace", Other));
			Old = nullptr;
			auto Replacement = GDynamicRHI->RHICreateGraphicsPipelineState("new", Graphics);
			ASSERT_TRUE(Replacement);
			ASSERT_TRUE(GDynamicRHI->RHICreateGraphicsPipelineState("displace again", Other));
			FRHICommandListImmediate::Get().ImmediateFlush(EImmediateFlushType::FlushRHIThreadFlushResources);
			EXPECT_EQ(GDynamicRHI->RHICreateGraphicsPipelineState("rebuild", Graphics), Replacement);
			EXPECT_EQ(Device.GetPipelineCacheStatistics().GraphicsPipelines.NativeCreations, 5u);
		});
	}

	TEST_F(FVulkanPipelineCacheTests, TransientPrecacheReusesEvictedObjectWithoutRestoringResidency)
	{
		WithPipelineInitializers([](FVulkanDevice& Device, auto Graphics, auto) {
			FScopedGraphicsCapacity Capacity(Device);
			const auto Original = GDynamicRHI->RHICreateGraphicsPipelineState("original", Graphics);
			ASSERT_TRUE(Original);
			auto Other = Graphics;
			Other.PipelineLayout.PushConstantRanges.push_back({EShaderStageFlags::Vertex, 0, 4});
			const auto Resident = GDynamicRHI->RHICreateGraphicsPipelineState("resident", Other);
			ASSERT_TRUE(Resident);
			const auto CheckCounts = [&](uint64 Creations, uint64 Evictions) {
				const auto Stats = Device.GetPipelineCacheStatistics().GraphicsPipelines;
				EXPECT_EQ(Stats.NativeCreations, Creations);
				EXPECT_EQ(Stats.Evictions, Evictions);
				EXPECT_EQ(Stats.Occupancy, 1u);
			};
			CheckCounts(2, 1);
			const auto Warm = PipelineStateCache::PrecacheGraphicsPipelineState(Graphics, "transient");
			ASSERT_TRUE(Warm);
			ASSERT_EQ(Warm.Wait(), ERHIPipelineState::Ready);
			CheckCounts(2, 1);
			EXPECT_FALSE(FVulkanPipelineCacheTestAccess::Handle(Device, Original));

			const auto Retained = PipelineStateCache::PrecacheGraphicsPipelineState(Graphics, "retain",
				EPSOPrecachePriority::High, EPSOPrecacheRetention::Retained);
			ASSERT_TRUE(Retained);
			ASSERT_EQ(Retained.Wait(), ERHIPipelineState::Ready);
			EXPECT_EQ(Retained.RequestID, Warm.RequestID);
			CheckCounts(3, 1);
			EXPECT_TRUE(FVulkanPipelineCacheTestAccess::Handle(Device, Original));
			EXPECT_EQ(GDynamicRHI->RHICreateGraphicsPipelineState("promote", Graphics), Original);
			EXPECT_TRUE(PipelineStateCache::ReleasePrecachedPSO(Retained.RequestID));
			CheckCounts(3, 2);
		});
	}

	TEST_F(FVulkanPipelineCacheTests, GraphicsWarmupDoesNotDisplaceRenderedPipelines)
	{
		WithPipelineInitializers([](FVulkanDevice& Device, auto Graphics, auto) {
			FScopedGraphicsCapacity Capacity(Device);
			auto Rendered = GDynamicRHI->RHICreateGraphicsPipelineState("render", Graphics);
			ASSERT_TRUE(Rendered);
			const auto Original = FVulkanPipelineCacheTestAccess::Handle(Device, Rendered);
			for (uint32 Slot = 0; Slot < 8; ++Slot)
			{
				auto Other = Graphics;
				Other.PipelineLayout.PushConstantRanges.push_back({EShaderStageFlags::Vertex, Slot * 4, 4});
				auto Warm = PipelineStateCache::PrecacheGraphicsPipelineState(Other, "warm");
				ASSERT_TRUE(Warm);
				ASSERT_EQ(Warm.Wait(), ERHIPipelineState::Ready);
				EXPECT_EQ(PipelineStateCache::PrecacheGraphicsPipelineState(Other, "history").RequestID, Warm.RequestID);
			}
			EXPECT_EQ(FVulkanPipelineCacheTestAccess::Handle(Device, Rendered), Original);
			EXPECT_EQ(GDynamicRHI->RHICreateGraphicsPipelineState("hit", Graphics), Rendered);
			auto Retained = Graphics;
			Retained.PipelineLayout.PushConstantRanges.push_back({EShaderStageFlags::Vertex, 0, 8});
			auto Request = PipelineStateCache::PrecacheGraphicsPipelineState(Retained, "retained",
				EPSOPrecachePriority::High, EPSOPrecacheRetention::Retained);
			ASSERT_TRUE(Request);
			ASSERT_EQ(Request.Wait(), ERHIPipelineState::Ready);
			const auto Stats = Device.GetPipelineCacheStatistics().GraphicsPipelines;
			EXPECT_EQ(Stats.Occupancy, 1u);
			EXPECT_EQ(Stats.NativeCreations, 10u);
			EXPECT_EQ(Stats.Evictions, 0u);
			ASSERT_TRUE(GDynamicRHI->RHICreateGraphicsPipelineState("promote", Retained));
			EXPECT_TRUE(PipelineStateCache::ReleasePrecachedPSO(Request.RequestID));
			EXPECT_FALSE(FVulkanPipelineCacheTestAccess::Handle(Device, Rendered));
			EXPECT_EQ(Device.GetPipelineCacheStatistics().GraphicsPipelines.NativeCreations, 10u);
		});
	}

	TEST_F(FVulkanPipelineCacheTests, GraphicsRecreationRechecksIdentityAndRollsBackRejectedMiss)
	{
		WithPipelineInitializers([](FVulkanDevice& Device, auto Graphics, auto) {
			FScopedGraphicsCapacity Capacity(Device);
			auto Original = GDynamicRHI->RHICreateGraphicsPipelineState("original", Graphics);
			ASSERT_TRUE(Original);
			auto Other = Graphics;
			Other.PipelineLayout.PushConstantRanges.push_back({EShaderStageFlags::Vertex, 0, 4});
			auto Victim = GDynamicRHI->RHICreateGraphicsPipelineState("evict", Other);
			ASSERT_TRUE(Victim);
			auto Key = BuildGraphicsPipelineStateKey(Graphics, GDynamicRHI->RHIGetCapabilities());
			ASSERT_TRUE(Key);
			auto& Manager = Device.GetPipelineStateCache();
			EXPECT_FALSE(FVulkanPipelineCacheTestAccess::RejectGraphics(Manager, Graphics, *Key));
			EXPECT_EQ(GDynamicRHI->RHICreateGraphicsPipelineState("rollback", Other), Victim);
			EXPECT_EQ(Device.GetPipelineCacheStatistics().GraphicsPipelines.Evictions, 1u);
			std::vector<std::future<FGraphicsPipelineStateRHIRef>> Workers;
			for (int I = 0; I < 8; ++I)
				Workers.push_back(std::async(std::launch::async, [&]() -> FGraphicsPipelineStateRHIRef {
					return Manager.GetOrCreateGraphicsPipelineState(Graphics, *Key, "rebuild");
				}));
			for (auto& Worker : Workers) EXPECT_EQ(Worker.get(), Original);
			const auto Stats = Device.GetPipelineCacheStatistics().GraphicsPipelines;
			EXPECT_EQ(Stats.Occupancy, 1u);
			EXPECT_EQ(Stats.NativeCreations, 3u);
			EXPECT_EQ(Stats.FailedCandidates, 1u);
			EXPECT_EQ(Stats.Evictions, 2u);
		});
	}

	TEST_F(FVulkanPipelineCacheTests, DrawJoinsPendingWarmupAndBindsAfterPublication)
	{
		WithPipelineInitializers([](FVulkanDevice& Device, auto Graphics, auto) {
			Graphics.RasterizerState = RHICreateRasterizerState({.CullMode = ERHICullMode::None});
			auto& Cmd = FRHICommandListImmediate::Get();
			auto Output = GDynamicRHI->RHICreateTexture(Cmd, FRHITextureCreateDesc::Create2D(
				"Late", 8, 8, EPixelFormat::RGBA8_UNORM).SetFlags(
					ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::CPUReadback));
			ASSERT_TRUE(Output);
			FRHIRenderPassInfo Pass;
			Pass.RenderTargetLayout = Graphics.RenderTargetLayout;
			Pass.ColorRenderTargets[0] = Output;
			auto Gate = FVulkanPipelineCacheTestAccess::PauseCreation(Device);
			auto Warm = PipelineStateCache::PrecacheGraphicsPipelineState(Graphics);
			ASSERT_TRUE(Warm);
			auto Runtime = PipelineStateCache::TryGetOrCreateGraphicsPipelineState(Graphics);
			ASSERT_TRUE(Runtime);
			EXPECT_EQ(Runtime->GetState(), ERHIPipelineState::Pending);
			const auto Active = GDynamicRHI->RHIGetPipelineCreationStatistics();
			EXPECT_EQ(Active.SharedPendingHits, 1u);
			EXPECT_EQ(Active.UnfinishedRequests, 1u);
			EXPECT_GT(Active.UnfinishedDescriptionBytes, 0u);
			Cmd.Transition({Output, ERHIAccess::Discard, ERHIAccess::ColorAttachmentReadWrite});
			Cmd.BeginRenderPass(Pass, "Late");
			Cmd.SetGraphicsPipelineState(Runtime);
			Cmd.SetViewport(0, 0, 0, 8, 8, 1);
			Cmd.SetScissor(0, 0, 8, 8);
			Cmd.Draw({.VertexCount = 3});
			Cmd.EndRenderPass();
			Gate.unlock();
			FByteBuffer Pixels;
			ASSERT_TRUE(GDynamicRHI->RHIReadTexture2D(Cmd, Output, 0, 0, Pixels));
			ASSERT_EQ(Pixels.size(), 8u * 8u * 4u);
			EXPECT_EQ(Warm.GetState(), ERHIPipelineState::Ready);
			EXPECT_EQ(PipelineStateCache::GetPrecacheStatus(Warm.RequestID)->FirstUse, EPSOPrecacheFirstUse::TooLate);
			EXPECT_EQ(GDynamicRHI->RHIGetPipelineCreationStatistics().NativeRequests, 1u);
			// The transient compile drops its handle. Binding reconstructs one resident pipeline.
			EXPECT_EQ(Device.GetPipelineCacheStatistics().GraphicsPipelines.NativeCreations, 2u);
			EXPECT_GT(std::count(Pixels.begin(), Pixels.end(), std::byte{191}), 20);
		});
	}

	static void ExercisePipelineLifetime(FVulkanDevice& Device, FGraphicsPipelineStateInitializer Graphics,
		FComputePipelineStateInitializer Compute, FPSOPrecacheRequestID& Previous)
	{
		auto [Cache, Native] = FVulkanPipelineCacheTestAccess::TrackMetadata(Device);
		FScopedGraphicsCapacity Capacity(Device);
		Graphics.RasterizerState = RHICreateRasterizerState({.CullMode = ERHICullMode::None});
		auto Warm = PipelineStateCache::PrecacheGraphicsPipelineState(Graphics, "warm",
			EPSOPrecachePriority::High, EPSOPrecacheRetention::Retained);
		ASSERT_TRUE(Warm);
		ASSERT_EQ(Warm.Wait(), ERHIPipelineState::Ready);
		ASSERT_TRUE(PipelineStateCache::ReleasePrecachedPSO(Warm.RequestID));
		EXPECT_FALSE(PipelineStateCache::ReleasePrecachedPSO(Warm.RequestID));
		AdvancePipelineFrame();
		auto ComputeWarm = PipelineStateCache::PrecacheComputePipelineState(Compute, "compute",
			EPSOPrecachePriority::Medium, EPSOPrecacheRetention::UntilFirstUse);
		ASSERT_TRUE(ComputeWarm);
		ASSERT_EQ(ComputeWarm.Wait(), ERHIPipelineState::Ready);
		const auto Before = GDynamicRHI->RHIGetPipelineCreationStatistics();
		EXPECT_EQ(Before.GraphicsPrecacheRecords, 1u);
		EXPECT_EQ(Before.ComputePrecacheRecords, 1u);
		EXPECT_EQ(Before.GraphicsRuntimeEntries + Before.ComputeRuntimeEntries, 0u);
		EXPECT_EQ(Before.NativeRequests, 2u);
		EXPECT_EQ(Device.GetPipelineCacheStatistics().GraphicsPipelines.Occupancy, 0u);
		Previous = Warm.RequestID;
		auto Dispatch = PipelineStateCache::TryGetOrCreateComputePipelineState(Compute);
		ASSERT_TRUE(Dispatch);
		auto Runtime = PipelineStateCache::TryGetOrCreateGraphicsPipelineState(Graphics);
		ASSERT_TRUE(Runtime);
		ASSERT_EQ(Runtime->Wait(), ERHIPipelineState::Ready);
		auto Original = Runtime->GetRHIPipeline();
		ASSERT_TRUE(Original);
		const auto Old = FVulkanPipelineCacheTestAccess::Handle(Device, Original);
		ASSERT_TRUE(Old);
		auto Other = Graphics;
		Other.PipelineLayout.PushConstantRanges.push_back({EShaderStageFlags::Vertex, 0, 4});
		auto& Cmd = FRHICommandListImmediate::Get();
		auto Output = GDynamicRHI->RHICreateTexture(Cmd, FRHITextureCreateDesc::Create2D(
			"Rebind", 8, 8, EPixelFormat::RGBA8_UNORM).SetFlags(
				ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::CPUReadback));
		ASSERT_TRUE(Output);
		FRHIRenderPassInfo Pass;
		Pass.RenderTargetLayout = Graphics.RenderTargetLayout;
		Pass.ColorRenderTargets[0] = Output;
		Cmd.SetComputePipelineState(Dispatch);
		Cmd.Dispatch(1, 1, 1);
		Cmd.Transition({Output, ERHIAccess::Discard, ERHIAccess::ColorAttachmentReadWrite});
		Cmd.BeginRenderPass(Pass, "Rebind");
		Cmd.SetGraphicsPipelineState(Runtime);
		Cmd.SetViewport(0, 0, 0, 8, 8, 1);
		Cmd.SetScissor(0, 0, 4, 8);
		Cmd.Draw({.VertexCount = 3});
		FGraphicsPipelineStateRHIRef Displaced;
		Cmd.EnqueueLambda([&] {
			auto Key = BuildGraphicsPipelineStateKey(Other, GDynamicRHI->RHIGetCapabilities());
			ASSERT_TRUE(Key);
			auto Replacement = Device.GetPipelineStateCache().GetOrCreateGraphicsPipelineState(Other, *Key, "evict");
			ASSERT_TRUE(Replacement);
			Displaced = Replacement;
			EXPECT_TRUE(FVulkanPipelineCacheTestAccess::Handle(Device, Displaced));
			EXPECT_FALSE(FVulkanPipelineCacheTestAccess::Handle(Device, Original));
			EXPECT_EQ(FVulkanPipelineCacheTestAccess::RecordingCount(Device, Old), 1u);
		});
		auto Hit = PipelineStateCache::TryGetOrCreateGraphicsPipelineState(Graphics);
		EXPECT_EQ(Hit, Runtime);
		Cmd.SetGraphicsPipelineState(Hit);
		Cmd.SetScissor(4, 0, 4, 8);
		Cmd.Draw({.VertexCount = 3});
		Cmd.EndRenderPass();
		FByteBuffer Pixels;
		ASSERT_TRUE(GDynamicRHI->RHIReadTexture2D(Cmd, Output, 0, 0, Pixels));
		ASSERT_EQ(Pixels.size(), 8u * 8u * 4u);
		// Disjoint halves prove that both the original and rebuilt pipeline rendered.
		std::array<size_t, 2> Colored{};
		for (size_t I = 0; I < Pixels.size(); I += 4)
		{
			if (Pixels[I + 2] == std::byte{0}) continue;
			EXPECT_NEAR(std::to_integer<int>(Pixels[I]), 64, 1);
			EXPECT_NEAR(std::to_integer<int>(Pixels[I + 1]), 128, 1);
			EXPECT_NEAR(std::to_integer<int>(Pixels[I + 2]), 191, 1);
			EXPECT_EQ(Pixels[I + 3], std::byte{255});
			++Colored[(I / 4 % 8) / 4];
		}
		EXPECT_GT(Colored[0], 0u);
		EXPECT_GT(Colored[1], 0u);
		EXPECT_GT(Colored[0] + Colored[1], 20u);
		ASSERT_TRUE(Displaced);
		EXPECT_FALSE(FVulkanPipelineCacheTestAccess::Handle(Device, Displaced));
		Displaced = nullptr;
		const auto Rebuilt = FVulkanPipelineCacheTestAccess::Handle(Device, Original);
		ASSERT_TRUE(Rebuilt);
		EXPECT_NE(Old, Rebuilt);
		EXPECT_EQ(FVulkanPipelineCacheTestAccess::RecordingCount(Device, Old), 0u);
		EXPECT_EQ(Hit->GetRHIPipeline(), Original);
		EXPECT_EQ(GDynamicRHI->RHICreateGraphicsPipelineState("same", Graphics), Original);
		EXPECT_EQ(PipelineStateCache::GetPrecacheStatus(Warm.RequestID)->FirstUse, EPSOPrecacheFirstUse::Ready);
		const auto Stats = Device.GetPipelineCacheStatistics().GraphicsPipelines;
		EXPECT_EQ(Stats.Occupancy, 1u);
		EXPECT_EQ(Stats.NativeCreations, 4u);
		EXPECT_EQ(Stats.Evictions, 2u);
		EXPECT_EQ(Device.GetPipelineCacheStatistics().ComputePipelines.NativeCreations, 1u);
		auto Snapshot = GDynamicRHI->RHIGetPipelineCreationStatistics();
		EXPECT_EQ(Snapshot.GraphicsRuntimeEntries, 1u);
		EXPECT_EQ(Snapshot.ComputeRuntimeEntries, 1u);
		EXPECT_EQ(Snapshot.UnfinishedRequests, 0u);
		EXPECT_EQ(Snapshot.UnfinishedDescriptionBytes, 0u);
		EXPECT_EQ(Snapshot.NativeRequests, 3u);
		const auto LiveBytes = Cache.GetUsedBytes();
		const auto NativeBytes = Native.GetUsedBytes();
		EXPECT_GT(NativeBytes, 0u);
		for (int Repeat = 0; Repeat < 32; ++Repeat)
		{
			EXPECT_EQ(PipelineStateCache::PrecacheGraphicsPipelineState(Graphics).RequestID, Warm.RequestID);
			EXPECT_EQ(PipelineStateCache::PrecacheComputePipelineState(Compute).RequestID, ComputeWarm.RequestID);
			EXPECT_EQ(PipelineStateCache::TryGetOrCreateGraphicsPipelineState(Graphics), Runtime);
			EXPECT_EQ(PipelineStateCache::TryGetOrCreateComputePipelineState(Compute), Dispatch);
		}
		EXPECT_EQ(Cache.GetUsedBytes(), LiveBytes);
		EXPECT_EQ(Native.GetUsedBytes(), NativeBytes);
		std::weak_ptr<FGraphicsPipelineState> DrawState = Runtime;
		std::weak_ptr<FComputePipelineState> ComputeState = Dispatch;
		Runtime.reset();
		Hit.reset();
		Dispatch.reset();
		Original = nullptr;
		AdvancePipelineFrame();
		EXPECT_FALSE(DrawState.expired());
		AdvancePipelineFrame();
		Snapshot = GDynamicRHI->RHIGetPipelineCreationStatistics();
		EXPECT_EQ(Snapshot.GraphicsRuntimeEntries + Snapshot.ComputeRuntimeEntries, 0u);
		EXPECT_EQ(Snapshot.GraphicsPrecacheRecords + Snapshot.ComputePrecacheRecords, 2u);
		EXPECT_EQ(Snapshot.NativeRequests, 3u);
		// Rotation drops map ownership. The immediate recorder still owns both bindings.
		EXPECT_EQ(DrawState.use_count(), 1);
		EXPECT_EQ(ComputeState.use_count(), 1);
		Cmd.SwitchPipeline(ERHIPipeline::None);
		Cmd.SwitchPipeline(ERHIPipeline::Graphics);
		EXPECT_TRUE(DrawState.expired());
		EXPECT_TRUE(ComputeState.expired());
		const auto HistoryBytes = Cache.GetUsedBytes();
		EXPECT_LT(HistoryBytes, LiveBytes);
		EXPECT_GT(HistoryBytes, 0u);
		Cmd.ImmediateFlush(EImmediateFlushType::FlushRHIThreadFlushResources);
		EXPECT_EQ(Device.GetPipelineCacheStatistics().ComputePipelines.Occupancy, 0u);
		for (uint32 Index = 1; Index <= 8; ++Index)
		{
			Compute.PipelineLayout.PushConstantRanges = {{EShaderStageFlags::Compute, 0, 4 * Index}};
			auto Unique = PipelineStateCache::PrecacheComputePipelineState(Compute);
			ASSERT_TRUE(Unique);
			ASSERT_EQ(Unique.Wait(), ERHIPipelineState::Ready);
			EXPECT_EQ(PipelineStateCache::PrecacheComputePipelineState(Compute).RequestID, Unique.RequestID);
		}
		Snapshot = GDynamicRHI->RHIGetPipelineCreationStatistics();
		EXPECT_EQ(Snapshot.ComputePrecacheRecords, 9u);
		EXPECT_EQ(Snapshot.NativeRequests, 11u);
		EXPECT_EQ(Snapshot.UnfinishedDescriptionBytes, 0u);
		EXPECT_GT(Cache.GetUsedBytes(), HistoryBytes);
		// Wait() observes publication before the last worker releases its inputs.
		// Join it before checking that no backend owner survives RHI shutdown.
		GDynamicRHI->RHIGetPipelineStateCache()->Shutdown();
		Cmd.ImmediateFlush(EImmediateFlushType::FlushRHIThreadFlushResources);
		EXPECT_EQ(Device.GetPipelineCacheStatistics().ComputePipelines.Occupancy, 0u);
		EXPECT_EQ(Device.GetPipelineCacheStatistics().ComputePipelines.NativeCreations, 9u);
	}

	template<typename TTest>
	static void WithIsolatedDriverCache(TTest&& Test)
	{
		// Preserve any existing driver data while exercising a real save/load boundary.
		const auto Path = std::filesystem::path(FPaths::LaunchSavedDir()) / "Vulkan" / "PipelineCache-v1.bin";
		const auto Backup = Path.string() + ".before-test";
		ASSERT_FALSE(std::filesystem::exists(Backup));
		const bool Saved = std::filesystem::exists(Path);
		if (Saved) std::filesystem::rename(Path, Backup);
		struct FRestore
		{
			std::filesystem::path File, Original;
			bool Saved;
			~FRestore()
			{
				std::error_code Error;
				std::filesystem::remove(File, Error);
				EXPECT_FALSE(Error) << Error.message();
				if (Saved) std::filesystem::rename(Original, File, Error);
				EXPECT_FALSE(Error) << Error.message();
			}
		} Restore{Path, Backup, Saved};
		Test(Path);
	}

	TEST_F(FVulkanPipelineExecutionModeTests, DriverCacheRepairsInvalidHeadersAndRestoresRemovedFiles)
	{
		WithIsolatedDriverCache([](const auto& Path) {
			const auto Restart = [&](uint64 Loads, uint64 Rejects, bool Remove = false) {
				Testing::FScopedRHIEnvironment Environment(ERHIBackend::Vulkan, ResolveRHIExecutionMode("threaded"));
				::Durin::Testing::RunOnRHIRenderingThreadForTests([&] {
					const auto Stats = GDynamicRHI->RHIGetPipelineCacheStatistics();
					EXPECT_EQ(Stats.PersistentLoads, Loads);
					EXPECT_EQ(Stats.PersistentRejects, Rejects);
				});
				if (Remove) ASSERT_TRUE(std::filesystem::remove(Path));
			};

			Restart(0, 0);
			auto File = FFileHelper::LoadFileToArray(Path);
			ASSERT_TRUE(File);
			constexpr size_t WrapperSize = 5 * sizeof(uint32) + VK_UUID_SIZE;
			constexpr uint32 InvalidSize = 4 * sizeof(uint32) + VK_UUID_SIZE + 1;
			ASSERT_GE(File->size(), WrapperSize + sizeof(InvalidSize));
			std::memcpy(File->data() + WrapperSize, &InvalidSize, sizeof(InvalidSize));
			ASSERT_TRUE(FFileHelper::SaveArrayToFileAtomically(*File, Path));
			Restart(0, 1);
			Restart(1, 0, true);

			auto Before = FFileHelper::LoadFileToArray(Path);
			ASSERT_TRUE(Before);
			std::filesystem::last_write_time(Path, std::filesystem::last_write_time(Path) - std::chrono::hours(24));
			const auto Stamp = std::filesystem::last_write_time(Path);
			Restart(1, 0);
			auto After = FFileHelper::LoadFileToArray(Path);
			ASSERT_TRUE(After);
			// A driver may change its serialization even without new pipelines.
			if (*Before == *After) EXPECT_EQ(std::filesystem::last_write_time(Path), Stamp);
		});
	}

	TEST_F(FVulkanPipelineExecutionModeTests, RuntimeHitRebuildsWhileRecordingProtectsEvictedHandle)
	{
		WithIsolatedDriverCache([](const auto&) {
			FPSOPrecacheRequestID Previous;
			for (uint32 Cycle : {0u, 1u})
			{
				SCOPED_TRACE(Cycle);
				FRHIPipelineMetadataTracker Cache, Native;
				{
					Testing::FScopedRHIEnvironment Environment(ERHIBackend::Vulkan, ResolveRHIExecutionMode("threaded"));
					WithPipelineInitializers([&](FVulkanDevice& Device, auto Graphics, auto Compute) {
						std::tie(Cache, Native) = FVulkanPipelineCacheTestAccess::TrackMetadata(Device);
						auto Driver = Device.GetPipelineCacheStatistics();
						EXPECT_EQ(Driver.PersistentLoads, Cycle);
						EXPECT_EQ(Driver.PersistentRejects, 0u);
						if (Cycle)
						{
							EXPECT_GT(Driver.PersistentBytes, 0u);
							EXPECT_FALSE(PipelineStateCache::GetPrecacheStatus(Previous));
							EXPECT_FALSE(PipelineStateCache::ReleasePrecachedPSO(Previous));
						}
						ExercisePipelineLifetime(Device, Graphics, Compute, Previous);
					});
				}
				EXPECT_EQ(Cache.GetUsedBytes(), 0u);
				EXPECT_EQ(Native.GetUsedBytes(), 0u);
			}
		});
	}

	TEST_F(FVulkanPipelineCacheTests, ComputeIndexReusesEveryLiveObjectAcrossMapGrowthAndFrameCleanup)
	{
		WithPipelineInitializers([](FVulkanDevice& Device, auto, auto Compute) {
			Compute.PipelineLayout.BindingLayouts.emplace_back().BindingLayouts.emplace_back(
				EShaderStageFlags::Compute, 0, ERHIBindingType::UniformBuffer);
			auto Create = [&](uint32 Slot) {
				Compute.PipelineLayout.BindingLayouts.front().BindingLayouts.front().Slot = Slot;
				return GDynamicRHI->RHICreateComputePipelineState("live", Compute);
			};
			// Cross the former 256-layout ceiling and force map growth.
			std::array<FComputePipelineStateRHIRef, 257> Owners;
			for (uint32 Index = 0; Index < Owners.size(); ++Index)
			{
				Owners[Index] = Create(Index);
				ASSERT_TRUE(Owners[Index]);
			}
			AdvancePipelineFrame();
			for (uint32 Index = 0; Index < Owners.size(); ++Index)
				EXPECT_EQ(Create(Index), Owners[Index]);
			const auto Stats = Device.GetPipelineCacheStatistics().ComputePipelines;
			EXPECT_EQ(Stats.Capacity, 0u);
			EXPECT_EQ(Stats.Evictions, 0u);
			EXPECT_EQ(Stats.Occupancy, Owners.size());
			EXPECT_EQ(Stats.NativeCreations, Owners.size());
			const auto FirstLayout = static_cast<FVulkanComputePipelineState&>(*Owners.front()).GetPipelineLayout();
			Owners = {};
			FRHICommandListImmediate::Get().ImmediateFlush(EImmediateFlushType::FlushRHIThreadFlushResources);
			EXPECT_EQ(Device.GetPipelineCacheStatistics().ComputePipelines.Occupancy, 0u);
			auto Recreated = Create(0);
			ASSERT_TRUE(Recreated);
			EXPECT_EQ(static_cast<FVulkanComputePipelineState&>(*Recreated).GetPipelineLayout(), FirstLayout);
			const auto Layouts = Device.GetPipelineCacheStatistics().StructuralLayouts;
			EXPECT_EQ(Layouts.Occupancy, Owners.size());
			EXPECT_EQ(Layouts.NativeCreations, Owners.size());
			EXPECT_EQ(Layouts.Hits, 1u);
			EXPECT_EQ(Layouts.Evictions, 0u);
		});
	}

	TEST_F(FVulkanPipelineCacheTests, ConcurrentComputeMissPublishesOneLiveObject)
	{
		WithPipelineInitializers([](FVulkanDevice& Device, auto, auto Compute) {
			auto Pinned = GDynamicRHI->RHICreateComputePipelineState("Pinned", Compute);
			ASSERT_TRUE(Pinned);
			Compute.PipelineLayout.PushConstantRanges = {{EShaderStageFlags::Compute, 0, 4}};
			auto Key = BuildComputePipelineStateKey(Compute, GDynamicRHI->RHIGetCapabilities());
			ASSERT_TRUE(Key);
			std::promise<void> Start;
			auto Gate = Start.get_future().share();
			auto Request = [&] {
				Gate.wait();
				return Device.GetPipelineStateCache().GetOrCreateComputePipelineState(Compute, *Key, "Concurrent");
			};
			std::array<std::future<TRefCountPtr<FVulkanComputePipelineState>>, 8> Producers;
			for (auto& Producer : Producers) Producer = std::async(std::launch::async, Request);
			Start.set_value();
			const auto First = Producers.front().get();
			ASSERT_TRUE(First);
			for (size_t Index = 1; Index < Producers.size(); ++Index) EXPECT_EQ(Producers[Index].get(), First);
			const auto Stats = Device.GetPipelineCacheStatistics().ComputePipelines;
			EXPECT_EQ(Stats.NativeCreations, 2u);
			EXPECT_EQ(Stats.Evictions, 0u);
			EXPECT_EQ(Stats.Hits, Producers.size() - 1);
			EXPECT_EQ(Stats.Occupancy, 2u);
		});
	}

	TEST_F(FVulkanPipelineCacheTests, GraphicsEvictionDoesNotDisplaceGraphicsOrComputeLayouts)
	{
		WithPipelineInitializers([](FVulkanDevice& InDevice, auto Graphics, auto Compute) {
			auto* Device = &InDevice;
			for (bool bCompute : {false, true})
			{
				SCOPED_TRACE(bCompute);
				{
					auto Access = Device->AccessPipelineCacheStatistics();
					Access.Get().GraphicsPipelines.Capacity = 2;
				}
				const auto Create = [&](uint32 Variant) -> TRefCountPtr<FRHIResource> {
					auto G = Graphics;
					auto C = Compute;
					auto& Layout = bCompute ? C.PipelineLayout : G.PipelineLayout;
					Layout.BindingLayouts.emplace_back().BindingLayouts.emplace_back(
						bCompute ? EShaderStageFlags::Compute : EShaderStageFlags::Vertex,
						Variant, ERHIBindingType::UniformBuffer);
					TRefCountPtr<FRHIResource> Result;
					if (bCompute)
					{
						auto Key = BuildComputePipelineStateKey(C, GDynamicRHI->RHIGetCapabilities());
						if (!Key)
							throw std::runtime_error(std::string(ToString(Key.error())));
						Result = Device->GetPipelineStateCache().GetOrCreateComputePipelineState(C, *Key, "BackgroundCompute");
					}
					else
					{
						auto Key = BuildGraphicsPipelineStateKey(G, GDynamicRHI->RHIGetCapabilities());
						if (!Key)
							throw std::runtime_error(std::string(ToString(Key.error())));
						Result = Device->GetPipelineStateCache().GetOrCreateGraphicsPipelineState(G, *Key, "BackgroundGraphics");
					}
					return Result;
				};
				// PublicAsyncPipelinesShareCreationAndRetainOwnedInputs covers the
				// public creator's concurrency. Exercise cache admission serially here.
				auto Warm = Create(0);
				ASSERT_TRUE(Warm);
				auto Cold = Create(1);
				ASSERT_TRUE(Cold);
				EXPECT_EQ(Create(1), Cold);
				auto Hit = Create(0);
				auto& Commands = GCommandListExecutor.GetImmediateCommandList();
				EXPECT_EQ(Hit, Warm);

				auto Replacement = Create(2);
				EXPECT_TRUE(Replacement);
				EXPECT_EQ(Create(0), Warm);
				EXPECT_TRUE(Cold);
				const auto Stats = Device->GetPipelineCacheStatistics();
				const auto& Cache = bCompute ? Stats.ComputePipelines : Stats.GraphicsPipelines;
				EXPECT_EQ(Cache.Occupancy, bCompute ? 3u : 2u);
				EXPECT_EQ(Stats.StructuralLayouts.Occupancy, bCompute ? 6u : 3u);
				EXPECT_EQ(Stats.StructuralLayouts.Evictions, 0u);
				EXPECT_EQ(Stats.StructuralLayouts.FailedCandidates, 0u);
				EXPECT_EQ(Cache.NativeCreations, 3u);
				EXPECT_EQ(Cache.Misses, 3u);
				EXPECT_EQ(Cache.Hits, 3u);
				EXPECT_EQ(Cache.FailedCandidates, 0u);
				EXPECT_EQ(Cache.Evictions, bCompute ? 0u : 1u);
				Warm = nullptr;
				Hit = nullptr;
				Replacement = nullptr;
				Cold = nullptr;
				Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThreadFlushResources);
			}
		});
	}
	TEST_F(FVulkanPipelineCacheTests, MetadataAccountingDoesNotRejectOptionalOrSynchronousCreation)
	{
		GGameThreadId = FPlatformLTS::GetCurrentThreadId();
		GIsGameThreadIdInitialized = true;
		FShaderCompileOptions Options(VulkanShaderTarget);
		Options.EntryPoints = {"ComputeMain"};
		Options.Frequencies = {EShaderFrequency::Compute};
		FSlangShaderCompiler Compiler;
		const auto Compiled = Compiler.Compile((std::filesystem::path(DURIN_TEST_DATA_DIR) / "CreationQualification.slang").string(), Options);
		ASSERT_TRUE(Compiled) << FormatShaderCompilerErrors(Compiled.Errors);
		::Durin::Testing::RunOnRHIRenderingThreadForTests([&] {
			const auto& Input = Compiled.CompiledShaders.front();
			auto Desc = FRHIShaderCreateDesc::Create(Input.DebugName.c_str(), Input.Frequency, Input.Code, Input.CodeHash);
			Desc.SetEntryPoint(Input.BinaryEntryPoint.c_str());
			auto Shader = GDynamicRHI->RHICreateShader(Desc);
			FComputePipelineStateInitializer Initializer;
			Initializer.ComputeShader = Shader;
			auto* Device = GetVulkanDeviceForTest(FVulkanDynamicRHI::Get());
			auto AccountedMetadata = Device->ReserveCacheMetadata(64ull * 1024 * 1024);
			auto Optional = PipelineStateCache::PrecacheComputePipelineState(Initializer, "optional");
			ASSERT_TRUE(Optional);
			EXPECT_EQ(Optional.Wait(), ERHIPipelineState::Ready);
			GDynamicRHI->RHIGetPipelineStateCache()->Shutdown();
			auto Required = GDynamicRHI->RHICreateComputePipelineState("required", Initializer);
			ASSERT_TRUE(Required);
			EXPECT_EQ(GDynamicRHI->RHIGetPipelineCacheStatistics().ComputePipelines.NativeCreations, 2u);
		});
	}
}
