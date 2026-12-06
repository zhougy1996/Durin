#include "Asset/Load.h"
#include "AssetRegistry/Scan.h"
#include "Materials/Material.h"
#include "MaterialProxyTestAccess.h"
#include "Materials/MaterialInstance.h"
#include "Materials/MaterialShaderMap.h"
#include "Misc/FileHelper.h"
#include "Misc/MountPathTestSupport.h"
#include "NativeAssetRuntimeTestSupport.h"
#include "NativeDObjectTestSupport.h"
#include "Modules/ModuleTestSupport.h"
#include "Shader/ShaderData.h"
#include "CoreGlobals.h"
#include "DynamicRHI.h"
#include "RendererModule.h"
#include "Threading/TaskRuntime.h"
#include "RenderingThread.h"
#include "RHICommandList.h"
#include "VulkanEngineTestSupport.h"
#include "SceneTestAccess.h"
#include "GeometrySubmissionTestSupport.h"
#include "WaterRenderingTestSupport.h"

enum class ECookedInstanceVariant { Inherited, StaticSwitch, SingleSided, Masked, NoDepthWrite };

static void VerifyCookedInstanceDraws(const char* Snapshot, ECookedInstanceVariant Variant)
{
	using namespace Durin;
	using namespace Durin::Tests;
	const bool bStaticOverride = Variant == ECookedInstanceVariant::StaticSwitch;
	const bool bSingleSided = Variant == ECookedInstanceVariant::SingleSided;
	const bool bMasked = Variant == ECookedInstanceVariant::Masked;
	const bool bDepthWriteOverride = Variant == ECookedInstanceVariant::NoDepthWrite;
	const bool bOwnsProgram = bStaticOverride || bMasked;
	const auto* Directory = std::getenv("DURIN_MATERIAL_GAME_CORPUS_DIR");
	ASSERT_NE(Directory, nullptr) << "Export the MaterialCookTests corpus first.";
	const auto Output = std::filesystem::absolute(Directory) / Snapshot;
	const auto Expected = FFileHelper::LoadFileToString(Output / "expected-maps.txt");
	ASSERT_TRUE(Expected);
	std::istringstream ExpectedMaps(*Expected);
	Testing::InitializeAssetSystemForTests();
	const std::array Mounts{FMountPoint{.VirtualRoot = "/MaterialTests/", .Owner = EMountOwner::Test,
		.Root = Output / "MaterialTests", .bAutoScan = true}};
	Testing::FScopedMountRegistryFixture Registry(Mounts);
	ASSERT_TRUE(Registry.IsValid());
	const auto Shaders = InitializeShaderData(FShaderDataConfiguration::Cooked(Output));
	ASSERT_TRUE(Shaders) << Shaders.error();
	const std::shared_ptr<void> ShaderScope(nullptr, [](void*) { ShutdownShaderData(); });
	const bool OwnScheduler = !IsTaskSchedulerRunning();
	if (OwnScheduler) ASSERT_TRUE(InitializeTaskScheduler(2));
	const std::shared_ptr<void> SchedulerScope(nullptr, [OwnScheduler](void*) { if (OwnScheduler) ShutdownTaskScheduler(); });
	FModuleManager::Get().LoadModule("RenderCore");
	RHIInit(GetVulkanEngineTestInitializationContext());
	ASSERT_NE(GDynamicRHI, nullptr);
	InitRenderingThread();
	FRendererModule Renderer;
	FModuleTestHarness Lifecycle("MaterialCookGameDraw");
	Lifecycle.Start(Renderer);
	Water::FGeometryRendererCleanup Cleanup(Lifecycle);
	Testing::FScopedAssetRuntimeForTests Runtime;
	ASSERT_TRUE(Runtime.RestartCooked(Output));
	ASSERT_TRUE(RefreshAssetRegistry(EAssetRegistryScanMode::FullValidation));
	FSceneTestOwner Scene;
	std::array<FMaterialRenderData, 3> Materials;
	constexpr size_t Parent = 0, Middle = 1, TextureOverride = 2;
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/MaterialTests/TextureInstance", Path));
	auto* Leaf = LoadObject<DMaterialInstanceConstant>(Testing::MakePackageLeafAssetObjectPathForTests(Path));
	ASSERT_TRUE(Leaf);
	auto* Static = Leaf->GetParent();
	ASSERT_TRUE(Static);
	auto* Base = Static->GetParent();
	ASSERT_TRUE(Base);
	const auto CheckInheritedResourceCounts = [&] {
		if (!bOwnsProgram) EXPECT_EQ(FMaterialProxyTestAccess::LocalResourceCount(*Static), 0u);
		if (!bDepthWriteOverride) EXPECT_EQ(FMaterialProxyTestAccess::LocalResourceCount(*Leaf), 0u);
	};
	CheckInheritedResourceCounts();
	ASSERT_EQ(Leaf->GetMaterialResource() != Static->GetMaterialResource(), bDepthWriteOverride);
	ASSERT_EQ(Static->GetMaterialResource() != Base->GetMaterialResource(), bOwnsProgram);
	// Low quality has no prepared resource yet. Its proxy must survive the owner's later publication.
	constexpr auto Level = ERHIFeatureLevel::ES3_1;
	constexpr auto Low = EMaterialQualityLevel::Low;
	DMaterialInterface* Inheritor = bDepthWriteOverride ? Static : Leaf;
	auto* ShaderOwner = bOwnsProgram ? Static : Base;
	ASSERT_FALSE(Inheritor->GetMaterialResource(Level, Low));
	const auto LowProxy = Inheritor->GetRenderProxy(Level, Low);
	ASSERT_TRUE(LowProxy);
	ASSERT_FALSE(Inheritor->GetMaterialResource(Level, Low));
	ASSERT_EQ(FMaterialProxyTestAccess::LocalResourceCount(*Inheritor), 0u);
	Inheritor->CacheResourceShadersForRendering(Level, Low, EMaterialShaderPrecompileMode::Synchronous);
	const auto SharedLowMap = ShaderOwner->GetGameThreadShaderMap(Level, Low);
	ASSERT_TRUE(SharedLowMap);
	ASSERT_EQ(Inheritor->GetMaterialResource(Level, Low), ShaderOwner->GetMaterialResource(Level, Low));
	ASSERT_EQ(LowProxy, Inheritor->GetRenderProxy(Level, Low));
	ASSERT_NE(LowProxy, ShaderOwner->GetRenderProxy(Level, Low));
	ASSERT_EQ(FMaterialProxyTestAccess::LocalResourceCount(*Inheritor), 0u);
	std::shared_ptr<const FMaterialShaderMap> PublishedLowMap;
	EnqueueRenderCommand("CaptureInheritedLowMap", [&](FRHICommandListImmediate&) {
		PublishedLowMap = LowProxy->GetMaterialWithFallback().ShaderMap;
	});
	FlushRenderingCommands();
	ASSERT_EQ(PublishedLowMap, SharedLowMap);
	size_t Index = 0;
	for (auto* Material : std::array<DMaterialInterface*, 3>{Base, Static, Leaf})
	{
		const auto Map = Material->GetGameThreadShaderMap(ERHIFeatureLevel::ES3_1);
		ASSERT_TRUE(Map) << FormatMaterialProgramDiagnostics(Material->GetMaterialCompileDiagnostics(ERHIFeatureLevel::ES3_1));
		EXPECT_FALSE(Map->HasAuthoredTranslation());
		std::string Id, CodeHash;
		ASSERT_TRUE(bool(ExpectedMaps >> Id >> CodeHash));
		EXPECT_EQ(Map->ShaderMapId.ToString(), Id);
		auto& Types = FShaderType::GetTypeList();
		auto Shader = std::ranges::find_if(Types, [](auto* Type) { return Type->GetName() == "FSurfaceFragmentShader"; });
		ASSERT_NE(Shader, Types.end());
		auto Slot = Map->FindShaderIndex(**Shader, nullptr, 0);
		ASSERT_TRUE(Slot);
		EXPECT_EQ(Map->CompiledShaders[*Slot].CodeHash.ToString(), CodeHash);
		if (Index != Parent)
		{
			DTexture* Texture{};
			ASSERT_TRUE(Material->GetTextureParameterValue("TintTexture", Texture));
			ASSERT_TRUE(Texture);
			EXPECT_EQ(Texture->GetObjectPath(), Index == Middle ? "/MaterialTests/Red.Red" : "/MaterialTests/Blue.Blue");
			ASSERT_TRUE(Texture->FinishCachePlatformData());
			FlushRenderingCommands();
		}
		const auto BeforeProxy = FMaterialProxyTestAccess::LocalResourceCount(*Material);
		const auto Proxy = Material->GetRenderProxy(Level);
		ASSERT_TRUE(Proxy);
		ASSERT_EQ(FMaterialProxyTestAccess::LocalResourceCount(*Material), BeforeProxy);
		if (auto* ParentMaterial = Material->GetParent()) EXPECT_NE(Proxy, ParentMaterial->GetRenderProxy(Level));
		EnqueueRenderCommand("CaptureConfiguredProxy", [&](FRHICommandListImmediate&) {
			Materials[Index] = Proxy->GetMaterialWithFallback();
		});
		FlushRenderingCommands();
		ASSERT_FALSE(Materials[Index].IsError());
		ASSERT_EQ(Materials[Index].ShaderMap, Map);
		EXPECT_EQ(Materials[Index].PlanningPassIdentity.bTwoSided, Index != Middle || !bSingleSided);
		auto ExpectedBlend = EMaterialBlendMode::Opaque;
		if (Index != Parent && bMasked) ExpectedBlend = EMaterialBlendMode::Masked;
		if (Index == TextureOverride && bDepthWriteOverride) ExpectedBlend = EMaterialBlendMode::Translucent;
		EXPECT_EQ(Material->GetMaterialResourceProperties(ERHIFeatureLevel::ES3_1).BlendMode, ExpectedBlend);
		if (bDepthWriteOverride)
		{
			EXPECT_EQ(Materials[Index].PlanningPassIdentity.DepthWritePolicy,
				Index == Parent ? EMaterialDepthWritePolicy::Automatic : EMaterialDepthWritePolicy::Disabled);
		}
		++Index;
	}
	ASSERT_EQ(Materials[Parent].ShaderMap != Materials[Middle].ShaderMap, bOwnsProgram);
	ASSERT_EQ(Materials[Parent].ShaderMap->ShaderMapId != Materials[Middle].ShaderMap->ShaderMapId, bOwnsProgram);
	ASSERT_EQ(Materials[Middle].ShaderMap != Materials[TextureOverride].ShaderMap, bDepthWriteOverride);
	const auto DrawPair = [&](size_t Left, size_t Right, ETestTriangleLayout Layout, FByteBuffer& Pixels) {
		EnqueueRenderCommand("CookedMaterialPair", [&](FRHICommandListImmediate& Commands) {
			auto Primitive = std::make_unique<FProceduralProxy>();
			Primitive->Geometry = FProceduralGeometry::Create(Commands, 1, false, Layout);
			Primitive->Materials = {Materials[Left], Materials[Right]};
			ASSERT_TRUE(Primitive->PublishGeometry());
			ASSERT_TRUE(FSceneInterfaceTestAccess::ReplacePrimitiveProxy(*Scene, FPrimitiveComponentId(1), std::move(Primitive), FMatrix(1.0)));
		});
		FlushRenderingCommands();
		FSceneViewInitOptions View;
		View.UnconstrainedViewRect.Width = View.UnconstrainedViewRect.Height = 64;
		View.Settings.Mode.RenderMode = ERenderMode::Unlit;
		View.Settings.Mode.VisibilityMode = EViewVisibilityMode::FrustumCullingDisabled;
		View.Settings.PostProcess.bEnableFXAA = View.Settings.PostProcess.bEnableBloom = false;
		View.Settings.AmbientOcclusion.bEnabled = false;
		ASSERT_EQ(Water::RenderPreparedGeometryView(Renderer, *Scene, View, FRHITextureCreateDesc::Create2D(
			"CookedMaterialPair", 64, 64, EPixelFormat::SRGBA8_UNORM)
			.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource | ETextureCreateFlags::SourceCopy), {},
			[&](FRHICommandListImmediate& Cmd, FRHITexture* Target) { Water::ReadWaterPixels(Cmd, Target, Pixels); }), ERenderViewResult::Success);
		ASSERT_EQ(Pixels.size(), 64u * 64u * 4u);
	};
	if (bDepthWriteOverride)
	{
		for (const auto Foreground : {Parent, Middle})
		{
			SCOPED_TRACE(Foreground == Parent ? "parent writes depth" : "instance disables depth writes");
			FByteBuffer Pixels;
			ASSERT_NO_FATAL_FAILURE(DrawPair(Foreground, TextureOverride, ETestTriangleLayout::DepthOverlap, Pixels));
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
		int VisibleWindings = 0;
		for (const bool Reverse : {false, true})
		{
			SCOPED_TRACE(Reverse);
			FByteBuffer Pixels;
			ASSERT_NO_FATAL_FAILURE(DrawPair(Parent, Middle, Reverse ? ETestTriangleLayout::ReversedWinding : ETestTriangleLayout::SideBySide, Pixels));
			const auto* DoubleSided = Pixels.data() + 4 * (32 * 64 + 18);
			const auto* SingleSided = Pixels.data() + 4 * (32 * 64 + 46);
			ASSERT_GT(std::to_integer<int>(DoubleSided[1]), 100);
			ASSERT_FALSE(std::equal(DoubleSided, DoubleSided + 3, Pixels.data()));
			if (!std::equal(SingleSided, SingleSided + 3, Pixels.data()))
			{
				EXPECT_TRUE(std::equal(SingleSided, SingleSided + 3, DoubleSided));
				++VisibleWindings;
			}
			ASSERT_NO_FATAL_FAILURE(DrawPair(Middle, TextureOverride, Reverse ? ETestTriangleLayout::ReversedWinding : ETestTriangleLayout::SideBySide, Pixels));
			const auto* TwoSidedLeaf = Pixels.data() + 4 * (32 * 64 + 46);
			EXPECT_LT(std::to_integer<int>(TwoSidedLeaf[0]), 20);
			EXPECT_GT(std::to_integer<int>(TwoSidedLeaf[1]), 100);
			EXPECT_GT(std::to_integer<int>(TwoSidedLeaf[2]), 100);
		}
		EXPECT_EQ(VisibleWindings, 1);
	}
	else
	{
		for (const auto Right : {Middle, TextureOverride})
		{
			SCOPED_TRACE(Right);
			FByteBuffer Pixels;
			ASSERT_NO_FATAL_FAILURE(DrawPair(Right - 1, Right, ETestTriangleLayout::SideBySide, Pixels));
			for (const uint32 X : {18u, 46u})
			{
				const auto* Pixel = Pixels.data() + 4 * (32 * 64 + X);
				const size_t Material = X == 18 ? Right - 1 : Right;
				const bool bLeaf = Material == TextureOverride;
				const bool bGreenOffset = Material == Parent || !bStaticOverride;
				const std::array LitChannels{!bGreenOffset && !bLeaf, bGreenOffset, bLeaf};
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
	CheckInheritedResourceCounts();
	EXPECT_FALSE(FModuleManager::Get().IsModuleLoaded("ShaderBuild"));
}

TEST(FMaterialCookGameDrawTests, CookedInstancesSelectShadersAndSamplePerDrawTextures)
{
	VerifyCookedInstanceDraws("Enabled", ECookedInstanceVariant::StaticSwitch);
}

TEST(FMaterialCookGameDrawTests, DisabledStaticOverrideInheritsBaseMapAndKeepsLeafTexture)
{
	VerifyCookedInstanceDraws("Disabled", ECookedInstanceVariant::Inherited);
}

TEST(FMaterialCookGameDrawTests, ClearingStaticOverrideRestoresBaseMapAndKeepsLeafTexture)
{
	VerifyCookedInstanceDraws("Cooked", ECookedInstanceVariant::Inherited);
}

TEST(FMaterialCookGameDrawTests, SingleSidedInstanceSharesMapAndCullsOnlyItsBackFace)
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
