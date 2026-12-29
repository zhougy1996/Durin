#include "AssetForge/Builtins/PBRSurfaceMaterial.h"
#include "MaterialProgramTestFixture.h"
#include "../../../MaterialTestGraph.h"
#include "NativeDObjectTestSupport.h"
#include "DObject/Package.h"
#include "Misc/MountPathTestSupport.h"
#include "NativeTestSupport.h"
#include "Materials/Material.h"
#include "Materials/MaterialExpressionIO.h"
#include "NativePackageUnloadTestSupport.h"
#include "AssetForge/Builtins/PBRMaterialParameters.h"
#include "EngineTestEnvironment.h"

TEST(FMaterialRenderRepresentationTests, InstancesInheritStaticPropertiesAcrossParameterEdits)
{
	auto* Base = MakeExpandedMaterial("M5FixedPathBase");
	auto* Instance = Durin::NewObject<Durin::DMaterialInstanceConstant>();
	ASSERT_TRUE(Instance->SetParentEditorOnly(Base));

	const auto InitialProperties = Base->GetStaticProperties();
	EXPECT_EQ(
		InitialProperties.BlendMode,
		Durin::EMaterialBlendMode::Opaque);
	EXPECT_EQ(
		InitialProperties.ShadingModel,
		Durin::EMaterialShadingModel::DefaultLit);
	EXPECT_FLOAT_EQ(
		InitialProperties.OpacityMaskThreshold,
		0.333f);
	EXPECT_FALSE(InitialProperties.bTwoSided);
	EXPECT_EQ(
		InitialProperties.DepthWritePolicy,
		Durin::EMaterialDepthWritePolicy::Automatic);

	ASSERT_TRUE(Base->SetVectorParameterValue(
		Durin::AssetForge::Builtins::MaterialParameters::BaseColorName(),
		Durin::FVector3(0.2, 0.4, 0.8)));
	EXPECT_EQ(Base->GetStaticProperties(), InitialProperties);
	EXPECT_EQ(Instance->GetStaticProperties(), InitialProperties);

	auto PipelineOnly = InitialProperties;
	PipelineOnly.DepthWritePolicy = Durin::EMaterialDepthWritePolicy::Disabled;
	ASSERT_TRUE(Base->SetStaticProperties(PipelineOnly));
	EXPECT_EQ(Instance->GetStaticProperties().DepthWritePolicy, PipelineOnly.DepthWritePolicy);

	Durin::FMaterialStaticProperties ShaderProperties = PipelineOnly;
	ShaderProperties.BlendMode = Durin::EMaterialBlendMode::Masked;
	ShaderProperties.ShadingModel = Durin::EMaterialShadingModel::Unlit;
	ShaderProperties.OpacityMaskThreshold = 0.625f;
	ASSERT_TRUE(Base->SetStaticProperties(ShaderProperties));
	ASSERT_TRUE(FinishMaterialCompileForTest(*Base));
	EXPECT_EQ(Instance->GetStaticProperties(), Base->GetStaticProperties());

	Durin::MarkAsGarbage(Instance);
	Durin::MarkAsGarbage(Base);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FDefaultMaterialTests, LoadsNeutralDefaultMaterial)
{
	Durin::Testing::FScopedMountRegistryFixture DefaultMounts;
	ASSERT_TRUE(Durin::FMountPaths::InitDefaultMountPoints());
	const Durin::FAssetCatalogRefreshResult Refresh =
		Durin::RefreshAssetRegistry(
			Durin::EAssetRegistryScanMode::FullValidation);
	ASSERT_TRUE(Refresh) << (Refresh.Errors.empty()
		? "Asset catalog refresh failed without a diagnostic."
		: Durin::FormatAssetRegistryError(Refresh.Errors.front()));
	Durin::Testing::FEngineTestEnvironment Defaults;
	ASSERT_TRUE(Defaults.InitDefaultMaterials());
	auto* Default = Durin::DMaterial::GetDefaultMaterial();
	ASSERT_NE(Default, nullptr);
	EXPECT_EQ(Default->GetStaticProperties().ShadingModel, Durin::EMaterialShadingModel::DefaultLit);
	EXPECT_FALSE(Default->GetStaticProperties().bTwoSided);
	Defaults.Reset();
	EXPECT_FALSE(Durin::DMaterial::GetDefaultMaterial());
	Durin::FPackagePath DefaultPath;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate(
		Durin::DMaterial::DefaultMaterialPackagePath, DefaultPath));
	ASSERT_TRUE(Durin::UnloadPackage(DefaultPath));
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FDefaultMaterialTests, MissingEngineContentLeavesDefaultMaterialUnset)
{
	Durin::DMaterial::ShutdownDefaultMaterials();
	Durin::FPackagePath DefaultPath;
	if (Durin::FPackagePath::TryCreate(Durin::DMaterial::DefaultMaterialPackagePath, DefaultPath))
	{
		ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(DefaultPath));
	}
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
	const std::filesystem::path Root =
		Durin::Testing::CreateTestFixtureDirectory("MissingDefaultMaterial");
	const std::array Definitions{
		Durin::FMountPoint{
			.VirtualRoot = "/Engine/",
			.Owner = Durin::EMountOwner::Engine,
			.Root = Root,
			.bAutoScan = true,
			.bContentWritable = false}};
	Durin::Testing::FScopedMountRegistryFixture Registry(Definitions);
	ASSERT_TRUE(Registry.IsValid()) << Registry.GetError();
	ASSERT_TRUE(Durin::RefreshAssetRegistry(
		Durin::EAssetRegistryScanMode::FullValidation));
	EXPECT_FALSE(Durin::DMaterial::InitDefaultMaterials());
	EXPECT_FALSE(Durin::DMaterial::GetDefaultMaterial());
	Durin::DMaterial::ShutdownDefaultMaterials();
}

