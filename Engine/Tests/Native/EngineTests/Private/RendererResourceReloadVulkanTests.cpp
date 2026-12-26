#include "NativeDerivedDataCacheEnvironment.h"
#include "NativeTestEnvironments.h"
#include "NativeTestEnvironmentVariable.h"
#include "NativeRenderingEnvironment.h"
#include "NativeTaskEnvironment.h"
#include "RHITransition.h"
#include "Backend/RHIValidation.h"
#include "RHIGlobals.h"
#include "Shader/ShaderMapPreparation.h"
#include "Tasks/TaskScheduler.h"
#include <gtest/gtest.h>

#include "VulkanDeviceTestSupport.h"
#include "RDG/RDG.h"
#include "RDG/RDGParameterStruct.h"
#include "../../RDGTestAccess.h"
#include "Renderers/RendererRDGAllocator.h"
#include <vulkan/vulkan.hpp>
#include "VulkanRHIPrivate.h"
#include "VulkanDevice.h"
#include "VulkanDynamicRHI.h"
#include "VulkanSubmission.h"

#include "Console/ConsoleCommand.h"
#include "CoreGlobals.h"
#include "DynamicRHI.h"
#include "PipelineStateCache.h"
#include "PSOPrecache.h"
#include "RHICompletion.h"
#include "HAL/PlatformLTS.h"
#include "Modules/ModuleManager.h"
#include "Modules/ModuleTestSupport.h"
#include "NativeTestSupport.h"
#include "RHI.h"
#include "RHICommandList.h"
#include "RenderingThread.h"
#include "RendererModule.h"
#include "Shader/Shader.h"
#include "Shader/ShaderCompilerCore.h"
#include "ShaderBuild/ShaderPaths.h"

namespace Durin::Testing
{
	static TTestEnvironments<FDerivedDataCacheEnvironment, FTaskEnvironment> Environments;
}

namespace Durin
{
	namespace
	{
		BEGIN_RDG_PARAMETERS(FPoolWriteParameters)
			RDG_PARAMETER_FIELD(Buffer, (FRDGBufferAccess), MakeRDGBufferAccessMetadata)
		END_RDG_PARAMETERS();
		DEFINE_RDG_PARAMETERS(FPoolWriteParameters)

		class FReloadTestVertexShader : public FShader
		{
		public:
			DURIN_DECLARE_SHADER(
				FReloadTestVertexShader,
				FShader,
				"/RendererReloadTests/Reloadable",
				EShaderFrequency::Vertex,
				"VertexMain");
		};

		class FReloadTestFragmentShader : public FShader
		{
		public:
			DURIN_DECLARE_SHADER(
				FReloadTestFragmentShader,
				FShader,
				"/RendererReloadTests/Reloadable",
				EShaderFrequency::Fragment,
				"FragmentMain");
		};

		struct FReloadTestPayload
		{
			std::shared_ptr<FShaderMapBase> ShaderMap;
			TShaderRef<FReloadTestVertexShader> VertexShader;
			TShaderRef<FReloadTestFragmentShader> FragmentShader;
			FVertexDeclarationRHIRef VertexDeclaration;
			FGraphicsPipelineStateRHIRef PipelineState;
		};

		auto WriteReloadShader(
			const std::filesystem::path& Path,
			std::string_view ColorExpression) -> void
		{
			std::ofstream Stream(Path, std::ios::binary | std::ios::trunc);
			Stream << R"([shader("vertex")]
float4 VertexMain(uint vertexID : SV_VertexID) : SV_Position
{
    float2 positions[3] = {
        float2(-1.0, -1.0),
        float2(3.0, -1.0),
        float2(-1.0, 3.0)
    };
    return float4(positions[vertexID], 0.0, 1.0);
}

[shader("fragment")]
float4 FragmentMain() : SV_Target
{
    return )" << ColorExpression << R"(;
}
)";
			ASSERT_TRUE(Stream.good());
		}

		auto WriteBrokenReloadShader(
			const std::filesystem::path& Path) -> void
		{
			std::ofstream Stream(Path, std::ios::binary | std::ios::trunc);
			Stream << "[shader(\"vertex\")] broken shader source\n";
			ASSERT_TRUE(Stream.good());
		}

