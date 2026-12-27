#pragma once

#include "NativeDerivedDataCacheEnvironment.h"
#include "NativeTestEnvironments.h"
#include "NativeTaskEnvironment.h"
#include "NativeAssetEnvironment.h"
#include "NativeAuthoredShaderEnvironment.h"
#include "NativeRenderingEnvironment.h"
#include "RHIGlobals.h"
#include "CoreMinimal.h"
#include "Asset/Load.h"
#include "AssetRegistry/Scan.h"
#include "DObject/StrongObjectPtr.h"
#include "DObject/ObjectLifecycle.h"
#include "Engine/Level.h"
#include "Engine/World.h"
#include "NativeTestSupport.h"
#include "Modules/ModuleManager.h"
#include "DObject/DObjectGlobals.h"
#include "GeometryDepthCaptureTestSupport.h"
#include "LightSceneTestSupport.h"
#include "Materials/MaterialTranslation.h"
#include "Materials/MaterialInterface.h"
#include "Materials/ObjectCacheContext.h"
#include "Materials/MaterialInstance.h"
#include "Texture/Texture2D.h"
#include <glm/gtc/packing.hpp>
#include "Misc/MountPathTestSupport.h"
#include "Misc/Paths.h"
#include "Misc/FileHelper.h"
#include "PreDisplayReadbackTestSupport.h"
#include "Rendering/WaterSceneData.h"
#include "Shader/ShaderCompilingManager.h"
#include "Shader/ShaderData.h"
#include "WaterBodyActor.h"
#include "WaterRenderingTestSupport.h"
#include "WaterNormalCapture.h"
#include "WaterSubsystem.h"
#include "WaterZone.h"

namespace Durin::Testing
{
	static TTestEnvironments<FDerivedDataCacheEnvironment, FTaskEnvironment, FAssetEnvironment, FAuthoredShaderEnvironment> Environments;
}

namespace Durin::Tests
{
	DURIN_IMPLEMENT_GLOBAL_SHADER(FDepthCaptureVertexShader);
	DURIN_IMPLEMENT_GLOBAL_SHADER(FDepthCaptureFragmentShader);
}

