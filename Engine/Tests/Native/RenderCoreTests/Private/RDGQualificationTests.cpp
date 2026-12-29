#include "RDGTestAllocator.h"
#include "RDG/RDG.h"
#include "RHICommandList.h"
#include "RDG/RDGParameterStruct.h"
#include "../../RDGTestParameters.h"
#include "../../RDGBarrierTestSupport.h"
#include "NativeTestEnvironments.h"
#include "NativeTaskEnvironment.h"
#include <gtest/gtest.h>

namespace Durin::Testing
{
	static TTestEnvironments<FProductionTaskEnvironment> Environments;
}

namespace Durin
{
	namespace
	{
		void ExecuteBaseline(FRDGBuilder& Builder)
		{
			struct FContext final : FBarrierRecordingContext
			{
				void RHIBeginRenderPass(const FRHIRenderPassInfo&, FName) override {}
				void RHIEndRenderPass() override {}
				void RHITransition(std::span<const FRHITransitionInfo>) override {}
			};

			FContext Backend;
			FRHICommandListExecutor Executor(Backend);
			RDGTest::FTestRDGAllocator Allocator;
			auto& Commands = Executor.GetImmediateCommandList();
			Builder.Execute(Commands, &Allocator);
			Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
		}

		auto PopulateRDGSyntheticCompileGraph(FRDGBuilder& Builder) -> void
		{
			static const auto Buffer = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create(
				"Fixture", 512, 4, EBufferUsageFlags::UnorderedAccess));
			const auto Work = Builder.CreateBuffer({.Buffer = Buffer->GetDesc()}, "Fixture");
			for (uint32 Index = 0; Index < 128; ++Index)
			{
				RDGTest::AddPass(Builder, "Pass" + std::to_string(Index),
					RDGTest::FBuffer{{Work, ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, Index == 0}}, ERDGPassFlags::Compute | ERDGPassFlags::NeverCull);
			}
		}

		BEGIN_RDG_PARAMETERS(FBaselineComputeParameters)
			RDG_PARAMETER_FIELD(Inputs, (std::array<FRDGTextureAccess, 6>), MakeRDGTextureAccessMetadata)
			RDG_PARAMETER_FIELD(Outputs, (std::array<FRDGTextureAccess, 2>), MakeRDGTextureAccessMetadata)
			RDG_PARAMETER_FIELD(Arguments, (FRDGBufferAccess), MakeRDGBufferAccessMetadata)
			RDG_PARAMETER_FIELD(Visibility, (FRDGBufferAccess), MakeRDGBufferAccessMetadata)
		END_RDG_PARAMETERS();

		DEFINE_RDG_PARAMETERS(FBaselineComputeParameters)

		auto BaselineColorRange() -> FRHITextureSubresourceRange
		{
			return {ERHITextureAspect::Color, 0, 1, 0, 1};
		}

		auto BaselineMipRange(uint32 Mip) -> FRHITextureSubresourceRange
		{
			return {ERHITextureAspect::Color, Mip, 1, 0, 1};
		}

		auto BaselineDepthRange() -> FRHITextureSubresourceRange
		{
			return {ERHITextureAspect::Depth, 0, 1, 0, 1};
		}

		auto BaselineColorDesc(const char* Name, EPixelFormat Format, uint8 Mips = 1)
			-> FRDGTextureDesc
		{
			return {.Texture = FRHITextureCreateDesc::Create2D(
				Name, 1920, 1080, Format)
				.SetNumMips(Mips)
				.SetFlags(ETextureCreateFlags::RenderTargetable
					| ETextureCreateFlags::ShaderResource
					| ETextureCreateFlags::SourceCopy
					| ETextureCreateFlags::DestinationCopy
					| ETextureCreateFlags::Storage)};
		}

		auto BaselineDepthDesc(const char* Name) -> FRDGTextureDesc
		{
			return {.Texture = FRHITextureCreateDesc::Create2D(
				Name, 1920, 1080, EPixelFormat::D32)
				.SetFlags(ETextureCreateFlags::DepthStencilTargetable
					| ETextureCreateFlags::ShaderResource
					| ETextureCreateFlags::SourceCopy
					| ETextureCreateFlags::DestinationCopy)};
		}

		auto BaselineBufferDesc(uint32 Size, uint32 Stride,
			EBufferUsageFlags ExtraUsage = EBufferUsageFlags::None) -> FRDGBufferDesc
		{
			return {.Buffer = FRHIBufferDesc(Size, Stride,
				EBufferUsageFlags::StructuredBuffer
					| EBufferUsageFlags::UnorderedAccess
					| EBufferUsageFlags::ShaderResource
					| EBufferUsageFlags::DestinationCopy | ExtraUsage)};
		}

