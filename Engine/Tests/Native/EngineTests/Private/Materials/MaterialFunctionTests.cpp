#include "AssetForge/Builtins/PBRSurfaceMaterial.h"
#include "AssetForge/Builtins/StandardMaterialFunctions.h"
#include "NestedSurfaceTestFixture.h"
#include "NativeDObjectTestSupport.h"
#include "NativeDerivedDataCacheEnvironment.h"
#include "NativeTestEnvironments.h"
#include "NativeTaskEnvironment.h"
#include "NativeAssetEnvironment.h"
#include "NativeAuthoredShaderEnvironment.h"
#include "RenderingThreadTest.h"
#include "Asset/SceneAssetImportData.h"
#include "Texture/Texture2D.h"
#include "Asset/Load.h"
#include "MaterialGraphPinTestSupport.h"
#include "DObject/Package.h"
#include "MaterialGraph.h"
#include "Materials/MaterialExpressionBuild.h"
#include "Graph/MaterialGraphCommands.h"
#include "AssetDeleteModel.h"
#include "Materials/MaterialAttributeDefinitionMap.h"
#include "Materials/MaterialFunctionValidation.h"
#include "Materials/MaterialProgramCompiler.h"
#include "Materials/MaterialExpression.h"
#include "Materials/MaterialExpressionArithmetic.h"
#include "Materials/MaterialExpressionFunctionCall.h"
#include "Materials/MaterialExpressionFunctionIO.h"
#include "Materials/MaterialExpressionMaterialAttributes.h"
#include "Materials/MaterialExpressionIO.h"
#include "Materials/MaterialExpressionVector.h"
#include "Materials/MaterialExpressionParameter.h"
#include "Materials/MaterialExpressionVector4Parameter.h"
#include "Materials/MaterialExpressionConstant.h"
#include "Materials/MaterialExpressionScalarParameter.h"
#include "Materials/MaterialExpressionTextureCoordinates.h"
#include "Materials/MaterialExpressionTextureParameter.h"
#include "Materials/MaterialExpressionTextureSample.h"
#include "Materials/MaterialExpressionScene.h"
#include "Materials/MaterialExpressionVertexInterpolator.h"
#include "ObjectTools.h"
#include "Misc/FeedbackContext.h"
#include "NativeAssetRenameTestSupport.h"
#include "Misc/UnifiedError.h"
#include "NativePackageUnloadTestSupport.h"
#include "Materials/MaterialShaderMap.h"
#include "AssetForge/Builtins/PBRMaterialParameters.h"
#include "MaterialFunctionTestSupport.h"
#include "MaterialResourceTestSupport.h"

namespace Durin::Testing
{
	static TTestEnvironments<FDerivedDataCacheEnvironment, FTaskEnvironment, FAssetEnvironment,
		FAuthoredShaderEnvironment, FRenderingThreadEnvironment> Environments;
}

namespace
{
	auto ApplyAndCompile(Durin::DMaterial& Material, std::span<Durin::DMaterialExpression* const> Expressions,
		const Durin::FMaterialRootInputs& Outputs) -> ::testing::AssertionResult
	{
		const auto Edit = Material.SetMaterialExpressions(Expressions, Outputs);
		if (!Edit) return ::testing::AssertionFailure() << FormatMaterialProgramDiagnostics(Edit.Diagnostics);
		if (!FinishMaterialCompileForTest(Material) || !Material.GetGameThreadShaderMap())
			return ::testing::AssertionFailure() << FormatMaterialProgramDiagnostics(Material.GetMaterialCompileDiagnostics());
		return ::testing::AssertionSuccess();
	}
}

TEST(FMaterialFunctionTests, StandardRecipesOwnTypedExpressionsAndPublishIndependentChildren)
{
	using namespace Durin;
	using namespace Durin::AssetForge::Builtins;
	FScopedOfflinePreparation Offline;
	FStandardMaterialFunctions Functions;
	std::vector<TStrongObjectPtr<DMaterialFunction>> Owners;
	const std::array Slots{&Functions.UVTransform, &Functions.SampleNormal, &Functions.SampleORM};
	for (uint32 Index = 0; Index < Slots.size(); ++Index)
	{
		auto Recipe = MakeStandardMaterialFunctionExpressions(static_cast<EStandardMaterialFunction>(Index + 1));
		ASSERT_FALSE(Recipe.Expressions.empty());
		const auto Interface = GetStandardMaterialFunctionInterface(static_cast<EStandardMaterialFunction>(Index + 1));
		EXPECT_TRUE(ValidateMaterialFunctionSignature(Interface));
		EXPECT_EQ(Recipe.GetSignature(), Interface);
		Owners.emplace_back(NewObject<DMaterialFunction>());
		auto& Function = *Owners.back();
		const auto Result = Recipe.Apply(Function);
		ASSERT_TRUE(Result) << (Result.Diagnostics.empty() ? "" : Result.Diagnostics.front().Message);
		*Slots[Index] = &Function;
		EXPECT_TRUE(Recipe.Matches(Function));
		const auto& Published = Function.GetExpressionCollection().Expressions;
		ASSERT_EQ(Published.size(), Recipe.Expressions.size());
		for (size_t Node = 0; Node < Published.size(); ++Node)
		{
			EXPECT_NE(Published[Node].Get(), Recipe.Expressions[Node].Get());
			EXPECT_EQ(Published[Node]->GetOuter(), &Function);
			EXPECT_EQ(Published[Node]->Id, Recipe.Expressions[Node]->Id);
		}
		CollectGarbage(Durin::EObjectFlags::Standalone);
		EXPECT_TRUE(Recipe.Matches(Function));
		const auto Id = Published.front()->Id;
		Published.front()->Id = FGuid::NewGuid();
		EXPECT_FALSE(Recipe.Matches(Function));
		EXPECT_EQ(Recipe.Expressions.front()->Id, Id);
		ASSERT_TRUE(Recipe.Apply(Function));
		EXPECT_TRUE(Recipe.Matches(Function));
	}
	Owners.clear();
	CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialFunctionTests, ExplicitMRTemplateRetainsIndependentInstanceParametersWithoutFunctions)
{
	using namespace Durin;
	FScopedOfflinePreparation Offline;
	TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
	ASSERT_NE(Material.Get(), nullptr);
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	auto Recipe = AssetForge::Builtins::MakePBRSurfaceMaterialMRExpressions();
	ASSERT_TRUE(Recipe.Apply(*Material));
	EXPECT_EQ(Material->GetParameterDefinitions().size(), 48u);
	int32 Samples = 0;
	for (const auto& Node : Recipe.Expressions)
		if (const auto* Sample = Cast<DMaterialExpressionTextureSampleParameter2D>(Node.Get()))
		{
			EXPECT_TRUE(Sample->UV.Connection.IsConnected());
			EXPECT_EQ(Sample->Metadata.Id, AssetForge::Builtins::MaterialParameters::GetPBRParameterId(Sample->Metadata.Name));
			++Samples;
		}
	EXPECT_EQ(Samples, 8);
	ASSERT_TRUE(Material->CompileEdits());
	ASSERT_TRUE(Material->GetGameThreadShaderMap());
	EXPECT_EQ(Material->GetGameThreadShaderMap()->GetUniformExpressionSet().Layout.ResourceFieldCount, 6u);
	TStrongObjectPtr<DMaterialInstanceConstant> Instance(NewObject<DMaterialInstanceConstant>());
	ASSERT_TRUE(Instance->SetParentEditorOnly(Material.Get()));
	ASSERT_TRUE(Instance->SetParameterValueByInfo({.Name = AssetForge::Builtins::MaterialParameters::MetallicName()}, FMaterialParameterValue::MakeScalar(.8f)));
	ASSERT_TRUE(Instance->SetParameterValueByInfo({.Name = AssetForge::Builtins::MaterialParameters::RoughnessName()}, FMaterialParameterValue::MakeScalar(.2f)));
	FResolvedMaterialParameter Resolved;
	ASSERT_TRUE(Instance->ResolveParameterValueByInfo({.Name = AssetForge::Builtins::MaterialParameters::MetallicName()}, Resolved));
	EXPECT_FLOAT_EQ(Resolved.Value.GetScalar(), .8f);
	ASSERT_TRUE(Instance->ResolveParameterValueByInfo({.Name = AssetForge::Builtins::MaterialParameters::RoughnessName()}, Resolved));
	EXPECT_FLOAT_EQ(Resolved.Value.GetScalar(), .2f);

	const auto Original = Material->GetGameThreadShaderMap()->MaterialIdentity;
	// Compare the RGB output with an explicit mask of the full parameter.
	auto* Blend = Cast<DMaterialExpressionBlendNormalsRNM>(Recipe.Outputs.Get(EMaterialProperty::MP_Normal).Connection.Expression.Get());
	ASSERT_TRUE(Blend);
	auto* NormalParameter = Cast<DMaterialExpressionVector4Parameter>(Blend->Base.Connection.Expression.Get());
	ASSERT_TRUE(NormalParameter);
	EXPECT_EQ(Blend->Base.Connection.OutputIndex, NormalParameter->GetOutput(0)->StoredIndex.value_or(0));
	auto* Masked = NewObject<DMaterialExpressionComponentMask>();
	Masked->Id = FGuid::NewGuid();
	Masked->Input = {NormalParameter, NormalParameter->GetOutput(5)->StoredIndex.value_or(5)};
	Masked->SetChannels({true, true, true, false});
	Blend->Base = {Masked};
	Recipe.Expressions.emplace_back(Masked);
	ASSERT_TRUE(Recipe.Apply(*Material));
	ASSERT_TRUE(Material->CompileEdits());
	EXPECT_EQ(Material->GetGameThreadShaderMap()->MaterialIdentity, Original);
}

TEST(FMaterialFunctionTests, ImportedRecipesWriteDefaultsOnRequiredParameters)
{
	using namespace Durin;
	using namespace Durin::AssetForge::Builtins;
	FScopedOfflinePreparation Offline;
	using P = EMaterialProperty;
	FImportedSurface Surface;
	const auto Empty = MakeImportedSurfaceRecipe(Surface);
	EXPECT_TRUE(Empty.Expressions.empty());
	auto* ColorTexture = NewObject<DTexture2D>();
	Surface.Samples[P::MP_BaseColor] = FImportedSurfaceSample{.Texture = ColorTexture};
	Surface.Values.Get(P::MP_BaseColor).Literal = {1, 1, 1};
	const auto Plain = MakeImportedSurfaceRecipe(Surface);
	ASSERT_EQ(Plain.Expressions.size(), 1u);
	const auto* Color = Cast<DMaterialExpressionTextureSampleParameter2D>(Plain.Expressions.front().Get());
	ASSERT_NE(Color, nullptr);
	const auto Rebuilt = MakeImportedSurfaceRecipe(Surface);
	ASSERT_EQ(Rebuilt.Expressions.size(), 1u);
	EXPECT_NE(Color->Id, Rebuilt.Expressions.front()->Id);
	EXPECT_EQ(Color->DefaultValue.Texture.Get(), ColorTexture);
	EXPECT_EQ(Color->DefaultValue.SamplerSource, ESamplerSourceMode::FromTextureAsset);
	Surface.Values.Get(P::MP_BaseColor).Literal = {.2f, .3f, .4f};
	Surface.Samples.at(P::MP_BaseColor).UVOffset = {.25f, .5f};
	const auto Transformed = MakeImportedSurfaceRecipe(Surface);
	EXPECT_EQ(Transformed.Expressions.size(), 7u);
	int32 Parameters = 0;
	for (const auto& Expression : Transformed.Expressions)
		if (const auto* Parameter = Cast<DMaterialExpressionParameter>(Expression.Get()))
		{
			EXPECT_TRUE(Parameter->Metadata.Id.IsValid());
			EXPECT_NE(Parameter->Metadata.Id, MaterialParameters::GetPBRParameterId(Parameter->Metadata.Name));
			++Parameters;
		}
	EXPECT_EQ(Parameters, 3);
	Surface.Values.Get(P::MP_BaseColor).Literal = {.6f, .7f, .8f};
	Surface.Samples.at(P::MP_BaseColor).UVOffset = {.75f, .25f};
	const auto OtherValues = MakeImportedSurfaceRecipe(Surface);
	const auto FindVector = [](const FMaterialExpressionRecipe& Graph, FName Name) -> const DMaterialExpressionVector4Parameter* {
		for (const auto& Expression : Graph.Expressions)
			if (auto* Node = Cast<DMaterialExpressionVector4Parameter>(Expression.Get()); Node && Node->Metadata.Name == Name)
				return Node;
		return nullptr;
	};
	const auto* Factor = FindVector(Transformed, "BaseColor");
	const auto* Offset = FindVector(Transformed, "BaseColorUVOffset");
	const auto* OtherFactor = FindVector(OtherValues, "BaseColor");
	ASSERT_TRUE(Factor && Offset && OtherFactor);
	EXPECT_EQ(FVector3(Factor->DefaultValue), FVector3(.2f, .3f, .4f));
	EXPECT_EQ(FVector2(Offset->DefaultValue), FVector2(.25f, .5f));
	EXPECT_EQ(FVector3(OtherFactor->DefaultValue), FVector3(.6f, .7f, .8f));
	EXPECT_NE(Factor->Metadata.Id, OtherFactor->Metadata.Id);
	auto* Material = NewObject<DMaterial>();
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	ASSERT_TRUE(OtherValues.Apply(*Material));
	Surface.Values.Get(P::MP_Metallic).Literal = {1};
	Surface.Values.Get(P::MP_Roughness).Literal = {1};
	auto* PackedTexture = NewObject<DTexture2D>();
	Surface.Samples[P::MP_Metallic] = FImportedSurfaceSample{.Texture = PackedTexture, .Usage = ETextureUsage::DataMask, .OutputIndex = 4};
	Surface.Samples[P::MP_Roughness] = FImportedSurfaceSample{.Texture = PackedTexture, .Usage = ETextureUsage::DataMask, .OutputIndex = 3};
	const auto Packed = MakeImportedSurfaceRecipe(Surface);
	EXPECT_EQ(Packed.Expressions.size(), 8u);
	EXPECT_EQ(Packed.Outputs.Get(EMaterialProperty::MP_Metallic).Connection.GetExpressionId(), Packed.Outputs.Get(EMaterialProperty::MP_Roughness).Connection.GetExpressionId());
	ASSERT_TRUE(Packed.Apply(*Material));
	Surface.Samples.at(P::MP_Roughness).Texture = NewObject<DTexture2D>();
	const auto Separate = MakeImportedSurfaceRecipe(Surface);
	EXPECT_NE(Separate.Outputs.Get(EMaterialProperty::MP_Metallic).Connection.GetExpressionId(),
		Separate.Outputs.Get(EMaterialProperty::MP_Roughness).Connection.GetExpressionId());
	Surface.Samples.at(P::MP_Roughness).Texture = PackedTexture;
	Surface.Samples.at(P::MP_Roughness).UVChannel = {1};
	const auto Split = MakeImportedSurfaceRecipe(Surface);
	EXPECT_NE(Split.Outputs.Get(EMaterialProperty::MP_Metallic).Connection.GetExpressionId(), Split.Outputs.Get(EMaterialProperty::MP_Roughness).Connection.GetExpressionId());
	ASSERT_TRUE(Split.Apply(*Material));
	Surface.Samples[P::MP_Normal] = FImportedSurfaceSample{.Usage = ETextureUsage::Normal,
		.OutputIndex = 1};
	const auto Normal = MakeImportedSurfaceRecipe(Surface);
	EXPECT_EQ(Normal.Expressions.size(), Split.Expressions.size() + 1);
	ASSERT_TRUE(Normal.Apply(*Material));
	ExpectImportedGraph(Normal, *Material);
}

