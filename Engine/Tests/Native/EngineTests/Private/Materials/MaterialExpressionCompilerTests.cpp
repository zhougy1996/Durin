#include "../../../MaterialTestGraph.h"
#include "DObject/Package.h"
#include "DObject/ObjectLifecycle.h"
#include "Materials/MaterialAttributeDefinitionMap.h"
#include "Materials/MaterialExpression.h"
#include "Materials/MaterialExpressionArithmetic.h"
#include "Materials/MaterialExpressionVector.h"
#include "Materials/MaterialExpressionMaterialAttributes.h"
#include "Materials/MaterialExpressionScene.h"
#include "Materials/MaterialExpressionSwitch.h"
#include "Materials/MaterialExpressionSingleLayerWaterOutput.h"
#include "Materials/MaterialExpressionFunctionCall.h"
#include "Materials/MaterialExpressionFunctionIO.h"
#include "Materials/MaterialExpressionIO.h"
#include "Materials/MaterialExpressionConstant.h"
#include "Materials/MaterialExpressionScalarParameter.h"
#include "Materials/MaterialExpressionTextureCoordinates.h"
#include "Materials/MaterialExpressionTextureParameter.h"
#include "Materials/MaterialExpressionTextureSample.h"
#include "Materials/MaterialExpressionVector4Parameter.h"
#include "Materials/MaterialShaderMap.h"
#include "SurfaceFunctionTestSupport.h"
#include "Materials/MaterialExpressionEditing.h"
#include "Materials/MaterialFunction.h"
#include "Asset/OfflinePreparation.h"
#include <gtest/gtest.h>

namespace
{
	using namespace Durin;

	auto CompilePixel(FMaterialExpressionInput Source, EMaterialQualityLevel Quality = EMaterialQualityLevel::High,
		ERHIFeatureLevel Feature = ERHIFeatureLevel::SM5) -> std::shared_ptr<const FMaterialShaderMap>
	{
		FMaterialRootInputs Outputs;
		Outputs.Get(EMaterialProperty::MP_Roughness).Connection = Source;
		return Testing::SurfaceGraph(std::move(Outputs)).Compile(Quality, Feature);
	}
}

TEST(FMaterialAttributeAuthoringTests, AggregateWorldOffsetRetainsTheExactFloat3Contract)
{
	using namespace Durin;
	TStrongObjectPtr<DMaterialExpressionMakeMaterialAttributes> Base(NewObject<DMaterialExpressionMakeMaterialAttributes>());
	TStrongObjectPtr<DMaterialExpressionSetMaterialAttributes> Set(NewObject<DMaterialExpressionSetMaterialAttributes>());
	Base->Id = FGuid::NewGuid(); Set->Id = FGuid::NewGuid(); Set->Surface = {Base.Get()};
	Set->Attributes.emplace_back(EMaterialProperty::MP_WorldPositionOffset, FMaterialExpressionInput{});
	auto* Scalar = NewObject<DMaterialExpressionScalarConstant>();
	auto* Vector = NewObject<DMaterialExpressionVector3Constant>();
	Scalar->Id = FGuid::NewGuid();
	Vector->Id = FGuid::NewGuid();
	Vector->Value = {1.f, 2.f, 3.f};
	Set->Attributes[0].Input = {Scalar};
	FMaterialRootInputs Root;
	Root.Attributes = {Set.Get()}; Root.bUseMaterialAttributes = true;
	EXPECT_FALSE(Testing::SurfaceGraph(Root).Compile());
	Set->Attributes[0].Input = {Vector};
	EXPECT_TRUE(Testing::SurfaceGraph(Root).Compile());
}

TEST(FMaterialAttributeAuthoringTests, SetInheritsDisconnectedFieldsAndRejectsInvalidOverrides)
{
	using namespace Durin;
	auto* Base = NewObject<DMaterialExpressionMakeMaterialAttributes>();
	auto* Set = NewObject<DMaterialExpressionSetMaterialAttributes>();
	auto* Scalar = NewObject<DMaterialExpressionScalarConstant>();
	const std::array<DMaterialExpression*, 3> Expressions{Base, Set, Scalar};
	for (auto* Node : Expressions) Node->Id = FGuid::NewGuid();
	Base->Roughness = {Scalar};
	Set->Surface = {Base};
	Set->Attributes.emplace_back(EMaterialProperty::MP_Roughness, FMaterialExpressionInput{});
	Set->Attributes.emplace_back(EMaterialProperty::MP_BaseColor, FMaterialExpressionInput{Scalar});
	Testing::FMaterialTestGraph Graph;
	Graph.Outputs.bUseMaterialAttributes = true;
	Graph.Outputs.Attributes = {Set};
	const auto Build = [&] { return Testing::SurfaceGraph(Graph.Outputs).Compile(); };
	Set->Attributes.front().Input.OutputIndex = 1;
	EXPECT_FALSE(Build());
	Set->Attributes.front().Input.OutputIndex = 0;
	Set->Attributes.front().AttributeID = Set->Attributes.back().AttributeID;
	EXPECT_FALSE(Build());
	Set->Attributes.front().AttributeID = {};
	EXPECT_FALSE(Build());
}

TEST(FMaterialAttributeAuthoringTests, NestedFunctionSurfaceSurvivesOverridesOnAnotherBranch)
{
	using namespace Durin;
	auto* Leaf = NewObject<DMaterialFunction>();
	auto* Wrapper = NewObject<DMaterialFunction>();
	auto Port = Leaf->GetFunctionSignature().Inputs.front();
	constexpr auto Property = EMaterialProperty::MP_Roughness;
	Port.Default.Surface.Get(Property).Literal.X = .25f;
	ASSERT_TRUE(Testing::SetSurfacePassThrough(*Leaf, Port));
	ASSERT_TRUE(Testing::SetSurfaceCall(*Wrapper, Leaf));

	auto* Call = NewObject<DMaterialExpressionFunctionCall>();
	auto* Original = NewObject<DMaterialExpressionGetMaterialAttributes>();
	auto* Set = NewObject<DMaterialExpressionSetMaterialAttributes>();
	auto* Changed = NewObject<DMaterialExpressionGetMaterialAttributes>();
	Testing::FMaterialTestGraph Graph;
	auto* Scalar = Graph.Parameter("Override");
	const std::array<DMaterialExpression*, 4> Expressions{Call, Original, Set, Changed};
	for (auto* Node : Expressions) Node->Id = FGuid::NewGuid();
	ASSERT_TRUE(Call->SetMaterialFunction(Wrapper));
	Original->Surface = Set->Surface = {Call};
	Changed->Surface = {Set};
	Original->AttributeIDs = Changed->AttributeIDs = {FMaterialAttributeDefinitionMap::GetID(Property)};
	Set->Attributes.emplace_back(Property, FMaterialExpressionInput{Scalar});
	const std::array Roots{FMaterialExpressionInput{Changed, int32(Property)}, FMaterialExpressionInput{Original, int32(Property)}};
	const auto HasOverride = [](FMaterialExpressionInput Root) {
		FMaterialRootInputs Outputs;
		Outputs.Get(EMaterialProperty::MP_Roughness).Connection = Root;
		const auto Map = Testing::SurfaceGraph(Outputs).Compile();
		EXPECT_TRUE(Map);
		return Map && Map->FindParameterInput(EMaterialParameterType::Scalar, {.Name = "Override"}).has_value();
	};
	EXPECT_TRUE(HasOverride(Roots[0]));
	EXPECT_FALSE(HasOverride(Roots[1]));
	Set->Attributes.front().Input = {};
	EXPECT_FALSE(HasOverride(Roots[0]));
}

