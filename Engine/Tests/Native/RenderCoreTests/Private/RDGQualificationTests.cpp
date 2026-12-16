#include "../../RDGTestAccess.h"
#include "../../RDGTestParameters.h"
#include "RDG/RDG.h"
#include "RHICommandList.h"
#include "RDG/RDGParameterStruct.h"
#include "RDGParameterTestSupport.h"
#include "RDGCompileTestSupport.h"
#include <gtest/gtest.h>

namespace Durin
{
	namespace
	{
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
				.SetFlags(ETextureCreateFlags::RenderTargetable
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
			Builder.Configure({.bEnablePassCulling = true, .bMeasureTime = true});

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
				Builder.AddRasterPass("Scene.Shadow", Parameters,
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
				Builder.AddRasterPass("Scene.BasePass", Parameters,
					[](FRHICommandListImmediate&,
						const FRenderTargetBindingSlots&) {});
			}
			{
				auto Parameters = Builder.AllocParameters<FBaselineComputeParameters>();
				Parameters->Inputs[0] = FRDGTextureAccess{GBufferA, BaselineColorRange(),
					ERDGUse::Read, ERHIAccess::ComputeShaderRead};
				Parameters->Inputs[1] = FRDGTextureAccess{SceneDepth, BaselineDepthRange(),
					ERDGUse::Read, ERHIAccess::ComputeShaderRead};
				Parameters->Arguments = FRDGBufferAccess{CullArguments, 0, sizeof(FRHIDispatchIndirectArguments),
					ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite};
				Parameters->Visibility = FRDGBufferAccess{Visibility, 0, 1024,
					ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite};
				Builder.AddPass("Scene.Cull", ERDGPassType::Compute,
					Parameters,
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
				Builder.AddPass("Scene.AmbientOcclusion", ERDGPassType::Compute,
					Parameters,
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
				Builder.AddPass("Scene.AmbientOcclusion.Filter",
					ERDGPassType::Compute, Parameters,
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
				Builder.AddPass("Scene.Cloud", ERDGPassType::Compute,
					Parameters,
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
				Parameters->Arguments = {CullArguments, 0, sizeof(FRHIDispatchIndirectArguments),
					ERDGUse::Read, ERHIAccess::IndirectArgumentRead};
				Parameters->Visibility = FRDGBufferAccess{Visibility, 0, 1024,
					ERDGUse::Read, ERHIAccess::ComputeShaderRead};
				Parameters->Outputs[0] = FRDGTextureAccess{SceneColor,
					BaselineMipRange(0), ERDGUse::Write,
					ERHIAccess::ComputeShaderReadWrite, true};
				Builder.AddPass("Scene.Lighting", ERDGPassType::Compute,
					Parameters,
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
				Builder.AddPass("Scene.PostProcess", ERDGPassType::Compute,
					Parameters,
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
				Builder.AddPass("Scene.Final", ERDGPassType::Compute,
					Parameters,
					[](FRHICommandListImmediate&,
						const FBaselineComputeParameters&) {});
			}
			Builder.QueueTextureExtraction(Output, &OutputDestination,
				ERHIAccess::GraphicsShaderRead);
		}

		auto RecordBaselineRun(const FRDGCapture& Capture, uint32 Run,
			uint64 MedianMicroseconds, uint64 P95Microseconds) -> void
		{
			std::cout << std::format(
				"RHI_RDG_BASELINE workload=production_frame_shape,run={},median_us={},p95_us={},"
				"declared_passes={},scheduled_passes={},dependencies={},texture_transitions={},"
				"buffer_transitions={},authority=diagnostic\n",
				Run, MedianMicroseconds, P95Microseconds,
				Capture.Statistics.DeclaredPasses, Capture.Statistics.ScheduledPasses,
				Capture.Statistics.Dependencies, Capture.Statistics.TextureTransitions,
				Capture.Statistics.BufferTransitions);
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

	TEST(FRDGQualificationTests, ParameterTraversalStaysWithinFoundationBudget)
	{
		FRDGBuilder Builder;
		Builder.BeginCapture();
		const auto Started = std::chrono::steady_clock::now();
		auto Parameters = Builder.AllocParameters<FLargeBufferGraphParameters>();
		for (uint32 Index = 0; Index < Parameters->Buffers.size(); ++Index)
			Parameters->Buffers[Index] = {
				CreateTestWordBuffer(Builder, "Buffer." + std::to_string(Index)), 0, 4};
		const auto Pass = Builder.AddPass("LargeParameters", ERDGPassType::Graphics, Parameters, RDGTest::Noop);
		ASSERT_TRUE(Pass.IsValid());
		const auto DeclarationMicroseconds = std::chrono::duration_cast<
			std::chrono::microseconds>(std::chrono::steady_clock::now() - Started)
			.count();
		EXPECT_LT(DeclarationMicroseconds, 1'000'000);
		auto Result = FRDGBuilderTestAccessor::Compile(Builder);
		ASSERT_TRUE(Result.has_value()) << Result.error();
		EXPECT_EQ(Builder.Capture().Parameters.size(), 128u);
		EXPECT_LE(Builder.GetStatistics().CompileMicroseconds, 1'000'000u);
		EXPECT_EQ(Builder.Capture().Parameters.back().FieldPath,
			"FLargeBufferGraphParameters.Buffers[127]");
	}

	TEST(FRDGQualificationTests, ExecutionPlanIsDeterministicAndSyntheticCompileCostIsBounded)
	{
		auto CompileFixture = [](FRDGCapture* Capture = nullptr) {
			FRDGBuilder Builder;
			if (Capture) Builder.BeginCapture();
			Builder.Configure({.bMeasureTime = true});
			PopulateRDGSyntheticCompileGraph(Builder);
			const auto Result = FRDGBuilderTestAccessor::Compile(Builder);
			EXPECT_TRUE(Result.has_value()) << Result.error();
			if (Capture) *Capture = Builder.Capture();
			return Builder.GetStatistics().CompileMicroseconds;
		};
		FRDGCapture First;
		CompileFixture(&First);
		MeasureBaselineCompiles(*this, CompileFixture, "baseline", [](size_t Run, uint64 Median, uint64 P95) {
			std::cout << std::format(
				"RHI_RDG_BASELINE workload=synthetic_compile_128_passes,run={},median_us={},p95_us={},authority=diagnostic\n",
				Run, Median, P95);
		});

		FRDGCapture Second;
		CompileFixture(&Second);
		EXPECT_EQ(First.ExecutionPlan, Second.ExecutionPlan);
		EXPECT_LT(Second.Statistics.CompileMicroseconds, 250000u);
		EXPECT_EQ(First.Dependencies.size(), 127u);
	}

	TEST(FRDGQualificationTests, ProductionShapeCompileBaseline)
	{
		auto CompileFixture = [](FRDGCapture* Capture = nullptr) {
			FRDGBuilder Builder;
			if (Capture) Builder.BeginCapture();
			FTextureRHIRef OutputDestination;
			PopulateBaselineProductionGraph(Builder, OutputDestination);
			const auto Result = FRDGBuilderTestAccessor::Compile(Builder);
			EXPECT_TRUE(Result.has_value()) << Result.error();
			if (Capture) *Capture = Builder.Capture();
			return Builder.GetStatistics().CompileMicroseconds;
		};

		FRDGCapture First;
		CompileFixture(&First);
		MeasureBaselineCompiles(*this, CompileFixture, "production", [&](size_t Run, uint64 Median, uint64 P95) {
			RecordBaselineRun(First, static_cast<uint32>(Run), Median, P95);
		});

		// The declaration shape is the gate: a plan rewrite must not silently change
		// how many passes survive culling, how many edges exist, or how many
		// transitions the compiler emits.
		const auto DecisionFor = [&](std::string_view Name) {
			const auto Found = std::ranges::find_if(First.CullingDecisions,
				[&](const FRDGCullingDecision& Decision) {
					return Decision.Name == Name;
				});
			EXPECT_NE(Found, First.CullingDecisions.end()) << Name;
			return Found != First.CullingDecisions.end() && Found->bCulled;
		};
		// The declared-but-unread branch is the only culled pass. Every branch that
		// feeds the extracted output stays reachable through value dependencies.
		EXPECT_TRUE(DecisionFor("Scene.Cloud"));
		for (const char* Retained : {"Scene.Shadow", "Scene.BasePass", "Scene.Cull",
			"Scene.AmbientOcclusion", "Scene.AmbientOcclusion.Filter",
			"Scene.Lighting", "Scene.PostProcess", "Scene.Final", "RDG.Export"})
			EXPECT_FALSE(DecisionFor(Retained)) << Retained;

		EXPECT_EQ(First.Statistics.DeclaredPasses, 10u);
		EXPECT_EQ(First.Statistics.ScheduledPasses, 9u);
		EXPECT_EQ(First.Statistics.CulledPasses, 1u);
		EXPECT_EQ(First.Statistics.Dependencies, 10u);
		EXPECT_EQ(First.Statistics.TextureTransitions, 20u);
		EXPECT_EQ(First.Statistics.BufferTransitions, 4u);
		EXPECT_TRUE(First.bCompiled);
		const auto Color = std::ranges::find(First.Resources, "Scene.Color", &FRDGResourceCapture::Name);
		ASSERT_NE(Color, First.Resources.end());
		for (uint32 Mip : {0u, 1u})
		{
			EXPECT_EQ(std::ranges::count_if(First.Transitions, [&](const FRDGTransition& T) {
				return T.ResourceId == Color->ResourceId && T.TextureRange == BaselineMipRange(Mip)
					&& T.Before == ERHIAccess::ComputeShaderReadWrite && T.After == ERHIAccess::ComputeShaderRead
					&& !T.bFinal && !T.bDiscardContents;
			}), 1);
		}

		FRDGCapture Second;
		CompileFixture(&Second);
		EXPECT_EQ(First.ExecutionPlan, Second.ExecutionPlan);
	}
}
