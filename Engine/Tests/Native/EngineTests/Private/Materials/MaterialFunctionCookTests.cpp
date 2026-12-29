#include <gtest/gtest.h>
#include "NativeDObjectTestSupport.h"
#include "Asset/OfflinePreparation.h"
#include "Asset/Load.h"
#include "DObject/Package.h"
#include "Misc/UnifiedError.h"
#include "NativePackageUnloadTestSupport.h"
#include "Materials/MaterialExpressionConstant.h"
#include "Materials/MaterialExpressionVector.h"
#include "Materials/MaterialExpressionTextureParameter.h"
#include "Materials/MaterialExpressionArithmetic.h"
#include "Misc/Paths.h"
#include "MaterialFunctionTestSupport.h"
#include "AssetForge/Builtins/PBRMaterialParameters.h"
#include "AssetForge/Builtins/StandardMaterialFunctions.h"
#include "NestedSurfaceTestFixture.h"
#include "NativePackageTestSupport.h"
#include "Asset/Cook.h"
#include "Asset/References.h"

TEST(FMaterialFunctionCookTests, NestedSurfaceReopensAndCooksFromTheMaterialRoot)
{
	using namespace Durin;
	FScopedOfflinePreparation Offline;
	Testing::FNestedSurfaceFixture Fixture;
	ASSERT_NO_FATAL_FAILURE(Fixture.Initialize());
	auto* Material = Fixture.LoadMaterial();
	ASSERT_TRUE(Material);
	ASSERT_TRUE(FinishMaterialCompileForTest(*Material));
	const auto OutputId = Material->CaptureRootInputs().Attributes.GetOutputId();
	const auto SaveCaller = [](const FPackagePath& Path, const FPackagePath& Target) {
		auto* Package = FindResidentPackage(Path);
		ASSERT_TRUE(Package);
		ASSERT_TRUE(SavePackage(Package));
		const auto File = FindPackageExact(Path);
		ASSERT_TRUE(File);
		const auto Snapshot = ReadAssetPackageReferences(File->PhysicalPath, Path);
		ASSERT_TRUE(Snapshot);
		EXPECT_TRUE(std::ranges::any_of(Snapshot->Edges, [&](const auto& Reference) {
			return Reference.ExpectedClass == "Durin::DMaterialFunctionInterface"
				&& Reference.TargetPath.ToString() == Testing::MakePackageLeafAssetObjectPathForTests(Target).ToString();
		}));
	};
	ASSERT_NO_FATAL_FAILURE(SaveCaller(Fixture.SurfacePath, Fixture.BasePath));
	ASSERT_NO_FATAL_FAILURE(SaveCaller(Fixture.MaterialPath, Fixture.SurfacePath));
	ASSERT_NO_FATAL_FAILURE(Fixture.Unload());

	Material = Fixture.LoadMaterial();
	ASSERT_TRUE(Material);
	EXPECT_EQ(Material->CaptureRootInputs().Attributes.GetOutputId(), OutputId);
	ASSERT_TRUE(FinishMaterialCompileForTest(*Material));
	ASSERT_NO_FATAL_FAILURE(Fixture.Unload());

	const auto* Corpus = std::getenv("DURIN_MATERIAL_GAME_CORPUS_DIR");
	const auto Output = Corpus ? std::filesystem::absolute(Corpus) / "Nested"
		: Testing::CreateTestFixtureDirectory("NestedCook") / "Cooked";
	const FCookRequest Request{.OutputRoot = Output, .TargetPlatform = GetHostCookPlatform(),
		.TargetProfile = ECookTargetProfile::Game, .ExplicitRoots = {Fixture.MaterialPath}};
	FCookRunResult Result;
	ASSERT_TRUE(FCookCoordinator().Run(Request, Result)) << FormatCookRunError(Result);
	ObjectPackage::FLinkerTables Package;
	ASSERT_TRUE(Testing::ReadTestLinker(Output / "Content/NestedSurface/M_Surface.dasset", Fixture.MaterialPath, Package));
	const auto IsGraphClass = [](std::string_view Name) {
		return Name.contains("MaterialExpression") || Name.contains("MaterialFunction") || Name.contains("EditorOnlyData");
	};
	for (const auto& Import : Package.Imports)
		EXPECT_FALSE(IsGraphClass(Import.ClassName)) << Import.ClassName;
	for (const auto& Export : Package.Exports)
	{
		EXPECT_FALSE(IsGraphClass(Export.ClassName)) << Export.ClassName;
		for (const auto& Field : Export.Properties)
		{
			EXPECT_FALSE(IsGraphClass(Field.DeclaringType)) << Field.DeclaringType;
			EXPECT_NE(Field.FieldName, "EditorOnlyData");
			EXPECT_NE(Field.FieldName, "ExpressionCollection");
		}
	}
	const auto* Program = Testing::FindTestTag(Package, "ProgramData");
	ASSERT_TRUE(Program);
	EXPECT_FALSE(Program->Value.Bytes.empty());
	ASSERT_NO_FATAL_FAILURE(Fixture.Unload());
}

