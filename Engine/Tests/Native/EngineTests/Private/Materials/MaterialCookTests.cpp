#include "Actors/CameraActor.h"
#include "Actors/PostProcessVolume.h"
#include "Components/CameraComponent.h"
#include "Engine/Level.h"
#include "Engine/World.h"
#include "PostProcessFadeTestSupport.h"
#include "NativePackageTestSupport.h"
#include "CustomVisualizationTestSupport.h"
#include "Misc/Paths.h"
#include "Asset/Cook.h"
#include "Asset/Asset.h"
#include "Asset/OfflinePreparation.h"
#include "Asset/Load.h"
#include "Asset/PackageCollection.h"
#include "DObject/Package.h"
#include "DObject/StrongObjectPtr.h"
#include "Image/ImageEncoder.h"
#include "Modules/ModuleManager.h"
#include "NativePackageUnloadTestSupport.h"
#include "SceneImportTaskTestSupport.h"
#include "Texture/Texture2D.h"
#include "Materials/Material.h"
#include "Materials/MaterialFunction.h"
#include "Materials/MaterialExpressionFunctionCall.h"
#include "Materials/MaterialExpressionFunctionIO.h"
#include "Materials/MaterialParameterCollection.h"
#include "Materials/MaterialExpressionCollectionParameter.h"
#include "Materials/MaterialInstance.h"
#include "Shader/ShaderCookedLibrary.h"
#include "Misc/TargetIdentity.h"
#include "../../../MaterialTestGraph.h"
#include "Materials/MaterialExpressionSwitch.h"
#include "Misc/FileHelper.h"
#include "Misc/MountPathTestSupport.h"
#include "NativeAssetRuntimeTestSupport.h"
#include "NativeDObjectTestSupport.h"
#include "NativeTestSupport.h"
#include "AssetRegistry/Scan.h"
#include <gtest/gtest.h>

