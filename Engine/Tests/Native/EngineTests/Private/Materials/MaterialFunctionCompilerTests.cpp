#include "MaterialExpressionTestFactory.h"
#include "DObject/ObjectLifecycle.h"
#include "SurfaceFunctionTestSupport.h"
#include "Asset/OfflinePreparation.h"
#include "Asset/AssetCompilingManager.h"
#include "Materials/Material.h"
#include "Materials/MaterialInstance.h"
#include "Materials/MaterialExpressionSwitch.h"
#include "Texture/Texture2D.h"
#include "DObject/Package.h"
#include "../../../MaterialTestGraph.h"
#include "Materials/MaterialAttributeDefinitionMap.h"
#include "Materials/MaterialExpression.h"
#include "Materials/MaterialExpressionArithmetic.h"
#include "Materials/MaterialExpressionFunctionCall.h"
#include "Materials/MaterialExpressionFunctionIO.h"
#include "Materials/MaterialExpressionMaterialAttributes.h"
#include "Materials/MaterialExpressionIO.h"
#include "Materials/MaterialExpressionVector.h"
#include "Materials/MaterialExpressionConstant.h"
#include "Materials/MaterialExpressionTextureParameter.h"
#include "Materials/MaterialExpressionTextureSample.h"
#include "Materials/MaterialExpressionScalarParameter.h"
#include "Materials/MaterialExpressionScene.h"
#include "Materials/MaterialExpressionVertexInterpolator.h"
#include "Materials/MaterialShaderMap.h"
#include "MaterialFunctionTestSupport.h"
#include <gtest/gtest.h>

namespace
{
	auto ApplyAndCompile(Durin::DMaterial& Material, std::span<Durin::DMaterialExpression* const> Expressions,
		const Durin::FMaterialRootInputs& Outputs) -> ::testing::AssertionResult
	{
		const auto Edit = Material.SetMaterialExpressions(Expressions, Outputs);
		if (!Edit) return ::testing::AssertionFailure() << FormatMaterialProgramDiagnostics(Edit.Diagnostics);
		Durin::FAssetCompilingManager::Get().FinishCompilationForObject(Material);
		if (!Material.GetGameThreadShaderMap())
			return ::testing::AssertionFailure() << FormatMaterialProgramDiagnostics(Material.GetMaterialResourceDiagnostics());
		return ::testing::AssertionSuccess();
	}
}

TEST(FMaterialFunctionCompilerTests, ExpansionDiagnosesStaleBindingsAtTheCall)
{
	using namespace Durin;
	TStrongObjectPtr<DMaterialFunction> Function(NewObject<DMaterialFunction>());
	TStrongObjectPtr<DMaterialFunction> Caller(NewObject<DMaterialFunction>());
	const auto CallId = FGuid::NewGuid();
	ASSERT_TRUE(Testing::SetSurfaceCall(*Caller, Function.Get(), CallId));
	auto Root = Testing::MakeGraphExpression<DMaterialExpressionFunctionCall>();
	ASSERT_TRUE(Root->SetMaterialFunction(Caller.Get()));
	FMaterialRootInputs Outputs;
	Outputs.bUseMaterialAttributes = true;
	Outputs.Attributes = {Root.Get()};
	ASSERT_TRUE(Durin::Testing::SurfaceGraph(Outputs).Compile());
	auto* Call = Cast<DMaterialExpressionFunctionCall>(FindMaterialExpression(Caller->GetExpressionCollection().Expressions, CallId));
	ASSERT_TRUE(Call);
	const auto Reject = [&] {
		TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
		ASSERT_TRUE(Testing::SurfaceGraph(Outputs).ApplyTo(*Material));
		ASSERT_FALSE(Testing::CompileForRendering(*Material));
		EXPECT_TRUE(std::ranges::any_of(Material->GetMaterialResourceDiagnostics(ERHIFeatureLevel::SM5, EMaterialQualityLevel::High),
			[&](const auto& Error) { return Error.NodeId == Call->Id && Error.FunctionAssetPath == Caller->GetObjectPath(); }));
	};
	const auto Output = Call->FunctionOutputs.front();
	Call->FunctionOutputs.front().ExpectedType = EMaterialProgramValueType::Float3;
	Reject();
	Call->FunctionOutputs.front() = {FGuid::NewGuid(), Output.ExpectedType};
	Reject();
	Call->FunctionOutputs.front() = Output;
	const auto Input = Call->FunctionInputs.front();
	Call->FunctionInputs.front().ExpectedType = EMaterialProgramValueType::Float;
	Reject();
	Call->FunctionInputs.front() = Input;
	auto Required = Function->GetFunctionSignature().Inputs.front();
	Required.Default = {};
	ASSERT_TRUE(Testing::SetSurfacePassThrough(*Function, Required));
	Reject();
	Call->FunctionInputs.clear();
	Reject();
}