TEST(FMaterialExpressionSemanticTests, ScalarPinsAcceptVectorsButNormalInputsRequireFloat3)
{
	using namespace Durin;
	auto* Vector = NewObject<DMaterialExpressionVector4Constant>();
	auto* Splat = NewObject<DMaterialExpressionSplat3>();
	auto* Blend = NewObject<DMaterialExpressionBlendNormalsRNM>();
	const std::array<DMaterialExpression*, 3> Expressions{Vector, Splat, Blend};
	for (auto* Node : Expressions) Node->Id = FGuid::NewGuid();
	Vector->Value = {2, 3, 5, 7};
	Splat->Input.Connection = {Vector};
	Blend->Base.Connection = {Splat};
	const FMaterialExpressionInput SourcePin{Blend};
	ASSERT_TRUE(CompilePixel(SourcePin));
	Splat->Input.Constant = {1, 2};
	EXPECT_FALSE(CompilePixel(SourcePin));
	Splat->Input.Constant = {0};
	Blend->Base.Connection = {Vector};
	EXPECT_FALSE(CompilePixel(SourcePin));
	Blend->Base = {};
	Blend->Base.SetConstant({0, 0, 1});
	Blend->Detail.SetConstant({0, 0, 1});
	EXPECT_TRUE(CompilePixel(SourcePin));
}

TEST(FMaterialExpressionSemanticTests, FunctionPortsAcceptNumericValuesAndRespectEvaluationStage)
{
	using namespace Durin;
	const FMaterialFunctionValueConstraint PixelNormal{
		.Mode = EMaterialFunctionValueConstraintMode::Exact,
		.Stages = EMaterialEvaluationStage::Pixel,
		.Kind = EMaterialSpatialKind::Normal,
		.Space = EMaterialCoordinateSpace::Tangent};
	EXPECT_FALSE(MatchesMaterialFunctionValueConstraint(
		{EMaterialProgramValueType::Float3, EMaterialEvaluationStage::Vertex}, PixelNormal));

	TStrongObjectPtr<DMaterialFunction> Function(NewObject<DMaterialFunction>());
	auto* Input = NewObject<DMaterialExpressionFunctionInput>(Function.Get(), NAME_None);
	auto* Output = NewObject<DMaterialExpressionFunctionOutput>(Function.Get(), NAME_None);
	Input->Id = FGuid::NewGuid(); Output->Id = FGuid::NewGuid();
	Input->Port = {.Id = FGuid::NewGuid(), .Type = EMaterialProgramValueType::Float3,
		.Name = "Normal", .Constraint = PixelNormal};
	Output->Port = {.Id = FGuid::NewGuid(), .Type = EMaterialProgramValueType::Float3,
		.Name = "Normal", .Constraint = PixelNormal};
	Output->Source = {Input};
	const std::array<DMaterialExpression*, 2> FunctionNodes{Input, Output};
	ASSERT_TRUE(Function->SetFunctionExpressions(FunctionNodes));

	TStrongObjectPtr<DMaterialExpressionVector3Constant> Generic(NewObject<DMaterialExpressionVector3Constant>());
	TStrongObjectPtr<DMaterialExpressionFunctionCall> Call(NewObject<DMaterialExpressionFunctionCall>());
	Generic->Id = FGuid::NewGuid(); Generic->Value = {0, 0, 1}; Call->Id = FGuid::NewGuid();
	ASSERT_TRUE(Call->SetMaterialFunction(Function.Get()));
	ASSERT_TRUE(Call->GetInput(0));
	*Call->GetInput(0) = {Generic.Get()};
	ASSERT_TRUE(CompilePixel({Call.Get(), 0, Output->Port.Id}));
}

TEST(FMaterialExpressionCompilerTests, InvalidEditRetiresTheProgramAndAValidEditRestoresIt)
{
	using namespace Durin;
	FScopedOfflinePreparation Offline;
	TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	TStrongObjectPtr<DMaterialExpressionVector4Parameter> Color(NewObject<DMaterialExpressionVector4Parameter>(Durin::GetTransientPackage(), "Color"));
	Color->Id = {1, 2, 3, 1}; Color->Metadata = {.Id = {4, 5, 6, 7}, .Name = "Color"}; Color->DefaultValue = {.2, .4, .6, 0};
	TStrongObjectPtr<DMaterialExpressionScalarConstant> Roughness(NewObject<DMaterialExpressionScalarConstant>(Durin::GetTransientPackage(), "Roughness"));
	Roughness->Id = {1, 2, 3, 2}; Roughness->Value = .75f;
	TStrongObjectPtr<DMaterialExpressionComponentMask> Mask(NewObject<DMaterialExpressionComponentMask>());
	Mask->Id = FGuid::NewGuid();
	Mask->Input = {Color.Get(), 5}; Mask->SetChannels({true, true, true, false});
	const std::array<DMaterialExpression*, 3> Expressions{Color.Get(), Roughness.Get(), Mask.Get()};
	FMaterialRootInputs Outputs;
	Outputs.Get(EMaterialProperty::MP_BaseColor) = {Mask.Get()}; Outputs.Get(EMaterialProperty::MP_Roughness) = {Roughness.Get()};
	ASSERT_TRUE(Material->SetMaterialExpressions(Expressions, Outputs));
	ASSERT_TRUE(Testing::CompileForRendering(*Material));
	auto* Owned = Cast<DMaterialExpressionScalarConstant>(FindMaterialExpression(
		Material->GetExpressionCollection().Expressions, Roughness->Id));
	ASSERT_TRUE(Owned);
	Owned->Value = std::numeric_limits<float>::infinity();
	FMaterialExpressionEditing::Publish(*Material);
	EXPECT_FALSE(Testing::CompileForRendering(*Material));
	Owned->Value = .125f;
	FMaterialExpressionEditing::Publish(*Material);
	EXPECT_TRUE(Testing::CompileForRendering(*Material));
}

TEST(FMaterialExpressionCompilerTests, SurfaceBuildFollowsActiveRoots)
{
	using namespace Durin;
	TStrongObjectPtr<DMaterialExpressionScalarConstant> Constant(NewObject<DMaterialExpressionScalarConstant>());
	Constant->Id = {1, 2, 3, 4}; Constant->Value = std::numeric_limits<float>::infinity();
	FMaterialRootInputs Outputs;
	EXPECT_TRUE(Testing::SurfaceGraph(Outputs).Compile());
	Outputs.Get(EMaterialProperty::MP_Roughness) = {Constant.Get()};
	EXPECT_FALSE(Testing::SurfaceGraph(Outputs).Compile());
	Outputs.bUseMaterialAttributes = true;
	EXPECT_TRUE(Testing::SurfaceGraph(Outputs).Compile());
	Outputs.bUseMaterialAttributes = false;
	Outputs.Get(EMaterialProperty::MP_Roughness).Connection = {};
	Outputs.Get(EMaterialProperty::MP_Roughness).SetConstant({std::numeric_limits<float>::quiet_NaN()});
	EXPECT_FALSE(Testing::SurfaceGraph(Outputs).Compile());
}

