#include "NativeRHITestTiming.h"
#include "../../SceneViewWarmup.h"
#include <gtest/gtest.h>
#include "Tasks/TaskScheduler.h"

#include "VulkanEngineTestSupport.h"
#include "CoreGlobals.h"
#include "DynamicRHI.h"
#include "HAL/PlatformLTS.h"
#include "Modules/ModuleManager.h"
#include "Modules/ModuleTestSupport.h"
#include "NativeTestSupport.h"
#include "Shader/GlobalShader.h"
#include "Misc/Paths.h"
#include "Misc/RuntimePaths.h"
#include "RHI.h"
#include "RHICommandList.h"
#include "RDG/RDGDiagnostics.h"
#include "RenderingThread.h"
#include "RendererModule.h"
#include "Rendering/SceneInterface.h"

namespace Durin
{

	TEST(FPostProcessVulkanTests, CopyAndFXAAReusePipelinesAndFollowSuccessfulShaderPublication)
	{
		ASSERT_TRUE(InitializeTaskScheduler(2));
		struct FTaskScope { ~FTaskScope() { ShutdownTaskScheduler(); } } TaskScope;
		if (!GIsGameThreadIdInitialized)
		{
			GGameThreadId = FPlatformLTS::GetCurrentThreadId();
			GIsGameThreadIdInitialized = true;
		}
		// ShaderBuild freezes its mounts on startup. Give this test process its own engine shader tree.
		const auto Engine = Testing::GetTestWorkDirectory() / "Engine";
		const auto Source = Engine / "Shaders" / "Slang";
		std::filesystem::create_directories(Source);
		std::filesystem::copy(std::filesystem::path(FPaths::EngineDir()) / "Shaders" / "Slang", Source,
			std::filesystem::copy_options::recursive | std::filesystem::copy_options::overwrite_existing);
		FRuntimePathContext Paths;
		Paths.Bindings = {{"Engine", Engine.generic_string() + "/"},
			{"EngineContent", FPaths::EngineContentDir()}, {"ThirdParty", FPaths::EngineThirdPartyRuntimeBinariesDir()}};
		ASSERT_TRUE(PublishRuntimePathContext(std::move(Paths)));
		FModuleManager::Get().LoadModuleChecked("ShaderBuild");
		Durin::Testing::InitializeTestRHI(Tests::GetVulkanEngineTestInitializationContext());
		ASSERT_NE(GDynamicRHI, nullptr);
		InitRenderingThread();
		FRendererModule Renderer;
		FModuleTestHarness Lifecycle("PostProcessDemand");
		Lifecycle.Start(Renderer);
		FScenePtr Scene;
		struct FCleanup
		{
			FModuleTestHarness& Lifecycle;
			FScenePtr& Scene;
			~FCleanup()
			{
				if (Scene)
				{
					Scene->Release();
					Scene.reset();
					FlushRenderingCommands();
				}
				Lifecycle.Shutdown();
				ShutdownRenderingThread();
				FRHICommandListImmediate::Get().SwitchPipeline(ERHIPipeline::None);
				Durin::Testing::ExitTestRHI();
				FModuleManager::Get().ShutdownModule("ShaderBuild");
			}
		} Cleanup{Lifecycle, Scene};
		Scene = Renderer.CreateScene();
		auto Prepare = [&](bool FXAA, EPixelFormat Format, FByteBuffer* Pixels = nullptr,
			bool Bloom = false, float Brightness = 0.0f, FRDGCapture* Capture = nullptr,
			EBloomResolution BloomResolution = EBloomResolution::Half) {
			Durin::Testing::FScopedTestPhase PreparePhase("PostProcessPreparation");
			FTextureRHIRef Output;
			auto State = ERenderViewResult::RendererResourcesPending;
			const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
			do
			{
				EnqueueRenderCommand("PreparePostProcessDemand", [&](FRHICommandListImmediate& Commands) {
					++GRenderFrameCounterRenderThread;
					Commands.SwitchPipeline(ERHIPipeline::Graphics);
					Commands.GetExecutor().SubmitBeginFrame();
					Renderer.BeginFrame_RenderThread(Commands);
					if (!Output) Output = GDynamicRHI->RHICreateTexture(Commands,
						FRHITextureCreateDesc::Create2D("PostProcessDemand", 32, 32, Format)
							.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource | ETextureCreateFlags::CPUReadback));
					ASSERT_TRUE(Output);
					FSceneViewInitOptions View;
					View.UnconstrainedViewRect.Width = 32; View.UnconstrainedViewRect.Height = 32;
					View.Settings.Mode.RenderMode = ERenderMode::Unlit;
					View.Settings.PostProcess.bEnableFXAA = FXAA;
					View.Settings.PostProcess.bEnableBloom = Bloom;
					View.Settings.PostProcess.BloomResolution = BloomResolution;
					State = Durin::Tests::WarmupView(Renderer, Commands, Durin::FSceneViewFamily(Scene.get(), View), Output);
					Commands.GetExecutor().SubmitEndFrame();
				});
				FlushRenderingCommands();
				if (State != ERenderViewResult::RendererResourcesPending) break;
				std::this_thread::sleep_for(std::chrono::milliseconds(1));
			} while (std::chrono::steady_clock::now() < Deadline);
			EXPECT_EQ(State, ERenderViewResult::Success);
			if (Pixels)
			{
				Durin::Testing::FScopedTestPhase DrawPhase("PostProcessDrawReadback");
				EnqueueRenderCommand("DrawPostProcess", [&](FRHICommandListImmediate& Commands) {
					++GRenderFrameCounterRenderThread;
					Commands.SwitchPipeline(ERHIPipeline::Graphics);
					Commands.GetExecutor().SubmitBeginFrame();
					Renderer.BeginFrame_RenderThread(Commands);
					FSceneViewInitOptions View;
					View.UnconstrainedViewRect.Width = 32;
					View.UnconstrainedViewRect.Height = 32;
					View.ClearColor = {Brightness, Brightness, Brightness, 1.0f};
					View.Settings.Mode.RenderMode = ERenderMode::Unlit;
					View.Settings.PostProcess.bEnableFXAA = FXAA;
					View.Settings.PostProcess.bEnableBloom = Bloom;
					View.Settings.PostProcess.BloomResolution = BloomResolution;
					FSceneViewFamily Family(Scene.get(), View);
					Family.bCaptureGraph = Capture != nullptr;
					const auto Outcome = Renderer.RenderViewFamily_RenderThread(Commands, Family, Output);
					EXPECT_EQ(Outcome.Result, ERenderViewResult::Success);
					if (Capture && Outcome.GraphCapture) *Capture = *Outcome.GraphCapture;
					EXPECT_TRUE(GDynamicRHI->RHIReadTexture2D(Commands, Output, 0, 0, *Pixels));
					Commands.GetExecutor().SubmitEndFrame();
				});
				FlushRenderingCommands();
			}
		};
		const auto Initial = GDynamicRHI->RHIGetPipelineCacheStatistics().GraphicsPipelines.NativeCreations;
		uint64 Expected = Initial;
		for (const auto Format : {EPixelFormat::SRGBA8_UNORM, EPixelFormat::SBGRA8_UNORM})
		for (bool FXAA : {false, true})
		{
			SCOPED_TRACE(static_cast<int>(Format));
			SCOPED_TRACE(FXAA);
			Prepare(FXAA, Format);
			EXPECT_EQ(GDynamicRHI->RHIGetPipelineCacheStatistics().GraphicsPipelines.NativeCreations, ++Expected);
		}
		Prepare(false, EPixelFormat::SRGBA8_UNORM);
		Prepare(true, EPixelFormat::SBGRA8_UNORM);
		EXPECT_EQ(GDynamicRHI->RHIGetPipelineCacheStatistics().GraphicsPipelines.NativeCreations, Expected);

