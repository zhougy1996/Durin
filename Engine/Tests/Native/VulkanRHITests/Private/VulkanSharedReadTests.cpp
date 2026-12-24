#include "VulkanRHITestEnvironment.h"
#include "VulkanAliasImageAllocator.h"
#include "PCH.VulkanRHI.h"
#include "VulkanTexture.h"
#include "../../RDGTestParameters.h"
#include "NativeTestEnvironmentVariable.h"
#include "Backend/RHICompletionBackend.h"
#include "RHIContext.h"
#include "../../RDGTestAccess.h"
#include "RDG/RDG.h"
#include "RDG/RDGParameterStruct.h"
#include "DynamicRHI.h"
#include "RHICommandList.h"
#include "RHIGlobals.h"
#include "RHIResources.h"
#include "RHITransition.h"
#include "ShaderCore.h"
#include "Shader/Shader.h"
#include "SlangShaderCompiler.h"

#include <cstdio>

namespace Durin
{
	namespace
	{
		template<typename S, typename M>
		constexpr auto GraphicsInput(const char* Name, uint32 Offset)
		{
			return MakeRDGTextureSRVMetadata<S, M, ERDGPassType::Graphics>(Name, Offset);
		}

		BEGIN_RDG_PARAMETERS(FSharedRasterParameters)
			RDG_PARAMETER_FIELD(RenderTargets, (FRenderTargetBindingSlots), MakeRDGNestedFieldMetadata)
			RDG_PARAMETER_FIELD(Input, (FRDGTextureSRVRef), GraphicsInput)
		END_RDG_PARAMETERS();
		DEFINE_RDG_PARAMETERS(FSharedRasterParameters)

		BEGIN_RDG_PARAMETERS(FSharedComputeParameters)
			RDG_PARAMETER_FIELD(Input, (FRDGTextureSRVRef), MakeRDGComputeTextureSRVMetadata)
			RDG_PARAMETER_FIELD(Output, (FRDGTextureUAVRef), MakeRDGComputeTextureUAVMetadata, ERDGUse::Write, true)
		END_RDG_PARAMETERS();
		DEFINE_RDG_PARAMETERS(FSharedComputeParameters)

		constexpr FRHITextureSubresourceRange Whole{ERHITextureAspect::Color, 0, 1, 0, 1};
		constexpr auto Format = EPixelFormat::RGBA8_UNORM;

		auto CreateShader(const FShaderCode& Code) -> FShaderRHIRef
		{
			auto Desc = FRHIShaderCreateDesc::Create(Code.DebugName.c_str(), Code.Frequency, Code.Code, Code.CodeHash);
			Desc.SetEntryPoint(Code.BinaryEntryPoint.c_str());
			return GDynamicRHI->RHICreateShader(Desc);
		}

