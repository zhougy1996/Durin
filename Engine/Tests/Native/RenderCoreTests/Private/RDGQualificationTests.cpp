#include "../../RDGTestAccess.h"
#include "RDG/RDG.h"
#include "RDG/RDGParameterStruct.h"
#include "RDGParameterTestSupport.h"
#include "RDGCompileTestSupport.h"
#include <gtest/gtest.h>

namespace Durin
{
	namespace
	{
		// One CPU-authored result carried across compute passes. Values exercise the
		// same value versions, culling closure and recording prerequisites as
		// production graphs without requiring a device.
		struct FBaselineCullResult final
		{
			uint32 VisibleInstances = 0;
		};

		#define DURIN_BASELINE_DEPTH_FIELDS(Field) \
			Field(Depth, (FRDGDepthStencilAttachmentBinding), MakeRDGDepthStencilAttachmentBindingMetadata)
		DURIN_DECLARE_RDG_PARAMETERS(FBaselineDepthParameters, , DURIN_BASELINE_DEPTH_FIELDS);
		#undef DURIN_BASELINE_DEPTH_FIELDS

		#define DURIN_BASELINE_BASE_FIELDS(Field) \
			Field(Colors, (std::array<std::optional<FRDGColorAttachmentParameter>, 3>), MakeRDGAttachmentMetadata, \
				ERHIRenderTargetLoadAction::Clear, ERHIRenderTargetStoreAction::Store) \
			Field(Depth, (FRDGDepthStencilAttachmentBinding), MakeRDGDepthStencilAttachmentBindingMetadata)
		DURIN_DECLARE_RDG_PARAMETERS(FBaselineBaseParameters, , DURIN_BASELINE_BASE_FIELDS);
		#undef DURIN_BASELINE_BASE_FIELDS

		#define DURIN_BASELINE_COMPUTE_FIELDS(Field) \
			Field(Inputs, (std::array<std::optional<FRDGTextureAccess>, 6>), MakeRDGTextureAccessMetadata) \
			Field(Outputs, (std::array<std::optional<FRDGTextureAccess>, 2>), MakeRDGTextureAccessMetadata) \
			Field(Arguments, (std::optional<FRDGBufferAccess>), MakeRDGBufferAccessMetadata) \
			Field(Visibility, (std::optional<FRDGBufferAccess>), MakeRDGBufferAccessMetadata) \
			Field(CullWrite, (std::optional<TRDGValueWrite<FBaselineCullResult>>), MakeRDGValueFieldMetadata) \
			Field(CullRead, (std::optional<TRDGValueRead<FBaselineCullResult>>), MakeRDGValueFieldMetadata)
		DURIN_DECLARE_RDG_PARAMETERS(FBaselineComputeParameters, , DURIN_BASELINE_COMPUTE_FIELDS);
		#undef DURIN_BASELINE_COMPUTE_FIELDS

		DURIN_DEFINE_RDG_PARAMETERS(FBaselineDepthParameters)
		DURIN_DEFINE_RDG_PARAMETERS(FBaselineBaseParameters)
		DURIN_DEFINE_RDG_PARAMETERS(FBaselineComputeParameters)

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

		auto BaselineBufferDesc(uint32 Size, uint32 Stride) -> FRDGBufferDesc
		{
			return {.Buffer = FRHIBufferDesc(Size, Stride,
				EBufferUsageFlags::StructuredBuffer
					| EBufferUsageFlags::UnorderedAccess
					| EBufferUsageFlags::ShaderResource
					| EBufferUsageFlags::DestinationCopy)};
		}

		// Mirrors the declaration shape of one deferred production frame: raster
		// base and shadow boundaries, chained compute features, a cross-pass typed
		// value, culling of a declared-but-unread branch and a terminal extraction.
		auto PopulateBaselineProductionGraph(FRDGBuilder& Builder,
			FTextureRHIRef& OutputDestination) -> void
		{
			Builder.EnablePassCulling();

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
				BaselineBufferDesc(512, 4), "Scene.CullArguments");
			const auto Visibility = Builder.CreateBuffer(
				BaselineBufferDesc(1024, 4), "Scene.Visibility");
			const auto CullValue = Builder.CreateValue<FBaselineCullResult>(
				"Scene.CullValue", "baseline-cull-result");

