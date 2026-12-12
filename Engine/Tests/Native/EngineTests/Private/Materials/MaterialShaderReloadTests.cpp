#include "EngineTestSupport.h"
#include "MaterialShaderInventoryTestSupport.h"
#include "Asset/AssetCompilingManager.h"
#include "Asset/Load.h"
#include "Materials/Material.h"
#include "Materials/MaterialCompileLifecycle.h"
#include "Materials/MaterialCompileTestSupport.h"
#include "Materials/MaterialProgramCompiler.h"
#include "Materials/MaterialShaderMap.h"
#include "Materials/MaterialShaderReload.h"
#include "Materials/MaterialTranslation.h"
#include "BuildServiceBackendPrivate.h"
#include "Misc/MountPathTestSupport.h"
#include "Misc/Paths.h"
#include "Misc/RuntimePaths.h"
#include "Misc/FileHelper.h"
#include "Modules/ModuleManager.h"
#include "Shader/ShaderCompilerCore.h"
#include "Shader/IShaderBuildModule.h"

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
	InitializeDObjectSystem();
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
	const auto SurfaceProxy = Surface->GetRenderProxy();
	const auto WaterProxy = Water->GetRenderProxy();
	const auto SurfaceProgram = Surface->GetGameThreadShaderMap();
	const auto WaterProgram = Water->GetGameThreadShaderMap();
	const auto WaterGraphInput = Water->GetMaterialResource()->AcceptedGraphInput;
	ASSERT_TRUE(WaterGraphInput);
	const auto& OriginalWaterMap = *WaterProgram;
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
	EXPECT_EQ(Surface->GetGameThreadShaderMap(), SurfaceProgram);
	ASSERT_TRUE(Water->IsComplete());
	const auto& NewWaterMap = *Water->GetGameThreadShaderMap();
	const auto ReloadedWater = Water->GetGameThreadShaderMap();
	EXPECT_EQ(NewWaterMap.MaterialIdentity, OriginalWaterMap.MaterialIdentity);
	EXPECT_EQ(Fingerprinted, std::vector<std::string>{"SingleLayerWaterFragmentMain"});
	Fingerprinted.clear();
	EXPECT_NE(NewWaterMap.ShaderMapId, OriginalWaterMap.ShaderMapId);
	EXPECT_EQ(NewWaterMap.TranslationData, OriginalWaterMap.TranslationData);
	EXPECT_EQ(NewWaterMap.SourceMap, OriginalWaterMap.SourceMap);
	EXPECT_EQ(Water->GetMaterialResource()->AcceptedGraphInput, WaterGraphInput);
	const auto ReloadedSources = Water->GetAcceptedExpressionSources();
	ASSERT_TRUE(NewWaterMap.HasAuthoredTranslation());
	const auto& SourceIndices = *NewWaterMap.SourceMap;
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
	EXPECT_EQ(Surface->GetGameThreadShaderMap(), SurfaceProgram);
	EXPECT_EQ(Water->GetGameThreadShaderMap(), ReloadedWater);
	TranslationSteps.clear();
	std::vector<std::string> AllEntries;
	for (const auto& Program : {SurfaceProgram, ReloadedWater})
		for (const auto& Stage : Program->CompiledShaders)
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
	const auto BeforeGraph = Surface->GetGameThreadShaderMap();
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
	const auto& Edited = *Surface->GetGameThreadShaderMap();
	EXPECT_NE(Edited.TranslationData->InputIdentity, BeforeGraph->TranslationData->InputIdentity);
	EXPECT_TRUE(std::ranges::contains(TranslationSteps, ETranslationStep::WalkGraph));
	EXPECT_TRUE(std::ranges::contains(TranslationSteps, ETranslationStep::Translate));
	EXPECT_FALSE(std::ranges::contains(TranslationSteps, ETranslationStep::Reuse));
	// Limits participate in material identity but do not change these generated stage inputs.
	const auto BeforeLimits = Water->GetGameThreadShaderMap();
	const auto& PriorMap = *BeforeLimits;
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
	const auto LimitsProgram = Water->GetGameThreadShaderMap();
	const auto& AfterLimits = *LimitsProgram;
	ASSERT_NE(AfterLimits.MaterialIdentity, PriorMap.MaterialIdentity);
	ASSERT_EQ(AfterLimits.CompiledShaders.size(), PriorMap.CompiledShaders.size());
	std::erase(Generated, std::string{}); // Exclude the aggregate editor source.
	std::vector<std::string> ExpectedGenerated;
	for (const auto& Stage : AfterLimits.CompiledShaders)
	{
		SCOPED_TRACE(Stage.Variant.ShaderType);
		const auto* Prior = PriorMap.FindCompiledShader(Stage.Variant);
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
	const auto& WithExplicit = *Water->GetGameThreadShaderMap();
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
	const auto BeforeConfig = Water->GetGameThreadShaderMap();
	TranslationSteps.clear();
	ASSERT_TRUE(Private::FMaterialCompilationLifecycle::Submit(*Water, std::move(ConfigInput)));
	FAssetCompilingManager::Get().FinishAllCompilation();
	ASSERT_TRUE(Water->IsComplete());
	const auto& Reconfigured = *Water->GetGameThreadShaderMap();
	EXPECT_EQ(Reconfigured.TranslationData->InputIdentity, BeforeConfig->TranslationData->InputIdentity);
	EXPECT_NE(Reconfigured.TranslationData->ConfigurationIdentity, BeforeConfig->TranslationData->ConfigurationIdentity);
	EXPECT_TRUE(std::ranges::contains(TranslationSteps, ETranslationStep::Translate));
	EXPECT_FALSE(std::ranges::contains(TranslationSteps, ETranslationStep::Reuse));

	{
		SCOPED_TRACE("Renaming an untracked file shadows and then restores the Water lighting import");
		constexpr std::string_view Pass = "/Engine/Material/SingleLayerWaterPass";
		constexpr std::string_view StageName = "SingleLayerWaterFragmentMain";
		constexpr std::string_view MountedModule = "/Engine/ReloadShadowProbe";
		constexpr std::string_view StagedModule = "/Engine/Material/ReloadShadowProbeStaged";
		constexpr std::string_view LocalModule = "/Engine/Material/ReloadShadowProbe";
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
		ASSERT_TRUE(Water->GetMaterialResource()->AcceptedGraphInput);
		auto CurrentInput = *Water->GetMaterialResource()->AcceptedGraphInput;
		CurrentInput.Environment.Dependencies = BeforeShadow->Dependencies;
		const auto Translation = MaterialBuildPrivate::TranslateMaterialInput(CurrentInput);
		ASSERT_TRUE(Translation);
		ASSERT_TRUE(Translation.Selection);
		// Verify the resolved imports independently of the material index.
		const auto& Options = Translation.Selection->ManifestOptions;
		std::vector<FShaderSourceDependencyFingerprint> Manifest;
		const auto HasDependency = [&](std::string_view Path) {
			return std::ranges::contains(Manifest, Path, &FShaderSourceDependencyFingerprint::VirtualPath);
		};
		const auto OldManifest = BuildShaderSourceDependencyManifest(Pass, Options, Manifest);
		ASSERT_TRUE(OldManifest) << (OldManifest ? "" : OldManifest.error());
		ASSERT_TRUE(HasDependency(MountedModule));
		ASSERT_FALSE(HasDependency(StagedModule));
		ASSERT_FALSE(HasDependency(LocalModule));
		Submitted.clear();

		// Neither endpoint of this rename was indexed by the old closure. Leave the mounted module intact.
		std::error_code RenameError;
		std::filesystem::rename(StagedFile, LocalFile, RenameError);
		ASSERT_FALSE(RenameError) << RenameError.message();
		Reload();
		const auto BeforeDiscovery = GetShaderBuildStats();
		EXPECT_TRUE(Surface->GetMaterialCompileStatus().IsCurrent());
		ASSERT_FALSE(Water->GetMaterialCompileStatus().IsCurrent());
		EXPECT_GT(GetShaderBuildStats().DependencyResolutions, BeforeDiscovery.DependencyResolutions);
		EXPECT_TRUE(MaterialReload::IsSourcePathIndexedForTests(LocalModule));
		EXPECT_FALSE(MaterialReload::IsSourcePathIndexedForTests(MountedModule));
		FAssetCompilingManager::Get().ProcessAsyncTasks();
		FAssetCompilingManager::Get().FinishAllCompilation();

		ASSERT_TRUE(Water->IsComplete());
		EXPECT_EQ(Surface->GetGameThreadShaderMap(), SurfaceBeforeShadow);
		EXPECT_EQ(Submitted, std::vector<std::string>{std::string(StageName)});
		const auto AfterShadow = Water->GetGameThreadShaderMap();
		ASSERT_TRUE(AfterShadow);
		EXPECT_NE(AfterShadow->ShaderMapId, BeforeShadow->ShaderMapId);
		EXPECT_EQ(AfterShadow->TranslationData, BeforeShadow->TranslationData);
		const auto AfterStage = FindStage(*AfterShadow);
		ASSERT_NE(AfterStage, AfterShadow->CompiledShaders.end());
		EXPECT_NE(AfterStage->CodeHash, BeforeStage->CodeHash);
		EXPECT_NE(AfterStage->InputHash, BeforeStage->InputHash);
		const auto NewManifest = BuildShaderSourceDependencyManifest(Pass, Options, Manifest);
		ASSERT_TRUE(NewManifest) << (NewManifest ? "" : NewManifest.error());
		EXPECT_TRUE(HasDependency(LocalModule));
		EXPECT_FALSE(HasDependency(MountedModule));
		EXPECT_TRUE(std::filesystem::exists(Shaders / "ReloadShadowProbe.slang"));
		ASSERT_TRUE(MaterialReload::IsSourcePathIndexedForTests(LocalModule));
		EXPECT_FALSE(MaterialReload::IsSourcePathIndexedForTests(MountedModule));

		std::filesystem::rename(LocalFile, StagedFile, RenameError);
		ASSERT_FALSE(RenameError) << RenameError.message();
		ASSERT_FALSE(std::filesystem::exists(LocalFile));
		Reload();
		ASSERT_FALSE(Water->GetMaterialCompileStatus().IsCurrent());
		EXPECT_TRUE(MaterialReload::IsSourcePathIndexedForTests(MountedModule));
		EXPECT_FALSE(MaterialReload::IsSourcePathIndexedForTests(LocalModule));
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
		const auto RestoredManifest = BuildShaderSourceDependencyManifest(Pass, Options, Manifest);
		ASSERT_TRUE(RestoredManifest) << (RestoredManifest ? "" : RestoredManifest.error());
		EXPECT_TRUE(HasDependency(MountedModule));
		EXPECT_FALSE(HasDependency(LocalModule));
		EXPECT_FALSE(HasDependency(StagedModule));
		EXPECT_TRUE(MaterialReload::IsSourcePathIndexedForTests(MountedModule));
		EXPECT_FALSE(MaterialReload::IsSourcePathIndexedForTests(LocalModule));
		EXPECT_FALSE(MaterialReload::IsSourcePathIndexedForTests(StagedModule));
	}

	{
		SCOPED_TRACE("A plugin function edit rebuilds the material that captured its body");
		ASSERT_TRUE(MaterialReload::IsSourcePathIndexedForTests("/Plugins/Water/GerstnerWaves.slang"));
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
		SCOPED_TRACE("A shared shader dependency remains indexed until the last material retires");
		constexpr std::string_view SharedPath = "/Engine/Material/MaterialVertexOutput";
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
		ASSERT_TRUE(MaterialReload::IsSourcePathIndexedForTests(SharedPath));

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
		ASSERT_TRUE(MaterialReload::IsSourcePathIndexedForTests(SharedPath));
		const auto RetiredSurfaceRequest = Surface->GetMaterialCompileDebugInfo().RequestId;
		const auto SurvivingWaterRequest = Water->GetMaterialCompileDebugInfo().RequestId;
		Submitted.clear();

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
		std::vector<std::string> WaterEntries;
		for (const auto& Stage : Reloaded->CompiledShaders) WaterEntries.push_back(Stage.SourceEntryPoint);
		ASSERT_FALSE(WaterEntries.empty());
		std::ranges::sort(WaterEntries);
		std::ranges::sort(Submitted);
		EXPECT_EQ(Submitted, WaterEntries);
		EXPECT_EQ(GetShaderBuildStats().Compilations - BeforeSharedReload.Compilations, WaterEntries.size());
		ASSERT_TRUE(MaterialReload::IsSourcePathIndexedForTests(SharedPath));

		ASSERT_TRUE(Retire(*Water));
		ASSERT_FALSE(Water->GetGameThreadShaderMap());
		EXPECT_FALSE(MaterialReload::IsSourcePathIndexedForTests(SharedPath));
	}
#else
	GTEST_SKIP() << "The WaterZoneSurface asset requires the Water plugin.";
#endif
}