TEST(FMaterialExpressionCompilerTests, FunctionCustomOutputsAreNeitherMaterialRootsNorValues)
{
	using namespace Durin;
	FScopedOfflinePreparation Offline;
	TStrongObjectPtr<DMaterialFunction> Function(NewObject<DMaterialFunction>());
	auto* Scalar = NewObject<DMaterialExpressionScalarConstant>();
	auto* Water = NewObject<DMaterialExpressionSingleLayerWaterOutput>();
	auto* Output = NewObject<DMaterialExpressionFunctionOutput>();
	Scalar->Id = FGuid::NewGuid();
	Water->Id = FGuid::NewGuid();
	Water->PhaseG = {Scalar};
	Output->Id = FGuid::NewGuid();
	Output->Port = {.Id = FGuid::NewGuid(), .Type = EMaterialProgramValueType::Float, .Name = "Value"};
	Output->Source = {Scalar};
	const std::array<DMaterialExpression*, 3> Body{Scalar, Water, Output};
	ASSERT_TRUE(Function->SetFunctionExpressions(Body));

	TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	auto* Call = NewObject<DMaterialExpressionFunctionCall>();
	Call->Id = FGuid::NewGuid();
	ASSERT_TRUE(Call->SetMaterialFunction(Function.Get()));
	FMaterialRootInputs Roots;
	Roots.Get(EMaterialProperty::MP_Roughness) = {Call};
	ASSERT_TRUE(Material->SetMaterialExpressions(std::array<DMaterialExpression*, 1>{Call}, Roots));
	ASSERT_TRUE(Testing::CompileForRendering(*Material));

	Output->Source = {Water};
	ASSERT_TRUE(Function->SetFunctionExpressions(Body));
	EXPECT_FALSE(CompilePixel({Call}));
}

TEST(FMaterialExpressionCompilerTests, BuildFunctionInvocationsBindGuidPortsAndRetainIndependentDefaults)
{
	using namespace Durin;
	FScopedOfflinePreparation Offline;
	TStrongObjectPtr<DMaterialFunction> Function(NewObject<DMaterialFunction>());
	auto* Input = NewObject<DMaterialExpressionFunctionInput>();
	auto* Add = NewObject<DMaterialExpressionAdd>();
	auto* OutputA = NewObject<DMaterialExpressionFunctionOutput>();
	auto* OutputB = NewObject<DMaterialExpressionFunctionOutput>();
	Input->Id = {1, 0, 0, 1};
	Input->Port = {.Id = {2, 0, 0, 1}, .Type = EMaterialProgramValueType::Float, .Name = "Value",
		.Default = {.Kind = EMaterialFunctionDefaultKind::Numeric, .Numeric = {.75f}}};
	Add->Id = {1, 0, 0, 2}; Add->A = {Input}; Add->ConstB = .125f;
	OutputA->Id = {1, 0, 0, 3}; OutputA->Source = {Input};
	OutputA->Port = {.Id = {2, 0, 0, 2}, .Type = EMaterialProgramValueType::Float, .Name = "A"};
	OutputB->Id = {1, 0, 0, 4}; OutputB->Source = {Add};
	OutputB->Port = {.Id = {2, 0, 0, 3}, .Type = EMaterialProgramValueType::Float, .Name = "B"};
	const std::array<DMaterialExpression*, 4> Body{Input, Add, OutputA, OutputB};
	ASSERT_TRUE(Function->SetFunctionExpressions(Body));
	TStrongObjectPtr<DMaterialExpressionScalarConstant> Constant(NewObject<DMaterialExpressionScalarConstant>(Durin::GetTransientPackage(), "Constant"));
	TStrongObjectPtr<DMaterialExpressionFunctionCall> CallA(NewObject<DMaterialExpressionFunctionCall>());
	TStrongObjectPtr<DMaterialExpressionFunctionCall> CallB(NewObject<DMaterialExpressionFunctionCall>());
	Constant->Id = {3, 0, 0, 1}; Constant->Value = .5f;
	CallA->Id = {3, 0, 0, 2};
	CallB->Id = {3, 0, 0, 3};
	ASSERT_TRUE(CallA->SetMaterialFunction(Function.Get()));
	ASSERT_TRUE(CallB->SetMaterialFunction(Function.Get()));
	ASSERT_TRUE(CallA->GetInput(0));
	*CallA->GetInput(0) = {Constant.Get()};
	const std::array Roots{FMaterialExpressionInput{CallA.Get(), 0, OutputA->Port.Id},
		FMaterialExpressionInput{CallA.Get(), 0, OutputB->Port.Id}, FMaterialExpressionInput{CallB.Get(), 0, OutputA->Port.Id}};
	auto* Both = NewObject<DMaterialExpressionMakeVector3>();
	Both->Id = FGuid::NewGuid();
	Both->X = Roots[0];
	Both->Y = Roots[1];
	Both->Z = Roots[2];
	EXPECT_TRUE(CompilePixel({Both}));
	// Moving terminals does not change the public signature.
	const auto Signature = Function->GetFunctionSignature();
	ASSERT_TRUE(Function->SetFunctionExpressions(std::array<DMaterialExpression*, 4>{OutputA, Input, OutputB, Add}));
	EXPECT_EQ(Function->GetFunctionSignature(), Signature);
	EXPECT_TRUE(CompilePixel({Both}));
	*CallA->GetInput(0) = Roots[2];
	EXPECT_TRUE(CompilePixel({Both}));
	CallA->FunctionOutputs[1].ExpectedType = EMaterialProgramValueType::Float3;
	EXPECT_TRUE(CompilePixel(Roots[0]));
	EXPECT_FALSE(CompilePixel(Roots[1]));
	CallA->FunctionOutputs[1].ExpectedType = EMaterialProgramValueType::Float;
	*CallA->GetInput(0) = {};
	EXPECT_TRUE(CompilePixel(Roots[0]));
	Input->Port.Default = {};
	Add->A = {};
	ASSERT_TRUE(Function->SetFunctionExpressions(Body));
	EXPECT_TRUE(CompilePixel(Roots[1]));
	EXPECT_FALSE(CompilePixel(Roots[0]));
}

TEST(FMaterialExpressionCompilerTests, ExpansionRejectsAnOversizedFunctionPath)
{
	using namespace Durin;
	DObject* Outer = GetTransientPackage();
	const FName Segment(std::string(1000, 'x'));
	for (uint32 Index = 0; Index <= MaterialProgramMaxStringBytes / 1000; ++Index)
		Outer = NewObject<DMaterialExpressionScalarConstant>(Outer, Segment);
	TStrongObjectPtr<DMaterialFunction> Function(NewObject<DMaterialFunction>(Outer, "LongPath"));
	ASSERT_GT(Function->GetObjectPath().size(), MaterialProgramMaxStringBytes);
	auto* Call = NewObject<DMaterialExpressionFunctionCall>();
	Call->Id = FGuid::NewGuid();
	ASSERT_TRUE(Call->SetMaterialFunction(Function.Get()));
	EXPECT_FALSE(CompilePixel({Call}));
}

