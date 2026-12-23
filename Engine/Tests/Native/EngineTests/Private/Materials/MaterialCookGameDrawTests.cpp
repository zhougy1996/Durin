#include "Actors/CameraActor.h"
#include "Actors/PostProcessVolume.h"
#include "Components/CameraComponent.h"
#include "Engine/Level.h"
#include "Engine/World.h"
#include "VolumeTrackTestSupport.h"
#include "EngineTestEnvironment.h"
#include "NativeRenderingEnvironment.h"
#include "Asset/Load.h"
#include "Texture/Texture2D.h"
#include "Tasks/TaskScheduler.h"
#include "AssetRegistry/Scan.h"
#include "Materials/Material.h"
#include "Materials/MaterialParameterCollection.h"
#include "Materials/MaterialRenderProxy.h"
#include "Rendering/StaticMeshBatchPublication.h"
#include "Materials/MaterialInstance.h"
#include "Materials/MaterialShaderMap.h"
#include "Misc/FileHelper.h"
#include "Yaml/Yaml.h"
#include "Misc/MountPathTestSupport.h"
#include "NativeAssetRuntimeTestSupport.h"
#include "NativeDObjectTestSupport.h"
#include "Modules/ModuleTestSupport.h"
#include "Shader/ShaderData.h"
#include "CoreGlobals.h"
#include "DynamicRHI.h"
#include "RendererModule.h"
#include "PSOPrecache.h"
#include "PSOPrecacheMaterial.h"
#include "Renderers/MeshPassProcessor.h"
#include "Renderers/MeshVertexFactory.h"
#include "Rendering/StaticMeshBatchBinding.h"
#include "RenderingThread.h"
#include "RHICommandList.h"
#include "SceneTestAccess.h"
#include "GeometrySubmissionTestSupport.h"
#include "LightSceneTestSupport.h"
#include "WaterRenderingTestSupport.h"
#include "InspectionMaterialTestSupport.h"
#include "BufferVisualizationData.h"
#include "Windows/WindowsPlatform.h"

enum class ECookedInstanceVariant { Inherited, StaticSwitch, SingleSided, Masked, NoDepthWrite };