		auto CheckDraws = [&](uint8 CopyAlpha, uint8 FXAAAlpha) {
			for (bool FXAA : {false, true})
			{
				FByteBuffer Pixels;
				Prepare(FXAA, EPixelFormat::SRGBA8_UNORM, &Pixels);
				ASSERT_EQ(Pixels.size(), 32u * 32u * 4u);
				EXPECT_NEAR(std::to_integer<int>(Pixels[3]), FXAA ? FXAAAlpha : CopyAlpha, 1);
			}
		};
		CheckDraws(255, 255);
		EXPECT_EQ(GDynamicRHI->RHIGetPipelineCacheStatistics().GraphicsPipelines.NativeCreations, Expected);
		for (const bool FXAA : {false, true})
		{
			SCOPED_TRACE(FXAA);
			FByteBuffer Disabled, Enabled, Quarter, DimDisabled, DimEnabled;
			FRDGCapture DisabledGraph, EnabledGraph, QuarterGraph;
			Prepare(FXAA, EPixelFormat::SRGBA8_UNORM, &Disabled, false, 1.75f, &DisabledGraph);
			Prepare(FXAA, EPixelFormat::SRGBA8_UNORM, &Enabled, true, 1.75f, &EnabledGraph);
			Prepare(FXAA, EPixelFormat::SRGBA8_UNORM, &Quarter, true, 1.75f, &QuarterGraph, EBloomResolution::Quarter);
			Prepare(FXAA, EPixelFormat::SRGBA8_UNORM, &DimDisabled, false, 0.25f);
			Prepare(FXAA, EPixelFormat::SRGBA8_UNORM, &DimEnabled, true, 0.25f);
			ASSERT_EQ(Enabled.size(), 32u * 32u * 4u);
			ASSERT_EQ(Disabled.size(), Enabled.size());
			EXPECT_GT(std::to_integer<int>(Enabled[0]), std::to_integer<int>(Disabled[0]));
			EXPECT_EQ(Enabled[3], Disabled[3]);
			EXPECT_EQ(DimEnabled, DimDisabled);
			EXPECT_EQ(Quarter, Enabled);
			const auto IsBloom = [](const FRDGPassCapture& Pass) { return Pass.Name.starts_with("Scene.Bloom."); };
			EXPECT_EQ(std::ranges::count_if(DisabledGraph.Passes, IsBloom), 0);
			EXPECT_EQ(std::ranges::count_if(EnabledGraph.Passes, IsBloom), 9);
			EXPECT_EQ(std::ranges::count_if(QuarterGraph.Passes, IsBloom), 7);
			const auto CheckPyramid = [](const FRDGCapture& Graph, int32 FirstSize) {
				const auto SceneColor = std::ranges::find(Graph.Resources, "Scene.Color", &FRDGResourceCapture::Name);
				ASSERT_NE(SceneColor, Graph.Resources.end());
				uint32 Source = SceneColor->ResourceId;
				std::vector<uint32> Levels;
				auto CheckStage = [&](const std::string& Name, int32 Size, uint32 Detail) {
					SCOPED_TRACE(Name);
					const auto Pass = std::ranges::find(Graph.Passes, Name, &FRDGPassCapture::Name);
					ASSERT_NE(Pass, Graph.Passes.end());
					const auto Output = std::ranges::find(Graph.Resources, Name + ".Color", &FRDGResourceCapture::Name);
					ASSERT_NE(Output, Graph.Resources.end());
					EXPECT_EQ(Output->TextureExtent, FIntPoint(Size, Size));
					EXPECT_EQ(Output->TextureFormat, EPixelFormat::RGBA16_FLOAT);
					for (const auto& [Binding, Id] : {std::pair{"BloomSource", Source}, std::pair{"BloomDetail", Detail}})
						EXPECT_EQ(std::ranges::count_if(Graph.Parameters, [&](const auto& P) {
							return P.PassDeclarationIndex == Pass->DeclarationIndex && P.ShaderBindingName == Binding
								&& P.ResourceId == Id && P.Access == ERHIAccess::GraphicsShaderRead;
						}), 1) << Binding;
					EXPECT_EQ(std::ranges::count_if(Graph.Parameters, [&](const auto& P) {
						return P.PassDeclarationIndex == Pass->DeclarationIndex && P.FieldPath.ends_with(".RenderTargets.Output[0]")
							&& P.ResourceId == Output->ResourceId && P.Access == ERHIAccess::ColorAttachmentReadWrite
							&& P.LoadAction == ERHIRenderTargetLoadAction::Clear && P.StoreAction == ERHIRenderTargetStoreAction::Store;
					}), 1);
					Source = Output->ResourceId;
				};
				for (int32 Size = FirstSize; Size >= 1; Size /= 2)
				{
					CheckStage(Levels.empty() ? "Scene.Bloom.Extract" : "Scene.Bloom.Downsample." + std::to_string(Levels.size()), Size, Source);
					Levels.push_back(Source);
				}
				for (size_t Level = Levels.size() - 1; Level > 0; --Level)
					CheckStage("Scene.Bloom.Upsample." + std::to_string(Level - 1), FirstSize >> (Level - 1), Levels[Level - 1]);
			};
			CheckPyramid(EnabledGraph, 16);
			CheckPyramid(QuarterGraph, 8);
			const auto LastUpsample = std::ranges::find(EnabledGraph.Passes, "Scene.Bloom.Upsample.0", &FRDGPassCapture::Name);
			const auto Display = std::ranges::find(EnabledGraph.Passes, "Scene.PostProcess", &FRDGPassCapture::Name);
			ASSERT_NE(Display, EnabledGraph.Passes.end());
			EXPECT_LT(LastUpsample, Display);
		}
		EXPECT_EQ(GDynamicRHI->RHIGetPipelineCacheStatistics().GraphicsPipelines.NativeCreations, ++Expected);