TEST(FMaterialFunctionTests, LiteralDefaultsMatchExplicitConstantsAndValidateTypes)
{
	using namespace Durin;
	auto* Constant = NewObject<DMaterialExpressionScalarConstant>();
	auto* Product = NewObject<DMaterialExpressionMultiply>();
	auto* Value = NewObject<DMaterialExpressionScalarConstant>();
	Constant->Id = FGuid::NewGuid(); Constant->Value = .5f;
	Product->Id = FGuid::NewGuid(); Product->A = {Constant}; Product->ConstB = .25f;
	Value->Id = FGuid::NewGuid(); Value->Value = .25f;
	std::vector<DMaterialExpression*> Expressions{Constant, Product};
	FMaterialRootInputs Outputs;
	Outputs.Get(EMaterialProperty::MP_Roughness) = {Product};
	FScopedOfflinePreparation Offline;
	TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
	ASSERT_TRUE(ApplyAndCompile(*Material, Expressions, Outputs));
	const auto Baseline = Material->GetGameThreadShaderMap()->MaterialIdentity;
	Expressions.push_back(Value);
	Product->B = {Value}; Product->ConstB = 1.f;
	ASSERT_TRUE(ApplyAndCompile(*Material, Expressions, Outputs));
	EXPECT_EQ(Material->GetGameThreadShaderMap()->MaterialIdentity, Baseline);
	Product->B = {}; Product->ConstB = std::numeric_limits<float>::infinity();
	EXPECT_FALSE(MIR::FGraphBuilder(Expressions).FinishSurface(Outputs));
	for (auto* Expression : Expressions) MarkAsGarbage(Expression);
	CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialFunctionTests, SamplingDefaultsToMeshUV0AndAcceptsSharedFloat2)
{
	using namespace Durin;
	auto* Owner = NewObject<DMaterialExpressionTextureSampleParameter2D>();
	Owner->Id = FGuid::NewGuid(); Owner->Metadata = {.Id = FGuid::NewGuid(), .Name = "Texture"};
	auto* Sample = NewObject<DMaterialExpressionTextureSample2D>();
	Sample->Id = FGuid::NewGuid(); Sample->Texture = {Owner, 7};
	auto* UV = NewObject<DMaterialExpressionTextureCoordinates>();
	UV->Id = FGuid::NewGuid();
	auto* Constant = NewObject<DMaterialExpressionVector2Constant>();
	Constant->Id = FGuid::NewGuid(); Constant->Value = {.25, .75};
	auto* WrongType = NewObject<DMaterialExpressionVector3Constant>();
	WrongType->Id = FGuid::NewGuid();
	const std::array<DMaterialExpression*, 5> Expressions{Owner, Sample, UV, Constant, WrongType};
	FMaterialRootInputs Outputs;
	Outputs.Get(EMaterialProperty::MP_BaseColor) = {Owner, 1};
	Outputs.Get(EMaterialProperty::MP_EmissiveColor) = {Sample, 1};
	FScopedOfflinePreparation Offline;
	TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
	FMaterialRootInputs SingleOutput;
	SingleOutput.Get(EMaterialProperty::MP_BaseColor) = {Owner, 1};
	ASSERT_TRUE(ApplyAndCompile(*Material, Expressions, SingleOutput));
	const auto Implicit = Material->GetGameThreadShaderMap()->MaterialIdentity;
	Owner->UV = Sample->UV = {UV};
	ASSERT_TRUE(ApplyAndCompile(*Material, Expressions, SingleOutput));
	EXPECT_EQ(Material->GetGameThreadShaderMap()->MaterialIdentity, Implicit);
	ASSERT_TRUE(ApplyAndCompile(*Material, Expressions, Outputs));
	const auto Shared = Material->GetGameThreadShaderMap()->MaterialIdentity;
	UV->Channel.SetConstant({1});
	ASSERT_TRUE(ApplyAndCompile(*Material, Expressions, Outputs));
	EXPECT_NE(Material->GetGameThreadShaderMap()->MaterialIdentity, Shared);
	Owner->UV = Sample->UV = {Constant};
	ASSERT_TRUE(ApplyAndCompile(*Material, Expressions, Outputs));
	Owner->UV = {WrongType};
	EXPECT_FALSE(MIR::FGraphBuilder(Expressions).FinishSurface(Outputs));
	Owner->UV = {Constant}; Sample->UV = {WrongType};
	EXPECT_FALSE(MIR::FGraphBuilder(Expressions).FinishSurface(Outputs));
	for (auto* Expression : Expressions) MarkAsGarbage(Expression);
	CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialFunctionTests, SamplingTracksUVParameterReachability)
{
	using namespace Durin;
	auto* Sample = NewObject<DMaterialExpressionTextureSampleParameter2D>();
	auto* Channel = NewObject<DMaterialExpressionScalarParameter>();
	auto* UV = NewObject<DMaterialExpressionTextureCoordinates>();
	auto* Coordinates = NewObject<DMaterialExpressionVector2Constant>();
	Sample->Id = FGuid::NewGuid(); Sample->Metadata = {.Id = FGuid::NewGuid(), .Name = "Texture"};
	Channel->Id = FGuid::NewGuid(); Channel->Metadata = {.Id = FGuid::NewGuid(), .Name = "Channel"};
	UV->Id = FGuid::NewGuid(); UV->Channel = {Channel}; Sample->UV = {UV};
	Coordinates->Id = FGuid::NewGuid(); Coordinates->Value = FVector2{.25f, .75f};
	std::vector<DMaterialExpression*> Expressions{Sample, Channel, UV};
	FMaterialRootInputs Outputs;
	Outputs.Get(EMaterialProperty::MP_BaseColor) = {Sample, 1}; Outputs.Get(EMaterialProperty::MP_Roughness) = {Sample, 3}; Outputs.Get(EMaterialProperty::MP_Metallic) = {Sample, 4};
	FScopedOfflinePreparation Offline;
	TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
	ASSERT_TRUE(ApplyAndCompile(*Material, Expressions, Outputs));
	const auto Baseline = Material->GetGameThreadShaderMap();
	ASSERT_TRUE(Baseline);
	EXPECT_EQ(Baseline->GetUniformExpressionSet().ActiveParameters.size(), 2u);
	Expressions.push_back(Coordinates); Sample->UV = {Coordinates};
	ASSERT_TRUE(ApplyAndCompile(*Material, Expressions, Outputs));
	const auto& Active = Material->GetGameThreadShaderMap()->GetUniformExpressionSet().ActiveParameters;
	ASSERT_EQ(Active.size(), 1u);
	EXPECT_EQ(Active.front().Id, Sample->Metadata.Name.ToString());
	Sample->UV = {UV};
	ASSERT_TRUE(ApplyAndCompile(*Material, Expressions, Outputs));
	EXPECT_EQ(Material->GetGameThreadShaderMap()->MaterialIdentity, Baseline->MaterialIdentity);
	Outputs.Get(EMaterialProperty::MP_Metallic).Connection.OutputIndex = 7;
	EXPECT_FALSE(MIR::FGraphBuilder(Expressions).FinishSurface(Outputs));
	for (auto* Expression : Expressions) MarkAsGarbage(Expression);
	CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialFunctionTests, NormalSamplingMatchesSeparateTextureAndRejectsRetiredSelectors)
{
	using namespace Durin;
	auto* Sample = NewObject<DMaterialExpressionTextureSampleParameter2D>();
	Sample->Id = FGuid::NewGuid();
	Sample->Metadata = {.Id = FGuid::NewGuid(), .Name = "NormalTexture"};
	Sample->TextureUsage = ETextureUsage::Normal;
	std::vector<DMaterialExpression*> Expressions{Sample};
	FMaterialRootInputs Outputs;
	Outputs.Get(EMaterialProperty::MP_Normal) = {Sample, 1}; Outputs.Get(EMaterialProperty::MP_Roughness) = {Sample, 3};
	FScopedOfflinePreparation Offline;
	TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
	ASSERT_TRUE(ApplyAndCompile(*Material, Expressions, Outputs));
	const auto Normal = Material->GetGameThreadShaderMap()->MaterialIdentity;
	auto* Separate = NewObject<DMaterialExpressionTextureSample2D>();
	Separate->Id = FGuid::NewGuid(); Separate->Texture = {Sample, 7};
	Expressions.push_back(Separate); Outputs.Get(EMaterialProperty::MP_Normal) = {Separate, 1};
	Outputs.Get(EMaterialProperty::MP_Roughness) = {Separate, 3};
	ASSERT_TRUE(ApplyAndCompile(*Material, Expressions, Outputs));
	EXPECT_EQ(Material->GetGameThreadShaderMap()->MaterialIdentity, Normal);
	for (const uint8 Index : {6, 7, 8, 9})
	{
		Outputs.Get(EMaterialProperty::MP_Normal) = {Separate, Index};
		EXPECT_FALSE(MIR::FGraphBuilder(Expressions).FinishSurface(Outputs));
	}
	Expressions.pop_back(); MarkAsGarbage(Separate);
	Outputs.Get(EMaterialProperty::MP_Roughness) = {Sample, 3};
	Sample->TextureUsage = ETextureUsage::Color; Outputs.Get(EMaterialProperty::MP_Normal) = {Sample, 1};
	ASSERT_TRUE(ApplyAndCompile(*Material, Expressions, Outputs));
	EXPECT_NE(Material->GetGameThreadShaderMap()->MaterialIdentity, Normal);
	Sample->TextureUsage = ETextureUsage::Normal;
	for (const uint8 Index : {6, 8, 9})
	{
		Outputs.Get(EMaterialProperty::MP_Normal) = {Sample, Index};
		EXPECT_FALSE(MIR::FGraphBuilder(Expressions).FinishSurface(Outputs));
	}
	for (auto* Expression : Expressions) MarkAsGarbage(Expression);
	CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialFunctionTests, ResourceOutputSkipsOwnerUVAndSharesTextureAcrossSamples)
{
	using namespace Durin;
	FScopedOfflinePreparation Offline;
	auto* Material = NewObject<DMaterial>(Durin::GetTransientPackage(), "ResourceFanOut");
	auto* Texture = NewObject<DTexture2D>();
	auto Channel = Testing::MakeGraphExpression<DMaterialExpressionScalarParameter>();
	Channel->Metadata.Id = FGuid::NewGuid(); Channel->Metadata.Name = "UnusedOwnerUV";
	auto Coordinates = Testing::MakeGraphExpression<DMaterialExpressionTextureCoordinates>();
	Coordinates->Channel = {Channel.Get()};
	auto Owner = Testing::MakeGraphExpression<DMaterialExpressionTextureSampleParameter2D>();
	Owner->Metadata.Id = FGuid::NewGuid(); Owner->Metadata.Name = "SharedTexture";
	Owner->DefaultValue.Texture = Texture; Owner->UV = {Coordinates.Get()};
	auto UV1 = Testing::MakeGraphExpression<DMaterialExpressionVector2Constant>(); UV1->Value = {.1f, .2f};
	auto UV2 = Testing::MakeGraphExpression<DMaterialExpressionVector2Constant>(); UV2->Value = {.7f, .8f};
	auto Sample1 = Testing::MakeGraphExpression<DMaterialExpressionTextureSample2D>();
	auto Sample2 = Testing::MakeGraphExpression<DMaterialExpressionTextureSample2D>();
	Sample1->Texture = {Owner.Get(), 7}; Sample1->UV = {UV1.Get()};
	Sample2->Texture = {Owner.Get(), 7}; Sample2->UV = {UV2.Get()};
	FMaterialRootInputs Outputs;
	Outputs.Get(EMaterialProperty::MP_BaseColor) = {Sample1.Get(), 1}; Outputs.Get(EMaterialProperty::MP_EmissiveColor) = {Sample2.Get(), 1};
	const std::array<DMaterialExpression*, 7> Expressions{
		Channel.Get(), Coordinates.Get(), Owner.Get(), UV1.Get(), UV2.Get(), Sample1.Get(), Sample2.Get()};
	ASSERT_TRUE(ApplyAndCompile(*Material, Expressions, Outputs));
	EXPECT_EQ(Material->GetParameterDefinitions().size(), 2u);
	const auto Compiled = Material->GetGameThreadShaderMap();
	ASSERT_TRUE(Compiled);
	const auto& Uniforms = Compiled->GetUniformExpressionSet();
	ASSERT_EQ(Uniforms.ActiveParameters.size(), 1u);
	EXPECT_EQ(Uniforms.ActiveParameters.front().Id, Owner->Metadata.Name.ToString());
	EXPECT_EQ(Uniforms.Layout.ResourceFieldCount, 1u);
	UV2->Value = {.3f, .4f};
	ASSERT_TRUE(ApplyAndCompile(*Material, Expressions, Outputs));
	ASSERT_TRUE(Material->GetGameThreadShaderMap());
	EXPECT_NE(Material->GetGameThreadShaderMap()->MaterialIdentity, Compiled->MaterialIdentity);
	MarkAsGarbage(Material); MarkAsGarbage(Texture); CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialFunctionTests, InlineCallBindingsRespectFunctionDefaultsAndRequiredInputs)
{
	using namespace Durin;
	auto* Function = NewObject<DMaterialFunction>();
	auto* Input = NewObject<DMaterialExpressionFunctionInput>();
	auto* Output = NewObject<DMaterialExpressionFunctionOutput>();
	Input->Id = FGuid::NewGuid();
	Input->Port = FunctionPort(1, EMaterialProgramValueType::Float, "Value");
	Input->Port.Default = {.Kind = EMaterialFunctionDefaultKind::Numeric, .Numeric = {.X = .75f}};
	Output->Id = FGuid::NewGuid();
	Output->Port = FunctionPort(2, EMaterialProgramValueType::Float, "Result");
	Output->Source = {Input};
	std::vector<DMaterialExpression*> Body{Input, Output};
	ASSERT_TRUE(Function->SetFunctionExpressions(Body));
	auto* Call = NewObject<DMaterialExpressionFunctionCall>();
	Call->Id = FGuid::NewGuid();
	ASSERT_TRUE(Call->SetMaterialFunction(Function));
	Call->FunctionInputs.front().InputDefault = {.25f};
	const std::array<DMaterialExpression*, 1> Expressions{Call};
	FMaterialRootInputs Outputs;
	Outputs.Get(EMaterialProperty::MP_Roughness) = {Call, 0, Output->Port.Id};
	FScopedOfflinePreparation Offline;
	TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
	ASSERT_TRUE(ApplyAndCompile(*Material, Expressions, Outputs));
	const auto Bound = Material->GetGameThreadShaderMap()->MaterialIdentity;
	Call->FunctionInputs.front().InputDefault = {.75f};
	ASSERT_TRUE(ApplyAndCompile(*Material, Expressions, Outputs));
	const auto ExplicitDefault = Material->GetGameThreadShaderMap()->MaterialIdentity;
	EXPECT_NE(ExplicitDefault, Bound);
	Call->FunctionInputs.front().InputDefault.clear();
	ASSERT_TRUE(ApplyAndCompile(*Material, Expressions, Outputs));
	EXPECT_EQ(Material->GetGameThreadShaderMap()->MaterialIdentity, ExplicitDefault);
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	Input->Port.bRequired = true; Input->Port.Default = {};
	ASSERT_TRUE(Function->SetFunctionExpressions(Body));
	EXPECT_FALSE(Material->CompileEdits());
	EXPECT_FALSE(Material->GetMaterialCompileDiagnostics().empty());
	for (auto* Expression : Body) MarkAsGarbage(Expression);
	MarkAsGarbage(Call); MarkAsGarbage(Function); CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialFunctionTests, DefaultsAreTypedAndInputReferencesRemainStable)
{
	using namespace Durin;
	FMaterialFunctionSignature Signature;
	Signature.Inputs = {FunctionPort(1, EMaterialProgramValueType::Float2, "UV"),
		FunctionPort(2, EMaterialProgramValueType::Float2, "MapUV")};
	Signature.Outputs = {FunctionPort(3, EMaterialProgramValueType::Float2, "Result")};
	Signature.Inputs[0].Default.Kind = EMaterialFunctionDefaultKind::UV0;
	Signature.Inputs[1].Default = {.Kind = EMaterialFunctionDefaultKind::Input,
		.InputId = Signature.Inputs[0].Id};
	ASSERT_TRUE(ValidateMaterialFunctionSignature(Signature));
	std::ranges::reverse(Signature.Inputs);
	Signature.Inputs[1].Name = "RenamedCommonUV";
	Signature.Inputs[1].DisplayOrder = 17;
	ASSERT_TRUE(ValidateMaterialFunctionSignature(Signature));
	Signature.Inputs[1].Default = {.Kind = EMaterialFunctionDefaultKind::Input,
		.InputId = Signature.Inputs[0].Id};
	const auto Cycle = ValidateMaterialFunctionSignature(Signature);
	EXPECT_FALSE(Cycle);
	ASSERT_FALSE(Cycle.Diagnostics.empty());
	EXPECT_TRUE(Cycle.Diagnostics[0].PortId.IsValid());
	Signature.Inputs[1].Default.Kind = EMaterialFunctionDefaultKind::UV0;
	Signature.Inputs.erase(Signature.Inputs.begin() + 1);
	EXPECT_FALSE(ValidateMaterialFunctionSignature(Signature));
	Signature.Inputs[0].Default.Kind = EMaterialFunctionDefaultKind::Texture;
	EXPECT_FALSE(ValidateMaterialFunctionSignature(Signature));
	Signature.Inputs[0].Type = EMaterialProgramValueType::Texture2D;
	Signature.Inputs[0].Default.TextureFallback = EMaterialTextureFallback::FlatRGNormal;
	ASSERT_TRUE(ValidateMaterialFunctionSignature(Signature));
	Signature.Inputs[0].bRequired = true;
	EXPECT_FALSE(ValidateMaterialFunctionSignature(Signature));
	Signature.Inputs[0].Default.Kind = EMaterialFunctionDefaultKind::None;
	EXPECT_TRUE(ValidateMaterialFunctionSignature(Signature));
	Signature.Inputs.resize(MaterialFunctionMaxInputs + 1);
	EXPECT_FALSE(ValidateMaterialFunctionSignature(Signature));
}