TEST(FMaterialRenderRepresentationTests, RejectingNonFiniteInputPreservesAuthoredRoughness)
{
	Durin::DMaterial* Material = MakeExpandedMaterial("CanonicalPBRMaterial");
	ASSERT_TRUE(Material->SetScalarParameterValue(Durin::AssetForge::Builtins::MaterialParameters::RoughnessName(), 2.5f));

	EXPECT_FALSE(Material->SetScalarParameterValue(Durin::AssetForge::Builtins::MaterialParameters::RoughnessName(),
		std::numeric_limits<float>::quiet_NaN()));
	float Roughness = 0;
	ASSERT_TRUE(Material->GetScalarParameterValue("Roughness", Roughness));
	EXPECT_FLOAT_EQ(Roughness, 2.5f);

	Durin::MarkAsGarbage(Material);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialRenderRepresentationTests, TextureSamplingOverridesResolveAndClear)
{
	using namespace Durin;
	auto* Root = NewObject<DMaterial>();
	auto* Child = NewObject<DMaterialInstanceConstant>();
	Testing::FMaterialTestGraph Graph;
	auto* Sample = Graph.Parameter<DMaterialExpressionTextureSampleParameter2D>("IndependentTexture");
	const FMaterialParameterInfo Info{.Name = Sample->Metadata.Name};
	auto& Definition = Sample->DefaultValue;
	Definition.SamplerSource = ESamplerSourceMode::SharedClamp;
	Definition.TextureFallback = EMaterialTextureFallback::FlatRGNormal;
	Graph.Outputs.Get(EMaterialProperty::MP_BaseColor) = {Sample, 1};
	ASSERT_TRUE(Graph.ApplyTo(*Root));
	ASSERT_TRUE(Child->SetParentEditorOnly(Root));
	FResolvedMaterialParameter Resolved;
	ASSERT_TRUE(Child->ResolveParameterValueByInfo(Info, Resolved));
	EXPECT_EQ(Resolved.Value.GetTexture().SamplerSource, Definition.SamplerSource);
	EXPECT_EQ(Resolved.Value.GetTexture().TextureFallback, EMaterialTextureFallback::FlatRGNormal);
	auto Value = FMaterialParameterValue::MakeTexture(nullptr);
	Value.GetTexture().SamplerSource = ESamplerSourceMode::SharedWrap;
	Value.GetTexture().TextureFallback = EMaterialTextureFallback::Black;
	ASSERT_TRUE(Child->SetParameterValueByInfo(Info, Value));
	ASSERT_TRUE(Child->ResolveParameterValueByInfo(Info, Resolved));
	EXPECT_EQ(Resolved.Value.GetTexture().SamplerSource, Value.GetTexture().SamplerSource);
	EXPECT_EQ(Resolved.Value.GetTexture().TextureFallback, EMaterialTextureFallback::Black);
	ASSERT_TRUE(Child->ClearParameterValueByInfo(Info));
	ASSERT_TRUE(Child->ResolveParameterValueByInfo(Info, Resolved));
	EXPECT_EQ(Resolved.Value.GetTexture().SamplerSource, Definition.SamplerSource);
	EXPECT_EQ(Resolved.Value.GetTexture().TextureFallback, EMaterialTextureFallback::FlatRGNormal);
	MarkAsGarbage(Child); MarkAsGarbage(Root); CollectGarbage(Durin::EObjectFlags::Standalone);
}
