#include "MaterialUniformTestSupport.h"
#include "Misc/MountPathTestSupport.h"
#include "RenderingThread.h"
#include "MaterialResourceTestSupport.h"
#include "MaterialRenderProxyUpdateTestSupport.h"
#include "Materials/MaterialRenderProxy.h"
#include "Rendering/StaticMeshBatchPublication.h"
#include "Materials/Material.h"
#include "Texture/Texture2D.h"
#include "Materials/MaterialExpressionIO.h"
#include "NativePackageUnloadTestSupport.h"
#include "AssetForge/Builtins/PBRMaterialParameters.h"
#include "Materials/MaterialShaderMap.h"
#include "Materials/MaterialCompilationConfiguration.h"
#include "Rendering/SceneInterface.h"
#include "MaterialRenderRepresentationTestFixture.h"
#include "EngineTestEnvironment.h"
#include "Rendering/StaticMeshBatchCollection.h"

TEST(FMaterialRenderRepresentationTests, SelectedMaterialOutlivesPublicationAndFailedReplacement)
{
	using namespace Durin;
	FMaterialRenderRepresentation Retained;
	uint32 Offset = 0;
	{
		auto Representation = MakeRenderFixture();
		Offset = std::ranges::find(Representation.GetLayout().Fields,
			FGuid{2, 0, 0, 1}, &FMaterialRenderField::ParameterId)->Offset;
		Retained = Representation;
		EXPECT_FALSE(Testing::EvaluateTestUniforms(Retained.GetLayout(), Representation, {
			{FGuid{2, 0, 0, 1}, FMaterialParameterValue::MakeScalar(std::numeric_limits<float>::quiet_NaN())}}));
		EXPECT_EQ(Representation.GetRecordId(), FMaterialRenderRepresentation().GetRecordId());
	}
	const auto Copy = Retained;
	float Value = 0;
	std::thread Reader([Copy, Offset, &Value] {
		Value = ReadFloat(Copy.GetUniformPayload(), Offset);
	});
	Reader.join();
	EXPECT_FLOAT_EQ(Value, 1.0f);
}

TEST(FMaterialRenderRepresentationTests, IndependentEvaluationsHaveDistinctIdsAndEqualContents)
{
	const auto First = MakeRenderFixture();
	const auto Second = MakeRenderFixture();
	EXPECT_NE(First.GetRecordId(), Second.GetRecordId());
	EXPECT_EQ(First.GetLayout().Identity, Second.GetLayout().Identity);
	EXPECT_TRUE(std::ranges::equal(First.GetResources(), Second.GetResources()));

	EXPECT_TRUE(std::ranges::equal(First.GetUniformPayload(), Second.GetUniformPayload()));
}

TEST(FMaterialRenderRepresentationTests, DefaultLayoutHasStableIdentityAndPacking)
{
	const Durin::FMaterialRenderLayout Layout =
		Durin::MakeErrorMaterialRenderLayout();
	ASSERT_TRUE(Durin::ValidateCompiledMaterialLayout(Layout));
	EXPECT_EQ(Layout.Identity.Version, Durin::CurrentMaterialRenderLayoutVersion);
	EXPECT_TRUE(Layout.Identity.Id.IsValid());
	EXPECT_EQ(Layout.UniformPayloadSize, 16u);
	EXPECT_EQ(Layout.UniformFieldCount, 0u);
	EXPECT_EQ(Layout.ResourceFieldCount, 0u);
	ASSERT_TRUE(Layout.Fields.empty());

	const Durin::FMaterialRenderRepresentation Error;
	EXPECT_EQ(Error.GetRecordId(), 0u);
	EXPECT_EQ(Error.GetLayout(), Durin::MakeErrorMaterialRenderLayout());
	EXPECT_EQ(Error.GetLayout().Identity.Version, Durin::CompiledMaterialRenderLayoutVersion);
	EXPECT_TRUE(Error.GetLayout().Fields.empty());
	ASSERT_EQ(Error.GetUniformPayload().size(), Durin::MaterialUniformHeaderBytes);
	EXPECT_TRUE(std::ranges::all_of(Error.GetUniformPayload(),
		[](std::byte Byte) { return Byte == std::byte{0}; }));
	EXPECT_TRUE(Error.GetResources().empty());

}