TEST(FMaterialFunctionTests, FunctionStorageRejectsDuplicateNodesParametersAndInvalidPorts)
{
	using namespace Durin;
	TStrongObjectPtr<DMaterialFunction> Function(NewObject<DMaterialFunction>());
	auto Input = Testing::MakeGraphExpression<DMaterialExpressionFunctionInput>();
	Input->Port = Function->GetFunctionSignature().Inputs.front();
	auto Output = Testing::MakeGraphExpression<DMaterialExpressionFunctionOutput>();
	Output->Port = Function->GetFunctionSignature().Outputs.front();
	Output->Source = {Input.Get()};
	const std::array<DMaterialExpression*, 2> Body{Input.Get(), Output.Get()};
	ASSERT_TRUE(Function->SetFunctionExpressions(Body));
	const auto Accepted = Function->GetStateId();
	Output->Port.Id = {};
	EXPECT_FALSE(Function->SetFunctionExpressions(Body));
	Output->Port = Function->GetFunctionSignature().Outputs.front();
	std::array<DMaterialExpression*, 3> Invalid{Input.Get(), Output.Get(), Output.Get()};
	EXPECT_FALSE(Function->SetFunctionExpressions(Invalid));
	auto Parameter = Testing::MakeGraphExpression<DMaterialExpressionScalarParameter>();
	Parameter->Metadata.Id = FGuid::NewGuid(); Parameter->Metadata.Name = "ForbiddenRootParameter";
	Invalid.back() = Parameter.Get();
	EXPECT_FALSE(Function->SetFunctionExpressions(Invalid));
	EXPECT_EQ(Function->GetStateId(), Accepted);
}

TEST(FMaterialFunctionTests, ExpansionDiagnosesStaleBindingsAtTheCall)
{
	using namespace Durin;
	TStrongObjectPtr<DMaterialFunction> Function(NewObject<DMaterialFunction>());
	TStrongObjectPtr<DMaterialFunction> Caller(NewObject<DMaterialFunction>());
	const auto CallId = FGuid::NewGuid();
	ASSERT_TRUE(Testing::SetSurfaceCall(*Caller, Function.Get(), CallId));
	auto Root = Testing::MakeGraphExpression<DMaterialExpressionFunctionCall>();
	ASSERT_TRUE(Root->SetMaterialFunction(Caller.Get()));
	const std::array<DMaterialExpression*, 1> Expressions{Root.Get()};
	FMaterialRootInputs Outputs;
	Outputs.bUseMaterialAttributes = true;
	Outputs.Attributes = {Root.Get()};
	ASSERT_TRUE(MIR::FGraphBuilder(Expressions).FinishSurface(Outputs));
	auto* Call = Cast<DMaterialExpressionFunctionCall>(FindMaterialExpression(Caller->GetExpressionCollection().Expressions, CallId));
	ASSERT_TRUE(Call);
	const auto Reject = [&](FGuid Port) {
		const auto Result = MIR::FGraphBuilder(Expressions).FinishSurface(Outputs);
		ASSERT_FALSE(Result);
		ASSERT_FALSE(Result.Diagnostics.empty());
		EXPECT_EQ(Result.Diagnostics.front().NodeId, Call->Id);
		EXPECT_EQ(Result.Diagnostics.front().FunctionAssetPath, Caller->GetObjectPath());
		EXPECT_EQ(Result.Diagnostics.front().PortId, Port);
	};
	const auto Output = Call->FunctionOutputs.front();
	Call->FunctionOutputs.front().ExpectedType = EMaterialProgramValueType::Float3;
	Reject(Output.OutputId);
	Call->FunctionOutputs.front() = {FGuid::NewGuid(), Output.ExpectedType};
	Reject(Call->FunctionOutputs.front().OutputId);
	Call->FunctionOutputs.front() = Output;
	const auto Input = Call->FunctionInputs.front();
	Call->FunctionInputs.front().ExpectedType = EMaterialProgramValueType::Float;
	Reject(Input.InputId);
	Call->FunctionInputs.front() = Input;
	Call->FunctionInputs.push_back(Input);
	Reject(Input.InputId);
	Call->FunctionInputs.pop_back();
	auto Required = Function->GetFunctionSignature().Inputs.front();
	Required.bRequired = true;
	Required.Default = {};
	ASSERT_TRUE(Testing::SetSurfacePassThrough(*Function, Required));
	Reject(Required.Id);
	Call->FunctionInputs.clear();
	Reject(Required.Id);
}

TEST(FMaterialFunctionTests, CallRefreshRemapsOutputIndicesAndReplacementMatchesNames)
{
	using namespace Durin;
	TStrongObjectPtr<DMaterialFunction> First(NewObject<DMaterialFunction>());
	TStrongObjectPtr<DMaterialFunction> Second(NewObject<DMaterialFunction>());
	TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
	auto Input = Testing::MakeGraphExpression<DMaterialExpressionFunctionInput>();
	Input->Port = First->GetFunctionSignature().Inputs.front();
	auto Output = Testing::MakeGraphExpression<DMaterialExpressionFunctionOutput>();
	Output->Port = First->GetFunctionSignature().Outputs.front();
	Output->Source = {Input.Get()};
	const auto Original = Output->Port;
	auto Extra = Testing::MakeGraphExpression<DMaterialExpressionFunctionOutput>();
	Extra->Port = Original;
	Extra->Port.Id = FGuid::NewGuid();
	Extra->Port.Name = "Other";
	Extra->Port.DisplayOrder = 1;
	Extra->Source = {Input.Get()};
	const std::array<DMaterialExpression*, 3> Body{Input.Get(), Output.Get(), Extra.Get()};
	ASSERT_TRUE(First->SetFunctionExpressions(Body));
	auto Source = Testing::MakeGraphExpression<DMaterialExpressionMakeMaterialAttributes>();
	auto Draft = Testing::MakeGraphExpression<DMaterialExpressionFunctionCall>();
	ASSERT_TRUE(Draft->SetMaterialFunction(First.Get()));
	ASSERT_TRUE(Draft->GetInput(0));
	*Draft->GetInput(0) = {Source.Get()};
	FMaterialRootInputs Root;
	Root.Attributes = {Draft.Get(), 0, Original.Id};
	Root.bUseMaterialAttributes = true;
	const std::array<DMaterialExpression*, 2> Expressions{Source.Get(), Draft.Get()};
	ASSERT_TRUE(Material->SetMaterialExpressions(Expressions, Root));
	auto* Call = Cast<DMaterialExpressionFunctionCall>(FindMaterialExpression(Material->GetExpressionCollection().Expressions, Draft->Id));
	ASSERT_TRUE(Call);
	const auto* PackedInput = Material->GetExpressionInputForProperty(EMaterialProperty::MP_MaterialAttributes);
	ASSERT_NE(PackedInput, nullptr);
	const auto& Link = *PackedInput;
	Output->Port.DisplayOrder = 2;
	Output->Port.Name = "Renamed";
	ASSERT_TRUE(First->SetFunctionExpressions(Body));
	ASSERT_EQ(Link.Expression.Get(), Call);
	EXPECT_EQ(Link.OutputIndex, 1);
	EXPECT_EQ(Link.GetOutputId(), Original.Id);
	EXPECT_FALSE(Call->UpdateFromFunctionResource());

	Input->Port.Id = FGuid::NewGuid();
	Output->Port.Id = FGuid::NewGuid();
	ASSERT_TRUE(Second->SetFunctionExpressions(std::array<DMaterialExpression*, 2>{Input.Get(), Output.Get()}));
	ASSERT_TRUE(Call->SetMaterialFunction(Second.Get()));
	ASSERT_GE(Call->FindInputBindingIndex(Input->Port.Id), 0);
	ASSERT_TRUE(Call->GetInput(0));
	EXPECT_EQ(Call->GetInput(0)->GetExpressionId(), Source->Id);
	EXPECT_EQ(Link.OutputIndex, 0);
	EXPECT_EQ(Link.GetOutputId(), Output->Port.Id);
	EXPECT_FALSE(Call->SetMaterialFunction(nullptr));
	EXPECT_FALSE(Link.IsConnected());
}

