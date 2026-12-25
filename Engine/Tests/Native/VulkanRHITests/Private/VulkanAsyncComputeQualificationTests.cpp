#include "NativeDerivedDataCacheEnvironment.h"
#include "NativeTestEnvironments.h"
#include "NativeAuthoredShaderEnvironment.h"
#include "NativeTestEnvironmentVariable.h"
#include "NativeRHIEnvironment.h"
#include "Backend/RHIValidation.h"
#include "NativeRHIExecutionTestSupport.h"
#include "CoreMinimal.h"
#include "RHITransition.h"
#include "DynamicRHI.h"
#include "RHICommandList.h"
#include "Shader/IShaderBuildModule.h"
#include "Shader/ShaderCompilingManager.h"
#include "Shader/Shader.h"
#include "RDG/RDG.h"
#include "../../RDGTestAccess.h"
#include "VulkanDeviceTestSupport.h"
#include "VulkanDynamicRHI.h"
#include "VulkanSubmissionProbe.h"
#include "VulkanGPUTiming.h"
#include "VulkanSharedReadParameters.h"
#include "VulkanValidationTestConfig.h"
#include <gtest/gtest.h>
#include <cstdio>

namespace Durin::Testing
{
	static TTestEnvironments<FDerivedDataCacheEnvironment, FAuthoredShaderEnvironment> Environments;
}

namespace Durin::VulkanRHI
{
	namespace
	{
		constexpr uint32 Warmup = 30, Samples = 120, Runs = 3;
		constexpr FRHITextureSubresourceRange Whole{ERHITextureAspect::Color, 0, 1, 0, 1};
		constexpr auto Format = EPixelFormat::RGBA8_UNORM;

		struct FVariant
		{
			const char* Name;
			const char* Policy;
			bool bAsync;
			bool bOrdered;
		};

		struct FReaders
		{
			FGraphicsPipelineStateRHIRef Raster;
			FComputePipelineStateRHIRef Compute;
			FShaderRHIRef FragmentShader;
			FShaderRHIRef ComputeShader;
		};

		auto Read(const FGPUTimingQueryRHIRef& Query)
		{
			return static_cast<FVulkanGPUTimingQuery*>(Query.GetReference())->GetDeviceInterval();
		}

		struct FFrame
		{
			uint32 Size;
			FTextureRHIRef Input, Color, Storage;
			FGPUTimingQueryRHIRef Start, Raster, Compute, Finish;

			void Initialize(uint32 Extent)
			{
				Size = Extent;
				auto Make = [&](const char* Name, ETextureCreateFlags Flags) {
					return GDynamicRHI->RHICreateTexture(FRHICommandListImmediate::Get(),
						FRHITextureCreateDesc::Create2D(Name, Size, Size, Format)
						.SetFlags(Flags | ETextureCreateFlags::ShaderResource | ETextureCreateFlags::CPUReadback));
				};
				Input = Make("Shared", ETextureCreateFlags::RenderTargetable);
				Color = Make("Raster", ETextureCreateFlags::RenderTargetable);
				Storage = Make("Compute", ETextureCreateFlags::Storage);
				ASSERT_TRUE(Input && Color && Storage);
				for (auto* Query : {&Start, &Raster, &Compute, &Finish})
				{
					*Query = GDynamicRHI->RHICreateGPUTimingQuery();
					ASSERT_TRUE(*Query);
				}
			}