TEST(FMaterialFunctionCookTests, StructuralNormalParentRoundTripsDuplicates)
{
	using namespace Durin;
	using namespace Durin::AssetForge::Builtins;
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
	FImportedSurface Surface;
	Surface.Samples[EMaterialProperty::MP_Normal] = {.Usage = ETextureUsage::Normal};
	const auto Recipe = MakeImportedSurfaceRecipe(Surface);
	ASSERT_EQ(Recipe.Expressions.size(), 1u);
	ASSERT_TRUE(Recipe.Apply(*Material));
	ASSERT_TRUE(Material->CompileEdits());
	ASSERT_TRUE(SavePackage(Material->GetPackage()));
	auto* Duplicate = Cast<DMaterial>(DuplicateObject(Material, Durin::GetTransientPackage(), "CopiedNormalParent").value());
	ASSERT_NE(Duplicate, nullptr);
	ExpectImportedGraph(Recipe, *Duplicate);
	MarkAsGarbage(Duplicate);
	ASSERT_TRUE(UnloadPackage(MaterialPath));
	CollectGarbage(Durin::EObjectFlags::Standalone);
	{
		auto LoadedValue = LoadObject<DMaterial>(Testing::MakePackageLeafAssetObjectPathForTests(MaterialPath), Durin::EObjectLoadFlags::NoWarn);
		Material = LoadedValue;
		ASSERT_TRUE(LoadedValue);
	}
	ExpectImportedGraph(Recipe, *Material);
	ASSERT_TRUE(FinishMaterialCompileForTest(*Material));

}

