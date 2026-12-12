#include "RenderGraphAssertionTestSupport.h"
#include "Shader/GlobalShader.h"
#include "NativeAssetRuntimeTestSupport.h"
#include "Materials/MaterialResourceTestSupport.h"
#include "../../RDGTestParameters.h"

#include "RDG/RDG.h"
#include <gtest/gtest.h>
#include "VulkanEngineTestSupport.h"
#include "NativeDObjectTestSupport.h"

#include "CoreGlobals.h"
#include "Console/ConsoleCommand.h"
#include "Application/GenericApplication.h"
#include "ApplicationCoreGlobals.h"
#include "DynamicRHI.h"
#include "HAL/PlatformLTS.h"
#include "Materials/Material.h"
#include "Materials/MaterialCompileLifecycle.h"
#include "Asset/AssetCompilingManager.h"
#include "Materials/MaterialRenderProxy.h"
#include "Rendering/PrimitiveDrawInterface.h"
#include "Modules/ModuleManager.h"
#include "Modules/ModuleTestSupport.h"
#include "RHI.h"
#include "RHICommandList.h"
#include "RHICapabilities.h"
#include "Shader/Shader.h"
#include "Shader/ShaderMapPreparation.h"
#include "RenderingThread.h"
#include "Threading/TaskRuntime.h"
#include "RendererModule.h"
#include "Renderers/DeferredLighting.h"
#include "GBufferContract.h"
#include "Materials/MaterialShaderMap.h"
#include "Renderers/MeshPassProcessor.h"
#include "Rendering/StaticMeshBatchBinding.h"
#include "Renderers/AmbientOcclusionRendering.h"
#include "Renderers/GBufferRendering.h"
#include "Renderers/GBufferMeshPass.h"
#include "Renderers/StaticMeshRenderPreparation.h"
#include "Renderers/SceneRenderTelemetry.h"
#include "Resources/DeferredLightingResources.h"
#include "Renderers/SceneRendererProfiling.h"
#include "Renderers/ViewRenderTelemetry.h"
#include "Renderers/RendererRDGAllocator.h"
#include "Resources/RenderTargetLayouts.h"
#include "Resources/FullscreenGeometryResources.h"
#include "Resources/RendererResourceCoordinator.h"
#include "SceneTestAccess.h"
#include "SceneViewProjection.h"
#include <vulkan/vulkan.hpp>
#include "VulkanRHIPrivate.h"
#include "Window/GenericWindow.h"
#include "Window/GenericWindowDefinition.h"

namespace Durin
{
	class FEditorGridVulkanTests : public testing::Test
	{
	public:
		auto SetUp() -> void override
		{
			if (!GIsGameThreadIdInitialized)
			{
				GGameThreadId = FPlatformLTS::GetCurrentThreadId();
				GIsGameThreadIdInitialized = true;
			}
			bOwnScheduler = !IsTaskSchedulerRunning();
			if (bOwnScheduler) ASSERT_TRUE(InitializeTaskScheduler(2));
		}
		auto TearDown() -> void override
		{
			if (bOwnScheduler) ShutdownTaskScheduler();
		}
		static auto SetUpTestSuite() -> void
		{
			Testing::InitializeAssetSystemForTests();
			// Engine owns the global shader-map release hook for each RHI lifetime.
			FModuleManager::Get().LoadModuleChecked("Engine");
			FModuleManager::Get().LoadModuleChecked("ShaderBuild");
		}
	private:
		bool bOwnScheduler = false;
	};

	namespace
	{
		std::vector<FGPUTimingQueryRHIRef>* GPostProcessTimingQueries = nullptr;
		FViewRenderTelemetry GLastViewTelemetry;
		size_t GViewTelemetryCaptureCount = 0;

		auto CaptureViewTelemetry(const FViewRenderTelemetry& Telemetry) -> void
		{
			GLastViewTelemetry = Telemetry;
			++GViewTelemetryCaptureCount;
		}

		auto CapturePostProcessTiming(
			const FGPUTimingQueryRHIRef& Query
		) -> void
		{
			if (GPostProcessTimingQueries != nullptr)
				GPostProcessTimingQueries->push_back(Query);
		}

		class FValidationFrame final
		{
		public:
			explicit FValidationFrame(FRHICommandListImmediate& InCommands) : Commands(InCommands)
			{
				++GRenderFrameCounterRenderThread;
				Commands.SwitchPipeline(ERHIPipeline::Graphics);
				Commands.GetExecutor().SubmitBeginFrame();
			}
			~FValidationFrame() { Commands.GetExecutor().SubmitEndFrame(); }
		private:
			FRHICommandListImmediate& Commands;
		};

		// Only the host waits between attempts. Each render command performs one pump.
		template<class FrameBody>
		auto PumpValidationFrames(FrameBody&& Body) -> bool
		{
			bool Complete = false;
			const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
			do
			{
				EnqueueRenderCommand("EditorGridValidationFrame", [&](FRHICommandListImmediate& Commands) {
					FValidationFrame Frame(Commands);
					Complete = Body(Commands);
				});
				FlushRenderingCommands();
				if (Complete || testing::Test::HasFatalFailure()) return Complete;
				std::this_thread::sleep_for(std::chrono::milliseconds(1));
			} while (std::chrono::steady_clock::now() < Deadline);
			ADD_FAILURE() << "EditorGrid resource preparation did not finish before its deadline.";
			return false;
		}

		auto PrepareValidationView(FRendererModule& Renderer, FRHICommandListImmediate& Commands,
			const FSceneViewFamily& Family, FRHITexture* Target, const FRenderResourcePreparation& Preparation)
			-> ERenderResourcePreparationState
		{
			Renderer.BeginFrame_RenderThread(Commands);
			const auto DrawsBefore = Commands.GetNumRecordedDrawCommands();
			const auto TelemetryBefore = GViewTelemetryCaptureCount;
			const auto QueriesBefore = GPostProcessTimingQueries ? GPostProcessTimingQueries->size() : 0;
			Renderer.PrepareViewFamilyResources(Commands, Family, Target, Preparation);
			EXPECT_EQ(Commands.GetNumRecordedDrawCommands(), DrawsBefore);
			EXPECT_EQ(GViewTelemetryCaptureCount, TelemetryBefore);
			if (GPostProcessTimingQueries) EXPECT_EQ(GPostProcessTimingQueries->size(), QueriesBefore);
			return Preparation.GetProgress().State;
		}

		auto RenderPreparedView(FRendererModule& Renderer, FSceneViewFamily Family, FRHITexture* Target,
			const std::function<void(FRHICommandListImmediate&)>& AfterDraw,
			uint64* RecordedDraws = nullptr, const char* ExpectedPass = nullptr) -> ERenderViewResult
		{
			const auto Preparation = FRenderResourcePreparation::Create();
			auto Result = ERenderViewResult::RendererResourcesPending;
			PumpValidationFrames([&](FRHICommandListImmediate& Commands) {
				const auto State = PrepareValidationView(Renderer, Commands, Family, Target, Preparation);
				if (State == ERenderResourcePreparationState::Pending) return false;
				if (State != ERenderResourcePreparationState::Ready)
				{
					ADD_FAILURE() << "View preparation reached terminal state " << static_cast<int>(State);
					Result = ERenderViewResult::RendererResourcesUnavailable;
					return true;
				}
				const uint64 Before = Commands.GetNumRecordedDrawCommands();
				Family.bCaptureGraph = ExpectedPass != nullptr;
				const auto Outcome = Renderer.RenderViewFamily_RenderThread(Commands, Family, Target);
				Result = Outcome.Result;
				if (ExpectedPass)
				{
					EXPECT_TRUE(Outcome.GraphCapture);
					if (Outcome.GraphCapture) Tests::ExpectLivePass(*Outcome.GraphCapture, ExpectedPass);
				}
				if (RecordedDraws) *RecordedDraws = Commands.GetNumRecordedDrawCommands() - Before;
				if (Result == ERenderViewResult::Success) AfterDraw(Commands);
				return true;
			});
			if (Result == ERenderViewResult::RendererResourcesPending) Preparation.RequestCancel();
			return Result;
		}




		auto BuildViewMatrix(
			const FVector3& Location,
			const FVector3& Forward
		) -> FMatrix
		{
			const FVector3 Right = Math::Normalize(
				Math::Cross(FVectorConstants::Up, Forward)
			);
			const FVector3 Up = Math::Normalize(Math::Cross(Forward, Right));
			FMatrix View(1.0);
			View[0][0] = Forward.x;
			View[1][0] = Forward.y;
			View[2][0] = Forward.z;
			View[3][0] = -Math::Dot(Forward, Location);
			View[0][1] = Right.x;
			View[1][1] = Right.y;
			View[2][1] = Right.z;
			View[3][1] = -Math::Dot(Right, Location);
			View[0][2] = Up.x;
			View[1][2] = Up.y;
			View[2][2] = Up.z;
			View[3][2] = -Math::Dot(Up, Location);
			return View;
		}

