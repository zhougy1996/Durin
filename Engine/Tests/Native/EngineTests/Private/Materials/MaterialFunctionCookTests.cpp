#include "NativeRHIBackendTestSupport.h"
#include "Misc/UnifiedError.h"
#include "NativePackageUnloadTestSupport.h"
#include "Materials/MaterialShaderMap.h"
#include "Materials/MaterialCustomVersion.h"
#include "Misc/Paths.h"
#include "Modules/ModuleManager.h"
#include "Shader/ShaderCompilingManager.h"
#include "MaterialFunctionTestSupport.h"
#include "MaterialCookedProgramTestSupport.h"
#include "AssetForge/Builtins/PBRMaterialParameters.h"

namespace
{
	class FMaterialFunctionCookTests : public testing::Test
	{
	protected:
		auto SetUp() -> void override
		{
			InitializeDObjectSystem();
			// Full cook emits the fixed shader library as well as material programs.
			// Register its renderer-owned inventory independently of other test suites.
			ASSERT_FALSE(Durin::IsRenderingThreadRunning());
			Durin::InitRenderingThread();
			RendererLifecycle.Start(RendererModule);
		}

		auto TearDown() -> void override
		{
			RendererLifecycle.Shutdown();
			Durin::FlushRenderingCommands();
			Durin::ShutdownRenderingThread();
		}

		Durin::FRendererModule RendererModule;
		Durin::FModuleTestHarness RendererLifecycle{"MaterialCookRenderer"};
	};
}

