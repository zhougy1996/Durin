#include "NativeDerivedDataCacheEnvironment.h"
#include "NativeTestEnvironments.h"
#include "NativeTaskEnvironment.h"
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
#include "Shader/ShaderData.h"
#include "Shader/Shader.h"
#include "RDG/RDG.h"
#include "GPUProfiler.h"
#include "VulkanSharedReadParameters.h"
#include "VulkanValidationTestConfig.h"
#include <gtest/gtest.h>
#include <cstdio>

namespace Durin::Testing
{
	static TTestEnvironments<FDerivedDataCacheEnvironment, FProductionTaskEnvironment, FAuthoredShaderEnvironment> Environments;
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

			void Record(const FReaders& Readers, const FVariant& Variant)
			{
				auto& Commands = FRHICommandListImmediate::Get();
				FRDGBuilder Graph;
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
						const FRHIBreadcrumbScope Scope(List, "AsyncRDG.Compute", Compute);
						List.SetComputePipelineState(*Readers.Compute);
						List.SetShaderParameters(Readers.ComputeShader, std::array{Sample(P.Input), FRHIShaderParameterResource{
							.Resource = P.Output->GetRHI(), .SetIndex = 0, .BindingIndex = 1, .Type = ERHIBindingType::StorageImage}});
						List.Dispatch(Size / 8, Size / 8, 1);
					});
				if (Variant.bAsync) Graph.SetPassAsyncComputeEligible(Dispatch);
				auto PS = Graph.AllocParameters<FSharedRasterParameters>();
				PS->Input = View;
				PS->RenderTargets[0] = {Import(Color, "Color"), Whole, ERHIRenderTargetLoadAction::Clear};
				const auto Draw = Graph.AddRasterPass("Raster", PS,
					[&](FRHICommandListImmediate& List, const FSharedRasterParameters& P) {
						const auto Info = FRDGBuilder::GetRenderPassInfo(List);
						// The Vulkan query reset must be outside the native render pass.
						const FRHIBreadcrumbScope Scope(List, "AsyncRDG.Raster", Raster);
						List.BeginRenderPass(Info->Info, Info->Name);
						List.SetGraphicsPipelineState(*Readers.Raster);
						List.SetViewport(0, 0, 0, Size, Size, 1);
						List.SetShaderParameters(Readers.FragmentShader, std::array{Sample(P.Input)});
						List.Draw({.VertexCount = 3});
						List.EndRenderPass();
					}, {.bManualRenderPass = true});
				if (Variant.bOrdered) Graph.AddPassDependency(Dispatch, Draw);

				Commands.GetExecutor().SubmitBeginFrame();
				// A query cannot remain open across RDG submission boundaries.
				Commands.BeginBreadcrumb("Start", Start);
				Commands.EndBreadcrumb();
				Graph.Execute(Commands);
				Commands.BeginBreadcrumb("Finish", Finish);
				Commands.EndBreadcrumb();
				Commands.GetExecutor().SubmitEndFrame();
				Commands.BlockUntilGPUIdle();
				Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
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

		struct FTimeline
		{
			uint64 Frame;
			FRHIGPUInterval Raster, Compute;
		};

		void Report(const char* Policy, uint32 Size, uint32 Run, const std::vector<FTimeline>& Frames)
		{
			const auto Key = std::format("s{}_r{}", Size, Run);
			std::string Raw;
			for (const auto& T : Frames)
				Raw += std::format(" {},{},{},{},{}", T.Frame, T.Raster.BeginNanoseconds, T.Raster.EndNanoseconds,
					T.Compute.BeginNanoseconds, T.Compute.EndNanoseconds);
			std::printf("[AsyncRDG.Raw] policy=%s %s ns%s\n", Policy, Key.c_str(), Raw.c_str());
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
			Metric("frame", [](const auto& T) { return T.Frame; });
			Metric("raster", [](const auto& T) { return T.Raster.Duration(); });
			Metric("compute", [](const auto& T) { return T.Compute.Duration(); });
			Metric("overlap", [](const auto& T) { return T.Raster.Overlap(T.Compute); });
			Metric("gap", [](const auto& T) { return T.Raster.Gap(T.Compute); });
			const auto Count = std::ranges::count_if(Frames, [](const auto& T) { return T.Raster.Overlap(T.Compute) > 0; });
			testing::Test::RecordProperty(Key + "_overlap_count", std::to_string(Count));
			std::printf("[AsyncRDG] policy=%s %s overlap_count=%lld\n", Policy, Key.c_str(), static_cast<long long>(Count));
			Metric("outside", [](const auto& T) {
				return T.Frame - T.Raster.UnionDuration(T.Compute);
			});
			// Flush buffered samples before device shutdown logs arrive on stderr.
			std::fflush(stdout);
		}

		class FAsyncComputeQualification : public testing::TestWithParam<FVariant> {};
	}

	TEST_P(FAsyncComputeQualification, SharedTexture)
	{
		const auto Variant = GetParam();
		Testing::FScopedEnvironmentVariable Queue("DURIN_VULKAN_COMPUTE_QUEUE", Variant.Policy);
		Testing::FScopedEnvironmentVariable Validation("DURIN_RHI_VALIDATION", "off");
		FScopedVulkanValidationTestConfig Config;
		ASSERT_TRUE(Config.Set("off"));
		Testing::FScopedRHIEnvironment Device(ERHIExecutionMode::Threaded);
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

		const auto Target = GetRuntimeShaderTarget();
		FShaderCompileOptions GraphicsOptions(Target);
		GraphicsOptions.EntryPoints = {"VertexMain", "FragmentMain"};
		GraphicsOptions.Frequencies = {EShaderFrequency::Vertex, EShaderFrequency::Fragment};
		FShaderCompileOptions ComputeOptions(Target);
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
			auto Vertex = GDynamicRHI->RHICreateShader(Graphics.CompiledShaders[0].GetShaderCode());
			auto Fragment = GDynamicRHI->RHICreateShader(Graphics.CompiledShaders[1].GetShaderCode());
			auto Shader = GDynamicRHI->RHICreateShader(Compute.CompiledShaders[0].GetShaderCode());
			auto Declaration = GDynamicRHI->RHICreateVertexDeclaration({});
			ASSERT_TRUE(Vertex && Fragment && Shader && Declaration);
			FGraphicsPipelineStateInitializer Raster;
			Raster.BoundShaders = {Vertex, Fragment};
			Raster.VertexDeclaration = Declaration;
			Raster.RenderTargetLayout.NumColorRenderTargets = 1;
			auto& Color = Raster.RenderTargetLayout.ColorAttachments[0].RenderTarget;
			Color.Format = Format;
			Color.LoadAction = ERHIRenderTargetLoadAction::Clear;
			Color.StoreAction = ERHIRenderTargetStoreAction::Store;
			FComputePipelineStateInitializer Dispatch;
			Dispatch.ComputeShader = Shader;
			const FReaders Readers{GDynamicRHI->RHICreateGraphicsPipelineState("AsyncRaster", Raster),
				GDynamicRHI->RHICreateComputePipelineState("AsyncCompute", Dispatch), Fragment, Shader};
			ASSERT_TRUE(Readers.Raster && Readers.Compute);
			for (uint32 Size : {8u, 1024u, 2048u})
			{
				FFrame Frame;
				ASSERT_NO_FATAL_FAILURE(Frame.Initialize(Size));
				ASSERT_NO_FATAL_FAILURE(Frame.Record(Readers, Variant));
				ASSERT_NO_FATAL_FAILURE(Frame.CheckPixels());
				const std::array Queries{Frame.Start, Frame.Raster, Frame.Compute, Frame.Finish};
				std::array<FRHIGPUInterval, 4> Intervals;
				const auto State = FRHIGPUProfiler::ResolveTimeline(Queries, Intervals);
				if (State == ERHIGPUTimingResultState::Unsupported) GTEST_SKIP() << "No shared GPU clock";
				ASSERT_EQ(State, ERHIGPUTimingResultState::Ready);
				for (uint32 Run = 1; Run <= Runs; ++Run)
				{
					std::vector<FTimeline> Frames;
					Frames.reserve(Samples);
					for (uint32 I = 0; I < Warmup + Samples; ++I)
					{
						Frame.Record(Readers, Variant);
						ASSERT_EQ(FRHIGPUProfiler::ResolveTimeline(Queries, Intervals), ERHIGPUTimingResultState::Ready);
						const auto& [Start, Draw, DispatchTime, Finish] = Intervals;
						ASSERT_EQ(Start.Queue, Queues.Graphics);
						ASSERT_EQ(Draw.Queue, Queues.Graphics);
						ASSERT_EQ(DispatchTime.Queue, Queues.Compute);
						ASSERT_EQ(Finish.Queue, Queues.Graphics);
						ASSERT_GT(Finish.EndNanoseconds, 0u);
						ASSERT_LE(Draw.EndNanoseconds, Finish.EndNanoseconds);
						ASSERT_LE(DispatchTime.EndNanoseconds, Finish.EndNanoseconds);
						if (I >= Warmup) Frames.push_back({Finish.EndNanoseconds, Draw, DispatchTime});
					}
					Report(Variant.Name, Size, Run, Frames);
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