TEST(FMaterialFunctionCompilerTests, VertexInterpolatorCompilesThroughAFunctionCall)
{
	using namespace Durin;
	using Type = EMaterialProgramValueType;
	TStrongObjectPtr<DMaterialFunction> Function(NewObject<DMaterialFunction>());
	auto* Input = NewObject<DMaterialExpressionFunctionInput>();
	auto* Interpolator = NewObject<DMaterialExpressionVertexInterpolator>();
	auto* Output = NewObject<DMaterialExpressionFunctionOutput>();
	Input->Id = FGuid::NewGuid();
	Input->Port = Testing::FunctionPort(1, Type::Float, "Value");
	Interpolator->Id = FGuid::NewGuid(); Interpolator->Input = {Input};
	Output->Id = FGuid::NewGuid();
	Output->Port = Testing::FunctionPort(2, Type::Float, "Interpolated");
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
}

TEST(FMaterialFunctionCompilerTests, NestedFunctionsShareConnectedRootTexture)
{
	using namespace Durin;
	auto* Leaf = NewObject<DMaterialFunction>();
	auto* Wrapper = NewObject<DMaterialFunction>();
	const FGuid TextureId{31, 1, 1, 1}, UVId{31, 1, 1, 2}, SampleId{31, 1, 1, 3}, ColorId{31, 1, 1, 4};
	auto TextureInput = Testing::MakeGraphExpression<DMaterialExpressionFunctionInput>(TextureId);
	TextureInput->Port = Testing::FunctionPort(1, EMaterialProgramValueType::Texture2D, "Texture");
	auto UVInput = Testing::MakeGraphExpression<DMaterialExpressionFunctionInput>(UVId);
	UVInput->Port = Testing::FunctionPort(2, EMaterialProgramValueType::Float2, "UV");
	UVInput->Port.Default.Kind = EMaterialFunctionDefaultKind::UV0;
	auto Sample = Testing::MakeGraphExpression<DMaterialExpressionTextureSample2D>(SampleId);
	Sample->Texture = {TextureInput.Get()}; Sample->UV = {UVInput.Get()};
	auto Color = Testing::MakeGraphExpression<DMaterialExpressionComponentMask>(ColorId);
	Color->Input = {Sample.Get()}; Color->SetChannels({true, true, true, false});
	auto Terminal = Testing::MakeGraphExpression<DMaterialExpressionFunctionOutput>({31, 1, 1, 5});
	Terminal->Port = Testing::FunctionPort(3, EMaterialProgramValueType::Float3, "Color");
	Terminal->Source = {Color.Get()};
	std::vector<DMaterialExpression*> Body{TextureInput.Get(), UVInput.Get(), Sample.Get(), Color.Get(), Terminal.Get()};
	ASSERT_TRUE(Leaf->SetFunctionExpressions(Body));
	auto OuterInput = Testing::MakeGraphExpression<DMaterialExpressionFunctionInput>();
	OuterInput->Port = TextureInput->Port;
	OuterInput->Port.Id = FGuid::NewGuid();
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
	auto* Parameter = NewObject<DMaterialExpressionTextureParameter>();
	Parameter->Id = ParameterNode; Parameter->Metadata = {.Id = ParameterId, .Name = "RootTexture"};
	Expressions.push_back(Parameter);
	ASSERT_TRUE(Call->GetInput(0));
	*Call->GetInput(0) = {Parameter};
	ASSERT_TRUE(ApplyAndCompile(*Material, Expressions, Outputs));
	const auto Connected = Material->GetGameThreadShaderMap();
	ASSERT_TRUE(Connected);
	const auto& Uniforms = Connected->GetUniformExpressionSet();
	EXPECT_EQ(Uniforms.Layout.Resources.size(), 1u);
	ASSERT_EQ(Uniforms.InputCount(), 1u);
	EXPECT_EQ(Uniforms.TextureParameters.front().Id, Parameter->Metadata.Name.ToString());

	// Returning the sampled color in material attributes must keep the root texture binding.
	Terminal->Port.Type = EMaterialProgramValueType::MaterialAttributes;
	const FGuid SurfaceInput{34, 1, 1, 1}, SurfaceSet{34, 1, 1, 2};

	auto SurfaceParameter = Testing::MakeGraphExpression<DMaterialExpressionFunctionInput>(SurfaceInput);
	SurfaceParameter->Port = Testing::FunctionPort(4, EMaterialProgramValueType::MaterialAttributes, "BaseSurface");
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
	EXPECT_EQ(Material->GetGameThreadShaderMap()->GetUniformExpressionSet().Layout.Resources.size(), 1u);
	for (auto* Expression : Expressions) MarkAsGarbage(Expression);
	MarkAsGarbage(Wrapper);
	MarkAsGarbage(Leaf);
	CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialFunctionCompilerTests, SurfaceOverridesSupportAllEightAttributesAndRejectInvalidBindings)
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
	Set->Attributes = {{EMaterialProperty::MP_Metallic, Base->BaseColor}};
	ASSERT_TRUE(ApplyAndCompile(*Material, Expressions, Outputs));
	Set->Attributes = {{EMaterialProperty::MP_BaseColor, Base->Normal}};
	ASSERT_TRUE(ApplyAndCompile(*Material, Expressions, Outputs));
	Set->Attributes = {{EMaterialProperty::MP_Metallic, Base->Metallic}, {EMaterialProperty::MP_Metallic, Base->Metallic}};
	EXPECT_FALSE(Durin::Testing::SurfaceGraph(Outputs).Compile());
	Set->Attributes = {{static_cast<EMaterialProperty>(255), Base->Metallic}};
	EXPECT_FALSE(Durin::Testing::SurfaceGraph(Outputs).Compile());
	for (auto* Expression : Expressions) MarkAsGarbage(Expression);
	CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialFunctionCompilerTests, NestedDiagnosticsIdentifyOwningFunctionAndNode)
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
	EXPECT_TRUE(std::ranges::any_of(Material->GetMaterialResourceDiagnostics(), [&](const auto& Diagnostic) {
		return Diagnostic.NodeId == Terminal->Id && Diagnostic.FunctionAssetPath == Leaf->GetObjectPath();
	}));
	Terminal->Source = SavedSource;
	Nested->FunctionOutputs[0].OutputId = {98, 98, 98, 98};
	WrapperTerminal->Source.OutputIndex = 0;
	EXPECT_FALSE(Material->CompileEdits());
	EXPECT_TRUE(std::ranges::any_of(Material->GetMaterialResourceDiagnostics(), [&](const auto& Diagnostic) {
		return Diagnostic.NodeId == Nested->Id && Diagnostic.FunctionAssetPath == Wrapper->GetObjectPath();
	}));
	MarkAsGarbage(Call); MarkAsGarbage(Wrapper); MarkAsGarbage(Leaf); CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialFunctionCompilerTests, ExpandedBoundsApplyAfterPruningWithoutRaisingAuthoredBounds)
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
	Terminal->Port = Testing::FunctionPort(1, EMaterialProgramValueType::Float, "Result");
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
	EXPECT_FALSE(Material->GetMaterialResourceDiagnostics().empty());
	for (auto* Expression : Expressions) MarkAsGarbage(Expression);
	for (auto* Expression : Body) MarkAsGarbage(Expression);
	MarkAsGarbage(Function); CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialFunctionCompilerTests, NestedParameterEditsPreserveMapsUntilTheDeclarationChanges)
{
	using namespace Durin;
	FScopedOfflinePreparation Offline;
	TStrongObjectPtr<DMaterialFunction> Leaf(NewObject<DMaterialFunction>());
	TStrongObjectPtr<DMaterialFunction> Wrapper(NewObject<DMaterialFunction>());
	TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
	auto Weight = Testing::MakeGraphExpression<DMaterialExpressionScalarParameter>();
	Weight->Metadata = {.Id = FGuid::NewGuid(), .Name = "Weight"};
	auto Output = Testing::MakeGraphExpression<DMaterialExpressionFunctionOutput>();
	Output->Port = Testing::FunctionPort(1, EMaterialProgramValueType::Float, "Value");
	Output->Source = {Weight.Get()};
	const std::array<DMaterialExpression*, 2> Body{Weight.Get(), Output.Get()};
	ASSERT_TRUE(Leaf->SetFunctionExpressions(Body));
	auto Inner = Testing::MakeGraphExpression<DMaterialExpressionFunctionCall>();
	ASSERT_TRUE(Inner->SetMaterialFunction(Leaf.Get()));
	auto Terminal = Testing::MakeGraphExpression<DMaterialExpressionFunctionOutput>();
	Terminal->Port = Testing::FunctionPort(2, EMaterialProgramValueType::Float, "Result");
	Terminal->Source = {Inner.Get()};
	ASSERT_TRUE(Wrapper->SetFunctionExpressions(std::array<DMaterialExpression*, 2>{Inner.Get(), Terminal.Get()}));
	auto Call = Testing::MakeGraphExpression<DMaterialExpressionFunctionCall>();
	ASSERT_TRUE(Call->SetMaterialFunction(Wrapper.Get()));
	FMaterialRootInputs Outputs;
	Outputs.Get(EMaterialProperty::MP_Roughness) = {Call.Get()};
	ASSERT_TRUE(ApplyAndCompile(*Material, std::array<DMaterialExpression*, 1>{Call.Get()}, Outputs));
	const auto Map = Material->GetGameThreadShaderMap();
	const auto State = Leaf->GetStateId();
	const auto Revision = Material->GetMaterialContentRevision();
	int Notifications = 0;
	const auto Handle = Material->GetParameterChanges().AddLambda([&]() { ++Notifications; });
	Weight->DefaultValue = .25f;
	ASSERT_TRUE(Leaf->SetFunctionExpressions(Body));
	EXPECT_EQ(Notifications, 1);
	Material->GetParameterChanges().Remove(Handle);
	Weight->Metadata.DisplayName = "New display name";
	ASSERT_TRUE(Leaf->SetFunctionExpressions(Body));
	ASSERT_EQ(Material->GetParameterDefinitions().size(), 1u);
	EXPECT_EQ(Material->GetParameterDefinitions().front().DisplayName, Weight->Metadata.DisplayName);
	auto* Stored = Cast<DMaterialExpressionScalarParameter>(Leaf->GetExpressionCollection().Expressions.front().Get());
	ASSERT_TRUE(Stored);
	ASSERT_TRUE(Stored->SetParameterValue("Weight", FMaterialParameterMetadata{.Value = FMaterialParameterValue::MakeScalar(.5f)},
		EMaterialExpressionSetParameterValueFlags::SendPostEditChangeProperty));
	EXPECT_FLOAT_EQ(Material->GetParameterDefinitions().front().Value.GetScalar(), .5f);
	EXPECT_EQ(Leaf->GetStateId(), State);
	EXPECT_EQ(Material->GetMaterialContentRevision(), Revision);
	EXPECT_EQ(Material->GetGameThreadShaderMap(), Map);
	EXPECT_FALSE(Material->HasUnsubmittedEdits());

	Weight->Metadata.Name = "Renamed";
	ASSERT_TRUE(Leaf->SetFunctionExpressions(Body));
	EXPECT_NE(Leaf->GetStateId(), State);
	ASSERT_TRUE(Material->CompileEdits());
	const auto Replacement = Material->GetGameThreadShaderMap();
	ASSERT_TRUE(Replacement);
	EXPECT_NE(Replacement->GetShaderMapId(), Map->GetShaderMapId());
}

