#include "Actors/CameraActor.h"
#include "Actors/PostProcessVolume.h"
#include "Components/CameraComponent.h"
#include "Engine/Level.h"
#include "Engine/World.h"
#include "PostProcessFadeTestSupport.h"
#include "NativePackageTestSupport.h"
#include "CustomVisualizationTestSupport.h"
#include "Misc/Paths.h"
#include "Plugins/PluginResources.h"
#include "../../../MaterialTestCompilation.h"
#include "MaterialUniformTestSupport.h"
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
#include "Materials/MaterialParameterCollection.h"
#include "Materials/MaterialExpressionCollectionParameter.h"
#include "Materials/MaterialInstance.h"
#include "MaterialDrawBindings.h"
#include "Materials/MaterialShaderMap.h"
#include "Materials/MaterialProgramCompiler.h"
#include "Shader/ShaderCookedLibrary.h"
#include "Shader/IShaderBuildModule.h"
#include "MaterialExpressionRecipeTestSupport.h"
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
	FMaterialStaticProperties Properties;
	Properties.ShadingModel = EMaterialShadingModel::DefaultLit;
	Properties.bTwoSided = true;
	ASSERT_TRUE(Base->SetStaticProperties(Properties));
	Testing::FTestMaterialExpressionGraph Graph;
	auto& Selector = Graph.Add(Durin::Testing::EAuthoring::StaticBool, EMaterialProgramValueType::StaticBool, {}, {}, {});
	Cast<DMaterialExpressionStaticBool>(&Selector)->Name = "SampleTint";
	auto& Branch = Graph.Add(Durin::Testing::EAuthoring::StaticSwitch, EMaterialProgramValueType::Float3,
		{Testing::MakeLink(Selector)}, {}, {});
	auto* Switch = Cast<DMaterialExpressionStaticSwitch>(&Branch);
	const FMaterialParameterDefinition Tint{.Id = FGuid::NewGuid(), .Name = "TintTexture",
		.Type = EMaterialParameterType::Texture, .Value = FMaterialParameterValue::MakeTexture(Red)};
	auto& Sample = Graph.Add(Durin::Testing::EAuthoring::TextureSampleParameter2D, EMaterialProgramValueType::Float4,
		{}, Tint.Id, {}, std::span(&Tint, 1));
	Cast<DMaterialExpressionTextureSampleParameter2D>(&Sample)->UV.SetConstant({1.255f, 0.5f});
	Switch->FalseValue.SetConstant({-1, 1, 0});
	Switch->TrueValue.SetConstant({0, 0, 0});
	auto& Color = Graph.Add(MIR::EOperator::Add, EMaterialProgramValueType::Float3,
		{{&Sample, 1}, Testing::MakeLink(Branch)}, {}, {});
	auto& QualityNode = Graph.Add(Durin::Testing::EAuthoring::QualitySwitch, EMaterialProgramValueType::Float3, {}, {}, {});
	auto* Quality = Cast<DMaterialExpressionQualitySwitch>(&QualityNode);
	const FMaterialParameterDefinition LowGain{.Id = FGuid::NewGuid(), .Name = "LowGain",
		.Type = EMaterialParameterType::Scalar, .Value = FMaterialParameterValue::MakeScalar(1.f)};
	auto& LowScale = Graph.Add(MIR::EParameter::Parameter, EMaterialProgramValueType::Float,
		{}, LowGain.Id, {}, std::span(&LowGain, 1));
	auto& LowColor = Graph.Add(MIR::EOperator::Multiply, EMaterialProgramValueType::Float3,
		{{&Sample, 1}, Testing::MakeLink(LowScale)}, {}, {});
	Quality->Low = Testing::MakeLink(LowColor);
	Graph.Outputs.Get(EMaterialProperty::MP_BaseColor) = Testing::MakeLink(QualityNode);
	FPackagePath CollectionPath;
	ASSERT_TRUE(FPackagePath::TryCreate("/MaterialTests/Defaults", CollectionPath));
	DMaterialParameterCollection* Defaults{};
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(CollectionPath, Defaults));
	const FMaterialParameterCollectionDeclaration Normal{.Id = FGuid::NewGuid(), .Name = FName("DefaultNormal"),
		.Type = EMaterialParameterType::Vector, .DefaultValue = FVector4(0.8, 0, 0.6, 0)};
	ASSERT_TRUE(Defaults->SetDeclarations(std::array{Normal}));
	ASSERT_TRUE(SavePackage(Defaults->GetPackage()));
	auto* Read = NewObject<DMaterialExpressionCollectionParameter>();
	Read->Id = FGuid::NewGuid();
	Read->Collection = Defaults;
	Read->ParameterId = Normal.Id;
	Graph.Expressions.emplace_back(Read);
	Graph.Outputs.Get(EMaterialProperty::MP_Normal).Connection.Connect(0, Read);
	const FMaterialParameterDefinition HalfRoughness{.Id = FGuid::NewGuid(), .Name = "HalfRoughness",
		.Type = EMaterialParameterType::Scalar, .Value = FMaterialParameterValue::MakeScalar(.25f)};
	auto& Half = Graph.Add(MIR::EParameter::Parameter, EMaterialProgramValueType::Float,
		{}, HalfRoughness.Id, {}, std::span(&HalfRoughness, 1));
	auto& Roughness = Graph.Add(MIR::EOperator::Add, EMaterialProgramValueType::Float,
		{Testing::MakeLink(Half), Testing::MakeLink(Half)}, {}, {});
	Graph.Outputs.Get(EMaterialProperty::MP_Roughness) = Testing::MakeLink(Roughness);
	// Only High consumes the computed gain.
	auto& Gain = Graph.Add(MIR::EOperator::Add, EMaterialProgramValueType::Float,
		{Testing::MakeLink(Roughness), Testing::MakeLink(Roughness)}, {}, {});
	auto& Scaled = Graph.Add(MIR::EOperator::Multiply, EMaterialProgramValueType::Float3,
		{Testing::MakeLink(Color), Testing::MakeLink(Gain)}, {}, {});
	Quality->High = Testing::MakeLink(Scaled);
	Quality->DefaultValue.Connection = Testing::MakeLink(Scaled);
	ASSERT_TRUE(Graph.Apply(*Base));
	ASSERT_TRUE(Instance->SetParentEditorOnly(Base));
	ASSERT_TRUE(TextureInstance->SetParentEditorOnly(Instance));
	const auto Override = TextureInstance->SetTextureParameterValue(Tint.Name, Blue);
	ASSERT_TRUE(Override) << Override.error();
	ASSERT_TRUE(SavePackage(TextureInstance->GetPackage()));
	ASSERT_TRUE(SavePackage(Base->GetPackage()));
	ASSERT_TRUE(SavePackage(Instance->GetPackage()));

	const auto Platform = GetHostCookPlatform();
	const auto Target = Platform == ECookTargetPlatform::MacOS ? MetalLibraryShaderTarget : VulkanShaderTarget;
	const auto* Export = std::getenv("DURIN_MATERIAL_GAME_CORPUS_DIR");
	const auto Output = (Export ? std::filesystem::absolute(Export) : Root) / "Cooked";
	ASSERT_TRUE(RefreshAssetRegistry(EAssetRegistryScanMode::FullValidation));
	const FCookRequest Request{.OutputRoot = Output, .TargetPlatform = Platform,
		.TargetProfile = ECookTargetProfile::Game, .ExplicitRoots = {TextureInstancePath}};
	FCookRunResult Result;
	ASSERT_TRUE(FCookCoordinator().Run(Request, Result)) << FormatCookRunError(Result);
	ASSERT_EQ(Result.Packages.size(), 6u);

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

	const auto WriteExpectedMaps = [&](std::set<FXxHash128>* HighStages) {
		std::string Expected;
		for (const auto* Owner : std::array<const DMaterialInterface*, 3>{Base, Instance, TextureInstance})
		{
			FMaterialCompilerEnvironment Env;
			const auto Built = BuildDefaultMaterialCompilerEnvironment(Env, Target);
			ASSERT_TRUE(Built) << Built.error();
			Env.bIncludeEditorPasses = false;
			Env.FeatureLevel = ERHIFeatureLevel::ES3_1;
			Env.BaseMaterialId = Base->GetStateId();
			auto Snapshot = SnapshotMaterialCompilerInput(*Owner, Env);
			ASSERT_TRUE(Snapshot);
			const auto Result = Testing::CompileMaterial(*Snapshot.Snapshot);
			ASSERT_TRUE(Result);
			const auto& Map = *Result;
			const auto Input = Map.FindParameterInput(HalfRoughness.GetParameterInfo());
			ASSERT_TRUE(Input);
			EXPECT_EQ(Input->Type, EMaterialParameterType::Scalar);
			const auto RoughnessOutput = Testing::FindUniformOutput(*Snapshot.Snapshot, EMaterialProperty::MP_Roughness);
			ASSERT_TRUE(RoughnessOutput);
			FMaterialRenderRepresentation Evaluated;
			for (const float HalfValue : {.125f, .375f})
			{
				ASSERT_TRUE(Testing::EvaluateTestUniforms(Map.GetUniformProgram(), Evaluated, {{Input->Id, HalfValue}}));
				Testing::ExpectUniformOutput(Evaluated, RoughnessOutput, {2.f * HalfValue});
			}
			if (HighStages)
				for (const auto& Shader : Map.CompiledShaders) HighStages->insert(Shader.GetCodeHash());
			Expected += Map.ShaderMapId.ToString() + " ";
			const auto* Stage = Map.FindCompiledShader({"FSurfaceFragmentShader", 0, "LocalVertexFactory"});
			ASSERT_TRUE(Stage);
			const auto Draw = Testing::DescribeDrawBindings(Map);
			ASSERT_FALSE(Draw.empty());
			Expected += Stage->GetCodeHash().ToString() + " " + Draw + "\n";
		}
		ASSERT_TRUE(FFileHelper::SaveArrayToFile(std::as_bytes(std::span(Expected)), Output / "expected-maps.txt"));
	};

	const auto ExportReplay = [&](const char* Name, std::set<FXxHash128>* HighStages = nullptr) {
		if (!Export) return;
		ASSERT_NO_FATAL_FAILURE(WriteExpectedMaps(HighStages));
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
	// The translucent rear triangle is drawn after the opaque foreground in both replays.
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
	std::set<FXxHash128> HighStages;
	ASSERT_NO_FATAL_FAILURE(ExportReplay("SingleSided", &HighStages));
	if (Export)
	{
		// The replay only requests High. Protect every distinct, unused quality stage on disk.
		std::string Ranges;
		for (auto Hash : ReferencedCode)
		{
			if (HighStages.contains(Hash)) continue;
			const auto Code = Library.LoadShaderCode(Hash);
			ASSERT_FALSE(Code.IsEmpty());
			const auto Range = std::ranges::search(*AfterHits, Code.GetBytes());
			ASSERT_FALSE(Range.empty());
			ASSERT_TRUE(std::ranges::search(Range.end(), AfterHits->end(), Code.begin(), Code.end()).empty());
			Ranges += std::format("{} {}\n", Range.begin() - AfterHits->begin(), Code.size());
		}
		ASSERT_FALSE(Ranges.empty());
		ASSERT_TRUE(FFileHelper::SaveArrayToFile(std::as_bytes(std::span(Ranges)),
			Output.parent_path() / "SingleSided/unused-stage-ranges.txt"));

		// Keep the same packages and native requests for both failure replays.
		const auto Expected = FFileHelper::LoadFileToString(Output / "expected-maps.txt");
		ASSERT_TRUE(Expected);
		std::istringstream Maps(*Expected);
		std::string MapId, StageHash;
		ASSERT_TRUE(bool(Maps >> MapId >> StageHash));
		const auto Required = FXxHash128::FromString(StageHash);
		ASSERT_TRUE(ReferencedCode.contains(Required));
		FMaterialShaderCodeTable Remaining;
		for (auto Hash : ReferencedCode)
			if (Hash != Required) Remaining.emplace(Hash, Library.LoadShaderCode(Hash));
		FByteBuffer MissingStage;
		const auto Built = BuildCookedShaderLibrary(ToShaderTargetPlatform(Platform).value(),
			EShaderTargetProfile::Game, MissingStage, {}, Remaining);
		ASSERT_TRUE(Built) << Built.Error;
		ASSERT_TRUE(FFileHelper::SaveArrayToFile(MissingStage, Output.parent_path() / "MissingStage" / ShaderCookedLibraryRelativePath));

		auto CorruptStage = *AfterHits;
		const auto Stage = Library.LoadShaderCode(Required);
		ASSERT_FALSE(Stage.IsEmpty());
		auto Range = std::ranges::search(CorruptStage, Stage.GetBytes());
		ASSERT_FALSE(Range.empty());
		ASSERT_TRUE(std::ranges::search(Range.end(), CorruptStage.end(), Stage.begin(), Stage.end()).empty());
		*Range.begin() ^= std::byte{1};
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
	{
		const auto Preview = Instance->RequestPreviewProgramCompile(EMaterialQualityLevel::High, ERHIFeatureLevel::ES3_1);
		ASSERT_TRUE(Preview);
		Preview->FinishCompilation();
		const auto Map = Preview->GetGameThreadShaderMap();
		ASSERT_TRUE(Map);
		EXPECT_EQ(TextureInstance->GetGameThreadShaderMap(ERHIFeatureLevel::ES3_1, EMaterialQualityLevel::High), Map);
		DTexture* Effective = nullptr;
		ASSERT_TRUE(TextureInstance->GetTextureParameterValue(Tint.Name, Effective));
		EXPECT_EQ(Effective, Blue);
	}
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

	ASSERT_TRUE(Instance->SetParameterValueByInfo(Tint.GetParameterInfo(),
		FMaterialParameterValue::MakeTexture(Red, ESamplerSourceMode::SharedClamp)));
	ASSERT_TRUE(TextureInstance->SetParameterValueByInfo(Tint.GetParameterInfo(),
		FMaterialParameterValue::MakeTexture(Blue, ESamplerSourceMode::SharedWrap)));
	ASSERT_TRUE(SavePackage(Instance->GetPackage()));
	ASSERT_TRUE(SavePackage(TextureInstance->GetPackage()));
	ASSERT_TRUE(RefreshAssetRegistry(EAssetRegistryScanMode::FullValidation));
	ASSERT_TRUE(FCookCoordinator().Run(Request, Result)) << FormatCookRunError(Result);
	ASSERT_NO_FATAL_FAILURE(ExportReplay("Shared"));
	ASSERT_TRUE(Instance->ClearParameterValueByInfo(Tint.GetParameterInfo()));
	ASSERT_TRUE(TextureInstance->SetParameterValueByInfo(Tint.GetParameterInfo(), FMaterialParameterValue::MakeTexture(Blue)));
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
	{
		FMaterialCompilerEnvironment Env;
		ASSERT_TRUE(BuildDefaultMaterialCompilerEnvironment(Env, Target));
		Env.bIncludeEditorPasses = false;
		Env.FeatureLevel = ERHIFeatureLevel::ES3_1;
		Env.BaseMaterialId = Effect->GetStateId();
		auto Snapshot = SnapshotMaterialCompilerInput(*Effect, Env);
		ASSERT_TRUE(Snapshot);
		const auto Inline = Testing::CompileMaterial(*Snapshot.Snapshot);
		ASSERT_TRUE(Inline);
		const auto Draw = Testing::DescribeDrawBindings(*Inline);
		ASSERT_FALSE(Draw.empty());
		ASSERT_TRUE(FFileHelper::SaveArrayToFile(std::as_bytes(std::span(Draw)), Output / "expected-effect.txt"));
	}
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
	for (const auto& Entry : Result.Packages) EXPECT_EQ(Entry.Status, ECookPackageStatus::CookHit);
	const auto Relative = std::filesystem::path("BufferVisualization");
	std::filesystem::copy(std::filesystem::path(FPaths::EngineContentDir()) / Relative, Root / "Engine" / Relative,
		std::filesystem::copy_options::recursive);
	Tests::FVisualizationProject Project;
	ASSERT_NO_FATAL_FAILURE(Project.Create(Root));
	ASSERT_TRUE(RefreshAssetRegistry(EAssetRegistryScanMode::FullValidation));
	auto WithDefault = Request;
	WithDefault.TargetGame.emplace().Identity.Configuration = "Debug";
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
	for (const auto& Entry : Result.Packages) EXPECT_EQ(Entry.Status, ECookPackageStatus::CookHit);
	ASSERT_NO_FATAL_FAILURE(CheckStoredProgram(DefaultPath, true));
	std::cout << "[MaterialCook] default_program_bytes=" << StoredSizes.back() << "\n";
	ASSERT_NO_FATAL_FAILURE(WriteExpectedMaps(nullptr));
	// This paired test runs without GameExport. Supply its effective project file alongside the Cook.
	if (Export)
	{
		const auto Config = LoadProjectConfig(Project.Config);
		ASSERT_TRUE(Config);
		const auto Text = (*Config)->ToString();
		ASSERT_TRUE(FFileHelper::SaveArrayToFile(std::as_bytes(std::span(Text)), Output.parent_path() / "Project.yaml"));
	}

	KeepLeaf.Reset();
	Graph.Expressions.clear();
	std::vector<TWeakObjectPtr<DPackage>> Packages;
	for (const auto& Entry : Result.Packages)
		if (auto* Package = FindResidentPackage(Entry.PackagePath)) Packages.emplace_back(Package);
	const auto Cleanup = CollectPackageExports(Packages);
	ASSERT_TRUE(Cleanup.Admission);
	EXPECT_TRUE(Cleanup.ReferencedPackages.empty());
}
