#include "AssetForge/Builtins/PBRSurfaceMaterial.h"
#include "MaterialTestSupport.h"
#include "NativeDObjectTestSupport.h"
#include "DObject/Package.h"
#include "Misc/MountPathTestSupport.h"
#include "NativeTestSupport.h"
#include "RenderingThread.h"
#include "MaterialResourceTestSupport.h"
#include "MaterialRenderProxyUpdateTestSupport.h"
#include "Materials/MaterialRenderProxy.h"
#include "Materials/Material.h"
#include "Texture/Texture2D.h"
#include "Materials/MaterialExpressionIO.h"
#include "NativePackageUnloadTestSupport.h"
#include "AssetForge/Builtins/PBRMaterialParameters.h"
#include "Materials/MaterialShaderMap.h"
#include "Materials/MaterialCompilationConfiguration.h"
#include "Rendering/SceneInterface.h"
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

TEST(FMaterialProgramIdentityTests,
	CompiledLayoutSeparatesDynamicShaderAndPipelineIdentity)
{
	auto* Base = MakeExpandedMaterial("M5FixedPathBase");
	auto* Instance = Durin::NewObject<Durin::DMaterialInstanceConstant>();
	ASSERT_TRUE(Instance->SetParentEditorOnly(Base));

	const auto InitialProperties = Base->GetMaterialResource()->GetEffectiveProperties();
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
	const auto DynamicProperties = Base->GetMaterialResource()->GetEffectiveProperties();
	const auto DynamicMap = Durin::Testing::CaptureMaterialShaderMap(*Base);
	EXPECT_EQ(
		DynamicProperties,
		InitialProperties);
	EXPECT_EQ(
		Instance->GetMaterialResource()->GetEffectiveProperties(),
		DynamicProperties);

	Durin::FMaterialStaticProperties PipelineOnly =
		Base->GetStaticProperties();
	PipelineOnly.DepthWritePolicy =
		Durin::EMaterialDepthWritePolicy::Disabled;
	ASSERT_TRUE(Base->SetStaticProperties(PipelineOnly));
	const auto PipelineMap = Durin::Testing::CaptureMaterialShaderMap(*Base);
	EXPECT_EQ(PipelineMap, DynamicMap);
	EXPECT_NE(Base->GetMaterialResource()->GetEffectiveProperties(), DynamicProperties);

	Durin::FMaterialStaticProperties ShaderProperties = PipelineOnly;
	ShaderProperties.BlendMode = Durin::EMaterialBlendMode::Masked;
	ShaderProperties.ShadingModel = Durin::EMaterialShadingModel::Unlit;
	ShaderProperties.OpacityMaskThreshold = 0.625f;
	ASSERT_TRUE(Base->SetStaticProperties(ShaderProperties));
	ASSERT_TRUE(FinishMaterialCompileForTest(*Base));
	EXPECT_NE(Durin::Testing::CaptureMaterialShaderMap(*Base), PipelineMap);
	EXPECT_EQ(Instance->GetMaterialResource()->GetEffectiveProperties(), Base->GetMaterialResource()->GetEffectiveProperties());

	Durin::MarkAsGarbage(Instance);
	Durin::MarkAsGarbage(Base);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialProgramIdentityTests,
	DualLayerRustFixtureUsesOneCompiledLayoutAcrossIndependentInstances)
{
	using namespace Durin;
	auto [Definitions, Program] = MakeDualLayerRustFixture();
	const FGuid RustAmountId = Definitions[5].Id;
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
	const auto Accepted = Root->GetGameThreadShaderMap();
	ASSERT_NE(Accepted, nullptr);
	EXPECT_EQ(Accepted->GetUniformExpressionSet().Layout.Resources.size(), 5u);
	EXPECT_EQ(Accepted->GetUniformExpressionSet().InputCount(), 7u);
	const auto MaskField = std::ranges::find(Accepted->GetUniformExpressionSet().TextureParameters,
		Definitions[4].Name.ToString(), &FMaterialTextureParameter::Id);
	ASSERT_NE(MaskField, Accepted->GetUniformExpressionSet().TextureParameters.end());
	const auto CheckRust = [&](const DMaterialInterface& Material, float Amount, EMaterialTextureFallback Fallback) {
		float Rust = 0;
		ASSERT_TRUE(Material.GetScalarParameterValue("RustAmount", Rust));
		EXPECT_FLOAT_EQ(Rust, Amount);
		EXPECT_TRUE(Testing::ReadMaterialProxy(Material, [&](const FMaterialRenderProxy& Proxy) {
			if (!Proxy.EvaluateUniformExpressions_RenderThread()) return false;
			const auto& Data = Proxy.GetUniformExpressionCache().GetRepresentation();
			EXPECT_EQ(Proxy.GetMaterialNoFallback(Proxy.GetFeatureLevel())->GetRenderingThreadShaderMap(), Accepted);
			return MaskField->ResourceIndex < Data.GetResources().size()
				&& Data.GetResources()[MaskField->ResourceIndex].Fallback == Fallback;
		}));
	};
	CheckRust(*LightRust, 0.1f, EMaterialTextureFallback::Black);
	CheckRust(*HeavyRust, 0.9f, EMaterialTextureFallback::White);
	MarkAsGarbage(HeavyRust); MarkAsGarbage(LightRust); MarkAsGarbage(Root);
	CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FDefaultMaterialTests, LoadsAndRetainsOneNeutralAuthoredProxy)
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
	EXPECT_TRUE(Default->HasAnyInternalFlags(Durin::EObjectInternalFlags::RootSet));
	{
		FMaterialTestEngine Host;
		Durin::Testing::FEngineTestEnvironment Outer(&Host);
		{
			Durin::Testing::FEngineTestEnvironment Inner(nullptr);
			EXPECT_EQ(Durin::GEngine, nullptr);
			ASSERT_TRUE(Inner.InitDefaultMaterials());
		}
		EXPECT_EQ(Durin::GEngine, &Host);
		ASSERT_EQ(Durin::DMaterial::GetDefaultMaterial(), Default);
	}
	auto* First = Default->GetRenderProxy();
	ASSERT_TRUE(First);
	EXPECT_EQ(First, Default->GetRenderProxy());

	Durin::EnqueueRenderCommand("CaptureDefaultMaterial",
		[First](Durin::FRHICommandListImmediate&) {
			const Durin::FMaterialRenderProxy* Selected = nullptr;
			const auto& Direct = First->GetMaterialWithFallback(First->GetFeatureLevel(), Selected);
			ASSERT_EQ(Selected, First);
			ASSERT_TRUE(Selected->EvaluateUniformExpressions_RenderThread());
			EXPECT_EQ(Direct.GetShadingModel(), Durin::EMaterialShadingModel::DefaultLit);
			EXPECT_FALSE(Direct.IsTwoSided());
			ASSERT_TRUE(Direct.GetRenderingThreadShaderMap());
			for (const auto Level : Durin::SupportedMaterialFeatureLevels)
			{
				if (Level > Durin::FSceneInterface::GetDefaultFeatureLevel()) continue;
				auto* Proxy = Durin::FMaterialRenderProxy::GetDefaultMaterial_RenderThread(Level);
				ASSERT_NE(Proxy, nullptr);
				const auto* Ready = Proxy->GetMaterialNoFallback(Level);
				ASSERT_NE(Ready, nullptr);
				EXPECT_EQ(Ready->GetRenderingThreadShaderMap()->GetCompilationOutput().FeatureLevel, Level);
				EXPECT_TRUE(Ready->GetRenderingThreadShaderMap()->IsCompleteDefaultSurface());
				auto Pending = Durin::FMaterialRenderProxy::Create(Level);
				Durin::Testing::InstallTestShaderMap_RenderThread(*Pending, nullptr, {}, true);
				EXPECT_EQ(Pending->GetFallback(Level), Proxy);
				EXPECT_EQ(&Pending->GetMaterialWithFallback(Level, Selected), Ready);
				ASSERT_EQ(Selected, Proxy);
				EXPECT_EQ(&Selected->GetUniformExpressionCache(), &Proxy->GetUniformExpressionCache());
				Pending->SetMaterial_RenderThread(nullptr, {});
				EXPECT_EQ(&Pending->GetMaterialWithFallback(Level, Selected), Ready);
				EXPECT_EQ(Selected, Proxy);
			}
		});
	WaitForRenderingThread();
	Defaults.Reset();
	EXPECT_FALSE(Durin::DMaterial::GetDefaultMaterial());
	EXPECT_FALSE(Default->HasAnyInternalFlags(Durin::EObjectInternalFlags::RootSet));
	Durin::EnqueueRenderCommand("CheckDefaultMaterialClear", [](Durin::FRHICommandListImmediate&) {
		for (const auto Level : Durin::SupportedMaterialFeatureLevels)
			EXPECT_EQ(Durin::FMaterialRenderProxy::GetDefaultMaterial_RenderThread(Level), nullptr);
	});
	Durin::FPackagePath DefaultPath;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate(
		Durin::DMaterial::DefaultMaterialPackagePath, DefaultPath));
	ASSERT_TRUE(Durin::UnloadPackage(DefaultPath));
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
	WaitForRenderingThread();
}