		void CheckSchedule(const FRDGBuilder& Graph, bool bComputeFirst, bool bTerminal)
		{
			const auto& Queues = GDynamicRHI->RHIGetQueueCapabilities();
			const auto Capture = Graph.Capture();
			const auto& Plan = Capture.ExecutionPlan;
			const auto Signals = FRDGBuilderTestAccessor::GetSubmissionSyncPoints(Graph);
			ASSERT_EQ(Signals.size(), Plan.Batches.size());
			ASSERT_EQ(Graph.GetPasses().size(), bTerminal ? 6u : 5u);
			std::vector<FRDGSubmissionId> Submissions(Graph.GetPasses().size());
			for (const auto& Batch : Plan.Batches)
			{
				for (uint32 Pass = Batch.FirstPass; Pass < Batch.FirstPass + Batch.NumPasses; ++Pass)
					Submissions.at(Pass) = Batch.Id;
				EXPECT_EQ(FRHIGPUSyncPointBackend::GetPoint(Signals[Batch.Id.Index]).Queue,
					Batch.Queue == ERDGQueueAssignment::Graphics ? Queues.Graphics : Queues.Compute);
			}

			const bool bShared = Queues.SupportsSharedResourceReads();
			std::vector<bool> Reached(Plan.Batches.size());
			for (const auto& Batch : Plan.Batches)
				Reached[Batch.Id.Index] = Batch.Id == Submissions[1] || std::ranges::any_of(Batch.Predecessors,
					[&](auto Id) { return bool(Reached[Id.Index]); });
			EXPECT_EQ(Reached[Submissions[3].Index], !bShared);

			const auto Compute = Submissions[bComputeFirst ? 1 : 3];
			const auto Graphics = Submissions[bComputeFirst ? 3 : 1];
			constexpr auto Reads = ERHIAccess::GraphicsShaderRead | ERHIAccess::ComputeShaderRead;
			uint32 Forks = 0, Joins = 0, ReaderTransfers = 0;
			for (const auto& Event : Capture.Transitions)
			{
				if (Capture.Resources.at(Event.ResourceId).Name != "Input") continue;
				if (Event.PassIndex == 3)
				{
					++ReaderTransfers;
					EXPECT_EQ(Event.SrcPipelines, bComputeFirst ? ERHIPipeline::AsyncCompute : ERHIPipeline::Graphics);
					EXPECT_EQ(Event.DstPipelines, bComputeFirst ? ERHIPipeline::Graphics : ERHIPipeline::AsyncCompute);
				}
				if (Event.DstPipelines == ERHIPipeline::All)
				{
					++Forks;
					ASSERT_TRUE(Event.BatchIndex);
					const auto& Batch = Plan.ResourceTransitions.at(*Event.BatchIndex);
					EXPECT_EQ(Event.Before, ERHIAccess::TransferWrite);
					EXPECT_EQ(Event.After, Reads);
					EXPECT_EQ(Batch.Begins.Locations[0], Submissions[0]);
					EXPECT_EQ(Batch.Ends.Locations[0], Submissions[0]);
					EXPECT_EQ(Batch.Ends.Locations[1], Compute);
				}
				if (Event.SrcPipelines == ERHIPipeline::All)
				{
					++Joins;
					ASSERT_TRUE(Event.BatchIndex);
					const auto& Batch = Plan.ResourceTransitions.at(*Event.BatchIndex);
					EXPECT_EQ(Event.Before, Reads);
					EXPECT_EQ(Event.After, bTerminal ? Reads : ERHIAccess::TransferWrite);
					EXPECT_EQ(Event.bFinal, bTerminal);
					EXPECT_FALSE(Event.bDiscardTextureContents);
					EXPECT_EQ(Batch.Begins.Locations[0], Graphics);
					EXPECT_EQ(Batch.Begins.Locations[1], Compute);
					EXPECT_EQ(Batch.Ends.Locations[0], bTerminal ? Plan.Batches.back().Id : Submissions[4]);
				}
			}
			EXPECT_EQ(Forks, bShared ? 1u : 0u);
			EXPECT_EQ(Joins, Forks);
			EXPECT_EQ(ReaderTransfers, bShared ? 0u : 1u);
		}

		struct FReaderPipelines
		{
			FGraphicsPipelineStateRHIRef Raster;
			FComputePipelineStateRHIRef Compute;
			FShaderRHIRef FragmentShader;
			FShaderRHIRef ComputeShader;
		};

