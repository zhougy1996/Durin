#include "Asset/AssetCompilingManager.h"
#include "Asset/Load.h"
#include "AssetForge/Builtins/PBRMaterialParameters.h"
#include "AssetForge/Builtins/PBRSurfaceMaterial.h"
#include "AssetForge/Builtins/StandardMaterialFunctions.h"
#include "CoreMinimal.h"
#include "DObject/Package.h"
#include "MaterialTestSupport.h"
#include "Materials/MaterialExpressionFunctionCall.h"
#include "Materials/MaterialExpressionVector.h"
#include "Materials/MaterialFunction.h"
#include "Materials/MaterialInstance.h"
#include "Materials/MaterialProgramCompiler.h"
#include "Materials/MaterialShaderMap.h"
#include "TexturedSurfaceTestFixture.h"
#include "NativeDObjectTestSupport.h"
#include "NativePackageUnloadTestSupport.h"
#include "Texture/Texture.h"
#include "Texture/Texture2D.h"
#include "TypedMaterialGraphTestFixture.h"
#include <gtest/gtest.h>

namespace
{
	using namespace Durin;

	class FTexturedSurfaceTests : public testing::Test, protected Testing::FTexturedSurfaceFixture
	{
	protected:
		auto SetUp() -> void override { Initialize(); }
	};
}

TEST_F(FTexturedSurfaceTests, FreshInstanceReusesResidentProgramUntilStaticSwitchChanges)
{
	auto* Base = LoadBase();
	ASSERT_TRUE(Base);
	FAssetCompilingManager::Get().FinishAllCompilation();
	const auto Installed = Base->GetGameThreadShaderMap();
	ASSERT_TRUE(Installed);
	ASSERT_TRUE(Installed->ShaderMapId.IsValid());
	// Retain the installed program across a clean reload of the same authored graph.
	ASSERT_TRUE(UnloadPackage(BasePath));
	Base = LoadBase();
	ASSERT_TRUE(Base);
	Base->SetEditCompileMode(EMaterialEditCompileMode::Manual);

	TStrongObjectPtr<DMaterialInstanceConstant> Instance(NewObject<DMaterialInstanceConstant>());
	ASSERT_TRUE(Instance->SetParentEditorOnly(Base));
	ASSERT_TRUE(Instance->SetStaticBoolOverrideByInfo({.Name = "UseDetail"}, false));
	const auto Metallic = AssetForge::Builtins::MaterialParameters::MetallicName();
	ASSERT_TRUE(Instance->SetScalarParameterValue(Metallic, 0.81f));
	Instance->CacheResourceShadersForRendering(EMaterialShaderPrecompileMode::Background);
	EXPECT_TRUE(Instance->GetMaterialResourceStatus().IsReady());
	EXPECT_FALSE(Instance->HasPendingCompilation());
	EXPECT_EQ(Instance->GetGameThreadShaderMap(), Installed);
	float RetainedMetallic = 0;
	ASSERT_TRUE(Instance->GetScalarParameterValue(Metallic, RetainedMetallic));
	EXPECT_FLOAT_EQ(RetainedMetallic, 0.81f);
	ASSERT_TRUE(Instance->SetStaticBoolOverrideByInfo({.Name = "UseDetail"}, true));
	Instance->CacheResourceShadersForRendering(EMaterialShaderPrecompileMode::Background);
	FAssetCompilingManager::Get().FinishAllCompilation();
	ASSERT_TRUE(Instance->GetGameThreadShaderMap());
	EXPECT_NE(Instance->GetGameThreadShaderMap()->ShaderMapId, Installed->ShaderMapId);
	auto* Dynamic = DMaterialInstanceDynamic::Create(Instance.Get(), nullptr, "StaticOverrideDynamic");
	ASSERT_TRUE(Dynamic);
	EXPECT_EQ(Dynamic->GetGameThreadShaderMap(), Instance->GetGameThreadShaderMap());
	EXPECT_FALSE(Dynamic->SetStaticBoolOverrideByInfo({.Name = "UseDetail"}, false));
	MarkAsGarbage(Dynamic);
}

