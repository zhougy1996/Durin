#include "NativeRHIBackendTestSupport.h"
#include "DObject/Package.h"
#include "Misc/UnifiedError.h"
#include "NativePackageUnloadTestSupport.h"
#include "Materials/MaterialShaderMap.h"
#include "Materials/MaterialCustomVersion.h"
#include "Materials/MaterialExpressionVector.h"
#include "Materials/MaterialExpressionArithmetic.h"
#include "Misc/Paths.h"
#include "Modules/ModuleManager.h"
#include "Shader/ShaderCompilingManager.h"
#include "MaterialFunctionTestSupport.h"
#include "MaterialCookedProgramTestSupport.h"
#include "AssetForge/Builtins/PBRMaterialParameters.h"
#include "AssetForge/Builtins/StandardMaterialFunctions.h"

namespace
{
	struct FArithmeticOperands
	{
		Durin::FGuid Node, A, B;
		int32 OutputA, OutputB;
		float ConstA, ConstB;
		bool operator==(const FArithmeticOperands&) const = default;
	};

	template<class T>
	auto CaptureOperands(const Durin::FMaterialExpressionCollection& Collection) -> std::vector<FArithmeticOperands>
	{
		std::vector<FArithmeticOperands> Result;
		for (const auto& Expression : Collection.Expressions)
			if (const auto* Node = Durin::Cast<T>(Expression.Get()))
				Result.push_back({Node->Id, Node->A.GetExpressionId(), Node->B.GetExpressionId(),
					Node->A.OutputIndex, Node->B.OutputIndex, Node->ConstA, Node->ConstB});
		return Result;
	}

	auto CheckCookedEngineMaterial(const std::filesystem::path& CookRoot, const Durin::FPackagePath& Path,
		const Durin::FMaterialShaderMapId& Expected) -> void
	{
		using namespace Durin;
		ShutdownAssetRuntime();
		CollectGarbage(EObjectFlags::Standalone);
		auto Config = FAssetRuntimeConfiguration::Authored();
		ASSERT_TRUE(FAssetRuntimeConfiguration::Cooked(CookRoot, Config));
		ASSERT_TRUE(InitializeAssetRuntime(std::move(Config)));
		{
			const std::array CookRoots{FMountPoint{.VirtualRoot = "/Engine/", .Owner = EMountOwner::Test,
				.Root = CookRoot / "Engine", .bAutoScan = true}};
			Testing::FScopedMountRegistryFixture CookMounts(CookRoots);
			ASSERT_TRUE(CookMounts.IsValid());
			ASSERT_TRUE(RefreshAssetRegistry(EAssetRegistryScanMode::FullValidation));
			auto* Material = LoadObject<DMaterial>(Testing::MakePackageLeafAssetObjectPathForTests(Path));
			ASSERT_TRUE(Material);
			FShaderCompilingManager::Get().FinishAllCompilation();
			ASSERT_TRUE(Material->GetAcceptedCompiledProgram());
			EXPECT_EQ(Material->GetAcceptedCompiledProgram()->GetShaderMap().ShaderMapId, Expected);
		}
		ShutdownAssetRuntime();
		CollectGarbage(EObjectFlags::Standalone);
		ASSERT_TRUE(InitializeAssetRuntime());
	}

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
	auto* Duplicate = Cast<DMaterial>(DuplicateObject(Material, Durin::GetTransientPackage(), "CopiedNormalParent").value());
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
	// Compare the recipe and shipped function using the same caller.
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

