#include "MaterialAuthoringEnvironment.h"
#include "MaterialExpressionTestFactory.h"
#include "DObject/ObjectLifecycle.h"
#include "SurfaceFunctionTestSupport.h"
#include "Materials/Material.h"
#include "DObject/Package.h"
#include "Materials/MaterialFunctionValidation.h"
#include "Materials/MaterialExpression.h"
#include "Materials/MaterialExpressionFunctionCall.h"
#include "Materials/MaterialExpressionFunctionIO.h"
#include "Materials/MaterialExpressionMaterialAttributes.h"
#include "Materials/MaterialExpressionIO.h"
#include "Materials/MaterialExpressionScalarParameter.h"
#include "Materials/MaterialExpressionVector4Parameter.h"
#include "MaterialFunctionTestSupport.h"
#include <gtest/gtest.h>

static Durin::Testing::FMaterialAuthoringEnvironments Environments;

TEST(FMaterialFunctionTests, DefaultsAreTypedAndInputReferencesRemainStable)
{
	using namespace Durin;
	FMaterialFunctionSignature Signature;
	Signature.Inputs = {Testing::FunctionPort(1, EMaterialProgramValueType::Float2, "UV"),
		Testing::FunctionPort(2, EMaterialProgramValueType::Float2, "MapUV")};
	Signature.Outputs = {Testing::FunctionPort(3, EMaterialProgramValueType::Float2, "Result")};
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
	Signature.Inputs[1].Default.Kind = EMaterialFunctionDefaultKind::UV0;
	Signature.Inputs.erase(Signature.Inputs.begin() + 1);
	EXPECT_FALSE(ValidateMaterialFunctionSignature(Signature));
	Signature.Inputs[0].Type = EMaterialProgramValueType::Texture2D;
	Signature.Inputs[0].Default.Kind = EMaterialFunctionDefaultKind::UV0;
	EXPECT_FALSE(ValidateMaterialFunctionSignature(Signature));
	Signature.Inputs[0].Default.Kind = EMaterialFunctionDefaultKind::None;
	EXPECT_TRUE(ValidateMaterialFunctionSignature(Signature));
	Signature.Inputs.resize(MaterialFunctionMaxInputs + 1);
	EXPECT_FALSE(ValidateMaterialFunctionSignature(Signature));
}

TEST(FMaterialFunctionTests, FunctionParametersPreservePortsAndRejectInvalidStorage)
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
	Parameter->Metadata.Name = "Weight";
	Invalid.back() = Parameter.Get();
	EXPECT_FALSE(Function->SetFunctionExpressions(Invalid));
	EXPECT_EQ(Function->GetStateId(), Accepted);
	Parameter->Metadata.Id = FGuid::NewGuid();
	const auto Signature = Function->GetFunctionSignature();
	ASSERT_TRUE(Function->SetFunctionExpressions(Invalid));
	EXPECT_EQ(Function->GetFunctionSignature(), Signature);
}