		void RunGraph(const FReaderPipelines& Pipelines, bool bComputeFirst, bool bTerminal)
		{
			SCOPED_TRACE(bTerminal);
			auto& Commands = FRHICommandListImmediate::Get();
			const auto MakeTexture = [&](const char* Name, ETextureCreateFlags Flags) {
				return GDynamicRHI->RHICreateTexture(Commands, FRHITextureCreateDesc::Create2D(Name, 4, 1, Format)
					.SetFlags(Flags | ETextureCreateFlags::ShaderResource | ETextureCreateFlags::CPUReadback));
			};
			FTextureRHIRef Input;
			if (!bTerminal) Input = MakeTexture("SharedInput", ETextureCreateFlags::DestinationCopy);
			const auto Color = MakeTexture("RasterResult", ETextureCreateFlags::RenderTargetable);
			const auto Storage = MakeTexture("ComputeResult", ETextureCreateFlags::Storage);
			ASSERT_TRUE((bTerminal || Input) && Color && Storage);
			const std::array<uint8, 16> Pixels{13, 35, 79, 255, 17, 39, 83, 255, 21, 43, 87, 255, 25, 47, 91, 255};
			const auto Data = std::as_bytes(std::span(Pixels));
			FRDGBuilder Graph;
			Graph.Configure({.bEnableAsyncCompute = true, .bEnableTransientAliasing = bTerminal});
			Graph.BeginCapture();
			auto Import = [&](const FTextureRHIRef& Texture, const char* Name) {
				return Graph.RegisterExternalTexture(Texture, Name, ERHIAccess::Discard, ERHIAccess::TransferRead);
			};
			const FRDGTextureDesc Transient{.Texture = FRHITextureCreateDesc::Create2D("Shared", 4, 1, Format)
				.SetFlags(ETextureCreateFlags::DestinationCopy | ETextureCreateFlags::ShaderResource)};
			const auto Source = bTerminal ? Graph.CreateTexture(Transient, "Input") : Import(Input, "Input");
			const auto View = Graph.CreateSRV(Source, Whole);
			const auto Target = Import(Color, "Graphics");
			const auto Output = Import(Storage, "Compute");
			Graph.QueueTextureUpload(Source, 0, 0, {0, 0, 0, 0, 4, 1}, 16, Data);
			const auto Sample = [](FRDGTextureSRVRef SRV) {
				return FRHIShaderParameterResource{.Resource = SRV->GetRHI(), .SetIndex = 0,
					.BindingIndex = 0, .Type = ERHIBindingType::Texture};
			};
			auto AddRaster = [&] {
				auto Params = Graph.AllocParameters<FSharedRasterParameters>();
				Params->Input = View;
				Params->RenderTargets[0] = {Target, Whole, ERHIRenderTargetLoadAction::Clear};
				Graph.AddRasterPass("RasterReader", Params, [&](FRHICommandListImmediate& List, const FSharedRasterParameters& P) {
					List.SetGraphicsPipelineState(*Pipelines.Raster);
					List.SetViewport(0, 0, 0, 4, 1, 1);
					List.SetShaderParameters(Pipelines.FragmentShader, std::array{Sample(P.Input)});
					List.Draw({.VertexCount = 3});
				});
			};
			FRDGPassHandle Async;
			auto AddCompute = [&] {
				auto Params = Graph.AllocParameters<FSharedComputeParameters>();
				Params->Input = View;
				Params->Output = Graph.CreateUAV(Output, Whole);
				Async = Graph.AddPass("ComputeReader", ERDGPassType::Compute, Params,
					[&](FRHICommandListImmediate& List, const FSharedComputeParameters& P) {
						List.SetComputePipelineState(*Pipelines.Compute);
						List.SetShaderParameters(Pipelines.ComputeShader, std::array{Sample(P.Input), FRHIShaderParameterResource{
							.Resource = P.Output->GetRHI(), .SetIndex = 0, .BindingIndex = 1, .Type = ERHIBindingType::StorageImage}});
						List.Dispatch(4, 1, 1);
					});
				Graph.SetPassAsyncComputeEligible(Async);
			};
			if (bComputeFirst) AddCompute();
			else AddRaster();
			RDGTest::AddPass(Graph, "Unrelated", ERDGPassType::Graphics, RDGTest::FEmpty{});
			if (bComputeFirst) AddRaster();
			else AddCompute();

			VulkanRHI::FVulkanAliasImageAllocator Allocator;
			const FByteBuffer Patch(12, std::byte{197});
			if (bTerminal)
			{
				// Both reader prefixes reach Scratch, but the shared input still owes
				// its epilogue join. Only Scratch may give its memory to Successor.
				const auto Scratch = Graph.CreateTexture(Transient, "Scratch");
				const auto Successor = Graph.CreateTexture(Transient, "Successor");
				auto After = Graph.QueueTextureUpload(Scratch, 0, 0, {0, 0, 0, 0, 4, 1}, 16, Data);
				Graph.AddPassDependency(Async, After);
				Graph.QueueTextureUpload(Successor, 0, 0, {0, 0, 0, 0, 4, 1}, 16, Data);
			}
			else
			{
				// Full overwrites request discard and reject a shared interval.
				Graph.QueueTextureUpload(Source, 0, 0, {0, 0, 0, 0, 3, 1}, 12, Patch);
			}
			Graph.Execute(Commands, bTerminal ? &Allocator : nullptr);
			Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread, ERHISubmitFlags::SubmitToGPU);
			CheckSchedule(Graph, bComputeFirst, bTerminal);