TEST(FMaterialFunctionCookTests, StandardMaterialFixtureReopensWithFunctionAssets)
{
	using namespace Durin;
	FScopedOfflinePreparation Offline;
	const auto Root = Testing::CreateTestFixtureDirectory("CookStandardMaterialFixture");
	std::filesystem::create_directories(Root / "Content/Materials/Functions");
	// Compare the recipe and shipped function using the same caller.
	const std::array Mounts{FMountPoint{.VirtualRoot = "/Engine/", .Owner = EMountOwner::Test,
		.Root = Root / "Content", .bAutoScan = true, .bContentWritable = true}};
	Testing::FScopedMountRegistryFixture Registry(Mounts);
	ASSERT_TRUE(Registry.IsValid()) << Registry.GetError();
	ASSERT_TRUE(RefreshAssetRegistry());

	FPackagePath MaterialPath;
	ASSERT_TRUE(FPackagePath::TryCreate("/Engine/Materials/FunctionFixture", MaterialPath));
	DMaterial* Material = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(MaterialPath, Material));
	ASSERT_NE(Material, nullptr);
	FPackagePath FunctionPath;
	ASSERT_TRUE(FPackagePath::TryCreate("/Engine/Materials/Functions/SampleNormal", FunctionPath));
	DMaterialFunction* Function = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(FunctionPath, Function));
	ASSERT_TRUE(AssetForge::Builtins::MakeStandardMaterialFunctionExpressions(
		AssetForge::Builtins::EStandardMaterialFunction::SampleNormal).Apply(*Function));
	ASSERT_TRUE(SavePackage(Function->GetPackage()));
	{
		auto Call = Testing::MakeGraphExpression<DMaterialExpressionFunctionCall>();
		ASSERT_TRUE(Call->SetMaterialFunction(Function));
		auto Texture = Testing::MakeGraphExpression<DMaterialExpressionTextureParameter>();
		Texture->Metadata = {.Id = FGuid::NewGuid(), .Name = "NormalTexture"};
		Texture->TextureUsage = ETextureUsage::Normal;
		ASSERT_TRUE(Call->GetInput(0));
		*Call->GetInput(0) = {Texture.Get()};
		FMaterialRootInputs Outputs;
		Outputs.Get(EMaterialProperty::MP_Normal) = {Call.Get(), 0, Function->GetFunctionSignature().Outputs.front().Id};
		ASSERT_TRUE(Material->SetMaterialExpressions(std::array<DMaterialExpression*, 2>{Texture.Get(), Call.Get()}, Outputs));
	}
	ASSERT_TRUE(SavePackage(Material->GetPackage()));
	ASSERT_EQ(GetFunctionCalls(*Material).size(), 1u);
	ASSERT_TRUE(FinishMaterialCompileForTest(*Material));

	ASSERT_TRUE(Material->GetGameThreadShaderMap());
	const auto FunctionFile = Root / "Content/Materials/Functions/SampleNormal.dasset";
	const auto ReloadCaller = [&] {
		ASSERT_TRUE(Testing::EnsurePackageNotResident(MaterialPath));
		ASSERT_TRUE(Testing::EnsurePackageNotResident(FunctionPath));
		ASSERT_TRUE(RefreshAssetRegistry(EAssetRegistryScanMode::FullValidation));
		Material = LoadObject<DMaterial>(Testing::MakePackageLeafAssetObjectPathForTests(MaterialPath));
		ASSERT_TRUE(Material);
		ASSERT_TRUE(FinishMaterialCompileForTest(*Material));
		ASSERT_TRUE(Material->GetGameThreadShaderMap());
	};
	ASSERT_NO_FATAL_FAILURE(ReloadCaller());
	std::filesystem::copy_file(std::filesystem::path(FPaths::EngineDir()) / "Content/Materials/Functions/SampleNormal.dasset",
		FunctionFile, std::filesystem::copy_options::overwrite_existing);
	ASSERT_NO_FATAL_FAILURE(ReloadCaller());
	const auto SampleCalls = GetFunctionCalls(*Material);
	ASSERT_EQ(SampleCalls.size(), 1u);
	Function = Cast<DMaterialFunction>(SampleCalls.front()->Function.Get());
	ASSERT_TRUE(Function);
	ASSERT_TRUE(SavePackage(Function->GetPackage()));
	ASSERT_NO_FATAL_FAILURE(ReloadCaller());
}