TEST(FMaterialFunctionCompilerTests, InstanceSwitchSelectsTheFunctionBranchByTypedName)
{
	using namespace Durin;
	FScopedOfflinePreparation Offline;
	TStrongObjectPtr<DMaterialFunction> Function(NewObject<DMaterialFunction>());
	Testing::FMaterialTestGraph Body;
	auto* Selector = Body.Add<DMaterialExpressionStaticBool>();
	Selector->DeclarationId = FGuid::NewGuid();
	Selector->Name = "Detail";
	auto* Switch = Body.Add<DMaterialExpressionStaticSwitch>();
	Switch->Condition = {Selector};
	Switch->FalseValue.SetConstant({.1f});
	auto* Value = Body.Parameter("Detail");
	Switch->TrueValue.Connection = {Value};
	auto* Output = Body.Add<DMaterialExpressionFunctionOutput>();
	Output->Port = Testing::FunctionPort(1, EMaterialProgramValueType::Float, "Result");
	Output->Source = {Switch};
	ASSERT_TRUE(Function->SetFunctionExpressions(std::array<DMaterialExpression*, 4>{Selector, Value, Switch, Output}));

	Testing::FMaterialTestGraph Graph;
	auto* Call = Graph.Add<DMaterialExpressionFunctionCall>();
	ASSERT_TRUE(Call->SetMaterialFunction(Function.Get()));
	Graph.Outputs.Get(EMaterialProperty::MP_Roughness) = {Call};
	TStrongObjectPtr<DMaterial> Root(NewObject<DMaterial>());
	ASSERT_TRUE(Graph.ApplyTo(*Root));
	const auto Disabled = Testing::CompileForRendering(*Root);
	ASSERT_TRUE(Disabled);
	EXPECT_FALSE(Disabled->FindParameterInput(EMaterialParameterType::Scalar, {.Name = "Detail"}));

	TStrongObjectPtr<DMaterialInstanceConstant> Instance(NewObject<DMaterialInstanceConstant>());
	ASSERT_TRUE(Instance->SetParentEditorOnly(Root.Get()));
	ASSERT_TRUE(Instance->SetStaticBoolOverrideByInfo({.Name = "Detail"}, true));
	const auto Enabled = Testing::CompileForRendering(*Instance);
	ASSERT_TRUE(Enabled);
	EXPECT_TRUE(Enabled->FindParameterInput(EMaterialParameterType::Scalar, {.Name = "Detail"}));
}

