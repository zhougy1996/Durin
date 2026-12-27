#include "MaterialShaderTestOutput.h"
#include <gtest/gtest.h>
#include "NativeDObjectTestSupport.h"
#include "Asset/OfflinePreparation.h"
#include "Asset/Load.h"
#include "DObject/Package.h"
#include "Misc/UnifiedError.h"
#include "NativePackageUnloadTestSupport.h"
#include "Materials/MaterialShaderMap.h"
#include "Materials/MaterialCustomVersion.h"
#include "Materials/MaterialExpressionConstant.h"
#include "Materials/MaterialExpressionVector.h"
#include "Materials/MaterialExpressionTextureParameter.h"
#include "Materials/MaterialExpressionArithmetic.h"
#include "Misc/Paths.h"
#include "Modules/ModuleManager.h"
#include "Shader/ShaderCompilingManager.h"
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
	const auto Expected = Durin::Testing::StageCodeHashes(*Material->GetGameThreadShaderMap());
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
	EXPECT_EQ(Durin::Testing::StageCodeHashes(*Material->GetGameThreadShaderMap()), Expected);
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
	const auto OriginalId = Durin::Testing::StageCodeHashes(*Material->GetGameThreadShaderMap());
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
	EXPECT_EQ(Durin::Testing::StageCodeHashes(*Material->GetGameThreadShaderMap()), OriginalId);
	std::filesystem::copy_file(std::filesystem::path(FPaths::EngineDir()) / "Content/Materials/Functions/SampleNormal.dasset",
		FunctionFile, std::filesystem::copy_options::overwrite_existing);
	ASSERT_NO_FATAL_FAILURE(ReloadCaller());
	const auto ExpectedIdentity = Durin::Testing::StageCodeHashes(*Material->GetGameThreadShaderMap());
	const auto SampleCalls = GetFunctionCalls(*Material);
	ASSERT_EQ(SampleCalls.size(), 1u);
	Function = Cast<DMaterialFunction>(SampleCalls.front()->Function.Get());
	ASSERT_TRUE(Function);
	ASSERT_TRUE(SavePackage(Function->GetPackage()));
	ASSERT_NO_FATAL_FAILURE(ReloadCaller());

	EXPECT_EQ(Durin::Testing::StageCodeHashes(*Material->GetGameThreadShaderMap()), ExpectedIdentity);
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
	const auto ExpectedMap = Material->GetGameThreadShaderMap()->ShaderMapId;
	const auto ExpectedContent = Durin::Testing::StageCodeHashes(*Material->GetGameThreadShaderMap());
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
		const auto Map = Material->GetGameThreadShaderMap();
		ASSERT_TRUE(Map);
		EXPECT_EQ(Map->ShaderMapId, ExpectedMap);
		EXPECT_EQ(Durin::Testing::StageCodeHashes(*Map), ExpectedContent);
	};
	ASSERT_NO_FATAL_FAILURE(ReopenCaller());
	Function = LoadObject<DMaterialFunction>(Testing::MakePackageLeafAssetObjectPathForTests(FunctionPath));
	ASSERT_TRUE(Function);
	ASSERT_TRUE(SavePackage(Function->GetPackage()));
	ASSERT_NO_FATAL_FAILURE(ReopenCaller());

	// Disconnected defaults are persisted for editing but do not affect shader identity.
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

TEST(FMaterialFunctionCookTests, ShippedCubeSkyReopensWithTheSameShaderIdentity)
{
	using namespace Durin;
	FScopedOfflinePreparation Offline;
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
	ASSERT_TRUE(FinishMaterialCompileForTest(*Material));
	ASSERT_TRUE(Material->GetGameThreadShaderMap());
	const auto ExpectedMap = Material->GetGameThreadShaderMap()->ShaderMapId;
	const auto ExpectedContent = Durin::Testing::StageCodeHashes(*Material->GetGameThreadShaderMap());
	ASSERT_TRUE(SavePackage(Material->GetPackage()));
	ASSERT_TRUE(Testing::EnsurePackageNotResident(Path));
	Material = Load();
	ASSERT_TRUE(Material);
	ASSERT_TRUE(FinishMaterialCompileForTest(*Material));
	const auto Map = Material->GetGameThreadShaderMap();
	ASSERT_TRUE(Map);
	EXPECT_EQ(Map->ShaderMapId, ExpectedMap);
	EXPECT_EQ(Durin::Testing::StageCodeHashes(*Map), ExpectedContent);
}