TEST_F(FTexturedSurfaceTests, LegacyStaticSwitchRecoversNameAndOrphanCanBeRemoved)
{
	auto* Instance = LoadInstance();
	ASSERT_TRUE(Instance);
	ASSERT_TRUE(Instance->SetStaticBoolOverrideByInfo({.Name = "UseDetail"}, true, false));
	ASSERT_EQ(Instance->GetStaticBoolOverrides().size(), 1u);
	const auto StaticBoolId = Instance->GetStaticBoolOverrides().front().DeclarationId;
	// Reproduce a source record written before overrides stored parameter info.
	auto* Property = Instance->GetClass()->FindPropertyByName("StaticParametersRuntime");
	ASSERT_NE(Property, nullptr);
	auto& Legacy = Property->ContainerPtrToValuePtr<FStaticParameterSetRuntimeData>(Instance)->StaticSwitchParameters;
	EXPECT_FALSE(Instance->ClearOrphanedStaticBoolOverride(StaticBoolId));
	Legacy.front().ParameterInfo = {};
	Legacy.front().bOverride = true;
	EXPECT_FALSE(SnapshotMaterialCompilerInput(*Instance, {.CompilerIdentity = "LegacySwitch"}));
	Legacy.front().bOverride = false;
	const auto OrphanId = FGuid::NewGuid();
	Legacy.push_back({OrphanId, false, {}, false});
	ASSERT_TRUE(SavePackage(Instance->GetPackage()));
	ASSERT_NO_FATAL_FAILURE(Unload(EAssetPackageUnloadPolicy::RejectUnsaved));
	auto* Loaded = LoadInstance();
	ASSERT_TRUE(Loaded);
	ASSERT_EQ(Loaded->GetStaticBoolOverrides().size(), 2u);
	ASSERT_TRUE(Loaded->ClearOrphanedStaticBoolOverride(OrphanId));
	EXPECT_FALSE(Loaded->ClearOrphanedStaticBoolOverride(StaticBoolId));
	ASSERT_TRUE(SavePackage(Loaded->GetPackage()));
	EXPECT_EQ(Loaded->GetStaticBoolOverrides().front(),
		(FMaterialStaticBoolOverride{StaticBoolId, true, {.Name = "UseDetail"}, false}));
}