			FByteBuffer Expected(Data.begin(), Data.end());
			FByteBuffer Actual;
			ASSERT_TRUE(Commands.ReadTexture2D(Color, 0, 0, Actual));
			EXPECT_EQ(Actual, Expected);
			for (size_t I = 0; I < Expected.size(); I += 4) std::swap(Expected[I], Expected[I + 2]);
			ASSERT_TRUE(Commands.ReadTexture2D(Storage, 0, 0, Actual));
			EXPECT_EQ(Actual, Expected);
			if (bTerminal)
			{
				const auto Capture = Graph.Capture();
				const auto& Plan = Capture.ExecutionPlan;
				ASSERT_EQ(Plan.AliasingHandoffs.size(), 1u);
				const auto& Alias = Plan.AliasingHandoffs.front();
				EXPECT_EQ(Capture.Resources.at(Alias.BeforeResource).Name, "Scratch");
				EXPECT_EQ(Capture.Resources.at(Alias.AfterResource).Name, "Successor");
				ASSERT_EQ(Capture.Resources.at(0).Name, "Input");
				EXPECT_TRUE(std::ranges::contains(Plan.EpilogueReleases, 0u));
				const auto Image = [&](uint32 Id) {
					return static_cast<VulkanRHI::FVulkanTexture*>(Allocator.Textures.at(Id).GetReference());
				};
				EXPECT_FALSE(Image(0)->SharesBackingAllocationWith(*Image(Alias.BeforeResource)));
				EXPECT_TRUE(Image(Alias.BeforeResource)->SharesBackingAllocationWith(*Image(Alias.AfterResource)));
				return;
			}
			Expected.assign(Data.begin(), Data.end());
			std::ranges::copy(Patch, Expected.begin());
			ASSERT_TRUE(Commands.ReadTexture2D(Input, 0, 0, Actual));
			EXPECT_EQ(Actual, Expected);
		}