TEST_F(FMaterialFunctionCookTests, CookFingerprintsNestedFunctionsWithoutProducingRuntimeFunctionPackages)
{
	Durin::Testing::FScopedRHIBackendOverride Backend("vulkan");
	using namespace Durin;
	InitializeDObjectSystem();
	FScopedOfflinePreparation Offline;
	const auto Root = Testing::CreateTestFixtureDirectory("CookFunctionAssets");
	std::filesystem::create_directories(Root / "Content");
	const std::array Mounts{FMountPoint{.VirtualRoot = "/CookFunctionTests/", .Owner = EMountOwner::Test,
		.Root = Root / "Content", .bAutoScan = true, .bContentWritable = true}};
	Testing::FScopedMountRegistryFixture Registry(Mounts);
	ASSERT_TRUE(Registry.IsValid()) << Registry.GetError();
	ASSERT_TRUE(RefreshAssetRegistry());
	std::string Error;
	FPackagePath MaterialPath, WrapperPath, LeafPath;
	ASSERT_TRUE(FPackagePath::TryCreate("/CookFunctionTests/Material", MaterialPath));
	ASSERT_TRUE(FPackagePath::TryCreate("/CookFunctionTests/Wrapper", WrapperPath));
	ASSERT_TRUE(FPackagePath::TryCreate("/CookFunctionTests/Leaf", LeafPath));
	DMaterial* Material = nullptr;
	DMaterialFunction* Wrapper = nullptr;
	DMaterialFunction* Leaf = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(MaterialPath, Material));
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(WrapperPath, Wrapper));
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(LeafPath, Leaf));
	ASSERT_NO_FATAL_FAILURE(AddFunctionCall(*Wrapper, *Leaf));
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	const auto Output = Wrapper->GetFunctionSignature().Outputs[0];
	const FGuid CallId{63, 1, 1, 1};
	ASSERT_TRUE(PublishRootFunction(*Material, *Wrapper, CallId));
	ASSERT_TRUE(Material->CompileEdits());
	ASSERT_TRUE(SavePackage(Leaf->GetPackage()));
	ASSERT_TRUE(SavePackage(Wrapper->GetPackage()));
	ASSERT_TRUE(SavePackage(Material->GetPackage()));
	FCookRequest Request{.OutputRoot = Root / "Cooked", .TargetPlatform = ECookTargetPlatform::Win64,
		.TargetProfile = ECookTargetProfile::Game, .ExplicitRoots = {MaterialPath}};
	FCookRunResult Result;
	ASSERT_TRUE(FCookCoordinator().Run(Request, Result)) << Durin::CookRunCodeName(Result) << ": " << Durin::FormatCookRunError(Result);
	ASSERT_EQ(Result.Packages.size(), 1u);
	ASSERT_TRUE(FCookCoordinator().Run(Request, Result)) << Durin::FormatCookRunError(Result);
	ASSERT_EQ(Result.Packages.size(), 1u);
	EXPECT_EQ(Result.Packages[0].Status, ECookPackageStatus::CookHit);
	auto Edited = CaptureFunctionExpressions(*Leaf);
	Edited.Signature.Inputs[0].Default.Surface.Get(EMaterialProperty::MP_Roughness).Literal.X = 0.27f;
	ASSERT_TRUE(Edited.Apply(*Leaf));
	ASSERT_TRUE(SavePackage(Leaf->GetPackage()));
	ASSERT_TRUE(Material->CompileEdits());
	ASSERT_TRUE(FCookCoordinator().Run(Request, Result)) << Durin::FormatCookRunError(Result);
	ASSERT_EQ(Result.Packages.size(), 1u);
	EXPECT_NE(Result.Packages[0].Status, ECookPackageStatus::CookHit);
	ASSERT_TRUE(FCookCoordinator().Run(Request, Result)) << Durin::FormatCookRunError(Result);
	EXPECT_EQ(Result.Packages[0].Status, ECookPackageStatus::CookHit);
	Edited.Expressions.clear();
	const auto ExpectedIdentity = Durin::Testing::ExpectedGameMaterialIdentity(*Material);
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(MaterialPath));
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(WrapperPath));
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(LeafPath));
	CollectGarbage(Durin::EObjectFlags::Standalone);
	const auto LeafData = FindPackageExact(LeafPath);
	ASSERT_TRUE(LeafData);
	const std::filesystem::path LeafFile = LeafData->PhysicalPath;
	const auto HiddenLeafFile = LeafFile.string() + ".unavailable";
	std::filesystem::rename(LeafFile, HiddenLeafFile);
	const auto MissingDependency = FCookCoordinator().Run(Request, Result);
	std::filesystem::rename(HiddenLeafFile, LeafFile);
	EXPECT_FALSE(MissingDependency) << "A warm Cook hit must still admit every function source.";
	ShutdownAssetRuntime();
	auto Configuration = FAssetRuntimeConfiguration::Authored();
	ASSERT_TRUE(FAssetRuntimeConfiguration::Cooked(Request.OutputRoot, Configuration));
	ASSERT_TRUE(InitializeAssetRuntime(std::move(Configuration)));
	{
		std::optional<Durin::UnifiedError::FError> LoadedResultError;
		const std::array CookMounts{FMountPoint{.VirtualRoot = "/CookFunctionTests/", .Owner = EMountOwner::Test,
			.Root = Request.OutputRoot / "CookFunctionTests", .bAutoScan = true}};
		Testing::FScopedMountRegistryFixture CookMountsFixture(CookMounts);
		ASSERT_TRUE(CookMountsFixture.IsValid()) << CookMountsFixture.GetError();
		ASSERT_TRUE(RefreshAssetRegistry(EAssetRegistryScanMode::FullValidation));
		DMaterial* Loaded = nullptr;
		const auto LoadedResult = LoadObject<DMaterial>(Testing::MakePackageLeafAssetObjectPathForTests(MaterialPath), nullptr, &LoadedResultError);
		Loaded = LoadedResult;
		ASSERT_TRUE(LoadedResult) << (LoadedResultError ? LoadedResultError->ToString() : "");
		ASSERT_NE(Loaded, nullptr);
		FShaderCompilingManager::Get().FinishAllCompilation();
		ASSERT_NE(Loaded->GetAcceptedCompiledProgram(), nullptr);
		EXPECT_EQ(Loaded->GetAcceptedCompiledProgram()->GetShaderMap().ShaderMapId, ExpectedIdentity);
		EXPECT_TRUE(Loaded->GetExpressionCollection().Expressions.empty());
		EXPECT_TRUE(GetFunctionCalls(*Loaded).empty());
		EXPECT_TRUE(Loaded->GetAcceptedCompiledProgram()->GetDebugData().IR.Nodes.empty());
		EXPECT_TRUE(Loaded->GetAcceptedCompiledProgram()->GetDebugData().GeneratedSource.empty());
	}
	ShutdownAssetRuntime();
	CollectGarbage(Durin::EObjectFlags::Standalone);
	ASSERT_TRUE(InitializeAssetRuntime());
}