TEST(FMaterialCookTests, StaticSwitchAndTextureOverridesCookWithTheirDependencies)
{
	using namespace Durin;
	const auto Root = Testing::CreateTestFixtureDirectory("MaterialCookVariants");
	const auto Content = Root / "Authored";
	std::filesystem::create_directories(Content);
	std::filesystem::create_directories(Root / "Engine" / "Materials");
	const std::array Mounts{FMountPoint{.VirtualRoot = "/MaterialTests/", .Owner = EMountOwner::Test,
		.Root = Content, .bAutoScan = true, .bContentWritable = true},
		FMountPoint{.VirtualRoot = "/Engine/", .Owner = EMountOwner::Engine,
			.Root = Root / "Engine", .bAutoScan = true, .bContentWritable = true}};
	Testing::FScopedMountRegistryFixture Registry(Mounts);
	ASSERT_TRUE(Registry.IsValid());
	FPackagePath BasePath, InstancePath, TextureInstancePath;
	ASSERT_TRUE(FPackagePath::TryCreate("/MaterialTests/Base", BasePath));
	ASSERT_TRUE(FPackagePath::TryCreate("/MaterialTests/Instance", InstancePath));
	ASSERT_TRUE(FPackagePath::TryCreate("/MaterialTests/TextureInstance", TextureInstancePath));
	DTexture2D* Red{};
	DTexture2D* Blue{};
	// Both variants have the same image. At U=1.255 point wrap selects red,
	// linear wrap blends green and red, and clamp reaches the blue edge.
	FByteBuffer Pixels(16 * 16 * 4);
	for (uint32 Pixel = 0; Pixel < 16 * 16; ++Pixel)
	{
		const auto X = Pixel % 16;
		Pixels[Pixel * 4 + (X < 4 ? 1 : X < 12 ? 0 : 2)] = std::byte{255};
		Pixels[Pixel * 4 + 3] = std::byte{255};
	}
	FByteBuffer Png;
	ASSERT_TRUE(Image::EncodeRgba8Png(Pixels, 16, 16, Png));
	ASSERT_TRUE(FFileHelper::SaveArrayToFile(Png, Content / "Red.png"));
	const auto Data = std::filesystem::path(DURIN_TEST_DATA_DIR) / "StaticModelMaterials";
	std::filesystem::copy_file(Data / "Triangle.bin", Content / "Triangle.bin");
	auto Scene = FFileHelper::LoadFileToString(Data / "SharedImageUsage.gltf");
	ASSERT_TRUE(Scene);
	const auto Materials = Scene->find(R"("materials":)");
	ASSERT_NE(Materials, std::string::npos);
	Scene->replace(Materials, std::string::npos, R"("materials":[
		{"name":"Clamp","pbrMetallicRoughness":{"baseColorTexture":{"index":0}}},
		{"name":"Wrap","pbrMetallicRoughness":{"baseColorTexture":{"index":1}}},{}],
		"images":[{"uri":"Red.png"}],
		"samplers":[{"minFilter":9984,"magFilter":9728,"wrapS":33071},{"minFilter":9984,"magFilter":9728}],
		"textures":[{"source":0,"sampler":0},{"source":0,"sampler":1}]})");
	const auto Source = Content / "Sampling.gltf";
	ASSERT_TRUE(FFileHelper::SaveArrayToFile(std::as_bytes(std::span(*Scene)), Source));
	FModuleManager::Get().LoadModuleChecked("AssetForgeBuiltins");
	ASSERT_TRUE(RefreshAssetRegistry());
	FPackagePath Destination;
	ASSERT_TRUE(FPackagePath::TryCreate("/MaterialTests/Imported", Destination));
	const auto Import = Testing::ImportSceneForTest(Source.generic_string(), Destination,
		FStaticMeshImportSettings::MakeDurin(), {.bCreateMeshes = false});
	ASSERT_TRUE(Import) << Import.Message;
	for (const auto& Item : Import.Outputs)
	{
		auto* Package = FindResidentPackage(Item.AssetPath);
		ASSERT_TRUE(Package);
		ASSERT_TRUE(SavePackage(Package));
	}
	for (const std::string_view Class : {"Durin::DMaterial", "Durin::DTexture2D"})
		for (const auto& Item : Import.Outputs)
			if (Item.AssetClassName == Class && FindResidentPackage(Item.AssetPath))
				ASSERT_TRUE(UnloadPackage(Item.AssetPath));
	CollectGarbage(EObjectFlags::Standalone);
	FScopedOfflinePreparation Offline;
	for (const auto& Item : Import.Outputs)
	{
		if (Item.Role != "Texture2D.BaseColor") continue;
		auto* Texture = LoadObject<DTexture2D>(Testing::MakePackageLeafAssetObjectPathForTests(Item.AssetPath));
		ASSERT_TRUE(Texture);
		EXPECT_EQ(Texture->Filter, ETextureFilter::Nearest);
		if (Texture->AddressX == ETextureAddress::Clamp) Blue = Texture;
		if (Texture->AddressX == ETextureAddress::Wrap) Red = Texture;
	}
	ASSERT_TRUE(Red && Blue && Red != Blue);
	DMaterial* Base{};
	DMaterialInstanceConstant* Instance{};
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(BasePath, Base));
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(InstancePath, Instance));
	DMaterialInstanceConstant* TextureInstance{};
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(TextureInstancePath, TextureInstance));
	Testing::FMaterialTestGraph Graph;
	Graph.Config.Properties.ShadingModel = EMaterialShadingModel::DefaultLit;
	Graph.Config.Properties.bTwoSided = true;
	auto* Selector = Graph.Add<DMaterialExpressionStaticBool>();
	Selector->DeclarationId = FGuid::NewGuid();
	Selector->Name = "SampleTint";
	auto* Switch = Graph.Add<DMaterialExpressionStaticSwitch>();
	Switch->Condition = {Selector};
	const FMaterialParameterInfo Tint{.Name = "HalfRoughness"};
	// Only the nested function owns the sampled texture and the shared numeric default.
	FPackagePath DetailPath, WrapperPath;
	ASSERT_TRUE(FPackagePath::TryCreate("/MaterialTests/Detail", DetailPath));
	ASSERT_TRUE(FPackagePath::TryCreate("/MaterialTests/Wrapper", WrapperPath));
	DMaterialFunction* Detail{};
	DMaterialFunction* Wrapper{};
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(DetailPath, Detail));
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(WrapperPath, Wrapper));
	Testing::FMaterialTestGraph Body;
	auto* Sample = Body.Parameter<DMaterialExpressionTextureSampleParameter2D>(Tint.Name);
	Sample->DefaultValue = FMaterialParameterValue::MakeTexture(Red).GetTexture();
	Sample->UV.SetConstant({1.255f, 0.5f});
	auto* Half = Body.Parameter("HalfRoughness");
	Half->DefaultValue = .125f;
	auto* RGB = Body.Add<DMaterialExpressionFunctionOutput>();
	RGB->Port = {.Id = FGuid::NewGuid(), .Type = EMaterialProgramValueType::Float3, .Name = "RGB"};
	RGB->Source = {Sample, 1};
	auto* Scalar = Body.Add<DMaterialExpressionFunctionOutput>();
	Scalar->Port = {.Id = FGuid::NewGuid(), .Type = EMaterialProgramValueType::Float, .Name = "Half", .DisplayOrder = 1};
	Scalar->Source = {Half};
	ASSERT_TRUE(Detail->SetFunctionExpressions(std::array<DMaterialExpression*, 4>{Sample, Half, RGB, Scalar}));
	ASSERT_TRUE(SavePackage(Detail->GetPackage()));
	auto* Nested = Body.Add<DMaterialExpressionFunctionCall>();
	ASSERT_TRUE(Nested->SetMaterialFunction(Detail));
	auto* ColorOutput = Body.Add<DMaterialExpressionFunctionOutput>();
	ColorOutput->Port = RGB->Port;
	ColorOutput->Port.Id = FGuid::NewGuid();
	ColorOutput->Source = {Nested, 0, RGB->Port.Id};
	auto* HalfOutput = Body.Add<DMaterialExpressionFunctionOutput>();
	HalfOutput->Port = Scalar->Port;
	HalfOutput->Port.Id = FGuid::NewGuid();
	HalfOutput->Source = {Nested, 0, Scalar->Port.Id};
	const auto Wrapped = Wrapper->SetFunctionExpressions(std::array<DMaterialExpression*, 3>{Nested, ColorOutput, HalfOutput});
	ASSERT_TRUE(Wrapped) << FormatMaterialProgramDiagnostics(Wrapped.Diagnostics);
	ASSERT_TRUE(SavePackage(Wrapper->GetPackage()));
	auto* Call = Graph.Add<DMaterialExpressionFunctionCall>();
	ASSERT_TRUE(Call->SetMaterialFunction(Wrapper));
	Switch->FalseValue.SetConstant({-1, 1, 0});
	Switch->TrueValue.SetConstant({0, 0, 0});
	auto* Color = Graph.Add<DMaterialExpressionAdd>();
	Color->B = {Switch};
	Color->A = {Call, 0, ColorOutput->Port.Id};
	auto* Quality = Graph.Add<DMaterialExpressionQualitySwitch>();
	auto* LowScale = Graph.Parameter("LowGain");
	LowScale->DefaultValue = 1.f;
	auto* LowColor = Graph.Add<DMaterialExpressionMultiply>();
	LowColor->B = {LowScale};
	LowColor->A = {Call, 0, ColorOutput->Port.Id};
	Quality->Low = {LowColor};
	Graph.Outputs.Get(EMaterialProperty::MP_BaseColor) = {Quality};
	FPackagePath CollectionPath;
	ASSERT_TRUE(FPackagePath::TryCreate("/MaterialTests/Defaults", CollectionPath));
	DMaterialParameterCollection* Defaults{};
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(CollectionPath, Defaults));
	const FMaterialParameterCollectionDeclaration Normal{.Id = FGuid::NewGuid(), .Name = FName("DefaultNormal"),
		.Type = EMaterialParameterType::Vector, .DefaultValue = FVector4(0.8, 0, 0.6, 0)};
	ASSERT_TRUE(Defaults->SetDeclarations(std::array{Normal}));
	ASSERT_TRUE(SavePackage(Defaults->GetPackage()));
	auto* Read = Graph.Add<DMaterialExpressionCollectionParameter>();
	Read->Collection = Defaults;
	Read->ParameterId = Normal.Id;
	Graph.Outputs.Get(EMaterialProperty::MP_Normal).Connection.Connect(0, Read);
	auto* Roughness = Graph.Add<DMaterialExpressionAdd>();
	Roughness->A = {Call, 0, HalfOutput->Port.Id};
	Roughness->B = {Call, 0, HalfOutput->Port.Id};
	Graph.Outputs.Get(EMaterialProperty::MP_Roughness) = {Roughness};
	// Only High consumes the computed gain.
	auto* Gain = Graph.Binary<DMaterialExpressionAdd>(Roughness, Roughness);
	auto* Scaled = Graph.Binary<DMaterialExpressionMultiply>(Color, Gain);
	Quality->High = {Scaled};
	Quality->DefaultValue.Connection = {Scaled};
	const auto Applied = Graph.ApplyTo(*Base);
	ASSERT_TRUE(Applied) << FormatMaterialProgramDiagnostics(Applied.Diagnostics);
	ASSERT_TRUE(Instance->SetParentEditorOnly(Base));
	ASSERT_TRUE(TextureInstance->SetParentEditorOnly(Instance));
	const auto Override = TextureInstance->SetTextureParameterValue(Tint.Name, Blue);
	ASSERT_TRUE(Override) << Override.error();
	ASSERT_TRUE(SavePackage(TextureInstance->GetPackage()));
	ASSERT_TRUE(SavePackage(Base->GetPackage()));
	ASSERT_TRUE(SavePackage(Instance->GetPackage()));

	const auto Platform = GetHostCookPlatform();
	const auto* Export = std::getenv("DURIN_MATERIAL_GAME_CORPUS_DIR");
	const auto Output = (Export ? std::filesystem::absolute(Export) : Root) / "Cooked";
	ASSERT_TRUE(RefreshAssetRegistry(EAssetRegistryScanMode::FullValidation));
	const FCookRequest Request{.OutputRoot = Output, .TargetPlatform = Platform,
		.TargetProfile = ECookTargetProfile::Game, .ExplicitRoots = {TextureInstancePath}};
	FCookRunResult Result;
	ASSERT_TRUE(FCookCoordinator().Run(Request, Result)) << FormatCookRunError(Result);
	ASSERT_EQ(Result.Packages.size(), 6u);

	// Changing just a nested default leaves shader identity stable but changes the cooked base.
	auto* Stored = Cast<DMaterialExpressionScalarParameter>(FindMaterialExpression(Detail->GetExpressionCollection().Expressions, Half->Id));
	ASSERT_TRUE(Stored);
	ASSERT_TRUE(Stored->SetParameterValue("HalfRoughness", FMaterialParameterMetadata{.Value = FMaterialParameterValue::MakeScalar(.25f)},
		EMaterialExpressionSetParameterValueFlags::SendPostEditChangeProperty));
	ASSERT_TRUE(SavePackage(Detail->GetPackage()));
	ASSERT_TRUE(RefreshAssetRegistry(EAssetRegistryScanMode::FullValidation));
	ASSERT_TRUE(FCookCoordinator().Run(Request, Result)) << FormatCookRunError(Result);
	const auto Recooked = std::ranges::find_if(Result.Packages, [&](const auto& Package) { return Package.PackagePath == BasePath; });
	ASSERT_NE(Recooked, Result.Packages.end());
	EXPECT_EQ(Recooked->Status, ECookPackageStatus::Captured);

	std::vector<uint64> StoredSizes;
	const auto CheckStoredProgram = [&](const FPackagePath& Path, bool Expected) {
		ObjectPackage::FLinkerTables Package;
		const auto File = Output / "Content" / (Path.ToString().substr(1) + ".dasset");
		ASSERT_TRUE(Testing::ReadTestLinker(File, Path, Package)) << File;
		for (const auto& Export : Package.Exports)
			EXPECT_FALSE(Export.ClassName.contains("MaterialExpression") || Export.ClassName.contains("EditorOnlyData")) << Export.ClassName;
		for (const auto& Import : Package.Imports)
			EXPECT_FALSE(Import.ClassName.contains("MaterialExpression")) << Import.ClassName;
		const auto* Field = Durin::Testing::FindTestTag(Package, "ProgramData");
		ASSERT_TRUE(Field);
		StoredSizes.push_back(Field->Value.Bytes.size());
		EXPECT_EQ(!Field->Value.Bytes.empty(), Expected) << File;
	};
	ASSERT_NO_FATAL_FAILURE(CheckStoredProgram(BasePath, true));
	ASSERT_NO_FATAL_FAILURE(CheckStoredProgram(InstancePath, false));
	ASSERT_NO_FATAL_FAILURE(CheckStoredProgram(TextureInstancePath, false));

	const auto ExportReplay = [&](const char* Name) {
		if (!Export) return;
		std::filesystem::copy(Output, Output.parent_path() / Name,
			std::filesystem::copy_options::recursive | std::filesystem::copy_options::overwrite_existing);
	};

	const auto CookInstances = [&](bool OwnTwoSidedResources) {
		ASSERT_TRUE(SavePackage(Instance->GetPackage()));
		ASSERT_TRUE(RefreshAssetRegistry(EAssetRegistryScanMode::FullValidation));
		ASSERT_TRUE(FCookCoordinator().Run(Request, Result)) << FormatCookRunError(Result);
		ASSERT_EQ(Result.Packages.size(), 6u);
		const auto BasePackage = std::ranges::find_if(Result.Packages, [&](const auto& Package) { return Package.PackagePath == BasePath; });
		ASSERT_NE(BasePackage, Result.Packages.end());
		EXPECT_EQ(BasePackage->Status, ECookPackageStatus::CookHit);
		ASSERT_NO_FATAL_FAILURE(CheckStoredProgram(BasePath, true));
		ASSERT_NO_FATAL_FAILURE(CheckStoredProgram(InstancePath, OwnTwoSidedResources));
		ASSERT_NO_FATAL_FAILURE(CheckStoredProgram(TextureInstancePath, OwnTwoSidedResources));
	};
	FMaterialPropertyOverrides NoDepthWrite;
	NoDepthWrite.bOverrideDepthWritePolicy = true;
	NoDepthWrite.Values.DepthWritePolicy = EMaterialDepthWritePolicy::Disabled;
	ASSERT_TRUE(Instance->SetPropertyOverrides(NoDepthWrite));
	FMaterialPropertyOverrides RearProbe;
	RearProbe.bOverrideBlendMode = true;
	RearProbe.Values.BlendMode = EMaterialBlendMode::Translucent;
	ASSERT_TRUE(TextureInstance->SetPropertyOverrides(RearProbe));
	ASSERT_TRUE(SavePackage(Instance->GetPackage()));
	ASSERT_TRUE(SavePackage(TextureInstance->GetPackage()));
	ASSERT_TRUE(RefreshAssetRegistry(EAssetRegistryScanMode::FullValidation));
	ASSERT_TRUE(FCookCoordinator().Run(Request, Result)) << FormatCookRunError(Result);
	ASSERT_NO_FATAL_FAILURE(CheckStoredProgram(BasePath, true));
	ASSERT_NO_FATAL_FAILURE(CheckStoredProgram(InstancePath, false));
	ASSERT_NO_FATAL_FAILURE(CheckStoredProgram(TextureInstancePath, true));
	ASSERT_NO_FATAL_FAILURE(ExportReplay("NoDepthWrite"));
	ASSERT_TRUE(TextureInstance->SetPropertyOverrides({}));
	ASSERT_TRUE(SavePackage(TextureInstance->GetPackage()));

	FMaterialPropertyOverrides Overrides;
	Overrides.bOverrideTwoSided = true;
	Overrides.Values.bTwoSided = false;
	ASSERT_TRUE(Instance->SetPropertyOverrides(Overrides));
	FMaterialPropertyOverrides LeafOverrides;
	LeafOverrides.bOverrideTwoSided = true;
	LeafOverrides.Values.bTwoSided = true;
	ASSERT_TRUE(TextureInstance->SetPropertyOverrides(LeafOverrides));
	ASSERT_TRUE(SavePackage(TextureInstance->GetPackage()));
	ASSERT_NO_FATAL_FAILURE(CookInstances(true));
	const auto LibraryPath = Output / "Content" / ShaderCookedLibraryRelativePath;
	const auto BeforeHits = FFileHelper::LoadFileToArray(LibraryPath);
	ASSERT_TRUE(BeforeHits);
	ASSERT_TRUE(FCookCoordinator().Run(Request, Result)) << FormatCookRunError(Result);
	ASSERT_EQ(Result.Packages.size(), 6u);
	for (const auto& Package : Result.Packages) ASSERT_EQ(Package.Status, ECookPackageStatus::CookHit);
	const auto AfterHits = FFileHelper::LoadFileToArray(LibraryPath);
	ASSERT_TRUE(AfterHits);
	EXPECT_EQ(*AfterHits, *BeforeHits);

	FShaderCookedLibrary Library;
	ASSERT_TRUE(FShaderCookedLibrary::Open(LibraryPath, ToShaderTargetPlatform(Platform).value(), EShaderTargetProfile::Game, {}, Library));
	const auto StateBytes = FFileHelper::LoadFileToArray(Output / "Metadata/CookState.bin");
	ASSERT_TRUE(StateBytes);
	FCookState State;
	const auto PublishedManifest = FFileHelper::LoadFileToArray(Output / "CookManifest.bin");
	ASSERT_TRUE(PublishedManifest);
	ASSERT_TRUE(DecodeCookState(*StateBytes, FXxHash128::HashBuffer(*PublishedManifest), State));
	FCookManifest Manifest;
	ASSERT_TRUE(DecodeCookManifest(*PublishedManifest, Manifest));
	std::set<FXxHash128> ReferencedCode;
	std::map<std::string, std::vector<FXxHash128>> PackageHashes;
	for (const auto& Entry : State.Entries)
	{
		const auto& Hashes = Entry.MaterialShaderHashes;
		if (Hashes.empty()) continue;
		PackageHashes.emplace(Entry.VirtualPackagePath, Hashes);
		ReferencedCode.insert(Hashes.begin(), Hashes.end());
		const auto Header = FFileHelper::LoadFileToArray(Output / "Content" / (Entry.VirtualPackagePath.substr(1) + ".dasset"));
		ASSERT_TRUE(Header);
		FByteBuffer Bulk;
		const auto BulkPath = CookLayout::Prefix + Entry.VirtualPackagePath.substr(1) + ".dbulk";
		if (std::ranges::contains(Manifest.Entries, BulkPath, &FCookManifestEntry::RelativePath))
		{
			auto Bytes = FFileHelper::LoadFileToArray(Output / BulkPath);
			ASSERT_TRUE(Bytes);
			Bulk = std::move(*Bytes);
		}
		for (auto Hash : Hashes)
		{
			const auto Code = Library.LoadShaderCode(Hash);
			ASSERT_FALSE(Code.IsEmpty());
			EXPECT_EQ(FXxHash128::HashBuffer(Code), Hash);
			EXPECT_TRUE(std::ranges::search(*Header, Code.GetBytes()).empty());
			EXPECT_TRUE(std::ranges::search(Bulk, Code.GetBytes()).empty());
		}
	}
	ASSERT_EQ(PackageHashes.size(), 3u);
	EXPECT_EQ(PackageHashes.at(BasePath.ToString()), PackageHashes.at(TextureInstancePath.ToString()));
	EXPECT_NE(PackageHashes.at(BasePath.ToString()), PackageHashes.at(InstancePath.ToString()));
	uint64 MaterialCodeBytes = 0;
	for (const auto& Hash : ReferencedCode) MaterialCodeBytes += Library.LoadShaderCode(Hash).size();
	std::cout << "[MaterialCook] library_after_hits_bytes=" << AfterHits->size()
		<< " material_hashes=" << ReferencedCode.size() << " material_code_bytes=" << MaterialCodeBytes << "\n";
	ASSERT_NO_FATAL_FAILURE(ExportReplay("SingleSided"));
	if (Export)
	{
		// Damage the published base material code across all configurations.
		const auto& BaseStages = PackageHashes.at(BasePath.ToString());
		FMaterialShaderCodeTable Remaining;
		for (auto Hash : ReferencedCode)
			if (!std::ranges::contains(BaseStages, Hash)) Remaining.emplace(Hash, Library.LoadShaderCode(Hash));
		FByteBuffer MissingStage;
		const auto Built = BuildCookedShaderLibrary(ToShaderTargetPlatform(Platform).value(),
			EShaderTargetProfile::Game, MissingStage, {}, Remaining);
		ASSERT_TRUE(Built) << Built.Error;
		ASSERT_TRUE(FFileHelper::SaveArrayToFile(MissingStage, Output.parent_path() / "MissingStage" / ShaderCookedLibraryRelativePath));

		auto CorruptStage = *AfterHits;
		for (auto Hash : BaseStages)
		{
			const auto Stage = Library.LoadShaderCode(Hash);
			ASSERT_FALSE(Stage.IsEmpty());
			const auto Range = std::ranges::search(*AfterHits, Stage.GetBytes());
			ASSERT_FALSE(Range.empty());
			CorruptStage[Range.begin() - AfterHits->begin()] = *Range.begin() ^ std::byte{1};
		}
		ASSERT_TRUE(FFileHelper::SaveArrayToFile(CorruptStage, Output.parent_path() / "CorruptStage" / ShaderCookedLibraryRelativePath));
	}

	// Losing the auxiliary output must invalidate hits that depend on it.
	Library = {};
	ASSERT_TRUE(FFileHelper::SaveArrayToFile({}, LibraryPath));
	ASSERT_TRUE(FCookCoordinator().Run(Request, Result)) << FormatCookRunError(Result);
	for (const auto& Package : Result.Packages)
		EXPECT_EQ(Package.Status, PackageHashes.contains(Package.PackagePath.ToString())
			? ECookPackageStatus::Captured : ECookPackageStatus::CookHit);
	const auto Repaired = FFileHelper::LoadFileToArray(LibraryPath);
	ASSERT_TRUE(Repaired);
	EXPECT_EQ(*Repaired, *AfterHits);

	// An explicit equal blend mode and an inactive mask threshold keep the opaque permutation.
	Overrides.bOverrideBlendMode = true;
	Overrides.Values.BlendMode = EMaterialBlendMode::Opaque;
	Overrides.bOverrideOpacityMaskThreshold = true;
	Overrides.Values.OpacityMaskThreshold = 0.6f;
	ASSERT_TRUE(Instance->SetPropertyOverrides(Overrides));
	ASSERT_NO_FATAL_FAILURE(CookInstances(true));

	Overrides.bOverrideTwoSided = false;
	Overrides.Values.BlendMode = EMaterialBlendMode::Masked;
	ASSERT_TRUE(Instance->SetPropertyOverrides(Overrides));
	// Match the immediate parent, whose masked permutation differs from the opaque root.
	ASSERT_TRUE(TextureInstance->SetPropertyOverrides(Overrides));
	ASSERT_TRUE(SavePackage(Instance->GetPackage()));
	ASSERT_TRUE(SavePackage(TextureInstance->GetPackage()));
	ASSERT_TRUE(RefreshAssetRegistry(EAssetRegistryScanMode::FullValidation));
	ASSERT_TRUE(FCookCoordinator().Run(Request, Result)) << FormatCookRunError(Result);
	ASSERT_NO_FATAL_FAILURE(CheckStoredProgram(InstancePath, true));
	ASSERT_NO_FATAL_FAILURE(CheckStoredProgram(TextureInstancePath, false));
	ASSERT_NO_FATAL_FAILURE(ExportReplay("Masked"));

	ASSERT_TRUE(TextureInstance->SetPropertyOverrides({}));
	ASSERT_TRUE(SavePackage(TextureInstance->GetPackage()));
	ASSERT_TRUE(Instance->SetPropertyOverrides({}));
	ASSERT_TRUE(Instance->SetStaticBoolOverrideByInfo({.Name = "SampleTint"}, true));
	ASSERT_TRUE(SavePackage(Instance->GetPackage()));
	ASSERT_TRUE(RefreshAssetRegistry(EAssetRegistryScanMode::FullValidation));
	ASSERT_TRUE(FCookCoordinator().Run(Request, Result)) << FormatCookRunError(Result);
	ASSERT_EQ(Result.Packages.size(), 6u);
	for (const auto& Package : Result.Packages)
	{
		EXPECT_EQ(Package.Status, (Package.PackagePath == InstancePath || Package.PackagePath == TextureInstancePath) ? ECookPackageStatus::Captured : ECookPackageStatus::CookHit)
			<< Package.PackagePath.ToString();
	}

	ASSERT_NO_FATAL_FAILURE(CheckStoredProgram(InstancePath, true));
	ASSERT_NO_FATAL_FAILURE(CheckStoredProgram(TextureInstancePath, false));

	ASSERT_NO_FATAL_FAILURE(ExportReplay("Enabled"));

	ASSERT_TRUE(Instance->SetParameterValueByInfo(Tint,
		FMaterialParameterValue::MakeTexture(Red, ESamplerSourceMode::SharedClamp)));
	ASSERT_TRUE(TextureInstance->SetParameterValueByInfo(Tint,
		FMaterialParameterValue::MakeTexture(Blue, ESamplerSourceMode::SharedWrap)));
	ASSERT_TRUE(SavePackage(Instance->GetPackage()));
	ASSERT_TRUE(SavePackage(TextureInstance->GetPackage()));
	ASSERT_TRUE(RefreshAssetRegistry(EAssetRegistryScanMode::FullValidation));
	ASSERT_TRUE(FCookCoordinator().Run(Request, Result)) << FormatCookRunError(Result);
	ASSERT_NO_FATAL_FAILURE(ExportReplay("Shared"));
	ASSERT_TRUE(Instance->ClearParameterValueByInfo(EMaterialParameterType::Texture, Tint));
	ASSERT_TRUE(TextureInstance->SetParameterValueByInfo(Tint, FMaterialParameterValue::MakeTexture(Blue)));
	ASSERT_TRUE(SavePackage(TextureInstance->GetPackage()));

	ASSERT_TRUE(Instance->SetStaticBoolOverrideByInfo({.Name = "SampleTint"}, true, false));
	ASSERT_NO_FATAL_FAILURE(CookInstances(false));
	ASSERT_NO_FATAL_FAILURE(ExportReplay("Disabled"));

	ASSERT_TRUE(Instance->ClearStaticBoolOverrideByInfo({.Name = "SampleTint"}));
	ASSERT_NO_FATAL_FAILURE(CookInstances(false));

	ASSERT_TRUE(FCookCoordinator().Run(Request, Result)) << FormatCookRunError(Result);
	ASSERT_EQ(Result.Packages.size(), 6u);
	for (const auto& Package : Result.Packages) EXPECT_EQ(Package.Status, ECookPackageStatus::CookHit);
	std::cout << "[MaterialCook] stored_program_bytes=";
	for (auto Size : StoredSizes) std::cout << " " << Size;
	std::cout << "\n";
	// The final replay boots the default surface from the same package and shader library as the instances.
	FPackagePath DefaultPath;
	ASSERT_TRUE(FPackagePath::TryCreate(DMaterial::DefaultMaterialPackagePath, DefaultPath));
	DMaterial* Default = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(DefaultPath, Default));
	ASSERT_TRUE(SavePackage(Default->GetPackage()));
	ASSERT_TRUE(RefreshAssetRegistry(EAssetRegistryScanMode::FullValidation));
	FPackagePath EffectPath;
	ASSERT_TRUE(FPackagePath::TryCreate("/MaterialTests/PostProcess", EffectPath));
	DMaterial* Effect = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(EffectPath, Effect));
	FMaterialConfiguration Config{.Domain = EMaterialDomain::PostProcess};
	Config.Properties.ShadingModel = EMaterialShadingModel::Unlit;
	Config.Properties.BlendableLocation = EBlendableLocation::BL_ReplacingTonemapper;
	Config.Properties.BlendablePriority = -17;
	Config.Properties.bBlendableOutputAlpha = true;
	Config.Properties.bIsBlendable = false;
	ASSERT_TRUE(Effect->SetMaterialConfiguration(Config));
	FMaterialRootInputs Inputs;
	Inputs.Get(EMaterialProperty::MP_Opacity).SetConstant({.375f});
	ASSERT_TRUE(Effect->SetMaterialExpressions({}, Inputs));
	ASSERT_TRUE(SavePackage(Effect->GetPackage()));
	FPackagePath MapPath, FadePath;
	ASSERT_TRUE(FPackagePath::TryCreate("/MaterialTests/Volumes", MapPath));
	ASSERT_TRUE(FPackagePath::TryCreate("/MaterialTests/Fade", FadePath));
	DWorld* Map = nullptr;
	DMaterial* Fade = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(MapPath, Map));
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(FadePath, Fade));
	ASSERT_NO_FATAL_FAILURE(Tests::BuildFadeMaterial(Fade));
	ASSERT_TRUE(SavePackage(Fade->GetPackage()));
	auto* Level = Map->GetPersistentLevel();
	auto* Camera = Level->SpawnActor<ACameraActor>("Camera");
	ASSERT_TRUE(Camera);
	for (int I = 0; I < 2; ++I)
	{
		FPackagePath Path;
		ASSERT_TRUE(FPackagePath::TryCreate(I ? "/MaterialTests/FadeGreen" : "/MaterialTests/FadeRed", Path));
		DMaterialInstanceConstant* Source = nullptr;
		ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Source));
		ASSERT_TRUE(Source->SetParentEditorOnly(Fade));
		ASSERT_TRUE(Source->SetScalarParameterValue("Amount", 1.f));
		ASSERT_TRUE(Source->SetVectorParameterValue("Tint", FVector3(I == 0, I == 1, 0)));
		ASSERT_TRUE(SavePackage(Source->GetPackage()));
		auto* Volume = Level->SpawnActor<APostProcessVolume>(I ? "Green" : "Red");
		ASSERT_TRUE(Volume);
		ASSERT_TRUE(Volume->GetBox()->SetBoxHalfExtent({1., 1., 1.}));
		Volume->SetPriority(float(I));
		Volume->Settings.ExposureEV = 4.f;
		Volume->AddOrUpdateBlendable(Source, I ? .5f : .25f);
		if (!I) Camera->GetCameraComponent()->AddOrUpdateBlendable(Source, .25f);
	}
	ASSERT_TRUE(SavePackage(Map->GetPackage()));
	ASSERT_TRUE(RefreshAssetRegistry(EAssetRegistryScanMode::FullValidation));
	auto MapOnly = Request;
	MapOnly.ExplicitRoots = {MapPath};
	ASSERT_TRUE(FCookCoordinator().Run(MapOnly, Result)) << FormatCookRunError(Result);
	ASSERT_EQ(Result.Packages.size(), 4u);
	ASSERT_TRUE(FCookCoordinator().Run(MapOnly, Result)) << FormatCookRunError(Result);
	for (const auto& Entry : Result.Packages) EXPECT_EQ(Entry.Status, ECookPackageStatus::CookHit) << Entry.PackagePath.ToString();
	const auto Relative = std::filesystem::path("BufferVisualization");
	std::filesystem::copy(std::filesystem::path(FPaths::EngineContentDir()) / Relative, Root / "Engine" / Relative,
		std::filesystem::copy_options::recursive);
	Tests::FVisualizationProject Project;
	ASSERT_NO_FATAL_FAILURE(Project.Create(Root));
	ASSERT_TRUE(RefreshAssetRegistry(EAssetRegistryScanMode::FullValidation));
	auto WithDefault = Request;
	WithDefault.ExplicitRoots.push_back(DefaultPath);
	// Loading shipped graphs may collect previously cooked, unreferenced package exports.
	TStrongObjectPtr<DMaterialInstanceConstant> KeepLeaf(TextureInstance);
	WithDefault.ExplicitRoots.push_back(MapPath);
	WithDefault.ExplicitRoots.push_back(EffectPath);
	ASSERT_TRUE(FCookCoordinator().Run(WithDefault, Result)) << FormatCookRunError(Result);
	for (const auto Name : {"M_Mix", "M_After", "M_Hidden", "M_Outside"})
	{
		FPackagePath Path;
		ASSERT_TRUE(FPackagePath::TryCreate(Tests::FVisualizationProject::PackageName(Name), Path));
		EXPECT_EQ(std::ranges::contains(Result.Packages, Path, &FCookPackageResult::PackagePath),
			std::string_view(Name) != "M_Outside") << Name;
	}
	ASSERT_NO_FATAL_FAILURE(CheckStoredProgram(EffectPath, true));
	ASSERT_TRUE(FCookCoordinator().Run(WithDefault, Result)) << FormatCookRunError(Result);
	for (const auto& Entry : Result.Packages) EXPECT_EQ(Entry.Status, ECookPackageStatus::CookHit) << Entry.PackagePath.ToString();
	ASSERT_NO_FATAL_FAILURE(CheckStoredProgram(DefaultPath, true));
	std::cout << "[MaterialCook] default_program_bytes=" << StoredSizes.back() << "\n";
	// This paired test runs without GameExport. Supply its effective project file alongside the Cook.
	if (Export)
	{
		const auto Config = LoadProjectConfig(Project.Config);
		ASSERT_TRUE(Config);
		const auto Text = (*Config)->ToString();
		ASSERT_TRUE(FFileHelper::SaveArrayToFile(std::as_bytes(std::span(Text)), Output.parent_path() / "Project.yaml"));
	}

	KeepLeaf.Reset();
	Graph.Nodes.clear();
	Body.Nodes.clear();
	std::vector<TWeakObjectPtr<DPackage>> Packages;
	for (const auto& Path : {WrapperPath, DetailPath})
		if (auto* Package = FindResidentPackage(Path)) Packages.emplace_back(Package);
	for (const auto& Entry : Result.Packages)
		if (auto* Package = FindResidentPackage(Entry.PackagePath)) Packages.emplace_back(Package);
	const auto Cleanup = CollectPackageExports(Packages);
	ASSERT_TRUE(Cleanup.Admission);
	EXPECT_TRUE(Cleanup.ReferencedPackages.empty());
}