		void Qualify(const char* Policy, bool bSync2)
		{
			const auto Directory = std::filesystem::path(DURIN_TEST_DATA_DIR);
			FShaderCompileOptions GraphicsOptions(VulkanShaderTarget);
			GraphicsOptions.EntryPoints = {"VertexMain", "FragmentMain"};
			GraphicsOptions.Frequencies = {EShaderFrequency::Vertex, EShaderFrequency::Fragment};
			const auto Graphics = FSlangShaderCompiler().Compile((Directory / "ComputeGraphicsInterop.slang").string(), GraphicsOptions);
			ASSERT_TRUE(Graphics) << FormatShaderCompilerErrors(Graphics.Errors);
			FShaderCompileOptions ComputeOptions(VulkanShaderTarget);
			ComputeOptions.EntryPoints = {"ComputeMain"};
			ComputeOptions.Frequencies = {EShaderFrequency::Compute};
			const auto Compute = FSlangShaderCompiler().Compile((Directory / "SharedReadCompute.slang").string(), ComputeOptions);
			ASSERT_TRUE(Compute) << FormatShaderCompilerErrors(Compute.Errors);
			ASSERT_EQ(Graphics.CompiledShaders.size(), 2u);
			ASSERT_EQ(Compute.CompiledShaders.size(), 1u);
			const auto& VS = Graphics.CompiledShaders[0];
			const auto& PS = Graphics.CompiledShaders[1];
			const auto& CS = Compute.CompiledShaders[0];
			Testing::FScopedEnvironmentVariable QueueOverride("DURIN_VULKAN_COMPUTE_QUEUE", Policy);
			Testing::FScopedEnvironmentVariable SyncOverride("DURIN_VULKAN_SYNCHRONIZATION2", bSync2 ? "" : "off");
			for (auto Mode : {ERHIExecutionMode::Inline, ERHIExecutionMode::Threaded})
			{
				Testing::FScopedRHIEnvironment Environment(ERHIBackend::Vulkan, Mode);
				const auto& Queues = GDynamicRHI->RHIGetQueueCapabilities();
				const bool bActualSync2 = GDynamicRHI->RHIGetCapabilities()->bSupportsSynchronization2;
				const auto GraphicsQueue = std::ranges::find(Queues.Queues, Queues.Graphics, &FRHIQueueInfo::Id);
				const auto ComputeQueue = std::ranges::find(Queues.Queues, Queues.Compute, &FRHIQueueInfo::Id);
				ASSERT_NE(GraphicsQueue, Queues.Queues.end());
				ASSERT_NE(ComputeQueue, Queues.Queues.end());
				std::printf("[RDG.SharedRead] policy=%s mode=%s sync2=%d graphics=%u/%u compute=%u/%u shared=%d validation=%d\n",
					Policy, Mode == ERHIExecutionMode::Inline ? "inline" : "threaded", bActualSync2,
					Queues.Graphics.Index, GraphicsQueue->OwnershipDomain, Queues.Compute.Index,
					ComputeQueue->OwnershipDomain, Queues.SupportsSharedResourceReads(), RHIValidation::IsEnabled());
				if (bSync2 && !bActualSync2) GTEST_SKIP() << "Synchronization2 unavailable";
				ASSERT_EQ(bActualSync2, bSync2);
				if (std::string_view(Policy) == "disabled") ASSERT_EQ(Queues.Graphics, Queues.Compute);
				else
				{
					if (!Queues.HasIndependentComputeQueue()) GTEST_SKIP() << "Unavailable compute topology: " << Policy;
					ASSERT_EQ(GraphicsQueue->OwnershipDomain == ComputeQueue->OwnershipDomain,
						std::string_view(Policy) == "same-family");
				}
				ASSERT_EQ(Queues.SupportsSharedResourceReads(), std::string_view(Policy) == "same-family");
				VulkanRHI::RunVulkanTestFrame([&] {
					auto Vertex = CreateShader(VS);
					auto Fragment = CreateShader(PS);
					auto Shader = CreateShader(CS);
					auto Declaration = GDynamicRHI->RHICreateVertexDeclaration({});
					ASSERT_TRUE(Vertex && Fragment && Shader && Declaration);
					FGraphicsPipelineStateInitializer Raster;
					Raster.BoundShaders = {Vertex, Fragment};
					Raster.VertexDeclaration = Declaration;
					const std::array Reflections{VS.Reflection, PS.Reflection};
					ASSERT_TRUE(BuildPipelineLayoutFromReflection(Reflections, Raster.PipelineLayout));
					Raster.RenderTargetLayout.NumColorRenderTargets = 1;
					auto& Color = Raster.RenderTargetLayout.ColorAttachments[0].RenderTarget;
					Color.Format = Format;
					Color.LoadAction = ERHIRenderTargetLoadAction::Clear;
					Color.StoreAction = ERHIRenderTargetStoreAction::Store;
					FComputePipelineStateInitializer Dispatch;
					Dispatch.ComputeShader = Shader;
					ASSERT_TRUE(BuildPipelineLayoutFromReflection(std::span(&CS.Reflection, 1), Dispatch.PipelineLayout));
					const FReaderPipelines Pipelines{
						GDynamicRHI->RHICreateGraphicsPipelineState("SharedRaster", Raster),
						GDynamicRHI->RHICreateComputePipelineState("SharedCompute", Dispatch), Fragment, Shader};
					ASSERT_TRUE(Pipelines.Raster && Pipelines.Compute);
					for (bool bComputeFirst : {false, true})
					{
						SCOPED_TRACE(bComputeFirst);
						RunGraph(Pipelines, bComputeFirst, false);
						if (Queues.SupportsSharedResourceReads())
							RunGraph(Pipelines, bComputeFirst, true);
					}
				});
			}
		}
	}

	TEST(FVulkanSharedReadTests, SameFamilySync2) { Qualify("same-family", true); }
	TEST(FVulkanSharedReadTests, DedicatedSync2) { Qualify("dedicated", true); }
	TEST(FVulkanSharedReadTests, CollapsedSync2) { Qualify("disabled", true); }
#if !DURIN_BUILD_SHIPPING
	TEST(FVulkanSharedReadTests, SameFamilyLegacy) { Qualify("same-family", false); }
	TEST(FVulkanSharedReadTests, DedicatedLegacy) { Qualify("dedicated", false); }
	TEST(FVulkanSharedReadTests, CollapsedLegacy) { Qualify("disabled", false); }
#endif
}