			void Record(const FReaders& Readers, const FVariant& Variant, FVulkanSubmissionProbe& Probe, bool bInspect)
			{
				auto& Commands = FRHICommandListImmediate::Get();
				FRDGBuilder Graph;
				Graph.Configure({.bEnableAsyncCompute = Variant.bAsync});
				if (bInspect) Graph.BeginCapture();
				auto Import = [&](const FTextureRHIRef& Texture, const char* Name) {
					return Graph.RegisterExternalTexture(Texture, Name, ERHIAccess::Discard, ERHIAccess::TransferRead);
				};
				const auto Source = Import(Input, "Input");
				const auto View = Graph.CreateSRV(Source, Whole);
				auto Clear = Graph.AllocParameters<FRenderTargetBindingSlots>();
				Clear->Output[0] = {Source, Whole, ERHIRenderTargetLoadAction::Clear};
				FRDGRasterPassOptions Options;
				Options.ColorClearValues[0] = FClearValueBinding(1.f, 0.f, 0.f, 1.f);
				Graph.AddRasterPass("Produce", Clear, [](FRHICommandListImmediate&) {}, Options);

				const auto Sample = [](FRDGTextureSRVRef SRV) {
					return FRHIShaderParameterResource{.Resource = SRV->GetRHI(), .SetIndex = 0,
						.BindingIndex = 0, .Type = ERHIBindingType::Texture};
				};
				auto CS = Graph.AllocParameters<FSharedComputeParameters>();
				CS->Input = View;
				CS->Output = Graph.CreateUAV(Import(Storage, "Storage"), Whole);
				const auto Dispatch = Graph.AddPass("Compute", ERDGPassType::Compute, CS,
					[&](FRHICommandListImmediate& List, const FSharedComputeParameters& P) {
						List.BeginGPUTimingQuery(Compute);
						List.SetComputePipelineState(*Readers.Compute);
						List.SetShaderParameters(Readers.ComputeShader, std::array{Sample(P.Input), FRHIShaderParameterResource{
							.Resource = P.Output->GetRHI(), .SetIndex = 0, .BindingIndex = 1, .Type = ERHIBindingType::StorageImage}});
						List.Dispatch(Size / 8, Size / 8, 1);
						List.EndGPUTimingQuery(Compute);
					});
				Graph.SetPassAsyncComputeEligible(Dispatch);
				auto PS = Graph.AllocParameters<FSharedRasterParameters>();
				PS->Input = View;
				PS->RenderTargets[0] = {Import(Color, "Color"), Whole, ERHIRenderTargetLoadAction::Clear};
				const auto Draw = Graph.AddRasterPass("Raster", PS,
					[&](FRHICommandListImmediate& List, const FSharedRasterParameters& P) {
						const auto Info = FRDGBuilder::GetRenderPassInfo(List);
						// The Vulkan query reset must be outside the native render pass.
						List.BeginGPUTimingQuery(Raster);
						List.BeginRenderPass(Info->Info, Info->Name);
						List.SetGraphicsPipelineState(*Readers.Raster);
						List.SetViewport(0, 0, 0, Size, Size, 1);
						List.SetShaderParameters(Readers.FragmentShader, std::array{Sample(P.Input)});
						List.Draw({.VertexCount = 3});
						List.EndRenderPass();
						List.EndGPUTimingQuery(Raster);
					}, {.bManualRenderPass = true});
				if (Variant.bOrdered) Graph.AddPassDependency(Dispatch, Draw);

				Commands.EnqueueLambda([&Probe] { Probe.Reset(); });
				Commands.GetExecutor().SubmitBeginFrame();
				// A query cannot remain open across RDG submission boundaries.
				Commands.BeginGPUTimingQuery(Start);
				Commands.EndGPUTimingQuery(Start);
				Graph.Execute(Commands);
				Commands.BeginGPUTimingQuery(Finish);
				Commands.EndGPUTimingQuery(Finish);
				Commands.GetExecutor().SubmitEndFrame();
				Commands.BlockUntilGPUIdle();
				Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
				if (bInspect)
				{
					const auto Capture = Graph.Capture();
					const auto& Batches = Capture.ExecutionPlan.Batches;
					const bool Shared = GDynamicRHI->RHIGetQueueCapabilities().SupportsSharedResourceReads() && Variant.bAsync;
					ASSERT_EQ(Graph.GetPasses().size(), 3u);
					const auto FindBatch = [&](uint32 Pass) {
						return std::ranges::find_if(Batches, [Pass](const auto& Batch) {
							return Batch.FirstPass <= Pass && Pass < Batch.FirstPass + Batch.NumPasses;
						});
					};
					const auto ComputeBatch = FindBatch(1), RasterBatch = FindBatch(2);
					ASSERT_NE(ComputeBatch, Batches.end());
					ASSERT_NE(RasterBatch, Batches.end());
					std::vector<bool> Reached(Batches.size());
					for (const auto& Batch : Batches)
						Reached[Batch.Id.Index] = Batch.Id == ComputeBatch->Id || std::ranges::any_of(Batch.Predecessors,
							[&](auto Id) { return bool(Reached[Id.Index]); });
					const bool Ordered = Reached[RasterBatch->Id.Index];
					EXPECT_EQ(Ordered, Variant.bOrdered || !Shared);
					const auto Signals = FRDGBuilderTestAccessor::GetSubmissionSyncPoints(Graph);
					ASSERT_EQ(Signals.size(), Batches.size());
					const auto C = Read(Compute), G = Read(Raster);
					if (Read(Start))
					{
						ASSERT_TRUE(C && G);
						Probe.Inspect(Variant.Name, Signals, ComputeBatch->Id.Index, RasterBatch->Id.Index,
							Variant.bAsync, Ordered, C->EndSubmissionValue, G->EndSubmissionValue);
					}
					const auto Forks = std::ranges::count_if(Capture.Transitions,
						[](const auto& Event) { return Event.DstPipelines == ERHIPipeline::All; });
					const auto Joins = std::ranges::count_if(Capture.Transitions,
						[](const auto& Event) { return Event.SrcPipelines == ERHIPipeline::All; });
					EXPECT_EQ(Forks, Shared ? 1 : 0);
					EXPECT_EQ(Joins, Forks);
					std::printf("[AsyncRDG.Plan] policy=%s ordered=%d size=%u batches=%zu transitions=%zu forks=%lld joins=%lld\n",
						Variant.Name, Ordered, Size, Batches.size(), Capture.Transitions.size(),
						static_cast<long long>(Forks), static_cast<long long>(Joins));
				}
			}