		auto MakeGridView(const FVector3& Forward) -> FSceneViewInitOptions
		{
			FSceneViewInitOptions View;
			View.ViewLocation = {-5.0, -5.0, 3.0};
			View.ViewMatrix = BuildViewMatrix(View.ViewLocation, Math::Normalize(Forward));
			EXPECT_TRUE(SceneViewProjection::BuildPerspectiveProjection(
				60.0, 1.0, 0.1, 500000.0,
				ESceneDepthConvention::ReversedZ,
				View.ProjectionMatrix
			));
			View.UnconstrainedViewRect.Width = 129;
			View.UnconstrainedViewRect.Height = 129;
			View.DepthConvention = ESceneDepthConvention::ReversedZ;
			View.ClearColor = {0.0f, 0.0f, 0.0f, 1.0f};
			View.Settings.Mode.RenderMode = ERenderMode::Unlit;
			View.Settings.Mode.VisibilityMode =
				EViewVisibilityMode::FrustumCullingDisabled;
			View.Settings.Mode.LODMode = EViewLODMode::ForceLOD0;
			View.EditorGrid.bVisible = true;
			View.EditorGrid.Height = 0.0;
			View.EditorGrid.FadeDistance = 1000.0f;
			View.EditorGrid.MinorColor = {1.0f, 1.0f, 1.0f, 1.0f};
			View.EditorGrid.MajorColor = {1.0f, 1.0f, 1.0f, 1.0f};
			View.EditorGrid.AxisXColor = {1.0f, 0.0f, 0.0f, 1.0f};
			View.EditorGrid.AxisYColor = {0.0f, 1.0f, 0.0f, 1.0f};
			return View;
		}

		auto CountVisiblePixels(const Durin::FByteBuffer& Pixels) -> size_t
		{
			size_t Result = 0;
			for (size_t Offset = 0; Offset + 3 < Pixels.size(); Offset += 4)
			{
				Result += Pixels[Offset] > std::byte{16}
								  || Pixels[Offset + 1] > std::byte{16}
								  || Pixels[Offset + 2] > std::byte{16} ?
							  1u :
							  0u;
			}
			return Result;
		}

		auto MakeGBufferVertexDeclaration(
			FXxHash64 FactoryKey
		) -> FVertexDeclarationRHIRef
		{
			FVertexDeclarationElementList Elements{};
			Elements[0] = FVertexElement(
				0, 0, EVertexElementType::Float3, 0, 12
			);
			Elements[1] = FVertexElement(
				1, 0, EVertexElementType::Short4N, 1, 16
			);
			Elements[2] = FVertexElement(
				1, 8, EVertexElementType::Short4N, 2, 16
			);
			for (uint8 Channel = 0; Channel < 4; ++Channel)
			{
				Elements[3 + Channel] = FVertexElement(
					2, static_cast<uint16>(Channel * 8),
					EVertexElementType::Float2,
					static_cast<uint8>(3 + Channel), 32
				);
			}
			Elements[7] = FVertexElement(
				3, 0, EVertexElementType::UByte4N, 7, 4
			);
			return GDynamicRHI->RHICreateVertexDeclaration(Elements);
		}