TEST(FMaterialFunctionTests, NestedCallerKeepsSelectedOutputAfterCalleeReorder)
{
	using namespace Durin;
	FScopedOfflinePreparation Offline;
	Testing::FNestedSurfaceFixture Fixture;
	ASSERT_NO_FATAL_FAILURE(Fixture.Initialize());
	{
		FScopedFeedbackContext Scope(FFeedbackContext::Get());
		EXPECT_FALSE(IAssetTools::Get().CreateAsset("Abstract", "/NestedSurface", DMaterialFunctionInterface::StaticClass(), nullptr));
	}
	auto* Material = Fixture.LoadMaterial();
	ASSERT_TRUE(Material);
	ASSERT_TRUE(FinishMaterialCompileForTest(*Material));
	const auto Expected = Material->GetGameThreadShaderMap()->MaterialIdentity;
	ASSERT_NO_FATAL_FAILURE(Fixture.Unload());

	auto* Callee = LoadObject<DMaterialFunction>(Testing::MakePackageLeafAssetObjectPathForTests(Fixture.BasePath));
	ASSERT_TRUE(Callee);
	// Only the callee is resident when its new output takes the saved call's slot zero.
	auto Earlier = Testing::MakeGraphExpression<DMaterialExpressionFunctionOutput>();
	Earlier->Port = Callee->GetFunctionSignature().Outputs.front();
	Earlier->Port.Id = FGuid::NewGuid();
	Earlier->Port.Name = "Earlier";
	Earlier->Port.DisplayOrder = -1;
	auto Empty = Testing::MakeGraphExpression<DMaterialExpressionMakeMaterialAttributes>();
	Earlier->Source = {Empty.Get()};
	std::vector<DMaterialExpression*> Body;
	for (const auto& Expression : Callee->GetExpressionCollection().Expressions)
		Body.push_back(Expression.Get());
	Body.push_back(Empty.Get());
	Body.push_back(Earlier.Get());
	ASSERT_TRUE(Callee->SetFunctionExpressions(Body));
	ASSERT_TRUE(SavePackage(Callee->GetPackage()));

	Material = Fixture.LoadMaterial();
	ASSERT_TRUE(Material);
	ASSERT_TRUE(FinishMaterialCompileForTest(*Material));
	EXPECT_EQ(Material->GetGameThreadShaderMap()->MaterialIdentity, Expected);
	auto* Caller = LoadObject<DMaterialFunction>(Testing::MakePackageLeafAssetObjectPathForTests(Fixture.SurfacePath));
	ASSERT_TRUE(Caller);
	const auto Calls = GetFunctionCalls(*Caller);
	ASSERT_EQ(Calls.size(), 1u);
	EXPECT_EQ(Calls.front()->FindOutputBindingIndex(Earlier->Port.Id), 0);
	ASSERT_NO_FATAL_FAILURE(Fixture.Unload());
}

TEST(FMaterialFunctionTests, DependenciesRejectProspectiveOwnersRecursionAndMissingFunctions)
{
	using namespace Durin;
	auto* Caller = NewObject<DMaterialFunction>();
	auto* Callee = NewObject<DMaterialFunction>();
	ASSERT_TRUE(Testing::SetSurfaceCall(*Caller, Callee));
	const std::array<DMaterialFunctionInterface*, 1> Roots{Caller};
	ASSERT_TRUE(ValidateMaterialFunctionDependencies(Roots));
	EXPECT_FALSE(ValidateMaterialFunctionDependencies(Roots, Callee->GetObjectPath()));
	ASSERT_TRUE(Testing::SetSurfaceCall(*Callee, Caller));
	const auto Recursive = ValidateMaterialFunctionDependencies(Roots);
	EXPECT_FALSE(Recursive);
	ASSERT_FALSE(Recursive.Diagnostics.empty());
	EXPECT_EQ(Recursive.Diagnostics[0].CallPath.size(), 2u);
	ASSERT_TRUE(Testing::SetSurfaceCall(*Caller, nullptr));
	EXPECT_FALSE(ValidateMaterialFunctionDependencies(Roots));
	MarkAsGarbage(Caller);
	MarkAsGarbage(Callee);
	CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialFunctionTests, ClosureBoundsIncludeRepeatedSharedSubtrees)
{
	using namespace Durin;
	std::vector<DMaterialFunction*> Chain;
	for (uint32 Index = 0; Index <= MaterialFunctionMaxCallDepth; ++Index)
		Chain.push_back(NewObject<DMaterialFunction>(Durin::GetTransientPackage(), FName(std::format("DepthFunction{}", Index))));
	for (size_t Index = 1; Index < Chain.size(); ++Index)
		ASSERT_TRUE(Testing::SetSurfaceCall(*Chain[Index], Chain[Index - 1]));
	// The valid subtree is visited first so memoization must retain its depth.
	const std::array<DMaterialFunctionInterface*, 2> Roots{Chain[1], Chain.back()};
	const auto Result = ValidateMaterialFunctionDependencies(Roots);
	EXPECT_FALSE(Result);
	ASSERT_FALSE(Result.Diagnostics.empty());
	const std::array<DMaterialFunctionInterface*, 1> ValidRoots{Chain[MaterialFunctionMaxCallDepth - 1]};
	ASSERT_TRUE(ValidateMaterialFunctionDependencies(ValidRoots));
	const std::vector<DMaterialFunctionInterface*> RepeatedRoots(MaterialFunctionMaxDependencies + 1, Chain[0]);
	ASSERT_TRUE(ValidateMaterialFunctionDependencies(RepeatedRoots));
	for (auto* Function : Chain) MarkAsGarbage(Function);
	CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialFunctionTests, ExpansionPreservesIndependentInputsMultipleOutputsAndEquivalentKeys)
{
	using namespace Durin;
	auto* Function = NewObject<DMaterialFunction>();
	const FGuid ValueId{11, 1, 1, 1}, OffsetId{11, 1, 1, 2}, SumId{11, 1, 1, 3};
	auto* Value = NewObject<DMaterialExpressionFunctionInput>();
	auto* Offset = NewObject<DMaterialExpressionFunctionInput>();
	auto* Sum = NewObject<DMaterialExpressionAdd>();
	auto* SumOutput = NewObject<DMaterialExpressionFunctionOutput>();
	auto* OriginalOutput = NewObject<DMaterialExpressionFunctionOutput>();
	Value->Id = ValueId;
	Value->Port = FunctionPort(1, EMaterialProgramValueType::Float, "Value");
	Value->Port.bRequired = true;
	Offset->Id = OffsetId;
	Offset->Port = FunctionPort(2, EMaterialProgramValueType::Float, "Offset");
	Offset->Port.Default = {.Kind = EMaterialFunctionDefaultKind::Numeric, .Numeric = {1}};
	Sum->Id = SumId; Sum->A = {Value}; Sum->B = {Offset};
	SumOutput->Id = FGuid::NewGuid();
	SumOutput->Port = FunctionPort(3, EMaterialProgramValueType::Float, "Sum");
	SumOutput->Source = {Sum};
	OriginalOutput->Id = FGuid::NewGuid();
	OriginalOutput->Port = FunctionPort(4, EMaterialProgramValueType::Float, "Original");
	OriginalOutput->Source = {Value};
	std::vector<DMaterialExpression*> Body{Value, Offset, Sum, SumOutput, OriginalOutput};
	ASSERT_TRUE(Function->SetFunctionExpressions(Body));
	const FGuid FirstValue{12, 1, 1, 1}, SecondValue{12, 1, 1, 2};
	const FGuid FirstCall{12, 1, 1, 3}, SecondCall{12, 1, 1, 4};
	std::vector<DMaterialExpression*> Expressions;
	for (const auto& Pair : {std::pair{FirstCall, FirstValue}, std::pair{SecondCall, SecondValue}})
	{
		auto* Constant = NewObject<DMaterialExpressionScalarConstant>();
		Constant->Id = Pair.second; Constant->Value = Pair.first == FirstCall ? 2.f : 9.f;
		auto* Call = NewObject<DMaterialExpressionFunctionCall>();
		Call->Id = Pair.first;
		ASSERT_TRUE(Call->SetMaterialFunction(Function));
		const auto Binding = Call->FindInputBindingIndex(Value->Port.Id);
		ASSERT_GE(Binding, 0);
		Call->FunctionInputs[Binding].Input = {Constant};
		Expressions.push_back(Constant); Expressions.push_back(Call);
	}
	FMaterialRootInputs Outputs;
	Outputs.Get(EMaterialProperty::MP_Metallic) = {Expressions[1], 0, SumOutput->Port.Id};
	Outputs.Get(EMaterialProperty::MP_Roughness) = {Expressions[3], 0, SumOutput->Port.Id};
	Outputs.Get(EMaterialProperty::MP_AmbientOcclusion) = {Expressions[1], 0, OriginalOutput->Port.Id};
	FScopedOfflinePreparation Offline;
	TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
	ASSERT_TRUE(ApplyAndCompile(*Material, Expressions, Outputs));
	const auto Capture = SnapshotMaterialCompilerInput(*Material, {});
	ASSERT_TRUE(Capture);
	const auto& Owners = Capture.Snapshot->FunctionOwners;
	ASSERT_EQ(Owners.size(), 1u);
	EXPECT_EQ(Owners.front().Owner, FObjectKey(Function));
	EXPECT_EQ(Owners.front().Revision, Function->GetFunctionRevision());
	EXPECT_TRUE(AreMaterialFunctionOwnersCurrent(Owners));
	const auto Original = Material->GetGameThreadShaderMap()->MaterialIdentity;
	for (const auto CallId : {FirstCall, SecondCall})
	{
		EXPECT_TRUE(std::ranges::any_of(Material->GetAcceptedExpressionSources(), [&](const auto& Source) {
			return Source.NodeId == SumId && Source.FunctionAssetPath == Function->GetObjectPath()
				&& Source.CallPath == std::vector<FGuid>{CallId};
		}));
	}
	std::ranges::reverse(Body);
	SumOutput->Port.Name = "RenamedSum";
	ASSERT_TRUE(Function->SetFunctionExpressions(Body));
	EXPECT_FALSE(AreMaterialFunctionOwnersCurrent(Owners));
	std::ranges::reverse(Expressions);
	ASSERT_TRUE(ApplyAndCompile(*Material, Expressions, Outputs));
	EXPECT_EQ(Material->GetGameThreadShaderMap()->MaterialIdentity, Original);
	for (auto* Expression : Body) MarkAsGarbage(Expression);
	for (auto* Expression : Expressions) MarkAsGarbage(Expression);
	MarkAsGarbage(Function);
	CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialFunctionTests, NestedPureMathCompilesWithTheOriginalCallPath)
{
	using namespace Durin;
	using Type = EMaterialProgramValueType;
	TStrongObjectPtr<DMaterialFunction> Leaf(NewObject<DMaterialFunction>());
	const FGuid LeafInputId = FGuid::NewGuid(), LengthId = FGuid::NewGuid();
	auto* LeafInput = NewObject<DMaterialExpressionFunctionInput>();
	auto* Length = NewObject<DMaterialExpressionLength>();
	auto* LeafOutput = NewObject<DMaterialExpressionFunctionOutput>();
	LeafInput->Id = LeafInputId;
	LeafInput->Port = FunctionPort(101, Type::Float3, "Vector");
	LeafInput->Port.bRequired = true;
	LeafInput->Port.Constraint.Mode = EMaterialFunctionValueConstraintMode::NonSpatial;
	Length->Id = LengthId; Length->Input = {LeafInput};
	LeafOutput->Id = FGuid::NewGuid();
	LeafOutput->Port = FunctionPort(102, Type::Float, "Length");
	LeafOutput->Source = {Length};
	std::vector<DMaterialExpression*> LeafBody{LeafInput, Length, LeafOutput};
	ASSERT_TRUE(Leaf->SetFunctionExpressions(LeafBody));

	TStrongObjectPtr<DMaterialFunction> Wrapper(NewObject<DMaterialFunction>());
	const FGuid WrapperInputId = FGuid::NewGuid(), NestedCallId = FGuid::NewGuid();
	const FGuid ExponentId = FGuid::NewGuid(), PowerId = FGuid::NewGuid();
	auto* WrapperInput = NewObject<DMaterialExpressionFunctionInput>();
	auto* NestedCall = NewObject<DMaterialExpressionFunctionCall>();
	auto* Exponent = NewObject<DMaterialExpressionScalarConstant>();
	auto* Power = NewObject<DMaterialExpressionPow>();
	auto* WrapperOutput = NewObject<DMaterialExpressionFunctionOutput>();
	WrapperInput->Id = WrapperInputId;
	WrapperInput->Port = FunctionPort(103, Type::Float3, "Vector");
	WrapperInput->Port.bRequired = true;
	WrapperInput->Port.Constraint.Mode = EMaterialFunctionValueConstraintMode::NonSpatial;
	NestedCall->Id = NestedCallId;
	ASSERT_TRUE(NestedCall->SetMaterialFunction(Leaf.Get()));
	ASSERT_TRUE(NestedCall->GetInput(0));
	*NestedCall->GetInput(0) = {WrapperInput};
	Exponent->Id = ExponentId; Exponent->Value = 2;
	Power->Id = PowerId; Power->Base = FMaterialExpressionInput{
		NestedCall, 0, LeafOutput->Port.Id};
	Power->Exponent = {Exponent};
	WrapperOutput->Id = FGuid::NewGuid();
	WrapperOutput->Port = FunctionPort(104, Type::Float, "SquaredLength");
	WrapperOutput->Source = {Power};
	std::vector<DMaterialExpression*> WrapperBody{
		WrapperInput, NestedCall, Exponent, Power, WrapperOutput};
	ASSERT_TRUE(Wrapper->SetFunctionExpressions(WrapperBody));

	auto* Position = NewObject<DMaterialExpressionWorldPosition>();
	auto* Call = NewObject<DMaterialExpressionFunctionCall>();
	Position->Id = FGuid::NewGuid();
	Call->Id = FGuid::NewGuid();
	ASSERT_TRUE(Call->SetMaterialFunction(Wrapper.Get()));
	ASSERT_TRUE(Call->GetInput(0));
	*Call->GetInput(0) = {Position};
	std::vector<DMaterialExpression*> Expressions{Position, Call};
	FMaterialRootInputs Outputs;
	Outputs.Get(EMaterialProperty::MP_Roughness) = {Call, 0, WrapperOutput->Port.Id};
	FScopedOfflinePreparation Offline;
	TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
	ASSERT_TRUE(ApplyAndCompile(*Material, Expressions, Outputs));
	const auto Capture = SnapshotMaterialCompilerInput(*Material, {});
	ASSERT_TRUE(Capture);
	const auto& Owners = Capture.Snapshot->FunctionOwners;
	ASSERT_EQ(Owners.size(), 2u);
	EXPECT_TRUE(std::ranges::contains(Owners, FObjectKey(Wrapper.Get()), &FMaterialFunctionOwnerStamp::Owner));
	EXPECT_TRUE(std::ranges::contains(Owners, FObjectKey(Leaf.Get()), &FMaterialFunctionOwnerStamp::Owner));
	EXPECT_TRUE(std::ranges::any_of(Material->GetAcceptedExpressionSources(), [&](const auto& Source) {
		return Source.NodeId == LengthId
			&& Source.CallPath == std::vector<FGuid>{Call->Id, NestedCallId};
	}));
}