TEST(FMaterialExpressionCompilerTests, NestedTextureCallsRequireBindingsAndRejectRecursion)
{
	using namespace Durin;
	FScopedOfflinePreparation Offline;
	TStrongObjectPtr<DMaterialFunction> Inner(NewObject<DMaterialFunction>());
	TStrongObjectPtr<DMaterialFunction> Outer(NewObject<DMaterialFunction>());
	auto* Input = NewObject<DMaterialExpressionFunctionInput>();
	auto* Output = NewObject<DMaterialExpressionFunctionOutput>();
	Input->Id = {1, 0, 0, 1};
	Input->Port = {.Id = {2, 0, 0, 1}, .Type = EMaterialProgramValueType::Texture2D, .Name = "Texture"};
	Output->Id = {1, 0, 0, 2}; Output->Source = {Input};
	Output->Port = {.Id = {2, 0, 0, 2}, .Type = EMaterialProgramValueType::Texture2D, .Name = "Texture"};
	ASSERT_TRUE(Inner->SetFunctionExpressions(std::array<DMaterialExpression*, 2>{Input, Output}));
	auto* Nested = NewObject<DMaterialExpressionFunctionCall>();
	auto* OuterOutput = NewObject<DMaterialExpressionFunctionOutput>();
	Nested->Id = {3, 0, 0, 1};
	ASSERT_TRUE(Nested->SetMaterialFunction(Inner.Get()));
	OuterOutput->Id = {3, 0, 0, 2};
	OuterOutput->Port = {.Id = {4, 0, 0, 1}, .Type = EMaterialProgramValueType::Texture2D, .Name = "Texture"};
	OuterOutput->Source = {Nested, 0, Output->Port.Id};
	const std::array<DMaterialExpression*, 2> OuterBody{Nested, OuterOutput};
	ASSERT_TRUE(Outer->SetFunctionExpressions(OuterBody));
	TStrongObjectPtr<DMaterialExpressionFunctionCall> Call(NewObject<DMaterialExpressionFunctionCall>());
	TStrongObjectPtr<DMaterialExpressionTextureSample2D> Sample(NewObject<DMaterialExpressionTextureSample2D>(Durin::GetTransientPackage(), "Sample"));
	Call->Id = {5, 0, 0, 1};
	ASSERT_TRUE(Call->SetMaterialFunction(Outer.Get()));
	Sample->Id = {5, 0, 0, 2}; Sample->Texture = {Call.Get(), 0, OuterOutput->Port.Id};
	const FMaterialExpressionInput SourcePin{Sample.Get()};
	EXPECT_FALSE(CompilePixel(SourcePin));
	ASSERT_TRUE(Nested->SetMaterialFunction(Outer.Get()));
	OuterOutput->Source = {Nested, 0, OuterOutput->Port.Id};
	EXPECT_FALSE(Outer->SetFunctionExpressions(OuterBody));
	// Bypass admission to exercise the compiler's independent recursion guard.
	auto* Stored = Cast<DMaterialExpressionFunctionCall>(Outer->GetExpressionCollection().Expressions.front().Get());
	ASSERT_TRUE(Stored);
	Stored->Function = Outer.Get();
	Stored->FunctionOutputs = Nested->FunctionOutputs;
	auto* Terminal = Cast<DMaterialExpressionFunctionOutput>(Outer->GetExpressionCollection().Expressions.back().Get());
	ASSERT_TRUE(Terminal);
	Terminal->Source = {Stored, 0, OuterOutput->Port.Id};
	EXPECT_FALSE(CompilePixel(SourcePin));
}

TEST(FMaterialExpressionCompilerTests, NormalRGBSamplingInFunctionsFollowsResourceUsage)
{
	using namespace Durin;
	FScopedOfflinePreparation Offline;
	using Type = EMaterialProgramValueType;
	TStrongObjectPtr<DMaterialFunction> Function(NewObject<DMaterialFunction>());
	auto* Input = NewObject<DMaterialExpressionFunctionInput>();
	auto* Sample = NewObject<DMaterialExpressionTextureSample2D>();
	auto* Output = NewObject<DMaterialExpressionFunctionOutput>();
	Input->Id = FGuid::NewGuid();
	Input->Port = {.Id = FGuid::NewGuid(), .Type = Type::Texture2D, .Name = "Texture"};
	Sample->Id = FGuid::NewGuid(); Sample->Texture = {Input};
	Sample->ReadMode = EMaterialTextureReadMode::Level;
	Output->Id = FGuid::NewGuid(); Output->Source = {Sample, 1};
	Output->Port = {.Id = FGuid::NewGuid(), .Type = Type::Float3, .Name = "Normal"};
	Output->Port.Constraint = {
		.Mode = EMaterialFunctionValueConstraintMode::Exact,
		.Stages = EMaterialEvaluationStage::Pixel,
		.Kind = EMaterialSpatialKind::Normal,
		.Space = EMaterialCoordinateSpace::Tangent};
	ASSERT_TRUE(Function->SetFunctionExpressions(std::array<DMaterialExpression*, 3>{Input, Sample, Output}));
	TStrongObjectPtr<DMaterialExpressionTextureParameter> Texture(NewObject<DMaterialExpressionTextureParameter>());
	Texture->Id = FGuid::NewGuid(); Texture->Metadata = {.Id = FGuid::NewGuid(), .Name = "NormalTexture"};
	TStrongObjectPtr<DMaterialExpressionFunctionCall> Call(NewObject<DMaterialExpressionFunctionCall>());
	Call->Id = FGuid::NewGuid();
	ASSERT_TRUE(Call->SetMaterialFunction(Function.Get()));
	ASSERT_TRUE(Call->GetInput(0));
	*Call->GetInput(0) = {Texture.Get()};
	const FMaterialExpressionInput SourcePin{Call.Get(), 0, Output->Port.Id};
	FMaterialRootInputs Vertex;
	Vertex.Get(EMaterialProperty::MP_WorldPositionOffset).Connection = SourcePin;
	ASSERT_TRUE(Testing::SurfaceGraph(Vertex).Compile());
	Texture->TextureUsage = ETextureUsage::Normal;
	EXPECT_TRUE(CompilePixel(SourcePin));
	EXPECT_FALSE(Testing::SurfaceGraph(Vertex).Compile());
	*Call->GetInput(0) = {};
	EXPECT_FALSE(CompilePixel(SourcePin));
}