TEST_F(FTexturedSurfaceTests, MaterialInstanceAssetsRoundTripParentAndOverrides)
{
	auto* Instance = LoadInstance();
	ASSERT_TRUE(Instance);
	auto* Base = Cast<DMaterial>(Instance->GetParent());
	ASSERT_TRUE(Base);
	FMaterialStaticProperties StaticProperties;
	StaticProperties.BlendMode = EMaterialBlendMode::Masked;
	StaticProperties.ShadingModel = EMaterialShadingModel::Unlit;
	StaticProperties.bTwoSided = true;
	StaticProperties.DepthWritePolicy = EMaterialDepthWritePolicy::Enabled;
	StaticProperties.OpacityMaskThreshold = 0.4f;
	ASSERT_TRUE(Base->SetStaticProperties(StaticProperties));
	const auto SavedStateId = Base->GetStateId();
	const auto SavedMapId = Base->GetMaterialResource()->GetShaderMapId();
	ASSERT_TRUE(SavedMapId.IsValid());
	ASSERT_TRUE(SavePackage(Base->GetPackage()));

	ASSERT_TRUE(Instance->SetVector2ParameterValue("BaseColorUVOffset", FVector2(-.5, .125)));
	ASSERT_TRUE(SavePackage(Instance->GetPackage()));
	const auto InstanceData = FindPackageExact(InstancePath);
	ASSERT_TRUE(InstanceData);
	EXPECT_TRUE(std::ranges::contains(InstanceData->Dependencies, BasePath));
	EXPECT_TRUE(std::ranges::contains(InstanceData->Dependencies, TexturePath));
	ASSERT_FALSE(Instance->GetPackage()->IsDirty());
	EXPECT_FALSE(Instance->SetScalarParameterValue(FName("UnknownParameter"), 0.2f));
	EXPECT_FALSE(Instance->SetVectorParameterValue(AssetForge::Builtins::MaterialParameters::OpacityName(), FVector3(0.2)));
	EXPECT_FALSE(Instance->GetPackage()->IsDirty());
	ASSERT_NO_FATAL_FAILURE(Unload(EAssetPackageUnloadPolicy::RejectUnsaved));

	auto* Loaded = LoadInstance();
	ASSERT_TRUE(Loaded);
	DTexture* LoadedTexture = nullptr;
	ASSERT_TRUE(Loaded->GetTextureParameterValue(
		AssetForge::Builtins::MaterialParameters::BaseColorTextureName(), LoadedTexture));
	ASSERT_NE(LoadedTexture, nullptr);
	ASSERT_TRUE(LoadedTexture->FinishCachePlatformData(10.0));
	(void)FAssetCompilingManager::Get().FinishAllCompilation();
	EXPECT_EQ(Loaded->GetStaticProperties(), StaticProperties);
	FVector3 RetainedBaseColor;
	ASSERT_TRUE(Loaded->GetVectorParameterValue(AssetForge::Builtins::MaterialParameters::BaseColorName(), RetainedBaseColor));
	ExpectColorNear(FVector4f(FVector3f(RetainedBaseColor), 1.f), FVector4f(.2f, .4f, .6f, 1.f));
	float Retained = 0;
	ASSERT_TRUE(Loaded->GetScalarParameterValue(AssetForge::Builtins::MaterialParameters::MetallicName(), Retained));
	EXPECT_FLOAT_EQ(Retained, 0.8f);
	ASSERT_TRUE(Loaded->GetScalarParameterValue(AssetForge::Builtins::MaterialParameters::RoughnessName(), Retained));
	EXPECT_FLOAT_EQ(Retained, 0.7f);
	ASSERT_TRUE(Loaded->GetScalarParameterValue(FName("BaseColorUVChannel"), Retained));
	EXPECT_FLOAT_EQ(Retained, 2.f);
	FVector2 RetainedUV;
	ASSERT_TRUE(Loaded->GetVector2ParameterValue(FName("BaseColorUVScale"), RetainedUV));
	EXPECT_EQ(RetainedUV, FVector2(2.0, -1.0));
	ASSERT_TRUE(Loaded->GetVector2ParameterValue(FName("BaseColorUVOffset"), RetainedUV));
	EXPECT_EQ(RetainedUV, FVector2(-.5, .125));
	auto* LoadedBase = Cast<DMaterial>(Loaded->GetParent());
	ASSERT_TRUE(LoadedBase);
	EXPECT_EQ(LoadedBase->GetStateId(), SavedStateId);
	EXPECT_EQ(LoadedBase->GetMaterialResource()->GetShaderMapId(), SavedMapId);
	LoadedBase->SetVectorParameterValue(AssetForge::Builtins::MaterialParameters::BaseColorName(), FVector3(0.6, 0.4, 0.2));
	ASSERT_TRUE(Loaded->GetVectorParameterValue(AssetForge::Builtins::MaterialParameters::BaseColorName(), RetainedBaseColor));
	ExpectColorNear(FVector4f(FVector3f(RetainedBaseColor), 1.f), FVector4f(.6f, .4f, .2f, 1.f));
}

TEST_F(FTexturedSurfaceTests, DuplicateInheritsTextureAfterClearingExplicitNullAndLocalOverride)
{
	auto* Source = LoadInstance();
	ASSERT_TRUE(Source);
	const auto Name = AssetForge::Builtins::MaterialParameters::BaseColorTextureName();
	DTexture* Checker = nullptr;
	ASSERT_TRUE(Source->GetTextureParameterValue(Name, Checker));
	ASSERT_TRUE(Checker);
	ASSERT_TRUE(Checker->FinishCachePlatformData(10.0));
	EXPECT_EQ(Checker->GetObjectPath(), Testing::MakePackageLeafAssetObjectPathForTests(TexturePath).ToString());
	auto* Duplicate = Cast<DMaterialInstance>(DuplicateObject(Source, GetTransientPackage(), "DuplicateOverrideResult").value());
	ASSERT_TRUE(Duplicate);
	EXPECT_EQ(Duplicate->GetParent(), Source->GetParent());
	TStrongObjectPtr<DMaterialInstanceConstant> Child(NewObject<DMaterialInstanceConstant>());
	ASSERT_TRUE(Child->SetParentEditorOnly(Duplicate));
	DTexture* Texture = nullptr;
	ASSERT_TRUE(Child->GetTextureParameterValue(Name, Texture));
	EXPECT_EQ(Texture, Checker);
	ASSERT_TRUE(Child->SetTextureParameterValue(Name, nullptr));
	ASSERT_TRUE(Child->GetTextureParameterValue(Name, Texture));
	EXPECT_EQ(Texture, nullptr);
	ASSERT_TRUE(Child->ClearParameterValueByInfo({.Name = Name}));
	ASSERT_TRUE(Child->GetTextureParameterValue(Name, Texture));
	EXPECT_EQ(Texture, Checker);
	ASSERT_TRUE(Duplicate->ClearParameterValueByInfo({.Name = Name}));
	ASSERT_TRUE(Child->GetTextureParameterValue(Name, Texture));
	EXPECT_EQ(Texture, nullptr);
	auto* Base = Cast<DMaterial>(Source->GetParent());
	ASSERT_TRUE(Base);
	auto* Replacement = NewObject<DTexture2D>();
	ASSERT_TRUE(Base->SetTextureParameterValue(Name, Replacement));
	ASSERT_TRUE(Child->GetTextureParameterValue(Name, Texture));
	EXPECT_EQ(Texture, Replacement);
	ASSERT_TRUE(Source->GetTextureParameterValue(Name, Texture));
	EXPECT_EQ(Texture, Checker);
	MarkAsGarbage(Duplicate);
}