#if DURIN_MATERIAL_WATER_TESTS
TEST(FMaterialFunctionCookTests, ExistingWaterFunctionReopensTheSameCaller)
{
	using namespace Durin;
	FScopedOfflinePreparation Offline;
	const auto Root = Testing::CreateTestFixtureDirectory("WaterFunctionCook");
	const auto Content = Root / "Content";
	std::filesystem::create_directories(Content / "Materials");
	std::filesystem::create_directories(Content / "Textures");
	const auto WaterMaterials = std::filesystem::path(FPaths::EngineDir()) / "Plugins/Water/Content/Materials";
	std::filesystem::copy_file(WaterMaterials / "WaterZoneSurface.dasset", Content / "Materials/WaterZoneSurface.dasset");
	std::filesystem::copy_file(WaterMaterials / "WaterTextureSurface.dasset", Content / "Materials/WaterTextureSurface.dasset");
	std::filesystem::copy_file(WaterMaterials / "WaterRiverFlowmaps.dasset", Content / "Materials/WaterRiverFlowmaps.dasset");
	std::filesystem::copy_file(WaterMaterials.parent_path() / "Textures/WaterSurfaceDetailNormal.dasset",
		Content / "Textures/WaterSurfaceDetailNormal.dasset");
	const std::array Mounts{FMountPoint{.VirtualRoot = "/Plugins/Water/", .Owner = EMountOwner::Extension,
		.Root = Content, .bAutoScan = true, .bContentWritable = true}};
	Testing::FScopedMountRegistryFixture Registry(Mounts);
	ASSERT_TRUE(Registry.IsValid()) << Registry.GetError();
	FPackagePath FunctionPath;
	ASSERT_TRUE(FPackagePath::TryCreate("/Plugins/Water/Materials/WaterZoneGerstner", FunctionPath));
	const auto WaterFunctionFile = Content / "Materials/WaterZoneGerstner.dasset";
	const auto CurrentBytes = FFileHelper::LoadFileToArray(WaterMaterials / "WaterZoneGerstner.dasset");
	ASSERT_TRUE(CurrentBytes);
	ObjectPackage::FLinkerTables WrongOwner;
	ASSERT_TRUE(ObjectPackage::ReadPackage(*CurrentBytes, {}, FunctionPath, WrongOwner));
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
	ASSERT_TRUE(FPackagePath::TryCreate("/Plugins/Water/Materials/WaterZoneSurface", MaterialPath));
	const auto CheckStoredCollection = [&](std::string_view ReferenceOwner) {
		constexpr std::string_view Owner = "Durin::DMaterialFunctionEditorOnlyData";
		const auto Bytes = FFileHelper::LoadFileToArray(Content / "Materials/WaterZoneGerstner.dasset");
		ASSERT_TRUE(Bytes);
		ObjectPackage::FLinkerTables Tables;
		ASSERT_TRUE(ObjectPackage::ReadPackage(*Bytes, {}, FunctionPath, Tables));
		const auto Record = std::ranges::find(Tables.Metadata.CustomVersions, FMaterialFunctionVersion::Guid, &FCustomVersion::Guid);
		ASSERT_NE(Record, Tables.Metadata.CustomVersions.end());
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
	EXPECT_EQ(LoadObject<DMaterialFunction>(Testing::MakePackageLeafAssetObjectPathForTests(FunctionPath), &Error), nullptr);
	ASSERT_TRUE(Error);
	EXPECT_TRUE(Error->ToString().contains("requires DMaterialFunctionInterface::EditorOnlyData")) << Error->ToString();
	EXPECT_EQ(FindResidentPackage(FunctionPath), nullptr);

	std::filesystem::copy_file(WaterMaterials / "WaterZoneGerstner.dasset", Content / "Materials/WaterZoneGerstner.dasset",
		std::filesystem::copy_options::overwrite_existing);
	ASSERT_TRUE(RefreshAssetRegistry(EAssetRegistryScanMode::FullValidation));
	ASSERT_NO_FATAL_FAILURE(CheckStoredCollection("Durin::DMaterialFunctionInterface"));
	const auto LoadMaterial = [&] { return LoadObject<DMaterial>(Testing::MakePackageLeafAssetObjectPathForTests(MaterialPath)); };
	auto* Material = LoadMaterial();
	ASSERT_TRUE(Material);
	const auto RootCall = [](const DMaterial& Mat, EMaterialProperty Property) {
		const auto* Input = Mat.GetExpressionInputForProperty(Property);
		return Input ? Cast<DMaterialExpressionFunctionCall>(Input->Expression.Get()) : nullptr;
	};
	ASSERT_EQ(GetFunctionCalls(*Material).size(), 3u);
	auto* Waves = RootCall(*Material, EMaterialProperty::MP_WorldPositionOffset);
	auto* River = RootCall(*Material, EMaterialProperty::MP_Normal);
	ASSERT_TRUE(River);
	ASSERT_TRUE(River->GetInput(0));
	auto* Detail = Cast<DMaterialExpressionFunctionCall>(River->GetInput(0)->Expression.Get());
	ASSERT_TRUE(Waves && Detail);
	auto* Function = Cast<DMaterialFunction>(Waves->Function.Get());
	ASSERT_TRUE(Function);
	FPackagePath DetailPath, RiverPath;
	ASSERT_TRUE(FPackagePath::TryCreate("/Plugins/Water/Materials/WaterRiverFlowmaps", RiverPath));
	auto* RiverFunction = Cast<DMaterialFunction>(River->Function.Get());
	ASSERT_TRUE(RiverFunction);
	ASSERT_TRUE(FPackagePath::TryCreate("/Plugins/Water/Materials/WaterTextureSurface", DetailPath));
	auto* DetailFunction = Cast<DMaterialFunction>(Detail->Function.Get());
	ASSERT_TRUE(DetailFunction);
	const auto Signature = Function->GetFunctionSignature();
	ASSERT_TRUE(FinishMaterialCompileForTest(*Material));
	ASSERT_TRUE(Material->GetGameThreadShaderMap());
	const auto Expected = Durin::Testing::StageCodeHashes(*Material->GetGameThreadShaderMap());
	const auto CheckWaterRoots = [&](const DMaterial& Mat) {
		const auto Roots = Mat.CaptureRootInputs();
		const auto& Refraction = Roots.Get(EMaterialProperty::MP_Refraction);
		EXPECT_TRUE(Refraction.UseConstant);
		EXPECT_EQ(Refraction.Constant, std::vector{1.035f});
		const auto* Displacement = Mat.GetExpressionInputForProperty(EMaterialProperty::MP_WorldPositionOffset);
		const auto* Normal = Mat.GetExpressionInputForProperty(EMaterialProperty::MP_Normal);
		ASSERT_TRUE(Displacement && Normal);
		ASSERT_EQ(Detail->Function.Get(), LoadObject<DMaterialFunction>(Testing::MakePackageLeafAssetObjectPathForTests(DetailPath)));
		const auto* Base = Detail->GetInput(0);
		ASSERT_TRUE(Base);
		EXPECT_EQ(Base->Expression.Get(), Waves);
		ASSERT_EQ(Signature.Outputs.size(), 2u);
		EXPECT_EQ(Displacement->GetOutputId(), Signature.Outputs[0].Id);
		EXPECT_EQ(Base->GetOutputId(), Signature.Outputs[1].Id);
		ASSERT_TRUE(River->GetInput(0));
		EXPECT_GE(Detail->FindOutputBindingIndex(River->GetInput(0)->GetOutputId()), 0);
		ASSERT_EQ(River->Function.Get(), LoadObject<DMaterialFunction>(Testing::MakePackageLeafAssetObjectPathForTests(RiverPath)));
		EXPECT_GE(River->FindOutputBindingIndex(Normal->GetOutputId()), 0);
	};
	ASSERT_NO_FATAL_FAILURE(CheckWaterRoots(*Material));
	ASSERT_TRUE(SavePackage(Material->GetPackage()));
	ASSERT_TRUE(SavePackage(Function->GetPackage()));
	ASSERT_TRUE(SavePackage(DetailFunction->GetPackage()));
	ASSERT_TRUE(SavePackage(RiverFunction->GetPackage()));
	ASSERT_NO_FATAL_FAILURE(CheckStoredCollection("Durin::DMaterialFunctionInterface"));
	ASSERT_TRUE(Testing::EnsurePackageNotResident(MaterialPath));
	ASSERT_TRUE(Testing::EnsurePackageNotResident(DetailPath));
	ASSERT_TRUE(Testing::EnsurePackageNotResident(RiverPath));
	ASSERT_TRUE(Testing::EnsurePackageNotResident(FunctionPath));
	Material = LoadMaterial();
	ASSERT_TRUE(Material);
	ASSERT_EQ(GetFunctionCalls(*Material).size(), 3u);
	Waves = RootCall(*Material, EMaterialProperty::MP_WorldPositionOffset);
	River = RootCall(*Material, EMaterialProperty::MP_Normal);
	ASSERT_TRUE(River);
	ASSERT_TRUE(River->GetInput(0));
	RiverFunction = Cast<DMaterialFunction>(River->Function.Get());
	ASSERT_TRUE(RiverFunction);
	Detail = Cast<DMaterialExpressionFunctionCall>(River->GetInput(0)->Expression.Get());
	ASSERT_TRUE(Waves && Detail);
	Function = Cast<DMaterialFunction>(Waves->Function.Get());
	DetailFunction = Cast<DMaterialFunction>(Detail->Function.Get());
	ASSERT_TRUE(DetailFunction);
	ASSERT_TRUE(Function);
	EXPECT_EQ(Function, LoadObject<DMaterialFunction>(Testing::MakePackageLeafAssetObjectPathForTests(FunctionPath)));
	EXPECT_EQ(Function->GetFunctionSignature(), Signature);
	ASSERT_NO_FATAL_FAILURE(CheckWaterRoots(*Material));
	ASSERT_TRUE(FinishMaterialCompileForTest(*Material));
	ASSERT_TRUE(Material->GetGameThreadShaderMap());
	EXPECT_EQ(Durin::Testing::StageCodeHashes(*Material->GetGameThreadShaderMap()), Expected);
}
#endif
