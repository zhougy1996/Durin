#include "AssetForge/Builtins/PBRSurfaceMaterial.h"
#include "MaterialTestSupport.h"
#include "NativeDObjectTestSupport.h"
#include "DObject/Package.h"
#include "Misc/MountPathTestSupport.h"
#include "NativeTestSupport.h"
#include "Materials/Material.h"
#include "Materials/MaterialExpressionIO.h"
#include "NativePackageUnloadTestSupport.h"
#include "AssetForge/Builtins/PBRMaterialParameters.h"
#include "EngineTestEnvironment.h"

namespace
{
	auto MakeExpandedMaterial(const char* Name) -> Durin::DMaterial*
	{
		auto* Material = Durin::NewObject<Durin::DMaterial>(Durin::GetTransientPackage(), Name);
		if (!Material || !Durin::AssetForge::Builtins::MakePBRSurfaceMaterialMRExpressions().Apply(*Material)) return nullptr;
		if (!FinishMaterialCompileForTest(*Material)) return nullptr;
		return Material;
	}
}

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

TEST(FMaterialRenderRepresentationTests, RustInstancesResolveIndependentAmountAndMaskOverrides)
{
	using namespace Durin;
	auto [Definitions, Program] = MakeDualLayerRustFixture();
	const auto RustMaskInfo = Definitions[4].GetParameterInfo();

	auto* Root = NewObject<DMaterial>();
	auto* LightRust = NewObject<DMaterialInstanceConstant>();
	auto* HeavyRust = NewObject<DMaterialInstanceConstant>();
	Program.SetParameterDefaults(Definitions);
	ASSERT_TRUE(Program.Apply(*Root));
	ASSERT_TRUE(FinishMaterialCompileForTest(*Root));
	ASSERT_TRUE(LightRust->SetParentEditorOnly(Root));
	ASSERT_TRUE(HeavyRust->SetParentEditorOnly(Root));
	ASSERT_TRUE(LightRust->SetScalarParameterValue(FName("RustAmount"), 0.1f));
	ASSERT_TRUE(HeavyRust->SetScalarParameterValue(FName("RustAmount"), 0.9f));
	auto HeavyMask = Definitions[4].Value;
	HeavyMask.GetTexture().TextureFallback = EMaterialTextureFallback::White;
	HeavyMask.GetTexture().SamplerSource = ESamplerSourceMode::SharedClamp;
	ASSERT_TRUE(HeavyRust->SetParameterValueByInfo(RustMaskInfo, HeavyMask));
	const auto CheckRust = [&](const DMaterialInterface& Material, float Amount, EMaterialTextureFallback Fallback) {
		float Rust = 0;
		ASSERT_TRUE(Material.GetScalarParameterValue("RustAmount", Rust));
		EXPECT_FLOAT_EQ(Rust, Amount);
		FResolvedMaterialParameter Mask;
		ASSERT_TRUE(Material.ResolveParameterValueByInfo(RustMaskInfo, Mask));
		EXPECT_EQ(Mask.Value.GetTexture().TextureFallback, Fallback);
	};
	CheckRust(*LightRust, 0.1f, EMaterialTextureFallback::Black);
	CheckRust(*HeavyRust, 0.9f, EMaterialTextureFallback::White);
	MarkAsGarbage(HeavyRust); MarkAsGarbage(LightRust); MarkAsGarbage(Root);
	CollectGarbage(Durin::EObjectFlags::Standalone);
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
	FMaterialParameterDefinition Definition;
	Definition.Id = FGuid::NewGuid(); Definition.Name = FName("IndependentTexture");
	Definition.DisplayName = "Independent Texture"; Definition.Type = EMaterialParameterType::Texture;
	Definition.Value = FMaterialParameterValue::MakeTexture(nullptr);
	Definition.Value.GetTexture().SamplerSource = ESamplerSourceMode::SharedClamp;
	Definition.Value.GetTexture().TextureFallback = EMaterialTextureFallback::FlatRGNormal;
	Testing::FTestMaterialExpressionGraph Graph;
	const std::array Definitions{Definition};
	const auto Add = [&](auto Opcode, EMaterialProgramValueType Type,
		std::vector<FMaterialExpressionInput> Inputs = {}, FGuid Id = {}) {
		return Testing::MakeLink(Graph.Add(Opcode, Type, std::move(Inputs), Id, {}, Definitions));
	};
	const auto Texture = Add(MIR::EParameter::TextureParameter, EMaterialProgramValueType::Texture2D, {}, Definition.Id);
	const auto UV = Add(MIR::EValueKind::Constant, EMaterialProgramValueType::Float2);
	const auto Sample = Add(MIR::ETexture::TextureSample2D, EMaterialProgramValueType::Float4, {Texture, UV});
	Graph.Outputs.Get(EMaterialProperty::MP_BaseColor) = Add(MIR::EValueKind::Swizzle, EMaterialProgramValueType::Float3, {Sample});
	ASSERT_TRUE(Graph.Apply(*Root));
	ASSERT_TRUE(FinishMaterialCompileForTest(*Root));
	ASSERT_TRUE(Child->SetParentEditorOnly(Root));
	FResolvedMaterialParameter Resolved;
	ASSERT_TRUE(Child->ResolveParameterValueByInfo(Definition.GetParameterInfo(), Resolved));
	EXPECT_EQ(Resolved.Value.GetTexture().SamplerSource, Definition.Value.GetTexture().SamplerSource);
	EXPECT_EQ(Resolved.Value.GetTexture().TextureFallback, EMaterialTextureFallback::FlatRGNormal);
	auto Value = Definition.Value;
	Value.GetTexture().SamplerSource = ESamplerSourceMode::SharedWrap;
	Value.GetTexture().TextureFallback = EMaterialTextureFallback::Black;
	ASSERT_TRUE(Child->SetParameterValueByInfo(Definition.GetParameterInfo(), Value));
	ASSERT_TRUE(Child->ResolveParameterValueByInfo(Definition.GetParameterInfo(), Resolved));
	EXPECT_EQ(Resolved.Value.GetTexture().SamplerSource, Value.GetTexture().SamplerSource);
	EXPECT_EQ(Resolved.Value.GetTexture().TextureFallback, EMaterialTextureFallback::Black);
	ASSERT_TRUE(Child->ClearParameterValueByInfo(Definition.GetParameterInfo()));
	ASSERT_TRUE(Child->ResolveParameterValueByInfo(Definition.GetParameterInfo(), Resolved));
	EXPECT_EQ(Resolved.Value.GetTexture().SamplerSource, Definition.Value.GetTexture().SamplerSource);
	EXPECT_EQ(Resolved.Value.GetTexture().TextureFallback, EMaterialTextureFallback::FlatRGNormal);
	MarkAsGarbage(Child); MarkAsGarbage(Root); CollectGarbage(Durin::EObjectFlags::Standalone);
}