TEST(FMaterialExpressionCompilerTests, BuildFunctionDefaultsPreserveAliasUVAndSurfaceSemantics)
{
	using namespace Durin;
	FScopedOfflinePreparation Offline;
	TStrongObjectPtr<DMaterialFunction> Function(NewObject<DMaterialFunction>());
	auto* Scalar = NewObject<DMaterialExpressionFunctionInput>();
	Scalar->Id = FGuid::NewGuid();
	Scalar->Port = {.Id = FGuid::NewGuid(), .Type = EMaterialProgramValueType::Float, .Name = "Scalar",
		.Default = {.Kind = EMaterialFunctionDefaultKind::Numeric, .Numeric = {.625f}}};
	std::vector<DMaterialExpression*> Body{Scalar};
	const auto Expose = [&](FMaterialFunctionPort Port) {
		auto* Input = NewObject<DMaterialExpressionFunctionInput>();
		Input->Id = FGuid::NewGuid();
		Input->Port = Port;
		auto* Output = NewObject<DMaterialExpressionFunctionOutput>();
		Output->Id = FGuid::NewGuid();
		Output->Source = {Input};
		Output->Port = {.Id = FGuid::NewGuid(), .Type = Port.Type, .Name = Port.Name};
		Body.push_back(Input);
		Body.push_back(Output);
		return Output->Port.Id;
	};
	const auto AliasId = FGuid::NewGuid();
	const auto Alias = Expose({.Id = AliasId, .Type = EMaterialProgramValueType::Float, .Name = "Alias",
		.Default = {.Kind = EMaterialFunctionDefaultKind::Input, .InputId = Scalar->Port.Id}});
	const auto Coordinates = Expose({.Id = FGuid::NewGuid(), .Type = EMaterialProgramValueType::Float2, .Name = "UV",
		.Default = {.Kind = EMaterialFunctionDefaultKind::UV0}});
	FMaterialFunctionPort Attributes{.Id = FGuid::NewGuid(), .Type = EMaterialProgramValueType::MaterialAttributes,
		.Name = "Surface", .Default = {.Kind = EMaterialFunctionDefaultKind::MaterialAttributes}};
	GetMaterialSurfaceOutputDefault(Attributes.Default.Surface, EMaterialProperty::MP_BaseColor) = {.2f, .3f, .4f};
	const auto SurfaceId = Expose(Attributes);
	ASSERT_TRUE(Function->SetFunctionExpressions(Body));
	TStrongObjectPtr<DMaterialExpressionFunctionCall> Call(NewObject<DMaterialExpressionFunctionCall>());
	Call->Id = FGuid::NewGuid();
	ASSERT_TRUE(Call->SetMaterialFunction(Function.Get()));
	const std::array<FMaterialExpressionInput, 2> Roots{{
		{Call.Get(), 0, Alias}, {Call.Get(), 0, Coordinates}}};
	EXPECT_TRUE(CompilePixel(Roots[0]));
	EXPECT_TRUE(CompilePixel(Roots[1]));
	Scalar->Port.Default = {.Kind = EMaterialFunctionDefaultKind::Input, .InputId = AliasId};
	const auto Cyclic = Function->SetFunctionExpressions(Body);
	EXPECT_FALSE(Cyclic);
	ASSERT_FALSE(Cyclic.Diagnostics.empty());
}

TEST(FMaterialExpressionCompilerTests, InputDefaultsFollowCallerValuesAndCheckTheReceivingStage)
{
	using namespace Durin;
	FScopedOfflinePreparation Offline;
	TStrongObjectPtr<DMaterialFunction> Function(NewObject<DMaterialFunction>());
	auto* Source = NewObject<DMaterialExpressionFunctionInput>();
	Source->Id = FGuid::NewGuid();
	Source->Port = {.Id = FGuid::NewGuid(), .Type = EMaterialProgramValueType::Float2, .Name = "Source",
		.Default = {.Kind = EMaterialFunctionDefaultKind::UV0}};
	auto* Alias = NewObject<DMaterialExpressionFunctionInput>();
	Alias->Id = FGuid::NewGuid();
	Alias->Port = {.Id = FGuid::NewGuid(), .Type = Source->Port.Type, .Name = "Alias",
		.Default = {.Kind = EMaterialFunctionDefaultKind::Input, .InputId = Source->Port.Id}};
	Alias->Port.Constraint.Stages = EMaterialEvaluationStage::Vertex;
	auto* Output = NewObject<DMaterialExpressionFunctionOutput>();
	Output->Id = FGuid::NewGuid();
	Output->Port = {.Id = FGuid::NewGuid(), .Type = Source->Port.Type, .Name = "Result"};
	Output->Source = {Alias};
	auto* DirectOutput = NewObject<DMaterialExpressionFunctionOutput>();
	DirectOutput->Id = FGuid::NewGuid();
	DirectOutput->Port = {.Id = FGuid::NewGuid(), .Type = Source->Port.Type, .Name = "Direct"};
	DirectOutput->Source = {Source};
	const std::array<DMaterialExpression*, 4> Body{Alias, Source, Output, DirectOutput};
	ASSERT_TRUE(Function->SetFunctionExpressions(Body));
	auto* Call = NewObject<DMaterialExpressionFunctionCall>();
	Call->Id = FGuid::NewGuid();
	ASSERT_TRUE(Call->SetMaterialFunction(Function.Get()));
	auto* Screen = NewObject<DMaterialExpressionScreenPosition>();
	Screen->Id = FGuid::NewGuid();
	const std::array Roots{FMaterialExpressionInput{Call, 0, Output->Port.Id}, FMaterialExpressionInput{Call, 0, DirectOutput->Port.Id}};
	EXPECT_TRUE(CompilePixel(Roots[0]));
	EXPECT_TRUE(CompilePixel(Roots[1]));
	const auto Binding = Call->FindInputBindingIndex(Source->Port.Id);
	ASSERT_GE(Binding, 0);
	Call->FunctionInputs[Binding].Input = {Screen};
	EXPECT_FALSE(CompilePixel(Roots[0]));

	// An existing preview and a direct call must reject the same newly published cycle.
	TStrongObjectPtr<DMaterial> Preview(NewObject<DMaterial>());
	Preview->SetFlags(EObjectFlags::Transient);
	ASSERT_TRUE(Preview->SetFunctionPreview(*Function, Output->Port.Id));
	auto* Owned = Cast<DMaterialExpressionFunctionInput>(FindMaterialExpression(Function->GetExpressionCollection().Expressions, Source->Id));
	ASSERT_TRUE(Owned);
	Owned->Port.Default = {.Kind = EMaterialFunctionDefaultKind::Input, .InputId = Alias->Port.Id};
	FMaterialExpressionEditing::Publish(*Function);
	EXPECT_FALSE(Testing::CompileForRendering(*Preview));
	EXPECT_FALSE(CompilePixel(Roots[0]));
}

TEST(FMaterialExpressionCompilerTests, SamplingThroughAResourceOutputRejectsCyclesInCoordinates)
{
	using namespace Durin;
	TStrongObjectPtr<DMaterialExpressionTextureSampleParameter2D> Sample(NewObject<DMaterialExpressionTextureSampleParameter2D>());
	Sample->Id = FGuid::NewGuid();
	Sample->Metadata = {.Id = FGuid::NewGuid(), .Name = "SharedSample"};
	Sample->TextureUsage = ETextureUsage::Normal;
	auto* Resample = NewObject<DMaterialExpressionTextureSample2D>();
	Resample->Id = FGuid::NewGuid();
	Resample->Texture = {Sample.Get(), int32(EMaterialSampleOutput::Texture)};
	auto* UV = NewObject<DMaterialExpressionTextureCoordinates>();
	UV->Id = FGuid::NewGuid();
	Sample->UV = {UV};
	ASSERT_TRUE(CompilePixel({Resample, 1}));

	Sample->UV = {Sample.Get(), 1};
	EXPECT_FALSE(CompilePixel({Resample, 1}));
}

TEST(FMaterialExpressionCompilerTests, MultiOutputSampleRejectsNonTextureInput)
{
	using namespace Durin;
	TStrongObjectPtr<DMaterialExpressionScalarConstant> Scalar(NewObject<DMaterialExpressionScalarConstant>());
	TStrongObjectPtr<DMaterialExpressionTextureSample2D> Sample(NewObject<DMaterialExpressionTextureSample2D>());
	Scalar->Id = FGuid::NewGuid();
	Sample->Id = FGuid::NewGuid();
	Sample->Texture = {Scalar.Get()};
	EXPECT_FALSE(CompilePixel({Sample.Get(), 1}));
}

