#include "Actors/CameraActor.h"
#include "Actors/PostProcessVolume.h"
#include "Components/CameraComponent.h"
#include "Engine/Level.h"
#include "Engine/World.h"
#include "Engine/WorldSubsystem.h"
#include "VolumeTrackTestSupport.h"
#include "EngineTestEnvironment.h"
#include "RenderingTest.h"
#include "Asset/Load.h"
#if DURIN_WITH_EDITOR
#include "Asset/Cook.h"
#include "Misc/TargetIdentity.h"
#endif
#include "Texture/Texture2D.h"
#include "AssetRegistry/Scan.h"
#include "Materials/Material.h"
#include "Materials/MaterialParameterCollection.h"
#include "Materials/MaterialInstance.h"
#include "Materials/MaterialShaderMap.h"
#include "Materials/MaterialRenderProxy.h"
#include "Misc/FileHelper.h"
#include "Yaml/Yaml.h"
#include "Misc/MountPathTestSupport.h"
#include "NativeAssetRuntimeTestSupport.h"
#include "NativeDObjectTestSupport.h"
#include "MaterialCookedShaderTestSupport.h"
#include "MaterialDrawBindings.h"
#include "RendererModule.h"
#include "RenderingThread.h"
#include "RHICommandList.h"
#include "InspectionMaterialTestSupport.h"
#include "BufferVisualizationData.h"

enum class ECookedInstanceVariant { Inherited, StaticSwitch, SingleSided, Masked, NoDepthWrite };

// Each case opens its own cooked library. All cases share one device.
class FMaterialCookGameDrawTests : public Durin::Testing::FRenderingTest
{
protected:
	Durin::Testing::FCookedMaterialShaderScope ShaderScope;

	static void SetUpTestSuite()
	{
		Durin::FModuleManager::Get().LoadModuleChecked("Engine");
		FRenderingTest::SetUpTestSuite();
	}

	void TearDown() override { Rendering->ReleaseRenderer(); }

	void VerifyCookedInstances(const char* Snapshot, ECookedInstanceVariant Variant, const char* FaultLibrary = nullptr);
};