TEST(FMaterialFunctionTests, VertexInterpolatorCompilesThroughAFunctionCall)
{
	using namespace Durin;
	using Type = EMaterialProgramValueType;
	TStrongObjectPtr<DMaterialFunction> Function(NewObject<DMaterialFunction>());
	auto* Input = NewObject<DMaterialExpressionFunctionInput>();
	auto* Interpolator = NewObject<DMaterialExpressionVertexInterpolator>();
	auto* Output = NewObject<DMaterialExpressionFunctionOutput>();
	Input->Id = FGuid::NewGuid();
	Input->Port = FunctionPort(1, Type::Float, "Value");
	Input->Port.bRequired = true;
	Interpolator->Id = FGuid::NewGuid(); Interpolator->Input = {Input};
	Output->Id = FGuid::NewGuid();
	Output->Port = FunctionPort(2, Type::Float, "Interpolated");
	Output->Source = {Interpolator};
	std::vector<DMaterialExpression*> Body{Input, Interpolator, Output};
	ASSERT_TRUE(Function->SetFunctionExpressions(Body));

	auto* Time = NewObject<DMaterialExpressionTime>();
	auto* Call = NewObject<DMaterialExpressionFunctionCall>();
	Time->Id = FGuid::NewGuid(); Call->Id = FGuid::NewGuid();
	ASSERT_TRUE(Call->SetMaterialFunction(Function.Get()));
	ASSERT_TRUE(Call->GetInput(0));
	*Call->GetInput(0) = {Time};
	std::vector<DMaterialExpression*> Expressions{Time, Call};
	FMaterialRootInputs Outputs;
	Outputs.Get(EMaterialProperty::MP_Roughness) = {Call, 0, Output->Port.Id};
	FScopedOfflinePreparation Offline;
	TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
	ASSERT_TRUE(ApplyAndCompile(*Material, Expressions, Outputs));
	EXPECT_TRUE(std::ranges::any_of(Material->GetAcceptedExpressionSources(), [&](const auto& Source) {
		return Source.NodeId == Interpolator->Id && Source.CallPath == std::vector<FGuid>{Call->Id};
	}));
}

