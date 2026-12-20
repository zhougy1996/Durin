#include "NativeDerivedDataCacheEnvironment.h"
#include "NativeTestEnvironments.h"
#include "NativeTaskEnvironment.h"
#include "NativeAssetRuntimeTestSupport.h"
#include "AssetRegistry/Catalog.h"
#include "AssetRegistry/Scan.h"
#include "NativeDObjectTestSupport.h"
#include "NativeTestSupport.h"
#include "MaterialShaderInventoryTestSupport.h"
#include "Asset/AssetCompilingManager.h"
#include "Asset/Load.h"
#include "Materials/Material.h"
#include "Materials/MaterialRenderProxy.h"
#include "Client/ViewportClient.h"
#include "Materials/MaterialCompileTypes.h"
#include "Materials/MaterialCompileLifecycle.h"
#include "Materials/MaterialProgramCompiler.h"
#include "Materials/MaterialShaderMap.h"
#include "Materials/MaterialTranslation.h"
#include "BuildServiceBackendPrivate.h"
#include "Misc/MountPathTestSupport.h"
#include "Misc/Paths.h"
#include "Misc/RuntimePaths.h"
#include "Misc/FileHelper.h"
#include "Modules/ModuleManager.h"
#include "Shader/ShaderCompilerCore.h"
#include "Shader/IShaderBuildModule.h"

namespace Durin::Testing
{
	static TTestEnvironments<FDerivedDataCacheEnvironment, FTaskEnvironment> Environments;
}

