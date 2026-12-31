#include "Actors/CameraActor.h"
#include "Actors/PostProcessVolume.h"
#include "Components/CameraComponent.h"
#include "Engine/Level.h"
#include "Engine/World.h"
#include "PostProcessFadeTestSupport.h"
#include "NativePackageTestSupport.h"
#include "NestedSurfaceTestFixture.h"
#include "CustomVisualizationTestSupport.h"
#include "Misc/Paths.h"
#include "Asset/Cook.h"
#include "Asset/Asset.h"
#include "Asset/OfflinePreparation.h"
#include "Asset/PackageCollection.h"
#include "DObject/Package.h"
#include "DObject/StrongObjectPtr.h"
#include "Image/Image.h"
#include "Texture/TextureSource.h"
#include "Texture/Texture2D.h"
#include "Materials/Material.h"
#include "Materials/MaterialFunction.h"
#include "Materials/MaterialExpressionFunctionCall.h"
#include "Materials/MaterialExpressionFunctionIO.h"
#include "Materials/MaterialParameterCollection.h"
#include "Materials/MaterialExpressionCollectionParameter.h"
#include "Materials/MaterialInstance.h"
#include "Shader/ShaderCookedLibrary.h"
#include "Shader/Shader.h"
#include "Serialization/MemoryArchive.h"
#include "Shader/IShaderBuildModule.h"
#include "Misc/TargetIdentity.h"
#include "../../../MaterialTestGraph.h"
#include "Materials/MaterialExpressionSwitch.h"
#include "Misc/FileHelper.h"
#include "Misc/MountPathTestSupport.h"
#include "Asset/PackageSerialization.h"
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
	DTexture2D* BaseTexture{};
	DTexture2D* OverrideTexture{};
	FScopedOfflinePreparation Offline;
	auto MakeTexture = [](const char* Name, ETextureAddress Address, DTexture2D*& Texture) {
		FPackagePath Path;
		ASSERT_TRUE(FPackagePath::TryCreate(Name, Path));
		ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Texture));
		auto Pixels = Image::FImage::TryCreate({.Width = 2, .Height = 2, .Format = Image::ERawImageFormat::RGBA8},
			FByteBuffer(16, std::byte{255}));
		ASSERT_TRUE(Pixels);
		FTextureSource Source;
		ASSERT_TRUE(Source.Init2D(Pixels->GetView(), 4));
		Texture->SetSource(std::move(Source));
		Texture->Filter = ETextureFilter::Nearest;
		Texture->AddressX = Address;
		ASSERT_TRUE(SavePackage(Texture->GetPackage()));
	};
	ASSERT_NO_FATAL_FAILURE(MakeTexture("/MaterialTests/BaseTexture", ETextureAddress::Wrap, BaseTexture));
	ASSERT_NO_FATAL_FAILURE(MakeTexture("/MaterialTests/OverrideTexture", ETextureAddress::Clamp, OverrideTexture));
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
	Sample->DefaultValue = FMaterialParameterValue::MakeTexture(BaseTexture).GetTexture();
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
	const auto Override = TextureInstance->SetTextureParameterValue(Tint.Name, OverrideTexture);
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

	const auto CheckStoredProgram = [&](const FPackagePath& Path, bool Expected) {
		ObjectPackage::FLinkerTables Package;
		const auto File = Output / "Content" / (Path.ToString().substr(1) + ".dasset");
		ASSERT_TRUE(Testing::ReadTestLinker(File, Path, Package)) << File;
		const auto* Field = Durin::Testing::FindTestTag(Package, "ProgramData");
		ASSERT_TRUE(Field);
		EXPECT_EQ(!Field->Value.Bytes.empty(), Expected) << File;
	};
	ASSERT_NO_FATAL_FAILURE(CheckStoredProgram(BasePath, true));
	ASSERT_NO_FATAL_FAILURE(CheckStoredProgram(InstancePath, false));
	ASSERT_NO_FATAL_FAILURE(CheckStoredProgram(TextureInstancePath, false));

	FMaterialPropertyOverrides Overrides;
	Overrides.bOverrideTwoSided = true;
	Overrides.Values.bTwoSided = false;
	ASSERT_TRUE(Instance->SetPropertyOverrides(Overrides));
	FMaterialPropertyOverrides LeafOverrides;
	LeafOverrides.bOverrideTwoSided = true;
	LeafOverrides.Values.bTwoSided = true;
	ASSERT_TRUE(TextureInstance->SetPropertyOverrides(LeafOverrides));
	ASSERT_TRUE(SavePackage(TextureInstance->GetPackage()));
	ASSERT_TRUE(SavePackage(Instance->GetPackage()));
	ASSERT_TRUE(RefreshAssetRegistry(EAssetRegistryScanMode::FullValidation));
	ASSERT_TRUE(FCookCoordinator().Run(Request, Result)) << FormatCookRunError(Result);
	ASSERT_NO_FATAL_FAILURE(CheckStoredProgram(InstancePath, true));
	ASSERT_NO_FATAL_FAILURE(CheckStoredProgram(TextureInstancePath, true));
	const auto LibraryPath = Output / "Content" / ShaderCookedLibraryRelativePath;
	ASSERT_TRUE(FCookCoordinator().Run(Request, Result)) << FormatCookRunError(Result);
	for (const auto& Package : Result.Packages) ASSERT_EQ(Package.Status, ECookPackageStatus::CookHit);

	FShaderCookedLibrary Library;
	ASSERT_TRUE(FShaderCookedLibrary::Open(LibraryPath, ToShaderTargetPlatform(Platform).value(), EShaderTargetProfile::Game, {}, Library));
	auto Bytes = FFileHelper::LoadFileToArray(LibraryPath);
	ASSERT_TRUE(Bytes);
	// Inspect the published DSLB directory to select material payloads for the damaged Game fixtures.
	FMemoryReader Directory(*Bytes);
	Directory.Seek(20);
	uint32 Requests, Resources, Codes, Associations;
	ASSERT_TRUE(Directory.ReadInteger(Requests) && Directory.ReadInteger(Resources)
		&& Directory.ReadInteger(Codes) && Directory.ReadInteger(Associations));
	Directory.Seek(60ull + 64ull * Requests + 32ull * (Resources + Codes));
	std::set<FXxHash128> ReferencedResources;
	std::map<FXxHash128, std::vector<FXxHash128>> PackageHashes;
	for (uint32 Index = 0; Index < Associations; ++Index)
	{
		FXxHash128 Package, Hash;
		ASSERT_TRUE(Directory.ReadHash128(Package) && Directory.ReadHash128(Hash));
		PackageHashes[Package].push_back(Hash);
		if (!ReferencedResources.insert(Hash).second) continue;
		auto Resource = Library.LoadResource(Hash);
		ASSERT_TRUE(Resource);
		for (const auto& Stage : (*Resource)->GetStages())
		{
			const auto Code = Library.LoadShaderCode(Stage.GetCodeHash());
			ASSERT_FALSE(Code.IsEmpty());
			EXPECT_EQ(FXxHash128::HashBuffer(Code), Stage.GetCodeHash());
		}
	}
	const auto& BaseResources = PackageHashes.at(FXxHash128::HashBuffer(BasePath.ToString()));
	EXPECT_EQ(BaseResources, PackageHashes.at(FXxHash128::HashBuffer(TextureInstancePath.ToString())));
	EXPECT_NE(BaseResources, PackageHashes.at(FXxHash128::HashBuffer(InstancePath.ToString())));
	if (Export)
	{
		std::filesystem::copy(Output, Output.parent_path() / "SingleSided",
			std::filesystem::copy_options::recursive | std::filesystem::copy_options::overwrite_existing);
		// Damage the published base material code across all configurations.
		const auto Target = ToShaderTargetPlatform(Platform).value();
		FShaderLibraryCooker Cooker(Target, EShaderTargetProfile::Game);
		ASSERT_TRUE(Cooker.OpenPrevious(Output / "Content", FXxHash128::HashBuffer(*Bytes)));
		const auto InstanceName = InstancePath.ToString();
		const std::array<std::string_view, 1> Reused{InstanceName};
		ASSERT_TRUE(Cooker.FinishPopulate(Reused));
		ASSERT_TRUE(CompileCookedShaderMaps(Target, EShaderTargetProfile::Game));
		FByteBuffer MissingStage;
		ASSERT_TRUE(Cooker.Save(MissingStage));
		ASSERT_TRUE(FFileHelper::SaveArrayToFile(MissingStage, Output.parent_path() / "MissingStage" / ShaderCookedLibraryRelativePath));

		auto& CorruptStage = *Bytes;
		std::set<FXxHash128> BaseStages;
		for (auto Hash : BaseResources)
		{
			auto Resource = Library.LoadResource(Hash);
			ASSERT_TRUE(Resource);
			for (const auto& Stage : (*Resource)->GetStages()) BaseStages.insert(Stage.GetCodeHash());
		}
		for (auto Hash : BaseStages)
		{
			const auto Stage = Library.LoadShaderCode(Hash);
			ASSERT_FALSE(Stage.IsEmpty());
			const auto Range = std::ranges::search(CorruptStage, Stage.GetBytes());
			ASSERT_FALSE(Range.empty());
			*Range.begin() ^= std::byte{1};
		}
		ASSERT_TRUE(FFileHelper::SaveArrayToFile(CorruptStage, Output.parent_path() / "CorruptStage" / ShaderCookedLibraryRelativePath));
	}

	// An unusable history invalidates all package hits.
	Library = {};
	ASSERT_TRUE(FFileHelper::SaveArrayToFile({}, LibraryPath));
	ASSERT_TRUE(FCookCoordinator().Run(Request, Result)) << FormatCookRunError(Result);
	ASSERT_TRUE(FShaderCookedLibrary::Open(LibraryPath, ToShaderTargetPlatform(Platform).value(), EShaderTargetProfile::Game, {}, Library));
	for (const auto& Package : Result.Packages) EXPECT_NE(Package.Status, ECookPackageStatus::CookHit);
	for (auto Hash : ReferencedResources) EXPECT_TRUE(Library.LoadResource(Hash));
	Library = {};

	ASSERT_TRUE(TextureInstance->SetPropertyOverrides({}));
	ASSERT_TRUE(SavePackage(TextureInstance->GetPackage()));
	ASSERT_TRUE(Instance->SetPropertyOverrides({}));
	ASSERT_TRUE(Instance->SetStaticBoolOverrideByInfo({.Name = "SampleTint"}, true));
	ASSERT_TRUE(SavePackage(Instance->GetPackage()));
	ASSERT_TRUE(RefreshAssetRegistry(EAssetRegistryScanMode::FullValidation));
	ASSERT_TRUE(FCookCoordinator().Run(Request, Result)) << FormatCookRunError(Result);
	ASSERT_NO_FATAL_FAILURE(CheckStoredProgram(InstancePath, true));
	ASSERT_NO_FATAL_FAILURE(CheckStoredProgram(TextureInstancePath, false));
	// Keep a local resource with the base map's effective value for Game replay.
	ASSERT_TRUE(Instance->SetStaticBoolOverrideByInfo({.Name = "SampleTint"}, false));
	ASSERT_TRUE(SavePackage(Instance->GetPackage()));

	// The final replay boots the default surface from the same package and shader library as the instances.
	FPackagePath DefaultPath;
	ASSERT_TRUE(FPackagePath::TryCreate(DMaterial::DefaultMaterialPackagePath, DefaultPath));
	DMaterial* Default = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(DefaultPath, Default));
	ASSERT_TRUE(SavePackage(Default->GetPackage()));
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
	ASSERT_NO_FATAL_FAILURE(CheckStoredProgram(DefaultPath, true));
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

TEST(FMaterialCookTests, NestedSurfaceCooksWithoutAuthoredFunctions)
{
	using namespace Durin;
	FScopedOfflinePreparation Offline;
	Testing::FNestedSurfaceFixture Fixture;
	ASSERT_NO_FATAL_FAILURE(Fixture.Initialize());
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
