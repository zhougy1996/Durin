#include "VulkanRHITestEnvironment.h"
#include "VulkanAliasImageAllocator.h"
#include "PCH.VulkanRHI.h"
#include "../../RDGTestParameters.h"
#include "NativeTestEnvironmentVariable.h"
#include "Backend/RHICompletionBackend.h"
#include "RHIContext.h"
#include "RDG/RDG.h"
#include "VulkanSharedReadParameters.h"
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
		using VulkanRHI::FSharedRasterParameters;
		using VulkanRHI::FSharedComputeParameters;

		constexpr FRHITextureSubresourceRange Whole{ERHITextureAspect::Color, 0, 1, 0, 1};
		constexpr auto Format = EPixelFormat::RGBA8_UNORM;

		auto CreateShader(const FShaderCode& Code) -> FShaderRHIRef
		{

			return GDynamicRHI->RHICreateShader(Code);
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
				Graph.AddPass("RasterReader", Params, ERDGPassFlags::Raster, [&](FRHICommandListImmediate& List, const FSharedRasterParameters& P) {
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
				Async = Graph.AddPass("ComputeReader", Params, ERDGPassFlags::AsyncCompute,
					[&](FRHICommandListImmediate& List, const FSharedComputeParameters& P) {
						List.SetComputePipelineState(*Pipelines.Compute);
						List.SetShaderParameters(Pipelines.ComputeShader, std::array{Sample(P.Input), FRHIShaderParameterResource{
							.Resource = P.Output->GetRHI(), .SetIndex = 0, .BindingIndex = 1, .Type = ERHIBindingType::StorageImage}});
						List.Dispatch(4, 1, 1);
					});
			};
			if (bComputeFirst) AddCompute();
			else AddRaster();
			RDGTest::AddPass(Graph, "Unrelated", RDGTest::FEmpty{}, ERDGPassFlags::Raster | ERDGPassFlags::SkipRenderPass | ERDGPassFlags::NeverCull);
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
				auto After = Graph.QueueTextureUpload(Scratch, 0, 0, {0, 0, 0, 0, 4, 1}, 16, Data, ERDGPassFlags::Copy | ERDGPassFlags::NeverCull);
				Graph.AddPassDependency(Async, After);
				Graph.QueueTextureUpload(Successor, 0, 0, {0, 0, 0, 0, 4, 1}, 16, Data, ERDGPassFlags::Copy | ERDGPassFlags::NeverCull);
			}
			else
			{
				// Full overwrites request discard and reject a shared interval.
				Graph.QueueTextureUpload(Source, 0, 0, {0, 0, 0, 0, 3, 1}, 12, Patch);
			}
			Graph.Execute(Commands, bTerminal ? &Allocator : nullptr);
			Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread, ERHISubmitFlags::SubmitToGPU);

			FByteBuffer Expected(Data.begin(), Data.end());
			FByteBuffer Actual;
			ASSERT_TRUE(Commands.ReadTexture2D(Color, 0, 0, Actual));
			EXPECT_EQ(Actual, Expected);
			for (size_t I = 0; I < Expected.size(); I += 4) std::swap(Expected[I], Expected[I + 2]);
			ASSERT_TRUE(Commands.ReadTexture2D(Storage, 0, 0, Actual));
			EXPECT_EQ(Actual, Expected);
			if (bTerminal) return;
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
			const auto& VS = Graphics.CompiledShaders[0].GetShaderCode();
			const auto& PS = Graphics.CompiledShaders[1].GetShaderCode();
			const auto& CS = Compute.CompiledShaders[0].GetShaderCode();
			Testing::FScopedEnvironmentVariable QueueOverride("DURIN_VULKAN_COMPUTE_QUEUE", Policy);
			Testing::FScopedEnvironmentVariable SyncOverride("DURIN_VULKAN_SYNCHRONIZATION2", bSync2 ? "" : "off");
			for (auto Mode : {ERHIExecutionMode::Inline, ERHIExecutionMode::Threaded})
			{
				Testing::FScopedRHIEnvironment Environment(Mode);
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
					Raster.RenderTargetLayout.NumColorRenderTargets = 1;
					auto& Color = Raster.RenderTargetLayout.ColorAttachments[0].RenderTarget;
					Color.Format = Format;
					Color.LoadAction = ERHIRenderTargetLoadAction::Clear;
					Color.StoreAction = ERHIRenderTargetStoreAction::Store;
					FComputePipelineStateInitializer Dispatch;
					Dispatch.ComputeShader = Shader;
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
