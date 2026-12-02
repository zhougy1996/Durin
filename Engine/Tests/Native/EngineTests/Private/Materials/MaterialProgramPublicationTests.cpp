#include "MaterialResourceTestSupport.h"
#include "Materials/MaterialExpressionIO.h"
#include "AssetForge/Builtins/PBRMaterialParameters.h"
#include "MaterialProgramTestFixture.h"

TEST(FMaterialProgramPublicationTests,
	BasePublishesCompleteProgramAndInstancesReuseDynamicIdentity)
{
	InitializeDObjectSystem();
	auto* Base = MakeExpandedMaterial("CompiledProgramBase");
	auto* Instance = Durin::NewObject<Durin::DMaterialInstanceConstant>();
	ASSERT_TRUE(Instance->SetParentEditorOnly(Base));
	const auto Initial = Durin::Testing::CaptureMaterialRenderData(*Base);
	ASSERT_TRUE(Initial.CompiledProgram);
	ASSERT_TRUE(Initial.PlanningPassIdentity.ShaderMap.ProgramIdentity.IsValid());
	EXPECT_EQ(Initial.CompiledProgram->ShaderMap, Instance->GetAcceptedCompiledProgram()->ShaderMap);
	EXPECT_EQ(Initial.CompiledProgram->ShaderMap,
		Durin::Testing::CaptureMaterialRenderData(*Instance).CompiledProgram->ShaderMap);

	ASSERT_TRUE(Base->SetScalarParameterValue(
		Durin::AssetForge::Builtins::MaterialParameters::MetallicName(), 0.73f));
	const auto Dynamic = Durin::Testing::CaptureMaterialRenderData(*Base);
	EXPECT_NE(Dynamic.CompiledProgram, Initial.CompiledProgram);
	EXPECT_EQ(Dynamic.CompiledProgram->ShaderMap, Initial.CompiledProgram->ShaderMap);
	EXPECT_EQ(Dynamic.PlanningPassIdentity.ShaderMap.ProgramIdentity,
		Initial.PlanningPassIdentity.ShaderMap.ProgramIdentity);

	Durin::FMaterialStaticProperties PipelineOnly = Base->GetStaticProperties();
	PipelineOnly.bTwoSided = true;
	PipelineOnly.DepthWritePolicy = Durin::EMaterialDepthWritePolicy::Enabled;
	ASSERT_TRUE(Base->SetStaticProperties(PipelineOnly));
	const auto PipelineChanged = Durin::Testing::CaptureMaterialRenderData(*Base);
	EXPECT_EQ(PipelineChanged.CompiledProgram, Dynamic.CompiledProgram);
	EXPECT_NE(PipelineChanged.PlanningPassIdentity,
		Initial.PlanningPassIdentity);

	Durin::FMaterialStaticProperties ShaderProperties = PipelineOnly;
	ShaderProperties.BlendMode = Durin::EMaterialBlendMode::Masked;
	ASSERT_TRUE(Base->SetStaticProperties(ShaderProperties));
	const auto ShaderChanged = Durin::Testing::CaptureMaterialRenderData(*Base);
	ASSERT_TRUE(ShaderChanged.CompiledProgram);
	EXPECT_NE(ShaderChanged.CompiledProgram, Initial.CompiledProgram);
	EXPECT_NE(ShaderChanged.PlanningPassIdentity.ShaderMap.ProgramIdentity,
		Initial.PlanningPassIdentity.ShaderMap.ProgramIdentity);

	auto Edited = CaptureMaterialExpressions(*Base);
	auto& Roughness = Edited.Outputs.Get(EMaterialProperty::MP_Roughness);
	ASSERT_TRUE(Roughness.Connection.IsConnected());
	Roughness.SetConstant({ReadMaterialOutputDefault(Edited.Outputs, EMaterialProperty::MP_Roughness)[0] + 0.01f});
	ASSERT_TRUE(Edited.Apply(*Base));
	const auto Connected = Durin::Testing::CaptureMaterialRenderData(*Base);
	ASSERT_TRUE(Connected.CompiledProgram);
	EXPECT_NE(Connected.PlanningPassIdentity.ShaderMap.ProgramIdentity,
		ShaderChanged.PlanningPassIdentity.ShaderMap.ProgramIdentity);
	const auto& ConnectedIR = Connected.CompiledProgram->GetDebugData().IR;
	ASSERT_FALSE(ConnectedIR.Nodes.empty());
	EXPECT_EQ(ConnectedIR, ShaderChanged.CompiledProgram->GetDebugData().IR);
	Edited = CaptureMaterialExpressions(*Base);
	Edited.Outputs.Get(EMaterialProperty::MP_Roughness).Connection = {};
	ASSERT_TRUE(Edited.Apply(*Base));
	const auto ProgramChanged = Durin::Testing::CaptureMaterialRenderData(*Base);
	ASSERT_TRUE(ProgramChanged.CompiledProgram);
	EXPECT_NE(ProgramChanged.PlanningPassIdentity.ShaderMap.ProgramIdentity,
		Connected.PlanningPassIdentity.ShaderMap.ProgramIdentity);
	EXPECT_NE(ProgramChanged.CompiledProgram->GetDebugData().IR, ConnectedIR);
	EXPECT_EQ(ProgramChanged.CompiledProgram->ShaderMap,
		Instance->GetAcceptedCompiledProgram()->ShaderMap);

	Durin::MarkAsGarbage(Instance);
	Durin::MarkAsGarbage(Base);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}