		// Mirrors the declaration shape of one deferred production frame: raster
		// base and shadow boundaries, chained compute features, GPU culling buffers,
		// culling of a declared-but-unread branch and a terminal extraction.
		auto PopulateBaselineProductionGraph(FRDGBuilder& Builder,
			FTextureRHIRef& OutputDestination) -> void
		{
			Builder.BeginTiming();

			const auto Shadow = Builder.CreateTexture(
				BaselineDepthDesc("Scene.Shadow"), "Scene.Shadow");
			const auto GBufferA = Builder.CreateTexture(
				BaselineColorDesc("Scene.GBufferA", EPixelFormat::RGBA8_UNORM),
				"Scene.GBufferA");
			const auto GBufferB = Builder.CreateTexture(
				BaselineColorDesc("Scene.GBufferB", EPixelFormat::RGBA8_UNORM),
				"Scene.GBufferB");
			const auto GBufferC = Builder.CreateTexture(
				BaselineColorDesc("Scene.GBufferC", EPixelFormat::RGBA8_UNORM),
				"Scene.GBufferC");
			const auto SceneDepth = Builder.CreateTexture(
				BaselineDepthDesc("Scene.Depth"), "Scene.Depth");
			const auto AmbientOcclusion = Builder.CreateTexture(
				BaselineColorDesc("Scene.AmbientOcclusion", EPixelFormat::R8_UNORM),
				"Scene.AmbientOcclusion");
			const auto FilteredOcclusion = Builder.CreateTexture(
				BaselineColorDesc("Scene.AmbientOcclusion.Filtered", EPixelFormat::R8_UNORM),
				"Scene.AmbientOcclusion.Filtered");
			const auto Cloud = Builder.CreateTexture(
				BaselineColorDesc("Scene.Cloud", EPixelFormat::RGBA16_FLOAT),
				"Scene.Cloud");
			const auto SceneColor = Builder.CreateTexture(
				BaselineColorDesc("Scene.Color", EPixelFormat::RGBA16_FLOAT, 2),
				"Scene.Color");
			const auto Output = Builder.CreateTexture(
				BaselineColorDesc("Scene.Output", EPixelFormat::RGBA16_FLOAT),
				"Scene.Output");
			const auto CullArguments = Builder.CreateBuffer(
				BaselineBufferDesc(sizeof(FRHIDispatchIndirectArguments), 4, EBufferUsageFlags::DrawIndirect), "Scene.CullArguments");
			const auto Visibility = Builder.CreateBuffer(
				BaselineBufferDesc(1024, 4), "Scene.Visibility");

			{
				auto Parameters = Builder.AllocParameters<FRenderTargetBindingSlots>();
				Parameters->DepthStencil = {Shadow, BaselineDepthRange(),
					ERHIRenderTargetLoadAction::Clear,
					ERHIRenderTargetStoreAction::Store,
					ERHIAccess::DepthStencilReadWrite};
				Builder.AddPass("Scene.Shadow", Parameters, ERDGPassFlags::Raster,
					[](FRHICommandListImmediate&,
						const FRenderTargetBindingSlots&) {});
			}
			{
				auto Parameters = Builder.AllocParameters<FRenderTargetBindingSlots>();
				Parameters->Output[0] = {GBufferA, BaselineColorRange(), ERHIRenderTargetLoadAction::Clear};
				Parameters->Output[1] = {GBufferB, BaselineColorRange(), ERHIRenderTargetLoadAction::Clear};
				Parameters->Output[2] = {GBufferC, BaselineColorRange(), ERHIRenderTargetLoadAction::Clear};
				Parameters->DepthStencil = {SceneDepth, BaselineDepthRange(),
					ERHIRenderTargetLoadAction::Clear,
					ERHIRenderTargetStoreAction::Store,
					ERHIAccess::DepthStencilReadWrite};
				Builder.AddPass("Scene.BasePass", Parameters, ERDGPassFlags::Raster,
					[](FRHICommandListImmediate&,
						const FRenderTargetBindingSlots&) {});
			}
			{
				auto Parameters = Builder.AllocParameters<FBaselineComputeParameters>();
				Parameters->Inputs[0] = FRDGTextureAccess{GBufferA, BaselineColorRange(),
					ERDGUse::Read, ERHIAccess::ComputeShaderRead};
				Parameters->Inputs[1] = FRDGTextureAccess{SceneDepth, BaselineDepthRange(),
					ERDGUse::Read, ERHIAccess::ComputeShaderRead};
				Parameters->Arguments = FRDGBufferAccess{CullArguments, ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite};
				Parameters->Visibility = FRDGBufferAccess{Visibility, ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite};
				Builder.AddPass("Scene.Cull",
					Parameters, ERDGPassFlags::Compute,
					[](FRHICommandList&,
						const FBaselineComputeParameters&) {});
			}
			{
				auto Parameters = Builder.AllocParameters<FBaselineComputeParameters>();
				Parameters->Inputs[0] = FRDGTextureAccess{GBufferB, BaselineColorRange(),
					ERDGUse::Read, ERHIAccess::ComputeShaderRead};
				Parameters->Inputs[1] = FRDGTextureAccess{SceneDepth, BaselineDepthRange(),
					ERDGUse::Read, ERHIAccess::ComputeShaderRead};
				Parameters->Outputs[0] = FRDGTextureAccess{AmbientOcclusion,
					BaselineColorRange(), ERDGUse::Write,
					ERHIAccess::ComputeShaderReadWrite, true};
				Builder.AddPass("Scene.AmbientOcclusion",
					Parameters, ERDGPassFlags::Compute,
					[](FRHICommandListImmediate&,
						const FBaselineComputeParameters&) {});
			}
			{
				auto Parameters = Builder.AllocParameters<FBaselineComputeParameters>();
				Parameters->Inputs[0] = FRDGTextureAccess{AmbientOcclusion,
					BaselineColorRange(), ERDGUse::Read,
					ERHIAccess::ComputeShaderRead};
				Parameters->Outputs[0] = FRDGTextureAccess{FilteredOcclusion,
					BaselineColorRange(), ERDGUse::Write,
					ERHIAccess::ComputeShaderReadWrite, true};
				Builder.AddPass("Scene.AmbientOcclusion.Filter", Parameters, ERDGPassFlags::Compute,
					[](FRHICommandListImmediate&,
						const FBaselineComputeParameters&) {});
			}
			{
				// Declared but never read: retained only when something consumes it,
				// so culling must remove this pass from the scheduled sequence.
				auto Parameters = Builder.AllocParameters<FBaselineComputeParameters>();
				Parameters->Inputs[0] = FRDGTextureAccess{SceneDepth, BaselineDepthRange(),
					ERDGUse::Read, ERHIAccess::ComputeShaderRead};
				Parameters->Outputs[0] = FRDGTextureAccess{Cloud, BaselineColorRange(),
					ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true};
				Builder.AddPass("Scene.Cloud",
					Parameters, ERDGPassFlags::Compute,
					[](FRHICommandListImmediate&,
						const FBaselineComputeParameters&) {});
			}
			{
				auto Parameters = Builder.AllocParameters<FBaselineComputeParameters>();
				Parameters->Inputs[0] = FRDGTextureAccess{GBufferA, BaselineColorRange(),
					ERDGUse::Read, ERHIAccess::ComputeShaderRead};
				Parameters->Inputs[1] = FRDGTextureAccess{GBufferB, BaselineColorRange(),
					ERDGUse::Read, ERHIAccess::ComputeShaderRead};
				Parameters->Inputs[2] = FRDGTextureAccess{GBufferC, BaselineColorRange(),
					ERDGUse::Read, ERHIAccess::ComputeShaderRead};
				Parameters->Inputs[3] = FRDGTextureAccess{SceneDepth, BaselineDepthRange(),
					ERDGUse::Read, ERHIAccess::ComputeShaderRead};
				Parameters->Inputs[4] = FRDGTextureAccess{FilteredOcclusion,
					BaselineColorRange(), ERDGUse::Read,
					ERHIAccess::ComputeShaderRead};
				// Sampled depth keeps the shadow branch reachable through a
				// depth-aspect read rather than an attachment binding.
				Parameters->Inputs[5] = FRDGTextureAccess{Shadow, BaselineDepthRange(),
					ERDGUse::Read, ERHIAccess::ComputeShaderRead};
				Parameters->Arguments = {CullArguments, ERDGUse::Read, ERHIAccess::IndirectArgumentRead};
				Parameters->Visibility = FRDGBufferAccess{Visibility, ERDGUse::Read, ERHIAccess::ComputeShaderRead};
				Parameters->Outputs[0] = FRDGTextureAccess{SceneColor,
					BaselineMipRange(0), ERDGUse::Write,
					ERHIAccess::ComputeShaderReadWrite, true};
				Builder.AddPass("Scene.Lighting",
					Parameters, ERDGPassFlags::Compute,
					[](FRHICommandList&,
						const FBaselineComputeParameters&) {});
			}
			{
				auto Parameters = Builder.AllocParameters<FBaselineComputeParameters>();
				Parameters->Inputs[0] = FRDGTextureAccess{SceneColor,
					BaselineMipRange(0), ERDGUse::Read,
					ERHIAccess::ComputeShaderRead};
				Parameters->Outputs[0] = FRDGTextureAccess{SceneColor,
					BaselineMipRange(1), ERDGUse::Write,
					ERHIAccess::ComputeShaderReadWrite, true};
				Builder.AddPass("Scene.PostProcess",
					Parameters, ERDGPassFlags::Compute,
					[](FRHICommandListImmediate&,
						const FBaselineComputeParameters&) {});
			}
			{
				auto Parameters = Builder.AllocParameters<FBaselineComputeParameters>();
				Parameters->Inputs[0] = FRDGTextureAccess{SceneColor,
					BaselineMipRange(1), ERDGUse::Read,
					ERHIAccess::ComputeShaderRead};
				Parameters->Outputs[0] = FRDGTextureAccess{Output,
					BaselineColorRange(), ERDGUse::Write,
					ERHIAccess::ComputeShaderReadWrite, true};
				Builder.AddPass("Scene.Final",
					Parameters, ERDGPassFlags::Compute,
					[](FRHICommandListImmediate&,
						const FBaselineComputeParameters&) {});
			}
			Builder.QueueTextureExtraction(Output, &OutputDestination,
				ERHIAccess::GraphicsShaderRead);
		}

