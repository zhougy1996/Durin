#include "MaterialResourceTestSupport.h"
#include "Materials/MaterialShaderMap.h"
#include "Materials/MaterialProgramCompiler.h"
#include "Materials/MaterialExpressionIO.h"
#include "AssetForge/Builtins/PBRMaterialParameters.h"
#include "MaterialProgramTestFixture.h"

TEST(FMaterialProgramPublicationTests,
	BasePublishesCompleteProgramAndInstancesReuseDynamicIdentity)
{
	auto* Base = MakeExpandedMaterial("ShaderMapBase");
	auto* Instance = Durin::NewObject<Durin::DMaterialInstanceConstant>();
	ASSERT_TRUE(Instance->SetParentEditorOnly(Base));
	const auto InitialProperties = Base->GetMaterialResource()->GetEffectiveProperties();
	const auto Initial = Durin::Testing::CaptureMaterialShaderMap(*Base);
	ASSERT_TRUE(Initial);
	ASSERT_TRUE(Initial->ShaderMapId.IsValid());
	EXPECT_EQ(Initial, Instance->GetGameThreadShaderMap());
	EXPECT_EQ(Initial,
		Durin::Testing::CaptureMaterialShaderMap(*Instance));

	ASSERT_TRUE(Base->SetScalarParameterValue(
		Durin::AssetForge::Builtins::MaterialParameters::MetallicName(), 0.73f));
	const auto Dynamic = Durin::Testing::CaptureMaterialShaderMap(*Base);
	EXPECT_EQ(Dynamic, Initial);
	EXPECT_EQ(Dynamic->ShaderMapId,
		Initial->ShaderMapId);

	Durin::FMaterialStaticProperties PipelineOnly = Base->GetStaticProperties();
	PipelineOnly.DepthWritePolicy = Durin::EMaterialDepthWritePolicy::Enabled;
	ASSERT_TRUE(Base->SetStaticProperties(PipelineOnly));
	const auto PipelineChanged = Durin::Testing::CaptureMaterialShaderMap(*Base);
	EXPECT_EQ(PipelineChanged, Dynamic);
	EXPECT_NE(Base->GetMaterialResource()->GetEffectiveProperties(), InitialProperties);

	Durin::FMaterialStaticProperties ShaderProperties = PipelineOnly;
	ShaderProperties.BlendMode = Durin::EMaterialBlendMode::Masked;
	ASSERT_TRUE(Base->SetStaticProperties(ShaderProperties));
	const auto ShaderChanged = Durin::Testing::CaptureMaterialShaderMap(*Base);
	ASSERT_TRUE(ShaderChanged);
	EXPECT_NE(ShaderChanged, Initial);
	EXPECT_NE(ShaderChanged->ShaderMapId,
		Initial->ShaderMapId);

	const auto BeforeEdit = Durin::GenerateMaterialProgramSlang(*Base, ShaderChanged->ShaderMapId);
	ASSERT_TRUE(BeforeEdit);
	auto Edited = CaptureMaterialExpressions(*Base);
	auto& Roughness = Edited.Outputs.Get(EMaterialProperty::MP_Roughness);
	ASSERT_TRUE(Roughness.Connection.IsConnected());
	Roughness.SetConstant({ReadMaterialOutputDefault(Edited.Outputs, EMaterialProperty::MP_Roughness)[0] + 0.01f});
	ASSERT_TRUE(Edited.Apply(*Base));
	const auto Connected = Durin::Testing::CaptureMaterialShaderMap(*Base);
	ASSERT_TRUE(Connected);
	EXPECT_NE(Connected->ShaderMapId,
		ShaderChanged->ShaderMapId);
	const auto ConnectedSource = Durin::GenerateMaterialProgramSlang(*Base, Connected->ShaderMapId);
	ASSERT_TRUE(ConnectedSource);
	EXPECT_EQ(ConnectedSource.Source, BeforeEdit.Source);
	EXPECT_FALSE(Durin::GenerateMaterialProgramSlang(*Base, ShaderChanged->ShaderMapId));
	Edited = CaptureMaterialExpressions(*Base);
	Edited.Outputs.Get(EMaterialProperty::MP_Roughness).Connection = {};
	ASSERT_TRUE(Edited.Apply(*Base));
	const auto ProgramChanged = Durin::Testing::CaptureMaterialShaderMap(*Base);
	ASSERT_TRUE(ProgramChanged);
	EXPECT_NE(ProgramChanged->ShaderMapId,
		Connected->ShaderMapId);
	const auto DisconnectedSource = Durin::GenerateMaterialProgramSlang(*Base, ProgramChanged->ShaderMapId);
	ASSERT_TRUE(DisconnectedSource);
	EXPECT_NE(DisconnectedSource.Source, ConnectedSource.Source);
	EXPECT_EQ(ProgramChanged,
		Instance->GetGameThreadShaderMap());

	Durin::MarkAsGarbage(Instance);
	Durin::MarkAsGarbage(Base);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}