TEST_F(FMaterialFunctionCookTests, StructuralNormalParentRoundTripsDuplicatesAndCooksWithoutGraph)
{
	Durin::Testing::FScopedRHIBackendOverride Backend("vulkan");
	using namespace Durin;
	using namespace Durin::AssetForge::Builtins;
	InitializeDObjectSystem();
	FScopedOfflinePreparation Offline;
	const auto Root = Testing::CreateTestFixtureDirectory("CookStructuralNormal");
	std::filesystem::create_directories(Root / "Content");
	const std::array Mounts{FMountPoint{.VirtualRoot = "/CookNormal/", .Owner = EMountOwner::Test,
		.Root = Root / "Content", .bAutoScan = true, .bContentWritable = true}};
	Testing::FScopedMountRegistryFixture Registry(Mounts);
	ASSERT_TRUE(Registry.IsValid()) << Registry.GetError();
	ASSERT_TRUE(RefreshAssetRegistry());
	std::string Error;
	FPackagePath MaterialPath;
	ASSERT_TRUE(FPackagePath::TryCreate("/CookNormal/Parent", MaterialPath));
	DMaterial* Material = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(MaterialPath, Material));
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	std::array<FImportedSurfaceRole, 8> Roles;
	const FMaterialAttributeValues Defaults;
	for (uint32 I = 0; I < Roles.size(); ++I)
		Roles[I].Value = GetMaterialSurfaceOutputDefault(Defaults,
			AssetForge::Builtins::MaterialParameters::PBRMaterialProperties[I]);
	Roles[1].Sample = FImportedSurfaceSample{.ResourceIdentity = "normal", .Usage = ETextureUsage::Normal,
		.OutputIndex = 1};
	const auto Recipe = MakeImportedSurfaceRecipe(Roles);
	ASSERT_EQ(Recipe.Graph.Expressions.size(), 1u);
	ASSERT_TRUE(Recipe.Graph.Apply(*Material));
	ASSERT_TRUE(Material->CompileEdits());
	ASSERT_TRUE(SavePackage(Material->GetPackage()));
	auto* Duplicate = Cast<DMaterial>(DuplicateObject(Material, nullptr, "CopiedNormalParent").value());
	ASSERT_NE(Duplicate, nullptr);
	EXPECT_TRUE(Recipe.Graph.MatchesGraph(*Duplicate));
	MarkAsGarbage(Duplicate);
	ASSERT_TRUE(UnloadPackage(MaterialPath));
	CollectGarbage(Durin::EObjectFlags::Standalone);
	{
		std::optional<Durin::UnifiedError::FError> LoadedValueError;
		auto LoadedValue = LoadObject<DMaterial>(Testing::MakePackageLeafAssetObjectPathForTests(MaterialPath), nullptr, &LoadedValueError);
		Material = LoadedValue;
		ASSERT_TRUE(LoadedValue);
	}
	EXPECT_TRUE(Recipe.Graph.MatchesGraph(*Material));
	ASSERT_TRUE(FinishMaterialCompileForTest(*Material));

	const auto ExpectedIdentity = Durin::Testing::ExpectedGameMaterialIdentity(*Material);
	FCookRequest Request{.OutputRoot = Root / "Cooked", .TargetPlatform = ECookTargetPlatform::Win64,
		.TargetProfile = ECookTargetProfile::Game, .ExplicitRoots = {MaterialPath}};
	FCookRunResult Result;
	ASSERT_TRUE(FCookCoordinator().Run(Request, Result)) << Durin::CookRunCodeName(Result) << ": " << Durin::FormatCookRunError(Result);
	ASSERT_EQ(Result.Packages.size(), 1u);
	ASSERT_TRUE(FCookCoordinator().Run(Request, Result)) << Durin::FormatCookRunError(Result);
	EXPECT_EQ(Result.Packages.front().Status, ECookPackageStatus::CookHit);
	ASSERT_TRUE(UnloadPackage(MaterialPath));
	ShutdownAssetRuntime();
	CollectGarbage(Durin::EObjectFlags::Standalone);
	auto Configuration = FAssetRuntimeConfiguration::Authored();
	ASSERT_TRUE(FAssetRuntimeConfiguration::Cooked(Request.OutputRoot, Configuration));
	ASSERT_TRUE(InitializeAssetRuntime(std::move(Configuration)));
	{
		std::optional<Durin::UnifiedError::FError> LoadResultError;
		const std::array CookMounts{FMountPoint{.VirtualRoot = "/CookNormal/", .Owner = EMountOwner::Test,
			.Root = Request.OutputRoot / "CookNormal", .bAutoScan = true}};
		Testing::FScopedMountRegistryFixture CookMountsFixture(CookMounts);
		ASSERT_TRUE(CookMountsFixture.IsValid()) << CookMountsFixture.GetError();
		ASSERT_TRUE(RefreshAssetRegistry(EAssetRegistryScanMode::FullValidation));
		DMaterial* Loaded = nullptr;
		const auto LoadResult = LoadObject<DMaterial>(Testing::MakePackageLeafAssetObjectPathForTests(MaterialPath), nullptr, &LoadResultError);
		Loaded = LoadResult;
		ASSERT_TRUE(LoadResult) << (LoadResultError ? LoadResultError->ToString() : "");
		FShaderCompilingManager::Get().FinishAllCompilation();
		ASSERT_NE(Loaded->GetAcceptedCompiledProgram(), nullptr);
		EXPECT_EQ(Loaded->GetAcceptedCompiledProgram()->GetShaderMap().ShaderMapId, ExpectedIdentity);
		EXPECT_EQ(Loaded->GetAcceptedCompiledProgram()->GetShaderMap().Layout.ResourceFieldCount, 1u);
		EXPECT_TRUE(Loaded->GetExpressionCollection().Expressions.empty());
		EXPECT_TRUE(GetFunctionCalls(*Loaded).empty());
		EXPECT_TRUE(Loaded->GetAcceptedCompiledProgram()->GetDebugData().IR.Nodes.empty());
		EXPECT_TRUE(Loaded->GetAcceptedCompiledProgram()->GetDebugData().GeneratedSource.empty());
	}
	ShutdownAssetRuntime();
	CollectGarbage(Durin::EObjectFlags::Standalone);
	ASSERT_TRUE(InitializeAssetRuntime());
}