	FMaterialShaderMapId OriginalContent;
	const auto OriginalId = Testing::ExpectedGameMaterialIdentity(*Material, {}, &OriginalContent);
	const auto FunctionFile = Root / "Content/Materials/Functions/SampleNormal.dasset";
	const auto ReloadCaller = [&] {
		ASSERT_TRUE(Testing::EnsurePackageNotResident(MaterialPath));
		ASSERT_TRUE(Testing::EnsurePackageNotResident(FunctionPath));
		ASSERT_TRUE(RefreshAssetRegistry(EAssetRegistryScanMode::FullValidation));
		Material = LoadObject<DMaterial>(Testing::MakePackageLeafAssetObjectPathForTests(MaterialPath));
		ASSERT_TRUE(Material);
		FMaterialShaderMapId Content;
		Testing::ExpectedGameMaterialIdentity(*Material, {}, &Content);
		EXPECT_EQ(Content, OriginalContent);
	};
	ASSERT_NO_FATAL_FAILURE(ReloadCaller());
	EXPECT_EQ(Testing::ExpectedGameMaterialIdentity(*Material), OriginalId);
	std::filesystem::copy_file(std::filesystem::path(FPaths::EngineDir()) / "Content/Materials/Functions/SampleNormal.dasset",
		FunctionFile, std::filesystem::copy_options::overwrite_existing);
	ASSERT_NO_FATAL_FAILURE(ReloadCaller());
	const auto ExpectedIdentity = Testing::ExpectedGameMaterialIdentity(*Material);
	const auto SampleCalls = GetFunctionCalls(*Material);
	ASSERT_EQ(SampleCalls.size(), 1u);
	Function = Cast<DMaterialFunction>(SampleCalls.front()->Function.Get());
	ASSERT_TRUE(Function);
	ASSERT_TRUE(SavePackage(Function->GetPackage()));
	ASSERT_NO_FATAL_FAILURE(ReloadCaller());