TEST(FMaterialFunctionTests, DiamondCallsProjectOnceAndRejectConflictingReplacementsAtomically)
{
	using namespace Durin;
	TStrongObjectPtr<DMaterialFunction> Leaf(NewObject<DMaterialFunction>());
	TStrongObjectPtr<DMaterialFunction> Left(NewObject<DMaterialFunction>());
	TStrongObjectPtr<DMaterialFunction> Right(NewObject<DMaterialFunction>());
	TStrongObjectPtr<DMaterial> Root(NewObject<DMaterial>());
	auto Weight = Testing::MakeGraphExpression<DMaterialExpressionScalarParameter>();
	Weight->Metadata = {.Id = FGuid::NewGuid(), .Name = "Weight"};
	Weight->DefaultValue = .25f;
	auto Output = Testing::MakeGraphExpression<DMaterialExpressionFunctionOutput>();
	Output->Port = Leaf->GetFunctionSignature().Outputs.front();
	const std::array<DMaterialExpression*, 2> Body{Weight.Get(), Output.Get()};
	ASSERT_TRUE(Leaf->SetFunctionExpressions(Body));
	ASSERT_TRUE(Testing::SetSurfaceCall(*Left, Leaf.Get()));
	ASSERT_TRUE(Testing::SetSurfaceCall(*Right, Leaf.Get()));
	auto A = Testing::MakeGraphExpression<DMaterialExpressionFunctionCall>();
	auto B = Testing::MakeGraphExpression<DMaterialExpressionFunctionCall>();
	auto C = Testing::MakeGraphExpression<DMaterialExpressionFunctionCall>();
	ASSERT_TRUE(A->SetMaterialFunction(Left.Get()));
	ASSERT_TRUE(B->SetMaterialFunction(Right.Get()));
	ASSERT_TRUE(C->SetMaterialFunction(Left.Get()));
	auto Local = Testing::MakeGraphExpression<DMaterialExpressionVector4Parameter>();
	Local->Metadata = {.Id = FGuid::NewGuid(), .Name = "Tint"};
	std::array<DMaterialExpression*, 4> Nodes{A.Get(), B.Get(), C.Get(), Local.Get()};
	ASSERT_TRUE(Root->SetMaterialExpressions(Nodes));
	const std::vector<FMaterialParameterDefinition> Schema(std::from_range, Root->GetParameterDefinitions());
	ASSERT_EQ(Schema.size(), 2u);
	EXPECT_TRUE(std::ranges::is_sorted(Schema, {}, &FMaterialParameterDefinition::Id));
	EXPECT_TRUE(std::ranges::contains(Schema, Weight->GetParameterDefinition()));
	std::ranges::reverse(Nodes);
	ASSERT_TRUE(Root->SetMaterialExpressions(Nodes));
	EXPECT_TRUE(std::ranges::equal(Schema, Root->GetParameterDefinitions()));
	Local->Metadata.Name = "wEIGHT";
	ASSERT_TRUE(Root->SetMaterialExpressions(Nodes));
	ASSERT_EQ(Root->GetParameterDefinitions().size(), 2u);
	EXPECT_TRUE(Root->FindParameterDefinition(EMaterialParameterType::Scalar, "Weight"));
	EXPECT_TRUE(Root->FindParameterDefinition(EMaterialParameterType::Vector4, "Weight"));
	const auto Revision = Root->GetMaterialContentRevision();
	const auto* Original = Root->GetExpressionCollection().Expressions.front().Get();
	Local->Metadata.Id = Weight->Metadata.Id;
	EXPECT_FALSE(Root->SetMaterialExpressions(Nodes));
	Local->Metadata = {.Id = Weight->Metadata.Id, .Name = "Tint"};
	EXPECT_FALSE(Root->SetMaterialExpressions(Nodes));
	EXPECT_EQ(Root->GetMaterialContentRevision(), Revision);
	EXPECT_EQ(Root->GetExpressionCollection().Expressions.front().Get(), Original);
	EXPECT_EQ(Root->GetParameterDefinitions().size(), 2u);

	TStrongObjectPtr<DMaterial> Preview(NewObject<DMaterial>());
	Preview->SetFlags(EObjectFlags::Transient);
	ASSERT_TRUE(Preview->SetFunctionPreview(*Left, Left->GetFunctionSignature().Outputs.front().Id));
	ASSERT_EQ(Preview->GetParameterDefinitions().size(), 1u);
	EXPECT_EQ(Preview->GetParameterDefinitions().front(), Weight->GetParameterDefinition());
}