		auto RenderOverlayCapture(
			FRendererModule& Renderer,
			FSceneInterface* Scene,
			const FVector3& Forward,
			bool bDrawGizmo = false, uint64* RecordedDraws = nullptr
		) -> Durin::FByteBuffer
		{
			auto Pixels = std::make_shared<Durin::FByteBuffer>();
			FTextureRHIRef Target;
			FSceneViewInitOptions View;
			EnqueueRenderCommand("RenderEditorGridCapture",
				[Forward, &Target, &View, bDrawGizmo](
					FRHICommandListImmediate& CommandList
				) {
					FValidationFrame Frame(CommandList);
					const auto Desc = FRHITextureCreateDesc::Create2D(
										  "EditorGridValidationColor", 129, 129,
										  EPixelFormat::SRGBA8_UNORM
					)
										  .SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource | ETextureCreateFlags::CPUReadback);
					Target =
						GDynamicRHI->RHICreateTexture(CommandList, Desc);
					ASSERT_NE(Target, nullptr);

					View = MakeGridView(Forward);
					View.EditorGrid.bVisible = false;
					const FVector3 Center = View.ViewLocation
						+ Math::Normalize(Forward) * 5.0;
					FViewPrimitiveDrawInterface PDI(View);
					PDI.DrawPoint(Center, {1.0f, 0.0f, 0.0f, 1.0f}, 18.0f,
						ESceneDepthPriorityGroup::Foreground);
					PDI.DrawLine(Center - FVector3(0.5, 0.0, 0.0),
						Center + FVector3(0.5, 0.0, 0.0),
						{0.0f, 1.0f, 0.0f, 1.0f},
						ESceneDepthPriorityGroup::World,
						{.WidthPixels = 4.0f});
					PDI.DrawSprite(Center + FVector3(0.0, 0.0, 0.75),
						FVector2f(24.0f), FSimpleElementTexture::EditorIconAtlas(),
						{0.0f, 0.0f}, {1.0f / 3.0f, 1.0f}, FVector4f(1.0f),
						ESceneDepthPriorityGroup::Foreground);
					if (bDrawGizmo)
						View.OverlayPrimitives.push_back({EViewOverlayShape::Arrow,
							Math::TranslationMatrix(Center + FVector3(0, 0, -0.75)), FVector4f(0, 0, 1, 1)});
				}
			);
			FlushRenderingCommands();
			FSceneViewFamily Family(Scene, View);
			Family.GetViewPreparations = [](std::span<FViewPreparationRequest> Views) {
				ASSERT_EQ(Views.size(), 1u);
				EXPECT_TRUE(Views.front().View.SimpleElements.IsSealed());
			};
			EXPECT_EQ(RenderPreparedView(Renderer, Family, Target,
				[&](FRHICommandListImmediate& Commands) {
					EXPECT_TRUE(GDynamicRHI->RHIReadTexture2D(Commands, Target, 0, 0, *Pixels));
				}, RecordedDraws), ERenderViewResult::Success);
			EXPECT_FALSE(Family.GetViews().front().SimpleElements.IsSealed());
			return std::move(*Pixels);
		}
	} // namespace

    TEST_F(FEditorGridVulkanTests, ImGuiAutomaticBindingsPreserveClippingAndColor)
    {
        FModuleManager::Get().LoadModuleChecked("ShaderBuild");
        FShaderCompileOptions Options;
        Options.Target = VulkanShaderTarget;
        Options.EntryPoints = {"VertexMain", "FragmentMain"};
        Options.Frequencies = {EShaderFrequency::Vertex, EShaderFrequency::Fragment};
        auto VertexType = MakeShaderType<FShader>("ImGuiDrawVertex", "/Engine/ImGui", EShaderFrequency::Vertex, "VertexMain");
        auto FragmentType = MakeShaderType<FShader>("ImGuiDrawFragment", "/Engine/ImGui", EShaderFrequency::Fragment, "FragmentMain");
        const std::array<const FShaderType*, 2> Types{&VertexType, &FragmentType};
        FShaderMapBase Map;
        const auto Prepared = InitializeShaderMapFromTypesSync(Map, Types, Options);
        ASSERT_TRUE(Prepared) << Prepared.Error;
        FShaderCompilerOutput Compiled{.Status = EShaderBuildStatus::Ok};
        for (uint32 Index = 0; Index < Map.GetCode()->GetNumShaders(); ++Index)
            Compiled.CompiledShaders.push_back(Map.GetCode()->GetCompiledShader(Index));
        ASSERT_TRUE(RHIInit(Tests::GetVulkanEngineTestInitializationContext()));
        InitRenderingThread();
        struct FCleanup {
            ~FCleanup() { ShutdownRenderingThread(); FRHICommandListImmediate::Get().SwitchPipeline(ERHIPipeline::None); RHIExit(); }
        } Cleanup;
        EnqueueRenderCommand("ImGuiAllocationReadback", [&](FRHICommandListImmediate& Commands) {
            Commands.SwitchPipeline(ERHIPipeline::Graphics);
            const auto Vertex = GDynamicRHI->RHICreateShader(MakeShaderCreateDesc(Compiled.CompiledShaders[0]));
            const auto Fragment = GDynamicRHI->RHICreateShader(MakeShaderCreateDesc(Compiled.CompiledShaders[1]));
            ASSERT_TRUE(Vertex); ASSERT_TRUE(Fragment);
				struct FImGuiVertex
				{
					float Position[2];
					float UV[2];
					float Color[4];
				};
				// Top-half UI rectangle: asymmetric coverage exposes clip-space Y inversion.
				const FImGuiVertex Vertices[6] = {
					{{0, 0}, {0.5f, 0.5f}, {0.5f, 1, 1, 0.5f}},
					{{4, 0}, {0.5f, 0.5f}, {0.5f, 1, 1, 0.5f}},
					{{0, 2}, {0.5f, 0.5f}, {0.5f, 1, 1, 0.5f}},
					{{4, 0}, {0.5f, 0.5f}, {0.5f, 1, 1, 0.5f}},
					{{4, 2}, {0.5f, 0.5f}, {0.5f, 1, 1, 0.5f}},
					{{0, 2}, {0.5f, 0.5f}, {0.5f, 1, 1, 0.5f}}};
				auto VertexDesc = FRHIBufferCreateDesc::Create(
					"Authored ImGui vertices", sizeof(Vertices), sizeof(FImGuiVertex),
					EBufferUsageFlags::VertexBuffer);
				VertexDesc.InitialData = {.Data = Vertices, .Size = sizeof(Vertices)};
				auto VertexResult = GDynamicRHI->RHICreateBuffer(
					Commands, VertexDesc);
				ASSERT_TRUE(VertexResult);
				auto VertexBuffer = std::move(VertexResult);
				FVertexDeclarationElementList Elements{};
				Elements[0] = {0, 0, EVertexElementType::Float2, 0,
					sizeof(FImGuiVertex)};
				Elements[1] = {0, 8, EVertexElementType::Float2, 1,
					sizeof(FImGuiVertex)};
				Elements[2] = {0, 16, EVertexElementType::Float4, 2,
					sizeof(FImGuiVertex)};
				auto Declaration = GDynamicRHI->RHICreateVertexDeclaration(Elements);
				ASSERT_TRUE(Declaration);
				const std::array<uint8_t, 4> FontPixel{128, 64, 255, 255};
				auto FontDesc = FRHITextureCreateDesc::Create2D(
					"Authored ImGui font", 1, 1, EPixelFormat::RGBA8_UNORM);
				FontDesc.SetFlags(ETextureCreateFlags::ShaderResource);
				auto FontResult = GDynamicRHI->RHICreateTexture(Commands, FontDesc);
				ASSERT_TRUE(FontResult);
				auto Font = std::move(FontResult);
				Commands.UpdateTexture2D(Font.GetReference(),
					0, 0, FUpdateTextureRegion2D(0, 0, 0, 0, 1, 1), 4,
					std::as_bytes(std::span(FontPixel)));
				Commands.TransitionTextures(std::array{FRHITextureTransition{
					Font.GetReference(), {ERHITextureAspect::Color, 0, 1, 0, 1},
					ERHIAccess::TransferWrite, ERHIAccess::GraphicsShaderRead}});
				auto FontView = GDynamicRHI->RHICreateTextureView(
					Font.GetReference(), MakeDefaultTextureViewDesc(
						*Font, ERHITextureViewUsage::Sampled));
				auto Sampler = GDynamicRHI->RHICreateSampler(
					FRHISamplerDesc::PointClamp());
				ASSERT_TRUE(FontView);
				ASSERT_TRUE(Sampler);
				const float Projection[4] = {0.5f, 0.5f, -1, -1};
				auto UniformDesc = FRHIBufferCreateDesc::Create(
					"Authored ImGui projection", sizeof(Projection), sizeof(Projection),
					EBufferUsageFlags::UniformBuffer);
				UniformDesc.InitialData = {.Data = Projection, .Size = sizeof(Projection)};
				auto UniformResult = GDynamicRHI->RHICreateBuffer(
					Commands, UniformDesc);
				ASSERT_TRUE(UniformResult);
				auto Uniform = std::move(UniformResult);
				auto UniformView = GDynamicRHI->RHICreateBufferView(
					Uniform.GetReference(), {.Offset = 0, .Size = sizeof(Projection),
						.Type = ERHIBufferViewType::Uniform});
				ASSERT_TRUE(UniformView);
				auto ColorDesc = FRHITextureCreateDesc::Create2D(
					"Authored ImGui target", 4, 4, EPixelFormat::RGBA8_UNORM);
				ColorDesc.SetFlags(ETextureCreateFlags::RenderTargetable
					| ETextureCreateFlags::CPUReadback);
				auto ColorResult = GDynamicRHI->RHICreateTexture(
					Commands, ColorDesc);
				ASSERT_TRUE(ColorResult);
				auto Color = std::move(ColorResult);
				FRHIRenderPassInfo Pass;
				Pass.RenderTargetLayout.NumColorRenderTargets = 1;
				Pass.RenderTargetLayout.ColorAttachments[0].RenderTarget.Format =
					EPixelFormat::RGBA8_UNORM;
				Pass.ColorRenderTargets[0] = Color.GetReference();
				Pass.ColorClearValues[0] = FClearValueBinding(0, 0, 1, 1);
				FGraphicsPipelineStateInitializer Initializer;
				Initializer.BoundShaders = {Vertex.GetReference(), Fragment.GetReference()};
				Initializer.VertexDeclaration = Declaration.GetReference();
				Initializer.RenderTargetLayout = Pass.RenderTargetLayout;
				Initializer.RasterizerState = Durin::RHICreateRasterizerState({.CullMode = ERHICullMode::None});
				Initializer.BlendState = Durin::RHICreateBlendState({FRHIColorBlendState::StraightAlpha()});
				ASSERT_TRUE(BuildPipelineLayoutFromShaders(
					Compiled.CompiledShaders, Initializer.PipelineLayout));
				auto Pipeline = GDynamicRHI->RHICreateGraphicsPipelineState(
					"AuthoredImGui", Initializer);
				ASSERT_TRUE(Pipeline);
                const auto Bind = [&](size_t Stage, std::string_view Name, FRHIResource* Resource) {
                    const auto& Bindings = Compiled.CompiledShaders[Stage].Reflection.ResourceBindings;
                    const auto Found = std::ranges::find(Bindings, Name, &FShaderResourceBinding::Name);
                    requiref(Found != Bindings.end(), "Missing ImGui resource");
                    return FRHIShaderParameterResource{.Resource = Resource, .SetIndex = Found->SetIndex,
                        .BindingIndex = Found->BindingIndex, .Type = Found->Type};
                };
                const std::array VertexParameters{Bind(0, "Projection", UniformView.GetReference())};
                const std::array FragmentParameters{Bind(1, "FontTexture", FontView.GetReference()),
                    Bind(1, "FontSampler", Sampler.GetReference())};
				const auto Signal = Commands.BeginGPUSubmission(
					{.Queue = GDynamicRHI->RHIGetQueueCapabilities().Graphics});
				Commands.BeginRenderPass(Pass, "AuthoredImGui");
				Commands.SetGraphicsPipelineState(*Pipeline);
				Commands.SetViewport(0, 0, 0, 4, 4, 1);
				Commands.SetScissor(1, 0, 2, 3);
				Commands.BindVertexBuffer(0, VertexBuffer.GetReference(), 0);
				Commands.SetShaderParameters(Vertex.GetReference(), VertexParameters);
				Commands.SetShaderParameters(Fragment.GetReference(), FragmentParameters);
				Commands.Draw({.VertexCount = 6});
				Commands.EndRenderPass();
				Commands.EndGPUSubmission();
				Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread,
					ERHISubmitFlags::SubmitToGPU);
				ASSERT_EQ(GDynamicRHI->RHIWaitForCompletion(
					Signal, 1'000'000'000), ERHIGPUWaitResult::Complete);
				FByteBuffer Pixels;
				ASSERT_TRUE(GDynamicRHI->RHIReadTexture2D(
					Commands, Color.GetReference(), 0, 0, Pixels));
				ASSERT_EQ(Pixels.size(), 4u * 4u * 4u);
				for (size_t Y = 0; Y < 4; ++Y)
				for (size_t X = 0; X < 4; ++X)
				{
					const size_t Index = (Y * 4 + X) * 4;
					const bool bClipped = X < 1 || X >= 3 || Y >= 2;
					const int Expected = bClipped ? 0 : 32;
					EXPECT_LE(std::abs(int(Pixels[Index]) - Expected), 1);
					EXPECT_LE(std::abs(int(Pixels[Index + 1]) - Expected), 1);
					EXPECT_EQ(Pixels[Index + 2], std::byte{255});
					EXPECT_EQ(Pixels[Index + 3], std::byte{255});
				}

        });
        FlushRenderingCommands();
    }

	TEST_F(FEditorGridVulkanTests, ReversedZGridRemainsStableAcrossCoplanarRotatedViews)
	{
		ASSERT_EQ(GDynamicRHI, nullptr);
		FModuleManager::Get().LoadModule("RenderCore");
		RHIInit(Durin::Tests::GetVulkanEngineTestInitializationContext());
		ASSERT_NE(GDynamicRHI, nullptr);
		InitRenderingThread();
		FRendererModule Renderer;
		Durin::FModuleTestHarness RendererLifecycle("EditorGridRendererTest");
		RendererLifecycle.Start(Renderer);
		auto Scene = Renderer.CreateScene();

		auto HDRPixels = std::make_shared<Durin::FByteBuffer>();
		auto DefaultExposurePixels = std::make_shared<Durin::FByteBuffer>();
		auto LowExposurePixels = std::make_shared<Durin::FByteBuffer>();
		std::vector<FGPUTimingQueryRHIRef> PostProcessTimingQueries;
		GPostProcessTimingQueries = &PostProcessTimingQueries;
		auto PostProcessSampling = RendererSamples::PostProcess.Observe(CapturePostProcessTiming);
		EnqueueRenderCommand("CaptureHDRDisplayContract",
			[HDRPixels](
				FRHICommandListImmediate& CommandList
			) {
				FValidationFrame Frame(CommandList);
				const auto HDRDesc = FRHITextureCreateDesc::Create2D(
										 "HDRPreservationValidation", 1, 1,
										 EPixelFormat::RGBA16_FLOAT
				)
										 .SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource | ETextureCreateFlags::CPUReadback);
				FTextureRHIRef HDRTarget =
					GDynamicRHI->RHICreateTexture(CommandList, HDRDesc);
				ASSERT_NE(HDRTarget, nullptr);
				FRHIRenderPassInfo HDRPass{};
				HDRPass.RenderTargetLayout =
					RenderTargetLayouts::MakeGBufferDebugOutput();
				HDRPass.ColorRenderTargets[0] = HDRTarget;
				HDRPass.ColorClearValues[0] =
					FClearValueBinding(4.0f, 2.0f, 0.5f, 0.5f);
				CommandList.BeginRenderPass(HDRPass, "HDRPreservationValidationPass");
				CommandList.EndRenderPass();
				ASSERT_TRUE(GDynamicRHI->RHIReadTexture2D(
					CommandList, HDRTarget, 0, 0, *HDRPixels
				));
			}
		);
		FlushRenderingCommands();
		auto CaptureDisplay = [&](const char* Name, float ExposureEV, FByteBuffer& Pixels) {
			FTextureRHIRef Output;
			EnqueueRenderCommand("CreateDisplayValidationOutput", [&](FRHICommandListImmediate& Cmd) {
				FValidationFrame Frame(Cmd);
				Output = GDynamicRHI->RHICreateTexture(Cmd,
					FRHITextureCreateDesc::Create2D(Name, 1, 1, EPixelFormat::SRGBA8_UNORM)
					.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource | ETextureCreateFlags::CPUReadback));
			});
			FlushRenderingCommands();
			ASSERT_NE(Output, nullptr);
			FSceneViewInitOptions View;
			View.ClearColor = {4.0f, 2.0f, 0.5f, 0.5f};
			View.Settings.PostProcess.bEnableFXAA = false;
			View.Settings.PostProcess.ExposureEV = ExposureEV;
			EXPECT_EQ(RenderPreparedView(Renderer, Durin::FSceneViewFamily(Scene.get(), View), Output,
				[&](FRHICommandListImmediate& Cmd) {
					EXPECT_TRUE(GDynamicRHI->RHIReadTexture2D(Cmd, Output, 0, 0, Pixels));
				}), ERenderViewResult::Success);
		};
		CaptureDisplay("DefaultExposureValidation", 0.0f, *DefaultExposurePixels);
		CaptureDisplay("LowExposureValidation", -2.0f, *LowExposurePixels);
		PostProcessSampling.Stop();
		GPostProcessTimingQueries = nullptr;
		for (uint32 Attempt = 0; Attempt < 100; ++Attempt)
		{
			const bool bReady = PostProcessTimingQueries.size() == 2
								&& std::ranges::all_of(
									PostProcessTimingQueries,
									[](const FGPUTimingQueryRHIRef& Query) {
										return Query->GetResult().State
											   == ERHIGPUTimingResultState::Ready;
									}
								);
			if (bReady) break;
			EnqueueRenderCommand("CaptureHDRDisplayContract",
				[](FRHICommandListImmediate& CommandList) {
					GRenderFrameCounterRenderThread++;
					CommandList.GetExecutor().SubmitBeginFrame();
					CommandList.GetExecutor().SubmitEndFrame();
				}
			);
			FlushRenderingCommands();
		}
		ASSERT_EQ(HDRPixels->size(), 8u);
		auto ReadHalfBits = [&HDRPixels](size_t Channel) {
			const size_t Offset = Channel * 2;
			return std::to_integer<uint16>((*HDRPixels)[Offset])
				   | (std::to_integer<uint16>((*HDRPixels)[Offset + 1]) << 8);
		};
		EXPECT_EQ(ReadHalfBits(0), 0x4400u); // 4.0
		EXPECT_EQ(ReadHalfBits(1), 0x4000u); // 2.0
		EXPECT_EQ(ReadHalfBits(2), 0x3800u); // 0.5
		EXPECT_EQ(ReadHalfBits(3), 0x3800u); // alpha 0.5
		ASSERT_EQ(DefaultExposurePixels->size(), 4u);
		ASSERT_EQ(LowExposurePixels->size(), 4u);
		EXPECT_GT(std::to_integer<uint8>((*DefaultExposurePixels)[0]),
			std::to_integer<uint8>((*LowExposurePixels)[0]) + 10u);
		EXPECT_GT(std::to_integer<uint8>((*DefaultExposurePixels)[0]), 248u);
		EXPECT_GT((*DefaultExposurePixels)[1], (*LowExposurePixels)[1]);
		EXPECT_NEAR(std::to_integer<uint8>((*DefaultExposurePixels)[3]), 128u, 1u);
		EXPECT_NEAR(std::to_integer<uint8>((*LowExposurePixels)[3]), 128u, 1u);
		ASSERT_EQ(PostProcessTimingQueries.size(), 2u);
		for (const FGPUTimingQueryRHIRef& Query : PostProcessTimingQueries)
		{
			const FRHIGPUTimingResult Result = Query->GetResult();
			EXPECT_EQ(Result.State, ERHIGPUTimingResultState::Ready);
		}
		PostProcessTimingQueries.clear();
		struct FViewRouteCase
		{
			const char* Name = nullptr;
			uint32 Width = 0;
			uint32 Height = 0;
			float ExposureEV = 0.0f;
			bool bEnableFXAA = false;
		};
		const std::array ViewRouteCases{
			FViewRouteCase{"MainView", 128, 72, 0.0f, false},
			FViewRouteCase{"AuxiliaryView", 64, 64, -2.0f, true},
			FViewRouteCase{"CameraPreview", 80, 45, 1.0f, false},
			FViewRouteCase{"AssetThumbnail", 96, 96, 0.0f, true}
		};
		auto CaptureViewRoute = [&Renderer, &Scene](const FViewRouteCase& Route, EGBufferDebugMode Mode = EGBufferDebugMode::Disabled, const char* ExpectedPass = nullptr) {
			FTextureRHIRef Output;
			FByteBuffer Pixels;
			EnqueueRenderCommand("CreateViewRouteOutput", [&](FRHICommandListImmediate& Cmd) {
				FValidationFrame Frame(Cmd);
				Output = GDynamicRHI->RHICreateTexture(Cmd,
					FRHITextureCreateDesc::Create2D(Route.Name, Route.Width, Route.Height, EPixelFormat::SRGBA8_UNORM)
					.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource | ETextureCreateFlags::CPUReadback));
			});
			FlushRenderingCommands();
			FSceneViewInitOptions View;
			View.UnconstrainedViewRect.Width = Route.Width;
			View.UnconstrainedViewRect.Height = Route.Height;
			View.ClearColor = {4.0f, 2.0f, 0.5f, 0.5f};
			View.Settings.PostProcess.ExposureEV = Route.ExposureEV;
			View.Settings.PostProcess.bEnableFXAA = Route.bEnableFXAA;
			FSceneViewRenderOptions Options;
			Options.GBufferDebugMode = Mode;
			if (Mode != EGBufferDebugMode::Disabled) Options.DeferredDirectionalDebugMode = EDeferredDirectionalDebugMode::Final;
			EXPECT_EQ(RenderPreparedView(Renderer, Durin::FSceneViewFamily(Scene.get(), View, Options), Output,
				[&](FRHICommandListImmediate& Cmd) {
					EXPECT_TRUE(GDynamicRHI->RHIReadTexture2D(Cmd, Output, 0, 0, Pixels));
				}, nullptr, ExpectedPass), ERenderViewResult::Success);
			return Pixels;
		};
		std::array<Durin::FByteBuffer, 4> RoutePixels;
		for (size_t Index = 0; Index < ViewRouteCases.size(); ++Index)
		{
			RoutePixels[Index] = CaptureViewRoute(ViewRouteCases[Index], EGBufferDebugMode::Disabled, "Scene.ProductionDeferred");
			EXPECT_EQ(RoutePixels[Index].size(), static_cast<size_t>(ViewRouteCases[Index].Width) * ViewRouteCases[Index].Height * 4u);
			ASSERT_GE(RoutePixels[Index].size(), 4u);
			EXPECT_NEAR(std::to_integer<uint8>(RoutePixels[Index][3]), 128u, 1u);
		}
		EXPECT_LT(RoutePixels[1][0], RoutePixels[0][0]);
		EXPECT_GT(RoutePixels[2][2], RoutePixels[0][2]);
		EXPECT_EQ(RoutePixels[3][0], RoutePixels[0][0]);
		EXPECT_EQ(RoutePixels[3][1], RoutePixels[0][1]);
		EXPECT_EQ(RoutePixels[3][2], RoutePixels[0][2]);
		const Durin::FByteBuffer MainAfterOtherViews =
			CaptureViewRoute(ViewRouteCases.front());
		EXPECT_EQ(MainAfterOtherViews, RoutePixels.front());
		SetViewRenderTelemetrySink(CaptureViewTelemetry);
		const std::array<size_t, 5> GBufferRouteOrder{3u, 1u, 2u, 0u, 3u};
		Durin::FByteBuffer FirstThumbnailDebug;
		for (size_t OrderIndex = 0;
			 OrderIndex < GBufferRouteOrder.size(); ++OrderIndex)
		{
			const FViewRouteCase& Route =
				ViewRouteCases[GBufferRouteOrder[OrderIndex]];
			const Durin::FByteBuffer DebugPixels =
				CaptureViewRoute(Route, EGBufferDebugMode::Flags);
			EXPECT_EQ(DebugPixels.size(), static_cast<size_t>(Route.Width) * Route.Height * 4u);
			EXPECT_EQ(GLastViewTelemetry.GBuffer.GBufferEnabledViews, 1u);
			EXPECT_EQ(GLastViewTelemetry.GBuffer.GBufferDebugViews, 1u);
			EXPECT_EQ(GLastViewTelemetry.GBuffer.GBufferDebugFailures, 0u);
			EXPECT_EQ(
				GLastViewTelemetry.Deferred.DeferredDirectionalEnabledViews, 1u
			);
			EXPECT_EQ(
				GLastViewTelemetry.Deferred.DeferredDirectionalUnavailableViews, 0u
			);
			EXPECT_EQ(
				GLastViewTelemetry.Deferred.DeferredDirectionalPassFailures, 0u
			);
			EXPECT_EQ(GLastViewTelemetry.Deferred.DeferredDirectionalOutputBytes, DeferredLighting::CalculateTargetBytes(Route.Width, Route.Height));
			EXPECT_EQ(GLastViewTelemetry.GBuffer.GBufferAttachmentBytes, GBufferContract::CalculateTargetBytes(Route.Width, Route.Height));
			if (OrderIndex == 0u)
				FirstThumbnailDebug = DebugPixels;
			if (OrderIndex + 1u == GBufferRouteOrder.size())
				EXPECT_EQ(DebugPixels, FirstThumbnailDebug);
		}
		// Count requests debug resources but is rejected by the debug draw. Keep scene color
		// even though the isolated deferred pass also produced a texture.
		EXPECT_EQ(CaptureViewRoute(ViewRouteCases.front(), EGBufferDebugMode::Count), RoutePixels.front());
		EXPECT_EQ(GLastViewTelemetry.GBuffer.GBufferDebugViews, 0u);
		EXPECT_EQ(GLastViewTelemetry.GBuffer.GBufferDebugFailures, 1u);
		EXPECT_GT(GLastViewTelemetry.Deferred.DeferredDirectionalOutputBytes, 0u);
		SetViewRenderTelemetrySink(nullptr);

		const FVector3 SimpleElementForward{1.0, 1.0, -0.5};
		uint64 SimpleDraws = 0, GizmoDraws = 0;
		const Durin::FByteBuffer SimpleElementPixels = RenderOverlayCapture(
			Renderer, Scene.get(), SimpleElementForward, false, &SimpleDraws);
		ASSERT_EQ(SimpleElementPixels.size(), 129u * 129u * 4u);
		EXPECT_GT(CountVisiblePixels(SimpleElementPixels), 100u);
		const auto GizmoPixels = RenderOverlayCapture(Renderer, Scene.get(), SimpleElementForward, true, &GizmoDraws);
		ASSERT_EQ(GizmoPixels.size(), SimpleElementPixels.size());
		EXPECT_EQ(GizmoDraws, SimpleDraws + 2); // One X-ray draw and one visible draw for the arrow.
		EXPECT_GT(CountVisiblePixels(GizmoPixels), CountVisiblePixels(SimpleElementPixels));
		ASSERT_TRUE(Renderer.RequestResourceInvalidation(
			ERendererResourceInvalidationCause::Device).bSuccess);
		FlushRenderingCommands();
		const Durin::FByteBuffer RecoveredSimpleElementPixels =
			RenderOverlayCapture(Renderer, Scene.get(), SimpleElementForward);
		EXPECT_EQ(RecoveredSimpleElementPixels, SimpleElementPixels);

		FSceneInterfaceTestAccess::ReleaseScene(Scene);
		RendererLifecycle.Shutdown();
		ShutdownRenderingThread();
		FRHICommandListImmediate::Get().SwitchPipeline(ERHIPipeline::None);
		RHIExit();
	}

	TEST_F(FEditorGridVulkanTests, RDGAllocatorDetachesExportsAndReusesTransientDescriptors)
	{
		ASSERT_EQ(GDynamicRHI, nullptr);
		FModuleManager::Get().LoadModule("RenderCore");
		RHIInit(Durin::Tests::GetVulkanEngineTestInitializationContext());
		ASSERT_NE(GDynamicRHI, nullptr);
		InitRenderingThread();

		auto Captures = std::make_shared<std::array<FRDGCapture, 9>>();
		EnqueueRenderCommand("RDGDescriptorReuseContract",
			[Captures](FRHICommandListImmediate& CommandList) {
				FRendererResourceCoordinator Coordinator;
				FRendererRDGAllocator Allocator(Coordinator);
				FTextureRHIRef ExportedTexture;
				FBufferRHIRef ExportedBuffer;
				const std::array<std::string_view, 9> Names{
					"Diagnostic.First", "Diagnostic.Export",
					"Diagnostic.AfterExport", "Diagnostic.Renamed",
					"Diagnostic.ManualRetry", "Diagnostic.ShaderReload",
					"Diagnostic.DeviceInvalidated", "Diagnostic.DeviceReused",
					"Diagnostic.Released"};
				for (size_t Index = 0; Index < Names.size(); ++Index)
				{
					if (Index == 4 || Index == 5 || Index == 6)
					{
						// Omit release callbacks to exercise allocator-owned protection.
						const auto Cause = Index == 4
							? ERendererResourceInvalidationCause::ManualRetry
							: Index == 5
								? ERendererResourceInvalidationCause::ShaderChanged
								: ERendererResourceInvalidationCause::Device;
						Coordinator.Apply_RenderThread(Cause, {});
					}
					if (Index == 8) Allocator.Release_RenderThread();
					FRDGBuilder Builder;
					Builder.BeginCapture();
					const auto Texture = Builder.CreateTexture(
						FRDGTextureDesc{.Texture =
							FRHITextureCreateDesc::Create2D(Names[Index].data(), 32, 16,
								EPixelFormat::RGBA8_UNORM)
								.SetFlags(ETextureCreateFlags::RenderTargetable)},
						Names[Index]);
					RDGTest::AddPass(Builder, "Write", ERDGPassType::Graphics,
						RDGTest::FClearColor{{Texture, {ERHITextureAspect::Color, 0, 1, 0, 1}}});
					const auto Buffer = Builder.CreateBuffer(
						FRDGBufferDesc{.Buffer = FRHIBufferDesc(
							64, 4, EBufferUsageFlags::UnorderedAccess)}, "Buffer");
					const auto Compute = RDGTest::AddPass(Builder, "Compute", ERDGPassType::Compute,
						RDGTest::FBuffer{{Buffer, 0, 64, ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true}});
					if (Index == 1)
					{
						Builder.QueueTextureExtraction(Texture, &ExportedTexture,
							ERHIAccess::ColorAttachmentReadWrite);
						Builder.QueueBufferExtraction(Buffer, &ExportedBuffer,
							ERHIAccess::ComputeShaderReadWrite);
					}

					Builder.Execute(CommandList, &Allocator);

					(*Captures)[Index] = Builder.Capture();
				}
				Allocator.Release_RenderThread();
			});
		FlushRenderingCommands();
		for (const auto& Capture : *Captures)
		{
			ASSERT_EQ(Capture.Resources.size(), 2u);
			EXPECT_NE(Capture.Resources[0].PhysicalAllocationId, 0u);
		}
		EXPECT_EQ((*Captures)[0].Resources[0].AllocationDisposition, "reuse-miss");
		EXPECT_EQ((*Captures)[1].Resources[0].AllocationDisposition, "reuse-hit");
		EXPECT_EQ((*Captures)[0].Resources[0].PhysicalAllocationId,
			(*Captures)[1].Resources[0].PhysicalAllocationId);

		EXPECT_EQ((*Captures)[1].AllocationStatistics.RetainedResources, 0u);
		EXPECT_EQ((*Captures)[1].AllocationStatistics.RetainedBytes, 0u);
		for (size_t Resource = 0; Resource < 2; ++Resource)
		{
			EXPECT_EQ((*Captures)[0].Resources[Resource].PhysicalAllocationId,
				(*Captures)[1].Resources[Resource].PhysicalAllocationId);
			EXPECT_NE((*Captures)[1].Resources[Resource].PhysicalAllocationId,
				(*Captures)[2].Resources[Resource].PhysicalAllocationId);
			EXPECT_EQ((*Captures)[2].Resources[Resource].AllocationDisposition, "reuse-miss");
			EXPECT_EQ((*Captures)[3].Resources[Resource].AllocationDisposition, "reuse-hit");
			EXPECT_EQ((*Captures)[2].Resources[Resource].PhysicalAllocationId,
				(*Captures)[3].Resources[Resource].PhysicalAllocationId);
			for (size_t Index : {4u, 5u, 7u})
			{
				EXPECT_EQ((*Captures)[Index].Resources[Resource].AllocationDisposition,
					"reuse-hit");
				EXPECT_EQ((*Captures)[Index].Resources[Resource].PhysicalAllocationId,
					(*Captures)[Index - 1].Resources[Resource].PhysicalAllocationId);
			}
			for (size_t Index : {6u, 8u})
				EXPECT_EQ((*Captures)[Index].Resources[Resource].AllocationDisposition,
					"reuse-miss");
		}
		for (size_t Index = 2; Index < Captures->size(); ++Index)
		{
			EXPECT_EQ((*Captures)[Index].AllocationStatistics.RetainedResources, 2u);
			EXPECT_EQ((*Captures)[Index].AllocationStatistics.RetainedBytes,
				(*Captures)[0].AllocationStatistics.RetainedBytes);
		}

		ShutdownRenderingThread();
		FRHICommandListImmediate::Get().SwitchPipeline(ERHIPipeline::None);
		RHIExit();
	}

	TEST_F(FEditorGridVulkanTests, GBufferPipelinesResolveAcrossInvalidation)
	{
		ASSERT_EQ(GDynamicRHI, nullptr);
		FModuleManager::Get().LoadModule("RenderCore");
		RHIInit(Durin::Tests::GetVulkanEngineTestInitializationContext());
		ASSERT_NE(GDynamicRHI, nullptr);
		InitRenderingThread();

		FRendererResourceCoordinator Coordinator;
		auto* MaterialObject = NewObject<DMaterial>();
		ASSERT_TRUE(RequestMaterialRecompile(*MaterialObject));
		FAssetCompilingManager::Get().FinishCompilationForObject(*MaterialObject);
		const FMaterialRenderData MaterialData = Testing::CaptureMaterialRenderData(*MaterialObject);
		ASSERT_TRUE(MaterialData.ShaderMap);
		std::array<FMeshDrawDescription, 2> Draws;
		EnqueueRenderCommand("PrepareGBufferDraws", [&Draws, MaterialData](FRHICommandListImmediate&) {
			const std::array Domains{FStaticMeshBatchBinding{}.GetFactoryKey(), FSplineMeshBatchBinding{}.GetFactoryKey()};
			for (size_t Index = 0; Index < Draws.size(); ++Index)
			{
				auto& Draw = Draws[Index];
				Draw.Material = MaterialData;
				Draw.PipelinePass = RendererPrivate::EMeshPipelinePass::GBuffer;
				auto& Key = Draw.PipelineKey;
				Key.Material = MaterialData.PlanningPassIdentity;
				Key.Depth.bEnableTest = true;
				Key.Depth.bEnableWrite = true;
				Key.Depth.CompareOp = ERHIDepthCompareOp::Greater;
				Key.FactoryKey = Domains[Index];
				Key.LayoutKey = Index == 0 ? FStaticMeshBatchBinding{}.GetLayoutKey() : FSplineMeshBatchBinding{}.GetLayoutKey();
				Key.VertexDeclaration = MakeGBufferVertexDeclaration(Key.FactoryKey);
				ASSERT_NE(Key.VertexDeclaration, nullptr);
			}
		});
		FlushRenderingCommands();
		auto Resolve = [&](const FMeshDrawDescription& Draw, bool bModelData = false) {
			return RendererPrivate::ResolveGBufferPipeline(Draw, Draw.PipelineKey.VertexDeclaration,
				bModelData, Coordinator.GetSnapshot_RenderThread().Generation);
		};
		auto PreparePipeline = [&](size_t Index, std::optional<ERendererResourceInvalidationCause> Cause = {}) {
			EXPECT_TRUE(PumpValidationFrames([&](FRHICommandListImmediate&) {
				if (Cause)
				{
					Coordinator.Apply_RenderThread(*Cause, {});
					Cause.reset();
				}
				return Resolve(Draws[Index]) != nullptr;
			}));
		};
		auto CaptureNative = [&] {
			FGraphicsPipelineStateRHIRef Native;
			EXPECT_TRUE(PumpValidationFrames([&](FRHICommandListImmediate& Commands) {
				const auto Prepared = Resolve(Draws[0]);
				if (!Prepared) return false;
				auto Initializer = Prepared->GetState().AsGraphicsPipelineStateInitializer();
				Initializer.SetRenderTargets(RenderTargetLayouts::MakeGBufferTargets());
				auto PSO = PipelineStateCache::GetAndOrCreateGraphicsPipelineState(Commands, Initializer);
				if (!PSO || PSO->Wait() != ERHIPipelineState::Ready) return false;
				Native = PSO->GetRHIPipeline();
				return true;
			}));
			return Native;
		};
		PreparePipeline(0);
		std::shared_ptr<const RendererPrivate::FMeshPassPipeline> Retained;
		EXPECT_TRUE(PumpValidationFrames([&](FRHICommandListImmediate&) {
			Retained = Resolve(Draws[0]);
			return Retained != nullptr;
		}));
		EXPECT_TRUE(PumpValidationFrames([&](FRHICommandListImmediate&) {
			if (!Retained) return false;
			auto Equivalent = Draws[0];
			Equivalent.PipelineKey.VertexDeclaration = MakeGBufferVertexDeclaration(Equivalent.PipelineKey.FactoryKey);
			const auto SameLayout = Resolve(Equivalent);
			EXPECT_TRUE(SameLayout && SameLayout->GetPipelineId() == Retained->GetPipelineId());
			if (SameLayout)
				EXPECT_EQ(SameLayout->GetShaders().FragmentLayout, Retained->GetShaders().FragmentLayout);
			auto ClearCoat = Equivalent;
			ClearCoat.PipelineKey.Material.ShaderMap.ShadingModel = FMaterialShaderShadingModelKey(EMaterialShadingModel::ClearCoat);
			EXPECT_FALSE(RendererPrivate::IsGBufferLayoutSupported(ClearCoat.PipelineKey.Material, false));
			EXPECT_FALSE(Resolve(ClearCoat));
			EXPECT_EQ(RendererPrivate::IsGBufferLayoutSupported(ClearCoat.PipelineKey.Material, true),
				GDynamicRHI->RHIGetCapabilities()->MaxColorAttachments >= 5);
			if (GDynamicRHI->RHIGetCapabilities()->MaxColorAttachments >= 5)
			{
				const auto Extended = Resolve(Equivalent, true);
				EXPECT_TRUE(Extended);
				if (Extended)
				{
					EXPECT_EQ(Extended->GetPipelineId(), Retained->GetPipelineId());
					EXPECT_EQ(Retained->GetStaticVariant().NumColorRenderTargets, 4u);
					EXPECT_EQ(Extended->GetStaticVariant().NumColorRenderTargets, 5u);
				}
			}
			Retained.reset();
			return true;
		}));
		auto WarmPipeline = CaptureNative();
		EXPECT_TRUE(WarmPipeline);
		const auto WarmCreations = GDynamicRHI->RHIGetPipelineCacheStatistics().GraphicsPipelines.NativeCreations;
		PreparePipeline(0, ERendererResourceInvalidationCause::ManualRetry);
		EXPECT_EQ(CaptureNative(), WarmPipeline);
		EXPECT_EQ(GDynamicRHI->RHIGetPipelineCacheStatistics().GraphicsPipelines.NativeCreations, WarmCreations);
		WarmPipeline = nullptr;
		PreparePipeline(1);
		PreparePipeline(0, ERendererResourceInvalidationCause::ShaderChanged);
		PreparePipeline(0, ERendererResourceInvalidationCause::Device);
		EnqueueRenderCommand("ReleaseGBufferShaders", [](FRHICommandListImmediate&) {
			FMaterialShaderMap::ReleaseRHIForAllResources();
		});
		FlushRenderingCommands();
		PreparePipeline(0);
		EnqueueRenderCommand("ReleaseGBufferDraws", [&Draws](FRHICommandListImmediate&) {
			Draws = {};
			FMaterialShaderMap::ReleaseRHIForAllResources();
		});
		FlushRenderingCommands();
		ShutdownRenderingThread();
		FRHICommandListImmediate::Get().SwitchPipeline(ERHIPipeline::None);
		RHIExit();
	}

	TEST_F(FEditorGridVulkanTests, GroundTruthAmbientOcclusionBuildsFullAndHalfResolutionPasses)
	{
		ASSERT_EQ(GDynamicRHI, nullptr);
		FModuleManager::Get().LoadModule("RenderCore");
		RHIInit(Durin::Tests::GetVulkanEngineTestInitializationContext());
		ASSERT_NE(GDynamicRHI, nullptr);
		InitRenderingThread();
		CompileGlobalShaderMap();

		FRendererResourceCoordinator Coordinator;
		FFullscreenGeometryResources FullscreenGeometry;
		FTextureRHIRef Normals, Surface, Depth;
		FSceneView View;
		View.ViewRect.Width = 65;
		View.ViewRect.Height = 33;
		EnqueueRenderCommand("CreateGTAOInputs",
			[&Normals, &Surface, &Depth](FRHICommandListImmediate& CommandList) {
				FValidationFrame Frame(CommandList);
				const auto ColorDesc = FRHITextureCreateDesc::Create2D(
										   "GTAOInputColor", 65, 33,
										   EPixelFormat::RGBA8_UNORM
				)
										   .SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource);
				const auto DepthDesc = FRHITextureCreateDesc::Create2D(
										   "GTAOInputDepth", 65, 33,
										   EPixelFormat::D32
				)
										   .SetFlags(ETextureCreateFlags::DepthStencilTargetable | ETextureCreateFlags::ShaderResource);
				Normals = RHICreateTexture(ColorDesc);
				Surface = RHICreateTexture(ColorDesc);
				Depth = RHICreateTexture(DepthDesc);
				ASSERT_NE(Normals, nullptr);
				ASSERT_NE(Surface, nullptr);
				ASSERT_NE(Depth, nullptr);
				const FRHITextureSubresourceRange ColorRange{
					ERHITextureAspect::Color, 0, 1, 0, 1
				};
				const FRHITextureSubresourceRange DepthRange{
					ERHITextureAspect::Depth, 0, 1, 0, 1
				};
				CommandList.TransitionTextures(std::array{
					FRHITextureTransition{Normals, ColorRange, ERHIAccess::Discard, ERHIAccess::GraphicsShaderRead},
					FRHITextureTransition{Surface, ColorRange, ERHIAccess::Discard, ERHIAccess::GraphicsShaderRead},
					FRHITextureTransition{Depth, DepthRange, ERHIAccess::Discard, ERHIAccess::GraphicsShaderRead}
				});
			});
		FlushRenderingCommands();
		for (bool bHalf : {true, false})
		{
			const std::optional Request{FAmbientOcclusionPassSettings{
				.Quality = bHalf ? EGroundTruthAmbientOcclusionQuality::HalfResolution : EGroundTruthAmbientOcclusionQuality::FullResolution,
				.DebugMode = bHalf ? EGroundTruthAmbientOcclusionDebugMode::Raw : EGroundTruthAmbientOcclusionDebugMode::Disabled}};
			std::optional<FAmbientOcclusionPassSettings> Prepared;
			const bool bPrepared = PumpValidationFrames([&](FRHICommandListImmediate& Commands) {
				std::vector<std::shared_ptr<FPipelineState>> Requests;
				FViewResourcePreparation Demand{bHalf ? nullptr : &Requests};
				Prepared = PrepareAmbientOcclusion_RenderThread(Commands, FullscreenGeometry, Demand, Request);
				if (Prepared) EXPECT_EQ(Requests.size(), bHalf ? 0u : 6u);
				return Prepared.has_value();
			});
			EXPECT_TRUE(bPrepared);
			if (!bPrepared) continue;
			PumpValidationFrames([&](FRHICommandListImmediate& Commands) {
				FRDGBuilder Graph;
				const auto Import = [&](const FTextureRHIRef& Texture, std::string_view Name) {
					return Graph.RegisterExternalTexture(Texture, Name, ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderRead);
				};
				const auto NormalInput = Import(Normals, "GTAO.TestNormals");
				const auto SurfaceInput = Import(Surface, "GTAO.TestSurface");
				const FGBufferGraphOutput GBuffer{
					.Textures = FGBufferTextures{{SurfaceInput, NormalInput, SurfaceInput}},
					.Depth = Import(Depth, "GTAO.TestDepth")};
				FRendererRDGAllocator Allocator(Coordinator);
				FSceneRenderTelemetry Telemetry;
				const auto Output = AddAmbientOcclusionPasses(Graph, Commands,
					{.View = View, .GBuffer = GBuffer, .Allocator = Allocator,
					 .FullscreenGeometry = FullscreenGeometry, .Telemetry = Telemetry, .Extent = {65, 33}, .Prepared = Prepared});
				const auto& Texture = bHalf ? Output.Resolved : Output.Filtered;
				EXPECT_TRUE(Texture);
				if (!Texture) return true;
				FTextureRHIRef Visibility, Selector;
				if (bHalf && Output.Selector)
					Graph.QueueTextureExtraction(Output.Selector->Texture, &Selector, ERHIAccess::GraphicsShaderRead);
				Graph.QueueTextureExtraction(Texture->Texture, &Visibility, ERHIAccess::GraphicsShaderRead);
				Graph.Execute(Commands, &Allocator);

				const auto& Stats = Telemetry.View.AmbientOcclusion;
				EXPECT_TRUE(Visibility);
				if (Visibility)
				{
					EXPECT_EQ(Visibility->GetSizeX(), 65u);
					EXPECT_EQ(Visibility->GetSizeY(), 33u);
					EXPECT_EQ(Visibility->GetFormat(), EPixelFormat::R8_UNORM);
				}
				EXPECT_EQ(Output.Selector != nullptr, bHalf);
				if (bHalf)
				{
					EXPECT_TRUE(Selector);
					if (Selector)
					{
						EXPECT_EQ(Selector->GetSizeX(), 33u);
						EXPECT_EQ(Selector->GetSizeY(), 17u);
					}
				}
				EXPECT_EQ(Stats.GroundTruthAmbientOcclusionEnabledViews, 1u);
				EXPECT_EQ(Stats.GroundTruthAmbientOcclusionDebugViews, bHalf ? 1u : 0u);
				FRDGBuilder MissingInputs;
				FSceneRenderTelemetry FailedTelemetry;
				const auto Failed = AddAmbientOcclusionPasses(MissingInputs, Commands,
					{.View = View, .GBuffer = {}, .Allocator = Allocator,
					 .FullscreenGeometry = FullscreenGeometry, .Telemetry = FailedTelemetry, .Extent = {65, 33}, .Prepared = Prepared});
				EXPECT_FALSE(Failed.Filtered || Failed.RawDiagnostic || Failed.Resolved || Failed.Selector);
				MissingInputs.Execute(Commands, &Allocator);
				EXPECT_EQ(FailedTelemetry.View.AmbientOcclusion.GroundTruthAmbientOcclusionAttemptedViews, 1u);
				EXPECT_EQ(FailedTelemetry.View.AmbientOcclusion.GroundTruthAmbientOcclusionUnavailableViews, 1u);
				EXPECT_EQ(FailedTelemetry.View.AmbientOcclusion.GroundTruthAmbientOcclusionEnabledViews, 0u);
				Allocator.Release_RenderThread();
				return true;
			});
		}
		PumpValidationFrames([&](FRHICommandListImmediate&) {
			FullscreenGeometry.ReleaseResources_RenderThread();
			Normals = Surface = Depth = nullptr;
			return true;
		});

		ShutdownRenderingThread();
		FRHICommandListImmediate::Get().SwitchPipeline(ERHIPipeline::None);
		RHIExit();
	}

	TEST_F(FEditorGridVulkanTests, DeferredLightingReusesAndRecreatesVolumeResources)
	{
		ASSERT_EQ(GDynamicRHI, nullptr);
		FModuleManager::Get().LoadModule("RenderCore");
		RHIInit(Durin::Tests::GetVulkanEngineTestInitializationContext());
		ASSERT_NE(GDynamicRHI, nullptr);
		InitRenderingThread();
		CompileGlobalShaderMap();

		FFullscreenGeometryResources FullscreenGeometry;
		FDeferredLightingResources Resources;
		auto PrepareDeferred = [&](bool bPrecache, bool bLightVolumes) {
			return PumpValidationFrames([&](FRHICommandListImmediate& Commands) {
				std::vector<std::shared_ptr<FPipelineState>> Requests;
				FViewResourcePreparation Demand{bPrecache ? &Requests : nullptr};
				FViewResourcePreparation::FBatch Batch(Demand);
				if (!DeferredLighting::PrepareResources(Commands, FullscreenGeometry, Resources, Batch,
					true, true, bLightVolumes)) return false;
				EXPECT_EQ(Batch.GetPipelineCount(), bPrecache ? 3u : 0u);
				return true;
			});
		};
		EXPECT_TRUE(PrepareDeferred(true, false));
		EXPECT_FALSE(Resources.VolumeVertices);
		EXPECT_TRUE(PrepareDeferred(false, true));
		EXPECT_TRUE(Resources.VolumeVertices && Resources.VolumeIndices && Resources.FallbackShadowSampler);
		const auto* Vertices = Resources.VolumeVertices.GetReference();
		const auto* Sampler = Resources.FallbackShadowSampler.GetReference();
		EXPECT_TRUE(PrepareDeferred(false, true));
		EXPECT_EQ(Resources.VolumeVertices.GetReference(), Vertices);
		EXPECT_EQ(Resources.FallbackShadowSampler.GetReference(), Sampler);

		auto Release = [&] {
			EnqueueRenderCommand("ReleaseDeferredLighting", [&](FRHICommandListImmediate&) {
				Resources = {};
				FullscreenGeometry.ReleaseResources_RenderThread();
			});
			FlushRenderingCommands();
		};
		Release();
		EXPECT_TRUE(PrepareDeferred(false, true));
		EXPECT_TRUE(Resources.VolumeVertices && Resources.VolumeIndices && Resources.FallbackShadowSampler);
		Release();
		ShutdownRenderingThread();
		FRHICommandListImmediate::Get().SwitchPipeline(ERHIPipeline::None);
		RHIExit();
	}

	TEST_F(FEditorGridVulkanTests, WindowBackedPresentPreservesDisplaySettingsAcrossResizeAndToggles)
	{
		class FTestApplication final : public FGenericApplication
		{
		public:
			explicit FTestApplication(std::shared_ptr<FGenericWindow> InWindow)
				: Window(std::move(InWindow))
			{
			}

			auto FindWindowByNativeWindowHandle(void* NativeWindowHandle)
				-> std::shared_ptr<FGenericWindow> override
			{
				return Window != nullptr
							   && Window->GetOSNativeWindowHandle() == NativeWindowHandle ?
						   Window :
						   nullptr;
			}

			std::shared_ptr<FGenericWindow> Window;
		};

		InitializeApplicationCore();
		auto Window = MakePlatformWindow();
		auto Definition = std::make_shared<FGenericWindowDefinition>();
		Definition->XDesiredPositionOnScreen = 0.0f;
		Definition->YDesiredPositionOnScreen = 0.0f;
		Definition->WidthDesiredOnScreen = 96.0f;
		Definition->HeightDesiredOnScreen = 64.0f;
		Definition->Title = "HDR display mapping present validation";
		Window->Initialize(Definition);
		ASSERT_NE(Window->GetOSNativeWindowHandle(), nullptr);
		GApp = std::make_shared<FTestApplication>(Window);

		ASSERT_EQ(GDynamicRHI, nullptr);
		FModuleManager::Get().LoadModule("RenderCore");
		RHIInit(FRHIInitializationContext::Presentation({
			.PlatformTarget = Window->GetPresentationTarget()}));
		ASSERT_NE(GDynamicRHI, nullptr);
		InitRenderingThread();
		FRendererModule Renderer;
		FModuleTestHarness RendererLifecycle("HDRDisplayMappingPresentTest");
		RendererLifecycle.Start(Renderer);
		auto Scene = Renderer.CreateScene();
		FSceneViewStateOwner ViewStateOwner = Renderer.CreateViewState();
		ASSERT_TRUE(ViewStateOwner);
		const FSceneViewStateId ViewStateId = ViewStateOwner.GetId();

		TRefCountPtr<FRHIViewport> Viewport = GDynamicRHI->RHICreateViewport({
			.PresentationTarget = {.PlatformTarget = Window->GetPresentationTarget()},
			.SizeX = 96,
			.SizeY = 64,
			.PreferredPixelFormat = EPixelFormat::SRGBA8_UNORM,
			.PresentationPolicy = EViewportPresentationPolicy::FramePaced});
		ASSERT_NE(Viewport, nullptr);
		uint64 RecordedDraws = 0;
		auto RenderPresent = [&Renderer, &Viewport, &Scene, &RecordedDraws, ViewStateId](
								 uint32 Width,
								 uint32 Height,
								 float ExposureEV,
								 bool bEnableFXAA,
								 bool bEnableContactShadows,
								 bool bEditorAssistance,
								 bool bGBufferDebug = false, const char* ExpectedPass = nullptr
							 ) {
			const auto Preparation = FRenderResourcePreparation::Create();
			FTextureRHIRef PreparationTarget;
			FSceneViewInitOptions View = bGBufferDebug ? MakeGridView({1.0, 1.0, -0.5}) : FSceneViewInitOptions{};
			View.EditorGrid.bVisible = bEditorAssistance;
			View.ViewState = ViewStateId;
			View.UnconstrainedViewRect.Width = Width;
			View.UnconstrainedViewRect.Height = Height;
			View.ClearColor = {4.0f, 2.0f, 0.5f, 0.5f};
			View.Settings.PostProcess.ExposureEV = ExposureEV;
			View.Settings.PostProcess.bEnableFXAA = bEnableFXAA;
			View.Settings.DirectionalShadow.bEnableContactShadows = bEnableContactShadows;
			FSceneViewRenderOptions Options;
			if (bGBufferDebug) Options.DeferredDirectionalDebugMode = EDeferredDirectionalDebugMode::Final;
			Options.GBufferDebugMode = bGBufferDebug ? EGBufferDebugMode::ReconstructionError : EGBufferDebugMode::Disabled;
			auto Result = ERenderViewResult::RendererResourcesPending;
			PumpValidationFrames([&](FRHICommandListImmediate& Commands) {
				if (!PreparationTarget)
					PreparationTarget = GDynamicRHI->RHICreateTexture(Commands,
						FRHITextureCreateDesc::Create2D("PresentPreparation", Width, Height, Viewport->GetFormat())
						.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource));
				const auto State = PrepareValidationView(Renderer, Commands,
					Durin::FSceneViewFamily(Scene.get(), View, Options, true), PreparationTarget, Preparation);
				if (State == ERenderResourcePreparationState::Pending) return false;
				if (State != ERenderResourcePreparationState::Ready)
				{
					Result = ERenderViewResult::RendererResourcesUnavailable;
					return true;
				}
				// Acquiring a swapchain image belongs only to the activated draw frame.
				Commands.BeginDrawingViewport(Viewport, nullptr);
				FTextureRHIRef BackBuffer = GDynamicRHI->RHIGetViewportBackBuffer(Viewport);
				EXPECT_NE(BackBuffer, nullptr);
				if (BackBuffer)
				{
					FSceneViewFamily Family(Scene.get(), View, Options, true);
					Family.bCaptureGraph = true;
					const auto Before = Commands.GetNumRecordedDrawCommands();
					const auto Outcome = Renderer.RenderViewFamily_RenderThread(Commands, Family, BackBuffer);
					RecordedDraws = Commands.GetNumRecordedDrawCommands() - Before;
					Result = Outcome.Result;
					EXPECT_TRUE(Outcome.GraphCapture);
					if (Outcome.GraphCapture)
					{
						const auto& Passes = Outcome.GraphCapture->Passes;
						// A viewport smaller than the swapchain uses the family output path.
						if (ExpectedPass)
						{
							const auto ScopedName = std::format("View[0]/{}", ExpectedPass);
							EXPECT_TRUE(std::ranges::any_of(Passes, [&](const auto& Pass) {
								return Pass.Name == ExpectedPass || Pass.Name == ScopedName;
							})) << ExpectedPass;
						}
						const auto Overlay = std::ranges::find_if(Passes, [](const auto& Pass) {
							return Pass.Name.ends_with("Scene.EditorAssistance");
						});
						EXPECT_EQ(Overlay != Passes.end(), bEditorAssistance);
						if (Overlay != Passes.end()) EXPECT_TRUE(Overlay->bRaster);
					}
				}
				else Result = ERenderViewResult::InvalidOutput;
				Commands.EndDrawingViewport(Viewport, Result == ERenderViewResult::Success, false);
				return true;
			});
			PreparationTarget = nullptr;
			return Result;
		};

		const auto ResizeViewport = [&](uint32 Width, uint32 Height) {
			Window->ReshapeWindow(0, 0, Width, Height);
			GDynamicRHI->RHIResizeViewport(Viewport, Width, Height, false);
			FlushRenderingCommands();
		};
		EXPECT_EQ(RenderPresent(96, 64, 0.0f, false, false, false), ERenderViewResult::Success);
		ResizeViewport(128, 72);
		EXPECT_EQ(RenderPresent(128, 72, -2.0f, true, true, false), ERenderViewResult::Success);
		ResizeViewport(96, 64);
		EXPECT_EQ(RenderPresent(96, 64, 1.0f, false, false, false), ERenderViewResult::Success);
		ResizeViewport(129, 129);
		EXPECT_EQ(RenderPresent(129, 129, 0.0f, true, false, false, false, "Scene.ProductionDeferred"), ERenderViewResult::Success);
		EXPECT_EQ(RenderPresent(129, 129, 0.0f, true, false, false, true), ERenderViewResult::Success);
		const auto WithoutGrid = RecordedDraws;
		SetViewRenderTelemetrySink(CaptureViewTelemetry);
		EXPECT_EQ(RenderPresent(129, 129, 0.0f, true, false, true, true), ERenderViewResult::Success);
		EXPECT_EQ(RecordedDraws, WithoutGrid + 1);
		EXPECT_EQ(GLastViewTelemetry.Deferred.DeferredDirectionalEnabledViews, 1u);
		EXPECT_EQ(GLastViewTelemetry.Deferred.DeferredDirectionalUnavailableViews, 0u);
		EXPECT_EQ(GLastViewTelemetry.Deferred.DeferredDirectionalPassFailures, 0u);
		EXPECT_GT(GLastViewTelemetry.Deferred.DeferredDirectionalOutputBytes, 0u);
		EXPECT_EQ(GLastViewTelemetry.GBuffer.GBufferAttachmentBytes, GLastViewTelemetry.Deferred.DeferredDirectionalOutputBytes / 8u * GBufferContract::BytesPerPixel);
		SetViewRenderTelemetrySink(nullptr);

		Viewport = nullptr;
		ViewStateOwner.Reset();
		FlushRenderingCommands();
		FSceneInterfaceTestAccess::ReleaseScene(Scene);
		RendererLifecycle.Shutdown();
		FlushRenderingCommands();
		ShutdownRenderingThread();
		FRHICommandListImmediate::Get().SwitchPipeline(ERHIPipeline::None);
		RHIExit();
		GApp = nullptr;
		Window.reset();
		ShutdownApplicationCore();
	}
} // namespace Durin