			void CheckPixels()
			{
				auto& Commands = FRHICommandListImmediate::Get();
				FByteBuffer Graphics, Async;
				ASSERT_TRUE(Commands.ReadTexture2D(Color, 0, 0, Graphics));
				ASSERT_TRUE(Commands.ReadTexture2D(Storage, 0, 0, Async));
				ASSERT_EQ(Graphics.size(), Size * Size * 4u);
				ASSERT_TRUE(Graphics == Async);
				for (uint32 I : {0u, Size * Size / 2, Size * Size - 1})
				{
					uint32 Value = 1 + I % Size + 4096 * (I / Size);
					for (uint32 Step = 0; Step < 1024; ++Step)
						Value = (Value ^ (Value >> 13)) * 1664525u + 1013904223u;
					EXPECT_EQ(Graphics[I * 4], std::byte(Value & 255));
					EXPECT_EQ(Graphics[I * 4 + 2], std::byte(Value >> 24));
				}
			}
		};

		// The frame bounds both readers. Reject ambiguous wraps and out-of-frame points.
		struct FTimeline
		{
			uint64 Frame, RasterBegin, RasterEnd, ComputeBegin, ComputeEnd;
			FSubmissionSample CPU{};

			auto Overlap() const -> uint64
			{
				const auto Begin = std::max(RasterBegin, ComputeBegin);
				const auto End = std::min(RasterEnd, ComputeEnd);
				return End > Begin ? End - Begin : 0;
			}
		};

		auto Resolve(const FVulkanDeviceInterval& Start, const FVulkanDeviceInterval& Raster,
			const FVulkanDeviceInterval& Compute, const FVulkanDeviceInterval& Finish) -> std::optional<FTimeline>
		{
			const uint32 Bits = std::min({Start.ValidBits, Raster.ValidBits, Compute.ValidBits, Finish.ValidBits});
			if (!Bits || Bits > 64 || Finish.Queue != Start.Queue || Raster.Queue != Start.Queue) return {};
			const uint64 Half = uint64{1} << (Bits - 1);
			const uint64 Mask = Half + (Half - 1);
			if (((Finish.End - Start.Begin) & Mask) >= Half) return {};
			bool Invalid = false;
			const auto Offset = [&](uint64 Tick) {
				bool Overflow = false;
				const auto Ns = ConvertVulkanTimestampDuration(Start.Begin, Tick, Bits, Start.NanosecondsPerTick, Overflow);
				Invalid |= Overflow;
				return Ns;
			};
			FTimeline T{Offset(Finish.End), Offset(Raster.Begin), Offset(Raster.End),
				Offset(Compute.Begin), Offset(Compute.End)};
			if (Invalid || !T.Frame || T.RasterBegin > T.RasterEnd || T.ComputeBegin > T.ComputeEnd
				|| T.RasterEnd > T.Frame || T.ComputeEnd > T.Frame) return {};
			return T;
		}