TEST(FMaterialExpressionCompilerTests, SampledSurfaceNormalExposesItsTextureParameter)
{
	using namespace Durin;
	TStrongObjectPtr<DMaterialExpressionTextureSampleParameter2D> Sample(NewObject<DMaterialExpressionTextureSampleParameter2D>());
	TStrongObjectPtr<DMaterialExpressionMakeMaterialAttributes> Surface(NewObject<DMaterialExpressionMakeMaterialAttributes>());
	TStrongObjectPtr<DMaterialExpressionGetMaterialAttributes> Get(NewObject<DMaterialExpressionGetMaterialAttributes>());
	Sample->Id = {1, 2, 3, 1}; Sample->Metadata.Id = {4, 5, 6, 7}; Sample->Metadata.Name = "Sample";
	Sample->TextureUsage = ETextureUsage::Normal;
	Surface->Id = {1, 2, 3, 2};
	Surface->Normal = {Sample.Get(), 1};
	Get->Id = {1, 2, 3, 3}; Get->Surface = {Surface.Get()};
	ASSERT_TRUE(CompilePixel({Get.Get()}));
	FMaterialRootInputs Outputs;
	Outputs.bUseMaterialAttributes = true;
	Outputs.Attributes = {Surface.Get()};
	const auto Compiled = Testing::SurfaceGraph(Outputs).Compile();
	ASSERT_TRUE(Compiled);
	EXPECT_TRUE(Compiled->FindParameterInput(EMaterialParameterType::Texture, {.Name = "Sample"}));
	Get->AttributeIDs = {FMaterialAttributeDefinitionMap::GetID(EMaterialProperty::MP_Normal)};
	EXPECT_FALSE(CompilePixel({Get.Get()}));
}

TEST(FMaterialExpressionCompilerTests, NumericDefaultsRemainConnectedAndBuildRejectsWidthErrors)
{
	using namespace Durin;
	TStrongObjectPtr<DMaterialExpressionVector3Constant> Source(NewObject<DMaterialExpressionVector3Constant>());
	TStrongObjectPtr<DMaterialExpressionLerp> Lerp(NewObject<DMaterialExpressionLerp>());
	Source->Id = {5, 6, 7, 8}; Source->Value = {1, 2, 3};
	Lerp->Id = {1, 2, 3, 4};

	Lerp->A = {Source.Get()};
	Lerp->ConstA = .1f;
	Lerp->ConstB = .4f;
	Lerp->ConstAlpha = .25f;
	const FMaterialExpressionInput SourcePin{Lerp.Get()};
	ASSERT_TRUE(CompilePixel(SourcePin));
	Lerp->A = {};
	EXPECT_TRUE(CompilePixel(SourcePin));
	Lerp->Alpha = {Source.Get()};
	EXPECT_TRUE(CompilePixel(SourcePin));
	Lerp->Alpha = {};
	Lerp->ConstAlpha = std::numeric_limits<float>::infinity();
	EXPECT_FALSE(CompilePixel(SourcePin));
	auto* Vector = NewObject<DMaterialExpressionVector4Constant>();
	Vector->Value = {1, 2, 3, 4};
	auto* Blue = NewObject<DMaterialExpressionComponentMask>();
	auto* Red = NewObject<DMaterialExpressionComponentMask>();
	auto* BR = NewObject<DMaterialExpressionAppendVector>();
	const std::array<DMaterialExpression*, 4> Reordered{Vector, Blue, Red, BR};
	for (auto* Node : Reordered) Node->Id = FGuid::NewGuid();
	Blue->Input = Red->Input = {Vector};
	Blue->SetChannels({false, false, true, false});
	BR->A = {Blue};
	BR->B = {Red};
	FMaterialRootInputs MaskRoot;
	MaskRoot.Get(EMaterialProperty::MP_Roughness) = {Blue};
	Blue->SetChannels({});
	EXPECT_FALSE(CompilePixel({BR}));
	Blue->Input = {Source.Get()};
	Blue->SetChannels({false, false, false, true});
	EXPECT_FALSE(Testing::SurfaceGraph(MaskRoot).Compile());
}

TEST(FMaterialExpressionCompilerTests, PowerBroadcastsItsExponentAndInvalidLogReportsItsSource)
{
	using namespace Durin;
	TStrongObjectPtr<DMaterialExpressionVector3Constant> Base(
		NewObject<DMaterialExpressionVector3Constant>());
	TStrongObjectPtr<DMaterialExpressionScalarConstant> Exponent(
		NewObject<DMaterialExpressionScalarConstant>());
	TStrongObjectPtr<DMaterialExpressionPow> Power(
		NewObject<DMaterialExpressionPow>());
	Base->Id = FGuid::NewGuid(); Base->Value = {2, 3, 4};
	Exponent->Id = FGuid::NewGuid(); Exponent->Value = 2;
	Power->Id = FGuid::NewGuid();
	Power->Base = {Base.Get()}; Power->Exponent = {Exponent.Get()};

	TStrongObjectPtr<DMaterialExpressionScalarConstant> Negative(
		NewObject<DMaterialExpressionScalarConstant>());
	TStrongObjectPtr<DMaterialExpressionLog> Log(
		NewObject<DMaterialExpressionLog>());
	Negative->Id = FGuid::NewGuid(); Negative->Value = -1;
	Log->Id = FGuid::NewGuid(); Log->Input = {Negative.Get()};
	FMaterialRootInputs Outputs;
	Outputs.Get(EMaterialProperty::MP_Roughness) = {Log.Get()};
	TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
	ASSERT_TRUE(Testing::SurfaceGraph(Outputs).ApplyTo(*Material));
	ASSERT_FALSE(Testing::CompileForRendering(*Material));
	EXPECT_TRUE(std::ranges::any_of(Material->GetMaterialResourceDiagnostics(ERHIFeatureLevel::SM5, EMaterialQualityLevel::High),
		[&](const auto& Error) { return Error.NodeId == Log->Id; }));
}

TEST(FMaterialExpressionCompilerTests, MissingFunctionIsEditableButCannotCompile)
{
	using namespace Durin;
	FScopedOfflinePreparation Offline;
	TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	TStrongObjectPtr<DMaterialFunction> Function(NewObject<DMaterialFunction>());
	TStrongObjectPtr<DMaterialExpressionMakeMaterialAttributes> Value(NewObject<DMaterialExpressionMakeMaterialAttributes>());
	Value->Id = FGuid::NewGuid();
	TStrongObjectPtr<DMaterialExpressionFunctionCall> Call(NewObject<DMaterialExpressionFunctionCall>());
	Call->Id = FGuid::NewGuid();
	ASSERT_TRUE(Call->SetMaterialFunction(Function.Get()));
	const auto OutputId = Function->GetFunctionSignature().Outputs.front().Id;
	auto* Link = Call->GetInput(0);
	ASSERT_TRUE(Link);
	*Link = {Value.Get()};
	Call->Function = nullptr; // Simulate a lost dependency with its original ports intact.
	const std::array<DMaterialExpression*, 2> Expressions{Value.Get(), Call.Get()};
	FMaterialRootInputs Outputs;
	Outputs.bUseMaterialAttributes = true;
	Outputs.Attributes = {Call.Get(), 0, OutputId};
	ASSERT_TRUE(Material->SetMaterialExpressions(Expressions, Outputs));
	EXPECT_FALSE(Testing::CompileForRendering(*Material));
}