TEST_F(FTexturedSurfaceTests, ReparentingToFunctionCallerPreservesIndependentUVOverrides)
{
	using namespace AssetForge::Builtins;
	auto Recipe = MakePBRSurfaceMaterialMRExpressions();
	auto* Parent = LoadInstance();
	ASSERT_TRUE(Parent);

	// Feed the authored normal into SampleNormal without rebuilding any PBR inputs.
	constexpr auto SampleNormal = EStandardMaterialFunction::SampleNormal;
	TStrongObjectPtr<DMaterialFunction> Function(NewObject<DMaterialFunction>());
	ASSERT_TRUE(MakeStandardMaterialFunctionExpressions(SampleNormal).Apply(*Function));
	auto Call = Testing::MakeGraphExpression<DMaterialExpressionFunctionCall>();
	ASSERT_TRUE(Call->SetMaterialFunction(Function.Get()));
	const auto NormalInput = Call->FindInputBindingIndex(StandardMaterialPortId(SampleNormal, 4));
	ASSERT_GE(NormalInput, 0);
	auto& Normal = Recipe.Outputs.Get(EMaterialProperty::MP_Normal).Connection;
	const auto* Blend = Cast<DMaterialExpressionBlendNormalsRNM>(Normal.Expression.Get());
	ASSERT_NE(Blend, nullptr);
	ASSERT_TRUE(Call->GetInput(0));
	*Call->GetInput(0) = {Blend->Detail.Connection.Expression.Get(), static_cast<int32>(EMaterialSampleOutput::Texture)};
	Call->FunctionInputs[NormalInput].Input = Normal;
	Normal = {Call.Get(), 0, Function->GetFunctionSignature().Outputs.front().Id};
	Recipe.Expressions.emplace_back(Call.Get());
	TStrongObjectPtr<DMaterial> Current(NewObject<DMaterial>());
	ASSERT_TRUE(Recipe.Apply(*Current));
	ASSERT_TRUE(FinishMaterialCompileForTest(*Current)) << FormatMaterialProgramDiagnostics(Current->GetMaterialResourceDiagnostics());

	// A nonidentity override on one map must never become a shared UV default.
	TStrongObjectPtr<DMaterialInstanceConstant> Child(NewObject<DMaterialInstanceConstant>());
	ASSERT_TRUE(Child->SetParentEditorOnly(Parent));
	ASSERT_TRUE(Parent->SetParentEditorOnly(Current.Get()));
	FVector2 UV;
	ASSERT_TRUE(Child->GetVector2ParameterValue("BaseColorUVScale", UV));
	EXPECT_EQ(UV, FVector2(2, -1));
	ASSERT_TRUE(Child->GetVector2ParameterValue("NormalUVScale", UV));
	EXPECT_EQ(UV, FVector2(4, 5));
	ASSERT_TRUE(Child->GetVector2ParameterValue("NormalUVOffset", UV));
	EXPECT_EQ(UV, FVector2(.25, -.5));
	float Value = 0;
	ASSERT_TRUE(Child->GetScalarParameterValue("BaseColorUVChannel", Value));
	EXPECT_EQ(Value, 2.f);
	ASSERT_TRUE(Child->GetScalarParameterValue("NormalUVRotation", Value));
	EXPECT_EQ(Value, .2f);
}