		const auto Path = Source / "PostProcess.slang";
		std::ifstream Input(Path, std::ios::binary);
		ASSERT_TRUE(Input);
		std::string Code{std::istreambuf_iterator<char>(Input), {}};
		Input.close();
		const std::string Alpha = "DisplayAlpha(center.a)";
		const auto Copy = Code.find(Alpha);
		const auto FXAA = Code.rfind(Alpha);
		ASSERT_NE(Copy, std::string::npos);
		ASSERT_LT(Copy, FXAA);
		Code.replace(FXAA, Alpha.size(), "0.75 * " + Alpha);
		Code.replace(Copy, Alpha.size(), "0.25 * " + Alpha);
		auto Reload = [&](const std::string& Text) {
			Durin::Testing::FScopedTestPhase ReloadPhase("ShaderReload");
			std::ofstream Output(Path, std::ios::binary | std::ios::trunc);
			Output << Text;
			Output.close();
			ASSERT_TRUE(Output);
			CompileGlobalShaderMap();
			FlushRenderingCommands();
		};
		// Publish without advancing the renderer generation. Only the shaders changed.
		Reload(Code);
		CheckDraws(64, 191);
		Expected += 2;
		EXPECT_EQ(GDynamicRHI->RHIGetPipelineCacheStatistics().GraphicsPipelines.NativeCreations, Expected);
		Reload(Code + "\n#error intentional PostProcess reload failure\n");
		CheckDraws(64, 191);
		EXPECT_EQ(GDynamicRHI->RHIGetPipelineCacheStatistics().GraphicsPipelines.NativeCreations, Expected);

	}

}