TEST(FMaterialFunctionCompilerTests, FunctionPublicationInvalidatesOnlyTheConflictingCallerAndRecovers)
{
	using namespace Durin;
	FScopedOfflinePreparation Offline;
	TStrongObjectPtr<DMaterialFunction> Function(NewObject<DMaterialFunction>());
	TStrongObjectPtr<DMaterial> First(NewObject<DMaterial>());
	TStrongObjectPtr<DMaterial> Second(NewObject<DMaterial>());
	const auto Id = FGuid::NewGuid();
	ASSERT_TRUE(Testing::SetSurfaceWeight(*Function, Id, .25f));
	Testing::FMaterialTestGraph Graph;
	auto* Call = Graph.Add<DMaterialExpressionFunctionCall>();
	ASSERT_TRUE(Call->SetMaterialFunction(Function.Get()));
	Graph.Outputs.Get(EMaterialProperty::MP_Roughness) = {Call};
	ASSERT_TRUE(Graph.ApplyTo(*Second));
	auto* Local = Graph.Add<DMaterialExpressionScalarParameter>();
	Local->Metadata = {.Id = FGuid::NewGuid(), .Name = "Local"};
	ASSERT_TRUE(Graph.ApplyTo(*First));
	ASSERT_TRUE(First->CompileEdits());

	ASSERT_TRUE(Testing::SetSurfaceWeight(*Function, Local->Metadata.Id, .5f));
	EXPECT_TRUE(First->GetParameterDefinitions().empty());
	EXPECT_FALSE(First->CompileEdits());
	ASSERT_EQ(Second->GetParameterDefinitions().size(), 1u);
	EXPECT_FLOAT_EQ(Second->GetParameterDefinitions().front().Value.GetScalar(), .5f);
	EXPECT_TRUE(Second->CompileEdits());

	ASSERT_TRUE(Testing::SetSurfaceWeight(*Function, Id, .75f));
	EXPECT_EQ(First->GetParameterDefinitions().size(), 2u);
	EXPECT_TRUE(First->CompileEdits());
}

