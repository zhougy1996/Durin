#include "NativeRHIEnvironment.h"
#include "NativeTaskEnvironment.h"
#include "PipelineStateCache.h"
#include "RHITransition.h"
#include "Tasks/TaskScheduler.h"
#include "VulkanDeviceTestSupport.h"
#include <gtest/gtest.h>
#include <barrier>
#include "CoreGlobals.h"
#include "HAL/PlatformLTS.h"

#include "PCH.VulkanRHI.h"
#include "NativeTestSupport.h"
#include "Misc/FileHelper.h"
#include "RHIGlobals.h"
#include "RHICommandList.h"
#include "SlangShaderCompiler.h"
#include "VulkanCreationQualificationSupport.h"
#include "VulkanDynamicRHI.h"
#include "VulkanDevice.h"
#include "VulkanDiagnostics.h"
#include "VulkanQueue.h"
#include "VulkanSubmission.h"
#include "VulkanSubmissionTestSupport.h"
#include "Shader/Shader.h"

namespace Durin::VulkanRHI
{
	// One headless RHI lifetime, including all measured rounds and test cases.
	class FVulkanCreationQualificationTests : public testing::Test
	{
	protected:
		static void SetUpTestSuite()
		{
			const char* Mode = std::getenv("DURIN_BINDING_VALIDATION");
			ASSERT_TRUE(Validation.emplace().Set(Mode ? Mode : (DURIN_BUILD_DEBUG ? "on" : "off")));
			ASSERT_TRUE(PrepareCreationQualificationValidationLayer());
			ASSERT_TRUE(ConfigureCreationQualificationAffinity());
			ASSERT_TRUE(ConfigureCreationQualificationHighQos());
			Session.emplace();
		}

		static void TearDownTestSuite()
		{
			Session.reset();
			Validation.reset();
		}

		struct FScenario
		{
			std::string_view Name;
			uint32 Count;
			uint32 Keys;
			bool Concurrent = false;
			bool Warm = false;

			void Run(auto&& Request) const
			{
				if (!Concurrent)
				{
					for (uint32 Index = 0; Index < Count; ++Index) Request(Index);
					return;
				}
				std::barrier Start(Count);
				std::vector<std::thread> Producers;
				for (uint32 Index = 0; Index < Count; ++Index)
					Producers.emplace_back([&, Index] {
						Start.arrive_and_wait();
						Request(Index);
					});
				for (auto& Producer : Producers) Producer.join();
			}
		};

		static void RunPipelineRounds(const std::filesystem::path& Output, std::ostream& Hardware, auto&& Measure)
		{
			FShaderCompileOptions Options(VulkanShaderTarget);
			Options.EntryPoints = {"VertexMain", "FragmentMain", "ComputeMain"};
			Options.Frequencies = {EShaderFrequency::Vertex, EShaderFrequency::Fragment, EShaderFrequency::Compute};
			FSlangShaderCompiler Compiler;
			const auto Compiled = Compiler.Compile((std::filesystem::path(DURIN_TEST_DATA_DIR)
				/ "CreationQualification.slang").string(), Options);
			ASSERT_TRUE(Compiled) << FormatShaderCompilerErrors(Compiled.Errors);
			ASSERT_EQ(Compiled.CompiledShaders.size(), 3u);
			WriteCreationHost(Hardware);
			Hardware << GetVulkanDeviceDescriptionForTiming()
				<< "device_lifetime=suite\napplication_cache=fresh keys per round\ndriver_private_cache=uncontrolled\n";
			std::array<FShaderRHIRef, 3> Shaders;
			for (size_t Index = 0; Index < Shaders.size(); ++Index)
			{
				const auto& Shader = Compiled.CompiledShaders[Index];
				ASSERT_TRUE(FFileHelper::SaveArrayToFile(Shader.Code, Output / std::format("Shader{}.spv", Index)));
				Hardware << "shader=" << Shader.DebugName << " bytes=" << Shader.Code.size() << '\n';
				auto Desc = FRHIShaderCreateDesc::Create(Shader.DebugName.c_str(), Shader.Frequency,
					Shader.Code, Shader.CodeHash);
				Desc.SetEntryPoint(Shader.BinaryEntryPoint.c_str());
				Shaders[Index] = GDynamicRHI->RHICreateShader(Desc);
				ASSERT_TRUE(Shaders[Index]);
			}
			const auto Declaration = GDynamicRHI->RHICreateVertexDeclaration({});
			ASSERT_TRUE(Declaration);
			FGraphicsPipelineStateInitializer Graphics;
			Graphics.BoundShaders = {Shaders[0], Shaders[1]};
			Graphics.VertexDeclaration = Declaration;
			Graphics.RenderTargetLayout.NumColorRenderTargets = 1;
			Graphics.RenderTargetLayout.ColorAttachments[0].RenderTarget.Format = EPixelFormat::RGBA8_UNORM;
			FComputePipelineStateInitializer Compute;
			Compute.ComputeShader = Shaders[2];

			ASSERT_NO_FATAL_FAILURE(RunScenarios(Graphics, EShaderStageFlags::Vertex, Measure));
			RunScenarios(Compute, EShaderStageFlags::Compute, Measure);
		}