TEST(FMaterialExpressionCompilerTests, NumericAdditionRejectsStaticBools)
{
	using namespace Durin;
	auto* Selector = NewObject<DMaterialExpressionStaticBool>();
	auto* Add = NewObject<DMaterialExpressionAdd>();
	Selector->Id = FGuid::NewGuid();
	Selector->DeclarationId = FGuid::NewGuid();
	Add->Id = FGuid::NewGuid();
	Add->A = {Selector};
	EXPECT_FALSE(CompilePixel({Add}));
}

TEST(FMaterialExpressionCompilerTests, NumericConsumersRejectTextureIndicesOnlyOnVisitedBranches)
{
	using namespace Durin;
	auto* Texture = NewObject<DMaterialExpressionTextureParameter>();
	auto* Quality = NewObject<DMaterialExpressionQualitySwitch>();
	auto* Vector = NewObject<DMaterialExpressionMakeVector2>();
	const std::array<DMaterialExpression*, 3> Nodes{Texture, Quality, Vector};
	for (auto* Node : Nodes) Node->Id = FGuid::NewGuid();
	Texture->Metadata = {.Id = FGuid::NewGuid(), .Name = "Resource"};
	Quality->Low = {Texture};
	const FMaterialExpressionInput SourcePin{Quality};
	ASSERT_TRUE(CompilePixel(SourcePin, EMaterialQualityLevel::High));
	EXPECT_FALSE(CompilePixel(SourcePin, EMaterialQualityLevel::Low));

	Vector->X = {Texture};
	EXPECT_FALSE(CompilePixel({Vector}));
}

TEST(FMaterialExpressionCompilerTests, SwitchesDeferUnusedInputsUntilSelected)
{
	using namespace Durin;
	auto* Bool = NewObject<DMaterialExpressionStaticBool>();
	auto* Switch = NewObject<DMaterialExpressionStaticSwitch>();
	auto* Feature = NewObject<DMaterialExpressionFeatureLevelSwitch>();
	auto* Texture = NewObject<DMaterialExpressionTextureParameter>();
	const std::array<DMaterialExpression*, 4> Nodes{Bool, Switch, Feature, Texture};
	for (auto* Node : Nodes) Node->Id = FGuid::NewGuid();
	Bool->DeclarationId = FGuid::NewGuid();
	Texture->Metadata = {.Id = FGuid::NewGuid(), .Name = "Resource"};
	Switch->Condition = {Bool};
	Switch->TrueValue = {Texture};
	Feature->SM5 = {Switch};
	Feature->DefaultValue.Constant.clear();
	const FMaterialExpressionInput SourcePin{Feature};
	const auto Built = CompilePixel(SourcePin);
	ASSERT_TRUE(Built);
	EXPECT_FALSE(Built->FindParameterInput(EMaterialParameterType::Texture, {.Name = "Resource"}));
	Bool->DefaultValue = true;
	EXPECT_FALSE(CompilePixel(SourcePin));
	Bool->DefaultValue = false;
	EXPECT_FALSE(CompilePixel(SourcePin, EMaterialQualityLevel::High, ERHIFeatureLevel::ES3_1));
}

TEST(FMaterialExpressionCompilerTests, ReflectRequiresMatchingVectorsAfterBranchSelection)
{
	using namespace Durin;
	auto* Pair = NewObject<DMaterialExpressionVector2Constant>();
	auto* Triple = NewObject<DMaterialExpressionVector3Constant>();
	auto* Bool = NewObject<DMaterialExpressionStaticBool>();
	auto* Switch = NewObject<DMaterialExpressionStaticSwitch>();
	auto* Quality = NewObject<DMaterialExpressionQualitySwitch>();
	auto* Feature = NewObject<DMaterialExpressionFeatureLevelSwitch>();
	auto* Reflect = NewObject<DMaterialExpressionReflect>();
	const std::array<DMaterialExpression*, 7> Nodes{Pair, Triple, Bool, Switch, Quality, Feature, Reflect};
	for (auto* Node : Nodes) Node->Id = FGuid::NewGuid();
	Bool->DeclarationId = FGuid::NewGuid();
	Pair->Value = {2, 3};
	Triple->Value = {4, 5, 6};
	Switch->Condition = {Bool};
	Switch->FalseValue = {Pair};
	Switch->TrueValue = {Triple};
	Quality->High = {Switch};
	Feature->DefaultValue.SetConstant({1, 2, 3, 4});
	Feature->SM5 = {Quality};
	Reflect->Incident = {Feature};

	EXPECT_TRUE(CompilePixel({Reflect}));
	Bool->DefaultValue = true;
	EXPECT_TRUE(CompilePixel({Reflect}));
	Reflect->Normal = {Pair};
	EXPECT_FALSE(CompilePixel({Reflect}));
	Reflect->Normal = {Triple};
	EXPECT_TRUE(CompilePixel({Reflect}));
}

TEST(FMaterialExpressionCompilerTests, LerpCombinesVertexNormalAndPlainConstant)
{
	using namespace Durin;
	auto* Literal = NewObject<DMaterialExpressionVector3Constant>();
	auto* World = NewObject<DMaterialExpressionVertexNormal>();
	auto* Lerp = NewObject<DMaterialExpressionLerp>();
	const std::array<DMaterialExpression*, 3> Expressions{Literal, World, Lerp};
	for (auto* Node : Expressions) Node->Id = FGuid::NewGuid();
	Literal->Value = {0, 0, 1};

	Lerp->A = {World};
	Lerp->B = {Literal};
	FMaterialRootInputs Vertex;
	Vertex.Get(EMaterialProperty::MP_WorldPositionOffset).Connection = {Lerp};
	EXPECT_TRUE(Testing::SurfaceGraph(Vertex).Compile());
	EXPECT_FALSE(CompilePixel({Lerp}));
}

TEST(FMaterialExpressionCompilerTests, GeometryInputsUseTheOperandWidthsAndRequireConnections)
{
	using namespace Durin;
	auto* Scalar = NewObject<DMaterialExpressionScalarConstant>();
	auto* Pair = NewObject<DMaterialExpressionVector2Constant>();
	auto* Triple = NewObject<DMaterialExpressionVector3Constant>();
	auto* Dot = NewObject<DMaterialExpressionDot>();
	auto* Cross = NewObject<DMaterialExpressionCross>();
	auto* Length = NewObject<DMaterialExpressionLength>();
	auto* Distance = NewObject<DMaterialExpressionDistance>();
	Scalar->Value = -3.f;
	Pair->Value = {2.f, 4.f};
	Triple->Value = {1.f, 2.f, 3.f};
	for (auto* Node : std::array<DMaterialExpression*, 7>{Scalar, Pair, Triple, Dot, Cross, Length, Distance})
		Node->Id = FGuid::NewGuid();
	const auto Build = [&](DMaterialExpression* Node) {
		return CompilePixel({Node});
	};
	for (auto* Node : std::array<DMaterialExpression*, 4>{Dot, Cross, Length, Distance})
		EXPECT_FALSE(Build(Node));
	Length->Input = {Scalar};
	Dot->A = Dot->B = Distance->A = Distance->B = {Scalar};
	EXPECT_TRUE(Build(Length));
	EXPECT_TRUE(Build(Dot));
	EXPECT_TRUE(Build(Distance));

	Dot->A = Cross->A = {Triple};
	Dot->B = Cross->B = {Pair};
	EXPECT_TRUE(Build(Dot));
	Cross->A = {Pair};
	EXPECT_FALSE(Build(Cross));
	Dot->A = {Pair};
	Dot->B = {Triple};
	EXPECT_TRUE(Build(Dot));
}