TEST(FMaterialFunctionCookTests, ReopensUVTransformCaller)
{
	using namespace Durin;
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
	DMaterial* Material = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(MaterialPath, Material));
	auto* Call = NewObject<DMaterialExpressionFunctionCall>();
	Call->Id = {0x752c, 0, 0, 1};
	ASSERT_TRUE(Call->SetMaterialFunction(Function));
	using Entry = AssetForge::Builtins::EStandardMaterialFunction;
	const auto OffsetId = AssetForge::Builtins::StandardMaterialPortId(Entry::UVTransform, 3);
	const auto RotationId = AssetForge::Builtins::StandardMaterialPortId(Entry::UVTransform, 4);
	const auto Offset = Call->FindInputBindingIndex(OffsetId);
	const auto Rotation = Call->FindInputBindingIndex(RotationId);
	ASSERT_GE(Offset, 0);
	ASSERT_GE(Rotation, 0);
	auto* OffsetValue = NewObject<DMaterialExpressionVector2Constant>();
	OffsetValue->Id = {0x752c, 0, 0, 11};
	OffsetValue->Value = FVector2(.25f, -.5f);
	auto* RotationValue = NewObject<DMaterialExpressionScalarConstant>();
	RotationValue->Id = {0x752c, 0, 0, 12};
	RotationValue->Value = .75f;
	Call->FunctionInputs[Offset].Input = {OffsetValue};
	Call->FunctionInputs[Rotation].Input = {RotationValue};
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
	FreshAdd->Id = {0x752c, 0, 0, 3};
	auto* FreshSubtract = NewObject<DMaterialExpressionSubtract>();
	FreshSubtract->Id = {0x752c, 0, 0, 4};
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
	ASSERT_TRUE(Material->SetMaterialExpressions(std::array<DMaterialExpression*, 12>{
		Call, Green, RGB, FreshAdd, FreshSubtract, Divide, Minimum, Maximum, Smooth, Clamp, OffsetValue, RotationValue}, Outputs));
	ASSERT_TRUE(FinishMaterialCompileForTest(*Material));
	ASSERT_TRUE(Material->GetGameThreadShaderMap());
	ASSERT_TRUE(SavePackage(Material->GetPackage()));

	const auto ReopenCaller = [&] {
		ASSERT_TRUE(Testing::EnsurePackageNotResident(MaterialPath));
		ASSERT_TRUE(Testing::EnsurePackageNotResident(FunctionPath));
		ASSERT_TRUE(RefreshAssetRegistry(EAssetRegistryScanMode::FullValidation));
		Material = LoadObject<DMaterial>(Testing::MakePackageLeafAssetObjectPathForTests(MaterialPath));
		ASSERT_TRUE(Material);
		const auto Calls = GetFunctionCalls(*Material);
		ASSERT_EQ(Calls.size(), 1u);
		ASSERT_TRUE(FinishMaterialCompileForTest(*Material));
	};
	ASSERT_NO_FATAL_FAILURE(ReopenCaller());
	Function = LoadObject<DMaterialFunction>(Testing::MakePackageLeafAssetObjectPathForTests(FunctionPath));
	ASSERT_TRUE(Function);
	ASSERT_TRUE(SavePackage(Function->GetPackage()));
	ASSERT_NO_FATAL_FAILURE(ReopenCaller());

	// Disconnected defaults are persisted for editing.
	const auto& Expressions = Material->GetExpressionCollection().Expressions;
	const auto CheckDefaults = [&]<class T>(uint32 Index, float A, float B) {
		const auto* Node = Cast<T>(FindMaterialExpression(Expressions, FGuid{0x752c, 0, 0, Index}));
		ASSERT_TRUE(Node);
		EXPECT_FALSE(Node->A.IsConnected());
		EXPECT_FALSE(Node->B.IsConnected());
		EXPECT_EQ(Node->ConstA, A);
		EXPECT_EQ(Node->ConstB, B);
	};
	CheckDefaults.operator()<DMaterialExpressionAdd>(3, 0.f, 1.f);
	CheckDefaults.operator()<DMaterialExpressionSubtract>(4, 1.f, 1.f);
	CheckDefaults.operator()<DMaterialExpressionDivide>(5, 1.f, 2.f);
	CheckDefaults.operator()<DMaterialExpressionMinimum>(6, 0.f, 1.f);
	CheckDefaults.operator()<DMaterialExpressionMaximum>(7, 0.f, 1.f);
	const auto* ReopenedClamp = Cast<DMaterialExpressionClamp>(FindMaterialExpression(Expressions, FGuid{0x752c, 0, 0, 9}));
	ASSERT_TRUE(ReopenedClamp);
	EXPECT_EQ(ReopenedClamp->ClampMode, EMaterialClampMode::ClampMax);
	EXPECT_EQ(ReopenedClamp->MaxDefault, .875f);
	const auto* ReopenedSmooth = Cast<DMaterialExpressionSmoothStep>(ReopenedClamp->Input.Expression.Get());
	ASSERT_TRUE(ReopenedSmooth);
	EXPECT_EQ(ReopenedSmooth->ConstMin, .125f);
	EXPECT_EQ(ReopenedSmooth->ConstMax, .75f);
	EXPECT_EQ(ReopenedSmooth->ConstValue, .25f);
	ASSERT_TRUE(Testing::EnsurePackageNotResident(MaterialPath));
	ASSERT_TRUE(Testing::EnsurePackageNotResident(FunctionPath));
}
