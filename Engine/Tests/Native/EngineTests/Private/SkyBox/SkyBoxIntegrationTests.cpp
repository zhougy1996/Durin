#include "Actors/StaticMeshActor.h"
#include "Components/StaticMeshComponent.h"
#include "DObject/StrongObjectPtr.h"
#include "Engine/World.h"
#include "../GeometryViewTestSupport.h"
#include "AssetForgeBuiltinsEnvironment.h"
#include "EngineTestEnvironment.h"
#include "NativeDerivedDataCacheEnvironment.h"
#include "NativeTestEnvironments.h"
#include "NativeAssetEnvironment.h"
#include "NativeAuthoredShaderEnvironment.h"
#include "NativeRenderingEnvironment.h"
#include "NativeTaskEnvironment.h"
#include "Materials/Material.h"
#include "Math/Color.h"
#include "NativeAssetBuildTestSupport.h"
#include "Modules/ModuleManager.h"
#include "Texture/TextureCube.h"
#include "NativeTestSupport.h"
#include "NativePackageUnloadTestSupport.h"
#include "NativeAssetTestSupport.h"
#include "Misc/MountPathTestSupport.h"
#include "SkyBoxTestSupport.h"
#include "Asset/AssetCompilingManager.h"
#include "Asset/Load.h"
#include "Materials/MaterialInstance.h"
#include "Modules/ModuleTestSupport.h"
#include "Misc/FileHelper.h"
#include "AssetForge/Builtins/TextureCubeImport.h"
#include "Texture/TextureCubeFactoryTestSupport.h"
#include "Texture/TextureCubeBuilder.h"

namespace Durin::Testing
{
	static TTestEnvironments<FDerivedDataCacheEnvironment, FAssetEnvironment, FAuthoredShaderEnvironment, FAssetForgeBuiltinsEnvironment> Environments;
}

namespace
{
	auto ProjectPanoramaFixture(
		const std::filesystem::path& Path,
		const Durin::AssetForge::Builtins::FTextureCubePanoramaImportSettings& Settings,
		Durin::FTextureCubeFaceImages& OutSource,
		std::string& OutError
	) -> bool
	{
		auto EncodedBytes = Durin::FFileHelper::LoadFileToArray(Path);
		if (!EncodedBytes)
		{
			OutError = "Failed to read the panorama fixture.";
			return false;
		}
		auto Panorama = Durin::AssetForge::Builtins::TranslateTextureCubePanoramaSource(
			*EncodedBytes, Path.extension().generic_string(), Settings);
		if (!Panorama)
		{
			OutError = std::move(Panorama.error());
			return false;
		}
		auto Projected = Durin::TextureCubeBuilder::ProjectPanoramaToLDR(Panorama->Image, Settings);
		if (!Projected)
		{
			OutError = std::move(Projected.error().Diagnostic);
			return false;
		}
		OutSource = std::move(*Projected);
		return true;
	}
} // namespace

class FSkyBoxIntegrationTests : public Durin::Testing::TTaskTest<2, true>
{
protected:
	inline static std::optional<Durin::Testing::FScopedRenderingEnvironment> Rendering;
	static void SetUpTestSuite()
	{
		ASSERT_NO_FATAL_FAILURE(TTaskTest::SetUpTestSuite());
		Durin::Testing::LoadAssetBuildModulesForTests();
		using namespace Durin;
		InitializeAssetCompilingManager();
		FModuleManager::Get().LoadModuleChecked("RenderCore");
		Rendering.emplace();
	}

	static void TearDownTestSuite()
	{
		using namespace Durin;
		ShutdownAssetCompilingManager();
		Rendering.reset();
		TTaskTest::TearDownTestSuite();
	}
};