void FMaterialCookGameDrawTests::VerifyCookedInstances(const char* Snapshot, ECookedInstanceVariant Variant,
	const char* FaultLibrary)
{
	using namespace Durin;
	using namespace Durin::Tests;
	const bool bSingleSided = Variant == ECookedInstanceVariant::SingleSided;
	const bool bMasked = Variant == ECookedInstanceVariant::Masked;
	const bool bDepthWriteOverride = Variant == ECookedInstanceVariant::NoDepthWrite;
	const auto* Directory = std::getenv("DURIN_MATERIAL_GAME_CORPUS_DIR");
	ASSERT_NE(Directory, nullptr) << "Export the MaterialCookTests corpus first.";
	const auto Output = std::filesystem::absolute(Directory) / Snapshot;
	Testing::InitializeAssetSystemForTests();
	std::vector Mounts{FMountPoint{.VirtualRoot = "/MaterialTests/", .Owner = EMountOwner::Test,
		.Root = Output / "Content/MaterialTests", .bAutoScan = true}};
	const bool bBootDefault = std::string_view(Snapshot) == "Cooked";
	if (bBootDefault) Mounts.push_back({.VirtualRoot = "/Engine/", .Owner = EMountOwner::Engine,
		.Root = Output / "Content/Engine", .bAutoScan = true});
	Testing::FScopedMountRegistryFixture Registry(Mounts);
	ASSERT_TRUE(Registry.IsValid());
	const auto Shaders = ShaderScope.Start(FaultLibrary ? Output.parent_path() / FaultLibrary : Output / "Content");
	ASSERT_TRUE(Shaders) << Shaders.error();
	auto& Renderer = Rendering->GetRenderer();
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
		EXPECT_FALSE(Effect->GetStaticProperties().bIsBlendable);
		FPackagePath MapPath;
		ASSERT_TRUE(FPackagePath::TryCreate("/MaterialTests/Volumes", MapPath));
		TStrongObjectPtr<DWorld> Map(LoadObject<DWorld>(Testing::MakePackageLeafAssetObjectPathForTests(MapPath)));
		ASSERT_TRUE(Map && Map->InitWorld({.Renderer = &Renderer}));
		ASSERT_TRUE(Map->GetRenderScene());
		ASSERT_NO_FATAL_FAILURE(Inspection::VerifyProject(Renderer, *Map->GetRenderScene()));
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
		ASSERT_NO_FATAL_FAILURE(VerifyVolumeTrack(Renderer, *Map, Settings));
		Map->CleanupWorld();
		ShaderScope.CheckRuntimeModules();
	}
	constexpr size_t Parent = 0, Middle = 1, TextureOverride = 2;
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/MaterialTests/TextureInstance", Path));
	auto* Leaf = LoadObject<DMaterialInstanceConstant>(Testing::MakePackageLeafAssetObjectPathForTests(Path));
	ASSERT_TRUE(Leaf);
	auto* Static = Leaf->GetParent();
	ASSERT_TRUE(Static);
	auto* Base = Static->GetParent();
	ASSERT_TRUE(Base);
	Testing::FRenderTestEngine Host(Renderer, EWorldType::Game);
	Testing::FEngineTestEnvironment HostScope(&Host);
	constexpr auto Level = ERHIFeatureLevel::ES3_1;
	if (FaultLibrary)
	{
		Leaf->CacheResourceShadersForRendering(Level, EMaterialQualityLevel::High, EMaterialShaderPrecompileMode::Synchronous);
		if (std::string_view(FaultLibrary) == "CorruptStage")
		{
			Base->CacheResourceShadersForRendering(Level, EMaterialQualityLevel::High, EMaterialShaderPrecompileMode::Synchronous);
			const auto Map = Base->GetGameThreadShaderMap(Level);
			ASSERT_TRUE(Map);
			const auto Selected = Testing::SelectDrawShader(*Map, {"FSurfaceFragmentShader", 0, "LocalVertexFactory"});
			ASSERT_TRUE(Selected);
#if DURIN_WITH_EDITOR
			FCookContext Transfer(GetHostCookPlatform(), ECookTargetProfile::Game);
			const auto Copied = Transfer.AddPackage(Base->GetPackage());
			EXPECT_FALSE(Copied);
			EXPECT_EQ(Transfer.GetPendingPackageCount(), 0u);
			EXPECT_FALSE(FormatCookPlanError(Copied.Error).empty());
#endif
			EnqueueRenderCommand("ResolveCorruptStage", [&](FRHICommandListImmediate&) {
				EXPECT_EQ(Selected.GetShader(EShaderFrequency::Fragment)->GetOrCreateRHIShader(false), nullptr);
			});
			FlushRenderingCommands();
			return;
		}
		EXPECT_FALSE(Leaf->GetGameThreadShaderMap(Level));
		ShaderScope.CheckRuntimeModules();
		const auto Rejection = Leaf->GetMaterialResourceStatus(Level);
		EXPECT_EQ(Rejection.State, EMaterialResourceState::Failed);
		EXPECT_EQ(Rejection.Failure, EMaterialResourceFailure::InvalidPayload);
		ASSERT_FALSE(Leaf->GetMaterialResourceDiagnostics(Level).empty());

		// Restore the complete library and retry on the same assets.
		FlushRenderingCommands();
		ShutdownShaderData();
		const auto Restored = ShaderScope.Start(Output / "Content");
		ASSERT_TRUE(Restored) << Restored.error();
		for (auto* Material : std::array<DMaterialInterface*, 3>{Base, Static, Leaf})
			Material->CacheResourceShadersForRendering(Level, EMaterialQualityLevel::High);
		EXPECT_TRUE(Leaf->GetMaterialResourceDiagnostics(Level).empty());
		EXPECT_EQ(Leaf->GetMaterialResourceStatus(Level).Failure, EMaterialResourceFailure::None);
	}

	if (Variant == ECookedInstanceVariant::Inherited)
	{
		Leaf->CacheResourceShadersForRendering(Level, EMaterialQualityLevel::Low, EMaterialShaderPrecompileMode::Synchronous);
		ASSERT_TRUE(Leaf->GetMaterialResourceStatus(Level, EMaterialQualityLevel::Low).IsReady());
	}

	if (bDepthWriteOverride)
	{
		EXPECT_EQ(Static->GetMaterialResource(Level), Base->GetMaterialResource(Level));
		EXPECT_NE(Leaf->GetMaterialResource(Level), Base->GetMaterialResource(Level));
	}
	size_t Index = 0;
	for (auto* Material : std::array<DMaterialInterface*, 3>{Base, Static, Leaf})
	{
		ASSERT_TRUE(Material->GetMaterialResourceStatus(Level).IsReady())
			<< FormatMaterialProgramDiagnostics(Material->GetMaterialResourceDiagnostics(Level));
		const auto Program = Material->GetGameThreadShaderMap(Level);
		ASSERT_TRUE(Program);
		EXPECT_TRUE(Program->FindParameterInput(EMaterialParameterType::Scalar, {.Name = "HalfRoughness"}));
		EXPECT_FALSE(Testing::SelectDrawShader(*Program, {"FHitProxyFragmentShader", 0, "LocalVertexFactory"}));
		const auto& Properties = Material->GetStaticProperties();
		if (Index != Parent)
		{
			DTexture* Texture{};
			ASSERT_TRUE(Material->GetTextureParameterValue("HalfRoughness", Texture));
			ASSERT_TRUE(Texture);
			const auto* VariantTexture = Cast<DTexture2D>(Texture);
			ASSERT_TRUE(VariantTexture);
			EXPECT_EQ(VariantTexture->Filter, ETextureFilter::Nearest);
			EXPECT_EQ(VariantTexture->AddressX, Index == Middle ? ETextureAddress::Wrap : ETextureAddress::Clamp);
		}
		auto ExpectedBlend = EMaterialBlendMode::Opaque;
		if (Index != Parent && bMasked) ExpectedBlend = EMaterialBlendMode::Masked;
		if (Index == TextureOverride && bDepthWriteOverride) ExpectedBlend = EMaterialBlendMode::Translucent;
		EXPECT_EQ(Properties.BlendMode, ExpectedBlend);
		EXPECT_EQ(Properties.bTwoSided, Index != Middle || !bSingleSided);
		if (bDepthWriteOverride)
			EXPECT_EQ(Properties.DepthWritePolicy, Index == Parent ? EMaterialDepthWritePolicy::Automatic : EMaterialDepthWritePolicy::Disabled);
		++Index;
	}
	if (bBootDefault)
	{
		FPackagePath DefaultsPath;
		ASSERT_TRUE(FPackagePath::TryCreate("/MaterialTests/Defaults", DefaultsPath));
		auto* Defaults = LoadObject<DMaterialParameterCollection>(Testing::MakePackageLeafAssetObjectPathForTests(DefaultsPath));
		ASSERT_TRUE(Defaults);

		FWorldSubsystemRegistration Registration(FSubsystemDescriptor{.Type = DMaterialParameterCollectionSubsystem::StaticClass()});
		TStrongObjectPtr<DWorld> World(NewObject<DWorld>());
		ASSERT_TRUE(World->InitWorld({.Host = &Host, .Renderer = &Renderer, .FeatureLevel = Level}));
		const auto VerifyUpdate = [&] {
			auto* State = World->GetSubsystem<DMaterialParameterCollectionSubsystem>();
			ASSERT_TRUE(State);
			const FVector4 Override(-.8, 0, .6, 0);
			const FVector4 ExpectedDefault(0.8, 0, 0.6, 0);
			FVector4 Value;
			ASSERT_TRUE(State->GetValue(*Defaults, "DefaultNormal", Value));
			EXPECT_EQ(Value, ExpectedDefault);
			ASSERT_TRUE(State->SetValue(*Defaults, "DefaultNormal", Override));
			World->SendAllEndOfFrameUpdates();
			ASSERT_TRUE(State->GetValue(*Defaults, "DefaultNormal", Value));
			EXPECT_EQ(Value, Override);
			ASSERT_TRUE(State->ClearValue(*Defaults, "DefaultNormal"));
			World->SendAllEndOfFrameUpdates();
			ASSERT_TRUE(State->GetValue(*Defaults, "DefaultNormal", Value));
			EXPECT_EQ(Value, ExpectedDefault);
		};
		VerifyUpdate();
		World->CleanupWorld();
	}
	if (Variant == ECookedInstanceVariant::Inherited)
	{
		TStrongObjectPtr<DMaterialInstanceDynamic> Dynamic(DMaterialInstanceDynamic::Create(Leaf));
		ASSERT_TRUE(Dynamic);
		const FMaterialParameterInfo Half{.Name = "HalfRoughness"};
		const FMaterialParameterInfo Tint{.Name = "HalfRoughness"};
		DTexture* BaseTexture{};
		DTexture* LeafTexture{};
		ASSERT_TRUE(Base->GetTextureParameterValue(Tint.Name, BaseTexture));
		ASSERT_TRUE(Leaf->GetTextureParameterValue(Tint.Name, LeafTexture));
		ASSERT_TRUE(BaseTexture && LeafTexture && BaseTexture != LeafTexture);
		for (auto Quality : {EMaterialQualityLevel::Low, EMaterialQualityLevel::High})
		{
			const auto Program = Leaf->GetGameThreadShaderMap(Level, Quality);
			ASSERT_TRUE(Program);
			ASSERT_TRUE(Program->FindParameterInput(EMaterialParameterType::Scalar, Half));
			ASSERT_TRUE(Program->FindParameterInput(EMaterialParameterType::Texture, Tint));
			float Value{};
			DTexture* Texture{};
			ASSERT_TRUE(Dynamic->SetScalarParameterValue(Half.Name, .375f));
			ASSERT_TRUE(Dynamic->SetTextureParameterValue(Tint.Name, BaseTexture));
			ASSERT_TRUE(Dynamic->GetScalarParameterValue(Half.Name, Value));
			EXPECT_FLOAT_EQ(Value, .375f);
			ASSERT_TRUE(Dynamic->GetTextureParameterValue(Tint.Name, Texture));
			EXPECT_EQ(Texture, BaseTexture);
			ASSERT_TRUE(Dynamic->ClearParameterValueByInfo(EMaterialParameterType::Scalar, Half));
			EXPECT_TRUE(Dynamic->HasLocalParameterValueByInfo(EMaterialParameterType::Texture, Tint));
			ASSERT_TRUE(Dynamic->ClearParameterValueByInfo(EMaterialParameterType::Texture, Tint));
			ASSERT_TRUE(Dynamic->GetScalarParameterValue(Half.Name, Value));
			EXPECT_FLOAT_EQ(Value, .25f);
			ASSERT_TRUE(Dynamic->GetTextureParameterValue(Tint.Name, Texture));
			EXPECT_EQ(Texture, LeafTexture);
		}
		const FMaterialParameterInfo Gain{.Name = "LowGain"};
		ASSERT_TRUE(Leaf->SetScalarParameterValue(Gain.Name, .5f));
		EXPECT_FALSE(Leaf->IsParameterValueOrphanByInfo(EMaterialParameterType::Scalar, Gain));
		EXPECT_FALSE(Leaf->SetParameterValueByInfo(Gain, FMaterialParameterValue::MakeVector4({1, 1, 1, 1})));
		auto Indexed = Gain;
		Indexed.Index = 0;
		EXPECT_FALSE(Leaf->SetParameterValueByInfo(Indexed, FMaterialParameterValue::MakeScalar(1.f)));
		FMaterialParameterValue Local;
		ASSERT_TRUE(Leaf->GetLocalParameterValueByInfo(EMaterialParameterType::Scalar, Gain, Local));
		EXPECT_EQ(Local.GetScalar(), .5f);
		ASSERT_TRUE(Dynamic->CopyInterpParameters(*Leaf));
		ASSERT_TRUE(Leaf->ClearParameterValueByInfo(EMaterialParameterType::Scalar, Gain));
		ASSERT_TRUE(Dynamic->GetLocalParameterValueByInfo(EMaterialParameterType::Scalar, Gain, Local));
		EXPECT_EQ(Local.GetScalar(), .5f);
		ASSERT_TRUE(Dynamic->SetScalarParameterValue(Gain.Name, 0.f));
		EXPECT_FALSE(Dynamic->IsParameterValueOrphanByInfo(EMaterialParameterType::Scalar, Gain));
		const auto* Proxy = Dynamic->GetRenderBinding(Level, EMaterialQualityLevel::High);
		ASSERT_TRUE(Proxy);
		const auto CheckRoughness = [&](float Value, bool Expected) {
			ASSERT_TRUE(Dynamic->SetScalarParameterValue("HalfRoughness", Value));
			EnqueueRenderCommand("EvaluateCookedRoughness", [Proxy, Expected](FRHICommandListImmediate&) {
				EXPECT_EQ(Proxy->EvaluateUniformExpressions_RenderThread(), Expected);
			});
			FlushRenderingCommands();
		};
		// The cooked graph adds HalfRoughness to itself. A finite input can still overflow.
		CheckRoughness(0.f, true);
		CheckRoughness(std::numeric_limits<float>::max(), false);
		CheckRoughness(.25f, true);
		ASSERT_TRUE(Dynamic->ClearParameterValueByInfo(EMaterialParameterType::Scalar, Gain));
	}
}

