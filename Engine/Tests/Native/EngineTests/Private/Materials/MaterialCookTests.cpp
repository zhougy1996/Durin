#include "Asset/Cook.h"
#include "Asset/Asset.h"
#include "Asset/OfflinePreparation.h"
#include "Asset/PackageInspection.h"
#include "DObject/Package.h"
#include "Image/Image.h"
#include "Texture/Texture2D.h"
#include "Materials/Material.h"
#include "Materials/MaterialInstance.h"
#include "Materials/MaterialShaderMap.h"
#include "MaterialExpressionRecipeTestSupport.h"
#include "Misc/FileHelper.h"
#include "Misc/MountPathTestSupport.h"
#include "NativeAssetRuntimeTestSupport.h"
#include "NativeDObjectTestSupport.h"
#include "NativeTestSupport.h"
#include "Modules/ModuleTestSupport.h"
#include "RendererModule.h"
#include "RenderingThread.h"
#include "AssetRegistry/Scan.h"
#include <gtest/gtest.h>

TEST(FMaterialCookTests, StaticSwitchAndTextureOverridesCookWithTheirDependencies)
{
	using namespace Durin;
	Testing::InitializeAssetSystemForTests();
	ASSERT_TRUE(FModuleManager::Get().LoadModule("TextureCompressor"));
	InitRenderingThread();
	FRendererModule Renderer;
	FModuleTestHarness Lifecycle("MaterialCook");
	Lifecycle.Start(Renderer);
	const std::shared_ptr<void> Cleanup(nullptr, [&](void*) { Lifecycle.Shutdown(); FlushRenderingCommands(); ShutdownRenderingThread(); });
	FScopedOfflinePreparation Offline;
	const auto Root = Testing::CreateTestFixtureDirectory("MaterialCookVariants");
	const auto Content = Root / "Authored";
	std::filesystem::create_directories(Content);
	const std::array Mounts{FMountPoint{.VirtualRoot = "/MaterialTests/", .Owner = EMountOwner::Test,
		.Root = Content, .bAutoScan = true, .bContentWritable = true}};
	Testing::FScopedMountRegistryFixture Registry(Mounts);
	ASSERT_TRUE(Registry.IsValid());
	FPackagePath BasePath, InstancePath, TextureInstancePath;
	ASSERT_TRUE(FPackagePath::TryCreate("/MaterialTests/Base", BasePath));
	ASSERT_TRUE(FPackagePath::TryCreate("/MaterialTests/Instance", InstancePath));
	ASSERT_TRUE(FPackagePath::TryCreate("/MaterialTests/TextureInstance", TextureInstancePath));
	DTexture2D* Red{};
	DTexture2D* Blue{};
	const auto SaveTexture = [](const char* Name, FByteBuffer Texel, DTexture2D*& Texture) {
		FPackagePath Path;
		ASSERT_TRUE(FPackagePath::TryCreate(Name, Path));
		ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Texture));
		const auto Image = Image::FImage::TryCreate({.Width = 1, .Height = 1,
			.Format = Image::ERawImageFormat::RGBA8}, std::move(Texel));
		ASSERT_TRUE(Image);
		FTextureSource Source;
		ASSERT_TRUE(Source.Init2D(Image->GetView(), 4));
		Texture->SetSource(std::move(Source));
		ASSERT_TRUE(SavePackage(Texture->GetPackage()));
	};
	ASSERT_NO_FATAL_FAILURE(SaveTexture("/MaterialTests/Red", {std::byte{255}, {}, {}, std::byte{255}}, Red));
	ASSERT_NO_FATAL_FAILURE(SaveTexture("/MaterialTests/Blue", {{}, {}, std::byte{255}, std::byte{255}}, Blue));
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
	auto& Selector = Graph.Add(MIR::FInstruction{MIR::EAuthoring::StaticBool}, EMaterialProgramValueType::StaticBool, {}, {}, {});
	Cast<DMaterialExpressionStaticBool>(&Selector)->Name = "SampleTint";
	auto& Branch = Graph.Add(MIR::FInstruction{MIR::EAuthoring::StaticSwitch}, EMaterialProgramValueType::Float3,
		{Testing::MakeLink(Selector)}, {}, {});
	auto* Switch = Cast<DMaterialExpressionStaticSwitch>(&Branch);
	const FMaterialParameterDefinition Tint{.Id = FGuid::NewGuid(), .Name = "TintTexture",
		.Type = EMaterialParameterType::Texture, .Value = FMaterialParameterValue::MakeTexture(Red)};
	auto& Sample = Graph.Add(MIR::FInstruction{MIR::EAuthoring::TextureSampleParameter2D}, EMaterialProgramValueType::Float4,
		{}, Tint.Id, {}, std::span(&Tint, 1));
	Switch->FalseValue.SetConstant({-1, 1, 0});
	Switch->TrueValue.SetConstant({0, 0, 0});
	auto& Color = Graph.Add(MIR::FInstruction{MIR::FOperator{MIR::EOperator::Add}}, EMaterialProgramValueType::Float3,
		{{&Sample, 1}, Testing::MakeLink(Branch)}, {}, {});
	auto& QualityNode = Graph.Add(MIR::FInstruction{MIR::EAuthoring::QualitySwitch}, EMaterialProgramValueType::Float3, {}, {}, {});
	auto* Quality = Cast<DMaterialExpressionQualitySwitch>(&QualityNode);
	Quality->DefaultValue.Connection = Testing::MakeLink(Color);
	Quality->High = Testing::MakeLink(Color);
	Quality->Low = {&Sample, 1};
	Graph.Outputs.Get(EMaterialProperty::MP_BaseColor) = Testing::MakeLink(QualityNode);
	Graph.Outputs.Get(EMaterialProperty::MP_Normal).SetConstant({0.8f, 0.f, 0.6f});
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
	ASSERT_EQ(Result.Packages.size(), 5u);

	const auto CheckStoredProgram = [&](const FPackagePath& Path, bool Expected) {
		FAssetPackageInspection Package;
		const auto File = Output / (Path.ToString().substr(1) + ".dasset");
		ASSERT_TRUE(InspectAssetPackage(File.generic_string(), Path, Package)) << File;
		const auto* Field = Package.FindField("ProgramData");
		ASSERT_TRUE(Field);
		FPackageBulkStorageDescriptor Storage;
		ASSERT_TRUE(Field->TryReadBulkDataStorageDescriptor(Storage));
		EXPECT_EQ(Storage.LogicalByteCount > 0, Expected) << File;
	};
	ASSERT_NO_FATAL_FAILURE(CheckStoredProgram(BasePath, true));
	ASSERT_NO_FATAL_FAILURE(CheckStoredProgram(InstancePath, false));
	ASSERT_NO_FATAL_FAILURE(CheckStoredProgram(TextureInstancePath, false));

	const auto WriteExpectedMaps = [&] {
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
			const auto Result = MIR::Compile(Snapshot.Snapshot->Input);
			ASSERT_TRUE(Result) << FormatMaterialProgramDiagnostics(Result.Diagnostics);
			const auto& Map = Result.GetShaderMap();
			Expected += Map.ShaderMapId.ToString() + " ";
			const auto* Stage = Map.FindCompiledShader({"FSurfaceFragmentShader", 0, {}});
			ASSERT_TRUE(Stage);
			Expected += Stage->CodeHash.ToString() + "\n";
		}
		ASSERT_TRUE(FFileHelper::SaveArrayToFile(std::as_bytes(std::span(Expected)), Output / "expected-maps.txt"));
	};

	const auto ExportReplay = [&](const char* Name) {
		if (!Export) return;
		ASSERT_NO_FATAL_FAILURE(WriteExpectedMaps());
		std::filesystem::copy(Output, Output.parent_path() / Name,
			std::filesystem::copy_options::recursive | std::filesystem::copy_options::overwrite_existing);
	};

	const auto CookInstances = [&](bool OwnTwoSidedResources) {
		ASSERT_TRUE(SavePackage(Instance->GetPackage()));
		ASSERT_TRUE(RefreshAssetRegistry(EAssetRegistryScanMode::FullValidation));
		ASSERT_TRUE(FCookCoordinator().Run(Request, Result)) << FormatCookRunError(Result);
		ASSERT_EQ(Result.Packages.size(), 5u);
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
	ASSERT_NO_FATAL_FAILURE(ExportReplay("SingleSided"));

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
	ASSERT_EQ(Result.Packages.size(), 5u);
	for (const auto& Package : Result.Packages)
	{
		EXPECT_EQ(Package.Status, (Package.PackagePath == InstancePath || Package.PackagePath == TextureInstancePath) ? ECookPackageStatus::Captured : ECookPackageStatus::CookHit)
			<< Package.PackagePath.ToString();
	}

	ASSERT_NO_FATAL_FAILURE(CheckStoredProgram(InstancePath, true));
	ASSERT_NO_FATAL_FAILURE(CheckStoredProgram(TextureInstancePath, false));

	ASSERT_NO_FATAL_FAILURE(ExportReplay("Enabled"));

	ASSERT_TRUE(Instance->SetStaticBoolOverrideByInfo({.Name = "SampleTint"}, true, false));
	ASSERT_NO_FATAL_FAILURE(CookInstances(false));
	ASSERT_NO_FATAL_FAILURE(ExportReplay("Disabled"));

	ASSERT_TRUE(Instance->ClearStaticBoolOverrideByInfo({.Name = "SampleTint"}));
	ASSERT_NO_FATAL_FAILURE(CookInstances(false));

	ASSERT_TRUE(FCookCoordinator().Run(Request, Result)) << FormatCookRunError(Result);
	ASSERT_EQ(Result.Packages.size(), 5u);
	for (const auto& Package : Result.Packages) EXPECT_EQ(Package.Status, ECookPackageStatus::CookHit);
	ASSERT_NO_FATAL_FAILURE(WriteExpectedMaps());
}