TEST_F(FSkyBoxIntegrationTests, DisplaysPanoramaAndProceduralSkyMaterials)
{
	ASSERT_TRUE(Durin::FMountPaths::InitDefaultMountPoints());
	ASSERT_TRUE(Durin::RefreshAssetRegistry());
	std::vector<Durin::FMountPoint> MountDefinitions(
		Durin::FMountPaths::GetRegisteredMountPoints().begin(),
		Durin::FMountPaths::GetRegisteredMountPoints().end()
	);
	const std::filesystem::path AssetRoot =
		Durin::Testing::GetTestWorkDirectory() / "SkyBoxAssets";
	Durin::Testing::RemoveTestWorkDirectory(AssetRoot);
	std::filesystem::create_directories(AssetRoot);
	MountDefinitions.push_back({.VirtualRoot = "/SkyBoxAssetTests/", .Owner = Durin::EMountOwner::Test, .Root = AssetRoot, .bAutoScan = true, .bContentWritable = true});
	Durin::Testing::FScopedMountRegistryFixture Mounts(MountDefinitions);
	ASSERT_TRUE(Mounts.IsValid()) << Mounts.GetError();

	Durin::FRendererModule Renderer;
	Durin::FModuleTestHarness RendererLifecycle("SkyBoxRendererTest");
	RendererLifecycle.Start(Renderer);
	Durin::Testing::FEngineTestEnvironment EngineEnv;
	ASSERT_TRUE(EngineEnv.InitForRendering(Renderer));

	Durin::Testing::TFactoryImportResult<Durin::DTextureCube> CubeResult = Durin::AssetForge::Builtins::ImportTextureCubePanoramaForTest(
		GetSkyBoxPanoramaFixture("AnalyticalLDR.tga").generic_string(),
		"/SkyBoxAssetTests/PanoramaLdr",
		{.FaceDimension = 64}
	);
	ASSERT_TRUE(CubeResult) << CubeResult.Message;
	Durin::Testing::TFactoryImportResult<Durin::DTextureCube> HdrCubeResult = Durin::AssetForge::Builtins::ImportTextureCubePanoramaForTest(
		GetSkyBoxPanoramaFixture("AnalyticalHDR.hdr").generic_string(),
		"/SkyBoxAssetTests/PanoramaHdr",
		{.FaceDimension = 64, .ExposureEV = 1.0f, .Output = Durin::ETextureCubeOutput::HDR}
	);
	ASSERT_TRUE(HdrCubeResult) << HdrCubeResult.Message;
	ASSERT_EQ(HdrCubeResult.Asset->GetPixelFormat(), Durin::EPixelFormat::RGBA32_FLOAT);

	const auto* HdrPlatformData = HdrCubeResult.Asset->GetPlatformData();
	ASSERT_NE(HdrPlatformData, nullptr);
	Durin::FTextureCubeFaceImages SourceData;
	std::string ProjectionError;
	ASSERT_TRUE(ProjectPanoramaFixture(
		GetSkyBoxPanoramaFixture("AnalyticalLDR.tga"),
		{.FaceDimension = 64}, SourceData, ProjectionError)) << ProjectionError;
	std::array<std::array<uint8, 4>, Durin::TextureCubeFaceCount> SourceColors;
	std::array<std::array<uint8, 4>, Durin::TextureCubeFaceCount> HdrSourceColors;
	const Durin::FVector3f HdrTint{0.5f, 0.25f, 1.0f};
	constexpr float HdrIntensity = 2.0f;
	const auto CaptureDirectory = Durin::Testing::CreateTestFixtureDirectory("SkyParity");
	for (size_t FaceIndex = 0; FaceIndex < Durin::TextureCubeFaceCount; ++FaceIndex)
	{
		ASSERT_FALSE(HdrPlatformData->Faces[FaceIndex].Mips.empty());
		ASSERT_EQ(HdrPlatformData->Faces[FaceIndex].Mips[0].Pixels.size(), 64u * 64 * 16);
		SourceColors[FaceIndex] = GetSourceColor(
			SourceData, static_cast<Durin::ETextureCubeFace>(FaceIndex), 32, 32
		);
		std::array<float, 4> Linear;
		std::memcpy(Linear.data(), HdrPlatformData->Faces[FaceIndex].Mips[0].Pixels.data()
			+ (32 * 64 + 32) * 16, 16);
		const auto Mapped = Durin::DisplayMapping::MapSceneLinearToDisplayLinear(
			Durin::FVector3f(Linear[0], Linear[1], Linear[2]) * HdrTint * HdrIntensity, 0.0f);
		for (uint32 Channel = 0; Channel < 3; ++Channel)
		{
			const float Value = Mapped[Channel];
			const float Encoded = Value <= 0.0031308f ? Value * 12.92f
				: 1.055f * std::pow(Value, 1.0f / 2.4f) - 0.055f;
			HdrSourceColors[FaceIndex][Channel] = static_cast<uint8>(std::lround(std::clamp(Encoded, 0.0f, 1.0f) * 255.0f));
		}
		HdrSourceColors[FaceIndex][3] = 255;
		SourceColors[FaceIndex] =
			MapSrgbReferenceThroughDisplay(SourceColors[FaceIndex]);
	}

	auto ValidateSky = [&](Durin::DWorld& World) {
		using namespace Durin;
		ASSERT_TRUE(World.GetRenderScene());
		constexpr std::array<Durin::FVector3, Durin::TextureCubeFaceCount> Directions = {
			Durin::FVector3(1.0, 0.0, 0.0),
			Durin::FVector3(-1.0, 0.0, 0.0),
			Durin::FVector3(0.0, 1.0, 0.0),
			Durin::FVector3(0.0, -1.0, 0.0),
			Durin::FVector3(0.0, 0.0, 1.0),
			Durin::FVector3(0.0, 0.0, -1.0)
		};
		// Use the same sky mesh and material path as an authored scene.
		Durin::FSoftObjectPath SpherePath, MaterialPath;
		ASSERT_TRUE(Durin::FSoftObjectPath::TryCreate("/Engine/Models/Sphere.Sphere", SpherePath));
		ASSERT_TRUE(Durin::FSoftObjectPath::TryCreate("/Engine/Materials/DefaultCubeSky.DefaultCubeSky", MaterialPath));
		auto* Sphere = Durin::LoadObject<Durin::DStaticMesh>(SpherePath);
		auto* CubeParent = Durin::LoadObject<Durin::DMaterial>(MaterialPath);
		ASSERT_NE(Sphere, nullptr);
		ASSERT_NE(CubeParent, nullptr);
		CubeParent->CacheResourceShadersForRendering(Durin::EMaterialShaderPrecompileMode::Synchronous);
		Durin::FAssetCompilingManager::Get().FinishCompilationForObject(*Sphere);

		auto* Actor = World.SpawnActor<AStaticMeshActor>("SkyDome");
		ASSERT_TRUE(Actor);
		auto* Dome = Actor->GetStaticMeshComponent();
		Dome->SetWorldScale3D(FVector3(-4));
		Dome->SetStaticMesh(Sphere);
		auto SetSky = [&](DTextureCube* Texture, FVector3 Tint, float Intensity) {
			auto* Material = NewObject<DMaterialInstanceConstant>();
			ASSERT_TRUE(Material);
			ASSERT_TRUE(Material->SetParentEditorOnly(CubeParent));
			ASSERT_TRUE(Material->SetTextureParameterValue("SkyTexture", Texture));
			ASSERT_TRUE(Material->SetVectorParameterValue("SkyTint", Tint));
			ASSERT_TRUE(Material->SetScalarParameterValue("SkyIntensity", Intensity));
			FAssetCompilingManager::Get().FinishCompilationForObject(*Material);
			ASSERT_TRUE(Dome->SetMaterial(Material));
			World.SendAllEndOfFrameUpdates();
		};

		const auto Target = FRHITextureCreateDesc::Create2D("SkyBox", 17, 17, EPixelFormat::SRGBA8_UNORM)
			.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource | ETextureCreateFlags::SourceCopy);
		auto Render = [&](const FVector3& Direction, FByteBuffer& Pixels, double Aspect = 1.0) {
			FSceneViewInitOptions View;
			View.ViewMatrix = MakePrincipalAxisViewMatrix(Direction, {});
			View.ProjectionMatrix = glm::perspectiveLH_ZO(glm::half_pi<double>(), Aspect, 1000.0, 0.1);
			View.AspectRatioConstraint = Aspect;
			View.ClearColor = FVector4f(0.f);
			ASSERT_EQ(RenderPreparedGeometryView(Renderer, *World.GetRenderScene(), View, Target, &Pixels),
				ERenderViewResult::Success);
			ASSERT_EQ(Pixels.size(), 17u * 17 * 4);
		};

		std::array<FByteBuffer, TextureCubeFaceCount> Faces;
		auto CheckFaces = [&](const auto& Expected, const char* Label) {
			for (size_t Face = 0; Face < Directions.size(); ++Face)
			{
				SCOPED_TRACE(std::format("{} face {}", Label, Face));
				ASSERT_NO_FATAL_FAILURE(Render(Directions[Face], Faces[Face]));
				ExpectRgbNear(Faces[Face], 17, 8, 8, Expected[Face], 12);
				EXPECT_TRUE(FFileHelper::SaveArrayToFile(Faces[Face],
					CaptureDirectory / std::format("{}-{}.rgba8", Label, Face)));
			}
		};
		ASSERT_NO_FATAL_FAILURE(SetSky(CubeResult.Asset, FVector3(1), 1.f));
		ASSERT_NO_FATAL_FAILURE(CheckFaces(SourceColors, "cube"));
		FByteBuffer Left, Right, Letterboxed;
		ASSERT_NO_FATAL_FAILURE(Render({-1, 0.02, 0}, Left));
		ASSERT_NO_FATAL_FAILURE(Render({-1, -0.02, 0}, Right));
		ExpectRgbMatch(Left, Right, 17, 8, 8, 12);
		ASSERT_NO_FATAL_FAILURE(Render({1, 0.98, 0}, Left));
		ASSERT_NO_FATAL_FAILURE(Render({1, 1.02, 0}, Right));
		ExpectRgbMatch(Left, Right, 17, 8, 8, 16);
		ASSERT_NO_FATAL_FAILURE(Render(Directions[0], Letterboxed, 0.5));
		ExpectRgbNear(Letterboxed, 17, 1, 8, {0, 0, 0, 255}, 2);
		EXPECT_EQ(FindClosestCenterRgb(Letterboxed, Faces, 17), 0u);

		ASSERT_NO_FATAL_FAILURE(SetSky(HdrCubeResult.Asset, FVector3(HdrTint), HdrIntensity));
		ASSERT_NO_FATAL_FAILURE(CheckFaces(HdrSourceColors, "hdr-tinted"));

		FSoftObjectPath ProceduralPath;
		ASSERT_TRUE(FSoftObjectPath::TryCreate("/Engine/Materials/DefaultProceduralSky.DefaultProceduralSky", ProceduralPath));
		auto* Parent = LoadObject<DMaterial>(ProceduralPath);
		ASSERT_TRUE(Parent);
		Parent->CacheResourceShadersForRendering(EMaterialShaderPrecompileMode::Synchronous);
		auto* Procedural = NewObject<DMaterialInstanceConstant>();
		ASSERT_TRUE(Procedural->SetParentEditorOnly(Parent));
		const FVector3 Zenith{4, 2, 1};
		ASSERT_TRUE(Procedural->SetVectorParameterValue("Zenith", Zenith));
		ASSERT_TRUE(Procedural->SetVectorParameterValue("Halo", FVector3(0)));
		FAssetCompilingManager::Get().FinishCompilationForObject(*Procedural);
		ASSERT_TRUE(Dome->SetMaterial(Procedural));
		World.SendAllEndOfFrameUpdates();
		FByteBuffer Sky;
		ASSERT_NO_FATAL_FAILURE(Render({0, 0, 1}, Sky));
		const auto Mapped = DisplayMapping::MapSceneLinearToDisplayLinear(FVector3f(Zenith), 0.f);
		ExpectRgbNear(Sky, 17, 8, 8, {ColorConvert::LinearToSRGB8(Mapped.x),
			ColorConvert::LinearToSRGB8(Mapped.y), ColorConvert::LinearToSRGB8(Mapped.z), 255}, 4);

		Dome->SetVisible(false);
		World.SendAllEndOfFrameUpdates();
		FByteBuffer Empty;
		ASSERT_NO_FATAL_FAILURE(Render(Directions[0], Empty));
		EXPECT_EQ(Empty, FByteBuffer(17 * 17 * 4));
	};

	{
		Durin::TStrongObjectPtr<Durin::DWorld> World(Durin::NewObject<Durin::DWorld>());
		ASSERT_TRUE(World->InitWorld({.Renderer = &Renderer}));
		ValidateSky(*World);
		World->CleanupWorld();
		Durin::FlushRenderingCommands();
	}
	Durin::FPackagePath CubePath;
	if (Durin::FPackagePath::TryCreate("/SkyBoxAssetTests/PanoramaLdr", CubePath))
	{
		EXPECT_TRUE(Durin::UnloadPackage(
			CubePath, Durin::EAssetPackageUnloadPolicy::DiscardUnsaved));
		const auto DeleteResult = Durin::Testing::RemoveAssetPackageForTests(CubePath);
		EXPECT_TRUE(DeleteResult) << (DeleteResult.error().ToString());
	}
	else
	{
		ADD_FAILURE() << "Failed to create the cube cleanup path.";
	}
	Durin::FPackagePath HdrCubePath;
	if (Durin::FPackagePath::TryCreate("/SkyBoxAssetTests/PanoramaHdr", HdrCubePath))
	{
		EXPECT_TRUE(Durin::UnloadPackage(
			HdrCubePath, Durin::EAssetPackageUnloadPolicy::DiscardUnsaved));
		const auto DeleteResult = Durin::Testing::RemoveAssetPackageForTests(HdrCubePath);
		EXPECT_TRUE(DeleteResult) << (DeleteResult.error().ToString());
	}
	else
	{
		ADD_FAILURE() << "Failed to create the HDR cube cleanup path.";
	}
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
	EngineEnv.Reset();
	Durin::CollectGarbage(Durin::EObjectFlags::NoFlags);
	RendererLifecycle.Shutdown();
	Durin::FlushRenderingCommands();
}