	private:
		static void RunScenarios(const auto& Base, EShaderStageFlags Stage, auto& Measure)
		{
			constexpr FScenario Scenarios[] = {
				{"cold", 1, 1},
				{"hot", 100, 1, false, true},
				{"duplicate16", 16, 1, true},
				{"distinct16", 16, 16, true},
				{"batch64", 64, 64},
			};
			for (const auto& Scenario : Scenarios)
			for (uint32 Round = 0; Round < 30; ++Round)
			{
				SCOPED_TRACE(std::format("compute={} scenario={} round={}", Stage == EShaderStageFlags::Compute, Scenario.Name, Round));
				const uint32 First = Session->NextKey;
				Session->NextKey += Scenario.Keys;
				// Two unused slots encode a fresh layout without sparse, ever-growing
				// binding numbers. Names and shader bytes do not determine the variant.
				auto Make = [&](uint32 Index) {
					const uint32 Key = First + Index % Scenario.Keys;
					auto Init = Base;
					auto& Bindings = Init.PipelineLayout.BindingLayouts.emplace_back().BindingLayouts;
					Bindings.emplace_back(Stage, Key % 128, ERHIBindingType::Texture);
					Bindings.emplace_back(Stage, 128 + Key / 128, ERHIBindingType::Texture);
					return Init;
				};
				ASSERT_NO_FATAL_FAILURE(Measure(Scenario, Round, Make));
				// Results are out of scope. Allow normal frame cache trimming and
				// close the async replay marker outside the measured interval.
				GCommandListExecutor.SubmitBeginFrame();
				GCommandListExecutor.SubmitEndFrame();
				FRHICommandListImmediate::Get().ImmediateFlush(EImmediateFlushType::FlushRHIThreadFlushResources);
			}
		}

		struct FSession
		{
			Testing::FScopedTaskEnvironment Workers{Testing::FTaskEnvironmentOptions{.Workers = 1}};
			Testing::FScopedRHIEnvironment Device{ERHIBackend::Vulkan, ERHIExecutionMode::Threaded};
			uint32 NextKey = 0;
		};
		inline static std::optional<FScopedVulkanValidationTestConfig> Validation;
		inline static std::optional<FSession> Session;
	};

	TEST_F(FVulkanCreationQualificationTests, InterruptHandoff)
	{
		GCommandListExecutor.ExecuteSynchronousOperation(false, [] {
			auto& Device = *GetVulkanDeviceForTest(FVulkanDynamicRHI::Get());
			auto& Queue = *Device.GetGraphicsQueue();
			constexpr uint32 Count = 1024;
			for (uint32 Run = 0; Run < 8; ++Run)
			{
				Queue.WaitForAll();
				const auto Start = VulkanCreationTimestamp();
				for (uint32 Index = 0; Index < Count; ++Index)
					SubmitTestPayload(Device.GetSubmissionCoordinator(), std::make_unique<FVulkanPayload>(Queue, Queue.CreateSyncPoint()));
				const auto Submitted = VulkanCreationTimestamp();
				Queue.WaitForAll();
				const auto End = VulkanCreationTimestamp();
				std::cout << std::format("Handoff run={} submissions={} submit_ns={} drain_ns={}\n",
					Run, Count, Submitted - Start, End - Submitted);
			}
		});
	}