		template <typename TestType, typename FixtureType, typename ReportType>
		auto MeasureBaselineCompiles(TestType& Test, FixtureType&& CompileFixture,
			std::string_view Prefix, ReportType Report) -> void
		{
			constexpr size_t WarmupCompiles = 30;
			constexpr size_t MeasuredCompiles = 120;
			constexpr size_t Runs = 3;
			for (size_t Index = 0; Index < WarmupCompiles; ++Index)
				CompileFixture();
			for (size_t Run = 0; Run < Runs; ++Run)
			{
				std::array<uint64, MeasuredCompiles> Samples{};
				for (auto& Sample : Samples) Sample = CompileFixture();
				std::ranges::sort(Samples);
				const uint64 Median = (Samples[MeasuredCompiles / 2 - 1] + Samples[MeasuredCompiles / 2]) / 2;
				const uint64 P95 = Samples[(MeasuredCompiles * 95 + 99) / 100 - 1];
				EXPECT_GT(Median, 0u);
				Test.RecordProperty(std::format("{}_run_{}_median_us", Prefix, Run + 1), Median);
				Test.RecordProperty(std::format("{}_run_{}_p95_us", Prefix, Run + 1), P95);
				Report(Run + 1, Median, P95);
			}
			Test.RecordProperty(std::format("{}_warmup_compiles", Prefix), WarmupCompiles);
			Test.RecordProperty(std::format("{}_measured_compiles", Prefix), MeasuredCompiles);
			Test.RecordProperty(std::format("{}_runs", Prefix), Runs);
			Test.RecordProperty(std::format("{}_authority", Prefix), "diagnostic");
		}
	}

	TEST(FRDGQualificationTests, SyntheticCompileBaseline)
	{
		auto CompileFixture = []() {
			FRDGBuilder Builder;
			Builder.BeginTiming();
			PopulateRDGSyntheticCompileGraph(Builder);
			ExecuteBaseline(Builder);
			return Builder.GetTiming().CompileMicroseconds;
		};
		MeasureBaselineCompiles(*this, CompileFixture, "baseline", [](size_t Run, uint64 Median, uint64 P95) {
			std::cout << std::format(
				"RHI_RDG_BASELINE workload=synthetic_compile_128_passes,run={},median_us={},p95_us={},authority=diagnostic\n",
				Run, Median, P95);
		});
	}

	TEST(FRDGQualificationTests, ProductionShapeCompileBaseline)
	{
		auto CompileFixture = []() {
			FRDGBuilder Builder;
			FTextureRHIRef OutputDestination;
			PopulateBaselineProductionGraph(Builder, OutputDestination);
			ExecuteBaseline(Builder);
			EXPECT_TRUE(OutputDestination);
			return Builder.GetTiming().CompileMicroseconds;
		};

		MeasureBaselineCompiles(*this, CompileFixture, "production", [](size_t Run, uint64 Median, uint64 P95) {
			std::cout << std::format(
				"RHI_RDG_BASELINE workload=production_frame_shape,run={},median_us={},p95_us={},authority=diagnostic\n",
				Run, Median, P95);
		});
	}
}
