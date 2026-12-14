#include "MaterialResourceTestSupport.h"
#include "Materials/MaterialShaderMap.h"
#include "Materials/MaterialTranslatedProgram.h"
#include "Materials/MaterialExpressionIO.h"
#include "AssetForge/Builtins/PBRMaterialParameters.h"
#include "MaterialProgramTestFixture.h"

TEST(FMaterialProgramPublicationTests,
	BasePublishesCompleteProgramAndInstancesReuseDynamicIdentity)
{
	InitializeDObjectSystem();
	auto* Base = MakeExpandedMaterial("ShaderMapBase");
	auto* Instance = Durin::NewObject<Durin::DMaterialInstanceConstant>();
	ASSERT_TRUE(Instance->SetParentEditorOnly(Base));
	const auto Initial = Durin::Testing::CaptureMaterialRenderData(*Base);
	ASSERT_TRUE(Initial.ShaderMap);
	ASSERT_TRUE(Initial.PlanningPassIdentity.ShaderMap.ProgramIdentity.IsValid());
	EXPECT_EQ(Initial.ShaderMap, Instance->GetGameThreadShaderMap());
	EXPECT_EQ(Initial.ShaderMap,
		Durin::Testing::CaptureMaterialRenderData(*Instance).ShaderMap);

	ASSERT_TRUE(Base->SetScalarParameterValue(
		Durin::AssetForge::Builtins::MaterialParameters::MetallicName(), 0.73f));
	const auto Dynamic = Durin::Testing::CaptureMaterialRenderData(*Base);
	EXPECT_EQ(Dynamic.ShaderMap, Initial.ShaderMap);
	EXPECT_EQ(Dynamic.PlanningPassIdentity.ShaderMap.ProgramIdentity,
		Initial.PlanningPassIdentity.ShaderMap.ProgramIdentity);

	Durin::FMaterialStaticProperties PipelineOnly = Base->GetStaticProperties();
	PipelineOnly.DepthWritePolicy = Durin::EMaterialDepthWritePolicy::Enabled;
	ASSERT_TRUE(Base->SetStaticProperties(PipelineOnly));
	const auto PipelineChanged = Durin::Testing::CaptureMaterialRenderData(*Base);
	EXPECT_EQ(PipelineChanged.ShaderMap, Dynamic.ShaderMap);
	EXPECT_NE(PipelineChanged.PlanningPassIdentity,
		Initial.PlanningPassIdentity);

	Durin::FMaterialStaticProperties ShaderProperties = PipelineOnly;
	ShaderProperties.BlendMode = Durin::EMaterialBlendMode::Masked;
	ASSERT_TRUE(Base->SetStaticProperties(ShaderProperties));
	const auto ShaderChanged = Durin::Testing::CaptureMaterialRenderData(*Base);
	ASSERT_TRUE(ShaderChanged.ShaderMap);
	EXPECT_NE(ShaderChanged.ShaderMap, Initial.ShaderMap);
	EXPECT_NE(ShaderChanged.PlanningPassIdentity.ShaderMap.ProgramIdentity,
		Initial.PlanningPassIdentity.ShaderMap.ProgramIdentity);

	auto Edited = CaptureMaterialExpressions(*Base);
	auto& Roughness = Edited.Outputs.Get(EMaterialProperty::MP_Roughness);
	ASSERT_TRUE(Roughness.Connection.IsConnected());
	Roughness.SetConstant({ReadMaterialOutputDefault(Edited.Outputs, EMaterialProperty::MP_Roughness)[0] + 0.01f});
	ASSERT_TRUE(Edited.Apply(*Base));
	const auto Connected = Durin::Testing::CaptureMaterialRenderData(*Base);
	ASSERT_TRUE(Connected.ShaderMap);
	EXPECT_NE(Connected.PlanningPassIdentity.ShaderMap.ProgramIdentity,
		ShaderChanged.PlanningPassIdentity.ShaderMap.ProgramIdentity);
	const auto& ConnectedIR = Connected.ShaderMap->TranslationData->IR;
	ASSERT_FALSE(ConnectedIR.Nodes.empty());
	EXPECT_EQ(ConnectedIR, ShaderChanged.ShaderMap->TranslationData->IR);
	Edited = CaptureMaterialExpressions(*Base);
	Edited.Outputs.Get(EMaterialProperty::MP_Roughness).Connection = {};
	ASSERT_TRUE(Edited.Apply(*Base));
	const auto ProgramChanged = Durin::Testing::CaptureMaterialRenderData(*Base);
	ASSERT_TRUE(ProgramChanged.ShaderMap);
	EXPECT_NE(ProgramChanged.PlanningPassIdentity.ShaderMap.ProgramIdentity,
		Connected.PlanningPassIdentity.ShaderMap.ProgramIdentity);
	EXPECT_NE(ProgramChanged.ShaderMap->TranslationData->IR, ConnectedIR);
	EXPECT_EQ(ProgramChanged.ShaderMap,
		Instance->GetGameThreadShaderMap());

	Durin::MarkAsGarbage(Instance);
	Durin::MarkAsGarbage(Base);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}
