#include "CoreMinimal.h"
#include "Asset/Load.h"
#include "Misc/UnifiedError.h"

#if DURIN_WATER_PLUGIN_TESTS
#include "WaterSurfaceActor.h"
#include "WaterSurfaceComponent.h"
#include "WaterWaves.h"
#include "WaterRenderingTestSupport.h"
#include "Renderers/StaticMeshRenderPreparation.h"
#include "EngineTestSupport.h"
#include "AssetRegistry/Scan.h"
#include "DObject/Class.h"
#include "DObject/Package.h"
#include "DObject/Property.h"
#include "Engine/World.h"
#include "Engine/Level.h"
#include "GBufferGraphOutput.h"
#include "GeometryDepthCaptureTestSupport.h"
#include "LightSceneTestSupport.h"
#include "Math/Operations.h"
#include "Materials/MaterialInterface.h"
#include "Misc/FileHelper.h"
#include "Misc/MountPathTestSupport.h"
#include "Misc/Paths.h"
#include "Shader/ShaderData.h"
#include "VulkanEngineTestSupport.h"
#if DURIN_WITH_EDITOR
#include "Shader/ShaderCompilingManager.h"
#endif

namespace Durin::Tests
{
	DURIN_IMPLEMENT_GLOBAL_SHADER(FDepthCaptureVertexShader);
	DURIN_IMPLEMENT_GLOBAL_SHADER(FDepthCaptureFragmentShader);
	DURIN_IMPLEMENT_GLOBAL_SHADER(FShadowCaptureFragmentShader);
}

namespace
{
	[[maybe_unused]] auto GetWaterCookDirectory() -> std::filesystem::path
	{
		const char* Override = std::getenv("DURIN_WATER_COOK_DIR");
		return Override ? std::filesystem::path(Override)
			: std::filesystem::path(Durin::FPaths::RootDir()) / "Build/WaterSurfaceValidation/Cooked";
	}
	// Match project startup: plugin mounts precede all reflected defaults,
	// including defaults created by the independent rendering proof.
	class FWaterContentEnvironment final : public ::testing::Environment
	{
		auto SetUp() -> void override
		{
			using namespace Durin;
			const auto GameContent = Testing::GetTestWorkDirectory() / "GameContent";
			std::filesystem::create_directories(GameContent);
			const std::array Definitions{FMountPoint{
				.VirtualRoot = "/Plugins/Water/", .Owner = EMountOwner::Extension,
				.Root = std::filesystem::path(FPaths::RootDir()) / "Engine/Plugins/Water/Content", .bAutoScan = true},
				FMountPoint{.VirtualRoot = "/Engine/", .Owner = EMountOwner::Engine,
					.Root = std::filesystem::path(FPaths::RootDir()) / "Engine/Content"},
				FMountPoint{.VirtualRoot = "/Game/", .Owner = EMountOwner::ActiveProject, .Root = GameContent}};
			Mounts = std::make_unique<Testing::FScopedMountRegistryFixture>(Definitions);
			ASSERT_TRUE(Mounts->IsValid()) << Mounts->GetError();
#if !DURIN_WITH_EDITOR
			ASSERT_TRUE(InitializeShaderData(FShaderDataConfiguration::Cooked(GetWaterCookDirectory())));
#endif
			InitializeDObjectSystem();
			InitializeAssetCompilingManager();
		}
		auto TearDown() -> void override { Durin::ShutdownAssetCompilingManager(); Mounts.reset(); }
		std::unique_ptr<Durin::Testing::FScopedMountRegistryFixture> Mounts;
	};
	[[maybe_unused]] const auto* WaterContentEnvironment = ::testing::AddGlobalTestEnvironment(new FWaterContentEnvironment);
}