	EXPECT_EQ(Testing::ExpectedGameMaterialIdentity(*Material), ExpectedIdentity);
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

TEST_F(FMaterialFunctionCookTests, ReopensAndCooksUVTransformCaller)
{
	using namespace Durin;
	Testing::FScopedRHIBackendOverride Backend("vulkan");
	FScopedOfflinePreparation Offline;
	const auto Root = Testing::CreateTestFixtureDirectory("UVTransformCaller");
	const auto Content = Root / "Content";
	const auto File = Content / "Materials/Functions/UVTransform.dasset";
	std::filesystem::create_directories(File.parent_path());
	const std::array Mounts{FMountPoint{.VirtualRoot = "/Engine/", .Owner = EMountOwner::Test,
		.Root = Content, .bAutoScan = true, .bContentWritable = true}};
	Testing::FScopedMountRegistryFixture Registry(Mounts);
	ASSERT_TRUE(Registry.IsValid());
	FPackagePath FunctionPath, MaterialPath;
	ASSERT_TRUE(FPackagePath::TryCreate("/Engine/Materials/Functions/UVTransform", FunctionPath));
	ASSERT_TRUE(FPackagePath::TryCreate("/Engine/Materials/UVCaller", MaterialPath));
	std::filesystem::copy_file(std::filesystem::path(FPaths::EngineContentDir()) / "Materials/Functions/UVTransform.dasset",
		File, std::filesystem::copy_options::overwrite_existing);

	ASSERT_TRUE(RefreshAssetRegistry(EAssetRegistryScanMode::FullValidation));
	auto* Function = LoadObject<DMaterialFunction>(Testing::MakePackageLeafAssetObjectPathForTests(FunctionPath));
	ASSERT_TRUE(Function);
	const auto Operands = CaptureOperands<DMaterialExpressionSubtract>(Function->GetExpressionCollection());
	const auto Products = CaptureOperands<DMaterialExpressionMultiply>(Function->GetExpressionCollection());
	ASSERT_FALSE(Products.empty());
	for (const auto& Product : Products)
	{
		EXPECT_EQ(Product.ConstA, 0.f);
		EXPECT_EQ(Product.ConstB, 1.f);
	}
	ASSERT_EQ(Operands.size(), 1u);
	EXPECT_EQ(Operands.front().ConstA, 0.f);
	EXPECT_EQ(Operands.front().ConstB, 0.f);
	DMaterial* Material = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(MaterialPath, Material));
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	auto* Call = NewObject<DMaterialExpressionFunctionCall>();
	Call->Id = {0x752c, 0, 0, 1};
	ASSERT_TRUE(Call->SetMaterialFunction(Function));
	ASSERT_EQ(Call->FunctionInputs.size(), 4u);
	using Entry = AssetForge::Builtins::EStandardMaterialFunction;
	const auto Offset = Call->FindInputBindingIndex(AssetForge::Builtins::StandardMaterialPortId(Entry::UVTransform, 3));
	const auto Rotation = Call->FindInputBindingIndex(AssetForge::Builtins::StandardMaterialPortId(Entry::UVTransform, 4));
	ASSERT_GE(Offset, 0);
	ASSERT_GE(Rotation, 0);
	Call->FunctionInputs[Offset].InputDefault = {.25f, -.5f};
	Call->FunctionInputs[Rotation].InputDefault = {.75f};
	auto* Green = NewObject<DMaterialExpressionComponentMask>();
	Green->Id = {0x752c, 0, 0, 10};
	Green->Input = {Call};
	Green->SetChannels({false, true, false, false});
	auto* RGB = NewObject<DMaterialExpressionAppendVector>();
	RGB->Id = {0x752c, 0, 0, 2};
	RGB->A = {Call};
	RGB->B = {Green};
	FMaterialRootInputs Outputs;
	Outputs.Get(EMaterialProperty::MP_EmissiveColor) = {RGB};
	auto* FreshAdd = NewObject<DMaterialExpressionAdd>();
	const FGuid FreshId{0x752c, 0, 0, 3};
	FreshAdd->Id = FreshId;
	auto* FreshSubtract = NewObject<DMaterialExpressionSubtract>();
	const FGuid SubtractId{0x752c, 0, 0, 4};
	FreshSubtract->Id = SubtractId;
	auto* Divide = NewObject<DMaterialExpressionDivide>();
	auto* Minimum = NewObject<DMaterialExpressionMinimum>();
	auto* Maximum = NewObject<DMaterialExpressionMaximum>();
	Divide->Id = {0x752c, 0, 0, 5};
	Minimum->Id = {0x752c, 0, 0, 6};
	Maximum->Id = {0x752c, 0, 0, 7};
	auto* Smooth = NewObject<DMaterialExpressionSmoothStep>();
	Smooth->Id = {0x752c, 0, 0, 8};
	Smooth->ConstMin = .125f;
	Smooth->ConstMax = .75f;
	Smooth->ConstValue = .25f;
	auto* Clamp = NewObject<DMaterialExpressionClamp>();
	Clamp->Id = {0x752c, 0, 0, 9};
	Clamp->Input = {Smooth};
	Clamp->ClampMode = EMaterialClampMode::ClampMax;
	Clamp->MaxDefault = .875f;
	ASSERT_TRUE(Material->SetMaterialExpressions(std::array<DMaterialExpression*, 10>{
		Call, Green, RGB, FreshAdd, FreshSubtract, Divide, Minimum, Maximum, Smooth, Clamp}, Outputs));
	ASSERT_TRUE(SavePackage(Material->GetPackage()));
	FMaterialShaderMapId ContentIdentity;
	const auto Expected = Testing::ExpectedGameMaterialIdentity(*Material, {}, &ContentIdentity);
	EXPECT_EQ(ContentIdentity.ToString(), "ac0121d46520cf7fcaa36b39a713a6d6");
	const auto ReloadCaller = [&]() { return LoadObject<DMaterial>(Testing::MakePackageLeafAssetObjectPathForTests(MaterialPath)); };
	const auto UnloadGraph = [&] {
		ASSERT_TRUE(Testing::EnsurePackageNotResident(MaterialPath));
		ASSERT_TRUE(Testing::EnsurePackageNotResident(FunctionPath));
	};
	ASSERT_NO_FATAL_FAILURE(UnloadGraph());
	ASSERT_TRUE(RefreshAssetRegistry(EAssetRegistryScanMode::FullValidation));
	Material = ReloadCaller();
	ASSERT_TRUE(Material);
	const auto Calls = GetFunctionCalls(*Material);
	ASSERT_EQ(Calls.size(), 1u);
	Function = Cast<DMaterialFunction>(Calls.front()->Function.Get());
	ASSERT_TRUE(Function);
	EXPECT_EQ(CaptureOperands<DMaterialExpressionSubtract>(Function->GetExpressionCollection()), Operands);
	EXPECT_EQ(CaptureOperands<DMaterialExpressionMultiply>(Function->GetExpressionCollection()), Products);
	int Checked = 0;
	for (const auto& Expression : Function->GetExpressionCollection().Expressions)
	{
		const auto* Add = Cast<DMaterialExpressionAdd>(Expression.Get());
		if (!Add) continue;
		ASSERT_TRUE(Add->A.IsConnected() && Add->B.IsConnected());
		EXPECT_EQ(Add->ConstA, 0.f);
		EXPECT_EQ(Add->ConstB, 0.f);
		++Checked;
	}
	ASSERT_EQ(Checked, 2);
	EXPECT_EQ(Testing::ExpectedGameMaterialIdentity(*Material), Expected);
	ASSERT_TRUE(SavePackage(Function->GetPackage()));
	const auto Resaved = FFileHelper::LoadFileToArray(File);
	ASSERT_TRUE(Resaved);
	ObjectPackage::FLinkerTables Updated;
	ASSERT_TRUE(ObjectPackage::ReadPackage(*Resaved, {}, FunctionPath, Updated));
	int Connections = 0;
	int ProductLinks = 0;
	for (const auto& Export : Updated.Exports)
		if (Export.ClassName == "Durin::DMaterialExpressionAdd" || Export.ClassName == "Durin::DMaterialExpressionSubtract"
			|| Export.ClassName == "Durin::DMaterialExpressionMultiply")
			for (const auto& Field : Export.Properties)
			{
				if (Field.FieldName != "A" && Field.FieldName != "B") continue;
				EXPECT_EQ(Field.Type.QualifiedName, "Durin::FMaterialExpressionInput");
				if (Export.ClassName == "Durin::DMaterialExpressionMultiply") ++ProductLinks;
				else ++Connections;
			}
	EXPECT_EQ(ProductLinks, 2 * Products.size());
	EXPECT_EQ(Connections, 6);
	ASSERT_NO_FATAL_FAILURE(UnloadGraph());
	Material = ReloadCaller();
	ASSERT_TRUE(Material);
	const auto ReopenedCalls = GetFunctionCalls(*Material);
	ASSERT_EQ(ReopenedCalls.size(), 1u);
	Function = Cast<DMaterialFunction>(ReopenedCalls.front()->Function.Get());
	ASSERT_TRUE(Function);
	EXPECT_EQ(CaptureOperands<DMaterialExpressionSubtract>(Function->GetExpressionCollection()), Operands);
	EXPECT_EQ(CaptureOperands<DMaterialExpressionMultiply>(Function->GetExpressionCollection()), Products);
	const auto* ReopenedAdd = Cast<DMaterialExpressionAdd>(FindMaterialExpression(Material->GetExpressionCollection().Expressions, FreshId));
	ASSERT_NE(ReopenedAdd, nullptr);
	EXPECT_FALSE(ReopenedAdd->B.IsConnected());
	EXPECT_EQ(ReopenedAdd->ConstB, 1.f);
	const auto* ReopenedSubtract = Cast<DMaterialExpressionSubtract>(FindMaterialExpression(Material->GetExpressionCollection().Expressions, SubtractId));
	ASSERT_NE(ReopenedSubtract, nullptr);
	EXPECT_EQ(ReopenedSubtract->ConstA, 1.f);
	EXPECT_EQ(ReopenedSubtract->ConstB, 1.f);
	const auto CheckDefaults = [&]<class T>(float A, float B) {
		const auto Values = CaptureOperands<T>(Material->GetExpressionCollection());
		ASSERT_EQ(Values.size(), 1u);
		EXPECT_EQ(Values.front().ConstA, A);
		EXPECT_EQ(Values.front().ConstB, B);
	};
	CheckDefaults.operator()<DMaterialExpressionDivide>(1.f, 2.f);
	CheckDefaults.operator()<DMaterialExpressionMinimum>(0.f, 1.f);
	CheckDefaults.operator()<DMaterialExpressionMaximum>(0.f, 1.f);
	const auto* ReopenedClamp = Cast<DMaterialExpressionClamp>(FindMaterialExpression(
		Material->GetExpressionCollection().Expressions, FGuid{0x752c, 0, 0, 9}));
	ASSERT_TRUE(ReopenedClamp);
	EXPECT_EQ(ReopenedClamp->ClampMode, EMaterialClampMode::ClampMax);
	EXPECT_EQ(ReopenedClamp->MaxDefault, .875f);
	const auto* ReopenedSmooth = Cast<DMaterialExpressionSmoothStep>(ReopenedClamp->Input.Expression.Get());
	ASSERT_TRUE(ReopenedSmooth);
	EXPECT_EQ(ReopenedSmooth->ConstMin, .125f);
	EXPECT_EQ(ReopenedSmooth->ConstMax, .75f);
	EXPECT_EQ(ReopenedSmooth->ConstValue, .25f);
	EXPECT_EQ(Testing::ExpectedGameMaterialIdentity(*Material), Expected);
	const auto CookRoot = Root / "Cooked";
	FCookContext Cook(ECookTargetPlatform::Win64, ECookTargetProfile::Game);
	ASSERT_TRUE(Cook.AddPackage(MaterialPath.ToString(), Material->GetPackage()));
	ASSERT_TRUE(PublishCookContext(Cook, CookRoot));
	ASSERT_NO_FATAL_FAILURE(CheckCookedEngineMaterial(CookRoot, MaterialPath, Expected));
}