TEST(FMaterialExpressionCompilerTests, TextureReadsIgnoreInactiveGradientsAndRetainMipDefaults)
{
	using namespace Durin;
	using Mode = EMaterialTextureReadMode;
	TStrongObjectPtr<DMaterialExpressionTextureSampleParameter2D> Sample(NewObject<DMaterialExpressionTextureSampleParameter2D>());
	Sample->Id = FGuid::NewGuid();
	Sample->Metadata = {.Id = FGuid::NewGuid(), .Name = "ReadMode"};
	Sample->MipValue.SetConstant({2.f});
	const auto Build = [&] { return CompilePixel({Sample.Get()}); };
	Sample->ReadMode = Mode::Level;
	auto* Negative = NewObject<DMaterialExpressionVector2Constant>();
	Negative->Id = FGuid::NewGuid();
	Negative->Value = {-1.f, -1.f};
	auto* InvalidGradient = NewObject<DMaterialExpressionLog>();
	InvalidGradient->Id = FGuid::NewGuid();
	InvalidGradient->Input = {Negative};
	Sample->DDX.Connection = {InvalidGradient};
	ASSERT_TRUE(Build());
	Sample->ReadMode = Mode::Grad;
	EXPECT_FALSE(Build());
	Sample->ReadMode = Mode::Level;
	Sample->MipValue.UseConstant = false;
	EXPECT_TRUE(Build());
	EXPECT_EQ(Sample->MipValue.Constant, (std::vector<float>{2.f}));
	Sample->MipValue.Connection.OutputIndex = 1;
	EXPECT_FALSE(Build());
	Sample->MipValue.Connection = {};
	Sample->MipValue.Constant = {1.f,2.f};
	EXPECT_FALSE(Build());
	Sample->MipValue.SetConstant({2.f});
	ASSERT_TRUE(Build());
	Sample->ReadMode = static_cast<Mode>(255);
	EXPECT_FALSE(Build());
}

TEST(FMaterialExpressionCompilerTests, CubeFunctionPortsRequireMatchingTextureResources)
{
	using namespace Durin;
	using Type = EMaterialProgramValueType;
	TStrongObjectPtr<DMaterialFunction> Function(NewObject<DMaterialFunction>());
	TStrongObjectPtr<DMaterialExpressionFunctionInput> Input(NewObject<DMaterialExpressionFunctionInput>());
	Input->Id = FGuid::NewGuid(); Input->Port.Id = FGuid::NewGuid(); Input->Port.Type = Type::TextureCube; Input->Port.Name = "Cube";
	TStrongObjectPtr<DMaterialExpressionFunctionOutput> Output(NewObject<DMaterialExpressionFunctionOutput>());
	Output->Id = FGuid::NewGuid(); Output->Port.Id = FGuid::NewGuid(); Output->Port.Type = Type::TextureCube; Output->Port.Name = "Result"; Output->Source = {Input.Get()};
	const std::array<DMaterialExpression*, 2> Body{Input.Get(), Output.Get()};
	ASSERT_TRUE(Function->SetFunctionExpressions(Body));
	TStrongObjectPtr<DMaterialExpressionFunctionCall> Call(NewObject<DMaterialExpressionFunctionCall>());
	Call->Id = FGuid::NewGuid();
	ASSERT_TRUE(Call->SetMaterialFunction(Function.Get()));
	TStrongObjectPtr<DMaterialExpressionTextureSampleCube> Sample(NewObject<DMaterialExpressionTextureSampleCube>());
	Sample->Id = FGuid::NewGuid(); Sample->Texture = {Call.Get(),0,Output->Port.Id}; Sample->ReadMode = EMaterialTextureReadMode::Level;
	TStrongObjectPtr<DMaterialExpressionTextureParameter> Resource(NewObject<DMaterialExpressionTextureParameter>());
	Resource->Id = FGuid::NewGuid(); Resource->Metadata = {.Id = FGuid::NewGuid(), .Name = "Cube"}; Resource->DefaultValue.Dimension = EMaterialTextureDimension::TextureCube;
	const FMaterialExpressionInput SourcePin{Sample.Get()};
	EXPECT_FALSE(CompilePixel(SourcePin));
	ASSERT_TRUE(Call->GetInput(0));
	*Call->GetInput(0) = {Resource.Get()};
	const auto Bound = CompilePixel(SourcePin);
	ASSERT_TRUE(Bound);
	EXPECT_TRUE(Bound->FindParameterInput(EMaterialParameterType::Texture, {.Name = "Cube"}));
	Resource->DefaultValue.Dimension = EMaterialTextureDimension::Texture2D;
	EXPECT_FALSE(CompilePixel(SourcePin));
	Resource->DefaultValue.Dimension = EMaterialTextureDimension::TextureCube;
	Sample->Direction.SetConstant({0,0,0});
	EXPECT_FALSE(CompilePixel(SourcePin));
	Sample->Direction.SetConstant({1,0,0}); Sample->ReadMode = EMaterialTextureReadMode::Grad; Sample->DDX.SetConstant({1,0});
	EXPECT_FALSE(CompilePixel(SourcePin));
}

TEST(FMaterialExpressionCompilerTests, SceneReadsInFunctionsInheritTheExecutingDomain)
{
    using namespace Durin;
    TStrongObjectPtr<DMaterialFunction> Function(NewObject<DMaterialFunction>());
    TStrongObjectPtr<DMaterialExpressionSceneDepth> Depth(NewObject<DMaterialExpressionSceneDepth>());
    Depth->Id = FGuid::NewGuid();
    TStrongObjectPtr<DMaterialExpressionFunctionOutput> Output(NewObject<DMaterialExpressionFunctionOutput>());
    Output->Id = FGuid::NewGuid(); Output->Port.Id = FGuid::NewGuid(); Output->Port.Name = "Depth";
    Output->Port.Type = EMaterialProgramValueType::Float3; Output->Port.Constraint.Stages = EMaterialEvaluationStage::Pixel;
    Output->Source = {Depth.Get()};
    ASSERT_TRUE(Function->SetFunctionExpressions(std::array<DMaterialExpression*, 2>{Depth.Get(), Output.Get()}));
    TStrongObjectPtr<DMaterialExpressionFunctionCall> Call(NewObject<DMaterialExpressionFunctionCall>());
    Call->Id = FGuid::NewGuid();
    ASSERT_TRUE(Call->SetMaterialFunction(Function.Get()));
    Testing::FMaterialTestGraph Graph;
    Graph.Nodes.emplace_back(Call.Get());
    Graph.Outputs.Get(EMaterialProperty::MP_EmissiveColor).Connection = {Call.Get(), 0, Output->Port.Id};
    Graph.Config.Properties.ShadingModel = EMaterialShadingModel::Unlit;
    EXPECT_FALSE(Graph.Compile());
    Graph.Config.Domain = EMaterialDomain::PostProcess;
    EXPECT_TRUE(Graph.Compile());
}