TEST(FMaterialFunctionTests, NestedTextureDefaultsYieldToConnectedRootResource)
{
	using namespace Durin;
	auto* Leaf = NewObject<DMaterialFunction>();
	auto* Wrapper = NewObject<DMaterialFunction>();
	const FGuid TextureId{31, 1, 1, 1}, UVId{31, 1, 1, 2}, SampleId{31, 1, 1, 3}, ColorId{31, 1, 1, 4};
	auto TextureInput = Testing::MakeGraphExpression<DMaterialExpressionFunctionInput>(TextureId);
	TextureInput->Port = FunctionPort(1, EMaterialProgramValueType::Texture2D, "Texture");
	TextureInput->Port.Default = {.Kind = EMaterialFunctionDefaultKind::Texture,
		.TextureFallback = EMaterialTextureFallback::Black};
	auto UVInput = Testing::MakeGraphExpression<DMaterialExpressionFunctionInput>(UVId);
	UVInput->Port = FunctionPort(2, EMaterialProgramValueType::Float2, "UV");
	UVInput->Port.Default.Kind = EMaterialFunctionDefaultKind::UV0;
	auto Sample = Testing::MakeGraphExpression<DMaterialExpressionTextureSample2D>(SampleId);
	Sample->Texture = {TextureInput.Get()}; Sample->UV = {UVInput.Get()};
	auto Color = Testing::MakeGraphExpression<DMaterialExpressionComponentMask>(ColorId);
	Color->Input = {Sample.Get()}; Color->SetChannels({true, true, true, false});
	auto Terminal = Testing::MakeGraphExpression<DMaterialExpressionFunctionOutput>({31, 1, 1, 5});
	Terminal->Port = FunctionPort(3, EMaterialProgramValueType::Float3, "Color");
	Terminal->Source = {Color.Get()};
	std::vector<DMaterialExpression*> Body{TextureInput.Get(), UVInput.Get(), Sample.Get(), Color.Get(), Terminal.Get()};
	ASSERT_TRUE(Leaf->SetFunctionExpressions(Body));
	auto OuterInput = Testing::MakeGraphExpression<DMaterialExpressionFunctionInput>();
	OuterInput->Port = TextureInput->Port;
	OuterInput->Port.Id = FGuid::NewGuid();
	OuterInput->Port.Default.TextureFallback = EMaterialTextureFallback::FlatRGNormal;
	const FGuid CallId{32, 1, 1, 1};
	auto InnerCall = Testing::MakeGraphExpression<DMaterialExpressionFunctionCall>(CallId);
	ASSERT_TRUE(InnerCall->SetMaterialFunction(Leaf));
	const auto TextureBinding = InnerCall->FindInputBindingIndex(TextureInput->Port.Id);
	ASSERT_GE(TextureBinding, 0);
	InnerCall->FunctionInputs[TextureBinding].Input = {OuterInput.Get()};
	auto OuterTerminal = Testing::MakeGraphExpression<DMaterialExpressionFunctionOutput>({32, 1, 1, 2});
	OuterTerminal->Port = Terminal->Port;
	OuterTerminal->Source = {InnerCall.Get(), 0, Terminal->Port.Id};
	ASSERT_TRUE(Wrapper->SetFunctionExpressions(std::array<DMaterialExpression*, 3>{
		OuterInput.Get(), InnerCall.Get(), OuterTerminal.Get()}));
	const FGuid RootCall{33, 1, 1, 1}, ParameterNode{33, 1, 1, 2}, ParameterId{33, 1, 1, 3};
	auto* Call = NewObject<DMaterialExpressionFunctionCall>();
	Call->Id = RootCall;
	ASSERT_TRUE(Call->SetMaterialFunction(Wrapper));
	std::vector<DMaterialExpression*> Expressions{Call};
	FMaterialRootInputs Outputs;
	Outputs.Get(EMaterialProperty::MP_BaseColor) = {Call, 0, Terminal->Port.Id};
	FScopedOfflinePreparation Offline;
	TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
	ASSERT_TRUE(ApplyAndCompile(*Material, Expressions, Outputs));
	const auto Default = Material->GetGameThreadShaderMap();
	EXPECT_EQ(Default->GetUniformExpressionSet().Layout.ResourceFieldCount, 0u);
	OuterInput->Port.Default.TextureFallback = EMaterialTextureFallback::Black;
	ASSERT_TRUE(Wrapper->SetFunctionExpressions(std::array<DMaterialExpression*, 3>{
		OuterInput.Get(), InnerCall.Get(), OuterTerminal.Get()}));
	ASSERT_TRUE(FinishMaterialCompileForTest(*Material));
	EXPECT_NE(Material->GetGameThreadShaderMap()->MaterialIdentity, Default->MaterialIdentity);
	auto* Parameter = NewObject<DMaterialExpressionTextureParameter>();
	Parameter->Id = ParameterNode; Parameter->Metadata = {.Id = ParameterId, .Name = "RootTexture"};
	Expressions.push_back(Parameter);
	ASSERT_TRUE(Call->GetInput(0));
	*Call->GetInput(0) = {Parameter};
	ASSERT_TRUE(ApplyAndCompile(*Material, Expressions, Outputs));
	const auto Connected = Material->GetGameThreadShaderMap();
	ASSERT_TRUE(Connected);
	const auto& Uniforms = Connected->GetUniformExpressionSet();
	EXPECT_EQ(Uniforms.Layout.ResourceFieldCount, 1u);
	ASSERT_EQ(Uniforms.ActiveParameters.size(), 1u);
	EXPECT_EQ(Uniforms.ActiveParameters.front().Id, Parameter->Metadata.Name.ToString());

	// Returning the sampled color in material attributes must keep the root texture binding.
	Terminal->Port.Type = EMaterialProgramValueType::MaterialAttributes;
	const FGuid SurfaceInput{34, 1, 1, 1}, SurfaceSet{34, 1, 1, 2};

	auto SurfaceParameter = Testing::MakeGraphExpression<DMaterialExpressionFunctionInput>(SurfaceInput);
	SurfaceParameter->Port = FunctionPort(4, EMaterialProgramValueType::MaterialAttributes, "BaseSurface");
	SurfaceParameter->Port.Default.Kind = EMaterialFunctionDefaultKind::MaterialAttributes;
	auto SurfaceOverride = Testing::MakeGraphExpression<DMaterialExpressionSetMaterialAttributes>(SurfaceSet);
	Terminal->Source = {SurfaceOverride.Get()};
	SurfaceOverride->Surface = {SurfaceParameter.Get()};
	SurfaceOverride->Attributes = {{EMaterialProperty::MP_BaseColor, {Color.Get()}}};
	Body.push_back(SurfaceParameter.Get());
	Body.push_back(SurfaceOverride.Get());
	ASSERT_TRUE(Leaf->SetFunctionExpressions(Body));
	ASSERT_TRUE(Call->SetMaterialFunction(Leaf));
	const auto RootTexture = Call->FindInputBindingIndex(TextureInput->Port.Id);
	ASSERT_GE(RootTexture, 0);
	Call->FunctionInputs[RootTexture].Input = {Parameter};
	Outputs = {}; Outputs.Attributes = {Call, 0, Terminal->Port.Id}; Outputs.bUseMaterialAttributes = true;
	ASSERT_TRUE(ApplyAndCompile(*Material, Expressions, Outputs));
	EXPECT_EQ(Material->GetGameThreadShaderMap()->GetUniformExpressionSet().Layout.ResourceFieldCount, 1u);
	for (auto* Expression : Expressions) MarkAsGarbage(Expression);
	MarkAsGarbage(Wrapper);
	MarkAsGarbage(Leaf);
	CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialFunctionTests, RootCallsCommitAtomicallyAndInvalidateInstancesOnFailure)
{
	using namespace Durin;
	FScopedOfflinePreparation Offline;
	auto* Function = NewObject<DMaterialFunction>();
	auto* Material = NewObject<DMaterial>();
	auto* Instance = NewObject<DMaterialInstanceConstant>();
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	ASSERT_TRUE(Instance->SetParentEditorOnly(Material));
	const auto& Output = Function->GetFunctionSignature().Outputs[0];
	const FGuid CallId{41, 1, 1, 1};
	auto Call = Testing::MakeGraphExpression<DMaterialExpressionFunctionCall>(CallId);
	ASSERT_TRUE(Call->SetMaterialFunction(Function));
	const std::array<DMaterialExpression*, 1> Expressions{Call.Get()};
	FMaterialRootInputs Outputs;
	Outputs.Attributes = {Call.Get(), 0, Output.Id}; Outputs.bUseMaterialAttributes = true;
	const auto Before = Material->CaptureRootInputs();
	const auto BeforeRevision = Material->GetMaterialProgramRevision();
	auto InvalidOutputs = Outputs;
	InvalidOutputs.Attributes.Expression = NewObject<DMaterialExpressionScalarConstant>();
	EXPECT_FALSE(Material->SetMaterialExpressions(Expressions, InvalidOutputs));
	EXPECT_EQ(Material->CaptureRootInputs(), Before);
	EXPECT_EQ(Material->GetMaterialProgramRevision(), BeforeRevision);
	ASSERT_TRUE(Material->SetMaterialExpressions(Expressions, Outputs));
	ASSERT_EQ(GetFunctionCalls(*Material).size(), 1u);
	EXPECT_EQ(GetFunctionCalls(*Material)[0]->Function.Get(), Function);
	ASSERT_TRUE(Material->CompileEdits());
	ASSERT_TRUE(Material->GetGameThreadShaderMap());
	EXPECT_EQ(Instance->GetGameThreadShaderMap(), Material->GetGameThreadShaderMap());
	EXPECT_TRUE(std::ranges::any_of(Material->GetAcceptedExpressionSources(), [&](const auto& Source) {
		return !Source.CallPath.empty() && Source.CallPath.front() == CallId;
	}));
	Call->Function = nullptr;
	ASSERT_TRUE(Material->SetMaterialExpressions(Expressions, Outputs));
	EXPECT_FALSE(Material->CompileEdits());
	EXPECT_FALSE(Material->GetGameThreadShaderMap());
	EXPECT_FALSE(Instance->GetGameThreadShaderMap());
	EXPECT_TRUE(std::ranges::any_of(Material->GetMaterialCompileDiagnostics(), [&](const auto& Diagnostic) {
		return Diagnostic.NodeId == CallId;
	}));
	MarkAsGarbage(Instance);
	MarkAsGarbage(Material);
	MarkAsGarbage(Function);
	CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialFunctionTests, ImportProvenanceRoundtripsWithoutChangingGraphOrCompileRevision)
{
	using namespace Durin;
	FScopedOfflinePreparation Offline;
	const auto Root = Testing::CreateTestFixtureDirectory("ImportProvenance");
	const std::array Mounts{FMountPoint{.VirtualRoot = "/ImportProvenance/", .Owner = EMountOwner::Test,
		.Root = Root, .bAutoScan = true, .bContentWritable = true}};
	Testing::FScopedMountRegistryFixture Registry(Mounts);
	ASSERT_TRUE(Registry.IsValid());
	ASSERT_TRUE(RefreshAssetRegistry());
	FPackagePath ParentPath, InstancePath;
	ASSERT_TRUE(FPackagePath::TryCreate("/ImportProvenance/Parent", ParentPath));
	ASSERT_TRUE(FPackagePath::TryCreate("/ImportProvenance/Instance", InstancePath));
	DMaterial* Parent = nullptr;
	DMaterialInstanceConstant* Instance = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(ParentPath, Parent));
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(InstancePath, Instance));
	Parent->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	ASSERT_TRUE(Instance->SetParentEditorOnly(Parent));
	const auto Outputs = Parent->CaptureRootInputs();
	const auto ExpressionCount = Parent->GetExpressionCollection().Expressions.size();
	const auto Revision = Parent->GetMaterialContentRevision();
	auto* ParentData = NewObject<DSceneAssetImportData>(Parent, "AssetImportData");
	ParentData->SourceIdentity = "source.gltf";
	ParentData->OutputIdentity = Parent->GetFName().ToString();
	ASSERT_TRUE(Parent->SetAssetImportData(*ParentData));

	auto* InstanceData = NewObject<DSceneAssetImportData>(Instance, "AssetImportData");
	InstanceData->SourceIdentity = "source.gltf";
	InstanceData->OutputIdentity = Instance->GetFName().ToString();
	ASSERT_TRUE(Instance->SetAssetImportData(*InstanceData));
	EXPECT_EQ(Parent->GetMaterialContentRevision(), Revision);
	EXPECT_EQ(CaptureMaterialOutputBindings(*Parent), CaptureMaterialOutputBindings(Outputs));
	EXPECT_EQ(Parent->GetExpressionCollection().Expressions.size(), ExpressionCount);
	EXPECT_TRUE(Parent->GetParameterDefinitions().empty());
	ASSERT_TRUE(SavePackage(Parent->GetPackage()));
	ASSERT_TRUE(SavePackage(Instance->GetPackage()));
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(InstancePath));
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(ParentPath));
	CollectGarbage(Durin::EObjectFlags::Standalone);
	{
		auto LoadedValue = LoadObject<DMaterialInstanceConstant>(Testing::MakePackageLeafAssetObjectPathForTests(InstancePath), Durin::EObjectLoadFlags::NoWarn);
		Instance = LoadedValue;
		ASSERT_TRUE(LoadedValue);
	}
	Parent = Cast<DMaterial>(Instance->GetParent());
	ASSERT_NE(Parent, nullptr);
	for (DMaterialInterface* Asset : std::array<DMaterialInterface*, 2>{Parent, Instance})
	{
		const auto* Data = Cast<DSceneAssetImportData>(Asset->GetAssetImportData());
		ASSERT_TRUE(Data);
		EXPECT_EQ(Data->GetOuter(), Asset);
		EXPECT_EQ(Data->SourceIdentity, "source.gltf");
		EXPECT_EQ(Data->OutputIdentity, Asset->GetFName().ToString());
	}
	EXPECT_EQ(CaptureMaterialOutputBindings(*Parent), CaptureMaterialOutputBindings(Outputs));
	EXPECT_EQ(Parent->GetExpressionCollection().Expressions.size(), ExpressionCount);
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(InstancePath));
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(ParentPath));
	CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialFunctionTests, TypedFieldsRoundtripAndRejectInvalidCoordinateDefaults)
{
	using namespace Durin;
	using namespace Durin::MaterialEditor;
	FScopedOfflinePreparation Offline;
	const auto Root = Testing::CreateTestFixtureDirectory("CompactRoundtrip");
	const std::array Mounts{FMountPoint{.VirtualRoot = "/CompactRoundtrip/", .Owner = EMountOwner::Test,
		.Root = Root, .bAutoScan = true, .bContentWritable = true}};
	Testing::FScopedMountRegistryFixture Registry(Mounts);
	ASSERT_TRUE(Registry.IsValid());
	ASSERT_TRUE(RefreshAssetRegistry());
	FPackagePath MaterialPath, FunctionPath;
	ASSERT_TRUE(FPackagePath::TryCreate("/CompactRoundtrip/Material", MaterialPath));
	ASSERT_TRUE(FPackagePath::TryCreate("/CompactRoundtrip/Function", FunctionPath));
	DMaterial* Material = nullptr;
	DMaterialFunction* Function = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(MaterialPath, Material));
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(FunctionPath, Function));
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);

	TStrongObjectPtr<DMaterialGraph> AuthoringGraph(DMaterialGraph::Create(*Material));
	TStrongObjectPtr<DMaterialGraph> FunctionAuthoringGraph(DMaterialGraph::Create(*Function));
	ASSERT_TRUE(Testing::CreateGraphCatalogNode(*AuthoringGraph, DMaterialExpressionTextureSampleParameter2D::StaticClass()));
	const auto Multiply = Testing::CreateGraphCatalogNode(*FunctionAuthoringGraph, DMaterialExpressionMultiply::StaticClass());
	ASSERT_TRUE(Multiply && !Multiply->empty());
	const auto Call = Testing::CreatedNodeId(AuthoringGraph->InsertFunctionCall(*Function, 300, 0, false));
	ASSERT_TRUE(Call);
	ASSERT_TRUE(Testing::WriteConnection(Material, EMaterialProperty::MP_MaterialAttributes, FMaterialProgramLink{Call.value(), 0, Function->GetFunctionSignature().Outputs[0].Id}, true, false).DidChange());
	const auto ExpectedSignature = Function->GetFunctionSignature();
	const auto FunctionObjectPath = Function->GetObjectPath();
	const auto* Sample = Cast<DMaterialExpressionTextureSampleParameter2D>(Material->GetExpressionCollection().Expressions.front().Get());
	ASSERT_NE(Sample, nullptr);
	const auto TextureId = Sample->Metadata.Id;
	ASSERT_TRUE(SavePackage(Function->GetPackage()));
	auto SaveMaterial = SavePackageDetailed(Material->GetPackage());
	ASSERT_TRUE(SaveMaterial) << (SaveMaterial.Error ? SaveMaterial.Error->ToString() : std::string{});
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(MaterialPath));
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(FunctionPath));
	CollectGarbage(Durin::EObjectFlags::Standalone);
	{
		auto LoadedValue = LoadObject<DMaterial>(Testing::MakePackageLeafAssetObjectPathForTests(MaterialPath), Durin::EObjectLoadFlags::NoWarn);
		Material = LoadedValue;
		ASSERT_TRUE(LoadedValue);
	}
	{
		auto LoadedValue = LoadObject<DMaterialFunction>(Testing::MakePackageLeafAssetObjectPathForTests(FunctionPath), Durin::EObjectLoadFlags::NoWarn);
		Function = LoadedValue;
		ASSERT_TRUE(LoadedValue);
	}
	EXPECT_TRUE(Cast<DMaterialExpressionMultiply>(
		FindMaterialExpression(Function->GetExpressionCollection().Expressions, Multiply->front())));
	EXPECT_EQ(Function->GetFunctionSignature(), ExpectedSignature);
	EXPECT_NE(Material->FindParameterDefinition(TextureId), nullptr);
	ASSERT_EQ(GetFunctionCalls(*Material).size(), 1u);
	EXPECT_EQ(GetFunctionCalls(*Material)[0]->Function.Get(), Function);
	EXPECT_EQ(Function->GetObjectPath(), FunctionObjectPath);
	auto Invalid = Testing::MakeGraphExpression<DMaterialExpressionTextureSampleParameter2D>();
	Invalid->Metadata.Id = TextureId;
	Invalid->Metadata.Name = "InvalidUV";
	Invalid->UV.Connection.OutputIndex = 1;
	const std::array<DMaterialExpression*, 1> InvalidExpressions{Invalid.Get()};
	FMaterialRootInputs InvalidRoots;
	InvalidRoots.Get(EMaterialProperty::MP_BaseColor) = {Invalid.Get()};
	const auto Rejected = MIR::FGraphBuilder(InvalidExpressions).FinishSurface(InvalidRoots);
	EXPECT_FALSE(Rejected);
	ASSERT_FALSE(Rejected.Diagnostics.empty());
	EXPECT_EQ(Rejected.Diagnostics.front().NodeId, Invalid->Id);
	EXPECT_EQ(Rejected.Diagnostics.front().Message, "Disconnected UV input has an output selector.");
	EXPECT_NE(Material->FindParameterDefinition(TextureId), nullptr);
	const auto* Link = Material->GetExpressionInputForProperty(EMaterialProperty::MP_MaterialAttributes);
	ASSERT_TRUE(Link);
	EXPECT_EQ(Link->GetExpressionId(), *Call);
	EXPECT_EQ(Link->GetOutputId(), ExpectedSignature.Outputs.front().Id);
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(MaterialPath));
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(FunctionPath));
	CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialFunctionTests, NestedSurfaceOverridesAndSelectedOutputsPreserveAttributes)
{
	using namespace Durin;
	auto* Leaf = NewObject<DMaterialFunction>();
	auto* Wrapper = NewObject<DMaterialFunction>();
	ASSERT_TRUE(SetMetallicOverride(*Leaf, FGuid::NewGuid(), .75f));
	ASSERT_TRUE(Testing::SetSurfaceCall(*Wrapper, Leaf));
	const FGuid CallId{52, 1, 1, 1}, GetId{52, 1, 1, 2};
	const auto Output = Wrapper->GetFunctionSignature().Outputs[0];
	auto* Call = NewObject<DMaterialExpressionFunctionCall>();
	auto* Get = NewObject<DMaterialExpressionGetMaterialAttributes>();
	Call->Id = CallId;
	ASSERT_TRUE(Call->SetMaterialFunction(Wrapper));
	Get->Id = GetId; Get->Surface = {Call, 0, Output.Id};
	Get->AttributeIDs = {FMaterialAttributeDefinitionMap::GetID(EMaterialProperty::MP_Normal),
		FMaterialAttributeDefinitionMap::GetID(EMaterialProperty::MP_Metallic)};
	const std::array<DMaterialExpression*, 2> Expressions{Call, Get};
	FMaterialRootInputs Outputs;
	Outputs.Get(EMaterialProperty::MP_Normal) = {Get, static_cast<uint8>(EMaterialProperty::MP_Normal)};
	Outputs.Get(EMaterialProperty::MP_Roughness) = {Get, static_cast<uint8>(EMaterialProperty::MP_Metallic)};
	FScopedOfflinePreparation Offline;
	TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
	ASSERT_TRUE(ApplyAndCompile(*Material, Expressions, Outputs));
	const auto Original = Material->GetGameThreadShaderMap()->MaterialIdentity;
	Get->AttributeIDs.push_back(FMaterialAttributeDefinitionMap::GetID(EMaterialProperty::MP_Roughness));
	ASSERT_TRUE(ApplyAndCompile(*Material, Expressions, Outputs));
	EXPECT_EQ(Material->GetGameThreadShaderMap()->MaterialIdentity, Original);
	ASSERT_TRUE(SetMetallicOverride(*Leaf, FGuid::NewGuid(), .25f));
	ASSERT_TRUE(FinishMaterialCompileForTest(*Material));
	EXPECT_NE(Material->GetGameThreadShaderMap()->MaterialIdentity, Original);
	Get->AttributeIDs = {FMaterialAttributeDefinitionMap::GetID(EMaterialProperty::MP_Normal)};
	EXPECT_FALSE(MIR::FGraphBuilder(Expressions).FinishSurface(Outputs));
	MarkAsGarbage(Call); MarkAsGarbage(Get);
	MarkAsGarbage(Wrapper);
	MarkAsGarbage(Leaf);
	CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialFunctionTests, SurfaceOverridesSupportAllEightAttributesAndRejectInvalidBindings)
{
	using namespace Durin;
	auto* Base = NewObject<DMaterialExpressionMakeMaterialAttributes>();
	auto* Set = NewObject<DMaterialExpressionSetMaterialAttributes>();
	Base->Id = FGuid::NewGuid(); Set->Id = FGuid::NewGuid(); Set->Surface = {Base};
	using P = EMaterialProperty;
	const std::pair<P, FMaterialExpressionInput*> Inputs[]{
		{P::MP_BaseColor, &Base->BaseColor}, {P::MP_Normal, &Base->Normal},
		{P::MP_Metallic, &Base->Metallic}, {P::MP_Roughness, &Base->Roughness},
		{P::MP_AmbientOcclusion, &Base->AmbientOcclusion}, {P::MP_EmissiveColor, &Base->EmissiveColor},
		{P::MP_Opacity, &Base->Opacity}, {P::MP_OpacityMask, &Base->OpacityMask}};
	std::vector<DMaterialExpression*> Expressions{Base, Set};
	for (const auto& [Attribute, Input] : Inputs)
	{
		const auto Index = Set->Attributes.size();
		DMaterialExpression* Constant;
		if (GetMaterialSurfaceOutputType(Attribute) == EMaterialProgramValueType::Float3)
		{
			auto* Vector = NewObject<DMaterialExpressionVector3Constant>();
			Vector->Value = FVector3{.125f * Index, .25f, .5f}; Constant = Vector;
			Vector->bTangentSpaceNormal = Attribute == EMaterialProperty::MP_Normal;
		}
		else
		{
			auto* Scalar = NewObject<DMaterialExpressionScalarConstant>();
			Scalar->Value = .125f * Index; Constant = Scalar;
		}
		Constant->Id = FGuid::NewGuid(); Expressions.push_back(Constant);
		*Input = {Constant}; Set->Attributes.push_back({Attribute, *Input});
	}
	FMaterialRootInputs Outputs;
	Outputs.Attributes = {Set}; Outputs.bUseMaterialAttributes = true;
	FScopedOfflinePreparation Offline;
	TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
	ASSERT_TRUE(ApplyAndCompile(*Material, Expressions, Outputs));
	const auto Original = Material->GetGameThreadShaderMap()->MaterialIdentity;
	std::ranges::reverse(Set->Attributes);
	ASSERT_TRUE(ApplyAndCompile(*Material, Expressions, Outputs));
	EXPECT_EQ(Material->GetGameThreadShaderMap()->MaterialIdentity, Original);
	Set->Attributes.clear();
	ASSERT_TRUE(ApplyAndCompile(*Material, Expressions, Outputs));
	EXPECT_EQ(Material->GetGameThreadShaderMap()->MaterialIdentity, Original);
	Set->Attributes = {{EMaterialProperty::MP_Metallic, Base->BaseColor}};
	ASSERT_TRUE(ApplyAndCompile(*Material, Expressions, Outputs));
	Set->Attributes = {{EMaterialProperty::MP_BaseColor, Base->Normal}};
	ASSERT_TRUE(ApplyAndCompile(*Material, Expressions, Outputs));
	Set->Attributes = {{EMaterialProperty::MP_Metallic, Base->Metallic}, {EMaterialProperty::MP_Metallic, Base->Metallic}};
	EXPECT_FALSE(MIR::FGraphBuilder(Expressions).FinishSurface(Outputs));
	Set->Attributes = {{static_cast<EMaterialProperty>(255), Base->Metallic}};
	EXPECT_FALSE(MIR::FGraphBuilder(Expressions).FinishSurface(Outputs));
	for (auto* Expression : Expressions) MarkAsGarbage(Expression);
	CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialFunctionTests, NestedDiagnosticsIdentifyOwningDocumentAndRootInvocation)
{
	using namespace Durin;
	auto* Leaf = NewObject<DMaterialFunction>();
	auto* Wrapper = NewObject<DMaterialFunction>();
	ASSERT_TRUE(Testing::SetSurfaceCall(*Wrapper, Leaf));
	auto* Call = NewObject<DMaterialExpressionFunctionCall>();
	Call->Id = FGuid::NewGuid();
	ASSERT_TRUE(Call->SetMaterialFunction(Wrapper));
	const auto Output = Wrapper->GetFunctionSignature().Outputs[0];
	DMaterialExpressionFunctionCall* Nested = nullptr;
	DMaterialExpressionFunctionOutput* WrapperTerminal = nullptr;
	for (const auto& Expression : Wrapper->GetExpressionCollection().Expressions)
	{
		if (auto* Found = Cast<DMaterialExpressionFunctionCall>(Expression.Get())) Nested = Found;
		if (auto* Found = Cast<DMaterialExpressionFunctionOutput>(Expression.Get())) WrapperTerminal = Found;
	}
	DMaterialExpressionFunctionOutput* Terminal = nullptr;
	for (const auto& Expression : Leaf->GetExpressionCollection().Expressions)
		if (auto* Found = Cast<DMaterialExpressionFunctionOutput>(Expression.Get())) Terminal = Found;
	ASSERT_NE(Nested, nullptr); ASSERT_NE(Terminal, nullptr); ASSERT_NE(WrapperTerminal, nullptr);
	const auto SavedSource = Terminal->Source;
	Terminal->Source.Expression = NewObject<DMaterialExpressionScalarConstant>();
	const std::array<DMaterialExpression*, 1> Expressions{Call};
	FMaterialRootInputs Outputs;
	Outputs.Attributes = {Call, 0, Output.Id}; Outputs.bUseMaterialAttributes = true;
	FScopedOfflinePreparation Offline;
	TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	ASSERT_TRUE(Material->SetMaterialExpressions(Expressions, Outputs));
	EXPECT_FALSE(Material->CompileEdits());
	EXPECT_TRUE(std::ranges::any_of(Material->GetMaterialCompileDiagnostics(), [&](const auto& Diagnostic) {
		return Diagnostic.NodeId == Terminal->Id && Diagnostic.FunctionAssetPath == Leaf->GetObjectPath()
			&& Diagnostic.CallPath == std::vector<FGuid>{Call->Id, Nested->Id};
	}));
	Terminal->Source = SavedSource;
	Nested->FunctionOutputs[0].OutputId = {98, 98, 98, 98};
	WrapperTerminal->Source.OutputIndex = 0;
	EXPECT_FALSE(Material->CompileEdits());
	EXPECT_TRUE(std::ranges::any_of(Material->GetMaterialCompileDiagnostics(), [&](const auto& Diagnostic) {
		return Diagnostic.NodeId == Nested->Id && Diagnostic.FunctionAssetPath == Wrapper->GetObjectPath()
			&& Diagnostic.CallPath == std::vector<FGuid>{Call->Id};
	}));
	MarkAsGarbage(Call); MarkAsGarbage(Wrapper); MarkAsGarbage(Leaf); CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialFunctionTests, CachedExpressionDependenciesSpanQualityLevelsAndRefreshAfterLeafEdit)
{
	using namespace Durin;
	FScopedOfflinePreparation Offline;
	TStrongObjectPtr<DMaterialFunction> Leaf(NewObject<DMaterialFunction>()), Wrapper(NewObject<DMaterialFunction>());
	ASSERT_TRUE(Testing::SetSurfaceCall(*Wrapper, Leaf.Get()));
	TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	ASSERT_TRUE(PublishRootFunction(*Material, *Wrapper, {55, 1, 1, 1}));
	const auto Before = Material->GetCachedExpressionData();
	const auto BaseId = Material->GetStateId();
	std::array<FMaterialShaderMapId, 2> Ids;
	const std::array Qualities{EMaterialQualityLevel::Low, EMaterialQualityLevel::High};
	for (size_t Index = 0; Index < Qualities.size(); ++Index)
	{
		ASSERT_TRUE(Material->RequestPreviewProgramCompile(Qualities[Index], ERHIFeatureLevel::SM5));
		auto* Resource = Material->GetMaterialResource(ERHIFeatureLevel::SM5, Qualities[Index]);
		ASSERT_TRUE(Resource && Resource->GetGameThreadShaderMap());
		Ids[Index] = Resource->GetShaderMapId();
		EXPECT_EQ(Ids[Index], Resource->GetGameThreadShaderMap()->ShaderMapId);
		EXPECT_EQ(Before, Material->GetCachedExpressionData());
	}
	EXPECT_NE(Ids[0], Ids[1]);
	auto Port = Leaf->GetFunctionSignature().Inputs.front();
	Port.Default.Surface.Get(EMaterialProperty::MP_Roughness).Literal.X = 0.21f;
	ASSERT_TRUE(Testing::SetSurfacePassThrough(*Leaf, Port));
	const auto After = Material->GetCachedExpressionData();
	EXPECT_NE(Before, After);
	EXPECT_EQ(BaseId, Material->GetStateId());
	for (size_t Index = 0; Index < Qualities.size(); ++Index)
	{
		auto* Resource = Material->GetMaterialResource(ERHIFeatureLevel::SM5, Qualities[Index]);
		ASSERT_TRUE(Resource);
		const auto NewId = Resource->GetShaderMapId();
		EXPECT_TRUE(NewId.IsValid());
		EXPECT_NE(NewId, Ids[Index]);
		ASSERT_TRUE(Material->RequestPreviewProgramCompile(Qualities[Index], ERHIFeatureLevel::SM5));
		ASSERT_TRUE(Resource->GetGameThreadShaderMap());
		EXPECT_EQ(NewId, Resource->GetGameThreadShaderMap()->ShaderMapId);
		EXPECT_EQ(After, Material->GetCachedExpressionData());
	}
}