TEST_F(FMaterialFunctionCookTests, ShippedCubeSkyReopensAndCooksWithTheSameShaderIdentity)
{
	using namespace Durin;
	Testing::FScopedRHIBackendOverride Backend("vulkan");
	FScopedOfflinePreparation Offline;
	ASSERT_NE(FModuleManager::Get().LoadModule("TextureCompressor"), nullptr);
	const auto Root = Testing::CreateTestFixtureDirectory("CubeSkySubtract");
	const auto Content = Root / "Content";
	const std::filesystem::path EngineContent = FPaths::EngineContentDir();
	const auto File = Content / "Materials/DefaultCubeSky.dasset";
	std::filesystem::create_directories(File.parent_path());
	std::filesystem::create_directories(Content / "Renderer");
	std::filesystem::copy_file(EngineContent / "Materials/DefaultCubeSky.dasset", File);
	for (const auto Name : {"DefaultSkyCube.dasset", "DefaultSkyCube.dbulk"})
		std::filesystem::copy_file(EngineContent / "Renderer" / Name, Content / "Renderer" / Name);
	const std::array Mounts{FMountPoint{.VirtualRoot = "/Engine/", .Owner = EMountOwner::Test,
		.Root = Content, .bAutoScan = true, .bContentWritable = true}};
	Testing::FScopedMountRegistryFixture Registry(Mounts);
	ASSERT_TRUE(Registry.IsValid());
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/Engine/Materials/DefaultCubeSky", Path));
	const auto Load = [&] { return LoadObject<DMaterial>(Testing::MakePackageLeafAssetObjectPathForTests(Path)); };
	ASSERT_TRUE(RefreshAssetRegistry(EAssetRegistryScanMode::FullValidation));
	auto* Material = Load();
	ASSERT_TRUE(Material);
	const auto Operands = CaptureOperands<DMaterialExpressionSubtract>(Material->GetExpressionCollection());
	const auto Products = CaptureOperands<DMaterialExpressionMultiply>(Material->GetExpressionCollection());
	ASSERT_FALSE(Products.empty());
	for (const auto& Product : Products)
	{
		EXPECT_EQ(Product.ConstA, 0.f);
		EXPECT_EQ(Product.ConstB, 1.f);
	}
	ASSERT_EQ(Operands.size(), 1u);
	EXPECT_EQ(Operands.front().ConstA, 0.f);
	EXPECT_EQ(Operands.front().ConstB, 0.f);
	FMaterialShaderMapId ContentIdentity;
	const auto Expected = Testing::ExpectedGameMaterialIdentity(*Material, {}, &ContentIdentity);
	EXPECT_EQ(ContentIdentity.ToString(), "0165966795506cb4699aa2cea588840f");
	ASSERT_TRUE(SavePackage(Material->GetPackage()));
	ASSERT_TRUE(Testing::EnsurePackageNotResident(Path));
	Material = Load();
	ASSERT_TRUE(Material);
	EXPECT_EQ(CaptureOperands<DMaterialExpressionSubtract>(Material->GetExpressionCollection()), Operands);
	EXPECT_EQ(CaptureOperands<DMaterialExpressionMultiply>(Material->GetExpressionCollection()), Products);
	EXPECT_EQ(Testing::ExpectedGameMaterialIdentity(*Material), Expected);
	FCookRequest Request{.OutputRoot = Root / "Cooked", .TargetPlatform = ECookTargetPlatform::Win64,
		.TargetProfile = ECookTargetProfile::Game, .ExplicitRoots = {Path}};
	FCookRunResult Result;
	ASSERT_TRUE(FCookCoordinator().Run(Request, Result)) << FormatCookRunError(Result);
	ASSERT_NO_FATAL_FAILURE(CheckCookedEngineMaterial(Request.OutputRoot, Path, Expected));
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
	const auto WaterFunctionFile = Content / "Materials/GerstnerWaves.dasset";
	const auto CurrentBytes = FFileHelper::LoadFileToArray(WaterMaterials / "GerstnerWaves.dasset");
	ASSERT_TRUE(CurrentBytes);
	ObjectPackage::FLinkerTables WrongOwner;
	ASSERT_TRUE(ObjectPackage::ReadPackage(*CurrentBytes, {}, FunctionPath, WrongOwner));
	auto OldSchema = std::ranges::find(WrongOwner.Schemas, "Durin::DMaterialFunction", &ObjectPackage::FSerializedSchema::QualifiedName);
	if (OldSchema == WrongOwner.Schemas.end())
	{
		WrongOwner.Schemas.push_back({.QualifiedName = "Durin::DMaterialFunction"});
		OldSchema = std::prev(WrongOwner.Schemas.end());
	}
	const auto CurrentSchema = std::ranges::find(WrongOwner.Schemas, "Durin::DMaterialFunctionInterface", &ObjectPackage::FSerializedSchema::QualifiedName);
	ASSERT_NE(CurrentSchema, WrongOwner.Schemas.end());
	const auto RefField = std::ranges::find(CurrentSchema->Fields, "EditorOnlyData", &ObjectPackage::FSerializedField::Name);
	ASSERT_NE(RefField, CurrentSchema->Fields.end());
	OldSchema->Fields.push_back(*RefField);
	for (auto& Export : WrongOwner.Exports)
		for (auto& Field : Export.Properties)
			if (Field.FieldName == "EditorOnlyData" && Export.ClassName == "Durin::DMaterialFunction")
				Field.DeclaringType = "Durin::DMaterialFunction";
	FByteBuffer InvalidBytes, Bulk;
	ASSERT_TRUE(ObjectPackage::WritePackage(WrongOwner, InvalidBytes, Bulk));
	ASSERT_TRUE(FFileHelper::SaveArrayToFile(InvalidBytes, WaterFunctionFile));
	ASSERT_TRUE(FModuleManager::Get().LoadModule("Water"));
	ASSERT_TRUE(RefreshAssetRegistry(EAssetRegistryScanMode::FullValidation));
	FPackagePath MaterialPath;
	ASSERT_TRUE(FPackagePath::TryCreate("/Plugins/Water/Materials/DefaultWater", MaterialPath));
	const auto CheckStoredCollection = [&](std::string_view ReferenceOwner) {
		constexpr std::string_view Owner = "Durin::DMaterialFunctionEditorOnlyData";
		const auto Bytes = FFileHelper::LoadFileToArray(Content / "Materials/GerstnerWaves.dasset");
		ASSERT_TRUE(Bytes);
		ObjectPackage::FLinkerTables Tables;
		ASSERT_TRUE(ObjectPackage::ReadPackage(*Bytes, {}, FunctionPath, Tables));
		const auto Record = std::ranges::find(Tables.CustomVersions, FMaterialFunctionVersion::Guid, &FCustomVersion::Guid);
		ASSERT_NE(Record, Tables.CustomVersions.end());
		EXPECT_EQ(Record->Version, FMaterialFunctionVersion::CurrentVersion);
		int Collections = 0;
		int References = 0;
		for (const auto& Export : Tables.Exports)
			for (const auto& Field : Export.Properties)
				if (Field.FieldName == "ExpressionCollection")
				{
					EXPECT_EQ(Export.ClassName, Owner);
					EXPECT_EQ(Field.DeclaringType, Owner);
					++Collections;
				}
				else if (Field.FieldName == "EditorOnlyData")
				{
					EXPECT_EQ(Export.ClassName, "Durin::DMaterialFunction");
					EXPECT_EQ(Field.DeclaringType, ReferenceOwner);
					++References;
				}
		EXPECT_EQ(References, 1);
		EXPECT_EQ(Collections, 1);
	};
	ASSERT_NO_FATAL_FAILURE(CheckStoredCollection("Durin::DMaterialFunction"));
	std::optional<UnifiedError::FError> Error;
	EXPECT_EQ(LoadObject<DMaterialFunction>(Testing::MakePackageLeafAssetObjectPathForTests(FunctionPath), nullptr, &Error), nullptr);
	ASSERT_TRUE(Error);
	EXPECT_TRUE(Error->ToString().contains("requires DMaterialFunctionInterface::EditorOnlyData")) << Error->ToString();
	EXPECT_EQ(FindResidentPackage(FunctionPath), nullptr);

	std::filesystem::copy_file(WaterMaterials / "GerstnerWaves.dasset", Content / "Materials/GerstnerWaves.dasset",
		std::filesystem::copy_options::overwrite_existing);
	ASSERT_TRUE(RefreshAssetRegistry(EAssetRegistryScanMode::FullValidation));
	ASSERT_NO_FATAL_FAILURE(CheckStoredCollection("Durin::DMaterialFunctionInterface"));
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
	FMaterialShaderMapId ContentIdentity;
	const auto Expected = Testing::ExpectedGameMaterialIdentity(*Material, {}, &ContentIdentity);
	EXPECT_EQ(ContentIdentity.ToString(), "a59db3bd698a7b02b10eaf577f5999c2");
	const auto CheckRefraction = [](const DMaterial& Mat) {
		const auto* Link = Mat.GetExpressionInputForProperty(EMaterialProperty::MP_Refraction);
		ASSERT_TRUE(Link);
		const auto* Blend = Cast<DMaterialExpressionLerp>(Link->Expression.Get());
		ASSERT_TRUE(Blend);
		EXPECT_EQ(Blend->ConstA, 1.15f);
		EXPECT_EQ(Blend->ConstB, 1.02f);
		EXPECT_EQ(Blend->ConstAlpha, .5f);
		EXPECT_TRUE(Blend->Alpha.IsConnected());
	};
	ASSERT_NO_FATAL_FAILURE(CheckRefraction(*Material));
	const auto Divisions = CaptureOperands<DMaterialExpressionDivide>(Material->GetExpressionCollection());
	ASSERT_FALSE(Divisions.empty());
	ASSERT_TRUE(SavePackage(Material->GetPackage()));
	ASSERT_TRUE(SavePackage(Function->GetPackage()));
	ASSERT_NO_FATAL_FAILURE(CheckStoredCollection("Durin::DMaterialFunctionInterface"));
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
	EXPECT_EQ(CaptureOperands<DMaterialExpressionDivide>(Material->GetExpressionCollection()), Divisions);
	ASSERT_NO_FATAL_FAILURE(CheckRefraction(*Material));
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