TEST_F(FMaterialCookGameDrawTests, NestedFunctionMaterialLoadsWithoutAuthoredDependencies)
{
	using namespace Durin;
	const auto* Directory = std::getenv("DURIN_MATERIAL_GAME_CORPUS_DIR");
	ASSERT_NE(Directory, nullptr);
	const auto Root = std::filesystem::absolute(Directory) / "Nested";
	Testing::InitializeAssetSystemForTests();
	const std::array Mounts{FMountPoint{.VirtualRoot = "/NestedSurface/", .Owner = EMountOwner::Test,
		.Root = Root / "Content/NestedSurface", .bAutoScan = true}};
	Testing::FScopedMountRegistryFixture Registry(Mounts);
	ASSERT_TRUE(Registry.IsValid());
	const auto Shaders = ShaderScope.Start(Root / "Content");
	ASSERT_TRUE(Shaders) << Shaders.error();
	Testing::FScopedAssetRuntimeForTests Runtime;
	ASSERT_TRUE(Runtime.RestartCooked(Root));
	ASSERT_TRUE(RefreshAssetRegistry(EAssetRegistryScanMode::FullValidation));
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/NestedSurface/M_Surface", Path));
	auto* Material = LoadObject<DMaterial>(Testing::MakePackageLeafAssetObjectPathForTests(Path));
	ASSERT_TRUE(Material);
	for (auto Quality : {EMaterialQualityLevel::Low, EMaterialQualityLevel::High})
	{
		Material->CacheResourceShadersForRendering(ERHIFeatureLevel::ES3_1, Quality);
		ASSERT_TRUE(Material->GetMaterialResourceStatus(ERHIFeatureLevel::ES3_1, Quality).IsReady())
			<< FormatMaterialProgramDiagnostics(Material->GetMaterialResourceDiagnostics(ERHIFeatureLevel::ES3_1, Quality));
		ASSERT_TRUE(Material->GetGameThreadShaderMap(ERHIFeatureLevel::ES3_1, Quality));
	}
#if DURIN_WITH_EDITOR
	FCookContext Transfer(GetHostCookPlatform(), ECookTargetProfile::Game);
	const auto Copied = Transfer.AddPackage(Material->GetPackage());
	ASSERT_TRUE(Copied) << FormatCookPlanError(Copied.Error);
	EXPECT_EQ(Transfer.GetPendingPackageCount(), 1u);
#endif
}