TEST(FMaterialFunctionTests, DependencyEditsInvalidateProgramsAndPreserveOwnerSourceMaps)
{
	using namespace Durin;
	FScopedOfflinePreparation Offline;
	auto* Leaf = NewObject<DMaterialFunction>();
	auto* Wrapper = NewObject<DMaterialFunction>();
	ASSERT_TRUE(Testing::SetSurfaceCall(*Wrapper, Leaf));
	auto* First = NewObject<DMaterial>();
	auto* Second = NewObject<DMaterial>();
	auto* Child = NewObject<DMaterialInstanceConstant>();
	First->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	Second->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	ASSERT_TRUE(Child->SetParentEditorOnly(First));
	const auto Output = Wrapper->GetFunctionSignature().Outputs[0];
	const FGuid FirstCall{55, 1, 1, 1}, SecondCall{55, 1, 1, 2};
	for (const auto& Pair : {std::pair{First, FirstCall}, std::pair{Second, SecondCall}})
	{
		ASSERT_TRUE(PublishRootFunction(*Pair.first, *Wrapper, Pair.second));
		ASSERT_TRUE(Pair.first->CompileEdits());
	}
	const auto Accepted = First->GetGameThreadShaderMap();
	ASSERT_TRUE(Accepted);
	const auto SecondAccepted = Second->GetGameThreadShaderMap();
	ASSERT_TRUE(SecondAccepted);
	EXPECT_NE(SecondAccepted, Accepted);
	EXPECT_EQ(SecondAccepted->MaterialIdentity, Accepted->MaterialIdentity);
	const auto ChildAccepted = Child->GetGameThreadShaderMap();
	ASSERT_TRUE(ChildAccepted);
	EXPECT_EQ(ChildAccepted, Accepted);
	auto* Dynamic = DMaterialInstanceDynamic::Create(Child);
	ASSERT_TRUE(Dynamic);
	EXPECT_TRUE(Dynamic->GetGameThreadShaderMap());
	ASSERT_FALSE(First->GetAcceptedExpressionSources().empty());
	ASSERT_FALSE(Second->GetAcceptedExpressionSources().empty());
	EXPECT_EQ(First->GetAcceptedExpressionSources()[0].CallPath[0], FirstCall);
	EXPECT_EQ(Second->GetAcceptedExpressionSources()[0].CallPath[0], SecondCall);
	const auto ReplacementCall = FGuid::NewGuid();
	ASSERT_TRUE(PublishRootFunction(*First, *Wrapper, ReplacementCall));
	EXPECT_TRUE(First->GetMaterialCompileStatus().HasUnsubmittedEdits());
	ASSERT_TRUE(First->CompileEdits());
	ASSERT_TRUE(First->GetGameThreadShaderMap());
	EXPECT_EQ(First->GetGameThreadShaderMap()->MaterialIdentity, Accepted->MaterialIdentity);
	const auto Sources = First->GetAcceptedExpressionSources();
	ASSERT_FALSE(Sources.empty());
	ASSERT_FALSE(Sources[0].CallPath.empty());
	EXPECT_EQ(Sources[0].CallPath[0], ReplacementCall);
	const auto Before = First->GetMaterialContentRevision();
	ASSERT_TRUE(Leaf->SetFunctionPresentation({.Nodes = {{Leaf->GetExpressionCollection().Expressions[0]->Id, 70, 80}}}));
	EXPECT_EQ(First->GetMaterialContentRevision(), Before);
	auto Port = Leaf->GetFunctionSignature().Inputs.front();
	Port.Default.Surface.Get(EMaterialProperty::MP_Roughness).Literal.X = 0.21f;
	ASSERT_TRUE(Testing::SetSurfacePassThrough(*Leaf, Port));
	for (const auto* Caller : {First, Second})
	{
		EXPECT_TRUE(Caller->GetMaterialCompileStatus().HasUnsubmittedEdits());
		EXPECT_FALSE(Caller->GetGameThreadShaderMap());
	}

	EXPECT_FALSE(Child->GetMaterialCompileStatus().HasUnsubmittedEdits());
	EXPECT_FALSE(Child->GetGameThreadShaderMap());
	EXPECT_FALSE(Dynamic->GetGameThreadShaderMap());
	ASSERT_TRUE(First->CompileEdits());
	ASSERT_TRUE(Second->CompileEdits());
	EXPECT_NE(First->GetGameThreadShaderMap()->ShaderMapId, Accepted->ShaderMapId);
	EXPECT_EQ(First->GetGameThreadShaderMap(), Child->GetGameThreadShaderMap());
	EXPECT_EQ(First->GetGameThreadShaderMap()->MaterialIdentity,
		Second->GetGameThreadShaderMap()->MaterialIdentity);
	ASSERT_TRUE(Testing::SetSurfaceCall(*Wrapper, nullptr));
	EXPECT_FALSE(First->CompileEdits());
	EXPECT_FALSE(First->GetGameThreadShaderMap());
	EXPECT_FALSE(Child->GetGameThreadShaderMap());
	EXPECT_TRUE(First->GetAcceptedExpressionSources().empty());
	ASSERT_TRUE(Testing::SetSurfaceCall(*Wrapper, Leaf));
	ASSERT_TRUE(First->CompileEdits());
	EXPECT_TRUE(First->GetGameThreadShaderMap());
	const auto Current = First->GetMaterialContentRevision();
	const auto CurrentProgram = First->GetGameThreadShaderMap();
	// The supported function mutation invalidates every loaded caller before publication.
	Port.Default.Surface.Get(EMaterialProperty::MP_Roughness).Literal.X = 0.37f;
	ASSERT_TRUE(Testing::SetSurfacePassThrough(*Leaf, Port));
	EXPECT_GT(First->GetMaterialContentRevision(), Current);

	EXPECT_FALSE(First->GetGameThreadShaderMap());
	EXPECT_TRUE(First->GetMaterialCompileStatus().HasUnsubmittedEdits());
	ASSERT_TRUE(First->CompileEdits());
	EXPECT_NE(First->GetGameThreadShaderMap()->ShaderMapId, CurrentProgram->ShaderMapId);
	MarkAsGarbage(Dynamic);
	MarkAsGarbage(Child);
	MarkAsGarbage(Second);
	MarkAsGarbage(First);
	MarkAsGarbage(Wrapper);
	MarkAsGarbage(Leaf);
	CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialFunctionTests, RenameRefreshesNestedCallersAndDeletionHonorsReferences)
{
	using namespace Durin;
	FScopedOfflinePreparation Offline;
	const auto Root = Testing::CreateTestFixtureDirectory("FunctionMutationAssets");
	const std::array Mounts{FMountPoint{.VirtualRoot = "/FunctionMutationTests/", .Owner = EMountOwner::Test,
		.Root = Root, .bAutoScan = true, .bContentWritable = true}};
	Testing::FScopedMountRegistryFixture Registry(Mounts);
	ASSERT_TRUE(Registry.IsValid()) << Registry.GetError();
	ASSERT_TRUE(RefreshAssetRegistry());
	FPackagePath WrapperPath, LeafPath, MovedPath;
	ASSERT_TRUE(FPackagePath::TryCreate("/FunctionMutationTests/Wrapper", WrapperPath));
	ASSERT_TRUE(FPackagePath::TryCreate("/FunctionMutationTests/Leaf", LeafPath));
	ASSERT_TRUE(FPackagePath::TryCreate("/FunctionMutationTests/Moved", MovedPath));
	DMaterialFunction* Wrapper = nullptr;
	DMaterialFunction* Leaf = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(WrapperPath, Wrapper));
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(LeafPath, Leaf));
	const auto SurfaceInput = Wrapper->GetFunctionSignature().Inputs.front();
	ASSERT_TRUE(Testing::SetSurfaceCall(*Wrapper, Leaf));
	ASSERT_TRUE(SavePackage(Leaf->GetPackage()));
	ASSERT_TRUE(SavePackage(Wrapper->GetPackage()));
	{
		const std::array<DObject*, 1> Selected{Leaf};
		FAssetDeleteModel Deletion(Selected);
		while (Deletion.GetState() != FAssetDeleteModel::EState::Finished) Deletion.Tick(0.f);
		EXPECT_FALSE(Deletion.CanDelete());
		const auto& Pending = *Deletion.GetPendingDeletedAssets().front();
		EXPECT_TRUE(Pending.RemainingDiskReferences || Pending.RemainingMemoryReferences || Pending.IsReferencedByNativeOwner());
	}
	auto* Material = NewObject<DMaterial>();
	TStrongObjectPtr<DMaterial> MaterialRoot(Material);
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	const auto Output = Wrapper->GetFunctionSignature().Outputs[0];
	const FGuid CallId{64, 1, 1, 1};
	ASSERT_TRUE(PublishRootFunction(*Material, *Wrapper, CallId));
	ASSERT_TRUE(Material->CompileEdits());
	const auto Accepted = Material->GetGameThreadShaderMap();
	const auto Revision = Material->GetMaterialContentRevision();
	const auto OriginalLeafPath = Leaf->GetObjectPath();
	ASSERT_TRUE(Testing::RenamePackageLeafAssetForTesting(LeafPath, MovedPath));
	EXPECT_EQ(Wrapper->GetFunctionDependencies()[0].Get(), Leaf);
	EXPECT_GT(Material->GetMaterialContentRevision(), Revision);
	EXPECT_TRUE(Material->GetMaterialCompileStatus().HasUnsubmittedEdits());
	EXPECT_FALSE(Material->GetGameThreadShaderMap());
	ASSERT_TRUE(Material->CompileEdits());
	EXPECT_EQ(Material->GetGameThreadShaderMap()->MaterialIdentity, Accepted->MaterialIdentity);
	EXPECT_TRUE(std::ranges::any_of(Material->GetAcceptedExpressionSources(), [&](const auto& Source) {
		return Source.FunctionAssetPath == Leaf->GetObjectPath();
	}));
	EXPECT_FALSE(std::ranges::any_of(Material->GetAcceptedExpressionSources(), [&](const auto& Source) {
		return Source.FunctionAssetPath == OriginalLeafPath;
	}));
	ASSERT_TRUE(Testing::SetSurfacePassThrough(*Wrapper, SurfaceInput));
	ASSERT_TRUE(SavePackage(Wrapper->GetPackage()));
	ASSERT_TRUE(Material->CompileEdits());
	// Drain detached expression copies from earlier edits before asserting that
	// no live owner still references the function selected for deletion.
	CollectGarbage(Durin::EObjectFlags::Standalone);
	const std::array Removed{LeafPath, MovedPath};
	std::vector<FAssetData> Selected;
	for (const auto& Path : Removed)
	{
		const auto Entry = FindPackageExact(Path);
		ASSERT_TRUE(Entry);
		Selected.insert(Selected.end(), Entry->TopLevelAssets.begin(), Entry->TopLevelAssets.end());
	}
	EXPECT_EQ(ObjectTools::DeleteAssets(Selected, false), 2);
	EXPECT_TRUE(Material->GetGameThreadShaderMap());
	MaterialRoot.Reset();
	MarkAsGarbage(Material);
	CollectGarbage(Durin::EObjectFlags::Standalone);
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(WrapperPath));
	CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialFunctionTests, ExpandedBoundsApplyAfterPruningWithoutRaisingAuthoredBounds)
{
	using namespace Durin;
	auto* Function = NewObject<DMaterialFunction>();
	std::vector<DMaterialExpression*> Body;
	for (uint32 Index = 0; Index < 100; ++Index)
	{
		auto* Value = NewObject<DMaterialExpressionScalarConstant>();
		Value->Id = FGuid::NewGuid(); Value->Value = static_cast<float>(Index); Body.push_back(Value);
	}
	std::vector<FMaterialExpressionInput> Layer;
	for (auto* Expression : Body) Layer.push_back({Expression});
	while (Layer.size() > 1)
	{
		std::vector<FMaterialExpressionInput> Next;
		for (size_t Index = 0; Index < Layer.size(); Index += 2)
		{
			if (Index + 1 == Layer.size()) { Next.push_back(Layer[Index]); continue; }
			auto* Sum = NewObject<DMaterialExpressionAdd>();
			Sum->Id = FGuid::NewGuid(); Sum->A = Layer[Index]; Sum->B = Layer[Index + 1];
			Next.push_back({Sum}); Body.push_back(Sum);
		}
		Layer = std::move(Next);
	}
	const auto FunctionResult = Layer.front();
	auto* Terminal = NewObject<DMaterialExpressionFunctionOutput>();
	Terminal->Id = FGuid::NewGuid();
	Terminal->Port = FunctionPort(1, EMaterialProgramValueType::Float, "Result");
	Terminal->Source = FunctionResult; Body.push_back(Terminal);
	const auto SetResult = Function->SetFunctionExpressions(Body);
	ASSERT_TRUE(SetResult) << (SetResult.Diagnostics.empty() ? ""
		: SetResult.Diagnostics.front().Message);
	std::vector<DMaterialExpression*> Expressions;
	const auto AddCall = [&] -> DMaterialExpressionFunctionCall* {
		auto* Call = NewObject<DMaterialExpressionFunctionCall>();
		Call->Id = FGuid::NewGuid();
		EXPECT_TRUE(Call->SetMaterialFunction(Function));
		Expressions.push_back(Call); return Call;
	};
	for (uint32 Index = 0; Index < 21; ++Index) AddCall();
	FMaterialRootInputs Outputs;
	Outputs.Get(EMaterialProperty::MP_Metallic) = {Expressions.front(), 0, Terminal->Port.Id};
	FScopedOfflinePreparation Offline;
	TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	ASSERT_TRUE(Material->SetMaterialExpressions(Expressions, Outputs));
	ASSERT_TRUE(Material->CompileEdits());
	for (auto* Expression : Expressions) MarkAsGarbage(Expression);
	Expressions.clear();
	FMaterialExpressionInput Aggregate;
	for (uint32 Index = 0; Index < 20; ++Index)
	{
		auto* Call = AddCall();
		const FMaterialExpressionInput CallResult{Call, 0, Terminal->Port.Id};
		if (!Aggregate.IsConnected()) { Aggregate = CallResult; continue; }
		auto* Sum = NewObject<DMaterialExpressionAdd>();
		Sum->Id = FGuid::NewGuid(); Sum->A = Aggregate; Sum->B = CallResult;
		Expressions.push_back(Sum); Aggregate = {Sum};
	}
	Outputs.Get(EMaterialProperty::MP_Metallic) = Aggregate;
	ASSERT_TRUE(Material->SetMaterialExpressions(Expressions, Outputs));
	ASSERT_TRUE(Material->CompileEdits());
	auto* ExcessCall = AddCall();
	auto* ExcessSum = NewObject<DMaterialExpressionAdd>();
	ExcessSum->Id = FGuid::NewGuid(); ExcessSum->A = Aggregate;
	ExcessSum->B = {ExcessCall, 0, Terminal->Port.Id};
	Expressions.push_back(ExcessSum); Outputs.Get(EMaterialProperty::MP_Metallic) = {ExcessSum};
	ASSERT_TRUE(Material->SetMaterialExpressions(Expressions, Outputs));
	EXPECT_FALSE(Material->CompileEdits());
	EXPECT_FALSE(Material->GetMaterialCompileDiagnostics().empty());
	for (auto* Expression : Expressions) MarkAsGarbage(Expression);
	Expressions.clear();
	for (uint32 Index = 0; Index <= MaterialProgramMaxNodeCount; ++Index)
	{
		auto* Value = NewObject<DMaterialExpressionScalarConstant>();
		Value->Id = FGuid::NewGuid(); Expressions.push_back(Value);
	}
	EXPECT_FALSE(Material->SetMaterialExpressions(Expressions, {}));
	for (auto* Expression : Expressions) MarkAsGarbage(Expression);
	for (auto* Expression : Body) MarkAsGarbage(Expression);
	MarkAsGarbage(Function); CollectGarbage(Durin::EObjectFlags::Standalone);
}