		void Report(const char* Policy, uint32 Size, uint32 Run, size_t PhysicalQueues, const std::vector<FTimeline>& Frames)
		{
			const auto Key = std::format("s{}_r{}", Size, Run);
			std::string Raw;
			for (const auto& T : Frames)
				Raw += std::format(" {},{},{},{},{}", T.Frame, T.RasterBegin, T.RasterEnd, T.ComputeBegin, T.ComputeEnd);
			std::printf("[AsyncRDG.Raw] policy=%s %s ns%s\n", Policy, Key.c_str(), Raw.c_str());
			Raw.clear();
			for (const auto& T : Frames)
			{
				const auto& S = T.CPU;
				Raw += std::format(" {},{},{},{},{},{},{},{},{},{},{},{}", S.Calls, S.Payloads, S.Waits, S.Covered,
					S.SubmitNs, S.FirstNs, S.ComputeNs, S.ReturnNs, S.BetweenNs, S.IdleNs, S.PublicationNs, S.NativeWaitNs);
			}
			std::printf("[AsyncRDG.Host] policy=%s %s%s\n", Policy, Key.c_str(), Raw.c_str());
			Raw.clear();
			for (const auto& T : Frames)
				Raw += std::format(" {},{},{}", T.CPU.Schedules, T.CPU.ScheduledPayloads, T.CPU.ScheduleNs);
			std::printf("[AsyncRDG.Schedule] policy=%s %s%s\n", Policy, Key.c_str(), Raw.c_str());
			Raw.clear();
			for (const auto& T : Frames)
				Raw += std::format(" {},{},{}", T.CPU.WorkerCalls, T.CPU.LaunchNs, T.CPU.AcceptanceNs);
			std::printf("[AsyncRDG.Dispatch] policy=%s %s%s\n", Policy, Key.c_str(), Raw.c_str());
			Raw.clear();
			for (const auto& T : Frames)
				Raw += std::format(" {},{},{},{}", T.CPU.Requests, T.CPU.PeakDepth, T.CPU.WorkerPlans, T.CPU.InboxNs);
			std::printf("[AsyncRDG.Inbox] policy=%s %s%s\n", Policy, Key.c_str(), Raw.c_str());
			const auto Metric = [&](const char* Name, auto Read) {
				std::vector<uint64> Values;
				for (const auto& T : Frames) Values.push_back(Read(T));
				std::ranges::sort(Values);
				const auto Median = Values[(Values.size() - 1) / 2];
				const auto P95 = Values[(Values.size() * 95 - 1) / 100];
				std::printf("[AsyncRDG] policy=%s %s %s median_ns=%llu p95_ns=%llu\n", Policy, Key.c_str(), Name,
					static_cast<unsigned long long>(Median), static_cast<unsigned long long>(P95));
				testing::Test::RecordProperty(Key + "_" + Name + "_median_ns", std::to_string(Median));
				testing::Test::RecordProperty(Key + "_" + Name + "_p95_ns", std::to_string(P95));
			};
			const auto& First = Frames.front().CPU;
			std::printf("[AsyncRDG.Counts] policy=%s %s calls=%llu payloads=%llu waits=%llu covered=%llu\n",
				Policy, Key.c_str(), static_cast<unsigned long long>(First.Calls), static_cast<unsigned long long>(First.Payloads),
				static_cast<unsigned long long>(First.Waits), static_cast<unsigned long long>(First.Covered));
			const auto CountMetric = [&](const char* Name, auto Member) {
				EXPECT_TRUE(std::ranges::all_of(Frames, [&](const auto& T) { return T.CPU.*Member == First.*Member; }));
				testing::Test::RecordProperty(Key + "_" + Name + "_count", std::to_string(First.*Member));
			};
			EXPECT_GT(First.Schedules, 0u);
			// EndFrame adds one preordered request with one retirement marker
			// per physical queue. Only graph work goes through the planner.
			EXPECT_EQ(First.Payloads, First.ScheduledPayloads + PhysicalQueues);
			EXPECT_EQ(First.WorkerPlans, First.WorkerCalls ? First.Schedules : 0u);
			EXPECT_EQ(First.Requests, First.WorkerPlans + (First.WorkerCalls ? 1u : 0u));
			CountMetric("worker_plans", &FSubmissionSample::WorkerPlans);
			CountMetric("requests", &FSubmissionSample::Requests);
			Metric("inbox", [](const auto& T) { return T.CPU.InboxNs; });
			CountMetric("worker_calls", &FSubmissionSample::WorkerCalls);
			Metric("launch", [](const auto& T) { return T.CPU.LaunchNs; });
			Metric("acceptance", [](const auto& T) { return T.CPU.AcceptanceNs; });
			CountMetric("schedule", &FSubmissionSample::Schedules);
			CountMetric("scheduled_payload", &FSubmissionSample::ScheduledPayloads);
			Metric("schedule", [](const auto& T) { return T.CPU.ScheduleNs; });
			CountMetric("submit", &FSubmissionSample::Calls);
			CountMetric("payload", &FSubmissionSample::Payloads);
			CountMetric("wait", &FSubmissionSample::Waits);
			CountMetric("covered", &FSubmissionSample::Covered);
			Metric("first", [](const auto& T) { return T.CPU.FirstNs; });
			Metric("compute_submit", [](const auto& T) { return T.CPU.ComputeNs; });
			Metric("return", [](const auto& T) { return T.CPU.ReturnNs; });
			Metric("submit", [](const auto& T) { return T.CPU.SubmitNs; });
			Metric("between", [](const auto& T) { return T.CPU.BetweenNs; });
			Metric("idle", [](const auto& T) { return T.CPU.IdleNs; });
			Metric("publication", [](const auto& T) { return T.CPU.PublicationNs; });
			Metric("native_wait", [](const auto& T) { return T.CPU.NativeWaitNs; });
			Metric("frame", [](const auto& T) { return T.Frame; });
			Metric("raster", [](const auto& T) { return T.RasterEnd - T.RasterBegin; });
			Metric("compute", [](const auto& T) { return T.ComputeEnd - T.ComputeBegin; });
			Metric("overlap", [](const auto& T) { return T.Overlap(); });
			Metric("gap", [](const auto& T) {
				const auto Begin = std::max(T.RasterBegin, T.ComputeBegin);
				const auto End = std::min(T.RasterEnd, T.ComputeEnd);
				return Begin > End ? Begin - End : 0;
			});
			const auto Count = std::ranges::count_if(Frames, [](const auto& T) { return T.Overlap() > 0; });
			testing::Test::RecordProperty(Key + "_overlap_count", std::to_string(Count));
			std::printf("[AsyncRDG] policy=%s %s overlap_count=%lld\n", Policy, Key.c_str(), static_cast<long long>(Count));
			Metric("outside", [](const auto& T) {
				const auto Union = (T.RasterEnd - T.RasterBegin - T.Overlap()) + (T.ComputeEnd - T.ComputeBegin);
				return T.Frame - Union;
			});
			// Flush buffered samples before device shutdown logs arrive on stderr.
			std::fflush(stdout);
		}

