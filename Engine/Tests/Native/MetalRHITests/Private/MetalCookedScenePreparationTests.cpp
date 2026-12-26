#include "NativeDerivedDataCacheEnvironment.h"
#include "NativeTestEnvironments.h"
#include "NativeAssetEnvironment.h"
#include "NativeAuthoredShaderEnvironment.h"
#include "NativeTestEnvironmentVariable.h"
#include "NativeRenderingEnvironment.h"
#include "../../SceneViewWarmup.h"
#include "../../MaterialTestCompilation.h"
#include "Rendering/InstancedStaticMeshSceneProxy.h"
#include "Tasks/TaskScheduler.h"
#include "MaterialRenderProxyUpdateTestSupport.h"
#include "SceneRenderQualification.h"
#include "CoreGlobals.h"
#include "Materials/MaterialCompilationConfiguration.h"
#include "Materials/MaterialProgramCompiler.h"
#include "Materials/MaterialInstance.h"
#include "Rendering/SplineMeshSceneProxy.h"
#include "Rendering/LightSceneProxy.h"
#include "MetalShaderStatistics.h"
#include "Misc/FileHelper.h"
#include "Shader/ShaderData.h"

namespace Durin::Testing
{
	static TTestEnvironments<FDerivedDataCacheEnvironment, FAssetEnvironment, FAuthoredShaderEnvironment> Environments;
}

