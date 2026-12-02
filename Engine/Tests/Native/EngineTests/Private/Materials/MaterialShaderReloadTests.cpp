#include "EngineTestSupport.h"
#include "MaterialShaderInventoryTestSupport.h"
#include "Asset/AssetCompilingManager.h"
#include "Materials/Material.h"
#include "Materials/MaterialCompileLifecycle.h"
#include "Materials/MaterialCompileTestSupport.h"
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

TEST(FMaterialShaderReloadTests, WaterLightingOnlyRequestsDefaultWater)
{
#if DURIN_MATERIAL_WATER_TESTS
	using namespace Durin;
	const std::filesystem::path Engine = FPaths::EngineDir();
	const auto Scratch = Testing::GetTestWorkDirectory() / "Engine";
	const auto Shaders = Scratch / "Shaders/Slang";
	std::filesystem::create_directories(Shaders);
	std::filesystem::copy(Engine / "Shaders/Slang", Shaders, std::filesystem::copy_options::recursive
		| std::filesystem::copy_options::overwrite_existing);
	FRuntimePathContext Paths;
	Paths.Bindings = {{"Engine", Scratch.generic_string() + "/"}, {"EngineContent", FPaths::EngineContentDir()},
		{"ThirdParty", FPaths::EngineThirdPartyRuntimeBinariesDir()}};
	ASSERT_TRUE(PublishRuntimePathContext(std::move(Paths)));
	InitializeDObjectSystem();
	InitializeAssetCompilingManager();
	Testing::FScopedMountRegistryFixture Mounts;
	Testing::RegisterMountPointForTests("/Engine/", FPaths::EngineContentDir(), true, false);
	Testing::RegisterMountPointForTests("/Plugins/Water/", (Engine / "Plugins/Water/Content").generic_string() + "/", true, false);
	ASSERT_NE(FModuleManager::Get().LoadModule("ShaderBuild"), nullptr);
	ASSERT_NE(FModuleManager::Get().LoadModule("Water"), nullptr);
	ASSERT_TRUE(RefreshAssetRegistry(EAssetRegistryScanMode::FullValidation));
	const auto Load = [](const char* Name) {
		FPackagePath Package;
		if (!FPackagePath::TryCreate(Name, Package)) return static_cast<DMaterial*>(nullptr);
		return LoadObject<DMaterial>(Testing::MakePackageLeafAssetObjectPathForTests(Package));
	};
	auto* Surface = Load("/Engine/Materials/DefaultMaterial");
	auto* Water = Load("/Plugins/Water/Materials/DefaultWater");
	ASSERT_TRUE(Surface && Water);
	for (auto* Material : {Surface, Water})
	{
		Material->CacheResourceShadersForRendering(EMaterialShaderPrecompileMode::Synchronous);
		ASSERT_TRUE(Material->IsComplete());
	}
	const auto SurfaceProxy = Surface->GetRenderProxy();
	const auto WaterProxy = Water->GetRenderProxy();
	const auto SurfaceProgram = Surface->GetAcceptedCompiledProgram();
	const auto WaterProgram = Water->GetAcceptedCompiledProgram();
	const auto WaterGraphInput = Water->GetMaterialResource()->AcceptedGraphInput;
	ASSERT_TRUE(WaterGraphInput);
	const auto& OriginalWaterMap = WaterProgram->GetShaderMap();
	const auto SurfaceRequest = Surface->GetMaterialCompileDebugInfo().RequestId;
	const auto WaterRequest = Water->GetMaterialCompileDebugInfo().RequestId;

	const auto SurfaceCheck = Surface->GetMaterialResource()->LastShaderDependencyCheck;
	const auto WaterCheck = Water->GetMaterialResource()->LastShaderDependencyCheck;

	const auto Lighting = Shaders / "Material/SingleLayerWaterLighting.slang";
	auto Source = FFileHelper::LoadFileToString(Lighting);
	ASSERT_TRUE(Source);
	constexpr std::string_view Scattering = "return saturate(scattering *";
	const auto Position = Source->find(Scattering);
	ASSERT_NE(Position, std::string::npos);
	Source->insert(Position + Scattering.size(), " 0.973f *");
	std::mutex TraceMutex;
	std::vector<std::string> Fingerprinted;
	std::vector<std::string> Generated, Submitted;
	using MaterialBuildPrivate::ETranslationStep;
	std::vector<ETranslationStep> TranslationSteps;
	struct FClearHooks {
		~FClearHooks() {
			MaterialBuildPrivate::SetTranslationStepHookForTests({});
			MaterialBuildPrivate::SetEntryDependencyHashHookForTests({});
			MaterialBuildPrivate::SetMaterialSlangGenerationHookForTests({});
			MaterialBuildPrivate::SetMaterialJobSubmitHookForTests({});
		}
	} ClearHooks;
	MaterialBuildPrivate::SetEntryDependencyHashHookForTests([&](std::string_view Entry) {
		std::lock_guard Lock(TraceMutex);
		Fingerprinted.emplace_back(Entry);
	});
	MaterialBuildPrivate::SetTranslationStepHookForTests([&](ETranslationStep Step) {
		std::lock_guard Lock(TraceMutex);
		TranslationSteps.push_back(Step);
	});
	MaterialBuildPrivate::SetMaterialSlangGenerationHookForTests([&](std::string_view Entry) {
		std::lock_guard Lock(TraceMutex);
		Generated.emplace_back(Entry);
	});
	MaterialBuildPrivate::SetMaterialJobSubmitHookForTests([&](std::string_view Entry) {
		std::lock_guard Lock(TraceMutex);
		Submitted.emplace_back(Entry);
	});
	ASSERT_TRUE(FFileHelper::SaveArrayToFile(std::as_bytes(std::span(*Source)), Lighting));
	AdvanceShaderReloadGeneration();
	NotifyMaterialShaderReload(EMaterialShaderReloadScope::Changed);
	const auto BeforeDiscovery = GetShaderBuildStats();
	EXPECT_TRUE(Surface->GetMaterialCompileStatus().IsCurrent());
	EXPECT_TRUE(TranslationSteps.empty());
	const auto AfterDiscovery = GetShaderBuildStats();
	// Only the water color source tree is fingerprinted before any material revalidation.
	EXPECT_EQ(AfterDiscovery.DependencyResolutions + AfterDiscovery.ManifestHits + AfterDiscovery.SourceTreeFingerprintHits,
		BeforeDiscovery.DependencyResolutions + BeforeDiscovery.ManifestHits + BeforeDiscovery.SourceTreeFingerprintHits + 1);
	EXPECT_FALSE(Water->GetMaterialCompileStatus().IsCurrent());
	FAssetCompilingManager::Get().ProcessAsyncTasks();
	EXPECT_EQ(Surface->GetMaterialCompileDebugInfo().RequestId, SurfaceRequest);
	EXPECT_EQ(Water->GetMaterialCompileDebugInfo().RequestId, WaterRequest + 1);
	FAssetCompilingManager::Get().FinishAllCompilation();
	Surface->CacheResourceShadersForRendering(EMaterialShaderPrecompileMode::Synchronous);
	EXPECT_EQ(Surface->GetMaterialCompileDebugInfo().RequestId, SurfaceRequest);
	EXPECT_EQ(Surface->GetAcceptedCompiledProgram(), SurfaceProgram);
	ASSERT_TRUE(Water->IsComplete());
	const auto& NewWaterMap = Water->GetAcceptedCompiledProgram()->GetShaderMap();
	const auto ReloadedWater = Water->GetAcceptedCompiledProgram();
	EXPECT_EQ(NewWaterMap.MaterialIdentity, OriginalWaterMap.MaterialIdentity);
	EXPECT_EQ(Fingerprinted, std::vector<std::string>{"SingleLayerWaterFragmentMain"});
	Fingerprinted.clear();
	EXPECT_NE(NewWaterMap.ShaderMapId, OriginalWaterMap.ShaderMapId);
	EXPECT_EQ(NewWaterMap.DebugData, OriginalWaterMap.DebugData);
	EXPECT_EQ(Water->GetMaterialResource()->AcceptedGraphInput, WaterGraphInput);
	const auto ReloadedSources = Water->GetAcceptedExpressionSources();
	ASSERT_TRUE(NewWaterMap.DebugData);
	const auto& SourceIndices = NewWaterMap.DebugData->SourceIndices;
	ASSERT_FALSE(SourceIndices.empty());
	ASSERT_EQ(ReloadedSources.size(), SourceIndices.size());
	for (size_t Index = 0; Index < SourceIndices.size(); ++Index)
	{
		const auto& Location = SourceIndices[Index];
		ASSERT_LT(Location.SourceOrdinal, WaterGraphInput->Sources.size());
		const auto& Captured = WaterGraphInput->Sources[Location.SourceOrdinal];
		const auto& Reloaded = ReloadedSources[Index];
		EXPECT_EQ(Reloaded.SourceOrdinal, Location.SourceOrdinal);
		EXPECT_EQ(Reloaded.ExpressionIndex, Location.ExpressionIndex);
		EXPECT_EQ(Reloaded.NodeId, Captured.NodeId);
		EXPECT_EQ(Reloaded.PortId, Captured.PortId);
		EXPECT_EQ(Reloaded.FunctionAssetPath, Captured.FunctionAssetPath);
		EXPECT_EQ(Reloaded.CallPath, Captured.CallPath);
	}
	EXPECT_EQ(TranslationSteps, (std::vector{ETranslationStep::ResolveShaders, ETranslationStep::Reuse}));
	TranslationSteps.clear();
	EXPECT_EQ(Generated, std::vector<std::string>{"SingleLayerWaterFragmentMain"});
	EXPECT_EQ(Submitted, std::vector<std::string>{"SingleLayerWaterFragmentMain"});
	ASSERT_EQ(OriginalWaterMap.CompiledShaders.size(), NewWaterMap.CompiledShaders.size());
	bool FoundDepth = false;
	for (size_t Index = 0; Index < NewWaterMap.CompiledShaders.size(); ++Index)
	{
		const auto& Stage = NewWaterMap.CompiledShaders[Index];
		const auto& Previous = OriginalWaterMap.CompiledShaders[Index];
		ASSERT_EQ(Stage.SourceEntryPoint, Previous.SourceEntryPoint);
		if (Stage.SourceEntryPoint == "SingleLayerWaterFragmentMain") EXPECT_NE(Stage.CodeHash, Previous.CodeHash);
		else EXPECT_TRUE(Stage.Code.SharesStorageWith(Previous.Code)) << Stage.SourceEntryPoint;
		FoundDepth |= Stage.SourceEntryPoint == "SingleLayerWaterDepthFragmentMain";
	}
	EXPECT_TRUE(FoundDepth);
	Submitted.clear();
	Generated.clear();
	EXPECT_EQ(Surface->GetMaterialResource()->LastShaderDependencyCheck, SurfaceCheck);
	EXPECT_GT(Water->GetMaterialResource()->LastShaderDependencyCheck, WaterCheck);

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
	const auto CurrentWaterCheck = Water->GetMaterialResource()->LastShaderDependencyCheck;
	AdvanceShaderReloadGeneration();
	NotifyMaterialShaderReload(EMaterialShaderReloadScope::Changed);
	FAssetCompilingManager::Get().ProcessAsyncTasks();
	EXPECT_EQ(Surface->GetMaterialResource()->LastShaderDependencyCheck, SurfaceCheck);
	EXPECT_EQ(Water->GetMaterialResource()->LastShaderDependencyCheck, CurrentWaterCheck);
	EXPECT_EQ(Water->GetMaterialCompileDebugInfo().RequestId, RebuiltWaterRequest);

	EXPECT_TRUE(Submitted.empty());
	EXPECT_TRUE(Generated.empty());
	EXPECT_TRUE(TranslationSteps.empty());
	EXPECT_TRUE(Fingerprinted.empty());
	AdvanceShaderReloadGeneration();
	NotifyMaterialShaderReload(EMaterialShaderReloadScope::All);
	FAssetCompilingManager::Get().ProcessAsyncTasks();
	EXPECT_EQ(Surface->GetMaterialCompileDebugInfo().RequestId, SurfaceRequest + 1);
	EXPECT_EQ(Water->GetMaterialCompileDebugInfo().RequestId, RebuiltWaterRequest + 1);
	FAssetCompilingManager::Get().FinishAllCompilation();
	EXPECT_TRUE(Surface->IsComplete());
	EXPECT_TRUE(Water->IsComplete());
	EXPECT_TRUE(Submitted.empty());
	EXPECT_TRUE(Generated.empty());
	EXPECT_EQ(std::ranges::count(TranslationSteps, ETranslationStep::ResolveShaders), 2);
	EXPECT_TRUE(std::ranges::all_of(TranslationSteps, [](auto Step) {
		return Step == ETranslationStep::ResolveShaders || Step == ETranslationStep::Reuse || Step == ETranslationStep::ResidentHit;
	}));
	EXPECT_EQ(std::ranges::count(TranslationSteps, ETranslationStep::ResidentHit), 2);
	EXPECT_TRUE(Surface->GetMaterialCompileDebugInfo().CacheInfo.bRetainedHit);
	EXPECT_TRUE(Water->GetMaterialCompileDebugInfo().CacheInfo.bRetainedHit);
	EXPECT_EQ(Surface->GetAcceptedCompiledProgram()->ShaderMap, SurfaceProgram->ShaderMap);
	EXPECT_EQ(Water->GetAcceptedCompiledProgram()->ShaderMap, ReloadedWater->ShaderMap);
	TranslationSteps.clear();
	std::vector<std::string> AllEntries;
	for (const auto& Program : {SurfaceProgram, ReloadedWater})
		for (const auto& Stage : Program->GetShaderMap().CompiledShaders)
			AllEntries.emplace_back(Stage.SourceEntryPoint);
	std::ranges::sort(AllEntries);
	Fingerprinted.clear();
	Generated.clear();
	Submitted.clear();

	const auto Shared = Shaders / "Material/MaterialVertexOutput.slang";
	auto SharedSource = FFileHelper::LoadFileToString(Shared);
	ASSERT_TRUE(SharedSource);
	SharedSource->append("\n// Shared vertex output reload test.\n");
	ASSERT_TRUE(FFileHelper::SaveArrayToFile(std::as_bytes(std::span(*SharedSource)), Shared));
	AdvanceShaderReloadGeneration();
	NotifyMaterialShaderReload(EMaterialShaderReloadScope::Changed);
	FAssetCompilingManager::Get().ProcessAsyncTasks();
	EXPECT_EQ(Surface->GetMaterialCompileDebugInfo().RequestId, SurfaceRequest + 2);
	EXPECT_EQ(Water->GetMaterialCompileDebugInfo().RequestId, RebuiltWaterRequest + 2);
	FAssetCompilingManager::Get().FinishAllCompilation();
	EXPECT_TRUE(Surface->IsComplete());
	EXPECT_TRUE(Water->IsComplete());
	std::ranges::sort(Generated);
	std::ranges::sort(Submitted);
	std::ranges::sort(Fingerprinted);
	EXPECT_EQ(Fingerprinted, AllEntries);
	EXPECT_EQ(Generated, AllEntries);
	EXPECT_EQ(Submitted, AllEntries);
	EXPECT_FALSE(std::ranges::contains(TranslationSteps, ETranslationStep::Translate));
	EXPECT_EQ(std::ranges::count(TranslationSteps, ETranslationStep::ResolveShaders), 2);
	EXPECT_EQ(std::ranges::count(TranslationSteps, ETranslationStep::Reuse), 2);

	// Editing the material's own shader configuration invalidates its accepted graph input.
	Surface->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	auto Properties = Surface->GetStaticProperties();
	Properties.GeometryUsage = (Properties.GeometryUsage & 2u) ? 1u : 3u;
	ASSERT_TRUE(Surface->SetStaticProperties(Properties));
	EXPECT_FALSE(Surface->GetMaterialResource()->AcceptedGraphInput);
	TranslationSteps.clear();
	ASSERT_TRUE(Surface->CompileEdits());
	FAssetCompilingManager::Get().FinishAllCompilation();
	EXPECT_TRUE(Surface->IsComplete());
	EXPECT_EQ(std::ranges::count(TranslationSteps, ETranslationStep::ResolveShaders), 1);
	EXPECT_EQ(std::ranges::count(TranslationSteps, ETranslationStep::WalkGraph), 1);
	EXPECT_EQ(std::ranges::count(TranslationSteps, ETranslationStep::CaptureInput), 1);
	EXPECT_FALSE(std::ranges::contains(TranslationSteps, ETranslationStep::Reuse));
	const auto BeforeGraph = Surface->GetAcceptedCompiledProgram();
	auto Roots = Surface->CaptureRootInputs();
	auto& Roughness = Roots.Get(EMaterialProperty::MP_Roughness);
	Roughness.Connection = {};
	Roughness.SetConstant({0.37291f});
	std::vector<DMaterialExpression*> Expressions;
	for (const auto& Expression : Surface->GetExpressionCollection().Expressions) Expressions.push_back(Expression.Get());
	ASSERT_TRUE(Surface->SetMaterialExpressions(Expressions, Roots));
	TranslationSteps.clear();
	ASSERT_TRUE(Surface->CompileEdits());
	FAssetCompilingManager::Get().FinishAllCompilation();
	ASSERT_TRUE(Surface->IsComplete());
	const auto& Edited = Surface->GetAcceptedCompiledProgram()->GetShaderMap();
	EXPECT_NE(Edited.DebugData->InputIdentity, BeforeGraph->GetShaderMap().DebugData->InputIdentity);
	EXPECT_TRUE(std::ranges::contains(TranslationSteps, ETranslationStep::WalkGraph));
	EXPECT_TRUE(std::ranges::contains(TranslationSteps, ETranslationStep::Translate));
	EXPECT_FALSE(std::ranges::contains(TranslationSteps, ETranslationStep::Reuse));
	// Limits participate in material identity but do not change these generated stage inputs.
	const auto BeforeLimits = Water->GetAcceptedCompiledProgram();
	const auto& PriorMap = BeforeLimits->GetShaderMap();
	ASSERT_TRUE(Water->GetMaterialResource()->AcceptedGraphInput);
	auto Input = *Water->GetMaterialResource()->AcceptedGraphInput;
	Input.Environment.Dependencies = PriorMap.Dependencies;
	++Input.Environment.ResourceLimits.SampledImages;
	TranslationSteps.clear();
	Generated.clear();
	Submitted.clear();
	ASSERT_TRUE(Private::FMaterialCompilationLifecycle::Submit(*Water, std::move(Input)));
	FAssetCompilingManager::Get().FinishAllCompilation();
	ASSERT_TRUE(Water->IsComplete());
	EXPECT_EQ(std::ranges::count(TranslationSteps, ETranslationStep::ResolveShaders), 1);
	EXPECT_TRUE(std::ranges::contains(TranslationSteps, ETranslationStep::Translate));
	EXPECT_FALSE(std::ranges::contains(TranslationSteps, ETranslationStep::Reuse));
	const auto LimitsProgram = Water->GetAcceptedCompiledProgram();
	const auto& AfterLimits = LimitsProgram->GetShaderMap();
	ASSERT_NE(AfterLimits.MaterialIdentity, PriorMap.MaterialIdentity);
	ASSERT_EQ(AfterLimits.CompiledShaders.size(), PriorMap.CompiledShaders.size());
	std::erase(Generated, std::string{}); // Exclude the aggregate editor source.
	std::vector<std::string> ExpectedGenerated;
	for (const auto& Stage : AfterLimits.CompiledShaders)
	{
		SCOPED_TRACE(Stage.ShaderType);
		const auto* Prior = PriorMap.FindCompiledShader(Stage.ShaderType);
		ASSERT_TRUE(Prior);
		EXPECT_FALSE(Stage.InputHash.IsZero());
		EXPECT_EQ(Stage.InputHash, Prior->InputHash);
		EXPECT_TRUE(Stage.Code.SharesStorageWith(Prior->Code));
		ExpectedGenerated.push_back(Stage.SourceEntryPoint);
	}
	std::ranges::sort(ExpectedGenerated);
	std::ranges::sort(Generated);
	EXPECT_EQ(Generated, ExpectedGenerated);
	EXPECT_TRUE(Submitted.empty());
	// Explicit caller dependencies change the request and map identities, but are not source trees.
	auto ExplicitInput = *WaterGraphInput;
	ExplicitInput.Environment.Dependencies = AfterLimits.Dependencies;
	++ExplicitInput.Environment.ResourceLimits.SampledImages;
	const FMaterialCompilerDependency Extra{"/Caller/WaterLightingPolicy", FXxHash128::HashBuffer("v1")};
	ExplicitInput.Environment.Dependencies.push_back(Extra);
	TranslationSteps.clear();
	Generated.clear();
	ASSERT_TRUE(Private::FMaterialCompilationLifecycle::Submit(*Water, std::move(ExplicitInput)));
	FAssetCompilingManager::Get().FinishAllCompilation();
	ASSERT_TRUE(Water->IsComplete());
	const auto& WithExplicit = Water->GetAcceptedCompiledProgram()->GetShaderMap();
	EXPECT_NE(WithExplicit.ShaderMapId, AfterLimits.ShaderMapId);
	EXPECT_EQ(WithExplicit.MaterialIdentity, AfterLimits.MaterialIdentity);
	EXPECT_TRUE(std::ranges::contains(WithExplicit.Dependencies, Extra));
	EXPECT_EQ(std::ranges::count(TranslationSteps, ETranslationStep::ResolveShaders), 1);
	EXPECT_TRUE(Generated.empty());
	EXPECT_TRUE(Submitted.empty());
	// The compiler identity changes independently of the translation input digest.
	auto ConfigInput = *WaterGraphInput;
	ConfigInput.Environment.Dependencies = WithExplicit.Dependencies;
	++ConfigInput.Environment.ResourceLimits.SampledImages;
	ConfigInput.Environment.CompilerIdentity += "/different-compiler";
	const auto BeforeConfig = Water->GetAcceptedCompiledProgram();
	TranslationSteps.clear();
	ASSERT_TRUE(Private::FMaterialCompilationLifecycle::Submit(*Water, std::move(ConfigInput)));
	FAssetCompilingManager::Get().FinishAllCompilation();
	ASSERT_TRUE(Water->IsComplete());
	const auto& Reconfigured = Water->GetAcceptedCompiledProgram()->GetShaderMap();
	EXPECT_EQ(Reconfigured.DebugData->InputIdentity, BeforeConfig->GetDebugData().InputIdentity);
	EXPECT_NE(Reconfigured.DebugData->ConfigurationIdentity, BeforeConfig->GetDebugData().ConfigurationIdentity);
	EXPECT_TRUE(std::ranges::contains(TranslationSteps, ETranslationStep::Translate));
	EXPECT_FALSE(std::ranges::contains(TranslationSteps, ETranslationStep::Reuse));
#else
	GTEST_SKIP() << "The DefaultWater asset requires the Water plugin.";
#endif
}