TEST(FMaterialProgramIdentityTests,
	CompiledLayoutSeparatesDynamicShaderAndPipelineIdentity)
{
	auto* Base = MakeExpandedMaterial("M5FixedPathBase");
	auto* Instance = Durin::NewObject<Durin::DMaterialInstanceConstant>();
	ASSERT_TRUE(Instance->SetParentEditorOnly(Base));

	const auto Initial = Durin::Testing::CaptureMaterialRepresentation(*Base);
	const auto InitialProperties = Base->GetMaterialResource()->GetEffectiveProperties();
	EXPECT_EQ(
		Initial.GetLayout().Identity,
		Base->GetGameThreadShaderMap()->GetUniformExpressionSet().Layout.Identity);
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
	const auto Dynamic = Durin::Testing::CaptureMaterialRepresentation(*Base);
	const auto DynamicProperties = Base->GetMaterialResource()->GetEffectiveProperties();
	const auto DynamicMap = Durin::Testing::CaptureMaterialShaderMap(*Base);
	EXPECT_FALSE(std::ranges::equal(
		Dynamic.GetUniformPayload(),
		Initial.GetUniformPayload()));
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
	EXPECT_EQ(Accepted->GetUniformExpressionSet().Layout.ResourceFieldCount, 5u);
	EXPECT_EQ(Accepted->GetUniformExpressionSet().ActiveParameters.size(), 7u);
	const auto LightData = Durin::Testing::CaptureMaterialRepresentation(*LightRust);
	const auto HeavyData = Durin::Testing::CaptureMaterialRepresentation(*HeavyRust);
	EXPECT_EQ(Durin::Testing::CaptureMaterialShaderMap(*LightRust), Accepted);
	EXPECT_EQ(Durin::Testing::CaptureMaterialShaderMap(*HeavyRust), Accepted);
	EXPECT_FLOAT_EQ(ReadParameterFloat(LightData, std::string("RustAmount")), 0.1f);
	EXPECT_FLOAT_EQ(ReadParameterFloat(HeavyData, std::string("RustAmount")), 0.9f);
	const auto MaskField = std::ranges::find(Accepted->GetUniformExpressionSet().Layout.Fields,
		Definitions[4].Name.ToString(), &FMaterialRenderField::ParameterId);
	ASSERT_NE(MaskField, Accepted->GetUniformExpressionSet().Layout.Fields.end());
	const auto LightBinding = GetMaterialBinding(LightData);
	const auto HeavyBinding = GetMaterialBinding(HeavyData);
	ASSERT_LT(MaskField->CompactIndex,
		HeavyBinding.Representation.GetResources().size());
	EXPECT_EQ(LightBinding.Representation.GetResources()[MaskField->CompactIndex].Fallback,
		EMaterialTextureFallback::Black);
	EXPECT_EQ(HeavyBinding.Representation.GetResources()[MaskField->CompactIndex].Fallback,
		EMaterialTextureFallback::White);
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
	Durin::FMaterialRenderProxyRef First =
		Durin::DMaterial::GetDefaultMaterial()->GetRenderProxy();
	Durin::FMaterialRenderProxyRef Second =
		Durin::DMaterial::GetDefaultMaterial()->GetRenderProxy();
	ASSERT_TRUE(First);
	EXPECT_EQ(First.GetReference(), Second.GetReference());

	Durin::FMaterialRenderRepresentation Resolved;
	Durin::EnqueueRenderCommand("CaptureDefaultMaterial",
		[First, &Resolved](Durin::FRHICommandListImmediate&) {
			const Durin::FMaterialRenderProxy* Selected = nullptr;
			const auto& Direct = First->GetMaterialWithFallback(First->GetFeatureLevel(), Selected);
			ASSERT_EQ(Selected, First.GetReference());
			Resolved = Selected->GetUniformExpressionCache().Representation;
			EXPECT_EQ(Direct.GetShadingModel(), Durin::EMaterialShadingModel::DefaultLit);
			EXPECT_FALSE(Direct.IsTwoSided());
			Durin::FStaticMeshBatchCaptureContext Capture;
			ASSERT_TRUE(Direct.GetRenderingThreadShaderMap());
			constexpr auto Reason = Durin::EMaterialFallbackReason::MissingProxy;
			const auto Before = Durin::GetMaterialFallbackDiagnosticsSnapshot().Get(Reason);
			EXPECT_EQ(Capture.ResolveMaterial(nullptr), First.GetReference());
			EXPECT_EQ(Durin::GetMaterialFallbackDiagnosticsSnapshot().Get(Reason), Before + 1u);
			for (const auto Level : Durin::SupportedMaterialFeatureLevels)
			{
				if (Level > Durin::FSceneInterface::GetDefaultFeatureLevel()) continue;
				auto* Proxy = Durin::FMaterialRenderProxy::GetDefaultMaterial_RenderThread(Level);
				ASSERT_NE(Proxy, nullptr);
				const auto* Ready = Proxy->GetMaterialNoFallback(Level);
				ASSERT_NE(Ready, nullptr);
				EXPECT_EQ(Ready->GetRenderingThreadShaderMap()->GetCompilationOutput().FeatureLevel, Level);
				EXPECT_TRUE(Ready->GetRenderingThreadShaderMap()->IsCompleteDefaultSurface());
				auto Pending = Durin::MakeRefCount<Durin::FMaterialRenderProxy>(Level);
				Durin::Testing::ApplyMaterialTestState(*Pending, {.bIsCompiling = true});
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
	const auto Binding = GetMaterialBinding(Resolved);
	EXPECT_EQ(Binding.BaseColor, Durin::FVector4f(0.f, 0.f, 0.f, 1.f));
	EXPECT_EQ(Binding.Normal, Durin::FVector3f(0.0f, 0.0f, 1.0f));
	EXPECT_FLOAT_EQ(Binding.Metallic, 0.0f);
	EXPECT_FLOAT_EQ(Binding.Roughness, 0.5f);
	EXPECT_FLOAT_EQ(Binding.AmbientOcclusion, 1.0f);
	EXPECT_EQ(Binding.Emissive, Durin::FVector3f(0.0f));
	EXPECT_NE(Resolved.GetRecordId(), 0u);

	Defaults.Reset();
	EXPECT_FALSE(Durin::DMaterial::GetDefaultMaterial());
	First = {};
	Second = {};
	Durin::FPackagePath DefaultPath;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate(
		Durin::DMaterial::DefaultMaterialPackagePath, DefaultPath));
	ASSERT_TRUE(Durin::UnloadPackage(DefaultPath));
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
	WaitForRenderingThread();
}

TEST(FDefaultMaterialTests, MissingEngineContentSelectsErrorTerminal)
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
	constexpr auto Reason = Durin::EMaterialFallbackReason::DefaultAssetUnavailable;
	const auto Before = Durin::GetMaterialFallbackDiagnosticsSnapshot().Get(Reason);
	EXPECT_FALSE(Durin::DMaterial::InitDefaultMaterials());
	EXPECT_FALSE(Durin::DMaterial::GetDefaultMaterial());
	EXPECT_EQ(Durin::GetMaterialFallbackDiagnosticsSnapshot().Get(Reason), Before + 1u);
	const Durin::FMaterialRenderRepresentation Error;
	const auto Binding = GetMaterialBinding(Error);
	EXPECT_EQ(Binding.BaseColor, Durin::FVector4f(1.0f, 0.0f, 1.0f, 1.0f));
	Durin::DMaterial::ShutdownDefaultMaterials();
}

TEST(FMaterialRenderRepresentationTests, RejectsMalformedLayoutsAtTheBoundary)
{
	using namespace Durin;
	auto Layout = MakeRenderFixture().GetLayout();
	Layout.Fields.front().Offset = Layout.UniformPayloadSize;
	EXPECT_FALSE(ValidateCompiledMaterialLayout(Layout));
	Layout = MakeRenderFixture().GetLayout();
	++Layout.Identity.Version;
	EXPECT_FALSE(ValidateCompiledMaterialLayout(Layout));
}

TEST(FMaterialRenderRepresentationTests, EvaluatesValuesIntoCompactSlots)
{
	using namespace Durin;
	FMaterialRenderRepresentation Representation;
	ASSERT_TRUE(Testing::EvaluateTestUniforms(MakeRenderFixture().GetLayout(), Representation, {
		{FGuid{1,0,0,1}, FMaterialParameterValue::MakeVector(FVector3(0.2, 0.4, 0.6))},
		{FGuid{2,0,0,1}, FMaterialParameterValue::MakeScalar(0.35f)}}));
	EXPECT_FLOAT_EQ(ReadFloat(Representation.GetUniformPayload(), 16), 0.2f);
	EXPECT_FLOAT_EQ(ReadFloat(Representation.GetUniformPayload(), 20), 0.4f);
	EXPECT_FLOAT_EQ(ReadFloat(Representation.GetUniformPayload(), 24), 0.6f);
	EXPECT_FLOAT_EQ(ReadFloat(Representation.GetUniformPayload(), 32), 0.35f);
	EXPECT_EQ(Representation.GetUniformPayload().size(), 48u);
	EXPECT_TRUE(Representation.GetResources().empty());
}

TEST(FMaterialRenderRepresentationTests, MaterialSnapshotsResolveThroughTheSelectedLayout)
{
	Durin::DMaterial* Base = MakeExpandedMaterial("RepresentationBase");
	Durin::FMaterialStaticProperties OpacityProperties = Base->GetStaticProperties();
	OpacityProperties.BlendMode = Durin::EMaterialBlendMode::Translucent;
	ASSERT_TRUE(Base->SetStaticProperties(OpacityProperties));
	auto* Instance =
		Durin::NewObject<Durin::DMaterialInstanceConstant>();
	ASSERT_TRUE(Instance->SetParentEditorOnly(Base));
	ASSERT_TRUE(Base->SetVectorParameterValue(
		Durin::AssetForge::Builtins::MaterialParameters::BaseColorName(), Durin::FVector3(0.15, 0.25, 0.35)));
	ASSERT_TRUE(Base->SetScalarParameterValue(
		Durin::AssetForge::Builtins::MaterialParameters::OpacityName(), 0.45f));
	ASSERT_TRUE(Instance->SetScalarParameterValue(Durin::AssetForge::Builtins::MaterialParameters::RoughnessName(), 0.25f));

	const auto RenderData = Durin::Testing::CaptureMaterialRepresentation(*Instance);
	const auto Binding = GetMaterialBinding(RenderData);
	EXPECT_FLOAT_EQ(Binding.BaseColor.r, 0.15f);
	EXPECT_FLOAT_EQ(Binding.BaseColor.g, 0.25f);
	EXPECT_FLOAT_EQ(Binding.BaseColor.b, 0.35f);
	EXPECT_FLOAT_EQ(Binding.BaseColor.a, 0.45f);
	EXPECT_FLOAT_EQ(Binding.Roughness, 0.25f);
	EXPECT_NE(RenderData.GetRecordId(), 0u);
	using Role = Durin::AssetForge::Builtins::MaterialParameters::EMaterialBuiltinParameterRole;
	using Kind = Durin::AssetForge::Builtins::MaterialParameters::EMaterialBuiltinParameterKind;
	const auto BaseId = Durin::AssetForge::Builtins::MaterialParameters::BaseColorName().ToString();
	EXPECT_FLOAT_EQ(ReadParameterFloat(RenderData, BaseId, 0), 0.15f);
	EXPECT_FLOAT_EQ(ReadParameterFloat(RenderData, BaseId, 1), 0.25f);
	EXPECT_FLOAT_EQ(ReadParameterFloat(RenderData, BaseId, 2), 0.35f);
	EXPECT_FLOAT_EQ(ReadParameterFloat(RenderData,
		Durin::AssetForge::Builtins::MaterialParameters::OpacityName().ToString()), 0.45f);
	EXPECT_FLOAT_EQ(ReadParameterFloat(RenderData,
		Durin::AssetForge::Builtins::MaterialParameters::RoughnessName().ToString()), 0.25f);
}

TEST(FMaterialRenderRepresentationTests, CompilationPreservesAuthoredInputsAndRejectsNonFinitePayloads)
{
	Durin::DMaterial* Material = MakeExpandedMaterial("CanonicalPBRMaterial");
	ASSERT_TRUE(Material->SetVectorParameterValue(Durin::AssetForge::Builtins::MaterialParameters::BaseColorName(), Durin::FVector3(2.0, -1.0, 0.0)));
	ASSERT_TRUE(Material->SetVectorParameterValue(Durin::AssetForge::Builtins::MaterialParameters::NormalName(), Durin::FVector3(0.0)));
	ASSERT_TRUE(Material->SetScalarParameterValue(Durin::AssetForge::Builtins::MaterialParameters::MetallicName(), 2.0f));
	ASSERT_TRUE(Material->SetScalarParameterValue(Durin::AssetForge::Builtins::MaterialParameters::RoughnessName(), 2.5f));
	ASSERT_TRUE(Material->SetScalarParameterValue(Durin::AssetForge::Builtins::MaterialParameters::AmbientOcclusionName(), -1.0f));
	ASSERT_TRUE(Material->SetVectorParameterValue(Durin::AssetForge::Builtins::MaterialParameters::EmissiveName(), Durin::FVector3(100.0, -2.0, 4.0)));
	ASSERT_TRUE(Material->SetScalarParameterValue(Durin::FName("BaseColorUVChannel"), 2.6f));
	ASSERT_TRUE(Material->SetVector2ParameterValue(Durin::FName("BaseColorUVScale"), Durin::FVector2(2.0, -3.0)));
	ASSERT_TRUE(Material->SetVector2ParameterValue(Durin::FName("BaseColorUVOffset"), Durin::FVector2(2048.0, -2048.0)));
	Durin::DTexture2D* WrongUsageTexture = Durin::NewObject<Durin::DTexture2D>();
	ASSERT_TRUE(Material->SetTextureParameterValue(Durin::AssetForge::Builtins::MaterialParameters::NormalTextureName(), WrongUsageTexture));

	const auto Binding = GetMaterialBinding(Durin::Testing::CaptureMaterialRepresentation(*Material));
	EXPECT_EQ(Binding.BaseColor, Durin::FVector4f(2.0f, -1.0f, 0.0f, 1.0f));
	EXPECT_EQ(Binding.Normal, Durin::FVector3f(0.0f));
	EXPECT_FLOAT_EQ(Binding.Metallic, 2.0f);
	EXPECT_FLOAT_EQ(Binding.Roughness, 2.5f);
	EXPECT_FLOAT_EQ(Binding.AmbientOcclusion, -1.0f);
	EXPECT_EQ(Binding.Emissive, Durin::FVector3f(100.0f, -2.0f, 4.0f));
	EXPECT_FLOAT_EQ(Binding.UVChannels[0], 2.6f);
	EXPECT_EQ(Binding.UVScales[0], Durin::FVector2f(2.0f, -3.0f));
	EXPECT_EQ(Binding.UVOffsets[0], Durin::FVector2f(2048.0f, -2048.0f));
	EXPECT_FALSE(Binding.Textures[1]);

	EXPECT_FALSE(Material->SetScalarParameterValue(Durin::AssetForge::Builtins::MaterialParameters::RoughnessName(),
		std::numeric_limits<float>::quiet_NaN()));
	EXPECT_FLOAT_EQ(GetMaterialBinding(Durin::Testing::CaptureMaterialRepresentation(*Material)).Roughness, 2.5f);
	EXPECT_NE(Durin::Testing::CaptureMaterialRepresentation(*Material).GetRecordId(), 0u);

	Durin::MarkAsGarbage(WrongUsageTexture);
	Durin::MarkAsGarbage(Material);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialRenderRepresentationTests, CompiledLayoutPreservesTypedValuesAndSampling)
{
	using namespace Durin;
	const FGuid UV = FGuid::NewGuid(), Tint = FGuid::NewGuid(), Texture = FGuid::NewGuid();
	const std::array<FMaterialCompilerParameterDeclaration, 3> Parameters{{
		{UV, EMaterialParameterType::Vector2}, {Tint, EMaterialParameterType::Vector4},
		{Texture, EMaterialParameterType::Texture}}};
	const auto Compiled = CompileMaterialLayout(Parameters);
	ASSERT_TRUE(Compiled);
	FMaterialRenderRepresentation Representation;
	ASSERT_TRUE(Testing::EvaluateTestUniforms(Compiled.Layout, Representation, {
		{UV, FMaterialParameterValue::MakeVector2(FVector2(2.0, 3.0))},
		{Tint, FMaterialParameterValue::MakeVector4(FVector4(0.1, 0.2, 0.3, 0.4))},
		{Texture, FMaterialParameterValue::MakeTexture(nullptr, ESamplerSourceMode::SharedClamp, EMaterialTextureFallback::FlatRGNormal)}}));
	EXPECT_EQ(Representation.GetLayout().Identity, Compiled.Layout.Identity);
	ASSERT_EQ(Representation.GetResources().size(), 1u);
	EXPECT_FALSE(Representation.GetResources()[0].Sampler);
	EXPECT_EQ(Representation.GetResources()[0].Fallback, EMaterialTextureFallback::FlatRGNormal);
	for (const auto& Field : Compiled.Layout.Fields)
	{
		if (Field.ParameterId == UV)
		{
			EXPECT_FLOAT_EQ(ReadFloat(Representation.GetUniformPayload(), Field.Offset), 2.0f);
			EXPECT_FLOAT_EQ(ReadFloat(Representation.GetUniformPayload(), Field.Offset + 4), 3.0f);
			EXPECT_FLOAT_EQ(ReadFloat(Representation.GetUniformPayload(), Field.Offset + 8), 0.0f);
		}
		if (Field.ParameterId == Tint)
			EXPECT_FLOAT_EQ(ReadFloat(Representation.GetUniformPayload(), Field.Offset + 12), 0.4f);
	}
	EXPECT_TRUE(std::ranges::all_of(Representation.GetUniformPayload().first(MaterialUniformHeaderBytes),
		[](std::byte Byte) { return Byte == std::byte{}; }));
	EXPECT_FALSE(Testing::EvaluateTestUniforms(Compiled.Layout, Representation, {
		{Texture, FMaterialParameterValue::MakeTexture(nullptr, {}, static_cast<EMaterialTextureFallback>(255))}}));
	EXPECT_FALSE(Testing::EvaluateTestUniforms(Compiled.Layout, Representation, {
		{Texture, FMaterialParameterValue::MakeTextureCube(nullptr)}}));
	const auto Cube = CompileMaterialLayout(std::array{FMaterialCompilerParameterDeclaration{
		Texture, EMaterialParameterType::Texture, EMaterialTextureDimension::TextureCube}});
	ASSERT_TRUE(Cube);
	ASSERT_TRUE(Testing::EvaluateTestUniforms(Cube.Layout, Representation, {}));
	ASSERT_EQ(Representation.GetResources().size(), 1u);
	EXPECT_EQ(Representation.GetResources()[0].Dimension, EMaterialTextureDimension::TextureCube);
	EXPECT_EQ(Representation.GetResources()[0].Fallback, EMaterialTextureFallback::White);
	const auto Empty = CompileMaterialLayout({});
	ASSERT_TRUE(Empty);
	ASSERT_TRUE(Testing::EvaluateTestUniforms(Empty.Layout, Representation, {}));
	EXPECT_TRUE(Representation.GetResources().empty());
	EXPECT_EQ(Representation.GetUniformPayload().size(), MaterialUniformHeaderBytes);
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
	const auto Add = [&](MIR::FInstruction Opcode, EMaterialProgramValueType Type,
		std::vector<FMaterialExpressionInput> Inputs = {}, FGuid Id = {}) {
		return Testing::MakeLink(Graph.Add(Opcode, Type, std::move(Inputs), Id, {}, Definitions));
	};
	const auto Texture = Add(MIR::FInstruction{MIR::FParameter{MIR::EParameter::TextureParameter, {}}}, EMaterialProgramValueType::Texture2D, {}, Definition.Id);
	const auto UV = Add(MIR::FInstruction{MIR::FConstant{}}, EMaterialProgramValueType::Float2);
	const auto Sample = Add(MIR::FInstruction{MIR::FTextureRead{EMaterialTextureReadMode::Implicit, MIR::ETexture::TextureSample2D, false}}, EMaterialProgramValueType::Float4, {Texture, UV});
	Graph.Outputs.Get(EMaterialProperty::MP_BaseColor) = Add(MIR::FInstruction{MIR::FSwizzle{}}, EMaterialProgramValueType::Float3, {Sample});
	ASSERT_TRUE(Graph.Apply(*Root));
	ASSERT_TRUE(FinishMaterialCompileForTest(*Root));
	ASSERT_TRUE(Child->SetParentEditorOnly(Root));
	const auto Accepted = Root->GetGameThreadShaderMap();
	ASSERT_NE(Accepted, nullptr);
	ASSERT_EQ(Accepted->GetUniformExpressionSet().Layout.Identity.Version, CompiledMaterialRenderLayoutVersion);
	const auto ChildAccepted = Child->GetGameThreadShaderMap();
	ASSERT_TRUE(ChildAccepted);
	EXPECT_EQ(ChildAccepted, Accepted);
	auto Binding = GetMaterialBinding(Durin::Testing::CaptureMaterialRepresentation(*Child));
	ASSERT_EQ(Binding.Representation.GetResources().size(), 1u);
	FResolvedMaterialParameter Resolved;
	ASSERT_TRUE(Child->ResolveParameterValueByInfo(Definition.GetParameterInfo(), Resolved));
	EXPECT_EQ(Resolved.Value.GetTexture().SamplerSource, Definition.Value.GetTexture().SamplerSource);
	EXPECT_EQ(Binding.Representation.GetResources()[0].Fallback, EMaterialTextureFallback::FlatRGNormal);
	auto Value = Definition.Value;
	Value.GetTexture().SamplerSource = ESamplerSourceMode::SharedWrap;
	Value.GetTexture().TextureFallback = EMaterialTextureFallback::Black;
	ASSERT_TRUE(Child->SetParameterValueByInfo(Definition.GetParameterInfo(), Value));
	Binding = GetMaterialBinding(Durin::Testing::CaptureMaterialRepresentation(*Child));
	ASSERT_TRUE(Child->ResolveParameterValueByInfo(Definition.GetParameterInfo(), Resolved));
	EXPECT_EQ(Resolved.Value.GetTexture().SamplerSource, Value.GetTexture().SamplerSource);
	EXPECT_EQ(Binding.Representation.GetResources()[0].Fallback, EMaterialTextureFallback::Black);
	EXPECT_EQ(Durin::Testing::CaptureMaterialShaderMap(*Child), ChildAccepted);
	ASSERT_TRUE(Root->SetParameterValueByInfo(Definition.GetParameterInfo(), Value));
	EXPECT_EQ(Root->GetGameThreadShaderMap(), Accepted);
	EXPECT_EQ(Durin::Testing::CaptureMaterialShaderMap(*Root)->ShaderMapId, Accepted->ShaderMapId);
	ASSERT_TRUE(Child->ClearParameterValueByInfo(Definition.GetParameterInfo()));
	Binding = GetMaterialBinding(Durin::Testing::CaptureMaterialRepresentation(*Child));
	ASSERT_TRUE(Child->ResolveParameterValueByInfo(Definition.GetParameterInfo(), Resolved));
	EXPECT_EQ(Resolved.Value.GetTexture().SamplerSource, Value.GetTexture().SamplerSource);
	EXPECT_EQ(Binding.Representation.GetResources()[0].Fallback, EMaterialTextureFallback::Black);
	MarkAsGarbage(Child); MarkAsGarbage(Root); CollectGarbage(Durin::EObjectFlags::Standalone);
}