			{
				auto Parameters = Builder.AllocParameters<FBaselineDepthParameters>();
				Parameters->Depth = {Shadow, BaselineDepthRange(),
					ERHIRenderTargetLoadAction::Clear,
					ERHIRenderTargetStoreAction::Store,
					ERHIAccess::DepthStencilReadWrite};
				Builder.AddRasterPass("Scene.Shadow", std::move(Parameters),
					[](FRHICommandListImmediate&,
						const FBaselineDepthParameters&,
						const FRDGParameterResolver&) {});
			}
			{
				auto Parameters = Builder.AllocParameters<FBaselineBaseParameters>();
				Parameters->Colors[0] = FRDGColorAttachmentParameter{GBufferA, BaselineColorRange()};
				Parameters->Colors[1] = FRDGColorAttachmentParameter{GBufferB, BaselineColorRange()};
				Parameters->Colors[2] = FRDGColorAttachmentParameter{GBufferC, BaselineColorRange()};
				Parameters->Depth = {SceneDepth, BaselineDepthRange(),
					ERHIRenderTargetLoadAction::Clear,
					ERHIRenderTargetStoreAction::Store,
					ERHIAccess::DepthStencilReadWrite};
				Builder.AddRasterPass("Scene.BasePass", std::move(Parameters),
					[](FRHICommandListImmediate&,
						const FBaselineBaseParameters&,
						const FRDGParameterResolver&) {});
			}
			{
				auto Parameters = Builder.AllocParameters<FBaselineComputeParameters>();
				Parameters->Inputs[0] = FRDGTextureAccess{GBufferA, BaselineColorRange(),
					ERDGUse::Read, ERHIAccess::ComputeShaderRead};
				Parameters->Inputs[1] = FRDGTextureAccess{SceneDepth, BaselineDepthRange(),
					ERDGUse::Read, ERHIAccess::ComputeShaderRead};
				Parameters->Arguments = FRDGBufferAccess{CullArguments, 0, 512,
					ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite};
				Parameters->Visibility = FRDGBufferAccess{Visibility, 0, 1024,
					ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite};
				Parameters->CullWrite = TRDGValueWrite<FBaselineCullResult>{CullValue};
				Builder.AddPass("Scene.Cull", ERDGPassType::Compute,
					std::move(Parameters),
					[](FRHICommandListImmediate&,
						const FBaselineComputeParameters&,
						const FRDGParameterResolver&) {});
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
					std::move(Parameters),
					[](FRHICommandListImmediate&,
						const FBaselineComputeParameters&,
						const FRDGParameterResolver&) {});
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
					ERDGPassType::Compute, std::move(Parameters),
					[](FRHICommandListImmediate&,
						const FBaselineComputeParameters&,
						const FRDGParameterResolver&) {});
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
					std::move(Parameters),
					[](FRHICommandListImmediate&,
						const FBaselineComputeParameters&,
						const FRDGParameterResolver&) {});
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
				Parameters->Visibility = FRDGBufferAccess{Visibility, 0, 1024,
					ERDGUse::Read, ERHIAccess::ComputeShaderRead};
				Parameters->CullRead = TRDGValueRead<FBaselineCullResult>{CullValue};
				Parameters->Outputs[0] = FRDGTextureAccess{SceneColor,
					BaselineMipRange(0), ERDGUse::Write,
					ERHIAccess::ComputeShaderReadWrite, true};
				Builder.AddPass("Scene.Lighting", ERDGPassType::Compute,
					std::move(Parameters),
					[](FRHICommandListImmediate&,
						const FBaselineComputeParameters&,
						const FRDGParameterResolver&) {});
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
					std::move(Parameters),
					[](FRHICommandListImmediate&,
						const FBaselineComputeParameters&,
						const FRDGParameterResolver&) {});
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
					std::move(Parameters),
					[](FRHICommandListImmediate&,
						const FBaselineComputeParameters&,
						const FRDGParameterResolver&) {});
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

		template <typename TestType, typename FixtureType>
		auto MeasureBaselineCompiles(TestType& Test, FixtureType&& CompileFixture,
			FRDGCapture& FirstCapture, uint64& FirstMedian, uint64& FirstP95,
			uint64& FirstWorstP95, uint32& FirstRun) -> void
		{
			constexpr size_t WarmupCompiles = 30;
			constexpr size_t MeasuredCompiles = 120;
			constexpr size_t Runs = 3;
			for (size_t Index = 0; Index < WarmupCompiles; ++Index)
				CompileFixture();
			for (size_t Run = 0; Run < Runs; ++Run)
			{
				std::array<uint64, MeasuredCompiles> Samples{};
				for (size_t Index = 0; Index < MeasuredCompiles; ++Index)
				{
					auto Capture = CompileFixture();
					if (Run == 0 && Index == 0)
						FirstCapture = std::move(Capture);
					Samples[Index] = Capture.Statistics.CompileMicroseconds;
				}
				std::ranges::sort(Samples);
				const uint64 Median = (Samples[59] + Samples[60]) / 2;
				const uint64 P95 = Samples[113];
				if (Run == 0)
				{
					FirstMedian = Median;
					FirstP95 = P95;
					FirstWorstP95 = P95;
					FirstRun = 1;
				}
				else FirstWorstP95 = std::max(FirstWorstP95, P95);
				Test.RecordProperty(std::format("production_run_{}_median_us", Run + 1), Median);
				Test.RecordProperty(std::format("production_run_{}_p95_us", Run + 1), P95);
				RecordBaselineRun(FirstCapture, static_cast<uint32>(Run + 1), Median, P95);
			}
			Test.RecordProperty("production_warmup_compiles", static_cast<uint64>(WarmupCompiles));
			Test.RecordProperty("production_measured_compiles", static_cast<uint64>(MeasuredCompiles));
			Test.RecordProperty("production_runs", static_cast<uint64>(Runs));
			Test.RecordProperty("production_authority", "diagnostic");
		}
	}

	TEST(FRDGQualificationTests, ParameterTraversalStaysWithinFoundationBudget)
	{
		FRDGBuilder Builder;
		Builder.SetBudget({.MaxCompileMicroseconds = 1'000'000});
		const auto Started = std::chrono::steady_clock::now();
		auto Parameters = Builder.AllocParameters<FLargeTokenGraphParameters>();
		for (uint32 Index = 0; Index < Parameters->Tokens.size(); ++Index)
			Parameters->Tokens[Index] = {
				Builder.CreateToken("Token." + std::to_string(Index))};
		const auto Pass = FRDGBuilderTestAccessor::AddPass(Builder, "LargeParameters",
			ERDGPassType::Graphics, std::move(Parameters));
		ASSERT_TRUE(Pass.IsValid());
		const auto DeclarationMicroseconds = std::chrono::duration_cast<
			std::chrono::microseconds>(std::chrono::steady_clock::now() - Started)
			.count();
		EXPECT_LT(DeclarationMicroseconds, 1'000'000);
		auto Result = FRDGBuilderTestAccessor::Compile(Builder);
		ASSERT_TRUE(Result.has_value()) << ToString(Result.error());
		EXPECT_EQ(Builder.Capture().Uses.size(), 128u);
		EXPECT_FALSE(Builder.GetStatistics().bCompileBudgetExceeded);
		EXPECT_EQ(Builder.Capture().Uses.back().ParameterPath,
			"FLargeTokenGraphParameters.Tokens[127]");
	}

	TEST(FRDGQualificationTests, DumpIsDeterministicAndSyntheticCompileCostIsBounded)
	{
		auto CompileFixture = [] {
			FRDGBuilder Builder;
			PopulateRDGSyntheticCompileGraph(Builder);
			const auto Result = FRDGBuilderTestAccessor::Compile(Builder);
			EXPECT_TRUE(Result.has_value()) << ToString(Result.error());
			return Builder.Capture();
		};
		constexpr size_t WarmupCompiles = 30;
		constexpr size_t MeasuredCompiles = 120;
		constexpr size_t Runs = 3;
		for (size_t Index = 0; Index < WarmupCompiles; ++Index)
			CompileFixture();

		std::array<uint64, Runs> Medians{};
		std::array<uint64, Runs> P95s{};
		FRDGCapture First;
		for (size_t Run = 0; Run < Runs; ++Run)
		{
			std::array<uint64, MeasuredCompiles> Samples{};
			for (size_t Index = 0; Index < MeasuredCompiles; ++Index)
			{
				auto Capture = CompileFixture();
				if (Run == 0 && Index == 0)
					First = Capture;
				Samples[Index] = Capture.Statistics.CompileMicroseconds;
			}
			std::ranges::sort(Samples);
			Medians[Run] = (Samples[59] + Samples[60]) / 2;
			P95s[Run] = Samples[113];
			RecordProperty(std::format("baseline_run_{}_median_us", Run + 1), Medians[Run]);
			RecordProperty(std::format("baseline_run_{}_p95_us", Run + 1), P95s[Run]);
			std::cout << std::format(
				"RHI_RDG_BASELINE workload=synthetic_compile_128_passes,run={},median_us={},p95_us={},authority=diagnostic\n",
				Run + 1, Medians[Run], P95s[Run]);
		}
		RecordProperty("baseline_warmup_compiles", WarmupCompiles);
		RecordProperty("baseline_measured_compiles", MeasuredCompiles);
		RecordProperty("baseline_runs", Runs);
		RecordProperty("baseline_authority", "diagnostic");

		auto Second = CompileFixture();
		EXPECT_EQ(First.Dump, Second.Dump);
		EXPECT_LT(Second.Statistics.CompileMicroseconds, 250000u);
		EXPECT_EQ(First.Dependencies.size(), 127u);
	}

	TEST(FRDGQualificationTests, ProductionShapeCompileBaseline)
	{
		auto CompileFixture = [] {
			FRDGBuilder Builder;
			FTextureRHIRef OutputDestination;
			PopulateBaselineProductionGraph(Builder, OutputDestination);
			const auto Result = FRDGBuilderTestAccessor::Compile(Builder);
			EXPECT_TRUE(Result.has_value()) << ToString(Result.error());
			return Builder.Capture();
		};

		FRDGCapture First;
		uint64 FirstMedian = 0, FirstP95 = 0, WorstP95 = 0;
		uint32 FirstRun = 0;
		MeasureBaselineCompiles(*this, CompileFixture, First, FirstMedian, FirstP95,
			WorstP95, FirstRun);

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
		EXPECT_EQ(First.Statistics.BufferTransitions, 3u);
		EXPECT_FALSE(First.Statistics.IsStructuralRegressionBudgetExceeded());
		EXPECT_TRUE(First.bCompiled);

		// The dump stays byte-identical, so a plan rewrite cannot hide behind
		// non-deterministic diagnostic text.
		auto Second = CompileFixture();
		EXPECT_EQ(First.Dump, Second.Dump);
		EXPECT_GT(FirstMedian, 0u);
		EXPECT_GT(WorstP95, 0u);
		EXPECT_EQ(FirstRun, 1u);
	}
}