TEST(FWaterSurfaceComponentVulkanTests, RegistrationEditsAndRuntimeRenderingShareParameters)
{
	std::optional<Durin::UnifiedError::FError> LoadedMaterialError;
	using namespace Durin;
	using namespace Durin::Tests;
	using namespace Durin::Tests::Water;
	InitializeDObjectSystem();
#if DURIN_WITH_EDITOR
	ASSERT_TRUE(RefreshAssetRegistry());
	GeometryDepthCaptureOutputs[0] = FShaderCompilingManager::Get().CompileGeneratedSync({
		.Target = VulkanShaderTarget, .VirtualPath = "/Generated/Qualification/WaterDepthCapture",
		.Source = std::string(DepthCaptureSource), .EntryPoints = {"VertexMain", "FragmentMain"},
		.Frequencies = {EShaderFrequency::Vertex, EShaderFrequency::Fragment}});
	ASSERT_TRUE(GeometryDepthCaptureOutputs[0]) << FormatShaderCompilerErrors(GeometryDepthCaptureOutputs[0].Errors);
#else
	Testing::FScopedAssetRuntimeForTests Assets;
	ASSERT_TRUE(Assets.RestartCooked(GetWaterCookDirectory()));
#endif
	FModuleManager::Get().LoadModule("RenderCore");
	RHIInit(GetVulkanEngineTestInitializationContext());
	ASSERT_NE(GDynamicRHI, nullptr);
	InitRenderingThread();
	FRendererModule Renderer;
	FModuleTestHarness Lifecycle("WaterSurfaceComponent"); Lifecycle.Start(Renderer);
	FGeometryRendererCleanup RenderCleanup(Lifecycle);
	FSoftObjectPath MaterialPath;
	ASSERT_TRUE(FSoftObjectPath::TryCreate("/Plugins/Water/Materials/DefaultWater.DefaultWater", MaterialPath));
	const auto LoadedMaterial = LoadObject<DMaterialInterface>(MaterialPath, nullptr, &LoadedMaterialError);
	ASSERT_TRUE(LoadedMaterial) << (*LoadedMaterialError);
	TStrongObjectPtr<DMaterialInterface> WaterMaterial(LoadedMaterial);
	ASSERT_EQ(WaterMaterial->GetStaticProperties().ShadingModel, EMaterialShadingModel::SingleLayerWater);
	WaterMaterial->CacheResourceShadersForRendering(FSceneInterface::GetDefaultFeatureLevel(), EMaterialShaderPrecompileMode::Synchronous);
	ASSERT_TRUE(WaterMaterial->GetGameThreadShaderMap(FSceneInterface::GetDefaultFeatureLevel()))
		<< FormatMaterialProgramDiagnostics(WaterMaterial->GetMaterialCompileDiagnostics(FSceneInterface::GetDefaultFeatureLevel()));
	{
		FSceneTestOwner Scene;
		TStrongObjectPtr<DWorld> World(NewObject<DWorld>());
		const std::shared_ptr<void> WorldCleanup(nullptr, [&](void*) {
			World->CleanupWorld(); World->SetRenderScene(nullptr); Scene.Reset(); FlushRenderingCommands();
		});
		World->InitializeSubsystems();
		auto* Level = NewObject<DLevel>(World.Get(), NAME_None);
		auto* Actor = Level->SpawnActor<AWaterSurfaceActor>();
		ASSERT_NE(Actor, nullptr);
		auto* Component = Actor->GetWaterComponent();
		auto Settings = Component->GetSettings();
		Settings.Extent = {1.5, 1.2}; Settings.Elevation = .5f;
		ASSERT_TRUE(Component->SetSettings(Settings));
		ASSERT_TRUE(World->SetRootLevel(Level));
		World->SetRenderScene(Scene.Get());
		ASSERT_TRUE(Component->IsRegistered());
		EnqueueRenderCommand("CheckWaterStaticElements", [&](FRHICommandListImmediate& Commands) {
			const auto View = CollectStaticMeshView_RenderThread(Commands, Scene->GetPrimitiveSceneInfos(),
				FSceneView{}, ERasterMode::Solid, ERenderPreparationMode::Full);
			ASSERT_EQ(View->Primitives.size(), 1u);
			EXPECT_TRUE(View->Primitives.front().StaticMeshes);
		});
		FlushRenderingCommands();
		FDirectionalLightSceneData Light; Light.Intensity = 3;
		ASSERT_NE(PublishLightForTest<FDirectionalLightSceneProxy>(*Scene, FLightComponentId(840), Light), nullptr);
		auto Capture = [&](double Time, FByteBuffer& Pixels, FRDGCapture* Graph = nullptr, float* CenterDepth = nullptr) {
			FSceneViewInitOptions View;
			const uint32 Width = CenterDepth ? 193 : 192, Height = CenterDepth ? 109 : 108;
			View.UnconstrainedViewRect.Width = Width; View.UnconstrainedViewRect.Height = Height; View.MaterialTimeSeconds = Time;
			View.Settings.Mode.RenderMode = ERenderMode::Lit;
			FRDGTextureRef SceneDepth;
			FByteBuffer DepthPixels;
			if (CenterDepth)
			{
				View.PostRenderBasePass = [&](FRDGBuilder&, const FGBufferGraphOutput& Output) { SceneDepth = Output.Depth; };
				View.PreDisplay = [&](FRDGBuilder& Builder, const FPreDisplayInputs&) -> FRDGPassHandle {
					if (SceneDepth) AddDepthReadbackPass(Builder, SceneDepth, DepthPixels);
					return {};
				};
			}
			const auto Target = FRHITextureCreateDesc::Create2D("WaterComponent", Width, Height, EPixelFormat::SRGBA8_UNORM)
				.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource | ETextureCreateFlags::SourceCopy);
			const auto Result = RenderPreparedGeometryView(Renderer, *Scene, View, Target, {},
				[&](FRHICommandListImmediate& C, FRHITexture* T) { ReadWaterPixels(C, T, Pixels); }, {}, {}, Graph);
			if (CenterDepth && Result == ERenderViewResult::Success)
			{
				EXPECT_EQ(DepthPixels.size(), Width * Height * sizeof(float));
				if (DepthPixels.size() == Width * Height * sizeof(float))
					std::memcpy(CenterDepth, DepthPixels.data() + (Height / 2 * Width + Width / 2) * sizeof(float), sizeof(float));
			}
			return Result;
		};
		std::array<FByteBuffer, 6> Pixels;
		FRDGCapture WaterGraph;
		ASSERT_EQ(Capture(0, Pixels[0], &WaterGraph), ERenderViewResult::Success) << Component->GetDiagnostic();
		ASSERT_TRUE(Component->GetDiagnostic().empty()) << Component->GetDiagnostic();
		EXPECT_EQ(std::ranges::count(WaterGraph.Passes, "Water.NearestDepth", &FRDGPassCapture::Name), 1);
		EXPECT_EQ(std::ranges::count(WaterGraph.Passes, "Water.Shading", &FRDGPassCapture::Name), 1);
		ASSERT_EQ(Capture(.75, Pixels[1]), ERenderViewResult::Success);
		ASSERT_NE(Pixels[0], Pixels[1]);
		ASSERT_EQ(Capture(0, Pixels[2]), ERenderViewResult::Success);
		EXPECT_EQ(Pixels[0], Pixels[2]);
		ASSERT_NE(Component->GetWaveAsset(), nullptr);
		ASSERT_EQ(Component->GetWaveAsset()->GetWaveGroup()->Waves.size(), 16u);
		ASSERT_TRUE(Component->SetWaveAsset(nullptr));
		ASSERT_EQ(Capture(0, Pixels[2]), ERenderViewResult::Success);
		EXPECT_NE(Pixels[0], Pixels[2]);
		EXPECT_TRUE(std::ranges::equal(std::span(Component->GetCustomPrimitiveData().Values).first(FWaterWaveData{}.size()),
			PackWaterWaveData(FResolvedWaterSurface{Settings})));
		const auto Query = Component->QuerySurface({0, 0, 0}, .75);
		ASSERT_TRUE(Query); EXPECT_NEAR(Query->Position.z, Settings.Elevation, 1.e-6);
		ASSERT_EQ(Capture(.75, Pixels[3]), ERenderViewResult::Success);
		EXPECT_EQ(Pixels[2], Pixels[3]);
		Component->UnregisterComponent();
		ASSERT_EQ(Capture(.75, Pixels[4]), ERenderViewResult::Success);
		EXPECT_NE(Pixels[3], Pixels[4]);
		Component->RegisterComponent();
		ASSERT_EQ(Capture(.75, Pixels[5]), ERenderViewResult::Success) << Component->GetDiagnostic();
		EXPECT_EQ(Pixels[3], Pixels[5]);

		FPackagePath SharedPath;
		ASSERT_TRUE(FPackagePath::TryCreate("/Game/RenderingTestWaves", SharedPath));
		auto* SharedWaves = NewObject<DWaterWaves>(CreatePackage(SharedPath), "RenderingTestWaves", EObjectFlags::Public);
		// Keep both spectra within the clip volume of this 1.5 m test surface.
		auto VisibleSpectrum = SharedWaves->GetGeneratorSettings();
		VisibleSpectrum.MinAmplitude = .003f;
		VisibleSpectrum.MaxAmplitude = .009f;
		ASSERT_TRUE(SharedWaves->SetGeneratorSettings(VisibleSpectrum));
		ASSERT_TRUE(Component->SetWaveAsset(SharedWaves));
		constexpr double SampleTime = .75;
		const auto Reference = Component->QuerySurface({0, 0, 0}, SampleTime);
		ASSERT_TRUE(Reference);
		// With unit projection and an odd-sized target, the center ray samples world XY zero
		// and the depth buffer stores the displaced world Z at that point.
		float ReferenceDepth = 0;
		FByteBuffer TransformedPixels;
		if constexpr (DURIN_WITH_EDITOR)
		{
			ASSERT_EQ(Capture(SampleTime, TransformedPixels, nullptr, &ReferenceDepth), ERenderViewResult::Success);
			EXPECT_NEAR(ReferenceDepth, Reference->Position.z, .0005);
		}
		FTransform Posed;
		Posed.Translation = {.27, -.19, 0};
		const auto CheckPose = [&] {
			ASSERT_TRUE(Actor->SetActorTransform(Posed));
			const auto Transformed = Component->QuerySurface({0, 0, 0}, SampleTime);
			ASSERT_TRUE(Transformed);
			EXPECT_NEAR(Transformed->Position.z, Reference->Position.z, 1.e-7);
			EXPECT_NEAR(Math::Dot(Transformed->Normal, Reference->Normal), 1., 1.e-8);
			if constexpr (DURIN_WITH_EDITOR)
			{
				float TransformedDepth = 0;
				ASSERT_EQ(Capture(SampleTime, TransformedPixels, nullptr, &TransformedDepth), ERenderViewResult::Success);
				EXPECT_NEAR(TransformedDepth, ReferenceDepth, .0005);
				EXPECT_NEAR(TransformedDepth, Transformed->Position.z, .0005);
			}
		};
		ASSERT_NO_FATAL_FAILURE(CheckPose());
		Posed.Rotation = FQuat(std::cos(.4), 0, 0, std::sin(.4));
		ASSERT_NO_FATAL_FAILURE(CheckPose());
		Posed.Scale3D = FVector3(2);
		Posed.Translation.z = -.5;
		ASSERT_NO_FATAL_FAILURE(CheckPose());
		ASSERT_TRUE(Actor->SetActorTransform(FTransform{}));
		auto* SecondActor = Level->SpawnActor<AWaterSurfaceActor>();
		ASSERT_NE(SecondActor, nullptr);
		ASSERT_TRUE(SecondActor->SetActorLocation({100, 0, 0}));
		auto* Second = SecondActor->GetWaterComponent();
		ASSERT_TRUE(Second->SetSettings(Settings));
		ASSERT_TRUE(Second->IsRegistered());
		ASSERT_TRUE(Component->SetWaveAsset(SharedWaves));
		ASSERT_TRUE(Second->SetWaveAsset(SharedWaves));

		const auto OriginalData = Component->GetCustomPrimitiveData();
		EXPECT_EQ(OriginalData, Second->GetCustomPrimitiveData());
		const auto OriginalQuery = Component->QuerySurface({0, 0, 0}, .75);
		ASSERT_TRUE(OriginalQuery);
		FByteBuffer OriginalWavePixels, ChangedWavePixels, RestoredWavePixels;
		ASSERT_EQ(Capture(.75, OriginalWavePixels), ERenderViewResult::Success);
		const auto OriginalSettings = SharedWaves->GetGeneratorSettings();
		auto ChangedSettings = OriginalSettings;
		++ChangedSettings.Seed;
		ChangedSettings.MinAmplitude = ChangedSettings.MaxAmplitude = .012f;
		ASSERT_TRUE(SharedWaves->SetGeneratorSettings(ChangedSettings));

		EXPECT_NE(OriginalData, Component->GetCustomPrimitiveData());
		EXPECT_EQ(Component->GetCustomPrimitiveData(), Second->GetCustomPrimitiveData());
		const auto FirstChanged = Component->QuerySurface({0, 0, 0}, .75);
		const auto SecondChanged = Second->QuerySurface({100, 0, 0}, .75);
		ASSERT_TRUE(FirstChanged && SecondChanged);
		EXPECT_NE(FirstChanged->Position.z, OriginalQuery->Position.z);
		EXPECT_GT(std::abs(FirstChanged->Position.z - SecondChanged->Position.z), 1.e-5);
		ASSERT_EQ(Capture(.75, ChangedWavePixels), ERenderViewResult::Success);
		EXPECT_NE(OriginalWavePixels, ChangedWavePixels);

		// Transaction replay restores reflected data before dispatching PostEditUndo.
		const auto* GeneratorProperty = SharedWaves->GetClass()->FindPropertyByName("Settings");
		ASSERT_NE(GeneratorProperty, nullptr);
		*GeneratorProperty->ContainerPtrToValuePtr<FWaterWavesSettings>(SharedWaves) = OriginalSettings;
		SharedWaves->PostEditUndo();
		EXPECT_EQ(OriginalData, Component->GetCustomPrimitiveData());
		EXPECT_EQ(OriginalData, Second->GetCustomPrimitiveData());
		ASSERT_EQ(Capture(.75, RestoredWavePixels), ERenderViewResult::Success);
		EXPECT_EQ(OriginalWavePixels, RestoredWavePixels);

		ASSERT_TRUE(Component->SetWaveAsset(nullptr));
		const auto ManualData = Component->GetCustomPrimitiveData();
		ASSERT_TRUE(SharedWaves->SetGeneratorSettings(ChangedSettings));
		EXPECT_EQ(ManualData, Component->GetCustomPrimitiveData());
		EXPECT_NE(OriginalData, Second->GetCustomPrimitiveData());
		if (const char* Evidence = std::getenv("DURIN_WATER_PROOF_DIR"))
		{
			const auto Directory = std::filesystem::path(Evidence) / (DURIN_WITH_EDITOR ? "Editor" : "Cooked");
			std::filesystem::create_directories(Directory);
			for (const size_t Index : {0u, 1u, 3u, 4u})
				ASSERT_TRUE(FFileHelper::SaveArrayToFile(Pixels[Index], Directory / std::format("component-{}.rgba8", Index)));
		}
	}
}
#endif