static void VerifyCookedInstanceDraws(const char* Snapshot, ECookedInstanceVariant Variant,
	const char* FaultLibrary = nullptr, std::string_view ErrorPrefix = {})
{
	using namespace Durin;
	using namespace Durin::Tests;
	const bool bShared = std::string_view(Snapshot) == "Shared";
	const bool bStaticOverride = Variant == ECookedInstanceVariant::StaticSwitch;
	const bool bSingleSided = Variant == ECookedInstanceVariant::SingleSided;
	const bool bMasked = Variant == ECookedInstanceVariant::Masked;
	const bool bDepthWriteOverride = Variant == ECookedInstanceVariant::NoDepthWrite;
	const bool bMiddleOwnsProgram = bStaticOverride || bMasked || bSingleSided;
	const bool bMiddleOwnsResource = bMiddleOwnsProgram || bDepthWriteOverride;
	const bool bLeafOwnsProgram = bDepthWriteOverride || bSingleSided;
	const auto* Directory = std::getenv("DURIN_MATERIAL_GAME_CORPUS_DIR");
	ASSERT_NE(Directory, nullptr) << "Export the MaterialCookTests corpus first.";
	const auto Output = std::filesystem::absolute(Directory) / Snapshot;
	// Windows rejects any other handle's read overlapping an exclusively locked byte range.
	// Keep the locks from before shader initialization through the last pixel readback.
	std::unique_ptr<void, decltype(&CloseHandle)> RangeLock(nullptr, &CloseHandle);
	if (bSingleSided && !FaultLibrary)
	{
		const auto Text = FFileHelper::LoadFileToString(Output / "unused-stage-ranges.txt");
		ASSERT_TRUE(Text);
		const auto Handle = CreateFileW((Output / ShaderCookedLibraryRelativePath).c_str(), GENERIC_READ,
			FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
		ASSERT_NE(Handle, INVALID_HANDLE_VALUE);
		RangeLock.reset(Handle);
		std::istringstream Ranges(*Text);
		uint64 Offset, Size;
		size_t Count = 0;
		while (Ranges >> Offset >> Size)
		{
			OVERLAPPED Position{};
			Position.Offset = static_cast<DWORD>(Offset);
			Position.OffsetHigh = static_cast<DWORD>(Offset >> 32);
			ASSERT_GT(Size, 0u);
			ASSERT_TRUE(LockFileEx(Handle, LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0,
				static_cast<DWORD>(Size), static_cast<DWORD>(Size >> 32), &Position));
			++Count;
		}
		ASSERT_TRUE(Ranges.eof());
		ASSERT_GT(Count, 0u);
	}
	const auto Expected = FFileHelper::LoadFileToString(Output / "expected-maps.txt");
	ASSERT_TRUE(Expected);
	std::istringstream ExpectedMaps(*Expected);
	Testing::InitializeAssetSystemForTests();
	std::vector Mounts{FMountPoint{.VirtualRoot = "/MaterialTests/", .Owner = EMountOwner::Test,
		.Root = Output / "MaterialTests", .bAutoScan = true}};
	const bool bBootDefault = std::string_view(Snapshot) == "Cooked";
	if (bBootDefault) Mounts.push_back({.VirtualRoot = "/Engine/", .Owner = EMountOwner::Engine,
		.Root = Output / "Engine", .bAutoScan = true});
	Testing::FScopedMountRegistryFixture Registry(Mounts);
	ASSERT_TRUE(Registry.IsValid());
	const auto Shaders = InitializeShaderData(FShaderDataConfiguration::Cooked(FaultLibrary ? Output.parent_path() / FaultLibrary : Output));
	ASSERT_TRUE(Shaders) << Shaders.error();
	const std::shared_ptr<void> ShaderScope(nullptr, [](void*) { ShutdownShaderData(); });
	FModuleManager::Get().LoadModule("RenderCore");
	Durin::Testing::FScopedRenderingEnvironment Rendering(Durin::ERHIBackend::Vulkan);
	auto& Renderer = Rendering.GetRenderer();
	Testing::FScopedAssetRuntimeForTests Runtime;
	ASSERT_TRUE(Runtime.RestartCooked(Output));
	ASSERT_TRUE(RefreshAssetRegistry(EAssetRegistryScanMode::FullValidation));
	Testing::FEngineTestEnvironment EngineEnv;
	if (bBootDefault)
	{
		ASSERT_TRUE(EngineEnv.InitDefaultMaterials());
		FPackagePath EffectPath;
		ASSERT_TRUE(FPackagePath::TryCreate("/MaterialTests/PostProcess", EffectPath));
		auto* Effect = LoadObject<DMaterial>(Testing::MakePackageLeafAssetObjectPathForTests(EffectPath));
		ASSERT_TRUE(Effect);
		EXPECT_EQ(Effect->GetDomain(), EMaterialDomain::PostProcess);
		EXPECT_EQ(Effect->GetStaticProperties().BlendableLocation, EBlendableLocation::BL_ReplacingTonemapper);
		EXPECT_EQ(Effect->GetStaticProperties().BlendablePriority, -17);
		EXPECT_TRUE(Effect->GetStaticProperties().bBlendableOutputAlpha);
		Effect->CacheResourceShadersForRendering(ERHIFeatureLevel::ES3_1, EMaterialQualityLevel::High, EMaterialShaderPrecompileMode::Synchronous);
		const auto EffectMap = Effect->GetGameThreadShaderMap(ERHIFeatureLevel::ES3_1, EMaterialQualityLevel::High);
		ASSERT_TRUE(EffectMap);
		EXPECT_FALSE(EffectMap->HasAuthoredTranslation());
		EXPECT_TRUE(EffectMap->GetCompilationOutput().StaticProperties.bBlendableOutputAlpha);
		Inspection::FFixture Fixture;
		ASSERT_NO_FATAL_FAILURE(Fixture.Init());
		ASSERT_NO_FATAL_FAILURE(Inspection::Verify(Renderer, Fixture));
		struct FCatalogScope { ~FCatalogScope() { GetBufferVisualizationData().Shutdown(); } } CatalogScope;
		auto& Data = GetBufferVisualizationData();
		FYamlDocument Config;
		// A packaged material alone must not opt a cooked game into debug views.
		constexpr auto Final = "/Engine/BufferVisualization/M_PP_FinalImage";
		ASSERT_FALSE(FindPackage(Final));
		ASSERT_TRUE(Config.Parse(R"(Engine.BufferVisualizationMaterials:
  FinalImage: {Material: /Engine/BufferVisualization/M_PP_FinalImage.M_PP_FinalImage, UseFinalImage: true}
)"));
		EXPECT_FALSE(Data.Initialize(Config.GetRootView()));
		EXPECT_FALSE(Data.GetRecord("FinalImage"));
		EXPECT_FALSE(FindPackage(Final));
		ASSERT_TRUE(Config.LoadFromFile(Output.parent_path() / "Project.yaml"));
		ASSERT_TRUE(Data.Initialize(Config.GetRootView()));
		EXPECT_FALSE(Data.GetMaterial("Outside"));
		ASSERT_NO_FATAL_FAILURE(Inspection::VerifyProject(Renderer, Fixture));
		EXPECT_FALSE(Effect->GetStaticProperties().bIsBlendable);
		FPackagePath MapPath;
		ASSERT_TRUE(FPackagePath::TryCreate("/MaterialTests/Volumes", MapPath));
		TStrongObjectPtr<DWorld> Map(LoadObject<DWorld>(Testing::MakePackageLeafAssetObjectPathForTests(MapPath)));
		ASSERT_TRUE(Map && Map->InitWorld());
		auto* Camera = Cast<ACameraActor>(Map->FindActorByName("Camera"));
		auto* Red = Cast<APostProcessVolume>(Map->FindActorByName("Red"));
		auto* Green = Cast<APostProcessVolume>(Map->FindActorByName("Green"));
		ASSERT_TRUE(Camera && Red && Green);
		const auto& Settings = Camera->GetCameraComponent()->PostProcessSettings;
		ASSERT_EQ(Settings.WeightedBlendables.size(), 1u);
		ASSERT_EQ(Red->Settings.WeightedBlendables.size(), 1u);
		ASSERT_EQ(Green->Settings.WeightedBlendables.size(), 1u);
		auto* First = Settings.WeightedBlendables[0].Object.Get();
		ASSERT_TRUE(First && First->GetStaticProperties().bIsBlendable);
		EXPECT_EQ(Red->Settings.WeightedBlendables[0].Object.Get(), First);
		EXPECT_NE(Green->Settings.WeightedBlendables[0].Object.Get(), First);
		EXPECT_FALSE(Red->Settings.bOverride_ExposureEV);
		EXPECT_EQ(Red->Settings.ExposureEV, 4.f);
		EXPECT_EQ(Green->GetProperties().Priority, 1.f);
		ASSERT_NO_FATAL_FAILURE(VerifyVolumeTrack(Renderer, Fixture, *Map, Settings));
		EXPECT_FALSE(FModuleManager::Get().IsModuleLoaded("ShaderBuild"));
		EnqueueRenderCommand("CheckCookedDefaultMaterial", [](FRHICommandListImmediate&) {
			FStaticMeshBatchCaptureContext Capture;
			const auto* Proxy = Capture.ResolveMaterial(nullptr);
			ASSERT_TRUE(Proxy);
			const auto& Default = Proxy->GetMaterialNoFallback(Proxy->GetFeatureLevel())->GetRenderingThreadShaderMap();
			ASSERT_TRUE(Default);
			EXPECT_TRUE(Default->IsCompleteDefaultSurface());
			EXPECT_FALSE(Default->HasAuthoredTranslation());
		});
		FlushRenderingCommands();
	}
	FSceneTestOwner Scene;
	std::array<std::shared_ptr<const FMaterialShaderMap>, 4> Maps;
	std::array<FMaterialRenderProxy*, 4> Proxies{};
	constexpr size_t Parent = 0, Middle = 1, TextureOverride = 2, LowQuality = 3;
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/MaterialTests/TextureInstance", Path));
	auto* Leaf = LoadObject<DMaterialInstanceConstant>(Testing::MakePackageLeafAssetObjectPathForTests(Path));
	ASSERT_TRUE(Leaf);
	auto* Static = Leaf->GetParent();
	ASSERT_TRUE(Static);
	auto* Base = Static->GetParent();
	ASSERT_TRUE(Base);
	constexpr auto Level = ERHIFeatureLevel::ES3_1;
	const auto Local = RendererPrivate::FindMeshVertexFactory(FStaticMeshBatchBinding{}.GetFactoryKey());
	ASSERT_TRUE(Local);
	const std::array Factories{FPSOPrecacheVertexFactoryData(&Local->GetType(), FProceduralGeometry::GetVertexElements())};
	if (FaultLibrary)
	{
		Leaf->CacheResourceShadersForRendering(Level, EMaterialQualityLevel::High, EMaterialShaderPrecompileMode::Synchronous);
		EXPECT_FALSE(Leaf->GetGameThreadShaderMap(Level));
		std::vector<FMaterialPSOPrecacheRequestID> Rejected;
		EXPECT_FALSE(Leaf->PrecachePSOs(Renderer, Level, Factories, {}, EPSOPrecachePriority::High, Rejected));
		EXPECT_TRUE(Rejected.empty());
		EXPECT_FALSE(FModuleManager::Get().IsModuleLoaded("ShaderBuild"));
		EXPECT_EQ(Leaf->GetMaterialCompileStatus(Level).State, EMaterialCompileState::Failed);
		std::string MapId, RequiredHash;
		ASSERT_TRUE(bool(ExpectedMaps >> MapId >> RequiredHash));
		const auto Diagnostics = Leaf->GetMaterialCompileDiagnostics(Level);
		ASSERT_FALSE(Diagnostics.empty());
		EXPECT_EQ(Diagnostics.back().Message, std::format("{}{}.", ErrorPrefix, RequiredHash));
		return;
	}

	ASSERT_EQ(Leaf->GetMaterialResource() != Static->GetMaterialResource(), bLeafOwnsProgram);
	if (bSingleSided) ASSERT_NE(Leaf->GetMaterialResource(), Base->GetMaterialResource());
	ASSERT_EQ(Static->GetMaterialResource() != Base->GetMaterialResource(), bMiddleOwnsResource);
	// Low quality has no prepared resource yet. Its proxy must survive the owner's later publication.
	constexpr auto Low = EMaterialQualityLevel::Low;
	FMaterialRenderProxy* LowProxy = nullptr;
	std::shared_ptr<const FMaterialShaderMap> PublishedLowMap;
	if (!bSingleSided)
	{
		DMaterialInterface* Inheritor = bDepthWriteOverride ? Static : Leaf;
		auto* ShaderOwner = bMiddleOwnsProgram ? Static : Base;
		ASSERT_FALSE(Inheritor->GetMaterialResource(Level, Low));
		LowProxy = Inheritor->GetRenderProxy(Level, Low);
		ASSERT_TRUE(LowProxy);
		ASSERT_FALSE(Inheritor->GetMaterialResource(Level, Low));
		Inheritor->CacheResourceShadersForRendering(Level, Low, EMaterialShaderPrecompileMode::Synchronous);
		const auto SharedLowMap = ShaderOwner->GetGameThreadShaderMap(Level, Low);
		ASSERT_TRUE(SharedLowMap);
		const auto* LowResource = Inheritor->GetMaterialResource(Level, Low);
		ASSERT_TRUE(LowResource);
		EXPECT_EQ(LowResource != ShaderOwner->GetMaterialResource(Level, Low), bDepthWriteOverride);
		EXPECT_EQ(LowResource->GetGameThreadShaderMap(), SharedLowMap);
		ASSERT_EQ(LowProxy, Inheritor->GetRenderProxy(Level, Low));
		ASSERT_NE(LowProxy, ShaderOwner->GetRenderProxy(Level, Low));
		EnqueueRenderCommand("CaptureInheritedLowMap", [&](FRHICommandListImmediate&) {
			Proxies[LowQuality] = LowProxy;
			ASSERT_TRUE(LowProxy->EvaluateUniformExpressions_RenderThread());
				PublishedLowMap = LowProxy->GetMaterialNoFallback(Level)->GetRenderingThreadShaderMap();
		});
		FlushRenderingCommands();
		ASSERT_EQ(PublishedLowMap, SharedLowMap);
	}
#if PSO_PRECACHING_VALIDATE
	PSOPrecacheValidation::SetEnabled(true);
	struct FValidationScope { ~FValidationScope() { PSOPrecacheValidation::SetEnabled(false); } } ValidationScope;
#endif
	std::vector<FMaterialPSOPrecacheRequestID> Requests;
	const auto Precache = [&](DMaterialInterface& Material, EMaterialQualityLevel Quality) {
		std::vector<FMaterialPSOPrecacheRequestID> Submitted;
		const auto Admission = Material.PrecachePSOs(Renderer, Level, Factories, {}, EPSOPrecachePriority::High, Submitted, Quality);
		ASSERT_TRUE(Admission) << Admission.error();
		ASSERT_EQ(Submitted.size(), 1u);
		ASSERT_GT(Submitted.front().GetProgress().Pipelines, 0u) << Submitted.front().GetDiagnostic();
		Requests.push_back(Submitted.front());
	};
	size_t Index = 0;
	for (auto* Material : std::array<DMaterialInterface*, 3>{Base, Static, Leaf})
	{
		const auto Map = Material->GetGameThreadShaderMap(ERHIFeatureLevel::ES3_1);
		ASSERT_TRUE(Map) << FormatMaterialProgramDiagnostics(Material->GetMaterialCompileDiagnostics(ERHIFeatureLevel::ES3_1));
		EXPECT_FALSE(Map->HasAuthoredTranslation());
		EXPECT_EQ(Map->GetCompilationOutput().StaticProperties.bTwoSided, Index != Middle || !bSingleSided);
		std::string Id, CodeHash;
		ASSERT_TRUE(bool(ExpectedMaps >> Id >> CodeHash));
		EXPECT_EQ(Map->ShaderMapId.ToString(), Id);
		auto& Types = FShaderType::GetTypeList();
		auto Shader = std::ranges::find_if(Types, [](auto* Type) { return Type->GetName() == "FSurfaceFragmentShader"; });
		ASSERT_NE(Shader, Types.end());
		ASSERT_NO_FATAL_FAILURE(Precache(*Material, EMaterialQualityLevel::High));
		EXPECT_FALSE(Map->FindShaderIndex(**Shader, nullptr, 0));
		auto Slot = Map->FindShaderIndex(**Shader, &Local->GetType(), 0);
		ASSERT_TRUE(Slot);
		EXPECT_EQ(Map->CompiledShaders[*Slot].CodeHash.ToString(), CodeHash);
		if (Index != Parent)
		{
			DTexture* Texture{};
			ASSERT_TRUE(Material->GetTextureParameterValue("TintTexture", Texture));
			ASSERT_TRUE(Texture);
			const auto* VariantTexture = Cast<DTexture2D>(Texture);
			ASSERT_TRUE(VariantTexture);
			EXPECT_EQ(VariantTexture->Filter, ETextureFilter::Nearest);
			EXPECT_EQ(VariantTexture->AddressX, Index == Middle ? ETextureAddress::Wrap : ETextureAddress::Clamp);
			ASSERT_TRUE(Texture->FinishCachePlatformData());
			FlushRenderingCommands();
		}
		const auto* BeforeProxy = Material->GetMaterialResource(Level);
		const auto Proxy = Material->GetRenderProxy(Level);
		ASSERT_TRUE(Proxy);
		ASSERT_EQ(Material->GetMaterialResource(Level), BeforeProxy);
		if (auto* ParentMaterial = Material->GetParent()) EXPECT_NE(Proxy, ParentMaterial->GetRenderProxy(Level));
		EnqueueRenderCommand("CaptureConfiguredProxy", [&](FRHICommandListImmediate&) {
			Proxies[Index] = Proxy;
			ASSERT_TRUE(Proxy->EvaluateUniformExpressions_RenderThread());
				const auto* Installed = Proxy->GetMaterialNoFallback(Level);
				ASSERT_TRUE(Installed);
				Maps[Index] = Installed->GetRenderingThreadShaderMap();
				EXPECT_EQ(Installed->IsTwoSided(), Index != Middle || !bSingleSided);
				EXPECT_EQ(Installed->GetShadingModel(), Map->GetCompilationOutput().StaticProperties.ShadingModel);
				if (bDepthWriteOverride)
					EXPECT_EQ(Installed->GetDepthWritePolicy(), Index == Parent ? EMaterialDepthWritePolicy::Automatic : EMaterialDepthWritePolicy::Disabled);
			const auto& Collections = Maps[Index]->GetUniformExpressionSet().CollectionLayouts;
			ASSERT_EQ(Collections.size(), 1u);
			const auto Default = DMaterialParameterCollection::FindDefaultResource(Collections.front());
			EXPECT_TRUE(Default.Buffer);
			EXPECT_TRUE(Default.ResourceOwner);
		});
		FlushRenderingCommands();
		ASSERT_EQ(Maps[Index], Map);
		auto ExpectedBlend = EMaterialBlendMode::Opaque;
		if (Index != Parent && bMasked) ExpectedBlend = EMaterialBlendMode::Masked;
		if (Index == TextureOverride && bDepthWriteOverride) ExpectedBlend = EMaterialBlendMode::Translucent;
		const FMaterial* Resource = Material->GetMaterialResource(Level);
		ASSERT_TRUE(Resource);
		EXPECT_EQ(Resource->GetBlendMode(), ExpectedBlend);
		EXPECT_EQ(Resource->IsTwoSided(), Index != Middle || !bSingleSided);
			EXPECT_EQ(Resource->IsSky(), Material->GetStaticProperties().bIsSky);
		++Index;
	}
	if (Variant == ECookedInstanceVariant::Inherited) ASSERT_NO_FATAL_FAILURE(Precache(*Leaf, Low));
	EXPECT_EQ(Requests[Parent].GetValue() != Requests[Middle].GetValue(), bMiddleOwnsResource);
	EXPECT_EQ(Requests[Middle].GetValue() != Requests[TextureOverride].GetValue(), bLeafOwnsProgram);
	const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
	while (std::ranges::any_of(Requests, [](const auto& Request) {
		return Request.GetProgress().State == EMaterialPSOPrecacheState::Pending;
	}) && std::chrono::steady_clock::now() < Deadline)
	{
		EnqueueRenderCommand("PumpCookedMaterialPSOs", [&](FRHICommandListImmediate& Commands) {
			Water::FGeometryQualificationFrame Frame(Commands);
			Renderer.BeginFrame_RenderThread(Commands);
		});
		FlushRenderingCommands();
		std::this_thread::yield();
	}
	for (const auto& Request : Requests) ASSERT_TRUE(Request.GetProgress().bRequiredReady) << Request.GetDiagnostic();
	ASSERT_EQ(Maps[Parent] != Maps[Middle], bMiddleOwnsProgram);
	ASSERT_EQ(Maps[Parent]->ShaderMapId != Maps[Middle]->ShaderMapId, bMiddleOwnsProgram);
	ASSERT_EQ(Maps[Middle] != Maps[TextureOverride], bLeafOwnsProgram);
	if (bStaticOverride)
	{
		EnqueueRenderCommand("CompareCookedMeshStages", [&](FRHICommandListImmediate&) {
			using namespace RendererPrivate;
			auto Processor = FPassProcessorManager::CreateMeshPassProcessor(EShadingPath::Deferred, EMeshPipelinePass::Forward);
			const auto Factory = FindMeshVertexFactory(FStaticMeshBatchBinding{}.GetFactoryKey());
			ASSERT_TRUE(Processor && Factory);
			std::array<FMeshPassShaders, 2> Shaders;
			for (const size_t Slot : {Parent, Middle})
			{
				const auto* Material = Proxies[Slot]->GetMaterialNoFallback(Level);
				const auto& Identity = Material->GetRenderingThreadProperties();
				FMeshPassProcessorBatch Batch{Identity, *Factory, MakeMeshPipelineState(Identity, {}),
					EGeometryTopology::TriangleList, {}};
				const auto Prepared = Processor->PrepareShaders(Batch, Maps[Slot], Shaders[Slot]);
				ASSERT_TRUE(Prepared) << Prepared.error();
			}
			auto* ParentVS = Shaders[Parent].MaterialShaders.GetShader(EShaderFrequency::Vertex)->GetOrCreateRHIShader();
			auto* MiddleVS = Shaders[Middle].MaterialShaders.GetShader(EShaderFrequency::Vertex)->GetOrCreateRHIShader();
			auto* ParentPS = Shaders[Parent].MaterialShaders.GetShader(EShaderFrequency::Fragment)->GetOrCreateRHIShader();
			auto* MiddlePS = Shaders[Middle].MaterialShaders.GetShader(EShaderFrequency::Fragment)->GetOrCreateRHIShader();
			ASSERT_TRUE(ParentVS && MiddleVS && ParentPS && MiddlePS);
			EXPECT_EQ(ParentVS->GetHash(), MiddleVS->GetHash());
			EXPECT_EQ(ParentVS, MiddleVS);
			EXPECT_NE(ParentPS->GetHash(), MiddlePS->GetHash());
			EXPECT_NE(ParentPS, MiddlePS);
		});
		FlushRenderingCommands();
	}
	if (bSingleSided)
	{
		EXPECT_EQ(Maps[TextureOverride]->ShaderMapId, Maps[Parent]->ShaderMapId);
		EXPECT_EQ(Maps[TextureOverride], Maps[Parent]);
	}
	const auto DrawPair = [&](FScene& TargetScene, size_t Left, size_t Right, ETestTriangleLayout Layout, FByteBuffer& Pixels, ERenderMode Mode = ERenderMode::Unlit) {
		EnqueueRenderCommand("CookedMaterialPair", [&](FRHICommandListImmediate& Commands) {
			auto Primitive = std::make_unique<FProceduralProxy>();
			Primitive->Geometry = FProceduralGeometry::Create(Commands, 1, false, Layout);
			Primitive->Materials = {Proxies[Left], Proxies[Right]};
			ASSERT_TRUE(Primitive->PublishGeometry());
			ASSERT_TRUE(FSceneInterfaceTestAccess::ReplacePrimitiveProxy(TargetScene, FPrimitiveComponentId(1), std::move(Primitive), FMatrix(1.0)));
		});
		FlushRenderingCommands();
		FSceneViewInitOptions View;
		View.UnconstrainedViewRect.Width = View.UnconstrainedViewRect.Height = 64;
		View.Settings.Mode.RenderMode = Mode;
		View.Settings.Mode.VisibilityMode = EViewVisibilityMode::FrustumCullingDisabled;
		View.Settings.PostProcess.bEnableFXAA = View.Settings.PostProcess.bEnableBloom = false;
		View.Settings.AmbientOcclusion.bEnabled = false;
		ASSERT_EQ(Water::RenderPreparedGeometryView(Renderer, TargetScene, View, FRHITextureCreateDesc::Create2D(
			"CookedMaterialPair", 64, 64, EPixelFormat::SRGBA8_UNORM)
			.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource | ETextureCreateFlags::SourceCopy), {},
			[&](FRHICommandListImmediate& Cmd, FRHITexture* Target) { Water::ReadWaterPixels(Cmd, Target, Pixels); }), ERenderViewResult::Success);
		ASSERT_EQ(Pixels.size(), 64u * 64u * 4u);
#if PSO_PRECACHING_VALIDATE
		const auto Stats = PSOPrecacheValidation::GetStatistics();
		EXPECT_GT(Stats.Hit, 0u);
		EXPECT_EQ(Stats.Missed, 0u);
		EXPECT_EQ(Stats.TooLate, 0u);
		EXPECT_EQ(Stats.Failed, 0u);
		EXPECT_EQ(Stats.Untracked, 0u);
#endif
	};
	if (Variant == ECookedInstanceVariant::Inherited)
	{
		ASSERT_NE(Maps[TextureOverride], PublishedLowMap);
		FSceneTestOwner PreviewScene;
		PreviewScene->SetMaterialQualityOverride(Low);
		EXPECT_EQ(Scene->GetMaterialQuality(), EMaterialQualityLevel::High);
		EXPECT_EQ(Leaf->GetRenderProxy(Level, PreviewScene->GetMaterialQuality()), LowProxy);
		FByteBuffer MainPixels, PreviewPixels;
		ASSERT_NO_FATAL_FAILURE(DrawPair(*Scene, Parent, TextureOverride, ETestTriangleLayout::SideBySide, MainPixels));
		ASSERT_NO_FATAL_FAILURE(DrawPair(*PreviewScene, Parent, LowQuality, ETestTriangleLayout::SideBySide, PreviewPixels));
		const auto* HighPixel = MainPixels.data() + 4 * (32 * 64 + 46);
		const auto* LowPixel = PreviewPixels.data() + 4 * (32 * 64 + 46);
		// Both sample the leaf's blue texture. Only High adds the green channel.
		EXPECT_LT(std::to_integer<int>(HighPixel[0]), 20);
		EXPECT_GT(std::to_integer<int>(HighPixel[1]), 100);
		EXPECT_GT(std::to_integer<int>(HighPixel[2]), 100);
		EXPECT_LT(std::to_integer<int>(LowPixel[0]), 20);
		EXPECT_LT(std::to_integer<int>(LowPixel[1]), 20);
		EXPECT_GT(std::to_integer<int>(LowPixel[2]), 100);
	}

	if (bDepthWriteOverride)
	{
		for (const auto Foreground : {Parent, Middle})
		{
			SCOPED_TRACE(Foreground == Parent ? "parent writes depth" : "instance disables depth writes");
			FByteBuffer Pixels;
			ASSERT_NO_FATAL_FAILURE(DrawPair(*Scene, Foreground, TextureOverride, ETestTriangleLayout::DepthOverlap, Pixels));
			for (const uint32 X : {24u, 32u, 40u})
			{
				SCOPED_TRACE(X);
				const auto* Pixel = Pixels.data() + 4 * (32 * 64 + X);
				// Left sees only green foreground, right only cyan rear. Depth decides the center.
				const bool bRearVisible = X == 40 || (X == 32 && Foreground == Middle);
				EXPECT_LT(std::to_integer<int>(Pixel[0]), 20);
				EXPECT_GT(std::to_integer<int>(Pixel[1]), 100);
				if (bRearVisible) { EXPECT_GT(std::to_integer<int>(Pixel[2]), 100); }
				else { EXPECT_LT(std::to_integer<int>(Pixel[2]), 20); }
			}
		}
	}
	else if (bSingleSided)
	{
		FDirectionalLightSceneData BackLight;
		// The back light picks out the tangent component of the mapped normal.
		BackLight.Direction = {1, 0, 0.25f};
		BackLight.Intensity = 3.0f;
		BackLight.bCastShadows = false;
		ASSERT_NE(PublishLightForTest<FDirectionalLightSceneProxy>(*Scene, FLightComponentId(1), BackLight), nullptr);
		int VisibleWindings = 0;
		int FrontGreen = 0, BackGreen = 0;
		for (const bool Reverse : {false, true})
		{
			SCOPED_TRACE(Reverse);
			FByteBuffer Pixels;
			ASSERT_NO_FATAL_FAILURE(DrawPair(*Scene, Parent, Middle, Reverse ? ETestTriangleLayout::ReversedWinding : ETestTriangleLayout::SideBySide, Pixels));
			const auto* DoubleSided = Pixels.data() + 4 * (32 * 64 + 18);
			const auto* SingleSided = Pixels.data() + 4 * (32 * 64 + 46);
			ASSERT_GT(std::to_integer<int>(DoubleSided[1]), 100);
			ASSERT_FALSE(std::equal(DoubleSided, DoubleSided + 3, Pixels.data()));
			const bool Front = !std::equal(SingleSided, SingleSided + 3, Pixels.data());
			if (Front)
			{
				EXPECT_TRUE(std::equal(SingleSided, SingleSided + 3, DoubleSided));
				++VisibleWindings;
			}
			ASSERT_NO_FATAL_FAILURE(DrawPair(*Scene, Middle, TextureOverride, Reverse ? ETestTriangleLayout::ReversedWinding : ETestTriangleLayout::SideBySide, Pixels));
			const auto* TwoSidedLeaf = Pixels.data() + 4 * (32 * 64 + 46);
			EXPECT_LT(std::to_integer<int>(TwoSidedLeaf[0]), 20);
			EXPECT_GT(std::to_integer<int>(TwoSidedLeaf[1]), 100);
			EXPECT_GT(std::to_integer<int>(TwoSidedLeaf[2]), 100);
			ASSERT_NO_FATAL_FAILURE(DrawPair(*Scene, Parent, TextureOverride,
				Reverse ? ETestTriangleLayout::ReversedWinding : ETestTriangleLayout::SideBySide, Pixels, ERenderMode::Lit));
			const auto Green = std::to_integer<int>(Pixels[4 * (32 * 64 + 46) + 1]);
			(Front ? FrontGreen : BackGreen) = Green;
		}
		EXPECT_EQ(VisibleWindings, 1);
		EXPECT_GT(BackGreen, FrontGreen + 40);
	}
	else
	{
		for (const auto Right : {Middle, TextureOverride})
		{
			SCOPED_TRACE(Right);
			FByteBuffer Pixels;
			ASSERT_NO_FATAL_FAILURE(DrawPair(*Scene, Right - 1, Right, ETestTriangleLayout::SideBySide, Pixels));
			for (const uint32 X : {18u, 46u})
			{
				const auto* Pixel = Pixels.data() + 4 * (32 * 64 + X);
				const size_t Material = X == 18 ? Right - 1 : Right;
				const bool bLeaf = Material == TextureOverride;
				const bool bGreenOffset = Material == Parent || !bStaticOverride;
				const auto LitChannels = bShared && Material != Parent
					? std::array{bLeaf, bLeaf, !bLeaf}
					: std::array{!bGreenOffset && !bLeaf, bGreenOffset, bLeaf};
				SCOPED_TRACE(X);
				for (size_t Channel = 0; Channel < LitChannels.size(); ++Channel)
				{
					const int Value = std::to_integer<int>(Pixel[Channel]);
					if (LitChannels[Channel]) { EXPECT_GT(Value, 100) << Channel; }
					else { EXPECT_LT(Value, 20) << Channel; }
				}
			}
		}
	}
	EXPECT_FALSE(FModuleManager::Get().IsModuleLoaded("ShaderBuild"));
}

TEST(FMaterialCookGameDrawTests, CookedInstancesSelectShadersAndSamplePerDrawTextures)
{
	VerifyCookedInstanceDraws("Enabled", ECookedInstanceVariant::StaticSwitch);
}

TEST(FMaterialCookGameDrawTests, SharedSourcesOverridePointSamplingAndTextureAddressing)
{
	VerifyCookedInstanceDraws("Shared", ECookedInstanceVariant::StaticSwitch);
}

TEST(FMaterialCookGameDrawTests, DisabledStaticOverrideInheritsBaseMapAndKeepsLeafTexture)
{
	VerifyCookedInstanceDraws("Disabled", ECookedInstanceVariant::Inherited);
}

TEST(FMaterialCookGameDrawTests, ClearingStaticOverrideRestoresBaseMapAndKeepsLeafTexture)
{
	VerifyCookedInstanceDraws("Cooked", ECookedInstanceVariant::Inherited);
}

TEST(FMaterialCookGameDrawTests, TwoSidedChainRestoresRootMapIdentityAndLightsBackFaces)
{
	VerifyCookedInstanceDraws("SingleSided", ECookedInstanceVariant::SingleSided);
}

TEST(FMaterialCookGameDrawTests, EqualMaskedOverrideSharesNearestMaskedPermutation)
{
	VerifyCookedInstanceDraws("Masked", ECookedInstanceVariant::Masked);
}

TEST(FMaterialCookGameDrawTests, DepthWriteOverrideSharesParentMapAndExposesRearGeometry)
{
	VerifyCookedInstanceDraws("NoDepthWrite", ECookedInstanceVariant::NoDepthWrite);
}

TEST(FMaterialCookGameDrawTests, MissingRequiredStageReportsHashOnLeaf)
{
	VerifyCookedInstanceDraws("SingleSided", ECookedInstanceVariant::SingleSided, "MissingStage", "Missing cooked material shader stage ");
}

TEST(FMaterialCookGameDrawTests, CorruptRequiredStageReportsChecksumAndHashOnLeaf)
{
	VerifyCookedInstanceDraws("SingleSided", ECookedInstanceVariant::SingleSided, "CorruptStage", "Shader payload checksum mismatch for ");
}