TEST(FMaterialFunctionTests, CompatibleFunctionParametersShareOneSlotWithinTheCombinedLimit)
{
	using namespace Durin;
	TStrongObjectPtr<DMaterialFunction> First(NewObject<DMaterialFunction>());
	TStrongObjectPtr<DMaterialFunction> Second(NewObject<DMaterialFunction>());
	TStrongObjectPtr<DMaterial> Root(NewObject<DMaterial>());
	const auto Id = FGuid::NewGuid();
	ASSERT_TRUE(Testing::SetSurfaceWeight(*First, Id, .5f));
	ASSERT_TRUE(Testing::SetSurfaceWeight(*Second, Id, .5f));
	auto A = Testing::MakeGraphExpression<DMaterialExpressionFunctionCall>();
	auto B = Testing::MakeGraphExpression<DMaterialExpressionFunctionCall>();
	ASSERT_TRUE(A->SetMaterialFunction(First.Get()));
	ASSERT_TRUE(B->SetMaterialFunction(Second.Get()));
	std::vector<DMaterialExpression*> Nodes{A.Get(), B.Get()};
	ASSERT_TRUE(Root->SetMaterialExpressions(Nodes));
	ASSERT_EQ(Root->GetParameterDefinitions().size(), 1u);
	const auto OtherId = FGuid::NewGuid();
	ASSERT_TRUE(Testing::SetSurfaceWeight(*Second, OtherId, .75f));
	ASSERT_EQ(Root->GetParameterDefinitions().size(), 1u);
	EXPECT_EQ(Root->GetParameterDefinitions().front().Id, Id);
	EXPECT_FLOAT_EQ(Root->GetParameterDefinitions().front().Value.GetScalar(), .5f);
	std::ranges::reverse(Nodes);
	ASSERT_TRUE(Root->SetMaterialExpressions(Nodes));
	ASSERT_EQ(Root->GetParameterDefinitions().size(), 1u);
	EXPECT_EQ(Root->GetParameterDefinitions().front().Id, OtherId);
	EXPECT_FLOAT_EQ(Root->GetParameterDefinitions().front().Value.GetScalar(), .75f);
	Nodes.pop_back();
	for (uint32 Index = 0; Index < MaterialMaxParameterDefinitionCount; ++Index)
	{
		auto* Parameter = NewObject<DMaterialExpressionScalarParameter>();
		Parameter->Id = FGuid::NewGuid();
		Parameter->Metadata = {.Id = FGuid::NewGuid(), .Name = FName(std::format("Local{}", Index))};
		Nodes.push_back(Parameter);
	}
	EXPECT_FALSE(Root->SetMaterialExpressions(Nodes));
	ASSERT_EQ(Root->GetParameterDefinitions().size(), 1u);
	EXPECT_EQ(Root->GetParameterDefinitions().front().Id, OtherId);
	Nodes.pop_back();
	ASSERT_TRUE(Root->SetMaterialExpressions(Nodes));
	EXPECT_EQ(Root->GetParameterDefinitions().size(), MaterialMaxParameterDefinitionCount);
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

TEST(FMaterialFunctionTests, DependenciesRejectProspectiveOwnersRecursionAndMissingFunctions)
{
	using namespace Durin;
	auto* Caller = NewObject<DMaterialFunction>();
	auto* Callee = NewObject<DMaterialFunction>();
	ASSERT_TRUE(Testing::SetSurfaceCall(*Caller, Callee));
	const std::array<DMaterialFunctionInterface*, 1> Roots{Caller};
	ASSERT_TRUE(ValidateMaterialFunctionDependencies(Roots));
	EXPECT_FALSE(ValidateMaterialFunctionDependencies(Roots, Callee->GetObjectPath()));
	EXPECT_FALSE(Testing::SetSurfaceCall(*Callee, Caller));
	ASSERT_TRUE(ValidateMaterialFunctionDependencies(Roots));
	auto* Call = Cast<DMaterialExpressionFunctionCall>(Caller->GetExpressionCollection().Expressions.front().Get());
	ASSERT_TRUE(Call);
	Call->Function = Caller;
	const auto Recursive = ValidateMaterialFunctionDependencies(Roots);
	EXPECT_FALSE(Recursive);
	ASSERT_FALSE(Recursive.Diagnostics.empty());
	Call->Function = nullptr;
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