namespace Durin
{
	TEST(FMetalCookedScenePreparationTests, CookedScenePreparationAndDrawRunWithoutCompiler)
	{
		Testing::FScopedEnvironmentVariable Backend("DURIN_RHI_BACKEND", "metal");
		Testing::FScopedTaskEnvironment Workers({.bGameThreadExecutor = true});
		FModuleManager::Get().LoadModule("RenderCore");
		auto* Source = NewObject<DMaterial>();
		AddToRoot(Source);
		constexpr auto Level = ERHIFeatureLevel::ES3_1;
		FMaterialCompilerEnvironment Environment;
		const auto BuiltEnvironment = BuildDefaultMaterialCompilerEnvironment(Environment, MetalLibraryShaderTarget);
		ASSERT_TRUE(BuiltEnvironment) << BuiltEnvironment.error();
		Environment.bIncludeEditorPasses = false;
		Environment.FeatureLevel = Level;
		Environment.Quality = GetMaterialQualityLevel();
		auto CompileProgram = [&](DMaterialInterface& Material, FMaterialStaticProperties& Properties) -> std::shared_ptr<const FMaterialShaderMap> {
			Environment.BaseMaterialId = Source->GetStateId();
			auto Snapshot = SnapshotMaterialCompilerInput(Material, Environment);
			if (!Snapshot) return {};
			Properties = Snapshot.Snapshot->Input.StaticProperties;
			return Testing::CompileMaterial(Snapshot.Snapshot->Input);
		};
		FMaterialStaticProperties Properties, MaskedProperties, InstanceProperties;
		auto Program = CompileProgram(*Source, Properties);
		ASSERT_TRUE(Program);
		auto* InstanceSource = NewObject<DMaterialInstanceConstant>();
		AddToRoot(InstanceSource);
		ASSERT_TRUE(InstanceSource->SetParentEditorOnly(Source));
		auto InstanceProgram = CompileProgram(*InstanceSource, InstanceProperties);
		ASSERT_TRUE(InstanceProgram);
		auto Mask = Properties; Mask.BlendMode = EMaterialBlendMode::Masked; Mask.bTwoSided = true;
		ASSERT_TRUE(Source->SetStaticProperties(Mask));
		auto MaskedProgram = CompileProgram(*Source, MaskedProperties);
		ASSERT_TRUE(MaskedProgram);
		RemoveFromRoot(InstanceSource); MarkObjectHierarchyAsGarbage(InstanceSource);
		RemoveFromRoot(Source); MarkObjectHierarchyAsGarbage(Source); CollectGarbage(Durin::EObjectFlags::Standalone);
		FByteBuffer Fixed;
		const auto Built = BuildCookedShaderLibrary(EShaderTargetPlatform::MacOS, EShaderTargetProfile::Game, Fixed);
		ASSERT_TRUE(Built) << Built.Error;
		const auto Root = std::filesystem::absolute(Testing::CreateTestFixtureDirectory("CompilerFreePreparedMetalScene"));
		std::filesystem::create_directories(Root / "Shaders");
		ASSERT_TRUE(FFileHelper::SaveArrayToFile(Fixed, Root / ShaderCookedLibraryRelativePath));
		FModuleManager::Get().UnloadModule("ShaderBuild", true);
		ASSERT_EQ(IShaderBuildModule::Get(), nullptr);
		ShutdownShaderData();
		ASSERT_TRUE(InitializeShaderData(FShaderDataConfiguration::Cooked(Root, EShaderTargetPlatform::MacOS)));
		Testing::FScopedEnvironmentVariable Execution("DURIN_RHI_EXECUTION", "threaded");
		{
			Testing::FScopedRenderingEnvironment Rendering(ERHIBackend::Metal);
			auto& Renderer = Rendering.GetRenderer();
			auto Scene = Renderer.CreateScene();
			ASSERT_EQ(Scene->GetFeatureLevel(), Level);
			auto Geometry = std::make_unique<FStaticMeshRenderData>();
			Geometry->MaterialSlots = {{"Prepared", 0}};
			auto& LOD = Geometry->LODResources.emplace_back();
			LOD.VertexBuffers.PositionVertexBuffer.Init({{0, -40, -40}, {0, 40, -40}, {0, 40, 40}, {0, -40, 40}});
			LOD.VertexBuffers.StaticMeshVertexBuffer.TangentsVertexBuffer.Init(std::vector<FVector3f>(4, {-1, 0, 0}), std::vector<FVector4f>(4, {0, 1, 0, 1}));
			std::array<std::vector<FVector2f>, MaxStaticMeshUVChannels> UVs;
			UVs[0] = {{0, 0}, {1, 0}, {1, 1}, {0, 1}};
			LOD.VertexBuffers.StaticMeshVertexBuffer.TexCoordVertexBuffer.Init(std::move(UVs), 4, 1);
			LOD.VertexBuffers.ColorVertexBuffer.Init(std::vector<FVector4f>(4, FVector4f(1)), 4);
			LOD.IndexBuffer.Init(std::vector<uint32>{0, 1, 2, 0, 2, 3});
			LOD.Sections.push_back({.Name = "Prepared", .FirstIndex = 0, .IndexCount = 6, .MinVertexIndex = 0, .MaxVertexIndex = 3,
				.MaterialSlotIndex = 0, .LocalBounds = FBox({0, -40, -40}, {0, 40, 40})});
			LOD.LocalBounds = LOD.Sections[0].LocalBounds;
			Geometry->LODVertexFactories.resize(1); Geometry->RecalculateBounds();
			auto Material = FMaterialRenderProxy::Create();
			auto MaskedMaterial = FMaterialRenderProxy::Create();
			auto InstanceMaterial = FMaterialRenderProxy::Create();
			EnqueueRenderCommand("InstallCookedSceneResources", [&](FRHICommandListImmediate& Commands) {
				ASSERT_TRUE(Geometry->InitResources(Commands));
				Durin::Testing::InstallTestShaderMap_RenderThread(*Material, Program, Properties);
				Durin::Testing::InstallTestShaderMap_RenderThread(*MaskedMaterial, MaskedProgram, MaskedProperties);
				Durin::Testing::InstallTestShaderMap_RenderThread(*InstanceMaterial, InstanceProgram, InstanceProperties);
			});
			FlushRenderingCommands();
			ASSERT_TRUE(FSceneInterfaceTestAccess::ReplacePrimitiveProxy(*static_cast<FScene*>(Scene.get()), FPrimitiveComponentId(40001),
				std::make_unique<FStaticMeshSceneProxy>(Geometry.get(), std::vector{Material.get()}), Math::TranslationMatrix(FVector3{100, 0, 2510})));
			FlushRenderingCommands();
			FSplineMeshRenderDynamicData Spline;
			Spline.LocalBounds = LOD.LocalBounds;
			Spline.Params.ForwardAxis = ESplineMeshAxis::Y;
			Spline.Params.SourceForwardMin = -40; Spline.Params.SourceForwardMax = 40;
			Spline.Params.StartPosition = {0, -40, 0}; Spline.Params.EndPosition = {0, 40, 0};
			Spline.Params.StartTangent = Spline.Params.EndTangent = {0, 80, 0};
			ASSERT_TRUE(FSceneInterfaceTestAccess::ReplacePrimitiveProxy(*static_cast<FScene*>(Scene.get()), FPrimitiveComponentId(40002),
				std::make_unique<FSplineMeshSceneProxy>(Geometry.get(), std::vector{MaskedMaterial.get()}, Spline),
				Math::TranslationMatrix(FVector3{100, 45, 2510})));
			std::vector<FStaticMeshRenderInstance> Instances;
			Instances.push_back({.Id = 1});
			Instances.push_back({.Id = 2, .LocalToPrimitive = Math::TranslationMatrix(FVector3{0, 20, 0})});
			ASSERT_TRUE(FSceneInterfaceTestAccess::ReplacePrimitiveProxy(*static_cast<FScene*>(Scene.get()), FPrimitiveComponentId(40003),
				std::make_unique<FInstancedStaticMeshSceneProxy>(Geometry.get(), std::vector{InstanceMaterial.get()}, FStaticMeshRenderInstances::TryCreate(Instances).value()),
				Math::TranslationMatrix(FVector3{100, -45, 2510})));
			ASSERT_TRUE(FSceneInterfaceTestAccess::TryAddLightProxy(*static_cast<FScene*>(Scene.get()),
				std::make_unique<FDirectionalLightSceneProxy>(FLightComponentId(40004), FDirectionalLightSceneData{.Intensity = 1, .AmbientIntensity = 0.2f, .ContactShadowLength = 0.2f})));
			FlushRenderingCommands();
			auto State = ERenderViewResult::RendererResourcesPending;
			EnqueueRenderCommand("PrepareCookedScene", [&](FRHICommandListImmediate& Commands) {
				auto Output = GDynamicRHI->RHICreateTexture(Commands, FRHITextureCreateDesc::Create2D("PreparedScene", 96, 64, EPixelFormat::SRGBA8_UNORM)
					.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource | ETextureCreateFlags::CPUReadback));
				ASSERT_TRUE(Output);
				Commands.GetExecutor().SubmitBeginFrame();
				auto View = MakeSceneCloudView(96, 64);
				View.Settings.Mode.RenderMode = ERenderMode::Lit;
				View.Settings.AmbientOcclusion.bEnabled = true;
				const auto Initial = GetMetalShaderCreationStatistics();
				const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
				do {
					++GRenderFrameCounterRenderThread;
					Renderer.BeginFrame_RenderThread(Commands);
					State = Durin::Tests::WarmupView(Renderer, Commands, Durin::FSceneViewFamily(Scene.get(), View), Output);
					Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
					std::this_thread::yield();
				} while (State == ERenderViewResult::RendererResourcesPending && std::chrono::steady_clock::now() < Deadline);
				ASSERT_EQ(State, ERenderViewResult::Success);
				const auto Prepared = GetMetalShaderCreationStatistics();
				const auto WarmCache = GDynamicRHI->RHIGetDiagnosticSnapshot().PipelineCache;
				EXPECT_GT(WarmCache.GraphicsPipelines.NativeCreations, 0u);
				EXPECT_GT(WarmCache.ComputePipelines.NativeCreations, 0u);
				EXPECT_GT(WarmCache.GraphicsPipelines.Occupancy, 0u);
				EXPECT_GT(WarmCache.ComputePipelines.Occupancy, 0u);
				EXPECT_GT(Prepared.BinaryLoadAttempts, Initial.BinaryLoadAttempts);
				EXPECT_GT(Prepared.ComputePipelinesCreated, Initial.ComputePipelinesCreated);
				EXPECT_EQ(Prepared.SourceCompileAttempts, Initial.SourceCompileAttempts);
				FSceneViewFamily Family(Scene.get(), View);
				Family.StatisticsScope = EViewStatisticsScope::PrimaryView;
				const auto Outcome = Renderer.RenderViewFamily_RenderThread(Commands, Family, Output);
				ASSERT_EQ(Outcome.Result, ERenderViewResult::Success);
				ASSERT_EQ(Outcome.PerViewStatistics.size(), 1u);
				const auto& Statistics = Outcome.PerViewStatistics.front();
				EXPECT_GT(Statistics.Summary.DrawCalls, 0u);
				EXPECT_GT(Statistics.StaticMesh.DrawCalls, 0u);
				EXPECT_GT(Statistics.SplineMesh.Primitives, 0u);
				Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
				const auto Drawn = GetMetalShaderCreationStatistics();
				EXPECT_EQ(Drawn.FunctionsCreated, Prepared.FunctionsCreated);
				EXPECT_EQ(Drawn.GraphicsPipelinesCreated, Prepared.GraphicsPipelinesCreated);
				EXPECT_EQ(Drawn.ComputePipelinesCreated, Prepared.ComputePipelinesCreated);
				EXPECT_EQ(Drawn.SourceCompileAttempts, Initial.SourceCompileAttempts);
				Commands.GetExecutor().SubmitEndFrame();
				Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
				FByteBuffer PreparedPixels, DemandPixels;
				GDynamicRHI->RHIReadTexture2D(Commands, Output, 0, 0, PreparedPixels);
				Commands.PollTextureReadbacks(); Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
				// Leave one frame idle so both shared runtime generations rotate
				// before the next draw requests the resident Metal pipelines.
				++GRenderFrameCounterRenderThread;
				Commands.GetExecutor().SubmitBeginFrame();
				Commands.GetExecutor().SubmitEndFrame();
				++GRenderFrameCounterRenderThread;
				Commands.GetExecutor().SubmitBeginFrame();
				Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
				Renderer.BeginFrame_RenderThread(Commands);
				EXPECT_EQ(Renderer.RenderViewFamily_RenderThread(Commands, Durin::FSceneViewFamily(Scene.get(), View), Output).Result, ERenderViewResult::Success);
				Commands.GetExecutor().SubmitEndFrame();
				Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
				GDynamicRHI->RHIReadTexture2D(Commands, Output, 0, 0, DemandPixels);
				Commands.PollTextureReadbacks(); Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
				EXPECT_FALSE(PreparedPixels.empty()); EXPECT_EQ(PreparedPixels, DemandPixels);
				EXPECT_EQ(GetMetalShaderCreationStatistics().FunctionsCreated, Drawn.FunctionsCreated);
				EXPECT_EQ(GetMetalShaderCreationStatistics().GraphicsPipelinesCreated, Drawn.GraphicsPipelinesCreated);
				EXPECT_EQ(GetMetalShaderCreationStatistics().ComputePipelinesCreated, Drawn.ComputePipelinesCreated);
				const auto Reused = GDynamicRHI->RHIGetDiagnosticSnapshot().PipelineCache;
				EXPECT_GT(Reused.GraphicsPipelines.Hits, WarmCache.GraphicsPipelines.Hits);
				EXPECT_GT(Reused.ComputePipelines.Hits, WarmCache.ComputePipelines.Hits);
				Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
			});
			FlushRenderingCommands();
			Scene->Release(); Scene.reset(); FlushRenderingCommands();
			EnqueueRenderCommand("ReleaseCookedSceneResources", [&](FRHICommandListImmediate&) {
				Geometry->ReleaseResources();
				Material = nullptr;
				MaskedMaterial = nullptr;
				InstanceMaterial = nullptr;
			});
			FlushRenderingCommands();

		}
		ShutdownShaderData();
	}
}