TEST(FMaterialShaderReloadTests, WaterLightingOnlyRequestsWaterZoneSurface)
{
#if DURIN_MATERIAL_WATER_TESTS
	using namespace Durin;
	const std::filesystem::path Engine = FPaths::EngineDir();
	const auto Scratch = Testing::GetTestWorkDirectory() / "Engine";
	const auto Shaders = Scratch / "Shaders/Slang";
	std::filesystem::create_directories(Shaders);
	std::filesystem::copy(Engine / "Shaders/Slang", Shaders, std::filesystem::copy_options::recursive
		| std::filesystem::copy_options::overwrite_existing);
	const auto WaveBody = Scratch / "Plugins/Water/Shaders/GerstnerWaves.slang";
	std::filesystem::create_directories(WaveBody.parent_path());
	std::filesystem::copy_file(Engine / "Plugins/Water/Shaders/GerstnerWaves.slang", WaveBody,
		std::filesystem::copy_options::overwrite_existing);
	FRuntimePathContext Paths;
	Paths.Bindings = {{"Engine", Scratch.generic_string() + "/"}, {"EngineContent", FPaths::EngineContentDir()},
		{"ThirdParty", FPaths::EngineThirdPartyRuntimeBinariesDir()}};
	ASSERT_TRUE(PublishRuntimePathContext(std::move(Paths)));
	Testing::InitializeAssetSystemForTests();
	InitializeAssetCompilingManager();
	Testing::FScopedMountRegistryFixture Mounts;
	Testing::RegisterMountPointForTests("/Engine/", FPaths::EngineContentDir(), true, false);
	Testing::RegisterMountPointForTests("/Plugins/Water/", (Engine / "Plugins/Water/Content").generic_string() + "/", true, false);
	ASSERT_NE(FModuleManager::Get().LoadModule("ShaderBuild"), nullptr);
	StartMaterialCompilerEnvironmentWarmup();
	ASSERT_NE(FModuleManager::Get().LoadModule("TextureCompressor"), nullptr);
	ASSERT_NE(FModuleManager::Get().LoadModule("Water"), nullptr);
	ASSERT_TRUE(RefreshAssetRegistry(EAssetRegistryScanMode::FullValidation));
	const auto Load = [](const char* Name) {
		FPackagePath Package;
		if (!FPackagePath::TryCreate(Name, Package)) return static_cast<DMaterial*>(nullptr);
		return LoadObject<DMaterial>(Testing::MakePackageLeafAssetObjectPathForTests(Package));
	};
	auto* Surface = Load("/Engine/Materials/DefaultMaterial");
	auto* Water = Load("/Plugins/Water/Materials/WaterZoneSurface");
	ASSERT_TRUE(Surface && Water);
	for (auto* Material : {Surface, Water})
	{
		Material->CacheResourceShadersForRendering(EMaterialShaderPrecompileMode::Synchronous);
		ASSERT_TRUE(Material->IsComplete());
	}
	FViewportClient SurfacePreview, WaterPreview;
	SurfacePreview.SetPostProcessMaterial(Surface, Surface->GetRenderProxy());
	WaterPreview.SetPostProcessMaterial(Water, Water->GetRenderProxy());
	const auto SurfaceProgram = Surface->GetGameThreadShaderMap();
	const auto WaterProgram = Water->GetGameThreadShaderMap();
	const auto Sources = Water->GetAcceptedExpressionSources();
	const std::vector<MIR::FSource> OriginalSources(Sources.begin(), Sources.end());
	const auto& OriginalWaterMap = *WaterProgram;
	const auto SurfaceRequest = Surface->GetMaterialCompileDebugInfo().RequestId;
	const auto WaterRequest = Water->GetMaterialCompileDebugInfo().RequestId;

	const auto Lighting = Shaders / "Material/SingleLayerWaterLighting.slang";
	const auto InitialTranslations = MaterialBuildPrivate::GetTranslationStats().Producers;
	auto Source = FFileHelper::LoadFileToString(Lighting);
	ASSERT_TRUE(Source);
	constexpr std::string_view Scattering = "return saturate(scattering *";
	const auto Position = Source->find(Scattering);
	ASSERT_NE(Position, std::string::npos);
	Source->insert(Position + Scattering.size(), " 0.973f *");
	ASSERT_TRUE(FFileHelper::SaveArrayToFile(std::as_bytes(std::span(*Source)), Lighting));
	AdvanceShaderReloadGeneration();
	NotifyMaterialShaderReload(EMaterialShaderReloadScope::Changed);
	EXPECT_TRUE(Surface->GetMaterialCompileStatus().IsCurrent());
	EXPECT_FALSE(Water->GetMaterialCompileStatus().IsCurrent());
	FAssetCompilingManager::Get().ProcessAsyncTasks();
	EXPECT_EQ(Surface->GetMaterialCompileDebugInfo().RequestId, SurfaceRequest);
	EXPECT_EQ(Water->GetMaterialCompileDebugInfo().RequestId, WaterRequest + 1);
	FAssetCompilingManager::Get().FinishAllCompilation();
	Surface->CacheResourceShadersForRendering(EMaterialShaderPrecompileMode::Synchronous);
	EXPECT_EQ(Surface->GetMaterialCompileDebugInfo().RequestId, SurfaceRequest);
	EXPECT_EQ(Surface->GetGameThreadShaderMap(), SurfaceProgram);
	ASSERT_TRUE(Water->IsComplete());
	const auto& NewWaterMap = *Water->GetGameThreadShaderMap();
	const auto ReloadedWater = Water->GetGameThreadShaderMap();
	EXPECT_EQ(NewWaterMap.MaterialIdentity, OriginalWaterMap.MaterialIdentity);
	EXPECT_NE(NewWaterMap.ShaderMapId, OriginalWaterMap.ShaderMapId);
	EXPECT_EQ(NewWaterMap.TranslationData, OriginalWaterMap.TranslationData);
	EXPECT_EQ(NewWaterMap.SourceMap, OriginalWaterMap.SourceMap);
	const auto ReloadedSources = Water->GetAcceptedExpressionSources();
	ASSERT_TRUE(NewWaterMap.HasAuthoredTranslation());
	const auto& SourceIndices = *NewWaterMap.SourceMap;
	ASSERT_FALSE(SourceIndices.empty());
	ASSERT_EQ(ReloadedSources.size(), OriginalSources.size());
	ASSERT_EQ(ReloadedSources.size(), SourceIndices.size());
	for (size_t Index = 0; Index < SourceIndices.size(); ++Index)
	{
		const auto& Location = SourceIndices[Index];
		const auto& Original = OriginalSources[Index];
		const auto& Reloaded = ReloadedSources[Index];
		EXPECT_EQ(Reloaded.SourceOrdinal, Location.SourceOrdinal);
		EXPECT_EQ(Reloaded.ExpressionIndex, Location.ExpressionIndex);
		EXPECT_EQ(Reloaded.NodeId, Original.NodeId);
		EXPECT_EQ(Reloaded.PortId, Original.PortId);
		EXPECT_EQ(Reloaded.FunctionAssetPath, Original.FunctionAssetPath);
		EXPECT_EQ(Reloaded.CallPath, Original.CallPath);
	}
	ASSERT_EQ(OriginalWaterMap.CompiledShaders.size(), NewWaterMap.CompiledShaders.size());
	bool FoundColor = false, FoundDepth = false;
	for (size_t Index = 0; Index < NewWaterMap.CompiledShaders.size(); ++Index)
	{
		const auto& Stage = NewWaterMap.CompiledShaders[Index];
		const auto& Previous = OriginalWaterMap.CompiledShaders[Index];
		ASSERT_EQ(Stage.SourceEntryPoint, Previous.SourceEntryPoint);
		if (Stage.SourceEntryPoint == "SingleLayerWaterFragmentMain")
		{
			FoundColor = true;
			EXPECT_NE(Stage.DependencyHash, Previous.DependencyHash);
			EXPECT_NE(Stage.CodeHash, Previous.CodeHash);
		}
		else
		{
			EXPECT_EQ(Stage.DependencyHash, Previous.DependencyHash) << Stage.SourceEntryPoint;
			EXPECT_TRUE(Stage.Code.SharesStorageWith(Previous.Code)) << Stage.SourceEntryPoint;
		}
		FoundDepth |= Stage.SourceEntryPoint == "SingleLayerWaterDepthFragmentMain";
	}
	EXPECT_TRUE(FoundColor);
	EXPECT_TRUE(FoundDepth);
	EXPECT_EQ(MaterialBuildPrivate::GetTranslationStats().Producers, InitialTranslations);

	const auto RebuiltWaterRequest = Water->GetMaterialCompileDebugInfo().RequestId;
	const auto WarmStats = GetShaderBuildStats();
	AdvanceShaderReloadGeneration();
	NotifyMaterialShaderReload(EMaterialShaderReloadScope::Changed);
	FAssetCompilingManager::Get().ProcessAsyncTasks();
	EXPECT_EQ(Surface->GetMaterialCompileDebugInfo().RequestId, SurfaceRequest);
	EXPECT_EQ(Water->GetMaterialCompileDebugInfo().RequestId, RebuiltWaterRequest);
	const auto Unchanged = GetShaderBuildStats();
	EXPECT_EQ(Unchanged.DependencyResolutions, WarmStats.DependencyResolutions);
	EXPECT_EQ(Unchanged.ManifestHits, WarmStats.ManifestHits);
	EXPECT_EQ(Unchanged.SourceTreeFingerprintHits, WarmStats.SourceTreeFingerprintHits);

	// Saving identical bytes produces a file event without an outdated shader tree.
	ASSERT_TRUE(FFileHelper::SaveArrayToFile(std::as_bytes(std::span(*Source)), Lighting));
	AdvanceShaderReloadGeneration();
	NotifyMaterialShaderReload(EMaterialShaderReloadScope::Changed);
	FAssetCompilingManager::Get().ProcessAsyncTasks();
	EXPECT_EQ(Water->GetMaterialCompileDebugInfo().RequestId, RebuiltWaterRequest);

	AdvanceShaderReloadGeneration();
	NotifyMaterialShaderReload(EMaterialShaderReloadScope::All);
	FAssetCompilingManager::Get().ProcessAsyncTasks();
	EXPECT_EQ(Surface->GetMaterialCompileDebugInfo().RequestId, SurfaceRequest);
	EXPECT_EQ(Water->GetMaterialCompileDebugInfo().RequestId, RebuiltWaterRequest);
	FAssetCompilingManager::Get().FinishAllCompilation();
	EXPECT_TRUE(Surface->IsComplete());
	EXPECT_TRUE(Water->IsComplete());
	EXPECT_EQ(Surface->GetGameThreadShaderMap(), SurfaceProgram);
	EXPECT_EQ(Water->GetGameThreadShaderMap(), ReloadedWater);

	const auto Shared = Shaders / "Material/MaterialVertexOutput.slang";
	auto SharedSource = FFileHelper::LoadFileToString(Shared);
	ASSERT_TRUE(SharedSource);
	SharedSource->append("\n// Shared vertex output reload test.\n");
	ASSERT_TRUE(FFileHelper::SaveArrayToFile(std::as_bytes(std::span(*SharedSource)), Shared));
	AdvanceShaderReloadGeneration();
	NotifyMaterialShaderReload(EMaterialShaderReloadScope::Changed);
	FAssetCompilingManager::Get().ProcessAsyncTasks();
	EXPECT_EQ(Surface->GetMaterialCompileDebugInfo().RequestId, SurfaceRequest + 1);
	EXPECT_EQ(Water->GetMaterialCompileDebugInfo().RequestId, RebuiltWaterRequest + 1);
	FAssetCompilingManager::Get().FinishAllCompilation();
	EXPECT_TRUE(Surface->IsComplete());
	EXPECT_TRUE(Water->IsComplete());
	for (const auto& [Previous, Current] : {std::pair{SurfaceProgram, Surface->GetGameThreadShaderMap()},
		std::pair{ReloadedWater, Water->GetGameThreadShaderMap()}})
	{
		ASSERT_TRUE(Current);
		EXPECT_EQ(Current->TranslationData, Previous->TranslationData);
		ASSERT_EQ(Current->CompiledShaders.size(), Previous->CompiledShaders.size());
		for (const auto& Stage : Current->CompiledShaders)
		{
			const auto* Old = Previous->FindCompiledShader(Stage.Variant);
			ASSERT_TRUE(Old);
			EXPECT_NE(Stage.DependencyHash, Old->DependencyHash) << Stage.SourceEntryPoint;
		}
	}

	// A shader configuration edit makes the previous program stale.
	Surface->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	auto Properties = Surface->GetStaticProperties();
	Properties.GeometryUsage = (Properties.GeometryUsage & 2u) ? 1u : 3u;
	ASSERT_TRUE(Surface->SetStaticProperties(Properties));
	EXPECT_FALSE(Surface->GetMaterialCompileStatus().IsCurrent());
	ASSERT_TRUE(Surface->CompileEdits());
	FAssetCompilingManager::Get().FinishAllCompilation();
	EXPECT_TRUE(Surface->IsComplete());
	const auto BeforeGraph = Surface->GetGameThreadShaderMap();
	auto Roots = Surface->CaptureRootInputs();
	auto& Roughness = Roots.Get(EMaterialProperty::MP_Roughness);
	Roughness.Connection = {};
	Roughness.SetConstant({0.37291f});
	std::vector<DMaterialExpression*> Expressions;
	for (const auto& Expression : Surface->GetExpressionCollection().Expressions) Expressions.push_back(Expression.Get());
	ASSERT_TRUE(Surface->SetMaterialExpressions(Expressions, Roots));
	ASSERT_TRUE(Surface->CompileEdits());
	FAssetCompilingManager::Get().FinishAllCompilation();
	ASSERT_TRUE(Surface->IsComplete());
	const auto& Edited = *Surface->GetGameThreadShaderMap();
	EXPECT_NE(Edited.TranslationData->InputIdentity, BeforeGraph->TranslationData->InputIdentity);

	{
		SCOPED_TRACE("Renaming an untracked file shadows and then restores the Water lighting import");
		constexpr std::string_view StageName = "SingleLayerWaterFragmentMain";
		const auto StagedFile = Shaders / "Material/ReloadShadowProbeStaged.slang";
		const auto LocalFile = Shaders / "Material/ReloadShadowProbe.slang";
		constexpr std::string_view MountedSource =
			"module ReloadShadowProbe; public float ReloadShadowScale() { return 1.0f; }\n";
		constexpr std::string_view LocalSource =
			"module ReloadShadowProbe; public float ReloadShadowScale() { return 0.37f; }\n";
		ASSERT_TRUE(FFileHelper::SaveArrayToFile(std::as_bytes(std::span(MountedSource)), Shaders / "ReloadShadowProbe.slang"));
		ASSERT_TRUE(FFileHelper::SaveArrayToFile(std::as_bytes(std::span(LocalSource)), StagedFile));
		ASSERT_FALSE(std::filesystem::exists(LocalFile));
		Source->insert(Position + Scattering.size(), " ReloadShadowScale() *");
		Source->insert(Source->find('\n') + 1, "\nimport ReloadShadowProbe;\n");
		ASSERT_TRUE(FFileHelper::SaveArrayToFile(std::as_bytes(std::span(*Source)), Lighting));

		const auto Reload = [&] {
			AdvanceShaderReloadGeneration();
			NotifyMaterialShaderReload(EMaterialShaderReloadScope::Changed);
		};
		Reload();
		FAssetCompilingManager::Get().ProcessAsyncTasks();
		FAssetCompilingManager::Get().FinishAllCompilation();
		ASSERT_TRUE(Water->IsComplete());
		const auto BeforeShadow = Water->GetGameThreadShaderMap();
		const auto SurfaceBeforeShadow = Surface->GetGameThreadShaderMap();
		ASSERT_TRUE(BeforeShadow && SurfaceBeforeShadow);
		const auto FindStage = [&](const FMaterialShaderMap& Map) {
			return std::ranges::find(Map.CompiledShaders, StageName, &FMaterialCompiledShader::SourceEntryPoint);
		};
		const auto BeforeStage = FindStage(*BeforeShadow);
		ASSERT_NE(BeforeStage, BeforeShadow->CompiledShaders.end());

		// Neither endpoint of this rename was indexed by the old closure. Leave the mounted module intact.
		std::error_code RenameError;
		std::filesystem::rename(StagedFile, LocalFile, RenameError);
		ASSERT_FALSE(RenameError) << RenameError.message();
		Reload();
		EXPECT_TRUE(Surface->GetMaterialCompileStatus().IsCurrent());
		ASSERT_FALSE(Water->GetMaterialCompileStatus().IsCurrent());
		FAssetCompilingManager::Get().ProcessAsyncTasks();
		FAssetCompilingManager::Get().FinishAllCompilation();

		ASSERT_TRUE(Water->IsComplete());
		EXPECT_EQ(Surface->GetGameThreadShaderMap(), SurfaceBeforeShadow);
		const auto AfterShadow = Water->GetGameThreadShaderMap();
		ASSERT_TRUE(AfterShadow);
		EXPECT_NE(AfterShadow->ShaderMapId, BeforeShadow->ShaderMapId);
		EXPECT_EQ(AfterShadow->TranslationData, BeforeShadow->TranslationData);
		const auto AfterStage = FindStage(*AfterShadow);
		ASSERT_NE(AfterStage, AfterShadow->CompiledShaders.end());
		EXPECT_NE(AfterStage->CodeHash, BeforeStage->CodeHash);
		EXPECT_NE(AfterStage->InputHash, BeforeStage->InputHash);
		for (const auto& Stage : BeforeShadow->CompiledShaders)
		{
			if (Stage.SourceEntryPoint == StageName) continue;
			const auto* Current = AfterShadow->FindCompiledShader(Stage.Variant);
			ASSERT_TRUE(Current);
			EXPECT_TRUE(Current->Code.SharesStorageWith(Stage.Code)) << Stage.SourceEntryPoint;
		}
		EXPECT_TRUE(std::filesystem::exists(Shaders / "ReloadShadowProbe.slang"));

		std::filesystem::rename(LocalFile, StagedFile, RenameError);
		ASSERT_FALSE(RenameError) << RenameError.message();
		ASSERT_FALSE(std::filesystem::exists(LocalFile));
		Reload();
		ASSERT_FALSE(Water->GetMaterialCompileStatus().IsCurrent());
		FAssetCompilingManager::Get().ProcessAsyncTasks();
		FAssetCompilingManager::Get().FinishAllCompilation();

		ASSERT_TRUE(Water->IsComplete());
		EXPECT_EQ(Surface->GetGameThreadShaderMap(), SurfaceBeforeShadow);
		EXPECT_TRUE(Water->GetMaterialCompileStatus().IsCurrent());
		const auto Restored = Water->GetGameThreadShaderMap();
		ASSERT_TRUE(Restored);
		EXPECT_EQ(Restored->ShaderMapId, BeforeShadow->ShaderMapId);
		ASSERT_EQ(Restored->CompiledShaders.size(), BeforeShadow->CompiledShaders.size());
		for (const auto& OriginalStage : BeforeShadow->CompiledShaders)
		{
			SCOPED_TRACE(OriginalStage.Variant.ShaderType);
			const auto* RestoredStage = Restored->FindCompiledShader(OriginalStage.Variant);
			ASSERT_TRUE(RestoredStage);
			EXPECT_EQ(RestoredStage->InputHash, OriginalStage.InputHash);
			EXPECT_EQ(RestoredStage->CodeHash, OriginalStage.CodeHash);
		}
	}

	{
		SCOPED_TRACE("A plugin function edit rebuilds the material that captured its body");
		const auto Previous = Water->GetGameThreadShaderMap();
		ASSERT_TRUE(Previous);
		const auto Unaffected = Surface->GetMaterialCompileDebugInfo().RequestId;
		auto Body = FFileHelper::LoadFileToString(WaveBody);
		ASSERT_TRUE(Body);
		Body->append(std::format("\n// Reload {}\n", FGuid::NewGuid().ToString()));
		ASSERT_TRUE(FFileHelper::SaveArrayToFile(std::as_bytes(std::span(*Body)), WaveBody));
		AdvanceShaderReloadGeneration();
		NotifyMaterialShaderReload(EMaterialShaderReloadScope::Changed);
		EXPECT_FALSE(Water->GetMaterialCompileStatus().IsCurrent());
		FAssetCompilingManager::Get().ProcessAsyncTasks();
		FAssetCompilingManager::Get().FinishAllCompilation();
		ASSERT_TRUE(Water->IsComplete());
		EXPECT_NE(Previous->ShaderMapId, Water->GetGameThreadShaderMap()->ShaderMapId);
		EXPECT_NE(Previous->MaterialIdentity, Water->GetGameThreadShaderMap()->MaterialIdentity);
		EXPECT_EQ(Surface->GetMaterialCompileDebugInfo().RequestId, Unaffected);
	}

	{
		SCOPED_TRACE("Only live materials reload a shared shader dependency");
		constexpr std::string_view SharedRoot = "/Engine/MaterialCompilerEnvironment";
		const auto SurfaceBeforeDetach = Surface->GetGameThreadShaderMap();
		const auto WaterBeforeDetach = Water->GetGameThreadShaderMap();
		ASSERT_TRUE(SurfaceBeforeDetach && WaterBeforeDetach);
		EXPECT_EQ(SurfaceBeforeDetach->Target, WaterBeforeDetach->Target);
		const auto FindRoot = [&](const FMaterialShaderMap& Map) {
			return std::ranges::find(Map.Dependencies, SharedRoot, &FMaterialCompilerDependency::VirtualPath);
		};
		const auto SurfaceRoot = FindRoot(*SurfaceBeforeDetach);
		const auto WaterRoot = FindRoot(*WaterBeforeDetach);
		ASSERT_NE(SurfaceRoot, SurfaceBeforeDetach->Dependencies.end());
		ASSERT_NE(WaterRoot, WaterBeforeDetach->Dependencies.end());
		ASSERT_EQ(*SurfaceRoot, *WaterRoot);

		// A manual authored edit retires the accepted program without scheduling its replacement.
		const auto Retire = [](DMaterial& Material) {
			Material.SetEditCompileMode(EMaterialEditCompileMode::Manual);
			auto Roots = Material.CaptureRootInputs();
			auto& Roughness = Roots.Get(EMaterialProperty::MP_Roughness);
			Roughness = {};
			Roughness.SetConstant({0.17321f});
			std::vector<DMaterialExpression*> Expressions;
			for (const auto& Expression : Material.GetExpressionCollection().Expressions) Expressions.push_back(Expression.Get());
			return Material.SetMaterialExpressions(Expressions, Roots);
		};
		ASSERT_TRUE(Retire(*Surface));
		ASSERT_FALSE(Surface->GetGameThreadShaderMap());
		const auto RetiredSurfaceRequest = Surface->GetMaterialCompileDebugInfo().RequestId;
		const auto SurvivingWaterRequest = Water->GetMaterialCompileDebugInfo().RequestId;

		// Use a distinct source identity even when a previous test run left compiled outputs in DDC.
		SharedSource->append(std::format("\n// Shared subscriber reload {}.\n", FGuid::NewGuid().ToString()));
		ASSERT_TRUE(FFileHelper::SaveArrayToFile(std::as_bytes(std::span(*SharedSource)), Shared));
		const auto BeforeSharedReload = GetShaderBuildStats();
		AdvanceShaderReloadGeneration();
		NotifyMaterialShaderReload(EMaterialShaderReloadScope::Changed);
		ASSERT_FALSE(Water->GetMaterialCompileStatus().IsCurrent());
		FAssetCompilingManager::Get().ProcessAsyncTasks();
		FAssetCompilingManager::Get().FinishAllCompilation();

		EXPECT_FALSE(Surface->GetGameThreadShaderMap());
		EXPECT_EQ(Surface->GetMaterialCompileDebugInfo().RequestId, RetiredSurfaceRequest);
		EXPECT_EQ(Water->GetMaterialCompileDebugInfo().RequestId, SurvivingWaterRequest + 1);
		ASSERT_TRUE(Water->IsComplete());
		const auto Reloaded = Water->GetGameThreadShaderMap();
		ASSERT_TRUE(Reloaded);
		EXPECT_NE(Reloaded->ShaderMapId, WaterBeforeDetach->ShaderMapId);
		ASSERT_FALSE(Reloaded->CompiledShaders.empty());
		EXPECT_EQ(GetShaderBuildStats().Compilations - BeforeSharedReload.Compilations, Reloaded->CompiledShaders.size());

		ASSERT_TRUE(Retire(*Water));
		ASSERT_FALSE(Water->GetGameThreadShaderMap());
		const auto RetiredWaterRequest = Water->GetMaterialCompileDebugInfo().RequestId;
		SharedSource->append("\n// No remaining subscribers.\n");
		ASSERT_TRUE(FFileHelper::SaveArrayToFile(std::as_bytes(std::span(*SharedSource)), Shared));
		AdvanceShaderReloadGeneration();
		NotifyMaterialShaderReload(EMaterialShaderReloadScope::Changed);
		FAssetCompilingManager::Get().ProcessAsyncTasks();
		FAssetCompilingManager::Get().FinishAllCompilation();
		EXPECT_EQ(Surface->GetMaterialCompileDebugInfo().RequestId, RetiredSurfaceRequest);
		EXPECT_EQ(Water->GetMaterialCompileDebugInfo().RequestId, RetiredWaterRequest);
	}
#else
	GTEST_SKIP() << "The WaterZoneSurface asset requires the Water plugin.";
#endif
}