TEST(FDefaultMaterialTests, MissingEngineContentLeavesDefaultMaterialUnset)
{
	Durin::DMaterial::ShutdownDefaultMaterials();
	Durin::FPackagePath DefaultPath;
	if (Durin::FPackagePath::TryCreate(
			Durin::DMaterial::DefaultMaterialPackagePath, DefaultPath))
	{
		Durin::UnloadPackage(DefaultPath);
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

TEST(FMaterialRenderRepresentationTests, TextureSamplingOverridesChangePayloadWithoutRecompiling)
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
	const auto Accepted = Root->GetGameThreadShaderMap();
	ASSERT_NE(Accepted, nullptr);
	ASSERT_EQ(Accepted->GetUniformExpressionSet().Layout.Identity.Version, CompiledMaterialRenderLayoutVersion);
	const auto ChildAccepted = Child->GetGameThreadShaderMap();
	ASSERT_TRUE(ChildAccepted);
	EXPECT_EQ(ChildAccepted, Accepted);
	const auto ReadFallback = [&] {
		return Testing::ReadMaterialProxy(*Child, [](const FMaterialRenderProxy& Proxy) -> std::optional<EMaterialTextureFallback> {
			if (!Proxy.EvaluateUniformExpressions_RenderThread()) return {};
			const auto Resources = Proxy.GetUniformExpressionCache().GetRepresentation().GetResources();
			if (Resources.size() != 1) return {};
			return Resources.front().Fallback;
		});
	};
	FResolvedMaterialParameter Resolved;
	ASSERT_TRUE(Child->ResolveParameterValueByInfo(Definition.GetParameterInfo(), Resolved));
	EXPECT_EQ(Resolved.Value.GetTexture().SamplerSource, Definition.Value.GetTexture().SamplerSource);
	EXPECT_EQ(ReadFallback(), EMaterialTextureFallback::FlatRGNormal);
	auto Value = Definition.Value;
	Value.GetTexture().SamplerSource = ESamplerSourceMode::SharedWrap;
	Value.GetTexture().TextureFallback = EMaterialTextureFallback::Black;
	ASSERT_TRUE(Child->SetParameterValueByInfo(Definition.GetParameterInfo(), Value));
	ASSERT_TRUE(Child->ResolveParameterValueByInfo(Definition.GetParameterInfo(), Resolved));
	EXPECT_EQ(Resolved.Value.GetTexture().SamplerSource, Value.GetTexture().SamplerSource);
	EXPECT_EQ(ReadFallback(), EMaterialTextureFallback::Black);
	EXPECT_EQ(Durin::Testing::CaptureMaterialShaderMap(*Child), ChildAccepted);
	ASSERT_TRUE(Root->SetParameterValueByInfo(Definition.GetParameterInfo(), Value));
	EXPECT_EQ(Root->GetGameThreadShaderMap(), Accepted);
	EXPECT_EQ(Durin::Testing::CaptureMaterialShaderMap(*Root)->ShaderMapId, Accepted->ShaderMapId);
	ASSERT_TRUE(Child->ClearParameterValueByInfo(Definition.GetParameterInfo()));
	ASSERT_TRUE(Child->ResolveParameterValueByInfo(Definition.GetParameterInfo(), Resolved));
	EXPECT_EQ(Resolved.Value.GetTexture().SamplerSource, Value.GetTexture().SamplerSource);
	EXPECT_EQ(ReadFallback(), EMaterialTextureFallback::Black);
	MarkAsGarbage(Child); MarkAsGarbage(Root); CollectGarbage(Durin::EObjectFlags::Standalone);
}