static auto QualifyWaterZone(Durin::ERHIBackend Backend) -> void
{
	using namespace Durin;
	using namespace Durin::Tests;
	using namespace Durin::Tests::Water;
	const auto GameContent = Testing::GetTestWorkDirectory() / "GameContent";
	std::filesystem::create_directories(GameContent);
	const std::array Definitions{FMountPoint{
		.VirtualRoot = "/Plugins/Water/", .Owner = EMountOwner::Extension,
		.Root = std::filesystem::path(FPaths::RootDir()) / "Engine/Plugins/Water/Content", .bAutoScan = true},
		FMountPoint{.VirtualRoot = "/Engine/", .Owner = EMountOwner::Engine, .Root = FPaths::EngineContentDir()},
		FMountPoint{.VirtualRoot = "/Game/", .Owner = EMountOwner::ActiveProject, .Root = GameContent}};
	Testing::FScopedMountRegistryFixture Mounts(Definitions);
	ASSERT_TRUE(Mounts.IsValid()) << Mounts.GetError();
	FModuleManager::Get().LoadModuleChecked("TextureCompressor");
	ASSERT_TRUE(RefreshAssetRegistry());
	FModuleManager::Get().LoadModuleChecked("Water");
	FModuleManager::Get().LoadModuleChecked("RenderCore");
	Testing::FScopedRenderingEnvironment Rendering(Backend);
	const auto Output = FShaderCompilingManager::Get().CompileGeneratedSync({
		.Target = GetRuntimeShaderTarget(), .VirtualPath = "/Generated/Qualification/WaterDepthCapture",
		.Source = std::string(DepthCaptureSource), .EntryPoints = {"VertexMain", "FragmentMain"},
		.Frequencies = {EShaderFrequency::Vertex, EShaderFrequency::Fragment}});
	ASSERT_TRUE(Output) << FormatShaderCompilerErrors(Output.Errors);
	const std::array<const FShaderType*, 2> DepthTypes{&FDepthCaptureVertexShader::StaticType(), &FDepthCaptureFragmentShader::StaticType()};
	ASSERT_TRUE(GeometryDepthCaptureMap.Initialize(DepthTypes, Output, GetRuntimeShaderTarget()));
	const std::shared_ptr<void> DepthCleanup(nullptr, [](void*) { GeometryDepthCaptureMap.Reset(); });
	auto& Renderer = Rendering.GetRenderer();
	InitializeAssetCompilingManager();
	const std::shared_ptr<void> AssetCleanup(nullptr, [](void*) {
		ShutdownAssetCompilingManager();
		CollectGarbage(EObjectFlags::NoFlags);
	});
	FSoftObjectPath MaterialPath;
	ASSERT_TRUE(FSoftObjectPath::TryCreate("/Plugins/Water/Materials/WaterZoneSurface.WaterZoneSurface", MaterialPath));
	TStrongObjectPtr<DMaterialInterface> Material(LoadObject<DMaterialInterface>(MaterialPath));
	ASSERT_TRUE(Material);
	{
		FMaterialCompilerEnvironment Environment;
		ASSERT_TRUE(BuildDefaultMaterialCompilerEnvironment(Environment));
		const auto Capture = SnapshotMaterialCompilerInput(*Material, Environment);
		ASSERT_TRUE(Capture);
		const auto& Input = Capture.Snapshot->Input;
		EXPECT_NE(std::ranges::find(Input.Environment.Dependencies, "/Plugins/Water/GerstnerWaves.slang",
			&FMaterialCompilerDependency::VirtualPath), Input.Environment.Dependencies.end());
		uint32 Calls = 0;
		for (const auto& Node : Input.IR.Nodes)
		{
			if (const auto* Call = std::get_if<MIR::FShaderFunctionCall>(&Node.Instruction);
				Call && Call->GetDefinition().Body.contains("WaterData["))
			{
				ASSERT_EQ(Node.Inputs.size(), 4u);
				const auto* Index = std::get_if<MIR::FCustomDataRead>(&Input.IR.Nodes[Node.Inputs[3]].Instruction);
				ASSERT_NE(Index, nullptr);
				EXPECT_EQ(Index->Op, MIR::ECustomData::PrimitiveCustomData);
				EXPECT_EQ(Index->Index, 0u);
				++Calls;
			}
			if (const auto* Read = std::get_if<MIR::FCustomDataRead>(&Node.Instruction))
			{
				EXPECT_EQ(Read->Index, 0u);
				EXPECT_EQ(Read->Op, MIR::ECustomData::PrimitiveCustomData);
			}
		}
		EXPECT_GT(Calls, 0u);
		auto Translation = MaterialBuildPrivate::TranslateMaterialInput(Input);
		ASSERT_TRUE(Translation);
		bool Vertex = false, Pixel = false;
		for (const auto& Job : MakeMaterialShaderStageRequests(Translation))
		{
			const bool UsesWaves = Job.Source.contains("WaterData[waterBodyIndex]");
			if (Job.EntryPoints.front() == "VertexMain") Vertex |= UsesWaves;
			if (Job.EntryPoints.front() == "SingleLayerWaterFragmentMain") Pixel |= UsesWaves;
		}
		EXPECT_TRUE(Vertex);
		EXPECT_TRUE(Pixel);
	}
	DTexture* Detail = nullptr;
	ASSERT_TRUE(Material->GetTextureParameterValue("WaterSurfaceDetailNormal", Detail));
	DTexture* RiverDetail = nullptr;
	ASSERT_TRUE(Material->GetTextureParameterValue("RiverFlowNormal", RiverDetail));
	ASSERT_EQ(RiverDetail, Detail);
	ASSERT_TRUE(Detail && Detail->FinishCachePlatformData());
	FlushRenderingCommands();
	ASSERT_NE(Detail->GetResource(), nullptr);
	TStrongObjectPtr<DMaterialInstanceConstant> Instance(NewObject<DMaterialInstanceConstant>());
	ASSERT_TRUE(Instance->SetParentEditorOnly(Material.Get()));
	for (const auto Name : {"WaterNearRepeat", "WaterNearSpeed", "WaterNearStrength", "WaterFarRepeat",
		"WaterFarSpeed", "WaterFarStrength", "WaterDetailStart", "WaterDetailLength", "WaterFresnelPower", "WaterGrazingStrength",
		"RiverLargeRepeat", "RiverLargeCycle", "RiverLargeStrength", "RiverSmallRepeat", "RiverSmallCycle",
		"RiverSmallStrength", "RiverFlowSpeed", "RiverFullStrengthSpeed", "RiverNoiseScale", "RiverNoiseAmount"})
	{
		float Value = 0;
		ASSERT_TRUE(Material->GetScalarParameterValue(Name, Value)) << Name;
		ASSERT_TRUE(Instance->SetScalarParameterValue(Name, Value * .5f)) << Name;
		float Override = 0;
		ASSERT_TRUE(Instance->GetScalarParameterValue(Name, Override));
		EXPECT_FLOAT_EQ(Override, Value * .5f);
	}
	const auto Feature = FSceneInterface::GetDefaultFeatureLevel();
	Material->CacheResourceShadersForRendering(Feature, EMaterialShaderPrecompileMode::Synchronous);
	ASSERT_TRUE(Material->GetGameThreadShaderMap(Feature)) << FormatMaterialProgramDiagnostics(Material->GetMaterialCompileDiagnostics(Feature));

	TStrongObjectPtr<DWorld> World(NewObject<DWorld>());
	const std::shared_ptr<void> WorldCleanup(nullptr, [&](void*) {
		World->CleanupWorld(); FlushRenderingCommands();
	});
	ASSERT_TRUE(World->InitWorld({.Renderer = &Renderer}));
	auto* Scene = static_cast<FScene*>(World->GetRenderScene());
	auto* Level = World->GetPersistentLevel();
	const auto* Water = World->GetSubsystem<DWaterSubsystem>();
	ASSERT_NE(Water, nullptr);
	constexpr double Time = .75;
	// Whole noise tiles put the center sample exactly at the river phase origin.
	const FVector2 Center(100008., -199998.);
	auto* Ocean = Level->SpawnActor<AOceanActor>();
	auto* Lake = Level->SpawnActor<ALakeActor>();
	auto* River = Level->SpawnActor<ARiverActor>();
	auto* Actor = Level->SpawnActor<AWaterZoneActor>();
	ASSERT_TRUE(Ocean && Lake && River && Actor);
	ASSERT_TRUE(Ocean->SetActorLocation(FVector3(Center, .4)));
	ASSERT_TRUE(Ocean->GetWaterBody()->SetCoverage({3, 3}));
	Ocean->GetWaterBody()->SetWaveAsset(NewObject<DWaterWaves>());
	ASSERT_TRUE(Lake->SetActorLocation(FVector3(Center, .68)));
	ASSERT_TRUE(Lake->GetWaterBody()->SetBoundary({.Vertices = {{-1.25, -.8}, {-.6, -.8}, {-.6, .8}, {-1.25, .8}}}));
	Lake->GetWaterBody()->SetPriority(1);
	ASSERT_TRUE(River->SetActorLocation(FVector3(Center, 0)));
	ASSERT_TRUE(River->GetWaterBody()->SetPoints({
		{.Position = {-.8, 0, .74}, .Width = .3}, {.Position = {.55, 0, .62}, .Width = .3}}));
	River->GetWaterBody()->SetPriority(2);
	ASSERT_TRUE(Actor->SetActorLocation(FVector3(Center, 0)));
	auto* Zone = Actor->GetZone();
	ASSERT_TRUE(Zone->SetSettings({.TilesPerAxis = 2, .TileSize = 1.5, .CellsPerTile = 16}));
	World->Tick({});
	ASSERT_TRUE(Zone->GetDiagnostic().empty()) << Zone->GetDiagnostic();
	ASSERT_GT(Zone->GetTileSectionCount(), 4u);
	{
		FObjectCacheContext Objects;
		uint32 FoundTiles = 0;
		for (auto* Primitive : Objects.GetPrimitivesAffectedByMaterial(Material.Get()))
			if (auto* Tile = Cast<DWaterZoneTileComponent>(Primitive); Tile && Tile->GetOwner() == Actor)
				++FoundTiles;
		EXPECT_EQ(FoundTiles, Zone->GetTileSectionCount());
	}
	const auto PublishedWaterData = [&] {
		std::weak_ptr<const FWaterSceneData> Result;
		EnqueueRenderCommand("InspectWaterData", [&](FRHICommandListImmediate&) {
			if (auto Data = Scene->GetWaterData_RenderThread())
			{
				EXPECT_TRUE(Data->GetBuffer());
				Result = Data;
			}
		});
		FlushRenderingCommands();
		return Result;
	};
	const auto FirstGeneration = PublishedWaterData();
	ASSERT_FALSE(FirstGeneration.expired());
	const auto Counts = Zone->GetTriangleCounts();
	EXPECT_GT(Counts[0], Counts[1]);

	constexpr uint32 Width = 129;
	const auto Capture = [&](double HalfWidth, EViewLODMode Mode, FByteBuffer& DepthPixels, std::array<uint32, 2>& LodDraws) {
		FSceneViewInitOptions View;
		View.UnconstrainedViewRect.Width = Width;
		View.UnconstrainedViewRect.Height = Width;
		View.MaterialTimeSeconds = Time;
		View.Settings.Mode.LODMode = Mode;
		View.Settings.Mode.VisibilityMode = EViewVisibilityMode::FrustumCullingDisabled;
		View.ViewLocation = FVector3(Center, 0);
		View.ViewMatrix[3] = FVector4(-Center, 0, 1);
		View.ProjectionMatrix[0][0] = 1. / HalfWidth;
		View.ProjectionMatrix[1][1] = 1. / HalfWidth;
		std::shared_ptr<FRHITextureReadback> Readback;
		auto Reads = std::make_shared<Durin::Tests::FPassCapture>();
		Reads->PreDisplay = [&](FRDGBuilder& Graph, const FPreDisplayInputs& Inputs) -> FRDGPassHandle {
			if (Inputs.Depth) AddDepthReadbackPass(Graph, Inputs.Depth, Readback);
			return {};
		};
		const auto Target = FRHITextureCreateDesc::Create2D("WaterZone", Width, Width, EPixelFormat::SRGBA8_UNORM)
			.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource);
		Reads->InspectView = [&](const FViewInfo& Snapshot) {
			LodDraws.fill(0);
			for (const auto& Item : Snapshot.Logical.Visibility.PrimitiveViewRelevanceMap)
				if (Item.Flags.bStaticRelevance && Item.ViewFact.LOD && Item.ViewFact.LOD->Selected < LodDraws.size())
					++LodDraws[Item.ViewFact.LOD->Selected];
		};
		const auto Result = RenderPreparedGeometryView(Renderer, *Scene, View, Target, {}, {}, {}, nullptr, Reads);
		ASSERT_EQ(Result, ERenderViewResult::Success);
		ASSERT_NO_FATAL_FAILURE(TakeWaterReadback(Readback, DepthPixels));
		ASSERT_EQ(DepthPixels.size(), Width * Width * sizeof(float));
	};
	double MaxHeightError = 0;
	const auto CheckPoint = [&](const FByteBuffer& Pixels, double HalfWidth, double RequestedX,
		const DWaterBodyComponent* ExpectedBody) {
		const auto PixelX = uint32((RequestedX / HalfWidth + 1.) * .5 * Width);
		ASSERT_LT(PixelX, Width);
		const double X = (2. * (PixelX + .5) / Width - 1.) * HalfWidth;
		const auto Sample = Water->QueryWater(FVector3(Center + FVector2(X, 0), 0), Time);
		ASSERT_TRUE(Sample);
		if (ExpectedBody) EXPECT_EQ(Sample->Body, ExpectedBody);
		float DeviceZ = 0;
		std::memcpy(&DeviceZ, Pixels.data() + (Width / 2 * Width + PixelX) * sizeof(float), sizeof(float));
		MaxHeightError = std::max(MaxHeightError, std::abs(DeviceZ - Sample->SurfacePosition.z));
		EXPECT_NEAR(DeviceZ, Sample->SurfacePosition.z, .001) << "world offset x=" << X;
	};
	FByteBuffer Fine, Coarse;
	std::array<uint32, 2> NearDraws{}, FarDraws{};
	ASSERT_NO_FATAL_FAILURE(Capture(1.5, EViewLODMode::ForceLOD0, Fine, NearDraws));
	EXPECT_GT(NearDraws[0], 0u);
	EXPECT_EQ(NearDraws[1], 0u);
	CheckPoint(Fine, 1.5, -1.0, Lake->GetWaterBody());
	CheckPoint(Fine, 1.5, -.7, River->GetWaterBody());
	CheckPoint(Fine, 1.5, .53, River->GetWaterBody());
	CheckPoint(Fine, 1.5, .58, Ocean->GetWaterBody());
	CheckPoint(Fine, 1.5, 0., River->GetWaterBody());
	ASSERT_NO_FATAL_FAILURE(Capture(4., EViewLODMode::Automatic, Coarse, FarDraws));
	EXPECT_GT(FarDraws[1], 0u);
	CheckPoint(Coarse, 4., .8, Ocean->GetWaterBody());
	CheckPoint(Coarse, 4., 0., River->GetWaterBody());

	// The lake has no Gerstner waves. Move the view origin without changing the
	// orthographic footprint to isolate distance blending at the same texels.
	const auto CaptureNormals = [&](double Height, double Seconds, FByteBuffer& Pixels) {
		FSceneViewInitOptions View;
		View.UnconstrainedViewRect.Width = View.UnconstrainedViewRect.Height = Width;
		View.MaterialTimeSeconds = Seconds;
		View.Settings.Mode.LODMode = EViewLODMode::ForceLOD0;
		View.Settings.Mode.VisibilityMode = EViewVisibilityMode::FrustumCullingDisabled;
		View.ViewLocation = FVector3(Center, Height);
		View.ViewMatrix[3] = FVector4(-Center, 0, 1);
		View.ProjectionMatrix[0][0] = View.ProjectionMatrix[1][1] = 1. / 1.5;
		std::shared_ptr<FRHITextureReadback> Readback;
		auto Reads = std::make_shared<Durin::Tests::FPassCapture>();
		CaptureWaterNormals(*Reads, Readback);
		const auto Target = FRHITextureCreateDesc::Create2D("WaterNormals", Width, Width, EPixelFormat::SRGBA8_UNORM)
			.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource | ETextureCreateFlags::SourceCopy);
		ASSERT_EQ(RenderPreparedGeometryView(Renderer, *Scene, View, Target, {}, {}, {}, nullptr, Reads), ERenderViewResult::Success);
		ASSERT_NO_FATAL_FAILURE(TakeWaterReadback(Readback, Pixels));
		ASSERT_EQ(Pixels.size(), Width * Width * 8u);
	};
	FByteBuffer Near, Mid, Far, NearLater, FarLater;
	ASSERT_NO_FATAL_FAILURE(CaptureNormals(5, Time, Near));
	const auto Frames = Testing::CreateTestFixtureDirectory("WaterZoneFrames");
	ASSERT_TRUE(FFileHelper::SaveArrayToFile(Fine, Frames / "fine.r32f"));
	ASSERT_TRUE(FFileHelper::SaveArrayToFile(Near, Frames / "near.rgba16f"));
	ASSERT_NO_FATAL_FAILURE(CaptureNormals(38.68, Time, Mid));
	ASSERT_NO_FATAL_FAILURE(CaptureNormals(80, Time, Far));
	ASSERT_NO_FATAL_FAILURE(CaptureNormals(5, Time + 1, NearLater));
	ASSERT_NO_FATAL_FAILURE(CaptureNormals(80, Time + 1, FarLater));
	const auto ReadSlope = [&](const FByteBuffer& Pixels, uint32 X, uint32 Y) {
		const auto N = ReadWaterNormal(Pixels, Y * Width + X);
		EXPECT_GT(N.z, .9);
		return FVector2(N.x, N.y) / N.z;
	};
	double NearMotion = 0, FarMotion = 0, Difference = 0;
	for (uint32 Y = 76; Y < 90; ++Y)
		for (uint32 X = 16; X < 30; ++X)
		{
			const auto Slope = [&](const FByteBuffer& Pixels) { return ReadSlope(Pixels, X, Y); };
			const auto A = Slope(Near), B = Slope(Far);
			NearMotion = std::max(NearMotion, glm::length(A - Slope(NearLater)));
			FarMotion = std::max(FarMotion, glm::length(B - Slope(FarLater)));
			Difference = std::max(Difference, glm::length(A - B));
			EXPECT_LT(glm::length(Slope(Mid) - .5 * (A + B)), .002);
		}
	EXPECT_GT(NearMotion, .008);
	EXPECT_GT(FarMotion, .004);
	EXPECT_GT(Difference, .008);
	// The old single-frequency wave repeated every second and had no lateral slope.
	constexpr uint32 Midpoint = Width / 2;
	double LateralMotion = 0;
	for (uint32 X = Midpoint - 15; X <= Midpoint + 15; ++X)
	{
		const auto Delta = ReadSlope(Near, X, Midpoint) - ReadSlope(NearLater, X, Midpoint);
		LateralMotion = std::max(LateralMotion, std::abs(Delta.y));
	}
	EXPECT_GT(LateralMotion, .005);
	for (const auto Name : {"RiverLargeCycle", "RiverSmallCycle"})
	{
		float Cycle = 0;
		ASSERT_TRUE(Material->GetScalarParameterValue(Name, Cycle));
		for (double Reset : {.5 * Cycle, double(Cycle)})
		{
			FByteBuffer Before, After;
			ASSERT_NO_FATAL_FAILURE(CaptureNormals(5, Reset - .0001, Before));
			ASSERT_NO_FATAL_FAILURE(CaptureNormals(5, Reset + .0001, After));
			EXPECT_LT(glm::length(ReadSlope(Before, Midpoint, Midpoint) - ReadSlope(After, Midpoint, Midpoint)), .005)
				<< Name << " at " << Reset;
		}
	}
	Ocean->GetWaterBody()->ReregisterComponent();
	// Leave a narrow strip of ocean in one tile opposite a full-width ocean tile.
	// The same wave field then meets at a mixed-detail edge in the automatic capture.
	auto* EdgeLake = Level->SpawnActor<ALakeActor>();
	ASSERT_NE(EdgeLake, nullptr);
	ASSERT_TRUE(EdgeLake->SetActorLocation(FVector3(Center, .68)));
	ASSERT_TRUE(EdgeLake->GetWaterBody()->SetBoundary({.Vertices = {
		{0, 0}, {.7, 0}, {.7, .3}, {.95, .3}, {.95, 0}, {1.5, 0}, {1.5, 1.5}, {0, 1.5}}}));
	EdgeLake->GetWaterBody()->SetPriority(1);
	World->Tick({});
	FByteBuffer Mixed;
	std::array<uint32, 2> MixedDraws{};
	ASSERT_NO_FATAL_FAILURE(Capture(2.5, EViewLODMode::Automatic, Mixed, MixedDraws));
	EXPECT_GT(MixedDraws[0], 0u);
	EXPECT_GT(MixedDraws[1], 0u);
	CheckPoint(Mixed, 2.5, -.7, River->GetWaterBody());
	CheckPoint(Mixed, 2.5, 0., River->GetWaterBody());
	CheckPoint(Mixed, 2.5, .85, Ocean->GetWaterBody());
	std::cout << std::format("Water Zone heights within {:.3f} mm, initial fine/coarse triangles {}/{}, automatic mixed draws {}/{}\n",
		MaxHeightError * 1000, Counts[0], Counts[1], MixedDraws[0], MixedDraws[1]);
	const auto SecondGeneration = PublishedWaterData();
	EXPECT_TRUE(FirstGeneration.expired());
	ASSERT_FALSE(SecondGeneration.expired());
	FWaterBoundary CrowdedBoundary;
	for (uint32 I = 0; I < 140; ++I)
	{
		const double Angle = double(I) / 140. * 6.283185307179586;
		CrowdedBoundary.Vertices.emplace_back(.7 * std::cos(Angle), .7 * std::sin(Angle));
	}
	ASSERT_TRUE(Lake->GetWaterBody()->SetBoundary(std::move(CrowdedBoundary)));
	World->Tick({});
	EXPECT_FALSE(Zone->GetDiagnostic().empty());
	EXPECT_EQ(Zone->GetTileSectionCount(), 0u);
	EXPECT_TRUE(PublishedWaterData().expired());
	EXPECT_TRUE(SecondGeneration.expired());
	EXPECT_TRUE(Water->QueryWater(FVector3(Center, 0), Time));
	ASSERT_TRUE(Level->DestroyActor(Actor));
	EXPECT_TRUE(Water->QueryWater(FVector3(Center, 0), Time));
}
