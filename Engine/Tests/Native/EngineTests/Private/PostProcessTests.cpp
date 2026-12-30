#include "NativeDerivedDataCacheEnvironment.h"
#include "NativeTestEnvironments.h"
#include "NativeRenderingEnvironment.h"
#include "RHIGlobals.h"
#include "../../SceneViewWarmup.h"
#include <gtest/gtest.h>
#include "Tasks/TaskScheduler.h"

#include "CoreGlobals.h"
#include "DynamicRHI.h"
#include "HAL/PlatformLTS.h"
#include "Modules/ModuleManager.h"
#include "Modules/ModuleTestSupport.h"
#include "NativeTestSupport.h"
#include "Shader/GlobalShader.h"
#include "Shader/GlobalShaderCompilation.h"
#include "Misc/Paths.h"
#include "Misc/RuntimePaths.h"
#include "RHI.h"
#include "RHICommandList.h"
#include "RDG/RDGDiagnostics.h"
#include "RenderingThread.h"
#include "RendererModule.h"
#include "Rendering/SceneInterface.h"

namespace Durin::Testing
{
	static TTestEnvironments<FDerivedDataCacheEnvironment> Environments;
}

namespace Durin
{

	TEST(FPostProcessTests, CopyAndFXAAFollowSuccessfulShaderPublication)
	{
		Testing::FScopedTaskEnvironment Workers;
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
		struct FShaderExit
		{
			~FShaderExit() { FModuleManager::Get().UnloadModule("ShaderBuild", true); }
		} ShaderExit;
		Durin::Testing::FScopedRenderingEnvironment Rendering;
		auto& Renderer = Rendering.GetRenderer();
		FScenePtr Scene;
		struct FCleanup
		{
			FScenePtr& Scene;
			~FCleanup()
			{
				if (Scene)
				{
					Scene->Release();
					Scene.reset();
					FlushRenderingCommands();
				}
			}
		} Cleanup{Scene};
		Scene = Renderer.CreateScene();
		auto Prepare = [&](bool FXAA, EPixelFormat Format, FByteBuffer* Pixels = nullptr,
			bool Bloom = false, float Brightness = 0.0f, FRDGCapture* Capture = nullptr,
			EBloomResolution BloomResolution = EBloomResolution::Half, bool Split = false) {
			FTextureRHIRef Output;
			auto MakeFamily = [&] {
				FSceneViewFamily Family;
				Family.Scene = Scene.get();
				auto Add = [&](FSceneViewRect Rect, float Value) {
					FSceneViewInitOptions View(Family);
					View.UnconstrainedViewRect = Rect;
					View.ClearColor = {Value, Value, Value, 1.f};
					View.Settings.Mode.RenderMode = ERenderMode::Unlit;
					View.Settings.PostProcess.bEnableFXAA = FXAA;
					View.Settings.PostProcess.bEnableBloom = Bloom;
					View.Settings.PostProcess.BloomResolution = BloomResolution;
					AddSceneView(std::move(View));
				};
				if (Split)
				{
					Add({0, 0, 15, 32}, Brightness);
					Add({17, 3, 15, 27}, .25f);
				}
				else Add({0, 0, 32, 32}, Brightness);
				return Family;
			};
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
					State = Durin::Tests::WarmupView(Renderer, Commands, MakeFamily(), Output);
					Commands.GetExecutor().SubmitEndFrame();
				});
				FlushRenderingCommands();
				if (State != ERenderViewResult::RendererResourcesPending) break;
				std::this_thread::sleep_for(std::chrono::milliseconds(1));
			} while (std::chrono::steady_clock::now() < Deadline);
			EXPECT_EQ(State, ERenderViewResult::Success);
			if (Pixels)
			{
				EnqueueRenderCommand("DrawPostProcess", [&](FRHICommandListImmediate& Commands) {
					++GRenderFrameCounterRenderThread;
					Commands.SwitchPipeline(ERHIPipeline::Graphics);
					Commands.GetExecutor().SubmitBeginFrame();
					Renderer.BeginFrame_RenderThread(Commands);
					auto Family = MakeFamily();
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
		for (const auto Format : {EPixelFormat::SRGBA8_UNORM, EPixelFormat::SBGRA8_UNORM})
		for (bool FXAA : {false, true})
		{
			SCOPED_TRACE(static_cast<int>(Format));
			SCOPED_TRACE(FXAA);
			Prepare(FXAA, Format);
		}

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
			FByteBuffer Split;
			Prepare(FXAA, EPixelFormat::SRGBA8_UNORM, &Split, true, 1.75f, nullptr, EBloomResolution::Half, true);
			ASSERT_EQ(Split.size(), Enabled.size());
			for (int Y = 0; Y < 32; ++Y)
				for (int X = 0; X < 32; ++X)
				{
					const auto Expected = X < 15 ? Enabled[0] : X >= 17 && Y >= 3 && Y < 30 ? DimEnabled[0] : std::byte{};
					ASSERT_EQ(Split[(Y * 32 + X) * 4], Expected) << X << ", " << Y;
				}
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
		Reload(Code + "\n#error intentional PostProcess reload failure\n");
		CheckDraws(64, 191);

	}

}