TEST(FMaterialFunctionCompilerTests, CaptureRejectsAnEmittedParameterOutsideThePublishedSchema)
{
	using namespace Durin;
	FScopedOfflinePreparation Offline;
	TStrongObjectPtr<DMaterialFunction> Function(NewObject<DMaterialFunction>());
	ASSERT_TRUE(Testing::SetSurfaceWeight(*Function, FGuid::NewGuid(), .25f));
	TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
	Testing::FMaterialTestGraph Graph;
	auto* Call = Graph.Add<DMaterialExpressionFunctionCall>();
	ASSERT_TRUE(Call->SetMaterialFunction(Function.Get()));
	Graph.Outputs.Get(EMaterialProperty::MP_Roughness) = {Call};
	ASSERT_TRUE(Graph.ApplyTo(*Material));
	// Simulate unsynchronized reflected data without publishing an edit.
	auto* Weight = Cast<DMaterialExpressionScalarParameter>(Function->GetExpressionCollection().Expressions.front().Get());
	ASSERT_TRUE(Weight);
	Weight->Metadata.Name = "Unpublished";
	EXPECT_FALSE(Material->CompileEdits());
	EXPECT_TRUE(std::ranges::any_of(Material->GetMaterialResourceDiagnostics(), [](const auto& Diagnostic) {
		return Diagnostic.Message.contains("material schema");
	}));
}