TEST_F(FMaterialFunctionCookTests, StandardMaterialFixtureCooksAndLoadsWithoutAuthoredFunctionAssets)
{
	Durin::Testing::FScopedRHIBackendOverride Backend("vulkan");
	using namespace Durin;
	InitializeDObjectSystem();
	FScopedOfflinePreparation Offline;
	const auto Root = Testing::CreateTestFixtureDirectory("CookStandardMaterialFixture");
	std::filesystem::create_directories(Root / "Content/Materials/Functions");
	// Build current-schema fixtures from recipes; shipped packages have a separate rebuild gate.
	const std::array Mounts{FMountPoint{.VirtualRoot = "/Engine/", .Owner = EMountOwner::Test,
		.Root = Root / "Content", .bAutoScan = true, .bContentWritable = true}};
	Testing::FScopedMountRegistryFixture Registry(Mounts);
	ASSERT_TRUE(Registry.IsValid()) << Registry.GetError();
	ASSERT_TRUE(RefreshAssetRegistry());
	std::string Error;

	FPackagePath MaterialPath;
	ASSERT_TRUE(FPackagePath::TryCreate("/Engine/Materials/FunctionFixture", MaterialPath));
	DMaterial* Material = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(MaterialPath, Material));
	ASSERT_NE(Material, nullptr);
	AssetForge::Builtins::FStandardMaterialFunctions Functions;
	// This fixture references only the normal sampler; unrelated standard assets
	// belong to recipe coverage and unnecessarily expand registry/cook setup here.
	FPackagePath FunctionPath;
	ASSERT_TRUE(FPackagePath::TryCreate("/Engine/Materials/Functions/SampleNormal", FunctionPath));
	DMaterialFunction* Function = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(FunctionPath, Function));
	ASSERT_TRUE(AssetForge::Builtins::MakeStandardMaterialFunctionExpressions(
		AssetForge::Builtins::EStandardMaterialFunction::SampleNormal).Apply(*Function));
	Functions.SampleNormal = Function;
	ASSERT_TRUE(SavePackage(Function->GetPackage()));
	ASSERT_TRUE(Testing::MakeStandardMaterialExpressionsForTest(Functions).Apply(*Material));
	ASSERT_TRUE(SavePackage(Material->GetPackage()));
	ASSERT_EQ(GetFunctionCalls(*Material).size(), 1u);
	ASSERT_TRUE(FinishMaterialCompileForTest(*Material));

	const auto ExpectedIdentity = Durin::Testing::ExpectedGameMaterialIdentity(*Material);
	FCookRequest Request{.OutputRoot = Root / "Cooked", .TargetPlatform = ECookTargetPlatform::Win64,
		.TargetProfile = ECookTargetProfile::Game, .ExplicitRoots = {MaterialPath}};
	FCookRunResult Result;
	ASSERT_TRUE(FCookCoordinator().Run(Request, Result)) << Durin::CookRunCodeName(Result) << ": " << Durin::FormatCookRunError(Result);
	ASSERT_EQ(Result.Packages.size(), 1u);
	ASSERT_TRUE(FCookCoordinator().Run(Request, Result)) << Durin::FormatCookRunError(Result);
	ASSERT_EQ(Result.Packages.size(), 1u);
	EXPECT_EQ(Result.Packages.front().Status, ECookPackageStatus::CookHit);
	EXPECT_FALSE(std::filesystem::exists(Request.OutputRoot / "Engine/Materials/Functions"));
	auto FunctionRootRequest = Request;
	FunctionRootRequest.OutputRoot = Root / "OmittedFunctionRoot";
	FunctionRootRequest.ExplicitRoots = {FunctionPath};
	ASSERT_TRUE(FCookCoordinator().Run(FunctionRootRequest, Result));
	ASSERT_EQ(Result.Packages.size(), 1u);
	EXPECT_EQ(Result.Packages.front().Status, ECookPackageStatus::Omitted);
	EXPECT_TRUE(std::filesystem::exists(FunctionRootRequest.OutputRoot / "CookManifest.bin"));

	ASSERT_TRUE(UnloadPackage(MaterialPath));
	ShutdownAssetRuntime();
	CollectGarbage(Durin::EObjectFlags::Standalone);
	auto Configuration = FAssetRuntimeConfiguration::Authored();
	ASSERT_TRUE(FAssetRuntimeConfiguration::Cooked(Request.OutputRoot, Configuration));
	ASSERT_TRUE(InitializeAssetRuntime(std::move(Configuration)));
	{
		const std::array CookMounts{FMountPoint{.VirtualRoot = "/Engine/", .Owner = EMountOwner::Test,
			.Root = Request.OutputRoot / "Engine", .bAutoScan = true}};
		Testing::FScopedMountRegistryFixture CookMountsFixture(CookMounts);
		ASSERT_TRUE(CookMountsFixture.IsValid()) << CookMountsFixture.GetError();
		ASSERT_TRUE(RefreshAssetRegistry(EAssetRegistryScanMode::FullValidation));
		DMaterial* Loaded = nullptr;
		{
			std::optional<Durin::UnifiedError::FError> LoadedValueError;
			auto LoadedValue = LoadObject<DMaterial>(Testing::MakePackageLeafAssetObjectPathForTests(MaterialPath), nullptr, &LoadedValueError);
			Loaded = LoadedValue;
			ASSERT_TRUE(LoadedValue);
		}
		ASSERT_NE(Loaded, nullptr);
		FShaderCompilingManager::Get().FinishAllCompilation();
		ASSERT_NE(Loaded->GetAcceptedCompiledProgram(), nullptr);
		EXPECT_EQ(Loaded->GetAcceptedCompiledProgram()->GetShaderMap().ShaderMapId, ExpectedIdentity);
		EXPECT_EQ(Loaded->GetAcceptedCompiledProgram()->GetShaderMap().Layout.ResourceFieldCount, 6u);
		EXPECT_TRUE(Loaded->GetExpressionCollection().Expressions.empty());
		EXPECT_TRUE(GetFunctionCalls(*Loaded).empty());
		EXPECT_TRUE(Loaded->GetAcceptedCompiledProgram()->GetDebugData().GeneratedSource.empty());
	}
	ShutdownAssetRuntime();
	CollectGarbage(Durin::EObjectFlags::Standalone);
	ASSERT_TRUE(InitializeAssetRuntime());
}