		auto MakeReloadRenderTargetLayout() -> FRHIRenderTargetLayout
		{
			FRHIRenderTargetLayout Layout;
			Layout.NumColorRenderTargets = 1;
			auto& Color = Layout.ColorAttachments[0].RenderTarget;
			Color.Format = EPixelFormat::SRGBA8_UNORM;
			Color.LoadAction = ERHIRenderTargetLoadAction::Clear;
			Color.StoreAction = ERHIRenderTargetStoreAction::Store;
			return Layout;
		}

		auto ExpectReloadColor(
			const Durin::FByteBuffer& Pixels,
			uint8 ExpectedRed,
			uint8 ExpectedGreen) -> void
		{
			ASSERT_EQ(Pixels.size(), 17u * 17u * 4u);
			const size_t Center = (8u * 17u + 8u) * 4u;
			EXPECT_NEAR(std::to_integer<uint8>(Pixels[Center]), ExpectedRed, 8);
			EXPECT_NEAR(std::to_integer<uint8>(Pixels[Center + 1]), ExpectedGreen, 8);
			EXPECT_NEAR(std::to_integer<uint8>(Pixels[Center + 2]), 0, 8);
			EXPECT_NEAR(std::to_integer<uint8>(Pixels[Center + 3]), 255, 8);
		}
	}

	TEST(FRendererResourceReloadVulkanTests, AsyncPoolReuseWaitsForTheRecordedTerminalJoin)
	{
		for (const char* Execution : {"inline", "threaded"})
		for (const char* Policy : {"same-family", "dedicated"})
		{
			SCOPED_TRACE(Execution);
			SCOPED_TRACE(Policy);
			Testing::FScopedEnvironmentVariable QueuePolicy("DURIN_VULKAN_COMPUTE_QUEUE", Policy);
			Testing::FScopedEnvironmentVariable ExecutionMode("DURIN_RHI_EXECUTION", Execution);
			FModuleManager::Get().LoadModule("RenderCore");
			Testing::FScopedRenderingEnvironment Rendering(ERHIBackend::Vulkan);
			ASSERT_TRUE(GDynamicRHI->RHIGetQueueCapabilities().bIndependentCompute);
			EnqueueRenderCommand("AsyncPoolReuseTest", [](FRHICommandListImmediate& Commands) {
				FRendererRDGAllocator Allocator;
				FBufferRHIRef Observed;
				auto Record = [&](FBufferRHIRef* Export = nullptr) {
					FRDGBuilder Graph;
					Graph.BeginCapture();
					Graph.Configure({.bEnableAsyncCompute = true});
					const auto Buffer = Graph.CreateBuffer({.Buffer = FRHIBufferDesc(64, 4, EBufferUsageFlags::UnorderedAccess)}, "Pooled");
					auto Params = Graph.AllocParameters<FPoolWriteParameters>();
					Params->Buffer = {Buffer, 0, 64, ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true};
					const auto Pass = Graph.AddPass("Write", ERDGPassType::Compute, Params,
						[&Observed](FRHICommandListImmediate&, const FPoolWriteParameters& P) {
							Observed = P.Buffer.Binding.GetBuffer()->GetRHI();
						});
					Graph.SetPassAsyncComputeEligible(Pass);
					if (Export) Graph.QueueBufferExtraction(Buffer, Export, ERHIAccess::ComputeShaderReadWrite);

					Graph.Execute(Commands, &Allocator);
					return std::pair{Graph.Capture().Resources[0].PhysicalAllocationId, FRDGBuilderTestAccessor::GetSubmissionSyncPoints(Graph).back()};
				};
				// Exact waits cannot advance a Pending point. Drain driver submission, not GPU execution.
				const auto SubmitAndWait = [&](const FRHIGPUSyncPointRef& Point, uint64 Timeout) {
					auto& Executor = Commands.GetExecutor();
					Executor.SubmitFence(ERHISubmitFlags::SubmitToGPU).Wait();
					Executor.ExecuteSynchronousOperation(false, [] {
						using namespace VulkanRHI;
						GetVulkanDeviceForTest(FVulkanDynamicRHI::Get())->GetSubmissionCoordinator().DrainSubmissions();
					});
					return GDynamicRHI->RHIWaitForCompletion(Point, Timeout);
				};
				const auto First = Record();
				const auto Second = Record();
				EXPECT_NE(First.first, Second.first);
				EXPECT_EQ(First.second.GetState(), ERHIGPUSubmissionState::Pending);
				EXPECT_EQ(SubmitAndWait(Second.second, 1'000'000'000), ERHIGPUWaitResult::Complete);
#if ENABLE_RHI_VALIDATION
				if (RHIValidation::IsEnabled())
					EXPECT_FALSE(RHIValidation::FResourceIdentity(Observed, 0, 64).Validate(
						ERHIAccess::Discard, ERHIPipeline::None));
#endif
				const auto Third = Record();
				EXPECT_EQ(Third.first, First.first);
				EXPECT_EQ(SubmitAndWait(Third.second, 1'000'000'000), ERHIGPUWaitResult::Complete);
				VulkanRHI::RunVulkanComputeGateForTesting([&](const std::function<void()>& Release) {
					const auto Blocked = Record();
					EXPECT_EQ(SubmitAndWait(Blocked.second, 0), ERHIGPUWaitResult::Timeout);
					EXPECT_EQ(Blocked.second.GetState(), ERHIGPUSubmissionState::Submitted);
					const auto WhileBlocked = Record();
					EXPECT_NE(WhileBlocked.first, Blocked.first);
					Release();
					EXPECT_EQ(SubmitAndWait(WhileBlocked.second, 1'000'000'000), ERHIGPUWaitResult::Complete);
					const auto Reused = Record();
					EXPECT_EQ(Reused.first, Blocked.first);
					EXPECT_EQ(SubmitAndWait(Reused.second, 1'000'000'000), ERHIGPUWaitResult::Complete);
				});
				FBufferRHIRef Export;
				const auto Promoted = Record(&Export);
				EXPECT_EQ(SubmitAndWait(Promoted.second, 1'000'000'000), ERHIGPUWaitResult::Complete);
				ASSERT_TRUE(Export);
				EXPECT_EQ(Export, Observed);
#if ENABLE_RHI_VALIDATION
				if (RHIValidation::IsEnabled())
					EXPECT_TRUE(RHIValidation::FResourceIdentity(Export, 0, 64).Validate(
						ERHIAccess::ComputeShaderReadWrite, ERHIPipeline::Graphics));
#endif
				Allocator.Release_RenderThread();
			});
			FlushRenderingCommands();
		}
	}

	TEST(FRendererResourceReloadVulkanTests,
		BrokenRefreshExposesNoPipelineAndChangedReloadRecoversInProcess)
	{

		const std::filesystem::path Root =
			Testing::GetTestWorkDirectory() / "RendererResourceReload";
		Testing::RemoveTestWorkDirectory(Root);
		const std::filesystem::path SourceRoot = Root / "Source";
		const std::filesystem::path CacheRoot = Root / "Cache";
		std::filesystem::create_directories(SourceRoot);
		std::filesystem::create_directories(CacheRoot);
		const std::filesystem::path ShaderPath =
			SourceRoot / "Reloadable.slang";
		WriteReloadShader(ShaderPath, "float4(1.0, 0.0, 0.0, 1.0)");
		FShaderPaths::RegisterMountPoint(
			"/RendererReloadTests/",
			SourceRoot.generic_string(),
			CacheRoot.generic_string());
		FModuleManager::Get().LoadModuleChecked("ShaderBuild");
		struct FShaderExit
		{
			~FShaderExit() { FModuleManager::Get().UnloadModule("ShaderBuild", true); }
		} ShaderExit;

		ASSERT_EQ(GDynamicRHI, nullptr);
		FModuleManager::Get().LoadModule("RenderCore");
		Durin::Testing::FScopedRenderingEnvironment Rendering(ERHIBackend::Vulkan);

		EnqueueRenderCommand("BeginReloadValidationFrame",
			[](FRHICommandListImmediate& CommandList) {
				CommandList.SwitchPipeline(ERHIPipeline::Graphics);
				CommandList.GetExecutor().SubmitBeginFrame();
			});

		// The test environment loads Renderer and registers its console commands lazily.
		Rendering.GetRenderer();
		std::optional<FReloadTestPayload> Payload;
		FShaderMapQueryResult Query;
		auto ResolveOnce = [&] {
			EnqueueRenderCommand("ResolveReloadValidationResource",
				[&](FRHICommandListImmediate&) {
					Payload.reset();
					FShaderCompileOptions CompileOptions(VulkanShaderTarget);
					FShaderType& VertexShaderType =
						FReloadTestVertexShader::StaticType();
					FShaderType& FragmentShaderType =
						FReloadTestFragmentShader::StaticType();
					std::array<const FShaderType*, 2> ShaderTypes = {
						&VertexShaderType,
						&FragmentShaderType,
					};
					auto ShaderMap =
						std::make_shared<FShaderMapBase>();
					Query = InitializeShaderMapFromTypes(*ShaderMap, ShaderTypes, CompileOptions);
					if (!Query) return;
					auto* VertexShader =
						static_cast<FReloadTestVertexShader*>(
							ShaderMap->GetShader(&VertexShaderType));
					auto* FragmentShader =
						static_cast<FReloadTestFragmentShader*>(
							ShaderMap->GetShader(&FragmentShaderType));
					ASSERT_NE(VertexShader, nullptr);
					ASSERT_NE(FragmentShader, nullptr);
					FReloadTestPayload Candidate;
					Candidate.ShaderMap = std::move(ShaderMap);
					Candidate.VertexShader =
						TShaderRef<FReloadTestVertexShader>(
							VertexShader,
							Candidate.ShaderMap.get());
					Candidate.FragmentShader =
						TShaderRef<FReloadTestFragmentShader>(
							FragmentShader,
							Candidate.ShaderMap.get());
					FVertexDeclarationElementList Elements{};
					Elements[0] = FVertexElement(
						0, 0, EVertexElementType::Float1, 0, sizeof(float),
						FRHIVertexElementIdentity::EInputRate::Instance);
					Candidate.VertexDeclaration =
						GDynamicRHI->RHICreateVertexDeclaration(
							Elements);
					FGraphicsPipelineStateInitializer Initializer;
					Initializer.RenderTargetLayout =
						MakeReloadRenderTargetLayout();
					Initializer.BoundShaders.VertexShader =
						Candidate.VertexShader.GetRHIShader();
					Initializer.BoundShaders.FragmentShader =
						Candidate.FragmentShader.GetRHIShader();
					Initializer.VertexDeclaration =
						Candidate.VertexDeclaration;
					Initializer.RasterizerState = Durin::RHICreateRasterizerState({.CullMode = ERHICullMode::None});
					Initializer.PipelineLayout =
						Candidate.ShaderMap
							->GetMergedPipelineLayout();
					Candidate.PipelineState =
						GDynamicRHI
							->RHICreateGraphicsPipelineState(
								"RendererReloadTestPipeline",
								Initializer);
					ASSERT_NE(Candidate.VertexDeclaration, nullptr);
					ASSERT_NE(Candidate.PipelineState, nullptr);
					Payload.emplace(std::move(Candidate));
				});
			FlushRenderingCommands();
		};
		// Pump from the test host; the render command never joins CPU compilation.
		auto Resolve = [&] {
			const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
			ResolveOnce();
			while (Query.Status == EShaderMapStatus::Pending
				&& std::chrono::steady_clock::now() < Deadline)
			{
				std::this_thread::sleep_for(std::chrono::milliseconds(1));
				ResolveOnce();
			}
		};
		auto RenderPipeline =
			[](auto PipelineState) {
				auto Pixels = std::make_shared<Durin::FByteBuffer>();
				EnqueueRenderCommand("RenderReloadValidationResource",
					[PipelineState = std::move(PipelineState), Pixels](
						FRHICommandListImmediate& CommandList) {
						FRHITextureCreateDesc ColorDesc =
							FRHITextureCreateDesc::Create2D(
								"RendererReloadValidationColor",
								17,
								17,
								EPixelFormat::SRGBA8_UNORM)
								.SetFlags(
									ETextureCreateFlags::RenderTargetable
									| ETextureCreateFlags::ShaderResource
									| ETextureCreateFlags::CPUReadback);
						FTextureRHIRef Color =
							GDynamicRHI->RHICreateTexture(
								CommandList,
								ColorDesc);
						ASSERT_NE(Color, nullptr);
						const std::array<uint32, 3> Indices = {0, 1, 2};
						FRHIBufferCreateDesc IndexDesc =
							FRHIBufferCreateDesc::CreateIndex(
								"RendererReloadValidationIndex",
								sizeof(Indices),
								sizeof(uint32));
						IndexDesc.Usage |= EBufferUsageFlags::Static;
						IndexDesc.InitialData = {
							Indices.data(),
							sizeof(Indices),
						};
						FBufferRHIRef IndexBuffer =
							GDynamicRHI->RHICreateBuffer(
								CommandList,
								IndexDesc);
						ASSERT_NE(IndexBuffer, nullptr);
						const std::array<float, 2> Instances = {0.0f, 1.0f};
						FRHIBufferCreateDesc InstanceDesc =
							FRHIBufferCreateDesc::Create(
								"RendererReloadValidationInstances",
								sizeof(Instances), sizeof(float),
								EBufferUsageFlags::VertexBuffer);
						InstanceDesc.Usage |= EBufferUsageFlags::Static;
						InstanceDesc.InitialData = {
							Instances.data(), sizeof(Instances)};
						FBufferRHIRef InstanceBuffer =
							GDynamicRHI->RHICreateBuffer(CommandList, InstanceDesc);
						ASSERT_NE(InstanceBuffer, nullptr);
						FRHIRenderPassInfo PassInfo{};
						PassInfo.RenderTargetLayout =
							MakeReloadRenderTargetLayout();
						PassInfo.ColorRenderTargets[0] = Color;
						PassInfo.ColorClearValues[0] =
							FClearValueBinding(0.0f, 0.0f, 0.0f, 1.0f);
						CommandList.Transition({PassInfo.ColorRenderTargets[0],
							ERHIAccess::Discard, ERHIAccess::ColorAttachmentReadWrite});
						CommandList.BeginRenderPass(
							PassInfo,
							"RendererReloadValidationPass");
						CommandList.SetViewport(
							0.0f,
							0.0f,
							0.0f,
							17.0f,
							17.0f,
							1.0f);
						CommandList.SetScissor(
							0.0f,
							0.0f,
							17.0f,
							17.0f);
						if constexpr (std::same_as<decltype(PipelineState), FGraphicsPipelineStateInitializer>)
						{
							SetGraphicsPipelineState(CommandList, PipelineState);
							// The prewarm variant declares one extra vertex word to distinguish its cache key.
							const uint32 Word = 0;
							CommandList.PushConstants(EShaderStageFlags::Vertex, 0, sizeof(Word), &Word);
						}
						else CommandList.SetGraphicsPipelineState(*PipelineState);
						CommandList.BindVertexBuffer(0, InstanceBuffer, 0);
						CommandList.BindIndexBuffer(
							IndexBuffer,
							0);
						CommandList.Draw({.VertexCount = 3, .InstanceCount = 2});
						CommandList.DrawIndexed({
							.IndexCount = 3,
							.InstanceCount = 2,
						});
						CommandList.EndRenderPass();
						ASSERT_TRUE(GDynamicRHI->RHIReadTexture2D(
							CommandList,
							Color,
							0,
							0,
							*Pixels));
					});
				FlushRenderingCommands();
				return Pixels;
			};

		const auto InitialResolveBegin = std::chrono::steady_clock::now();
		Resolve();
		const auto InitialResolveEnd = std::chrono::steady_clock::now();
		const auto InitialResolveMicroseconds =
			std::chrono::duration_cast<std::chrono::microseconds>(
				InitialResolveEnd - InitialResolveBegin).count();
		testing::Test::RecordProperty(
			"InitialShaderPipelineResolveMicroseconds",
			static_cast<int>(InitialResolveMicroseconds));
		std::cout
			<< "[M5RendererResourceBaseline] initial_resolve_us="
			<< InitialResolveMicroseconds << '\n';
		ASSERT_TRUE(Payload) << Query.Error;
		FGraphicsPipelineStateRHIRef InitialPipeline = Payload->PipelineState;
		ExpectReloadColor(
			*RenderPipeline(Payload->PipelineState),
			255,
			0);

		WriteBrokenReloadShader(ShaderPath);
		const FConsoleCommandResult BrokenChanged =
			FConsoleCommandRegistry::Get().Execute(
				"renderer.reload-shaders changed");
		ASSERT_TRUE(BrokenChanged.bSuccess) << BrokenChanged.Message;
		FlushRenderingCommands();
		Resolve();
		EXPECT_FALSE(Payload);
		EXPECT_EQ(Query.Status, EShaderMapStatus::Failed);
		EXPECT_FALSE(Query.Error.empty());
		const auto FailedGeneration = GetShaderReloadGeneration();

		WriteReloadShader(ShaderPath, "float4(0.0, 1.0, 0.0, 1.0)");
		std::filesystem::last_write_time(
			ShaderPath,
			std::filesystem::last_write_time(ShaderPath)
				+ std::chrono::seconds(2));
		const FConsoleCommandResult CorrectedChanged =
			FConsoleCommandRegistry::Get().Execute(
				"renderer.reload-shaders changed");
		ASSERT_TRUE(CorrectedChanged.bSuccess)
			<< CorrectedChanged.Message;
		FlushRenderingCommands();
		Resolve();
		ASSERT_TRUE(Payload) << Query.Error;
		EXPECT_GT(GetShaderReloadGeneration(), FailedGeneration);
		EXPECT_NE(Payload->PipelineState.GetReference(), InitialPipeline.GetReference());
		ExpectReloadColor(
			*RenderPipeline(Payload->PipelineState),
			0,
			255);
		FGraphicsPipelineStateRHIRef RecoveredPipeline = Payload->PipelineState;
		const FRHIPipelineCacheStatistics CacheBeforeAllReload =
			GDynamicRHI->RHIGetPipelineCacheStatistics();

		const FConsoleCommandResult RefreshAll =
			FConsoleCommandRegistry::Get().Execute(
				"renderer.reload-shaders all");
		ASSERT_TRUE(RefreshAll.bSuccess) << RefreshAll.Message;
		FlushRenderingCommands();
		Resolve();
		ASSERT_TRUE(Payload) << Query.Error;
		EXPECT_EQ(Payload->PipelineState.GetReference(),
			RecoveredPipeline.GetReference());
		const FRHIPipelineCacheStatistics CacheAfterAllReload =
			GDynamicRHI->RHIGetPipelineCacheStatistics();
		EXPECT_EQ(CacheAfterAllReload.GraphicsPipelines.Hits,
			CacheBeforeAllReload.GraphicsPipelines.Hits + 1);
		EXPECT_EQ(CacheAfterAllReload.GraphicsPipelines.NativeCreations,
			CacheBeforeAllReload.GraphicsPipelines.NativeCreations);
		EXPECT_LT(CacheAfterAllReload.GraphicsPipelines.Occupancy,
			CacheAfterAllReload.GraphicsPipelines.Capacity);
		EXPECT_EQ(CacheAfterAllReload.GraphicsPipelines.Evictions, 0u);
		EXPECT_EQ(CacheAfterAllReload.StructuralLayouts.Capacity, 0u);
		EXPECT_EQ(CacheAfterAllReload.StructuralLayouts.Occupancy,
			CacheBeforeAllReload.StructuralLayouts.Occupancy);
		EXPECT_EQ(CacheAfterAllReload.StructuralLayouts.NativeCreations,
			CacheBeforeAllReload.StructuralLayouts.NativeCreations);
		EXPECT_EQ(CacheAfterAllReload.StructuralLayouts.Evictions, 0u);

		FGraphicsPipelineStateInitializer PreparedPipeline;
		FPSOPrecacheRequestResult PrewarmRequest;
		EnqueueRenderCommand("PrewarmReloadPipeline", [&](FRHICommandListImmediate&) {
			PreparedPipeline.RenderTargetLayout = MakeReloadRenderTargetLayout();
			PreparedPipeline.BoundShaders = {Payload->VertexShader.GetRHIShader(), Payload->FragmentShader.GetRHIShader()};
			PreparedPipeline.VertexDeclaration = Payload->VertexDeclaration;
			PreparedPipeline.RasterizerState = Durin::RHICreateRasterizerState({.CullMode = ERHICullMode::None});
			PreparedPipeline.PipelineLayout.PushConstantRanges.push_back({EShaderStageFlags::Vertex, 0, 4});
			const auto Batch = RequestPrecachePSOs(std::array{FPSOPrecacheData(PreparedPipeline)});
			ASSERT_EQ(Batch.Required.size(), 1u);
			PrewarmRequest = Batch.Required.front();
		});
		FlushRenderingCommands();
		EXPECT_TRUE(PrewarmRequest);
		if (PrewarmRequest)
		{
			EXPECT_EQ(PrewarmRequest.Wait(), ERHIPipelineState::Ready);
			ExpectReloadColor(*RenderPipeline(PreparedPipeline), 0, 255);
		}
		PrewarmRequest = {};
		PreparedPipeline = {};

		EnqueueRenderCommand("ReleaseReloadValidationResource",
			[&Payload](FRHICommandListImmediate& CommandList) {
				Payload.reset();
				CommandList.GetExecutor().SubmitEndFrame();
			});
		FlushRenderingCommands();
		InitialPipeline = nullptr;
		RecoveredPipeline = nullptr;
	}
} // namespace Durin