	TEST_F(FVulkanCreationQualificationTests, BindingUpdateAndSubmission)
	{
		constexpr uint32 DrawCount = 1024;
		const bool Short = std::getenv("DURIN_BINDING_SHORT") != nullptr;
		const uint32 Warmup = Short ? 2 : 30;
		const uint32 Samples = Short ? 8 : 120;
		const uint32 Runs = Short ? 2 : 6; // Three A/A pairs before comparing a candidate.
		FShaderCompileOptions Options(VulkanShaderTarget);
		Options.EntryPoints = {"ComputeMain", "VertexMain", "FragmentMain"};
		Options.Frequencies = {EShaderFrequency::Compute, EShaderFrequency::Vertex, EShaderFrequency::Fragment};
		const auto Compiled = FSlangShaderCompiler().Compile(
			(std::filesystem::path(DURIN_TEST_DATA_DIR) / "DeferredBufferVersions.slang").string(), Options);
		ASSERT_TRUE(Compiled) << FormatShaderCompilerErrors(Compiled.Errors);
		ASSERT_EQ(Compiled.CompiledShaders.size(), 3u);
		auto& Commands = FRHICommandListImmediate::Get();
		const auto OutputRoot = Testing::CreateTestFixtureDirectory("BindingTiming");
		std::ofstream Raw(OutputRoot / "samples.csv");
		std::ofstream Hardware(OutputRoot / "device.txt");
		WriteCreationHost(Hardware);
		Hardware << GetVulkanDeviceDescriptionForTiming();
		Hardware << "draws=" << DrawCount << " warmup=" << Warmup << " samples=" << Samples
			<< " runs=" << Runs << "\nexecution=threaded; cache=warm; pipeline_reset=same PSO\n";
		Raw << "compute,indirect,scenario,run,sample,producer_update_ns,producer_submit_ns,queue_replay_ns,combined_ns,drain_ns\n";
		std::array<FShaderRHIRef, 3> Shaders;
		for (uint32 Index = 0; Index < Shaders.size(); ++Index)
		{
			const auto& Source = Compiled.CompiledShaders[Index];
			auto Desc = FRHIShaderCreateDesc::Create(Source.DebugName.c_str(), Source.Frequency, Source.Code, Source.CodeHash);
			Desc.SetEntryPoint(Source.BinaryEntryPoint.c_str());
			Shaders[Index] = GDynamicRHI->RHICreateShader(Desc);
			ASSERT_TRUE(Shaders[Index]);
		}
		std::array<FBufferRHIRef, 2> Uniforms;
		for (uint32 Index = 0; Index < Uniforms.size(); ++Index)
		{
			const std::array<uint32, 4> Value{10 + Index * 10, 0, 0, 0};
			auto Desc = FRHIBufferCreateDesc::Create("BindingTimingUniform", 16, 0,
				EBufferUsageFlags::UniformBuffer | EBufferUsageFlags::Static);
			Desc.InitialData = {Value.data(), sizeof(Value)};
			Uniforms[Index] = GDynamicRHI->RHICreateBuffer(Commands, Desc);
			ASSERT_TRUE(Uniforms[Index]);
		}
		const std::array<uint32, 4> Values{0, 30, 50, 0};
		auto StorageDesc = FRHIBufferCreateDesc::Create("BindingTimingStorage", 16, 16,
			EBufferUsageFlags::StructuredBuffer | EBufferUsageFlags::ShaderResource);
		StorageDesc.InitialData = {Values.data(), sizeof(Values)};
		auto Storage = GDynamicRHI->RHICreateBuffer(Commands, StorageDesc);
		ASSERT_TRUE(Storage);
		auto StorageSRV = Commands.CreateShaderResourceView(Storage, FRHIViewDesc::CreateBufferSRV());
		auto Declaration = GDynamicRHI->RHICreateVertexDeclaration({});
		ASSERT_TRUE(Declaration);
		FRHIRenderTargetLayout TargetLayout;
		TargetLayout.NumColorRenderTargets = 1;
		auto& Color = TargetLayout.ColorAttachments[0].RenderTarget;
		Color.Format = EPixelFormat::RGBA8_UNORM;
		Color.LoadAction = ERHIRenderTargetLoadAction::Clear;
		Color.StoreAction = ERHIRenderTargetStoreAction::Store;
		FComputePipelineStateInitializer ComputeInit;
		ComputeInit.ComputeShader = Shaders[0];
		ASSERT_TRUE(BuildPipelineLayoutFromReflection(std::array{Compiled.CompiledShaders[0].Reflection}, ComputeInit.PipelineLayout));
		FGraphicsPipelineStateInitializer GraphicsInit;
		GraphicsInit.BoundShaders = {Shaders[1], Shaders[2]};
		GraphicsInit.VertexDeclaration = Declaration;
		GraphicsInit.RenderTargetLayout = TargetLayout;
		ASSERT_TRUE(BuildPipelineLayoutFromReflection(std::array{Compiled.CompiledShaders[1].Reflection,
			Compiled.CompiledShaders[2].Reflection}, GraphicsInit.PipelineLayout));
		const auto PreparationStart = VulkanCreationTimestamp();
		auto Compute = GDynamicRHI->RHICreateComputePipelineState("BindingTimingCompute", ComputeInit);
		auto Graphics = GDynamicRHI->RHICreateGraphicsPipelineState("BindingTimingGraphics", GraphicsInit);
		Hardware << "pipeline_creation_ns=" << VulkanCreationTimestamp() - PreparationStart
			<< " cache_metadata_bytes=" << GetVulkanDeviceForTest(FVulkanDynamicRHI::Get())->GetCacheMetadataBytes() << '\n';
		ASSERT_TRUE(Compute && Graphics);
		for (const bool bCompute : {false, true})
		{
			const auto Access = bCompute ? ERHIAccess::ComputeShaderRead : ERHIAccess::GraphicsShaderRead;
			if (bCompute)
				Commands.Transition(std::array{
					FRHITransitionInfo{Uniforms[0], ERHIAccess::GraphicsUniformRead, ERHIAccess::ComputeUniformRead},
					FRHITransitionInfo{Uniforms[1], ERHIAccess::GraphicsUniformRead, ERHIAccess::ComputeUniformRead},
					FRHITransitionInfo{Storage, ERHIAccess::GraphicsShaderRead, Access}});
			const std::array<uint32, 4> Arguments = bCompute
				? std::array<uint32, 4>{1, 1, 1, 0} : std::array<uint32, 4>{3, 1, 0, 0};
			auto ArgumentDesc = FRHIBufferCreateDesc::Create("BindingTimingIndirect", sizeof(Arguments), 0,
				EBufferUsageFlags::DrawIndirect | EBufferUsageFlags::Static);
			ArgumentDesc.InitialData = {Arguments.data(), sizeof(Arguments)};
			auto Indirect = GDynamicRHI->RHICreateBuffer(Commands, ArgumentDesc);
			ASSERT_TRUE(Indirect);
			for (const bool bIndirect : {false, true})
			for (const std::string_view Scenario : {"unchanged", "partial_change", "pipeline_reset"})
			{
				SCOPED_TRACE(std::format("compute={} indirect={} scenario={}", bCompute, bIndirect, Scenario));
				auto Output = GDynamicRHI->RHICreateTexture(Commands,
					FRHITextureCreateDesc::Create2D("BindingTimingPixels", DrawCount, 1, EPixelFormat::RGBA8_UNORM)
						.SetFlags(ETextureCreateFlags::ShaderResource | ETextureCreateFlags::CPUReadback
							| (bCompute ? ETextureCreateFlags::Storage : ETextureCreateFlags::RenderTargetable)));
				ASSERT_TRUE(Output);
				Commands.SwitchPipeline(ERHIPipeline::Graphics);
				if (bCompute) Commands.Transition({Output,
					{ERHITextureAspect::Color, 0, 1, 0, 1}, ERHIAccess::Discard, ERHIAccess::ComputeShaderReadWrite});
				FUnorderedAccessViewRHIRef OutputUAV;
				if (bCompute) OutputUAV = Commands.CreateUnorderedAccessView(Output, FRHIViewDesc::CreateTextureUAV());
				const auto Bind = [&] {
					if (bCompute) Commands.SetComputePipelineState(*Compute);
					else Commands.SetGraphicsPipelineState(*Graphics);
					const std::array Parameters{
						FRHIShaderParameterResource{.Resource = Uniforms[0], .BindingIndex = 0, .Type = ERHIBindingType::UniformBuffer, .Size = 16},
						FRHIShaderParameterResource{.Resource = StorageSRV, .BindingIndex = 1, .Type = ERHIBindingType::BufferSRV}};
					Commands.SetShaderParameters(Shaders[bCompute ? 0 : 2], Parameters);
					if (bCompute) Commands.SetShaderParameters(Shaders[0], std::array{FRHIShaderParameterResource{
						.Resource = OutputUAV, .BindingIndex = 2, .Type = ERHIBindingType::StorageImage}});
				};
				std::vector<std::array<std::vector<uint64>, 5>> Timings(Runs);
				for (auto& Run : Timings) for (auto& Metric : Run) Metric.reserve(Samples);
				const bool Detailed = std::getenv("DURIN_DESCRIPTOR_TIMING") != nullptr;
				if (Detailed) GCommandListExecutor.ExecuteSynchronousOperation(false, [] { ExchangeDescriptorTimings(true); });
				for (uint32 Run = 0; Run < Runs; ++Run)
				for (uint32 Sample = 0; Sample < Warmup + Samples; ++Sample)
				{
					const auto Started = VulkanCreationTimestamp();
					Commands.GetExecutor().SubmitBeginFrame();
					if (!bCompute)
					{
						FRHIRenderPassInfo Pass;
						Pass.RenderTargetLayout = TargetLayout;
						Pass.ColorRenderTargets[0] = Output;
						Commands.Transition({Pass.ColorRenderTargets[0],
							ERHIAccess::Discard, ERHIAccess::ColorAttachmentReadWrite});
						Commands.BeginRenderPass(Pass, "BindingTiming");
						Commands.SetViewport(0, 0, 0, DrawCount, 1, 1);
					}
					Bind();
					uint64 UpdateTime = 0, SubmitTime = 0;
					for (uint32 Pixel = 0; Pixel < DrawCount; ++Pixel)
					{
						if (bCompute && (Run || Sample || Pixel))
							Commands.Transition({Output,
								ERHIAccess::ComputeShaderReadWrite, ERHIAccess::ComputeShaderReadWrite});
						const auto UpdateStart = VulkanCreationTimestamp();
						if (Scenario == "pipeline_reset") Bind();
						const uint32 UniformIndex = Scenario == "partial_change" ? Pixel % 2 : 0;
						Commands.SetShaderParameters(Shaders[bCompute ? 0 : 2], std::array{FRHIShaderParameterResource{
							.Resource = Uniforms[UniformIndex], .BindingIndex = 0, .Type = ERHIBindingType::UniformBuffer, .Size = 16}});
						const auto Updated = VulkanCreationTimestamp();
						if (bCompute)
						{
							Commands.PushConstants(EShaderStageFlags::Compute, 0, sizeof(Pixel), &Pixel);
							if (bIndirect) Commands.DispatchIndirect(Indirect, 0);
							else Commands.Dispatch(1, 1, 1);
						}
						else
						{
							Commands.SetScissor(static_cast<float>(Pixel), 0, 1, 1);
							if (bIndirect) Commands.DrawIndirect(Indirect, 0);
							else Commands.Draw({.VertexCount = 3});
						}
						const auto Encoded = VulkanCreationTimestamp();
						UpdateTime += Updated - UpdateStart;
						SubmitTime += Encoded - Updated;
					}
					if (!bCompute) Commands.EndRenderPass();
					Commands.GetExecutor().SubmitEndFrame();
					const auto ReplayStart = VulkanCreationTimestamp();
					Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread, ERHISubmitFlags::SubmitToGPU);
					const auto Finished = VulkanCreationTimestamp();
					// Drain outside the CPU interval; each sample starts without GPU backlog.
					GDynamicRHI->RHIBlockUntilGPUIdle();
					if (Sample >= Warmup)
					{
						const auto Drain = VulkanCreationTimestamp() - Finished;
						const std::array Values{UpdateTime, SubmitTime, Finished - ReplayStart, Finished - Started, Drain};
						for (uint32 Metric = 0; Metric < Values.size(); ++Metric) Timings[Run][Metric].push_back(Values[Metric]);
						Raw << bCompute << ',' << bIndirect << ',' << Scenario << ',' << Run << ','
							<< Sample - Warmup << ',' << UpdateTime << ',' << SubmitTime << ',' << Finished - ReplayStart << ',' << Finished - Started << ',' << Drain << '\n';
					}
				}
				if (Detailed)
				{
					FVulkanDescriptorTimings Counters;
					GCommandListExecutor.ExecuteSynchronousOperation(false, [&] { Counters = ExchangeDescriptorTimings(false); });
					constexpr std::array Names{"pool_lookup", "allocate", "prepare", "update", "bind"};
					static_assert(Names.size() == FVulkanDescriptorTimings::Count);
					for (size_t Index = 0; Index < Names.size(); ++Index)
						std::cout << std::format("DescriptorTiming compute={} indirect={} scenario={} phase={} calls={} ns={}\n",
							bCompute, bIndirect, Scenario, Names[Index], Counters.Calls[Index], Counters.Nanoseconds[Index]);
				}
				constexpr std::array MetricNames{"producer_update", "producer_submit", "queue_replay", "combined", "drain"};
				for (uint32 Run = 0; Run < Runs; ++Run)
				for (uint32 Metric = 0; Metric < MetricNames.size(); ++Metric)
				{
					auto& Values = Timings[Run][Metric];
					std::ranges::sort(Values);
					const auto Median = (Values[Samples / 2 - 1] + Values[Samples / 2]) / 2;
					const auto P95 = Values[(Samples * 95 + 99) / 100 - 1];
					const auto Prefix = std::format("binding_c{}_i{}_{}_run{}_{}", bCompute, bIndirect, Scenario, Run, MetricNames[Metric]);
					RecordProperty(Prefix + "_median_ns", std::to_string(Median));
					RecordProperty(Prefix + "_p95_ns", std::to_string(P95));
					std::cout << "BindingTiming " << Prefix << " median_ns=" << Median << " p95_ns=" << P95 << '\n';
				}
				FByteBuffer Pixels;
				ASSERT_TRUE(GDynamicRHI->RHIReadTexture2D(Commands, Output, 0, 0, Pixels));
				ASSERT_EQ(Pixels.size(), DrawCount * 4);
				for (uint32 Pixel = 0; Pixel < DrawCount; ++Pixel)
				{
					const uint32 Red = Scenario == "partial_change" ? 10 + (Pixel % 2) * 10 : 10;
					EXPECT_NEAR(std::to_integer<uint8>(Pixels[Pixel * 4]), Red, 1);
					EXPECT_NEAR(std::to_integer<uint8>(Pixels[Pixel * 4 + 1]), 30, 1);
					EXPECT_NEAR(std::to_integer<uint8>(Pixels[Pixel * 4 + 2]), 50, 1);
					EXPECT_EQ(Pixels[Pixel * 4 + 3], std::byte{255});
				}
			}
		}
		ASSERT_TRUE(Raw.good() && Hardware.good());
		RecordProperty("warmup_count", Warmup);
		RecordProperty("sample_count", Samples);
		RecordProperty("run_count", Runs);
		RecordProperty("draw_count", DrawCount);
		RecordProperty("authority", "observation_requires_external_quiet_lane_and_noise_receipt");
		std::cout << "Binding timing output: " << OutputRoot << std::endl;
	}

	TEST_F(FVulkanCreationQualificationTests, ColdHotAndConcurrentRequests)
	{
		const auto Output = Testing::CreateTestFixtureDirectory("CreationTiming");
		std::ofstream Rounds(Output / "rounds.csv");
		Rounds << "round,scenario,compute,total_ns,synchronous_operations,submission_serials,graphics_native,compute_native,queue_entries_peak,queue_payload_peak"
			<< CreationMemoryColumns << '\n';
		std::ofstream Hardware(Output / "device.txt");
		RunPipelineRounds(Output, Hardware, [&](const FScenario& Scenario, uint32 Round, auto Make) {
			constexpr bool IsCompute = std::same_as<decltype(Make(0)), FComputePipelineStateInitializer>;
			auto Create = [&](uint32 Index) {
				const FName Name(std::format("MeasuredPipeline{}", Index));
				if constexpr (IsCompute) return GDynamicRHI->RHICreateComputePipelineState(Name, Make(Index));
				else return GDynamicRHI->RHICreateGraphicsPipelineState(Name, Make(Index));
			};
			using FResult = decltype(Create(0));
			std::vector<FResult> Results(Scenario.Count);
			const auto Warm = Scenario.Warm ? Create(0) : FResult{};
			FCreationMemorySampler MemorySampler;
			const auto Before = GCommandListExecutor.GetStats();
			const auto Cache = GDynamicRHI->RHIGetPipelineCacheStatistics();
			const auto Started = VulkanCreationTimestamp();
			Scenario.Run([&](uint32 Index) { Results[Index] = Create(Index); });
			const auto Duration = VulkanCreationTimestamp() - Started;
			const auto Memory = MemorySampler.Stop();
#ifdef _WIN32
			EXPECT_TRUE(Memory.bAvailable);
#endif
			const auto After = GDynamicRHI->RHIGetPipelineCacheStatistics();
			const auto Stats = GCommandListExecutor.GetStats();
			const auto GraphicsCount = After.GraphicsPipelines.NativeCreations - Cache.GraphicsPipelines.NativeCreations;
			const auto ComputeCount = After.ComputePipelines.NativeCreations - Cache.ComputePipelines.NativeCreations;
			Rounds << Round << ',' << Scenario.Name << ',' << IsCompute << ',' << Duration << ','
				<< Stats.SynchronousOperationCount - Before.SynchronousOperationCount << ','
				<< Stats.LastSubmittedSerial - Before.LastSubmittedSerial << ','
				<< GraphicsCount << ',' << ComputeCount << ','
				<< Stats.PeakQueueEntryCount << ',' << Stats.PeakQueuePayloadBytes;
			WriteCreationMemorySample(Rounds, Memory);
			Rounds << '\n';
			EXPECT_EQ(GraphicsCount, IsCompute || Scenario.Warm ? 0u : Scenario.Keys);
			EXPECT_EQ(ComputeCount, !IsCompute || Scenario.Warm ? 0u : Scenario.Keys);
			for (const auto& Result : Results)
			{
				ASSERT_TRUE(Result);
				if (Scenario.Keys == 1) EXPECT_EQ(Result, Scenario.Warm ? Warm : Results.front());
			}
		});

		ASSERT_TRUE(Rounds.good());
		ASSERT_TRUE(Hardware.good());
		std::cout << "Creation timing output: " << Output << std::endl;
	}
	TEST_F(FVulkanCreationQualificationTests, ResourceBatches)
	{
		FShaderCompileOptions Options(VulkanShaderTarget);
		Options.EntryPoints = {"ComputeMain"};
		Options.Frequencies = {EShaderFrequency::Compute};
		FSlangShaderCompiler Compiler;
		const auto Compiled = Compiler.Compile((std::filesystem::path(DURIN_TEST_DATA_DIR)
			/ "CreationQualification.slang").string(), Options);
		ASSERT_TRUE(Compiled) << FormatShaderCompilerErrors(Compiled.Errors);
		const auto Output = Testing::CreateTestFixtureDirectory("ResourceCreationTiming");
		FByteBuffer InitialData(1024);
		for (size_t Index = 0; Index < InitialData.size(); ++Index)
			InitialData[Index] = std::byte(Index % 256);
		ASSERT_TRUE(FFileHelper::SaveArrayToFile(InitialData, Output / "initial-data.bin"));
		ASSERT_TRUE(FFileHelper::SaveArrayToFile(Compiled.CompiledShaders[0].Code, Output / "Shader0.spv"));
		std::ofstream Rounds(Output / "rounds.csv");
		Rounds << "round,creation_ns,upload_record_ns,upload_wait_ns,synchronous_operations,queue_entries_peak,queue_payload_peak"
			<< CreationMemoryColumns << '\n';
		std::ofstream Host(Output / "device.txt");
		WriteCreationHost(Host);
		Host << GetVulkanDeviceDescriptionForTiming();
		for (uint32 Round = 0; Round < 30; ++Round)
		{
			auto& Cmd = FRHICommandListImmediate::Get();
			std::array<FShaderRHIRef, 64> Shaders;
			std::array<TRefCountPtr<FRHISampler>, 64> Samplers;
			std::array<FBufferRHIRef, 64> Buffers;
			std::array<FTextureRHIRef, 64> Textures;
			std::array<FShaderResourceViewRHIRef, 64> BufferViews;
			std::array<FShaderResourceViewRHIRef, 64> TextureViews;
			std::array<FVertexDeclarationRHIRef, 64> Declarations;
			const auto Before = GCommandListExecutor.GetStats();
			FCreationMemorySampler MemorySampler;
			const auto Start = VulkanCreationTimestamp();
			const auto& Shader = Compiled.CompiledShaders[0];
			auto ShaderDesc = FRHIShaderCreateDesc::Create("ResourceBatchShader", Shader.Frequency,
				Shader.Code, Shader.CodeHash);
			ShaderDesc.SetEntryPoint(Shader.BinaryEntryPoint.c_str());
			for (auto& Result : Shaders) Result = GDynamicRHI->RHICreateShader(ShaderDesc);
			for (auto& Result : Samplers) Result = GDynamicRHI->RHICreateSampler({});
			auto BufferDesc = FRHIBufferCreateDesc::Create("ResourceBatchBuffer", 1024, 4,
				EBufferUsageFlags::Static | EBufferUsageFlags::ShaderResource | EBufferUsageFlags::FormattedBuffer);
			BufferDesc.InitialData = {InitialData.data(), static_cast<uint32>(InitialData.size())};
			for (auto& Result : Buffers) Result = GDynamicRHI->RHICreateBuffer(Cmd, BufferDesc);
			auto TextureDesc = FRHITextureCreateDesc::Create2D("ResourceBatchTexture", 16, 16,
				EPixelFormat::RGBA8_UNORM);
			TextureDesc.Flags = ETextureCreateFlags::ShaderResource | ETextureCreateFlags::DestinationCopy;
			for (auto& Result : Textures) Result = GDynamicRHI->RHICreateTexture(Cmd, TextureDesc);
			for (size_t Index = 0; Index < 64; ++Index)
			{
				if (Buffers[Index]) BufferViews[Index] = Cmd.CreateShaderResourceView(Buffers[Index],
					FRHIViewDesc::CreateBufferSRV().SetType(FRHIViewDesc::EBufferType::Typed).SetFormat(EPixelFormat::R32_UINT));
				if (Textures[Index]) TextureViews[Index] = Cmd.CreateShaderResourceView(Textures[Index],
					FRHIViewDesc::CreateTextureSRV());
			}
			for (auto& Result : Declarations) Result = GDynamicRHI->RHICreateVertexDeclaration({});
			const auto Created = VulkanCreationTimestamp();

			for (size_t Index = 0; Index < 64; ++Index)
			{
				ASSERT_TRUE(Shaders[Index] && Samplers[Index] && Buffers[Index] && Textures[Index]
					&& BufferViews[Index] && TextureViews[Index] && Declarations[Index]);
			}
			const auto UploadStart = VulkanCreationTimestamp();
			for (const auto& Texture : Textures)
			{
				ASSERT_TRUE(Texture);
				Cmd.UpdateTexture2D(Texture, 0, 0, {0, 0, 0, 0, 16, 16}, 64, InitialData);
			}
			const auto UploadRecorded = VulkanCreationTimestamp();
			Cmd.ImmediateFlush(EImmediateFlushType::FlushRHIThread, ERHISubmitFlags::SubmitToGPU);
			GDynamicRHI->RHIBlockUntilGPUIdle();
			const auto UploadReady = VulkanCreationTimestamp();
			const auto Memory = MemorySampler.Stop();
#ifdef _WIN32
			EXPECT_TRUE(Memory.bAvailable);
#endif
			const auto After = GCommandListExecutor.GetStats();
			Rounds << Round << ',' << Created - Start << ',' << UploadRecorded - UploadStart << ','
				<< UploadReady - UploadRecorded << ',' << After.SynchronousOperationCount - Before.SynchronousOperationCount
				<< ',' << After.PeakQueueEntryCount << ',' << After.PeakQueuePayloadBytes;
			WriteCreationMemorySample(Rounds, Memory);
			Rounds << '\n';
			BufferViews = {}; TextureViews = {}; Shaders = {}; Samplers = {};
			Buffers = {}; Textures = {}; Declarations = {};
			Cmd.ImmediateFlush(EImmediateFlushType::FlushRHIThreadFlushResources);
		}

		ASSERT_TRUE(Rounds.good());
		std::cout << "Resource creation timing output: " << Output << std::endl;
	}


	TEST_F(FVulkanCreationQualificationTests, AsyncRequestsOnSerialCreator)
	{
		const auto Output = Testing::CreateTestFixtureDirectory("AsyncCreationTiming");
		std::ofstream Observers(Output / "observers.csv"), Rounds(Output / "rounds.csv"), Hardware(Output / "device.txt");
		Observers << "round,scenario,compute,index,key,entry_ns,request_returned_ns,ready_observed_ns,consumer_wait_ns\n";
		Rounds << "round,scenario,compute,observers,admission_ns,consumer_wait_ns,total_ns,native_creations,synchronous_operations,replay_serials,replay_marker_ns,metadata_bytes" << CreationMemoryColumns << '\n';
		Hardware << "core_workers=1\nnative_creators=1\n";
		RunPipelineRounds(Output, Hardware, [&](const FScenario& Scenario, uint32 Round, auto Make) {
			constexpr bool IsCompute = std::same_as<decltype(Make(0)), FComputePipelineStateInitializer>;
			const auto Count = Scenario.Count;
			struct FObservation { FPSOPrecacheRequestResult Request; uint64 Key = 0, Entry = 0, Returned = 0, Ready = 0, Wait = 0; };
			std::vector<FObservation> Records(Count);
			auto Request = [&](uint32 Index) {
				const auto Init = Make(Index);
				auto& Record = Records[Index];
				if constexpr (IsCompute)
				{
					auto Key = BuildComputePipelineStateKey(Init, GDynamicRHI->RHIGetCapabilities());
					ASSERT_TRUE(Key) << ToString(Key.error());
					Record.Key = FComputePipelineStateKeyHasher{}(*Key);
				}
				else
				{
					auto Key = BuildGraphicsPipelineStateKey(Init, GDynamicRHI->RHIGetCapabilities());
					ASSERT_TRUE(Key) << ToString(Key.error());
					Record.Key = FGraphicsPipelineStateKeyHasher{}(*Key);
				}
				Record.Entry = VulkanCreationTimestamp();
				if constexpr (IsCompute) Record.Request = PipelineStateCache::PrecacheComputePipelineState(Init, "AsyncMeasured");
				else Record.Request = PipelineStateCache::PrecacheGraphicsPipelineState(Init, "AsyncMeasured");
				Record.Returned = VulkanCreationTimestamp();
				EXPECT_TRUE(Record.Request);
			};
			if (Scenario.Warm)
			{
				Request(0);
				ASSERT_TRUE(Records[0].Request);
				ASSERT_EQ(Records[0].Request.Wait(), ERHIPipelineState::Ready);
			}
			const auto Warm = Records[0].Request.RequestID;
			FCreationMemorySampler Memory;
			const auto Before = GCommandListExecutor.GetStats();
			const auto BeforeCache = GDynamicRHI->RHIGetPipelineCacheStatistics();
			const auto Begin = VulkanCreationTimestamp();
			Scenario.Run(Request);
			const auto Admitted = VulkanCreationTimestamp();
			std::promise<uint64> Marker;
			auto MarkerFuture = Marker.get_future();
			FRHICommandListImmediate::Get().EnqueueLambda([Marker = std::move(Marker)]() mutable {
				Marker.set_value(VulkanCreationTimestamp());
			}, 0); // The future shares the promise state.
			GCommandListExecutor.Submit(ERHISubmitFlags::None);
			const auto WaitBegin = VulkanCreationTimestamp();
			for (auto& Record : Records)
			{
				ASSERT_TRUE(Record.Request);
				const auto Start = VulkanCreationTimestamp();
				EXPECT_EQ(Record.Request.Wait(), ERHIPipelineState::Ready);
				Record.Ready = VulkanCreationTimestamp();
				Record.Wait = Record.Ready - Start;
			}
			const auto Ready = VulkanCreationTimestamp();
			ASSERT_EQ(MarkerFuture.wait_for(std::chrono::seconds(5)), std::future_status::ready);
			const auto MarkerTime = MarkerFuture.get();
			const auto MemorySample = Memory.Stop();
			const auto AfterCache = GDynamicRHI->RHIGetPipelineCacheStatistics();
			const uint64 NativeCount = IsCompute
				? AfterCache.ComputePipelines.NativeCreations - BeforeCache.ComputePipelines.NativeCreations
				: AfterCache.GraphicsPipelines.NativeCreations - BeforeCache.GraphicsPipelines.NativeCreations;
			EXPECT_EQ(NativeCount, Scenario.Warm ? 0u : Scenario.Keys);
			if (Scenario.Keys == 1)
				for (const auto& Record : Records)
					EXPECT_EQ(Record.Request.RequestID, Scenario.Warm ? Warm : Records.front().Request.RequestID);
			const auto After = GCommandListExecutor.GetStats();
			EXPECT_EQ(After.SynchronousOperationCount, Before.SynchronousOperationCount);
			// Submit(None) dispatches the marker without closing the open submission.
			EXPECT_EQ(After.LastSubmittedSerial, Before.LastSubmittedSerial);
			Rounds << Round << ',' << Scenario.Name << ',' << IsCompute << ',' << Count << ','
				<< Admitted - Begin << ',' << Ready - WaitBegin << ',' << Ready - Begin << ',' << NativeCount << ','
				<< After.SynchronousOperationCount - Before.SynchronousOperationCount << ','
				<< After.LastSubmittedSerial - Before.LastSubmittedSerial << ',' << MarkerTime - Admitted << ','
				<< GetVulkanDeviceForTest(FVulkanDynamicRHI::Get())->GetCacheMetadataBytes();
			WriteCreationMemorySample(Rounds, MemorySample);
			Rounds << '\n';
			for (uint32 Index = 0; Index < Count; ++Index)
			{
				const auto& R = Records[Index];
				Observers << Round << ',' << Scenario.Name << ',' << IsCompute << ',' << Index << ','
					<< R.Key << ',' << R.Entry << ',' << R.Returned << ',' << R.Ready << ',' << R.Wait << '\n';
			}
		});
		ASSERT_TRUE(Observers.good() && Rounds.good() && Hardware.good());
		std::cout << "Async creation timing output: " << Output << std::endl;
	}


}