#if DURIN_MATERIAL_WATER_TESTS
TEST_F(FMaterialFunctionCookTests, ExistingWaterFunctionReopensAndCooksTheSameCaller)
{
	using namespace Durin;
	Testing::FScopedRHIBackendOverride Backend("vulkan");
	FScopedOfflinePreparation Offline;
	const auto Root = Testing::CreateTestFixtureDirectory("WaterFunctionCook");
	const auto Content = Root / "Content";
	std::filesystem::create_directories(Content / "Materials");
	const auto WaterMaterials = std::filesystem::path(FPaths::EngineDir()) / "Plugins/Water/Content/Materials";
	std::filesystem::copy_file(WaterMaterials / "DefaultWater.dasset", Content / "Materials/DefaultWater.dasset");
	const std::array Mounts{FMountPoint{.VirtualRoot = "/Plugins/Water/", .Owner = EMountOwner::Extension,
		.Root = Content, .bAutoScan = true, .bContentWritable = true}};
	Testing::FScopedMountRegistryFixture Registry(Mounts);
	ASSERT_TRUE(Registry.IsValid()) << Registry.GetError();
	FPackagePath FunctionPath;
	ASSERT_TRUE(FPackagePath::TryCreate("/Plugins/Water/Materials/GerstnerWaves", FunctionPath));
	std::filesystem::copy_file(WaterMaterials / "GerstnerWaves.dasset", Content / "Materials/GerstnerWaves.dasset");
	ASSERT_TRUE(FModuleManager::Get().LoadModule("Water"));
	ASSERT_TRUE(RefreshAssetRegistry(EAssetRegistryScanMode::FullValidation));
	FPackagePath MaterialPath;
	ASSERT_TRUE(FPackagePath::TryCreate("/Plugins/Water/Materials/DefaultWater", MaterialPath));
	const auto CheckStoredCollection = [&]() {
		constexpr std::string_view Owner = "Durin::DMaterialFunctionEditorOnlyData";
		const auto Bytes = FFileHelper::LoadFileToArray(Content / "Materials/GerstnerWaves.dasset");
		ASSERT_TRUE(Bytes);
		ObjectPackage::FLinkerTables Tables;
		ASSERT_TRUE(ObjectPackage::ReadPackage(*Bytes, {}, FunctionPath, Tables));
		const auto Record = std::ranges::find(Tables.CustomVersions, FMaterialFunctionVersion::Guid, &FCustomVersion::Guid);
		ASSERT_NE(Record, Tables.CustomVersions.end());
		EXPECT_EQ(Record->Version, FMaterialFunctionVersion::CurrentVersion);
		int Collections = 0;
		for (const auto& Export : Tables.Exports)
			for (const auto& Field : Export.Properties)
				if (Field.FieldName == "ExpressionCollection")
				{
					EXPECT_EQ(Export.ClassName, Owner);
					EXPECT_EQ(Field.DeclaringType, Owner);
					++Collections;
				}
		EXPECT_EQ(Collections, 1);
	};
	ASSERT_NO_FATAL_FAILURE(CheckStoredCollection());
	const auto LoadMaterial = [&] { return LoadObject<DMaterial>(Testing::MakePackageLeafAssetObjectPathForTests(MaterialPath)); };
	auto* Material = LoadMaterial();
	ASSERT_TRUE(Material);
	auto Calls = GetFunctionCalls(*Material);
	ASSERT_EQ(Calls.size(), 1u);
	auto* Function = Cast<DMaterialFunction>(Calls.front()->Function.Get());
	ASSERT_TRUE(Function);
	const auto CaptureNodes = [](const auto& Owner) {
		struct FNode {
			FGuid Id;
			FName Class;
			std::vector<std::pair<FGuid, int32>> Inputs;
			bool operator==(const FNode&) const = default;
		};
		std::vector<FNode> Nodes;
		for (const auto& Expression : Owner.GetExpressionCollection().Expressions)
		{
			EXPECT_EQ(Expression->GetOuter(), &Owner);
			FNode Node{Expression->Id, Expression->GetClass()->GetQualifiedName(), {}};
			for (uint32 Index = 0; Index < Expression->GetAuthoredInputCount(); ++Index)
			{
				const auto* Input = Expression->GetInput(Index);
				Node.Inputs.emplace_back(Input ? Input->GetExpressionId() : FGuid{}, Input ? Input->OutputIndex : 0);
			}
			Nodes.push_back(std::move(Node));
		}
		return Nodes;
	};
	const auto Nodes = CaptureNodes(*Function);
	const auto CallerNodes = CaptureNodes(*Material);
	const auto Signature = Function->GetFunctionSignature();
	const auto Presentation = Function->GetFunctionPresentation();
	const auto OutputBindings = Calls.front()->FunctionOutputs;
	const auto CaptureInputs = [](const DMaterialExpressionFunctionCall& Call) {
		std::vector<std::tuple<FGuid, EMaterialProgramValueType, FGuid, int32, std::vector<float>>> Inputs;
		for (const auto& Binding : Call.FunctionInputs)
			Inputs.emplace_back(Binding.InputId, Binding.ExpectedType, Binding.Input.GetExpressionId(),
				Binding.Input.OutputIndex, Binding.InputDefault);
		return Inputs;
	};
	const auto InputBindings = CaptureInputs(*Calls.front());
	const auto Expected = Testing::ExpectedGameMaterialIdentity(*Material);
	std::cout << "Water Game ShaderMapId " << Expected.ToString() << std::endl;
	ASSERT_TRUE(SavePackage(Function->GetPackage()));
	ASSERT_NO_FATAL_FAILURE(CheckStoredCollection());
	ASSERT_TRUE(Testing::EnsurePackageNotResident(MaterialPath));
	ASSERT_TRUE(Testing::EnsurePackageNotResident(FunctionPath));
	Material = LoadMaterial();
	ASSERT_TRUE(Material);
	Calls = GetFunctionCalls(*Material);
	ASSERT_EQ(Calls.size(), 1u);
	Function = Cast<DMaterialFunction>(Calls.front()->Function.Get());
	ASSERT_TRUE(Function);
	EXPECT_EQ(Function, LoadObject<DMaterialFunction>(Testing::MakePackageLeafAssetObjectPathForTests(FunctionPath)));
	EXPECT_EQ(CaptureNodes(*Function), Nodes);
	EXPECT_EQ(Function->GetFunctionSignature(), Signature);
	EXPECT_EQ(Function->GetFunctionPresentation(), Presentation);
	EXPECT_EQ(CaptureNodes(*Material), CallerNodes);
	EXPECT_EQ(Calls.front()->FunctionOutputs, OutputBindings);
	EXPECT_EQ(CaptureInputs(*Calls.front()), InputBindings);
	EXPECT_EQ(Testing::ExpectedGameMaterialIdentity(*Material), Expected);
	const auto CookRoot = Root / "Cooked";
	FCookContext Cook(ECookTargetPlatform::Win64, ECookTargetProfile::Game);
	ASSERT_TRUE(Cook.AddPackage(MaterialPath.ToString(), Material->GetPackage()));
	ASSERT_TRUE(PublishCookContext(Cook, CookRoot));
	ShutdownAssetRuntime();
	CollectGarbage(EObjectFlags::Standalone);
	auto Config = FAssetRuntimeConfiguration::Authored();
	ASSERT_TRUE(FAssetRuntimeConfiguration::Cooked(CookRoot, Config));
	ASSERT_TRUE(InitializeAssetRuntime(std::move(Config)));
	{
		const std::array CookRoots{FMountPoint{.VirtualRoot = "/Plugins/Water/", .Owner = EMountOwner::Extension,
			.Root = CookRoot / "Plugins/Water", .bAutoScan = true}};
		Testing::FScopedMountRegistryFixture CookMounts(CookRoots);
		ASSERT_TRUE(CookMounts.IsValid());
		ASSERT_TRUE(RefreshAssetRegistry(EAssetRegistryScanMode::FullValidation));
		Material = LoadMaterial();
		ASSERT_TRUE(Material);
		FShaderCompilingManager::Get().FinishAllCompilation();
		ASSERT_TRUE(Material->GetAcceptedCompiledProgram());
		EXPECT_EQ(Material->GetAcceptedCompiledProgram()->GetShaderMap().ShaderMapId, Expected);
	}
	ShutdownAssetRuntime();
	CollectGarbage(EObjectFlags::Standalone);
	ASSERT_TRUE(InitializeAssetRuntime());
}
#endif