		class FAsyncComputeQualification : public testing::TestWithParam<FVariant> {};
	}

	TEST(FAsyncTimeline, CommonWidthWrapAndIntersection)
	{
		const FVulkanDeviceInterval Start{{0}, 250, 251, 64, 2.0}, Finish{{0}, 270, 271, 64, 2.0};
		const FVulkanDeviceInterval Raster{{0}, 252, 265, 64, 2.0};
		FVulkanDeviceInterval Compute{{1}, 2, 12, 8, 2.0};
		auto T = Resolve(Start, Raster, Compute, Finish);
		ASSERT_TRUE(T);
		EXPECT_EQ(T->Frame, 42u);
		EXPECT_EQ(T->Overlap(), 14u);
		Compute.Begin = 9;
		T = Resolve(Start, Raster, Compute, Finish);
		ASSERT_TRUE(T);
		EXPECT_EQ(T->Overlap(), 0u);
		Compute.End = 16;
		EXPECT_FALSE(Resolve(Start, Raster, Compute, Finish));
		Compute.ValidBits = 5;
		EXPECT_FALSE(Resolve(Start, Raster, Compute, Finish));
	}

	TEST_P(FAsyncComputeQualification, SharedTexture)
	{
		const auto Variant = GetParam();
		Testing::FScopedEnvironmentVariable Queue("DURIN_VULKAN_COMPUTE_QUEUE", Variant.Policy);
		Testing::FScopedEnvironmentVariable Validation("DURIN_RHI_VALIDATION", "off");
		FScopedVulkanValidationTestConfig Config;
		ASSERT_TRUE(Config.Set("off"));
		Testing::FScopedRHIEnvironment Device(ERHIBackend::Vulkan, ERHIExecutionMode::Threaded);
		ASSERT_FALSE(RHIValidation::IsEnabled());
		const auto& Queues = GDynamicRHI->RHIGetQueueCapabilities();
		if (Variant.bAsync && !Queues.HasIndependentComputeQueue()) GTEST_SKIP() << "No independent compute queue";
		ASSERT_EQ(Queues.HasIndependentComputeQueue(), Variant.bAsync);
		ASSERT_EQ(Queues.SupportsSharedResourceReads(), std::string_view(Variant.Policy) == "same-family");
		if (!GDynamicRHI->RHIGetCapabilities()->bSupportsGPUTimestamps ||
			!std::ranges::all_of(Queues.Queues, [](const auto& Q) { return Q.bTimestamps; }))
			GTEST_SKIP() << "Queue timestamps unavailable";
		RecordProperty("authority", "diagnostic");
		RecordProperty("warmup_count", Warmup);
		RecordProperty("sample_count", Samples);
		RecordProperty("run_count", Runs);
		std::printf("[AsyncRDG] policy=%s warmup=%u samples=%u runs=%u authority=diagnostic sync2=%d split=%d\n",
			Variant.Name, Warmup, Samples, Runs, GDynamicRHI->RHIGetCapabilities()->bSupportsSynchronization2,
			Queues.bSplitBarriers);
		for (const auto& Info : Queues.Queues)
			std::printf("[AsyncRDG.Queue] id=%u family=%u\n", Info.Id.Index, Info.OwnershipDomain);

		FShaderCompileOptions GraphicsOptions(VulkanShaderTarget);
		GraphicsOptions.EntryPoints = {"VertexMain", "FragmentMain"};
		GraphicsOptions.Frequencies = {EShaderFrequency::Vertex, EShaderFrequency::Fragment};
		FShaderCompileOptions ComputeOptions(VulkanShaderTarget);
		ComputeOptions.EntryPoints = {"ComputeMain"};
		ComputeOptions.Frequencies = {EShaderFrequency::Compute};
		const auto Compile = [](const auto& Options) {
			return FShaderCompilingManager::Get().CompileMountedSync("/Engine/Qualification/AsyncReaders", Options);
		};
		const auto Graphics = Compile(GraphicsOptions);
		const auto Compute = Compile(ComputeOptions);
		ASSERT_TRUE(Graphics) << FormatShaderCompilerErrors(Graphics.Errors);
		ASSERT_TRUE(Compute) << FormatShaderCompilerErrors(Compute.Errors);
		ASSERT_EQ(Graphics.CompiledShaders.size(), 2u);
		ASSERT_EQ(Compute.CompiledShaders.size(), 1u);
		Testing::RunOnRHIRenderingThreadForTests([&] {
			auto Vertex = GDynamicRHI->RHICreateShader(MakeShaderCreateDesc(Graphics.CompiledShaders[0]));
			auto Fragment = GDynamicRHI->RHICreateShader(MakeShaderCreateDesc(Graphics.CompiledShaders[1]));
			auto Shader = GDynamicRHI->RHICreateShader(MakeShaderCreateDesc(Compute.CompiledShaders[0]));
			auto Declaration = GDynamicRHI->RHICreateVertexDeclaration({});
			ASSERT_TRUE(Vertex && Fragment && Shader && Declaration);
			FGraphicsPipelineStateInitializer Raster;
			Raster.BoundShaders = {Vertex, Fragment};
			Raster.VertexDeclaration = Declaration;
			ASSERT_TRUE(BuildPipelineLayoutFromShaders(Graphics.CompiledShaders, Raster.PipelineLayout));
			Raster.RenderTargetLayout.NumColorRenderTargets = 1;
			auto& Color = Raster.RenderTargetLayout.ColorAttachments[0].RenderTarget;
			Color.Format = Format;
			Color.LoadAction = ERHIRenderTargetLoadAction::Clear;
			Color.StoreAction = ERHIRenderTargetStoreAction::Store;
			FComputePipelineStateInitializer Dispatch;
			Dispatch.ComputeShader = Shader;
			ASSERT_TRUE(BuildPipelineLayoutFromShaders(Compute.CompiledShaders, Dispatch.PipelineLayout));
			const FReaders Readers{GDynamicRHI->RHICreateGraphicsPipelineState("AsyncRaster", Raster),
				GDynamicRHI->RHICreateComputePipelineState("AsyncCompute", Dispatch), Fragment, Shader};
			ASSERT_TRUE(Readers.Raster && Readers.Compute);
			auto* Native = GetVulkanDeviceForTest(FVulkanDynamicRHI::Get());
			ASSERT_TRUE(Native);
			RecordProperty("minimal_submits", Native->UseMinimalSubmits() ? "on" : "off");
			RecordProperty("submission_thread", Native->GetSubmissionCoordinator().UsesSubmissionThread() ? "on" : "off");
			RecordProperty("batch_transitions", Native->BatchTransitions() ? "on" : "off");
			std::printf("[AsyncRDG.Policy] policy=%s minimal=%d batch_transitions=%d worker=%d\n", Variant.Name,
				Native->UseMinimalSubmits(), Native->BatchTransitions(), Native->GetSubmissionCoordinator().UsesSubmissionThread());
			FVulkanSubmissionProbe Probe(*Native);
			for (uint32 Size : {8u, 1024u, 2048u})
			{
				FFrame Frame;
				ASSERT_NO_FATAL_FAILURE(Frame.Initialize(Size));
				ASSERT_NO_FATAL_FAILURE(Frame.Record(Readers, Variant, Probe, true));
				ASSERT_NO_FATAL_FAILURE(Frame.CheckPixels());
				ASSERT_EQ(Frame.Start->GetResult().State, ERHIGPUTimingResultState::Ready);
				if (!Read(Frame.Start)) GTEST_SKIP() << "No calibrated device timeline";
				for (uint32 Run = 1; Run <= Runs; ++Run)
				{
					std::vector<FTimeline> Frames;
					Frames.reserve(Samples);
					for (uint32 I = 0; I < Warmup + Samples; ++I)
					{
						Frame.Record(Readers, Variant, Probe, false);
						const auto Start = Read(Frame.Start), Finish = Read(Frame.Finish);
						const auto Draw = Read(Frame.Raster), DispatchTime = Read(Frame.Compute);
						ASSERT_TRUE(Start && Finish && Draw && DispatchTime);
						ASSERT_EQ(Start->Queue, Queues.Graphics);
						ASSERT_EQ(DispatchTime->Queue, Queues.Compute);
						auto Timeline = Resolve(*Start, *Draw, *DispatchTime, *Finish);
						ASSERT_TRUE(Timeline);
						Timeline->CPU = Probe.Snapshot();
						if (I >= Warmup) Frames.push_back(*Timeline);
					}
					Report(Variant.Name, Size, Run, Native->GetPhysicalQueues().size(), Frames);
					ASSERT_NO_FATAL_FAILURE(Frame.CheckPixels());
				}
			}
		});
	}

	INSTANTIATE_TEST_SUITE_P(Topology, FAsyncComputeQualification, testing::Values(
		FVariant{"Serial", "disabled", false, false},
		FVariant{"Ordered", "same-family", true, true},
		FVariant{"Shared", "same-family", true, false},
		FVariant{"Dedicated", "dedicated", true, false}),
		[](const auto& Info) { return Info.param.Name; });
}