TEST_F(FMaterialCookGameDrawTests, CookedInstancesResolveTextures)
{
	VerifyCookedInstances("Enabled", ECookedInstanceVariant::StaticSwitch);
}

TEST_F(FMaterialCookGameDrawTests, SharedSourcesOverridePointSamplingAndTextureAddressing)
{
	VerifyCookedInstances("Shared", ECookedInstanceVariant::StaticSwitch);
}

TEST_F(FMaterialCookGameDrawTests, DisabledStaticOverrideKeepsLeafTexture)
{
	VerifyCookedInstances("Disabled", ECookedInstanceVariant::Inherited);
}

TEST_F(FMaterialCookGameDrawTests, ClearingStaticOverrideKeepsLeafTexture)
{
	VerifyCookedInstances("Cooked", ECookedInstanceVariant::Inherited);
}

TEST_F(FMaterialCookGameDrawTests, LeafRestoresTwoSidedRendering)
{
	VerifyCookedInstances("SingleSided", ECookedInstanceVariant::SingleSided);
}

TEST_F(FMaterialCookGameDrawTests, MaskedOverrideAppliesToBothInstances)
{
	VerifyCookedInstances("Masked", ECookedInstanceVariant::Masked);
}

TEST_F(FMaterialCookGameDrawTests, LeafInheritsDisabledDepthWrites)
{
	VerifyCookedInstances("NoDepthWrite", ECookedInstanceVariant::NoDepthWrite);
}

TEST_F(FMaterialCookGameDrawTests, MissingRequiredStageRejectsLeafUntilLibraryIsRestored)
{
	VerifyCookedInstances("SingleSided", ECookedInstanceVariant::SingleSided, "MissingStage");
}

TEST_F(FMaterialCookGameDrawTests, CorruptStageFailsOnDemand)
{
	VerifyCookedInstances("SingleSided", ECookedInstanceVariant::SingleSided, "CorruptStage");
}
