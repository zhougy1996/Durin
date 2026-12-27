#include "NativeDObjectTestSupport.h"
#include "../../../MaterialTestCompilation.h"
#include "DObject/PackagePersistence.h"
#include "DObject/Package.h"
#include "DObject/ObjectLifecycle.h"
#include "Materials/MaterialAttributeDefinitionMap.h"
#include "Materials/MaterialProgramCompiler.h"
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
#include "Materials/MaterialExpressionParameter.h"
#include "Materials/MaterialExpressionConstant.h"
#include "Materials/MaterialExpressionScalarParameter.h"
#include "Materials/MaterialExpressionTextureCoordinates.h"
#include "Materials/MaterialExpressionTextureParameter.h"
#include "Materials/MaterialExpressionTextureSample.h"
#include "Materials/MaterialExpressionTransform.h"
#include "Materials/MaterialExpressionVector4Parameter.h"
#include "Misc/UnifiedError.h"
#include "NativePackageUnloadTestSupport.h"
#include "Materials/MaterialShaderMap.h"
#include "Materials/MaterialObjectValidation.h"
#include "Materials/MaterialExpressionInputs.h"
#include "MaterialTestSupport.h"
#include "SurfaceFunctionTestSupport.h"
#include "Materials/MaterialExpressionDescription.h"
#include "Materials/MaterialExpressionBuild.h"
#include "Materials/MaterialExpressionEditing.h"
#include "Materials/MaterialFunction.h"
#include "Asset/OfflinePreparation.h"
#include "Asset/Load.h"
#include "Misc/MountPathTestSupport.h"
#include "NativeAssetTestSupport.h"

TEST(FMaterialAttributeAuthoringTests, InvalidBindingsAndConfigurationRollBackAtomically)
{
	using namespace Durin;
	TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	FMaterialRootInputs Root;
	Root.Get(EMaterialProperty::MP_Specular).SetConstant({.7f});
	ASSERT_TRUE(Material->SetMaterialExpressions({}, Root));
	const auto Before = Material->CaptureRootInputs();
	for (uint32 Case = 0; Case < 4; ++Case)
	{
		auto Invalid = Root;
		if (Case == 0) Invalid.Get(EMaterialProperty::MP_BaseColor).Constant = {1.f};
		if (Case == 1) Invalid.Attributes.OutputIndex = 1;
		if (Case == 2) { Invalid.bUseMaterialAttributes = true; Invalid.Get(EMaterialProperty::MP_Metallic) = {NewObject<DMaterialExpressionScalarConstant>()}; }
		if (Case == 3) Invalid.Attributes = {NewObject<DMaterialExpressionScalarConstant>()};
		const auto Rejected = Material->SetMaterialExpressions({}, Invalid);
		EXPECT_FALSE(Rejected);
		EXPECT_EQ(Material->CaptureRootInputs(), Before);
	}
	EXPECT_FALSE(Material->SetMaterialConfiguration({.Domain = EMaterialDomain::PostProcess}));
	FMaterialConfiguration Unsupported;
	Unsupported.Properties.ShadingModel = EMaterialShadingModel::ClearCoat;
	Unsupported.Properties.BlendMode = EMaterialBlendMode::Translucent;
	EXPECT_FALSE(Material->SetMaterialConfiguration(Unsupported));
	EXPECT_EQ(Material->GetStaticProperties().ShadingModel, EMaterialShadingModel::DefaultLit);
	EXPECT_EQ(Material->GetDomain(), EMaterialDomain::Surface);
	EXPECT_EQ(Material->CaptureRootInputs(), Before);
}

TEST(FMaterialAttributeAuthoringTests, AggregateBlendLowersByPropertyWithLinearNormalsAndZeroAlphaFallback)
{
	using namespace Durin;
	TStrongObjectPtr<DMaterialExpressionMakeMaterialAttributes> A(NewObject<DMaterialExpressionMakeMaterialAttributes>());
	TStrongObjectPtr<DMaterialExpressionMakeMaterialAttributes> B(NewObject<DMaterialExpressionMakeMaterialAttributes>());
	TStrongObjectPtr<DMaterialExpressionBlendMaterialAttributes> Blend(NewObject<DMaterialExpressionBlendMaterialAttributes>());
	A->Id = FGuid::NewGuid(); B->Id = FGuid::NewGuid(); Blend->Id = FGuid::NewGuid();
	auto* One = NewObject<DMaterialExpressionScalarConstant>();
	One->Id = FGuid::NewGuid();
	One->Value = 1.f;
	B->Metallic = {One};
	Blend->A = {A.Get()}; Blend->B = {B.Get()}; Blend->Alpha.SetConstant({.25f});
	FMaterialRootInputs Root;
	Root.bUseMaterialAttributes = true; Root.Attributes = {Blend.Get()};
	const auto Built = MIR::BuildSurface(Root);
	ASSERT_TRUE(Built) << FormatMaterialProgramDiagnostics(Built.Diagnostics);
	const auto& Normal = Built.IR.GetValues()[Built.IR.GetAttribute(EMaterialProperty::MP_Normal).ExpressionIndex];
	ASSERT_EQ(Normal.Get<MIR::FOperator>().Op, MIR::EOperator::Lerp);
	const auto& Metallic = Built.IR.GetValues()[Built.IR.GetAttribute(EMaterialProperty::MP_Metallic).ExpressionIndex];
	EXPECT_EQ(Metallic.Get<MIR::FOperator>().Op, MIR::EOperator::Lerp);
	EXPECT_EQ(Built.IR.GetValues()[Metallic.GetUses()[2]].Get<Durin::MIR::FConstant>().Literal.X, .25f);
	EXPECT_TRUE(Built.IR.GetAttribute(EMaterialProperty::MP_WorldPositionOffset).bExpression);

	Blend->Alpha.UseConstant = false;
	const auto WithFallback = MIR::BuildSurface(Root);
	ASSERT_TRUE(WithFallback) << FormatMaterialProgramDiagnostics(WithFallback.Diagnostics);
	const auto& FallbackMetallic = WithFallback.IR.GetValues()[WithFallback.IR.GetAttribute(EMaterialProperty::MP_Metallic).ExpressionIndex];
	ASSERT_EQ(FallbackMetallic.Get<MIR::FOperator>().Op, MIR::EOperator::Lerp);
	EXPECT_EQ(WithFallback.IR.GetValues()[FallbackMetallic.GetUses()[2]].Get<Durin::MIR::FConstant>().Literal.X, 0.f);
	EXPECT_EQ(GetMaterialExpressionInputFallback(*Blend, 2), (std::vector{0.f}));

	B->BaseColor.OutputIndex = 1;
	EXPECT_FALSE(MIR::BuildSurface(Root));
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
	EXPECT_FALSE(MIR::BuildSurface(Root));
	Set->Attributes[0].Input = {Vector};
	EXPECT_TRUE(MIR::BuildSurface(Root));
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
	FMaterialRootInputs Roots;
	Roots.bUseMaterialAttributes = true;
	Roots.Attributes = {Set};
	const auto Build = [&] { return MIR::BuildSurface(Roots); };
	Scalar->Value = .75f;
	const auto Built = Build();
	ASSERT_TRUE(Built) << FormatMaterialProgramDiagnostics(Built.Diagnostics);
	const auto Roughness = Built.IR.GetAttribute(EMaterialProperty::MP_Roughness).ExpressionIndex;
	const auto Color = Built.IR.GetAttribute(EMaterialProperty::MP_BaseColor).ExpressionIndex;
	EXPECT_FLOAT_EQ(Built.IR.GetValues()[Roughness].Get<Durin::MIR::FConstant>().Literal.X, .75f);
	ASSERT_EQ(Built.IR.GetValues()[Color].Get<MIR::FComposite>().Op, MIR::EComposite::Splat3);
	EXPECT_EQ(Built.IR.GetValues()[Color].GetUses().front(), Roughness);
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
	auto* Scalar = NewObject<DMaterialExpressionScalarConstant>();
	const std::array<DMaterialExpression*, 5> Expressions{Call, Original, Set, Changed, Scalar};
	for (auto* Node : Expressions) Node->Id = FGuid::NewGuid();
	ASSERT_TRUE(Call->SetMaterialFunction(Wrapper));
	Original->Surface = Set->Surface = {Call};
	Changed->Surface = {Set};
	Original->AttributeIDs = Changed->AttributeIDs = {FMaterialAttributeDefinitionMap::GetID(Property)};
	Scalar->Value = .75f;
	Set->Attributes.emplace_back(Property, FMaterialExpressionInput{Scalar});
	const std::array Roots{FMaterialExpressionInput{Changed, int32(Property)}, FMaterialExpressionInput{Original, int32(Property)}};
	const auto Built = MIR::BuildGraph(Roots);
	ASSERT_TRUE(Built) << FormatMaterialProgramDiagnostics(Built.Diagnostics);
	EXPECT_FLOAT_EQ(Built.IR.GetValues()[Built.Roots[0]].Get<Durin::MIR::FConstant>().Literal.X, .75f);
	EXPECT_FLOAT_EQ(Built.IR.GetValues()[Built.Roots[1]].Get<Durin::MIR::FConstant>().Literal.X, .25f);
	Set->Attributes.front().Input = {};
	const auto Forwarded = MIR::BuildGraph(Roots);
	ASSERT_TRUE(Forwarded);
	EXPECT_EQ(Forwarded.Roots[0], Forwarded.Roots[1]);
}

TEST(FMaterialAttributeAuthoringTests, SetWithoutPrototypeUsesTheSameDefaultsAndAssignmentsAsMake)
{
	using namespace Durin;
	TStrongObjectPtr<DMaterialExpressionMakeMaterialAttributes> Make(NewObject<DMaterialExpressionMakeMaterialAttributes>());
	TStrongObjectPtr<DMaterialExpressionSetMaterialAttributes> Set(NewObject<DMaterialExpressionSetMaterialAttributes>());
	TStrongObjectPtr<DMaterialExpressionScalarConstant> Scalar(NewObject<DMaterialExpressionScalarConstant>());
	Make->Id = FGuid::NewGuid();
	Set->Id = FGuid::NewGuid();
	Scalar->Id = FGuid::NewGuid();
	Scalar->Value = .25f;
	Make->BaseColor = {Scalar.Get()};
	Set->Attributes.emplace_back(EMaterialProperty::MP_BaseColor, Make->BaseColor);
	Set->Attributes.emplace_back(EMaterialProperty::MP_Normal, FMaterialExpressionInput{});
	FMaterialRootInputs Root;
	Root.bUseMaterialAttributes = true;
	Root.Attributes = {Make.Get()};
	const auto Made = MIR::BuildSurface(Root);
	ASSERT_TRUE(Made) << FormatMaterialProgramDiagnostics(Made.Diagnostics);
	Root.Attributes = {Set.Get()};
	const auto Overridden = MIR::BuildSurface(Root);
	ASSERT_TRUE(Overridden) << FormatMaterialProgramDiagnostics(Overridden.Diagnostics);
	for (const auto* Module : {&Made.IR, &Overridden.IR})
	{
		const auto& Color = Module->GetAttribute(EMaterialProperty::MP_BaseColor);
		ASSERT_TRUE(Color.bExpression);
		const auto& Value = Module->GetValues().at(Color.ExpressionIndex);
		ASSERT_EQ(Value.Get<MIR::FComposite>().Op, MIR::EComposite::Splat3);
		EXPECT_EQ(Module->GetValues().at(Value.GetUses().front()).Get<MIR::FConstant>().Literal.X, .25f);
		const auto& Normal = Module->GetAttribute(EMaterialProperty::MP_Normal);
		const auto Default = Normal.bExpression
			? Module->GetValues().at(Normal.ExpressionIndex).Get<MIR::FConstant>().Literal : Normal.Literal;
		EXPECT_EQ(Default, (FMaterialProgramLiteral{0, 0, 1, 0}));
	}
	Set->Surface.OutputIndex = 1;
	EXPECT_FALSE(MIR::BuildSurface(Root));
}

TEST(FMaterialExpressionSemanticTests, SourcesAndConstantsCarryExplicitDetachedSemantics)
{
	using namespace Durin;
	TStrongObjectPtr<DMaterialExpressionWorldPosition> Position(NewObject<DMaterialExpressionWorldPosition>());
	TStrongObjectPtr<DMaterialExpressionVector3Constant> Constant(NewObject<DMaterialExpressionVector3Constant>());
	TStrongObjectPtr<DMaterialExpressionScalarConstant> Scale(NewObject<DMaterialExpressionScalarConstant>());
	TStrongObjectPtr<DMaterialExpressionMultiply> Product(NewObject<DMaterialExpressionMultiply>());
	Position->Id = FGuid::NewGuid(); Constant->Id = FGuid::NewGuid(); Scale->Id = FGuid::NewGuid(); Product->Id = FGuid::NewGuid();
	Scale->Value = 2;
	Product->A = {Position.Get()}; Product->B = {Scale.Get()};
	const std::array Roots{FMaterialExpressionInput{Position.Get()}, FMaterialExpressionInput{Constant.Get()},
		FMaterialExpressionInput{Product.Get()}};
	const auto Built = MIR::BuildGraph(Roots);
	ASSERT_TRUE(Built);
	EXPECT_EQ(Built.IR.GetValues()[Built.Roots[0]].GetSemantics(),
		(FMaterialValueSemantics{EMaterialProgramValueType::Float3, EMaterialEvaluationStage::Both}));
	EXPECT_EQ(Built.IR.GetValues()[Built.Roots[1]].GetSemantics(),
		(FMaterialValueSemantics{EMaterialProgramValueType::Float3, EMaterialEvaluationStage::Both}));
	EXPECT_EQ(Built.IR.GetValues()[Built.Roots[2]].GetSemantics(),
		Built.IR.GetValues()[Built.Roots[0]].GetSemantics());

	auto* Splat = NewObject<DMaterialExpressionSplat3>();
	Splat->Id = FGuid::NewGuid();
	Splat->Input.Connection = {Scale.Get()};
	Product->B = {Splat};
	const auto Explicit = MIR::BuildGraph(Roots);
	ASSERT_TRUE(Explicit);
	const auto CheckScale = [](const MIR::FBuildResult& Graph) {
		const auto& Values = Graph.IR.GetValues();
		const auto& Multiply = Values.at(Graph.Roots.at(2));
		ASSERT_EQ(Multiply.Get<MIR::FOperator>().Op, MIR::EOperator::Multiply);
		ASSERT_EQ(Multiply.GetUses().size(), 2u);
		EXPECT_EQ(Multiply.GetUses()[0], Graph.Roots[0]);
		const auto& Scale = Values.at(Multiply.GetUses()[1]);
		ASSERT_EQ(Scale.Get<MIR::FComposite>().Op, MIR::EComposite::Splat3);
		EXPECT_EQ(Values.at(Scale.GetUses().front()).Get<MIR::FConstant>().Literal.X, 2.f);
	};
	CheckScale(Built);
	CheckScale(Explicit);

	Product->B = {};
	Product->ConstB = Scale->Value;
	const auto Inline = MIR::BuildGraph(Roots);
	ASSERT_TRUE(Inline);
	CheckScale(Inline);
}

TEST(FMaterialExpressionSemanticTests, ScalarPinsSelectTheFirstLaneButNormalInputsRequireFloat3)
{
	using namespace Durin;
	auto* Vector = NewObject<DMaterialExpressionVector4Constant>();
	auto* Splat = NewObject<DMaterialExpressionSplat3>();
	auto* Blend = NewObject<DMaterialExpressionBlendNormalsRNM>();
	const std::array<DMaterialExpression*, 3> Expressions{Vector, Splat, Blend};
	for (auto* Node : Expressions) Node->Id = FGuid::NewGuid();
	Splat->Input.Connection = {Vector};
	Blend->Base.Connection = {Splat};
	const std::array Roots{FMaterialExpressionInput{Blend}};
	const auto Built = MIR::BuildGraph(Roots);
	ASSERT_TRUE(Built) << FormatMaterialProgramDiagnostics(Built.Diagnostics);
	const auto& Expanded = Built.IR.GetValues()[Built.IR.GetValues()[Built.Roots.front()].GetUses()[0]];
	ASSERT_EQ(Expanded.Get<MIR::FComposite>().Op, MIR::EComposite::Splat3);
	const auto& Scalar = Built.IR.GetValues()[Expanded.GetUses()[0]];
	ASSERT_TRUE((Scalar.As<MIR::FSwizzle>() != nullptr));
	EXPECT_EQ(Scalar.Get<Durin::MIR::FSwizzle>().Components[0], 0);
	Splat->Input.Constant = {1, 2};
	EXPECT_FALSE(MIR::BuildGraph(Roots));
	Splat->Input.Constant = {0};
	Blend->Base.Connection = {Vector};
	EXPECT_FALSE(MIR::BuildGraph(Roots));
}

TEST(FMaterialExpressionSemanticTests, NormalCompositionAcceptsPlainFloat3Constants)
{
	using namespace Durin;
	TStrongObjectPtr<DMaterialExpressionBlendNormalsRNM> Blend(NewObject<DMaterialExpressionBlendNormalsRNM>());
	Blend->Id = FGuid::NewGuid();
	Blend->Base.SetConstant({0, 0, 1}); Blend->Detail.SetConstant({0, 0, 1});
	const auto Built = MIR::BuildGraph(std::array{FMaterialExpressionInput{Blend.Get()}});
	ASSERT_TRUE(Built) << FormatMaterialProgramDiagnostics(Built.Diagnostics);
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
	const auto Built = MIR::BuildGraph(std::array{FMaterialExpressionInput{Call.Get(), 0, Output->Port.Id}});
	ASSERT_TRUE(Built) << FormatMaterialProgramDiagnostics(Built.Diagnostics);
}

TEST(FMaterialExpressionTests, SnapshotFailureHasNoPayloadAndCanBeRetried)
{
	using namespace Durin;
	static_assert(!std::is_convertible_v<FMaterialCompilerSnapshotResult, bool>);
	EXPECT_FALSE(FMaterialCompilerSnapshotResult{});
	FScopedOfflinePreparation Offline;
	TStrongObjectPtr<DMaterialInstanceConstant> Instance(NewObject<DMaterialInstanceConstant>());
	auto Capture = SnapshotMaterialCompilerInput(*Instance, {});
	ASSERT_FALSE(Capture);
	EXPECT_FALSE(Capture.Snapshot.has_value());
	ASSERT_FALSE(Capture.Diagnostics.empty());
	EXPECT_EQ(Capture.Diagnostics.front().Message, "Material has no typed expression owner.");
	TStrongObjectPtr<DMaterial> Root(NewObject<DMaterial>());
	Root->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	ASSERT_TRUE(Instance->SetParentEditorOnly(Root.Get()));
	Capture = SnapshotMaterialCompilerInput(*Instance, {});
	ASSERT_TRUE(Capture);
	EXPECT_TRUE(Capture.Diagnostics.empty());
	EXPECT_TRUE(Capture.Snapshot->FunctionOwners.empty());
	EXPECT_EQ(Capture.Snapshot->Input.StaticProperties, Instance->GetStaticProperties());
}

TEST(FMaterialExpressionTests, TypedSnapshotIsDetachedFromCopiedInputsAndLaterEdits)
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
	FMaterialCompilerEnvironment Environment;

	const auto CompilerEnvironmentResult = BuildDefaultMaterialCompilerEnvironment(Environment);
	ASSERT_TRUE(CompilerEnvironmentResult) << CompilerEnvironmentResult.error();
	auto InitialCapture = SnapshotMaterialCompilerInput(*Material, Environment);
	ASSERT_TRUE(InitialCapture);
	auto& Initial = InitialCapture.Snapshot->Input;
	const auto Before = Durin::Testing::TranslateMaterial(Initial);
	ASSERT_TRUE(Before);
	// Mutating a copied compiler input cannot affect either the owner or the original snapshot.
	auto Detached = Initial;
	Detached.IR = {};
	EXPECT_TRUE(Detached.IR.GetValues().empty());
	EXPECT_FALSE(Initial.IR.GetValues().empty());
	auto SnapshotCapture = SnapshotMaterialCompilerInput(*Material, Environment);
	ASSERT_TRUE(SnapshotCapture);
	auto& Snapshot = SnapshotCapture.Snapshot->Input;
	const auto Direct = Durin::Testing::TranslateMaterial(Snapshot);
	ASSERT_TRUE(Direct);
	EXPECT_EQ(Direct.Identity, Before.Identity);
	EXPECT_EQ(Direct.UniformExpressionSet.Layout, Before.UniformExpressionSet.Layout);
	const auto RoughnessValue = [](const MIR::FModule& Module) {
		const auto& Root = Module.GetAttribute(EMaterialProperty::MP_Roughness);
		return Module.GetValues().at(Root.ExpressionIndex).Get<MIR::FConstant>().Literal.X;
	};
	const auto Captured = RoughnessValue(Snapshot.IR);
	auto* Owned = Cast<DMaterialExpressionScalarConstant>(Material->GetExpressionCollection().Expressions[1].Get());
	Owned->Value = .125f;
	EXPECT_EQ(RoughnessValue(Snapshot.IR), Captured);
	auto ChangedCapture = SnapshotMaterialCompilerInput(*Material, Environment);
	ASSERT_TRUE(ChangedCapture);
	auto& Changed = ChangedCapture.Snapshot->Input;
	EXPECT_NE(RoughnessValue(Changed.IR), Captured);
	EXPECT_EQ(RoughnessValue(Changed.IR), .125f);
	Owned->Value = std::numeric_limits<float>::infinity();
	auto FailedCapture = SnapshotMaterialCompilerInput(*Material, Environment);
	EXPECT_FALSE(FailedCapture);
	EXPECT_FALSE(FailedCapture.Snapshot.has_value());
	ASSERT_FALSE(FailedCapture.Diagnostics.empty());
	FailedCapture.Diagnostics.clear();
	EXPECT_FALSE(FailedCapture);
	EXPECT_EQ(RoughnessValue(Changed.IR), .125f);
}

TEST(FMaterialExpressionTests, SurfaceBuildFollowsActiveRoots)
{
	using namespace Durin;
	TStrongObjectPtr<DMaterialExpressionScalarConstant> Constant(NewObject<DMaterialExpressionScalarConstant>());
	Constant->Id = {1, 2, 3, 4}; Constant->Value = std::numeric_limits<float>::infinity();
	FMaterialRootInputs Outputs;
	EXPECT_TRUE(MIR::BuildSurface(Outputs));
	Outputs.Get(EMaterialProperty::MP_Roughness) = {Constant.Get()};
	EXPECT_FALSE(MIR::BuildSurface(Outputs));
	Outputs.bUseMaterialAttributes = true;
	EXPECT_TRUE(MIR::BuildSurface(Outputs));
	Constant->Value = .5f;
	FMaterialRootInputs Wrong;
	Wrong.Get(EMaterialProperty::MP_BaseColor) = {Constant.Get()};
	const auto BroadcastResult = MIR::BuildSurface(Wrong);
	ASSERT_TRUE(BroadcastResult);
	const auto& Color = BroadcastResult.IR.GetValues()[BroadcastResult.IR.GetAttribute(EMaterialProperty::MP_BaseColor).ExpressionIndex];
	EXPECT_EQ(Color.Get<MIR::FComposite>().Op, MIR::EComposite::Splat3);
	EXPECT_EQ(Color.ResultType, EMaterialProgramValueType::Float3);
	Wrong.Get(EMaterialProperty::MP_BaseColor).Connection = {}; Wrong.Get(EMaterialProperty::MP_Roughness).SetConstant({std::numeric_limits<float>::quiet_NaN()});
	EXPECT_FALSE(MIR::BuildSurface(Wrong));
}

TEST(FMaterialExpressionTests, MaterialPersistsTypedOutputsAndOwnedParameterDefaults)
{
	std::optional<Durin::UnifiedError::FError> LoadedError;
	using namespace Durin;
	FScopedOfflinePreparation Offline;
	const auto Root = Testing::CreateTestFixtureDirectory("OwnedMaterialExpressions");
	const std::array Mounts{FMountPoint{.VirtualRoot = "/OwnedMaterials/", .Owner = EMountOwner::Test,
		.Root = Root, .bAutoScan = true, .bContentWritable = true}};
	Testing::FScopedMountRegistryFixture Registry(Mounts);
	ASSERT_TRUE(Registry.IsValid()); ASSERT_TRUE(RefreshAssetRegistry());
	FPackagePath Path; ASSERT_TRUE(FPackagePath::TryCreate("/OwnedMaterials/Material", Path));
	DMaterial* Material = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Material));
	TStrongObjectPtr<DMaterialExpressionVector4Parameter> Parameter(NewObject<DMaterialExpressionVector4Parameter>(Durin::GetTransientPackage(), "Color"));
	Parameter->Id = {1, 2, 3, 4}; Parameter->Metadata.Id = {5, 6, 7, 8}; Parameter->Metadata.Name = "Color";
	Parameter->DefaultValue = {.2, .3, .4, 0};
	const auto ParameterId = Parameter->Metadata.Id;
	TStrongObjectPtr<DMaterialExpressionComponentMask> Mask(NewObject<DMaterialExpressionComponentMask>());
	Mask->Id = FGuid::NewGuid(); Mask->Input = {Parameter.Get(), 5}; Mask->SetChannels({true, true, true, false});
	const std::array<DMaterialExpression*, 2> Expressions{Parameter.Get(), Mask.Get()};
	FMaterialRootInputs Outputs;
	Outputs.Get(EMaterialProperty::MP_BaseColor) = {Mask.Get()}; Outputs.Get(EMaterialProperty::MP_Roughness).SetConstant({.375f});
	ASSERT_TRUE(Material->SetMaterialExpressions(Expressions, Outputs));
	EXPECT_EQ(DMaterial::StaticClass()->FindPropertyByName("Program"), nullptr);
	EXPECT_EQ(DMaterial::StaticClass()->FindPropertyByName("FunctionCalls"), nullptr);
	ASSERT_EQ(Material->GetExpressionCollection().Expressions.size(), Expressions.size());
	EXPECT_NE(Material->GetExpressionCollection().Expressions[0].Get(), Parameter.Get());
	Parameter->DefaultValue = {.9, .9, .9, 0};
	const auto Applied = Material->GetExpressionCollection().Expressions;
	const auto AuthoredRevision = Material->GetMaterialProgramRevision();
	auto BrokenOutputs = Outputs; BrokenOutputs.Get(EMaterialProperty::MP_Normal) = {NewObject<DMaterialExpressionScalarConstant>()};
	EXPECT_FALSE(Material->SetMaterialExpressions(Expressions, BrokenOutputs));
	EXPECT_EQ(Material->GetExpressionCollection().Expressions, Applied);
	EXPECT_EQ(Material->GetMaterialProgramRevision(), AuthoredRevision);
	ASSERT_TRUE(Material->SetParameterValueByInfo({.Name = Parameter->Metadata.Name}, FMaterialParameterValue::MakeVector4({.6, .7, .8, 0})));
	const auto* Owned = Cast<DMaterialExpressionVector4Parameter>(Applied[0].Get());
	ASSERT_NE(Owned, nullptr); EXPECT_EQ(Owned->DefaultValue, FVector4(.6, .7, .8, 0));
	auto Saved = SavePackageDetailed(Material->GetPackage());
	ASSERT_TRUE(Saved) << (Saved.Error ? Saved.Error->ToString() : std::string{});
	ASSERT_TRUE(UnloadPackage(Path)); CollectGarbage(Durin::EObjectFlags::Standalone); Material = nullptr;
	const auto Loaded = LoadObject<DMaterial>(Testing::MakePackageLeafAssetObjectPathForTests(Path), &LoadedError);
	Material = Loaded;
	ASSERT_TRUE(Loaded) << (LoadedError ? LoadedError->ToString() : "");
	EXPECT_EQ(CaptureMaterialOutputBindings(*Material), CaptureMaterialOutputBindings(Outputs));
	ASSERT_EQ(GDObjectArray.GetObjectsWithOuter(Material, EObjectQueryScope::LiveOnly).size(), Expressions.size() + 1);
	Owned = Cast<DMaterialExpressionVector4Parameter>(Material->GetExpressionCollection().Expressions[0].Get());
	ASSERT_NE(Owned, nullptr); EXPECT_EQ(Owned->DefaultValue, FVector4(.6, .7, .8, 0));
	ASSERT_NE(Material->FindParameterDefinition(ParameterId), nullptr);
	EXPECT_EQ(Material->FindParameterDefinition(ParameterId)->Value.GetVector4(), Owned->DefaultValue);
	TStrongObjectPtr<DMaterial> Duplicate(Cast<DMaterial>(DuplicateObject(Material, Durin::GetTransientPackage(), "IndependentMaterial").value()));
	ASSERT_TRUE(Duplicate);
	EXPECT_EQ(CaptureMaterialOutputBindings(*Duplicate), CaptureMaterialOutputBindings(Outputs));
	ASSERT_EQ(Duplicate->GetExpressionCollection().Expressions.size(), Expressions.size());
	EXPECT_NE(Duplicate->GetExpressionCollection().Expressions[0].Get(), Owned);
	EXPECT_EQ(Duplicate->GetExpressionCollection().Expressions[0]->GetOuter(), Duplicate.Get());
	ASSERT_TRUE(Material->ValidateLoadedObjectGraph({}));
	TStrongObjectPtr<DMaterialExpressionScalarConstant> Orphan(NewObject<DMaterialExpressionScalarConstant>(Material, "Orphan"));
	const auto Rejected = Material->ValidateLoadedObjectGraph({});
	EXPECT_EQ(Rejected.error().Code, EObjectValidationError::ModuleRejected);
	const auto Cause = std::dynamic_pointer_cast<const FMaterialObjectValidationCause>(Rejected.error().Cause);
	ASSERT_TRUE(Cause);
	EXPECT_EQ(Cause->Format(), "Owner contains an abandoned expression child outside its collection.");
	ObjectPackage::FLinkerTables Linker;
	const auto Captured = FSavePackageContext{}.Capture(Material->GetPackage(), Linker);
	ASSERT_FALSE(Captured);
	Orphan->SetOuterPrivate(GetTransientPackage());
	ASSERT_TRUE(UnloadPackage(Path)); CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialExpressionTests, MaterialCanReplaceItsOwnExpressionsAndClearOwnedChildren)
{
	using namespace Durin;
	FScopedOfflinePreparation Offline;
	TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	TStrongObjectPtr<DMaterialExpressionScalarConstant> Source(NewObject<DMaterialExpressionScalarConstant>(Durin::GetTransientPackage(), "Roughness"));
	Source->Id = {1, 2, 3, 4}; Source->Value = .75f;
	FMaterialRootInputs Outputs;
	Outputs.Get(EMaterialProperty::MP_Roughness) = {Source.Get()};
	const std::array<DMaterialExpression*, 1> Initial{Source.Get()};
	ASSERT_TRUE(Material->SetMaterialExpressions(Initial, Outputs));
	TStrongObjectPtr<DMaterialExpression> Previous(Material->GetExpressionCollection().Expressions[0].Get());
	const FGuid PreviousId = Previous->Id;
	bool bObservedRetirement = false;
	FObjectReferencePurgeRegistration Observer([&](DObject& Object) {
		if (&Object == Previous.Get())
		{
			bObservedRetirement = true;
			EXPECT_EQ(Object.GetOuter(), GetTransientPackage());
		}
	});
	const std::array<DMaterialExpression*, 1> Existing{Previous.Get()};
	ASSERT_TRUE(Material->SetMaterialExpressions(Existing, Material->CaptureRootInputs()));
	TStrongObjectPtr<DMaterialExpression> Current(Material->GetExpressionCollection().Expressions[0].Get());
	ASSERT_TRUE(Current.IsValid());
	EXPECT_TRUE(bObservedRetirement);
	EXPECT_TRUE(Previous.IsValid());
	EXPECT_FALSE(IsValid(Previous.Get()));
	EXPECT_NE(Current.Get(), Previous.Get());
	EXPECT_EQ(Current->Id, PreviousId);
	EXPECT_EQ(Current->GetOuter(), Material.Get());
	EXPECT_EQ(Cast<DMaterialExpressionScalarConstant>(Current.Get())->Value, .75f);
	ASSERT_TRUE(Material->ValidateLoadedObjectGraph({}));
	ASSERT_TRUE(Material->SetMaterialExpressions({}, {}));
	EXPECT_TRUE(Material->GetExpressionCollection().Expressions.empty());
	EXPECT_TRUE(Current.IsValid());
	EXPECT_FALSE(IsValid(Current.Get()));
	EXPECT_EQ(GDObjectArray.GetObjectsWithOuter(Material.Get(), EObjectQueryScope::IncludeUnpublished, true),
		(std::vector<DObject*>{Material->GetEditorOnlyData()}));
	ASSERT_TRUE(Material->ValidateLoadedObjectGraph({}));
}

TEST(FMaterialExpressionTests, FunctionPersistsOnlyOwnedExpressionsAndAppliesIndependentCopies)
{
	using namespace Durin;
	FScopedOfflinePreparation Offline;
	const auto Root = Testing::CreateTestFixtureDirectory("OwnedFunctionExpressions");
	const std::array Mounts{FMountPoint{.VirtualRoot = "/OwnedFunctions/", .Owner = EMountOwner::Test,
		.Root = Root, .bAutoScan = true, .bContentWritable = true}};
	Testing::FScopedMountRegistryFixture Registry(Mounts);
	ASSERT_TRUE(Registry.IsValid()); ASSERT_TRUE(RefreshAssetRegistry());
	FPackagePath Path; ASSERT_TRUE(FPackagePath::TryCreate("/OwnedFunctions/Function", Path));
	DMaterialFunction* Function = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Function));
	const auto Previous = Function->GetExpressionCollection().Expressions;
	ASSERT_EQ(Previous.size(), 2u);
	TStrongObjectPtr<DObject> Working(NewObject<DObject>());
	auto* Constant = NewObject<DMaterialExpressionVector2Constant>(Working.Get(), "Constant");
	auto* Output = NewObject<DMaterialExpressionFunctionOutput>(Working.Get(), "Output");
	Constant->Id = {1, 2, 3, 1}; Constant->Value = {.2, .4};
	Output->Id = {1, 2, 3, 2};
	Output->Port = {.Id = {4, 5, 6, 7}, .Type = EMaterialProgramValueType::Float2, .Name = "Value"};
	Output->Source = {Constant};
	const auto OutputPortId = Output->Port.Id;
	const std::array<DMaterialExpression*, 2> Expressions{Constant, Output};
	ASSERT_TRUE(Function->SetFunctionExpressions(Expressions));
	EXPECT_EQ(DMaterialFunction::StaticClass()->FindPropertyByName("Graph"), nullptr);
	for (const auto& PreviousExpression : Previous)
	{
		EXPECT_TRUE(PreviousExpression->IsGarbage());
		EXPECT_NE(PreviousExpression->GetPackage(), Function->GetPackage());
	}
	const auto CheckChildren = [](const DMaterialFunction& Owner) {
		const auto Children = GDObjectArray.GetObjectsWithOuter(&Owner, EObjectQueryScope::LiveOnly);
		ASSERT_EQ(Children.size(), 3u);
		EXPECT_TRUE(std::ranges::contains(Children, Owner.GetEditorOnlyData()));
		for (const auto& Node : Owner.GetExpressionCollection().Expressions)
			EXPECT_TRUE(std::ranges::contains(Children, Node.Get()));
	};
	ASSERT_NO_FATAL_FAILURE(CheckChildren(*Function));
	Constant->Value.x = .9;
	const auto* Owned = Cast<DMaterialExpressionVector2Constant>(Function->GetExpressionCollection().Expressions[0].Get());
	ASSERT_NE(Owned, nullptr); EXPECT_EQ(Owned->Value.x, .2);
	ASSERT_TRUE(Function->SetFunctionPresentation({.Nodes = {{Constant->Id, 30, 40, "Retained value"}}}));
	ASSERT_TRUE(Function->SetFunctionPresentation({.Nodes = {{Constant->Id, 30, 40}}}));
	EXPECT_TRUE(Function->GetFunctionPresentation().Nodes[0].DisplayName.empty());
	ASSERT_TRUE(Function->SetFunctionPresentation({.Nodes = {{Constant->Id, 30, 40, "Retained value"}}}));
	EXPECT_EQ(Function->GetFunctionPresentation().Nodes[0].DisplayName, "Retained value");
	const auto PersistedValue = Cast<DMaterialExpressionVector2Constant>(Function->GetExpressionCollection().Expressions[0].Get())->Value;
	auto Saved = SavePackageDetailed(Function->GetPackage());
	ASSERT_TRUE(Saved) << (Saved.Error ? Saved.Error->ToString() : std::string{});
	ASSERT_TRUE(UnloadPackage(Path)); CollectGarbage(Durin::EObjectFlags::Standalone); Function = nullptr;
	{
		auto LoadedValue = LoadObject<DMaterialFunction>(Testing::MakePackageLeafAssetObjectPathForTests(Path), Durin::EObjectLoadFlags::NoWarn);
		Function = LoadedValue;
		ASSERT_TRUE(LoadedValue);
	}
	ASSERT_EQ(Function->GetExpressionCollection().Expressions.size(), 2u);
	EXPECT_EQ(Function->GetFunctionPresentation().Nodes[0].DisplayName, "Retained value");
	ASSERT_NO_FATAL_FAILURE(CheckChildren(*Function));
	Owned = Cast<DMaterialExpressionVector2Constant>(Function->GetExpressionCollection().Expressions[0].Get());
	ASSERT_NE(Owned, nullptr); EXPECT_EQ(Owned->Value, PersistedValue);
	TStrongObjectPtr<DMaterialFunction> Duplicate(Cast<DMaterialFunction>(DuplicateObject(Function, Durin::GetTransientPackage(), "IndependentFunction").value()));
	ASSERT_TRUE(Duplicate);
	EXPECT_NE(Duplicate->GetExpressionCollection().Expressions[0].Get(), Function->GetExpressionCollection().Expressions[0].Get());
	EXPECT_EQ(Duplicate->GetFunctionSignature(), Function->GetFunctionSignature());
	EXPECT_EQ(Duplicate->GetFunctionPresentation().Nodes, Function->GetFunctionPresentation().Nodes);
	const auto& OriginalExpressions = Function->GetExpressionCollection().Expressions;
	const auto& DuplicateExpressions = Duplicate->GetExpressionCollection().Expressions;
	ASSERT_EQ(OriginalExpressions.size(), DuplicateExpressions.size());
	for (size_t Index = 0; Index < OriginalExpressions.size(); ++Index)
	{
		ASSERT_EQ(OriginalExpressions[Index]->GetClass(), DuplicateExpressions[Index]->GetClass());
		EXPECT_TRUE(HaveSameMaterialExpressionFields(*OriginalExpressions[Index], *DuplicateExpressions[Index]));
	}
	const auto CheckOutput = [](const auto& Nodes) {
		const auto* OutputNode = Cast<DMaterialExpressionFunctionOutput>(Nodes[1].Get());
		ASSERT_TRUE(OutputNode);
		EXPECT_EQ(OutputNode->GetInput(0), &OutputNode->Source);
		EXPECT_EQ(OutputNode->Source.Expression.Get(), Nodes[0].Get());
	};
	ASSERT_NO_FATAL_FAILURE(CheckOutput(OriginalExpressions));
	ASSERT_NO_FATAL_FAILURE(CheckOutput(DuplicateExpressions));
	TStrongObjectPtr<DMaterialExpressionFunctionCall> Call(NewObject<DMaterialExpressionFunctionCall>());
	Call->Id = {8, 9, 10, 11};
	ASSERT_TRUE(Call->SetMaterialFunction(Function));
	const std::array Roots{FMaterialExpressionInput{Call.Get(), 0, OutputPortId}};
	const auto Built = MIR::BuildGraph(Roots);
	ASSERT_TRUE(Built);
	EXPECT_EQ(Built.IR.GetValues()[Built.Roots[0]].Get<Durin::MIR::FConstant>().Literal, (FMaterialProgramLiteral{.2f, .4f}));
	Call.Reset();
	ASSERT_TRUE(UnloadPackage(Path)); CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialExpressionTests, FunctionRejectsInvalidCandidatesAndUncollectedChildren)
{
	using namespace Durin;
	FScopedOfflinePreparation Offline;
	TStrongObjectPtr<DMaterialFunction> Function(NewObject<DMaterialFunction>());
	const auto Before = Function->GetFunctionSignature();
	const auto BeforeChildren = Function->GetExpressionCollection().Expressions;
	const auto Revision = Function->GetFunctionRevision();
	TStrongObjectPtr<DMaterialExpressionFunctionOutput> Output(NewObject<DMaterialExpressionFunctionOutput>());
	Output->Id = {1, 2, 3, 4}; Output->Port = Before.Outputs.front();
	Output->Source = {Output.Get()};
	const std::array<DMaterialExpression*, 1> Invalid{Output.Get()};
	EXPECT_FALSE(Function->SetFunctionExpressions(Invalid));
	EXPECT_EQ(Function->GetFunctionSignature(), Before);
	EXPECT_EQ(Function->GetExpressionCollection().Expressions, BeforeChildren);
	EXPECT_EQ(Function->GetFunctionRevision(), Revision);
	ASSERT_TRUE(Function->ValidateLoadedObjectGraph({}));
	TStrongObjectPtr<DMaterialExpressionScalarConstant> Orphan(NewObject<DMaterialExpressionScalarConstant>(Function.Get(), "Uncollected"));
	Orphan->Id = {5, 6, 7, 8};
	const auto Rejected = Function->ValidateLoadedObjectGraph({});
	EXPECT_EQ(Rejected.error().Code, EObjectValidationError::ModuleRejected);
	const auto Cause = std::dynamic_pointer_cast<const FMaterialObjectValidationCause>(Rejected.error().Cause);
	ASSERT_TRUE(Cause);
	EXPECT_EQ(Cause->Format(), "Owner contains an abandoned expression child outside its collection.");
	Orphan->SetOuterPrivate(GetTransientPackage());
	ASSERT_TRUE(Function->ValidateLoadedObjectGraph({}));
	BeforeChildren[0]->SetOuterPrivate(Orphan.Get());
	EXPECT_FALSE(Function->ValidateLoadedObjectGraph({}));
	BeforeChildren[0]->SetOuterPrivate(Function.Get());
	ASSERT_TRUE(Function->ValidateLoadedObjectGraph({}));
}

TEST(FMaterialExpressionTests, FunctionCustomOutputsAreNeitherMaterialRootsNorValues)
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
	const auto Capture = SnapshotMaterialCompilerInput(*Material, {});
	ASSERT_TRUE(Capture) << FormatMaterialProgramDiagnostics(Capture.Diagnostics);
	EXPECT_TRUE(Capture.Snapshot->Input.IR.GetCustomOutputRoots().empty());

	Output->Source = {Water};
	ASSERT_TRUE(Function->SetFunctionExpressions(Body));
	const auto Invalid = MIR::BuildGraph(std::array{FMaterialExpressionInput{Call}});
	EXPECT_FALSE(Invalid);
	EXPECT_TRUE(Invalid.IR.GetCustomOutputRoots().empty());
}

TEST(FMaterialExpressionTests, BuildFunctionInvocationsBindGuidPortsAndRetainIndependentDefaults)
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
	const auto Built = MIR::BuildGraph(Roots);
	ASSERT_TRUE(Built);
	ASSERT_EQ(Built.Roots.size(), 3u);
	EXPECT_FLOAT_EQ(Built.IR.GetValues()[Built.Roots[0]].Get<Durin::MIR::FConstant>().Literal.X, .5f);
	EXPECT_EQ(Built.IR.GetValues()[Built.Roots[1]].Get<MIR::FOperator>().Op, MIR::EOperator::Add);
	EXPECT_FLOAT_EQ(Built.IR.GetValues()[Built.Roots[2]].Get<Durin::MIR::FConstant>().Literal.X, .75f);
	const auto CallAOutput = Built.Roots[1];
	EXPECT_EQ(Built.IR.GetValues()[CallAOutput].GetUses().front(), Built.Roots[0]);
	const std::array RepeatedRoots{Roots[1], Roots[2], Roots[1], Roots[0]};
	const auto Repeated = MIR::BuildGraph(RepeatedRoots);
	ASSERT_TRUE(Repeated);
	EXPECT_EQ(Repeated.Roots[0], Repeated.Roots[2]);
	// Moving terminals does not change the public signature.
	const auto Signature = Function->GetFunctionSignature();
	ASSERT_TRUE(Function->SetFunctionExpressions(std::array<DMaterialExpression*, 4>{OutputA, Input, OutputB, Add}));
	EXPECT_EQ(Function->GetFunctionSignature(), Signature);
	const auto Replaced = MIR::BuildGraph(Roots);
	ASSERT_TRUE(Replaced);
	EXPECT_FLOAT_EQ(Replaced.IR.GetValues()[Replaced.Roots[0]].Get<Durin::MIR::FConstant>().Literal.X, .5f);
	EXPECT_EQ(Replaced.IR.GetValues()[Replaced.Roots[1]].Get<MIR::FOperator>().Op, MIR::EOperator::Add);
	*CallA->GetInput(0) = Roots[2];
	const auto Chained = MIR::BuildGraph(Roots);
	ASSERT_TRUE(Chained);
	EXPECT_FLOAT_EQ(Chained.IR.GetValues()[Chained.Roots[0]].Get<Durin::MIR::FConstant>().Literal.X, .75f);
	CallA->FunctionOutputs[1].ExpectedType = EMaterialProgramValueType::Float3;
	EXPECT_TRUE(MIR::BuildGraph(std::span(Roots).first(1)));
	const auto Stale = MIR::BuildGraph(Roots);
	ASSERT_FALSE(Stale);
	ASSERT_FALSE(Stale.Diagnostics.empty());
	EXPECT_EQ(Stale.Diagnostics.front().NodeId, CallA->Id);
	CallA->FunctionOutputs[1].ExpectedType = EMaterialProgramValueType::Float;
	*CallA->GetInput(0) = {};
	const auto Disconnected = MIR::BuildGraph(Roots);
	ASSERT_TRUE(Disconnected);
	EXPECT_FLOAT_EQ(Disconnected.IR.GetValues()[Disconnected.Roots[0]].Get<Durin::MIR::FConstant>().Literal.X, .75f);
	EXPECT_FLOAT_EQ(Built.IR.GetValues()[Built.Roots[0]].Get<Durin::MIR::FConstant>().Literal.X, .5f);
	Input->Port.Default = {};
	Add->A = {};
	ASSERT_TRUE(Function->SetFunctionExpressions(Body));
	const std::array Independent{Roots[1]};
	EXPECT_TRUE(MIR::BuildGraph(Independent));
	EXPECT_FALSE(MIR::BuildGraph(Roots));
	*CallA->GetInput(0) = {CallA.Get(), 0, OutputA->Port.Id};
	EXPECT_TRUE(MIR::BuildGraph(Independent));
	EXPECT_FALSE(MIR::BuildGraph(Roots));

	// Chained calls use distinct invocations but share the traversal depth budget.
	FMaterialExpressionInput Link{Constant.Get()};
	for (uint32 Index = 0; Index < MaterialProgramMaxDepth; ++Index)
	{
		auto* Next = NewObject<DMaterialExpressionFunctionCall>();
		Next->Id = FGuid::NewGuid();
		ASSERT_TRUE(Next->SetMaterialFunction(Function.Get()));
		*Next->GetInput(0) = Link;
		Link = {Next, 0, OutputA->Port.Id};
	}
	const auto Deep = MIR::BuildGraph(std::array{Link});
	ASSERT_FALSE(Deep);
	ASSERT_FALSE(Deep.Diagnostics.empty());
	EXPECT_NE(Deep.Diagnostics.front().Message.find("traversal depth"), std::string::npos);
}

TEST(FMaterialExpressionTests, ExpansionRejectsAnOversizedFunctionPath)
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
	const auto Built = MIR::BuildGraph(std::array{FMaterialExpressionInput{Call}});
	ASSERT_FALSE(Built);
	ASSERT_FALSE(Built.Diagnostics.empty());
	EXPECT_EQ(Built.Diagnostics.front().Message, "Function asset path exceeds the string bound.");
}

TEST(FMaterialExpressionTests, NestedTextureCallsRequireBindingsAndRejectRecursion)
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
	const std::array Roots{FMaterialExpressionInput{Sample.Get()}};
	const auto Missing = MIR::BuildGraph(Roots);
	ASSERT_FALSE(Missing);
	ASSERT_FALSE(Missing.Diagnostics.empty());
	EXPECT_EQ(Missing.Diagnostics.front().NodeId, Nested->Id);
	ASSERT_TRUE(Nested->SetMaterialFunction(Outer.Get()));
	OuterOutput->Source = {Nested, 0, OuterOutput->Port.Id};
	ASSERT_TRUE(Outer->SetFunctionExpressions(OuterBody));
	const auto Recursive = MIR::BuildGraph(Roots);
	EXPECT_FALSE(Recursive); EXPECT_TRUE(Recursive.IR.GetValues().empty());
	ASSERT_FALSE(Recursive.Diagnostics.empty());
}

TEST(FMaterialExpressionTests, NormalRGBSamplingInFunctionsFollowsResourceUsage)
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
	const std::array Roots{FMaterialExpressionInput{Call.Get(), 0, Output->Port.Id}};
	const auto Color = MIR::BuildGraph(Roots);
	ASSERT_TRUE(Color);
	EXPECT_TRUE((Color.IR.GetValues()[Color.Roots[0]].As<MIR::FSwizzle>() != nullptr));
	Texture->TextureUsage = ETextureUsage::Normal;
	const auto Normal = MIR::BuildGraph(Roots);
	ASSERT_TRUE(Normal);
	EXPECT_EQ(Normal.IR.GetValues()[Normal.Roots[0]].Get<MIR::FOperator>().Op, MIR::EOperator::DecodeNormalRG);
	EXPECT_EQ(std::ranges::count_if(Normal.IR.GetValues().View(), [](const MIR::FValue& Node) {
		const auto* Value = Node.As<MIR::FTextureRead>();
		return Value && Value->Op == MIR::ETexture::TextureSample2D;
	}), 1);
	*Call->GetInput(0) = {};
	EXPECT_FALSE(MIR::BuildGraph(Roots));
}

TEST(FMaterialExpressionTests, FunctionPortsUseValidCast)
{
	using namespace Durin;
	FScopedOfflinePreparation Offline;
	using Type = EMaterialProgramValueType;
	for (const auto Width : {Type::Float2, Type::Float3, Type::Float4})
	for (const auto SourceType : {Type::Float, Type::Float4})
	for (const bool AtInput : {false, true})
	{
		TStrongObjectPtr<DMaterialFunction> Function(NewObject<DMaterialFunction>());
		auto* Input = NewObject<DMaterialExpressionFunctionInput>();
		auto* Output = NewObject<DMaterialExpressionFunctionOutput>();
		const auto InputType = AtInput ? Width : SourceType;
		Input->Id = FGuid::NewGuid();
		Input->Port = {.Id = FGuid::NewGuid(), .Type = InputType, .Name = "Value"};
		Output->Id = FGuid::NewGuid(); Output->Source = {Input};
		Output->Port = {.Id = FGuid::NewGuid(), .Type = Width, .Name = "Result"};
		ASSERT_TRUE(Function->SetFunctionExpressions(std::array<DMaterialExpression*, 2>{Input, Output}));
		TStrongObjectPtr<DMaterialExpressionScalarConstant> Scalar(NewObject<DMaterialExpressionScalarConstant>());
		Scalar->Id = FGuid::NewGuid(); Scalar->Value = .25f;
		TStrongObjectPtr<DMaterialExpressionVector4Constant> Vector(NewObject<DMaterialExpressionVector4Constant>());
		Vector->Id = FGuid::NewGuid(); Vector->Value = {1, 2, 3, 4};
		auto* Source = SourceType == Type::Float ? static_cast<DMaterialExpression*>(Scalar.Get()) : Vector.Get();
		TStrongObjectPtr<DMaterialExpressionFunctionCall> Call(NewObject<DMaterialExpressionFunctionCall>());
		Call->Id = FGuid::NewGuid();
		ASSERT_TRUE(Call->SetMaterialFunction(Function.Get()));
		ASSERT_TRUE(Call->GetInput(0));
		*Call->GetInput(0) = {Source};
		const std::array Roots{FMaterialExpressionInput{Call.Get(), 0, Output->Port.Id}};
		const auto Built = MIR::BuildGraph(Roots);
		ASSERT_TRUE(Built);
		const auto& Result = Built.IR.GetValues()[Built.Roots[0]];
		EXPECT_EQ(Result.ResultType, Width);
		if (SourceType == Type::Float)
		{
			EXPECT_EQ(Result.Get<MIR::FComposite>().Op, static_cast<MIR::EComposite>(static_cast<uint8>(MIR::EComposite::Splat2) + static_cast<uint8>(Width) - 1));
			ASSERT_EQ(Result.GetUses().size(), 1u);
			EXPECT_FLOAT_EQ(Built.IR.GetValues()[Result.GetUses()[0]].Get<Durin::MIR::FConstant>().Literal.X, .25f);
		}
		else if (Width == Type::Float4)
			EXPECT_EQ(Result.GetKind(), MIR::EValueKind::Constant);
		else
		{
			ASSERT_EQ(Result.GetKind(), MIR::EValueKind::Swizzle);
			const auto Mask = Result.Get<Durin::MIR::FSwizzle>();
			EXPECT_EQ(Mask.Length, static_cast<uint8>(Width) + 1);
			for (uint8 Lane = 0; Lane < Mask.Length; ++Lane) EXPECT_EQ(Mask.Components[Lane], Lane);
		}
	}
}

TEST(FMaterialExpressionTests, BuildFunctionDefaultsPreserveAliasUVAndSurfaceSemantics)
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
	const auto Built = MIR::BuildGraph(Roots);
	ASSERT_TRUE(Built) << FormatMaterialProgramDiagnostics(Built.Diagnostics);
	EXPECT_FLOAT_EQ(Built.IR.GetValues()[Built.Roots[0]].Get<Durin::MIR::FConstant>().Literal.X, .625f);
	const auto& UV = Built.IR.GetValues()[Built.Roots[1]];
	EXPECT_EQ(UV.Get<MIR::FExternal>().Op, MIR::EExternal::UVChannel);
	EXPECT_FLOAT_EQ(Built.IR.GetValues()[UV.GetUses()[0]].Get<Durin::MIR::FConstant>().Literal.X, 0.f);
	FMaterialRootInputs Outputs;
	Outputs.bUseMaterialAttributes = true;
	Outputs.Attributes = {Call.Get(), 0, SurfaceId};
	const auto Surface = MIR::BuildSurface(Outputs);
	ASSERT_TRUE(Surface);
	const auto Color = Surface.IR.GetAttribute(EMaterialProperty::MP_BaseColor).ExpressionIndex;
	EXPECT_EQ(Surface.IR.GetValues()[Color].Get<Durin::MIR::FConstant>().Literal, (FMaterialProgramLiteral{.2f, .3f, .4f}));
	Scalar->Port.Default = {.Kind = EMaterialFunctionDefaultKind::Input, .InputId = AliasId};
	const auto Cyclic = Function->SetFunctionExpressions(Body);
	EXPECT_FALSE(Cyclic);
	ASSERT_FALSE(Cyclic.Diagnostics.empty());
}

TEST(FMaterialExpressionTests, InputDefaultsFollowCallerValuesAndCheckTheReceivingStage)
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
	const auto Built = MIR::BuildGraph(Roots);
	ASSERT_TRUE(Built);
	EXPECT_EQ(Built.Roots[0], Built.Roots[1]);
	const auto Binding = Call->FindInputBindingIndex(Source->Port.Id);
	ASSERT_GE(Binding, 0);
	Call->FunctionInputs[Binding].Input = {Screen};
	const auto Invalid = MIR::BuildGraph(Roots);
	ASSERT_FALSE(Invalid);
	ASSERT_FALSE(Invalid.Diagnostics.empty());
	EXPECT_EQ(Invalid.Diagnostics.front().NodeId, Alias->Id);

	// An existing preview and a direct call must reject the same newly published cycle.
	TStrongObjectPtr<DMaterial> Preview(NewObject<DMaterial>());
	Preview->SetFlags(EObjectFlags::Transient);
	ASSERT_TRUE(Preview->SetFunctionPreview(*Function, Output->Port.Id));
	auto* Owned = Cast<DMaterialExpressionFunctionInput>(FindMaterialExpression(Function->GetExpressionCollection().Expressions, Source->Id));
	ASSERT_TRUE(Owned);
	Owned->Port.Default = {.Kind = EMaterialFunctionDefaultKind::Input, .InputId = Alias->Port.Id};
	FMaterialExpressionEditing::Publish(*Function);
	const auto Capture = SnapshotMaterialCompilerInput(*Preview, {});
	ASSERT_FALSE(Capture);
	ASSERT_FALSE(Capture.Diagnostics.empty());
	const auto& Cycle = Capture.Diagnostics.front();
	EXPECT_EQ(Cycle.Message, "Function input defaults contain a cycle.");
	EXPECT_EQ(Cycle.FunctionAssetPath, Function->GetObjectPath());
	const auto Direct = MIR::BuildGraph(Roots);
	ASSERT_FALSE(Direct);
	ASSERT_FALSE(Direct.Diagnostics.empty());
	EXPECT_EQ(Direct.Diagnostics.front().FunctionAssetPath, Function->GetObjectPath());
}

TEST(FMaterialExpressionTests, ConnectedAddIgnoresRetainedDefaults)
{
	using namespace Durin;
	TStrongObjectPtr<DMaterialExpressionTime> Source(NewObject<DMaterialExpressionTime>());
	TStrongObjectPtr<DMaterialExpressionAdd> Add(NewObject<DMaterialExpressionAdd>());
	Source->Id = FGuid::NewGuid();
	Add->Id = FGuid::NewGuid();
	EXPECT_EQ(Add->ConstA, 0.f);
	EXPECT_EQ(Add->ConstB, 1.f);
	Add->A = {Source.Get()};
	Add->B = {Source.Get()};
	const std::array Roots{FMaterialExpressionInput{Add.Get()}};
	const auto Before = MIR::BuildGraph(Roots);
	ASSERT_TRUE(Before);
	Add->ConstA = 2.f;
	Add->ConstB = 3.f;
	const auto After = MIR::BuildGraph(Roots);
	ASSERT_TRUE(After);
	for (const auto* Graph : {&Before, &After})
	{
		const auto& Value = Graph->IR.GetValues().at(Graph->Roots.at(0));
		ASSERT_EQ(Value.Get<MIR::FOperator>().Op, MIR::EOperator::Add);
		ASSERT_EQ(Value.GetUses().size(), 2u);
		for (const auto Operand : Value.GetUses())
			EXPECT_EQ(Graph->IR.GetValues().at(Operand).Get<MIR::FExternal>().Op, MIR::EExternal::Time);
	}
}

TEST(FMaterialExpressionTests, BinaryArithmeticDerivesWidthFromInputsAndPadsOnlyMissingLanes)
{
	using namespace Durin;
	using Type = EMaterialProgramValueType;
	const auto Verify = []<class T>(MIR::EOperator Op) {
		SCOPED_TRACE(T::StaticClass()->GetName());
		auto* Expression = NewObject<T>();
		auto* Pair = NewObject<DMaterialExpressionVector2Constant>();
		auto* Triple = NewObject<DMaterialExpressionVector3Constant>();
		const std::array<DMaterialExpression*, 3> Nodes{Pair, Triple, Expression};
		for (auto* Node : Nodes) Node->Id = FGuid::NewGuid();
		Pair->Value = {1, 2};
		Triple->Value = {10, 20, 30};

		const std::array Roots{FMaterialExpressionInput{Expression}};
		const auto Check = [&](Type Expected) {
			EXPECT_EQ(Expression->GetOutputValueType(0), Expected);
			const auto Built = MIR::BuildGraph(Roots);
			EXPECT_TRUE(Built);
			if (Built) EXPECT_EQ(Built.IR.GetValues()[Built.Roots.front()].ResultType, Expected);
			return Built;
		};
		Check(Type::Float);
		Expression->B = {Triple};
		const auto Broadcast = Check(Type::Float3);
		ASSERT_TRUE(Broadcast);
		const auto& OperatorNode = Broadcast.IR.GetValues()[Broadcast.Roots.front()];
		EXPECT_EQ(OperatorNode.Get<MIR::FOperator>().Op, Op);
		const auto& Scalar = Broadcast.IR.GetValues()[Broadcast.IR.GetValues()[Broadcast.Roots.front()].GetUses()[0]];
		EXPECT_EQ(Scalar.Get<MIR::FComposite>().Op, MIR::EComposite::Splat3);
		Expression->A = {Pair};
		const auto Mixed = Check(Type::Float3);
		ASSERT_TRUE(Mixed);
		const auto& Padded = Mixed.IR.GetValues()[Mixed.IR.GetValues()[Mixed.Roots.front()].GetUses()[0]];
		ASSERT_EQ(Padded.GetUses().size(), 3u);
		for (uint8 Lane = 0; Lane < 2; ++Lane)
			EXPECT_EQ(Mixed.IR.GetValues()[Padded.GetUses()[Lane]].template Get<Durin::MIR::FSwizzle>().Components[0], Lane);
		EXPECT_FLOAT_EQ(Mixed.IR.GetValues()[Padded.GetUses()[2]].template Get<Durin::MIR::FConstant>().Literal.X, 0.f);
		Expression->B = {};
		if constexpr (std::same_as<T, DMaterialExpressionMultiply>) Expression->ConstB = 2.f;
		const auto RightBroadcast = Check(Type::Float2);
		ASSERT_TRUE(RightBroadcast);
		const auto& Right = RightBroadcast.IR.GetValues()[RightBroadcast.Roots.front()];
		EXPECT_EQ(RightBroadcast.IR.GetValues()[Right.GetUses()[1]].Get<MIR::FComposite>().Op, MIR::EComposite::Splat2);
		Expression->A = {};
		Check(Type::Float);
	};
	Verify.operator()<DMaterialExpressionAdd>(MIR::EOperator::Add);
	Verify.operator()<DMaterialExpressionSubtract>(MIR::EOperator::Subtract);
	Verify.operator()<DMaterialExpressionMultiply>(MIR::EOperator::Multiply);
	Verify.operator()<DMaterialExpressionDivide>(MIR::EOperator::Divide);
	Verify.operator()<DMaterialExpressionMinimum>(MIR::EOperator::Minimum);
	Verify.operator()<DMaterialExpressionMaximum>(MIR::EOperator::Maximum);
}

TEST(FMaterialExpressionTests, BuildEmitsDetachedNumericIRAndRejectsInvalidGraphsAtomically)
{
	using namespace Durin;
	TStrongObjectPtr<DMaterialExpressionScalarConstant> Constant(NewObject<DMaterialExpressionScalarConstant>());
	TStrongObjectPtr<DMaterialExpressionAdd> Add(NewObject<DMaterialExpressionAdd>());
	Constant->Id = {1, 2, 3, 1}; Constant->Value = .25f;
	Add->Id = {1, 2, 3, 2}; Add->A = {Constant.Get()}; Add->ConstA = .75f; Add->ConstB = .5f;
	const std::array Roots{FMaterialExpressionInput{Add.Get()}, FMaterialExpressionInput{Add.Get()}};
	const auto Built = MIR::BuildGraph(Roots);
	ASSERT_TRUE(Built);
	ASSERT_EQ(Built.IR.GetValues().size(), 3u);
	EXPECT_EQ(Built.Roots[0], Built.Roots[1]);
	EXPECT_EQ(Built.IR.GetValues().back().Get<MIR::FOperator>().Op, MIR::EOperator::Add);
	EXPECT_FLOAT_EQ(Built.IR.GetValues()[0].Get<Durin::MIR::FConstant>().Literal.X, .25f);
	EXPECT_FLOAT_EQ(Built.IR.GetValues()[1].Get<Durin::MIR::FConstant>().Literal.X, .5f);
	Constant->Value = .125f;
	EXPECT_FLOAT_EQ(Built.IR.GetValues()[0].Get<Durin::MIR::FConstant>().Literal.X, .25f);
	Add->A = {};
	const auto Disconnected = MIR::BuildGraph(Roots);
	ASSERT_TRUE(Disconnected);
	EXPECT_FLOAT_EQ(Disconnected.IR.GetValues()[Disconnected.IR.GetValues()[Disconnected.Roots[0]].GetUses()[0]].Get<Durin::MIR::FConstant>().Literal.X, .75f);
	const auto Reject = [&] {
		const auto Failed = MIR::BuildGraph(Roots);
		EXPECT_FALSE(Failed);
		EXPECT_TRUE(Failed.IR.GetValues().empty());
		EXPECT_TRUE(Failed.Roots.empty());
		EXPECT_TRUE(Failed.Parameters.empty());
	};
	Add->A = {Add.Get()}; Reject();
	Add->A = {Constant.Get(), 1}; Reject();
	Add->A = {Constant.Get()};
	Add->ConstA = std::numeric_limits<float>::infinity(); Reject();
}

TEST(FMaterialExpressionTests, ValidCastLowersEmissiveToTheSameIRAsAnExplicitRGBMask)
{
	using namespace Durin;
	TStrongObjectPtr<DMaterialExpressionVector4Constant> Vector(NewObject<DMaterialExpressionVector4Constant>());
	TStrongObjectPtr<DMaterialExpressionComponentMask> Mask(NewObject<DMaterialExpressionComponentMask>());
	Vector->Id = FGuid::NewGuid();
	Vector->Value = {5, 4, 3, 2};
	Mask->Id = FGuid::NewGuid();
	Mask->Input = {Vector.Get()};
	Mask->SetChannels({true, true, true, false});
	FMaterialRootInputs Outputs;
	Outputs.Get(EMaterialProperty::MP_EmissiveColor) = {Vector.Get()};
	const auto Implicit = MIR::BuildSurface(Outputs);
	ASSERT_TRUE(Implicit);
	Outputs.Get(EMaterialProperty::MP_EmissiveColor) = {Mask.Get()};
	const auto Explicit = MIR::BuildSurface(Outputs);
	ASSERT_TRUE(Explicit);
	for (const auto* Module : {&Implicit.IR, &Explicit.IR})
	{
		const auto& Color = Module->GetAttribute(EMaterialProperty::MP_EmissiveColor);
		const auto& Value = Module->GetValues().at(Color.ExpressionIndex);
		ASSERT_TRUE(Value.As<MIR::FSwizzle>());
		EXPECT_EQ(Value.Get<MIR::FSwizzle>().Length, 3);
		EXPECT_EQ(Value.Get<MIR::FSwizzle>().Components, (std::array<uint8, 4>{0, 1, 2}));
	}
}

TEST(FMaterialExpressionTests, SamplingOutputSelectorsPreserveChannelsAndRejectRetiredIndex)
{
	using namespace Durin;
	TStrongObjectPtr<DMaterialExpressionTextureSample2D> Sample(NewObject<DMaterialExpressionTextureSample2D>());
	TStrongObjectPtr<DMaterialExpressionTextureSampleParameter2D> Parameter(NewObject<DMaterialExpressionTextureSampleParameter2D>());
	Sample->Id = FGuid::NewGuid();
	Parameter->Id = FGuid::NewGuid();
	Parameter->Metadata.Id = FGuid::NewGuid();
	Parameter->Metadata.Name = "Sample";
	Sample->Texture = {Parameter.Get(), 7};
	for (auto* Expression : std::array<DMaterialExpression*, 2>{Sample.Get(), Parameter.Get()})
	{
		for (const uint8 Index : {0, 1, 2, 3, 4, 5, 6, 7, 8, 255})
		{
			SCOPED_TRACE(static_cast<int>(Index));
			const auto Built = MIR::BuildGraph(std::array{FMaterialExpressionInput{Expression, Index}});
			const bool Valid = Index <= 5 || (Expression == Parameter.Get() && Index == 7);
			ASSERT_EQ(static_cast<bool>(Built), Valid) << (Built.Diagnostics.empty() ? "" : Built.Diagnostics.front().Message);
			if (!Valid)
			{
				ASSERT_FALSE(Built.Diagnostics.empty());
				EXPECT_EQ(Built.Diagnostics.front().NodeId, Expression->Id);
				continue;
			}
			const auto& Root = Built.IR.GetValues()[Built.Roots.front()];
			EXPECT_EQ(Root.ResultType, Index == 0 ? EMaterialProgramValueType::Float4
				: Index == 1 ? EMaterialProgramValueType::Float3
				: Index == 7 ? EMaterialProgramValueType::Texture2D : EMaterialProgramValueType::Float);
			if (Index >= 1 && Index <= 5)
			{
				EXPECT_EQ(Root.GetKind(), MIR::EValueKind::Swizzle);
				EXPECT_EQ(Root.Get<MIR::FSwizzle>().Components[0], Index == 1 ? 0 : Index - 2);
			}
		}
	}
}

TEST(FMaterialExpressionTests, MultiOutputEmissionSharesSampleAndResourceAcrossConsumers)
{
	using namespace Durin;
	TStrongObjectPtr<DMaterialExpressionTextureSampleParameter2D> Sample(NewObject<DMaterialExpressionTextureSampleParameter2D>());
	Sample->Id = FGuid::NewGuid();
	Sample->Metadata = {.Id = FGuid::NewGuid(), .Name = "SharedSample"};
	Sample->TextureUsage = ETextureUsage::Normal;
	const std::array Roots{FMaterialExpressionInput{Sample.Get(), 5}, FMaterialExpressionInput{Sample.Get(), 7},
		FMaterialExpressionInput{Sample.Get(), 1}, FMaterialExpressionInput{Sample.Get(), 0},
		FMaterialExpressionInput{Sample.Get(), 2}, FMaterialExpressionInput{Sample.Get(), 1}};
	const auto Built = MIR::BuildGraph(Roots);
	ASSERT_TRUE(Built);
	ASSERT_EQ(Built.Roots.size(), Roots.size());
	EXPECT_EQ(Built.Roots[2], Built.Roots[5]);
	EXPECT_EQ(std::ranges::count_if(Built.IR.GetValues().View(), [](const MIR::FValue& Node) {
		const auto* Value = Node.As<MIR::FTextureRead>();
		return Value && Value->Op == MIR::ETexture::TextureSample2D;
	}), 1);
	EXPECT_EQ(std::ranges::count_if(Built.IR.GetValues().View(), [](const MIR::FValue& Node) {
		const auto* Value = Node.As<MIR::FParameter>();
		return Value && Value->Op == MIR::EParameter::TextureParameter;
	}), 1);
	const auto SampleIndex = Built.Roots[3];
	EXPECT_EQ(Built.IR.GetValues()[SampleIndex].GetUses().front(), Built.Roots[1]);
	EXPECT_EQ(Built.IR.GetValues()[Built.Roots[0]].GetUses().front(), SampleIndex);
	EXPECT_EQ(Built.IR.GetValues()[Built.Roots[4]].GetUses().front(), SampleIndex);
	const auto& Normal = Built.IR.GetValues()[Built.Roots[2]];
	EXPECT_EQ(Normal.Get<MIR::FOperator>().Op, MIR::EOperator::DecodeNormalRG);
	EXPECT_EQ(Built.IR.GetValues()[Normal.GetUses().front()].GetUses().front(), SampleIndex);

	auto* Resample = NewObject<DMaterialExpressionTextureSample2D>();
	Resample->Id = FGuid::NewGuid();
	Resample->Texture = {Sample.Get(), 7};
	const auto RGB = MIR::BuildGraph(std::array{FMaterialExpressionInput{Resample, 1}});
	ASSERT_TRUE(RGB);
	EXPECT_EQ(RGB.IR.GetValues()[RGB.Roots.front()].Get<MIR::FOperator>().Op, MIR::EOperator::DecodeNormalRG);

	// The sample registers outputs both before and after recursively building its UV input.
	auto* UV = NewObject<DMaterialExpressionTextureCoordinates>();
	UV->Id = FGuid::NewGuid();
	Sample->UV = {UV};
	const auto Nested = MIR::BuildGraph(Roots);
	ASSERT_TRUE(Nested);

	// A previously registered resource output must not hide a cycle through another output.
	Sample->UV = {Sample.Get(), 1};
	const auto Cyclic = MIR::BuildGraph(Roots);
	ASSERT_FALSE(Cyclic);
	ASSERT_FALSE(Cyclic.Diagnostics.empty());
	EXPECT_EQ(Cyclic.Diagnostics.front().NodeId, Sample->Id);
	EXPECT_TRUE(Cyclic.IR.GetValues().empty());
	EXPECT_TRUE(Cyclic.Roots.empty());
	EXPECT_TRUE(Cyclic.Parameters.empty());
}

TEST(FMaterialExpressionTests, MultiOutputSampleRejectsNonTextureInput)
{
	using namespace Durin;
	TStrongObjectPtr<DMaterialExpressionScalarConstant> Scalar(NewObject<DMaterialExpressionScalarConstant>());
	TStrongObjectPtr<DMaterialExpressionTextureSample2D> Sample(NewObject<DMaterialExpressionTextureSample2D>());
	Scalar->Id = FGuid::NewGuid();
	Sample->Id = FGuid::NewGuid();
	Sample->Texture = {Scalar.Get()};
	const auto Built = MIR::BuildGraph(std::array{FMaterialExpressionInput{Sample.Get(), 1}});
	ASSERT_FALSE(Built);
	ASSERT_FALSE(Built.Diagnostics.empty());
	EXPECT_EQ(Built.Diagnostics.front().Message, "Expression input has an incompatible type.");
	EXPECT_TRUE(Built.IR.GetValues().empty());
}

TEST(FMaterialExpressionTests, BuildSamplesAndSurfaceAttributesWithoutProgramNodes)
{
	using namespace Durin;
	TStrongObjectPtr<DMaterialExpressionTextureSampleParameter2D> Sample(NewObject<DMaterialExpressionTextureSampleParameter2D>());
	TStrongObjectPtr<DMaterialExpressionMakeMaterialAttributes> Surface(NewObject<DMaterialExpressionMakeMaterialAttributes>());
	TStrongObjectPtr<DMaterialExpressionGetMaterialAttributes> Get(NewObject<DMaterialExpressionGetMaterialAttributes>());
	Sample->Id = {1, 2, 3, 1}; Sample->Metadata.Id = {4, 5, 6, 7}; Sample->Metadata.Name = "Sample";
	Sample->TextureUsage = ETextureUsage::Normal;
	Surface->Id = {1, 2, 3, 2};
	EXPECT_EQ(Surface->GetExpressionInputForProperty(EMaterialProperty::MP_BaseColor), &Surface->BaseColor);
	EXPECT_EQ(std::as_const(*Surface).GetExpressionInputForProperty(EMaterialProperty::MP_MaterialAttributes), nullptr);
	EXPECT_EQ(Surface->GetExpressionInputForProperty(static_cast<EMaterialProperty>(254)), nullptr);
	Surface->Normal = {Sample.Get(), 1};
	Get->Id = {1, 2, 3, 3}; Get->Surface = {Surface.Get()};
	const std::array Roots{FMaterialExpressionInput{Get.Get(), 0}, FMaterialExpressionInput{Sample.Get(), 7}};
	const auto Selected = MIR::BuildGraph(Roots);
	ASSERT_TRUE(Selected);
	EXPECT_EQ(Selected.IR.GetValues()[Selected.Roots[0]].ResultType, EMaterialProgramValueType::Float3);
	EXPECT_EQ(Selected.IR.GetValues()[Selected.Roots[1]].ResultType, EMaterialProgramValueType::Texture2D);
	FMaterialRootInputs Outputs;
	Outputs.bUseMaterialAttributes = true;
	Outputs.Attributes = {Surface.Get()};
	auto Built = MIR::BuildSurface(Outputs);
	ASSERT_TRUE(Built);
	EXPECT_EQ(std::ranges::count_if(Built.IR.GetValues().View(), [](const MIR::FValue& Node) {
		const auto* Value = Node.As<MIR::FTextureRead>();
		return Value && Value->Op == MIR::ETexture::TextureSample2D;
	}), 1);
	EXPECT_FALSE(std::ranges::contains(Built.IR.GetValues().View(), EMaterialProgramValueType::MaterialAttributes, &MIR::FValue::ResultType));
	ASSERT_EQ(Built.Parameters.size(), 1u);
	EXPECT_EQ(Built.Parameters[0].Id, Sample->Metadata.Name.ToString());
	MIR::FCompilerInput CompilerInput{{.IR = Built.IR, .Parameters = Built.Parameters}};

	const auto CompilerEnvironmentResult = BuildDefaultMaterialCompilerEnvironment(CompilerInput.Environment);
	ASSERT_TRUE(CompilerEnvironmentResult) << CompilerEnvironmentResult.error();
	const auto Translation = Durin::Testing::TranslateMaterial(CompilerInput);
	ASSERT_TRUE(Translation);
	const auto Source = Durin::Testing::InspectMaterialSource(Translation);
	ASSERT_TRUE(Source);
	EXPECT_NE(Source.Source.find("Sample("), std::string::npos);
	const auto Compiled = Testing::CompileMaterial(CompilerInput);
	ASSERT_TRUE(Compiled);
	EXPECT_EQ(Compiled->CompiledShaders.size(), GetDefaultMaterialShaderEntries().size());
	Get->AttributeIDs = {FMaterialAttributeDefinitionMap::GetID(EMaterialProperty::MP_Normal)};
	EXPECT_FALSE(MIR::BuildGraph(Roots));
}

TEST(FMaterialExpressionTests, TypedOwnersRoundTripAndDuplicateOnlyApplicableFields)
{
	using namespace Durin;
	FScopedOfflinePreparation Offline;
	const auto Root = Testing::CreateTestFixtureDirectory("MaterialExpressions");
	const std::array Mounts{FMountPoint{.VirtualRoot = "/ExpressionTests/", .Owner = EMountOwner::Test,
		.Root = Root, .bAutoScan = true, .bContentWritable = true}};
	Testing::FScopedMountRegistryFixture Registry(Mounts);
	ASSERT_TRUE(Registry.IsValid());
	ASSERT_TRUE(RefreshAssetRegistry());
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/ExpressionTests/Owner", Path));
	DMaterial* Owner = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Owner));
	Owner->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	TStrongObjectPtr<DObject> Working(NewObject<DObject>());
	auto* Scalar = NewObject<DMaterialExpressionScalarParameter>(Working.Get(), "Scalar");
	Scalar->Id = {1, 2, 3, 1};
	Scalar->Metadata = {.Id = {4, 5, 6, 1}, .Name = "Scalar", .DisplayName = "Scalar default"};
	Scalar->DefaultValue = .375f;
	Scalar->bHasRange = true;
	Scalar->MaximumValue = 1.0f;
	auto* Vector = NewObject<DMaterialExpressionVector4Parameter>(Working.Get(), "Vector");
	Vector->Id = {1, 2, 3, 2};
	Vector->Metadata = {.Id = {4, 5, 6, 2}, .Name = "Vector"};
	Vector->DefaultValue = {.2, .4, .6, .8};
	auto* Texture = NewObject<DMaterialExpressionTextureParameter>(Working.Get(), "Texture");
	Texture->Id = {1, 2, 3, 3};
	Texture->Metadata = {.Id = {4, 5, 6, 3}, .Name = "Texture"};
	Texture->DefaultValue.SamplerSource = ESamplerSourceMode::SharedClamp;
	Texture->DefaultValue.TextureFallback = EMaterialTextureFallback::Black;
	EXPECT_EQ(Scalar->GetClass()->FindPropertyByName("TextureUsage"), nullptr);
	EXPECT_EQ(Vector->GetClass()->FindPropertyByName("MinimumValue"), nullptr);
	EXPECT_EQ(Texture->GetClass()->FindPropertyByName("Inputs"), nullptr);
	EXPECT_EQ(Texture->GetClass()->FindPropertyByName("Parameter"), nullptr);
	const auto Before = Vector->GetParameterDefinition();
	EXPECT_EQ(Before.Type, EMaterialParameterType::Vector4);
	EXPECT_EQ(Before.Value.GetVector4(), Vector->DefaultValue);
	auto* Copy = Cast<DMaterialExpressionVector4Parameter>(DuplicateObject(Vector, Working.Get(), "Copy").value());
	ASSERT_NE(Copy, nullptr);
	EXPECT_EQ(Copy->Metadata, Vector->Metadata);
	Copy->Id = {1, 2, 3, 5}; Copy->Metadata.Id = {4, 5, 6, 5}; Copy->Metadata.Name = "Copy";
	Copy->DefaultValue.x = .9;
	EXPECT_EQ(Vector->DefaultValue.x, .2);
	auto* Add = NewObject<DMaterialExpressionAdd>(Working.Get(), "Add");
	Add->Id = {1, 2, 3, 4};
	Add->A = {Scalar};
	Add->ConstA = .125f;
	Add->ConstB = .75f;
	const auto SavedInput = Add->A;
	const auto ScalarId = Scalar->Id;
	auto* Pair = NewObject<DMaterialExpressionVector2Constant>(Working.Get(), "Pair");
	Pair->Id = {1, 2, 3, 7};
	Pair->Value = {.5f, .75f};
	const auto PairId = Pair->Id;
	auto* Append = NewObject<DMaterialExpressionAppendVector>(Working.Get(), "Append");
	Append->Id = {1, 2, 3, 6}; Append->A = {Scalar}; Append->B = {Pair};
	const std::array<DMaterialExpression*, 7> Expressions{Scalar, Vector, Texture, Copy, Add, Pair, Append};
	ASSERT_TRUE(Owner->SetMaterialExpressions(Expressions, {}));
	ASSERT_TRUE(SavePackage(Owner->GetPackage()));
	ASSERT_TRUE(UnloadPackage(Path));
	CollectGarbage(Durin::EObjectFlags::Standalone);
	Owner = nullptr;
	{
		auto LoadedValue = LoadObject<DMaterial>(Testing::MakePackageLeafAssetObjectPathForTests(Path), Durin::EObjectLoadFlags::NoWarn);
		Owner = LoadedValue;
		ASSERT_TRUE(LoadedValue);
	}
	const auto Children = GDObjectArray.GetObjectsWithOuter(Owner, EObjectQueryScope::LiveOnly);
	ASSERT_EQ(Children.size(), Expressions.size() + 1);
	EXPECT_TRUE(std::ranges::contains(Children, Owner->GetEditorOnlyData()));
	bool bFoundVector = false, bFoundScalar = false, bFoundTexture = false, bFoundAdd = false;
	bool bFoundAppend = false;
	for (DObject* Child : Children)
	{
		if (auto* Value = Cast<DMaterialExpressionAppendVector>(Child))
		{
			EXPECT_EQ(Value->A.Expression.Get(), FindMaterialExpression(Owner->GetExpressionCollection().Expressions, ScalarId));
			EXPECT_EQ(Value->B.Expression.Get(), FindMaterialExpression(Owner->GetExpressionCollection().Expressions, PairId));
			EXPECT_EQ(Value->GetOutputValueType(0), EMaterialProgramValueType::Float3);
			EXPECT_EQ(Value->GetClass()->FindPropertyByName("ResultType"), nullptr);
			EXPECT_FALSE(Value->GetNumericInputDefault(0));
			EXPECT_FALSE(Value->GetNumericInputDefault(1));
			bFoundAppend = true;
		}
		if (auto* Value = Cast<DMaterialExpressionAdd>(Child))
		{
			auto ExpectedInput = SavedInput;
			ExpectedInput.Expression = FindMaterialExpression(Owner->GetExpressionCollection().Expressions, ScalarId);
			EXPECT_EQ(Value->A, ExpectedInput);
			EXPECT_EQ(Value->ConstA, .125f);
			EXPECT_EQ(Value->ConstB, .75f);
			bFoundAdd = true;
		}
		if (auto* Value = Cast<DMaterialExpressionVector4Parameter>(Child); Value && Value->Metadata.Name == "Vector")
		{
			EXPECT_EQ(Value->GetParameterDefinition(), Before);
			bFoundVector = true;
		}
		if (auto* Value = Cast<DMaterialExpressionScalarParameter>(Child))
		{
			EXPECT_FLOAT_EQ(Value->DefaultValue, .375f);
			EXPECT_TRUE(Value->bHasRange);
			EXPECT_FLOAT_EQ(Value->MaximumValue, 1.0f);
			bFoundScalar = true;
		}
		if (auto* Value = Cast<DMaterialExpressionTextureParameter>(Child))
		{
			EXPECT_EQ(Value->DefaultValue.TextureFallback, EMaterialTextureFallback::Black);
			EXPECT_EQ(Value->DefaultValue.SamplerSource, ESamplerSourceMode::SharedClamp);
			bFoundTexture = true;
		}
	}
	EXPECT_TRUE(bFoundVector && bFoundScalar && bFoundTexture && bFoundAdd && bFoundAppend);
	ASSERT_TRUE(UnloadPackage(Path));
	CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialExpressionTests, NumericDefaultsRemainConnectedAndBuildRejectsWidthErrors)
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
	const std::array Roots{FMaterialExpressionInput{Lerp.Get()}};
	ASSERT_TRUE(MIR::BuildGraph(Roots));
	Lerp->A = {};
	const auto Disconnected = MIR::BuildGraph(Roots);
	ASSERT_TRUE(Disconnected);
	const auto& LerpNode = Disconnected.IR.GetValues()[Disconnected.Roots[0]];
	EXPECT_EQ(LerpNode.ResultType, EMaterialProgramValueType::Float);
	EXPECT_FLOAT_EQ(Disconnected.IR.GetValues()[LerpNode.GetUses()[0]].Get<Durin::MIR::FConstant>().Literal.X, .1f);
	Lerp->Alpha = {Source.Get()};
	const auto VectorAlpha = MIR::BuildGraph(Roots);
	ASSERT_TRUE(VectorAlpha);
	const auto& Blend = VectorAlpha.IR.GetValues()[VectorAlpha.Roots[0]];
	EXPECT_EQ(Blend.ResultType, EMaterialProgramValueType::Float3);
	EXPECT_EQ(Lerp->GetOutputValueType(0), Blend.ResultType);
	EXPECT_EQ(VectorAlpha.IR.GetValues()[Blend.GetUses()[0]].Get<MIR::FComposite>().Op, MIR::EComposite::Splat3);
	EXPECT_EQ(VectorAlpha.IR.GetValues()[Blend.GetUses()[2]].Get<Durin::MIR::FConstant>().Literal, (FMaterialProgramLiteral{1, 2, 3}));
	Lerp->Alpha = {};
	Lerp->ConstAlpha = std::numeric_limits<float>::infinity();
	EXPECT_FALSE(MIR::BuildGraph(Roots));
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
	const std::array ReorderedRoots{FMaterialExpressionInput{BR}};
	const auto Built = MIR::BuildGraph(ReorderedRoots);
	ASSERT_TRUE(Built);
	const auto& Pair = Built.IR.GetValues()[Built.Roots[0]];
	ASSERT_EQ(Pair.Get<MIR::FComposite>().Op, MIR::EComposite::MakeFloat2);
	EXPECT_EQ(Built.IR.GetValues()[Pair.GetUses()[0]].Get<Durin::MIR::FSwizzle>().Components[0], 2);
	EXPECT_EQ(Built.IR.GetValues()[Pair.GetUses()[1]].Get<Durin::MIR::FSwizzle>().Components[0], 0);
	FMaterialRootInputs MaskRoot;
	MaskRoot.Get(EMaterialProperty::MP_Roughness) = {Blue};
	Blue->SetChannels({});
	EXPECT_FALSE(MIR::BuildGraph(ReorderedRoots));
	Blue->Input = {Source.Get()};
	Blue->SetChannels({false, false, false, true});
	EXPECT_FALSE(MIR::BuildSurface(MaskRoot));
}

TEST(FMaterialExpressionTests, NewMathConstantFoldingIsFiniteDeterministicAndSourceLocated)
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
	const std::array Roots{FMaterialExpressionInput{Power.Get()}};
	const auto First = MIR::BuildGraph(Roots);
	ASSERT_TRUE(First); ASSERT_EQ(First.Roots.size(), 1u);
	const auto& Folded = First.IR.GetValues()[First.Roots[0]];
	EXPECT_EQ(Folded.GetKind(), MIR::EValueKind::Constant);
	EXPECT_EQ(Folded.ResultType, EMaterialProgramValueType::Float3);
	EXPECT_EQ(Folded.Get<Durin::MIR::FConstant>().Literal, (FMaterialProgramLiteral{4, 9, 16, 0}));
	const auto Repeated = MIR::BuildGraph(Roots);
	ASSERT_TRUE(Repeated);
	EXPECT_EQ(Repeated.IR.GetValues().at(Repeated.Roots.at(0)).Get<MIR::FConstant>().Literal,
		Folded.Get<MIR::FConstant>().Literal);

	TStrongObjectPtr<DMaterialExpressionScalarConstant> Negative(
		NewObject<DMaterialExpressionScalarConstant>());
	TStrongObjectPtr<DMaterialExpressionLog> Log(
		NewObject<DMaterialExpressionLog>());
	Negative->Id = FGuid::NewGuid(); Negative->Value = -1;
	Log->Id = FGuid::NewGuid(); Log->Input = {Negative.Get()};
	const std::array InvalidRoots{FMaterialExpressionInput{Log.Get()}};
	const auto Invalid = MIR::BuildGraph(InvalidRoots);
	ASSERT_FALSE(Invalid); ASSERT_FALSE(Invalid.Diagnostics.empty());
	EXPECT_EQ(Invalid.Diagnostics.front().Message, "Expression constant folding encountered an invalid domain or non-finite result.");
	EXPECT_EQ(Invalid.Diagnostics.front().NodeId, Log->Id);
}

TEST(FMaterialExpressionTests, EveryMappedConcreteClassExposesApplicableInputs)
{
	using namespace Durin;
	FScopedOfflinePreparation Offline;
	TStrongObjectPtr<DMaterialFunction> Function(NewObject<DMaterialFunction>());
	const std::array Classes{
		DMaterialExpressionScalarConstant::StaticClass(),
		DMaterialExpressionScalarParameter::StaticClass(),
		DMaterialExpressionVector2Constant::StaticClass(),
		DMaterialExpressionVector3Constant::StaticClass(),
		DMaterialExpressionVector4Constant::StaticClass(),
		DMaterialExpressionVector4Parameter::StaticClass(),
		DMaterialExpressionTextureParameter::StaticClass(),
		DMaterialExpressionAdd::StaticClass(),
		DMaterialExpressionSubtract::StaticClass(),
		DMaterialExpressionMultiply::StaticClass(),
		DMaterialExpressionDivide::StaticClass(),
		DMaterialExpressionMinimum::StaticClass(),
		DMaterialExpressionMaximum::StaticClass(),
		DMaterialExpressionNegate::StaticClass(),
		DMaterialExpressionOneMinus::StaticClass(),
		DMaterialExpressionAbsolute::StaticClass(),
		DMaterialExpressionSaturate::StaticClass(),
		DMaterialExpressionClamp::StaticClass(),
		DMaterialExpressionLerp::StaticClass(),
		DMaterialExpressionSine::StaticClass(),
		DMaterialExpressionCosine::StaticClass(),
		DMaterialExpressionDot::StaticClass(),
		DMaterialExpressionCross::StaticClass(),
		DMaterialExpressionLength::StaticClass(),
		DMaterialExpressionDistance::StaticClass(),
		DMaterialExpressionPow::StaticClass(),
		DMaterialExpressionSqrt::StaticClass(),
		DMaterialExpressionExp::StaticClass(),
		DMaterialExpressionLog::StaticClass(),
		DMaterialExpressionFloor::StaticClass(),
		DMaterialExpressionCeil::StaticClass(),
		DMaterialExpressionRound::StaticClass(),
		DMaterialExpressionFrac::StaticClass(),
		DMaterialExpressionFmod::StaticClass(),
		DMaterialExpressionStep::StaticClass(),
		DMaterialExpressionSmoothStep::StaticClass(),
		DMaterialExpressionSign::StaticClass(),
		DMaterialExpressionReflect::StaticClass(),
		DMaterialExpressionNormalize::StaticClass(),
		DMaterialExpressionMakeVector2::StaticClass(),
		DMaterialExpressionSplat2::StaticClass(),
		DMaterialExpressionMakeVector3::StaticClass(),
		DMaterialExpressionSplat3::StaticClass(),
		DMaterialExpressionMakeVector4::StaticClass(),
		DMaterialExpressionSplat4::StaticClass(),
		DMaterialExpressionBlendNormalsRNM::StaticClass(),
		DMaterialExpressionComponentMask::StaticClass(),
		DMaterialExpressionTextureSample2D::StaticClass(),
		DMaterialExpressionTextureSampleParameter2D::StaticClass(),
		DMaterialExpressionWorldPosition::StaticClass(),
		DMaterialExpressionTime::StaticClass(),
		DMaterialExpressionCameraPosition::StaticClass(),
		DMaterialExpressionCameraVector::StaticClass(),
		DMaterialExpressionObjectPosition::StaticClass(),
		DMaterialExpressionVertexNormal::StaticClass(),
		DMaterialExpressionScreenPosition::StaticClass(),
		DMaterialExpressionViewSize::StaticClass(),
		DMaterialExpressionStaticBool::StaticClass(),
		DMaterialExpressionStaticSwitch::StaticClass(),
		DMaterialExpressionQualitySwitch::StaticClass(),
		DMaterialExpressionFeatureLevelSwitch::StaticClass(),
		DMaterialExpressionTransformPosition::StaticClass(),
		DMaterialExpressionTransformDirection::StaticClass(),
		DMaterialExpressionTransformNormal::StaticClass(),
		DMaterialExpressionTextureCoordinates::StaticClass(),
		DMaterialExpressionMakeMaterialAttributes::StaticClass(),
		DMaterialExpressionGetMaterialAttributes::StaticClass(),
		DMaterialExpressionSetMaterialAttributes::StaticClass(),
		DMaterialExpressionFunctionInput::StaticClass(),
		DMaterialExpressionFunctionOutput::StaticClass(),
		DMaterialExpressionFunctionCall::StaticClass(),
	};
	uint32 Index = 0;

	for (auto* Class : Classes)
	{
		TStrongObjectPtr<DMaterialExpression> Expression(Cast<DMaterialExpression>(
			NewObject(Class, Durin::GetTransientPackage(), FName("CatalogExpression" + std::to_string(++Index)))));
		ASSERT_NE(Expression.Get(), nullptr);
		Expression->Id = {1, 2, 3, Index};
		if (auto* Parameter = Cast<DMaterialExpressionParameter>(Expression.Get()))
			Parameter->Metadata = {.Id = {4, 5, 6, Index}, .Name = "Parameter"};
		if (auto* Input = Cast<DMaterialExpressionFunctionInput>(Expression.Get()))
			Input->Port.Id = Function->GetFunctionSignature().Inputs[0].Id;
		if (auto* Output = Cast<DMaterialExpressionFunctionOutput>(Expression.Get()))
			Output->Port.Id = Function->GetFunctionSignature().Outputs[0].Id;
		if (auto* Call = Cast<DMaterialExpressionFunctionCall>(Expression.Get()))
		{
			ASSERT_TRUE(Call->SetMaterialFunction(Function.Get()));
		}
		EXPECT_EQ(Expression->GetClass()->FindPropertyByName("Opcode"), nullptr);
		EXPECT_EQ(Expression->GetClass()->FindPropertyByName("Parameter"), nullptr);
		if (auto* Surface = Cast<DMaterialExpressionSetMaterialAttributes>(Expression.Get()))
			Surface->Attributes.push_back({EMaterialProperty::MP_Roughness, {}});
		uint32 Visited = 0;
		Durin::VisitMaterialExpressionInputs(*Expression, [&](uint32 Pin, FMaterialExpressionInput& Input) {
			auto* Source = NewObject<DMaterialExpressionScalarConstant>(); Source->Id = {11, 12, Index, Pin + 1}; Input = {Source}; ++Visited;
		});
		EXPECT_EQ(Visited, Expression->GetAuthoredInputCount());
		Durin::VisitMaterialExpressionInputs(*Expression, [&](uint32 Pin, FMaterialExpressionInput& Input) {
			EXPECT_EQ(Expression->GetInput(static_cast<int32>(Pin)), &Input);
			EXPECT_EQ(Input.GetExpressionId(), (FGuid{11, 12, Index, Pin + 1}));
		});
		EXPECT_EQ(Expression->GetClass(), Class);
	}
}

TEST(FMaterialExpressionTests, MissingFunctionIsEditableAndFailsCompilerCapture)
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
	const auto Snapshot = SnapshotMaterialCompilerInput(*Material, {});
	EXPECT_FALSE(Snapshot);
	EXPECT_FALSE(Snapshot.Snapshot.has_value());
}

TEST(FMaterialExpressionTests, FunctionStorageValidatesDeclaredPorts)
{
	using namespace Durin;
	FScopedOfflinePreparation Offline;
	const auto InputId = FGuid::NewGuid();
	TStrongObjectPtr<DMaterialExpressionFunctionInput> Input(NewObject<DMaterialExpressionFunctionInput>(Durin::GetTransientPackage(), "Input"));
	Input->Id = FGuid::NewGuid();
	Input->Port = {.Id = InputId, .Type = EMaterialProgramValueType::Float3, .Name = "Input"};
	TStrongObjectPtr<DMaterialExpressionFunctionOutput> Output(NewObject<DMaterialExpressionFunctionOutput>(Durin::GetTransientPackage(), "Output"));
	Output->Id = FGuid::NewGuid(); Output->Source = {Input.Get()};
	Output->Port = {.Id = FGuid::NewGuid(), .Type = EMaterialProgramValueType::Float3, .Name = "Output"};
	auto* Unused = NewObject<DMaterialExpressionScalarConstant>();
	Unused->Id = FGuid::NewGuid();
	Unused->Value = std::numeric_limits<float>::infinity();
	const std::array<DMaterialExpression*, 3> Expressions{Input.Get(), Output.Get(), Unused};
	TStrongObjectPtr<DMaterialFunction> Function(NewObject<DMaterialFunction>());
	ASSERT_TRUE(Function->SetFunctionExpressions(Expressions));
	Input->Port.Id = {};
	EXPECT_FALSE(Function->SetFunctionExpressions(Expressions));
	Input->Port.Id = InputId;
	EXPECT_FALSE(Function->SetFunctionExpressions(std::span(Expressions).first(1)));
}

TEST(FMaterialExpressionTests, AppendLowersInOrderAndInfersWidthWithoutCachedType)
{
	using namespace Durin;
	TStrongObjectPtr<DMaterialExpressionAppendVector> Append(NewObject<DMaterialExpressionAppendVector>());
	auto* First = NewObject<DMaterialExpressionVector2Constant>();
	auto* Second = NewObject<DMaterialExpressionVector2Constant>();
	auto* Triple = NewObject<DMaterialExpressionVector3Constant>();
	auto* Scalar = NewObject<DMaterialExpressionScalarConstant>();
	First->Value = {1.f, 2.f}; Second->Value = {3.f, 4.f};
	const std::array<DMaterialExpression*, 5> Expressions{First, Second, Triple, Scalar, Append.Get()};
	for (auto* Expression : Expressions) Expression->Id = FGuid::NewGuid();
	Append->A = {First}; Append->B = {Second};
	const std::array Roots{FMaterialExpressionInput{Append.Get()}};
	const auto Built = MIR::BuildGraph(Roots);
	ASSERT_TRUE(Built);
	const auto& Result = Built.IR.GetValues()[Built.Roots.front()];
	EXPECT_EQ(Result.Get<MIR::FComposite>().Op, MIR::EComposite::MakeFloat4);
	EXPECT_EQ(Result.ResultType, EMaterialProgramValueType::Float4);
	ASSERT_EQ(Result.GetUses().size(), 4u);
	for (uint8 Channel = 0; Channel < 4; ++Channel)
	{
		const auto& Selection = Built.IR.GetValues()[Result.GetUses()[Channel]];
		EXPECT_EQ(Selection.GetKind(), MIR::EValueKind::Swizzle);
		EXPECT_EQ(Selection.Get<Durin::MIR::FSwizzle>().Components[0], Channel % 2);
		const auto& Source = Built.IR.GetValues()[Selection.GetUses().front()];
		EXPECT_FLOAT_EQ(Source.Get<Durin::MIR::FConstant>().Literal.X, Channel < 2 ? 1.f : 3.f);
	}
	Append->B = {Triple};
	EXPECT_FALSE(MIR::BuildGraph(Roots));
	Append->B = {Scalar};
	const auto Three = MIR::BuildGraph(Roots);
	ASSERT_TRUE(Three);
	EXPECT_EQ(Three.IR.GetValues()[Three.Roots.front()].ResultType, EMaterialProgramValueType::Float3);
	Append->B = {};
	auto Two = MIR::BuildGraph(Roots);
	ASSERT_TRUE(Two);
	EXPECT_EQ(Two.IR.GetValues()[Two.Roots.front()].ResultType, EMaterialProgramValueType::Float2);
	Append->A = {Scalar};
	EXPECT_FALSE(MIR::BuildGraph(Roots));
	Append->A = {};
	Append->B = {First};
	EXPECT_FALSE(MIR::BuildGraph(Roots));
	Append->A = {First};
	Append->B = {Scalar};
	auto* Nested = NewObject<DMaterialExpressionAppendVector>();
	Nested->A = {Append.Get()};
	Nested->B = {Scalar};
	EXPECT_EQ(Nested->GetOutputValueType(0), EMaterialProgramValueType::Float4);
	Append->A = {Nested};
	EXPECT_EQ(Nested->GetOutputValueType(0), EMaterialProgramValueType::Float2);
}

TEST(FMaterialExpressionTests, GraphLoadValidationOwnsCompleteFunctionDiagnostics)
{
	using namespace Durin;
	FScopedOfflinePreparation Offline;
	TStrongObjectPtr<DMaterialFunction> Function(NewObject<DMaterialFunction>());
	DMaterialExpressionFunctionOutput* Output = nullptr;
	for (const auto& Expression : Function->GetExpressionCollection().Expressions)
		if (auto* Candidate = Cast<DMaterialExpressionFunctionOutput>(Expression.Get())) { Output = Candidate; break; }
	ASSERT_NE(Output, nullptr);
	const auto Before = Output->Port.Id;
	Output->Port.Id = {};
	const auto Result = Function->ValidateLoadedObjectGraph({});
	ASSERT_FALSE(Result);
	EXPECT_EQ(Result.error().ObjectPath, Function->GetObjectPath());
	const auto Cause = std::dynamic_pointer_cast<const FMaterialObjectValidationCause>(Result.error().Cause);
	ASSERT_TRUE(Cause);
	ASSERT_FALSE(Cause->Diagnostics.empty());
	EXPECT_EQ(Cause->Format(), FormatMaterialProgramDiagnostics(Cause->Diagnostics));
	const auto Diagnostics = Cause->Diagnostics;
	Output->Port.Id = Before;
	ASSERT_TRUE(Function->ValidateLoadedObjectGraph({}));
	EXPECT_EQ(Cause->Diagnostics, Diagnostics);
}

TEST(FMaterialExpressionTests, StaticBoolMisuseReportsTheNumericConsumer)
{
	using namespace Durin;
	auto* Selector = NewObject<DMaterialExpressionStaticBool>();
	auto* Add = NewObject<DMaterialExpressionAdd>();
	Selector->Id = FGuid::NewGuid();
	Selector->DeclarationId = FGuid::NewGuid();
	Add->Id = FGuid::NewGuid();
	Add->A = {Selector};
	const auto Built = MIR::BuildGraph(std::array{FMaterialExpressionInput{Add}});
	ASSERT_FALSE(Built);
	ASSERT_EQ(Built.Diagnostics.size(), 1u);
	EXPECT_EQ(Built.Diagnostics.front().NodeId, Add->Id);
}

TEST(FMaterialExpressionTests, NumericConsumersRejectTextureIndicesOnlyOnVisitedBranches)
{
	using namespace Durin;
	auto* Texture = NewObject<DMaterialExpressionTextureParameter>();
	auto* Quality = NewObject<DMaterialExpressionQualitySwitch>();
	auto* Vector = NewObject<DMaterialExpressionMakeVector2>();
	const std::array<DMaterialExpression*, 3> Nodes{Texture, Quality, Vector};
	for (auto* Node : Nodes) Node->Id = FGuid::NewGuid();
	Texture->Metadata = {.Id = FGuid::NewGuid(), .Name = "Resource"};
	Quality->Low = {Texture};
	const std::array Roots{FMaterialExpressionInput{Quality}};
	ASSERT_TRUE(MIR::BuildGraph(Roots, {.Quality = EMaterialQualityLevel::High}));
	const auto Low = MIR::BuildGraph(Roots, {.Quality = EMaterialQualityLevel::Low});
	ASSERT_FALSE(Low);
	ASSERT_EQ(Low.Diagnostics.size(), 1u);
	EXPECT_EQ(Low.Diagnostics.front().NodeId, Quality->Id);

	Vector->X = {Texture};
	const auto Cast = MIR::BuildGraph(std::array{FMaterialExpressionInput{Vector}});
	ASSERT_FALSE(Cast);
	ASSERT_EQ(Cast.Diagnostics.size(), 1u);
	EXPECT_EQ(Cast.Diagnostics.front().NodeId, Vector->Id);
}

TEST(FMaterialExpressionTests, SwitchesDeferUnusedInputsUntilSelected)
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
	Feature->SM6 = {Texture};
	Feature->DefaultValue.Constant.clear();
	const std::array Roots{FMaterialExpressionInput{Feature}};
	const auto Built = MIR::BuildGraph(Roots);
	ASSERT_TRUE(Built);
	EXPECT_EQ(Built.IR.GetValues().size(), 1u);
	EXPECT_FALSE(MIR::BuildGraph(Roots, {.StaticBools = {{Bool->DeclarationId, true}}}));
	EXPECT_FALSE(MIR::BuildGraph(Roots, {.FeatureLevel = ERHIFeatureLevel::SM6}));
	EXPECT_FALSE(MIR::BuildGraph(Roots, {.FeatureLevel = ERHIFeatureLevel::ES3_1}));
}

TEST(FMaterialExpressionTests, SwitchesForwardTheSelectedBranchTypeAndReflectRequiresMatchingVectors)
{
	using namespace Durin;
	using Type = EMaterialProgramValueType;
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
	Switch->Condition = {Bool};
	Switch->FalseValue = {Pair};
	Switch->TrueValue = {Triple};
	Quality->High = {Switch};
	Feature->DefaultValue.SetConstant({1, 2, 3, 4});
	Feature->SM5 = {Quality};
	Reflect->Incident = {Feature};
	const auto Check = [&](DMaterialExpression* Node, const MIR::FBuildEnvironment& Env, Type Expected) {
		const auto Result = MIR::BuildGraph(std::array{FMaterialExpressionInput{Node}}, Env);
		ASSERT_TRUE(Result) << Result.Diagnostics.front().Message;
		EXPECT_EQ(Result.IR.GetValues().at(Result.Roots.front()).ResultType, Expected);
	};

	EXPECT_EQ(Reflect->GetOutputValueType(0), Type::Float2);
	Check(Reflect, {}, Type::Float2);
	Bool->DefaultValue = true;
	EXPECT_EQ(Reflect->GetOutputValueType(0), Type::Float3);
	Check(Reflect, {}, Type::Float3);
	Check(Feature, {.StaticBools = {{Bool->DeclarationId, false}}}, Type::Float2);
	Check(Feature, {.Quality = EMaterialQualityLevel::Low}, Type::Float);
	Check(Feature, {.FeatureLevel = ERHIFeatureLevel::SM6}, Type::Float4);
	Reflect->Normal = {Pair};
	EXPECT_FALSE(MIR::BuildGraph(std::array{FMaterialExpressionInput{Reflect}}));
	Reflect->Normal = {Triple};
	Check(Reflect, {}, Type::Float3);
}

TEST(FMaterialExpressionTests, TernaryWidthsFollowActiveOperandsAndDefaults)
{
	using namespace Durin;
	using Type = EMaterialProgramValueType;
	auto* Scalar = NewObject<DMaterialExpressionScalarConstant>();
	auto* Pair = NewObject<DMaterialExpressionVector2Constant>();
	auto* Triple = NewObject<DMaterialExpressionVector3Constant>();
	Scalar->Value = .5f;
	Pair->Value = {.25f, .75f};
	Triple->Value = {1, 2, 3};
	auto* Clamp = NewObject<DMaterialExpressionClamp>();
	auto* Smooth = NewObject<DMaterialExpressionSmoothStep>();
	auto* Lerp = NewObject<DMaterialExpressionLerp>();
	for (auto* Node : std::array<DMaterialExpression*, 6>{Scalar, Pair, Triple, Clamp, Smooth, Lerp}) Node->Id = FGuid::NewGuid();

	const auto Check = [&](DMaterialExpression* Node, Type Expected) {
		EXPECT_EQ(Node->GetOutputValueType(0), Expected);
		const auto Built = MIR::BuildGraph(std::array{FMaterialExpressionInput{Node}});
		EXPECT_TRUE(Built);
		if (Built) EXPECT_EQ(Built.IR.GetValues()[Built.Roots.front()].ResultType, Expected);
		return Built;
	};
	Clamp->Input = {Scalar};
	Clamp->Min = {Pair};
	Clamp->Max = {Triple};
	Check(Clamp, Type::Float3);
	Clamp->ClampMode = EMaterialClampMode::ClampMin;
	Check(Clamp, Type::Float2);
	Clamp->Min = {};
	Check(Clamp, Type::Float);
	Clamp->ClampMode = EMaterialClampMode::ClampMax;
	Check(Clamp, Type::Float3);
	Smooth->Value = {Pair};
	const auto Folded = Check(Smooth, Type::Float2);
	ASSERT_TRUE(Folded);
	const auto& Value = Folded.IR.GetValues()[Folded.Roots.front()];
	ASSERT_EQ(Value.GetKind(), MIR::EValueKind::Constant);
	EXPECT_FLOAT_EQ(Value.Get<Durin::MIR::FConstant>().Literal.X, .15625f);
	EXPECT_FLOAT_EQ(Value.Get<Durin::MIR::FConstant>().Literal.Y, .84375f);
	Smooth->Max = {Triple};
	Check(Smooth, Type::Float3);
	Smooth->Value = Smooth->Max = {};
	Check(Smooth, Type::Float);
	Lerp->A = {Triple};
	const auto ScalarAlpha = Check(Lerp, Type::Float3);
	ASSERT_TRUE(ScalarAlpha);
	const auto& Weight = ScalarAlpha.IR.GetValues()[ScalarAlpha.IR.GetValues()[ScalarAlpha.Roots.front()].GetUses()[2]];
	ASSERT_EQ(Weight.Get<MIR::FComposite>().Op, MIR::EComposite::Splat3);
	EXPECT_FLOAT_EQ(ScalarAlpha.IR.GetValues()[Weight.GetUses().front()].Get<Durin::MIR::FConstant>().Literal.X, .5f);
	Lerp->Alpha = {Pair};
	const auto Mixed = Check(Lerp, Type::Float3);
	ASSERT_TRUE(Mixed);
	const auto& Padded = Mixed.IR.GetValues()[Mixed.IR.GetValues()[Mixed.Roots.front()].GetUses()[2]];
	ASSERT_EQ(Padded.Get<MIR::FComposite>().Op, MIR::EComposite::MakeFloat3);
	EXPECT_FLOAT_EQ(Mixed.IR.GetValues()[Padded.GetUses()[2]].Get<Durin::MIR::FConstant>().Literal.X, 0.f);
}

TEST(FMaterialExpressionTests, ClampModesEmitTheirActiveBoundsAndRequireAValue)
{
	using namespace Durin;
	TStrongObjectPtr<DMaterialExpressionClamp> Clamp(NewObject<DMaterialExpressionClamp>());
	TStrongObjectPtr<DMaterialExpressionScalarConstant> Value(NewObject<DMaterialExpressionScalarConstant>());
	Value->Id = FGuid::NewGuid();
	Clamp->Id = FGuid::NewGuid();
	const auto Build = [&] { return MIR::BuildGraph(std::array{FMaterialExpressionInput{Clamp.Get()}}); };
	EXPECT_FALSE(Build());
	Clamp->Input = {Value.Get()};
	Clamp->MinDefault = .2f;
	Clamp->MaxDefault = .8f;
	for (const auto [Mode, Opcode] : {std::pair{EMaterialClampMode::Clamp, MIR::EOperator::Clamp},
		std::pair{EMaterialClampMode::ClampMin, MIR::EOperator::Maximum},
		std::pair{EMaterialClampMode::ClampMax, MIR::EOperator::Minimum}})
	{
		Clamp->ClampMode = Mode;
		EXPECT_EQ(Clamp->GetInputInfo(1).bActive, Mode != EMaterialClampMode::ClampMax);
		EXPECT_EQ(Clamp->GetInputInfo(2).bActive, Mode != EMaterialClampMode::ClampMin);
		const auto Result = Build();
		ASSERT_TRUE(Result);
		const auto& Op = Result.IR.GetValues()[Result.Roots[0]];
		EXPECT_EQ(Op.Get<MIR::FOperator>().Op, Opcode);
		ASSERT_EQ(Op.GetUses().size(), Mode == EMaterialClampMode::Clamp ? 3u : 2u);
		EXPECT_EQ(Result.IR.GetValues()[Op.GetUses()[1]].Get<Durin::MIR::FConstant>().Literal.X, Mode == EMaterialClampMode::ClampMax ? .8f : .2f);
		if (Mode == EMaterialClampMode::Clamp) EXPECT_EQ(Result.IR.GetValues()[Op.GetUses()[2]].Get<Durin::MIR::FConstant>().Literal.X, .8f);
	}
}

TEST(FMaterialExpressionTests, LerpCombinesVertexNormalAndPlainConstant)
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
	const std::array Roots{FMaterialExpressionInput{Lerp}, FMaterialExpressionInput{Literal}};
	const auto Result = MIR::BuildGraph(Roots);
	ASSERT_TRUE(Result);
	EXPECT_EQ(Result.IR.GetValues()[Result.Roots[0]].LegalStages, EMaterialEvaluationStage::Vertex);
}

TEST(FMaterialExpressionTests, VectorParameterPinsSelectChannelsFromOneFullWidthParameter)
{
	using namespace Durin;
	using Type = EMaterialProgramValueType;
	auto* Vector = NewObject<DMaterialExpressionVector4Parameter>();
	Vector->Id = FGuid::NewGuid();
	Vector->Metadata = {.Id = FGuid::NewGuid(), .Name = "Tint"};
	constexpr std::array Names{"RGB", "R", "G", "B", "A", "RGBA"};
	std::vector<FMaterialExpressionInput> Roots;
	for (int32 Pin = 0; Pin < 6; ++Pin)
	{
		const auto Output = Vector->GetOutput(Pin);
		ASSERT_TRUE(Output);
		EXPECT_EQ(Output->Name, Names[Pin]);
		Roots.emplace_back(Vector, Output->StoredIndex.value_or(Pin));
	}
	EXPECT_EQ(Roots.back().OutputIndex, 5);
	const auto Built = MIR::BuildGraph(Roots);
	ASSERT_TRUE(Built);
	const auto Full = Built.Roots.back();
	EXPECT_EQ(Built.IR.GetValues()[Full].Get<MIR::FParameter>().Op, MIR::EParameter::Parameter);
	EXPECT_EQ(Built.IR.GetValues()[Full].ResultType, Type::Float4);
	for (uint8 Pin = 0; Pin < 5; ++Pin)
	{
		const auto& Node = Built.IR.GetValues()[Built.Roots[Pin]];
		EXPECT_TRUE(std::ranges::equal(Node.GetUses(), std::array{Full}));
		EXPECT_EQ(Node.ResultType, Pin == 0 ? Type::Float3 : Type::Float);
		const auto& Mask = Node.Get<MIR::FSwizzle>();
		EXPECT_EQ(Mask.Length, Pin ? 1 : 3);
		EXPECT_EQ(Mask.Components, (Pin ? std::array<uint8, 4>{static_cast<uint8>(Pin - 1)}
			: std::array<uint8, 4>{0, 1, 2}));
	}
}

TEST(FMaterialExpressionTests, ComponentMasksBuildTheSelectedChannelsInRGBAOrder)
{
	using namespace Durin;
	auto* Source = NewObject<DMaterialExpressionVector4Constant>();
	auto* Mask = NewObject<DMaterialExpressionComponentMask>();
	Source->Id = FGuid::NewGuid();
	Source->Value = {2, 3, 5, 7};
	Mask->Id = FGuid::NewGuid();
	const auto Build = [&](DMaterialExpression* Node) {
		return MIR::BuildGraph(std::array{FMaterialExpressionInput{Node}});
	};
	EXPECT_FALSE(Build(Mask));
	Mask->Input = {Source};
	for (uint8 Bits = 0; Bits < 16; ++Bits)
	{
		SCOPED_TRACE(Bits);
		std::array<bool, 4> Channels{};
		std::vector<uint8> Expected;
		for (uint8 Lane = 0; Lane < Channels.size(); ++Lane)
			if ((Channels[Lane] = (Bits & (1u << Lane)) != 0)) Expected.push_back(Lane);
		Mask->SetChannels(Channels);
		const auto Result = Build(Mask);
		if (!Bits) { EXPECT_FALSE(Result); continue; }
		ASSERT_TRUE(Result);
		const auto& Root = Result.IR.GetValues()[Result.Roots[0]];
		if (Bits == 15)
		{
			ASSERT_TRUE(Root.As<MIR::FConstant>());
			EXPECT_EQ(Root.Get<MIR::FConstant>().Literal, (FMaterialProgramLiteral{2, 3, 5, 7}));
			continue;
		}
		const auto& Selection = Root.Get<MIR::FSwizzle>();
		ASSERT_EQ(Selection.Length, Expected.size());
		EXPECT_TRUE(std::ranges::equal(std::span(Selection.Components).first(Selection.Length), Expected));
	}
}

TEST(FMaterialExpressionTests, GeometryInputsUseTheOperandWidthsAndRequireConnections)
{
	using namespace Durin;

	using Type = EMaterialProgramValueType;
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
		return MIR::BuildGraph(std::array{FMaterialExpressionInput{Node}});
	};
	for (auto* Node : std::array<DMaterialExpression*, 4>{Dot, Cross, Length, Distance})
		EXPECT_FALSE(Build(Node));
	Length->Input = {Scalar};
	Dot->A = Dot->B = Distance->A = Distance->B = {Scalar};
	const auto CheckScalar = [&](DMaterialExpression* Node, float Expected) {
		const auto Result = Build(Node);
		ASSERT_TRUE(Result);
		const auto& Root = Result.IR.GetValues()[Result.Roots.front()];
		ASSERT_EQ(Root.GetKind(), MIR::EValueKind::Constant);
		EXPECT_FLOAT_EQ(Root.Get<Durin::MIR::FConstant>().Literal.X, Expected);
	};
	CheckScalar(Length, 3.f);
	CheckScalar(Dot, 9.f);
	CheckScalar(Distance, 0.f);
	Scalar->Value = -1.e30f;
	CheckScalar(Length, 1.e30f);

	// B is zero-extended for both products, whereas Distance widens either operand.
	const auto CheckPadding = [&](DMaterialExpression* Node, uint32 Slot) {
		const auto Result = Build(Node);
		ASSERT_TRUE(Result);
		const auto& Root = Result.IR.GetValues()[Result.Roots.front()];
		const auto& Padded = Result.IR.GetValues()[Root.GetUses()[Slot]];
		ASSERT_EQ(Padded.Get<MIR::FComposite>().Op, MIR::EComposite::MakeFloat3);
		ASSERT_EQ(Padded.GetUses().size(), 3u);
		for (uint8 Lane = 0; Lane < 2; ++Lane)
			EXPECT_EQ(Result.IR.GetValues()[Padded.GetUses()[Lane]].Get<Durin::MIR::FSwizzle>().Components[0], Lane);
		const auto& Zero = Result.IR.GetValues()[Padded.GetUses()[2]];
		ASSERT_EQ(Zero.GetKind(), MIR::EValueKind::Constant);
		EXPECT_FLOAT_EQ(Zero.Get<Durin::MIR::FConstant>().Literal.X, 0.f);
	};
	Dot->A = Cross->A = Distance->B = {Triple};
	Dot->B = Cross->B = Distance->A = {Pair};
	CheckPadding(Dot, 1);
	CheckPadding(Cross, 1);
	CheckPadding(Distance, 0);
	Cross->A = {Pair};
	EXPECT_FALSE(Build(Cross));
	Dot->A = {Pair};
	Dot->B = {Triple};
	const auto Truncated = Build(Dot);
	ASSERT_TRUE(Truncated);
	const auto& Swizzle = Truncated.IR.GetValues()[Truncated.IR.GetValues()[Truncated.Roots.front()].GetUses()[1]];
	ASSERT_EQ(Swizzle.GetKind(), MIR::EValueKind::Swizzle);
	EXPECT_EQ(Swizzle.ResultType, Type::Float2);
}

TEST(FMaterialExpressionTests, TrigonometricPeriodsScaleTheAngleAndScalarNormalizeReturnsOne)
{
	using namespace Durin;
	auto* Source = NewObject<DMaterialExpressionScalarConstant>();
	Source->Id = FGuid::NewGuid();
	Source->Value = -.25f;
	const auto Build = [&](DMaterialExpression* Node) {
		return MIR::BuildGraph(std::array{FMaterialExpressionInput{Node}});
	};
	const auto Check = [&]<class T>(MIR::EOperator Opcode) {
		auto* Trig = NewObject<T>();
		Trig->Id = FGuid::NewGuid();
		EXPECT_EQ(Trig->Period, 1.f);
		EXPECT_FALSE(Build(Trig));
		Trig->Input = {Source};
		for (float Period : {1.f, 4.f, 0.f, -1.f})
		{
			Trig->Period = Period;
			const auto Result = Build(Trig);
			ASSERT_TRUE(Result);
			const auto& Op = Result.IR.GetValues()[Result.Roots.front()];
			ASSERT_EQ(Op.template Get<MIR::FOperator>().Op, Opcode);
			const auto& Angle = Result.IR.GetValues()[Op.GetUses().front()];
			if (Period > 0.f)
			{
				ASSERT_EQ(Angle.template Get<MIR::FOperator>().Op, MIR::EOperator::Multiply);
				EXPECT_FLOAT_EQ(Result.IR.GetValues()[Angle.GetUses()[0]].template Get<Durin::MIR::FConstant>().Literal.X, Source->Value);
				EXPECT_FLOAT_EQ(Result.IR.GetValues()[Angle.GetUses()[1]].template Get<Durin::MIR::FConstant>().Literal.X, 6.28318530718f / Period);
			}
			else EXPECT_FLOAT_EQ(Angle.template Get<Durin::MIR::FConstant>().Literal.X, Source->Value);
		}
	};
	Check.operator()<DMaterialExpressionSine>(MIR::EOperator::Sine);
	Check.operator()<DMaterialExpressionCosine>(MIR::EOperator::Cosine);
	auto* Normalize = NewObject<DMaterialExpressionNormalize>();
	Normalize->Id = FGuid::NewGuid();
	EXPECT_FALSE(Build(Normalize));
	Normalize->VectorInput = {Source};
	for (float Value : {-1.f, 0.f, 1.f})
	{
		Source->Value = Value;
		const auto Result = Build(Normalize);
		ASSERT_TRUE(Result);
		const auto& Op = Result.IR.GetValues()[Result.Roots.front()];
		ASSERT_EQ(Op.GetKind(), MIR::EValueKind::Constant);
		EXPECT_EQ(Op.Get<Durin::MIR::FConstant>().Literal.X, 1.f);
	}
}

TEST(FMaterialExpressionTests, UnaryArithmeticStoresConnectionsAndOneMinusDefaultsToZero)
{
	using namespace Durin;
	auto* Source = NewObject<DMaterialExpressionScalarConstant>();
	Source->Id = FGuid::NewGuid();
	Source->Value = 2.f;
	auto* Vector = NewObject<DMaterialExpressionVector3Constant>();
	Vector->Id = FGuid::NewGuid();
	Vector->Value = {1, 2, 3};
	for (auto* Class : {DMaterialExpressionAbsolute::StaticClass(), DMaterialExpressionSqrt::StaticClass(),
		DMaterialExpressionExp::StaticClass(), DMaterialExpressionLog::StaticClass(), DMaterialExpressionFloor::StaticClass(),
		DMaterialExpressionCeil::StaticClass(), DMaterialExpressionRound::StaticClass(), DMaterialExpressionFrac::StaticClass(),
		DMaterialExpressionSign::StaticClass(), DMaterialExpressionOneMinus::StaticClass(), DMaterialExpressionNormalize::StaticClass(),
		DMaterialExpressionSaturate::StaticClass(), DMaterialExpressionSine::StaticClass(), DMaterialExpressionCosine::StaticClass()})
	{
		SCOPED_TRACE(Class->GetQualifiedName().ToString());
		auto* Node = NewObject<DMaterialExpression>(Class, Durin::GetTransientPackage(), NAME_None);
		Node->Id = FGuid::NewGuid();
		const auto Build = [&] { return MIR::BuildGraph(std::array{FMaterialExpressionInput{Node}}); };
		ASSERT_EQ(Node->GetAuthoredInputCount(), 1u);
		ASSERT_TRUE(Node->GetInput(0));
		EXPECT_FALSE(Node->GetNumericInputDefault(0));
		if (Class == DMaterialExpressionOneMinus::StaticClass())
		{
			EXPECT_FALSE(Node->IsInputConnectionRequired(0));
			const auto Result = Build();
			ASSERT_TRUE(Result);
			const auto& Op = Result.IR.GetValues()[Result.Roots.front()];
			ASSERT_EQ(Op.Get<MIR::FOperator>().Op, MIR::EOperator::OneMinus);
			EXPECT_EQ(Result.IR.GetValues()[Op.GetUses().front()].Get<Durin::MIR::FConstant>().Literal.X, 0.f);
		}
		else
		{
			EXPECT_TRUE(Node->IsInputConnectionRequired(0));
			EXPECT_FALSE(Build());
		}
		*Node->GetInput(0) = {Vector};
		EXPECT_EQ(Node->GetOutputValueType(0), EMaterialProgramValueType::Float3);
		const auto Wide = Build();
		ASSERT_TRUE(Wide);
		EXPECT_EQ(Wide.IR.GetValues()[Wide.Roots.front()].ResultType, EMaterialProgramValueType::Float3);
		*Node->GetInput(0) = {Source};
		const auto Narrow = Build();
		ASSERT_TRUE(Narrow);
		EXPECT_EQ(Node->GetOutputValueType(0), EMaterialProgramValueType::Float);
		EXPECT_EQ(Narrow.IR.GetValues()[Narrow.Roots.front()].ResultType, EMaterialProgramValueType::Float);
		if (Class == DMaterialExpressionRound::StaticClass())
		{
			Source->Value = -1.5f;
			const auto Rounded = Build();
			ASSERT_TRUE(Rounded);
			EXPECT_EQ(Rounded.IR.GetValues()[Rounded.Roots.front()].Get<Durin::MIR::FConstant>().Literal.X, -1.f);
			Source->Value = 2.f;
		}
	}
}

TEST(FMaterialExpressionTests, PowerFmodAndStepUseTheirDeclaredPinsAndDefaults)
{
	using namespace Durin;
	auto* Base = NewObject<DMaterialExpressionScalarConstant>();
	auto* Divisor = NewObject<DMaterialExpressionScalarConstant>();
	auto* Power = NewObject<DMaterialExpressionPow>();
	auto* Remainder = NewObject<DMaterialExpressionFmod>();
	auto* Step = NewObject<DMaterialExpressionStep>();
	const auto Build = [&](DMaterialExpression* Node) {
		return MIR::BuildGraph(std::array{FMaterialExpressionInput{Node}});
	};
	for (auto* Node : std::array<DMaterialExpression*, 5>{Base, Divisor, Power, Remainder, Step}) Node->Id = FGuid::NewGuid();
	EXPECT_FALSE(Build(Power));
	Power->Base = {Base};
	const auto ExpectLiteral = [&](DMaterialExpression* Node, float Expected) {
		const auto Graph = Build(Node);
		ASSERT_TRUE(Graph);
		const auto& Root = Graph.IR.GetValues()[Graph.Roots.front()];
		ASSERT_EQ(Root.GetKind(), MIR::EValueKind::Constant);
		EXPECT_FLOAT_EQ(Root.Get<Durin::MIR::FConstant>().Literal.X, Expected);
	};
	Base->Value = 3.f;
	ExpectLiteral(Power, 9.f);
	Power->ConstExponent = -1.f;
	for (const float Small : {-2.f, 0.f, 2.980233e-8f})
	{
		Base->Value = Small;
		ExpectLiteral(Power, 0.f);
	}
	Remainder->A = {Base};
	EXPECT_FALSE(Build(Remainder));
	Base->Value = 8.f;
	Divisor->Value = 3.f;
	Remainder->B = {Divisor};
	ExpectLiteral(Remainder, 2.f);
	Remainder->A = {};
	EXPECT_FALSE(Build(Remainder));
	EXPECT_EQ(Step->GetInput(0), &Step->Y);
	EXPECT_EQ(Step->GetInput(1), &Step->X);
	ExpectLiteral(Step, 1.f);
	Step->ConstY = 2.f;
	ExpectLiteral(Step, 0.f);
	Step->ConstX = 2.f;
	ExpectLiteral(Step, 1.f);
	auto* Pair = NewObject<DMaterialExpressionVector2Constant>();
	auto* Triple = NewObject<DMaterialExpressionVector3Constant>();
	Pair->Id = FGuid::NewGuid();
	Triple->Id = FGuid::NewGuid();
	Pair->Value = {4, 6};
	Triple->Value = {2, 3, 1};
	for (auto* Node : std::array<DMaterialExpression*, 3>{Power, Remainder, Step})
	{
		SCOPED_TRACE(Node->GetClass()->GetName());
		*Node->GetInput(0) = {Pair};
		*Node->GetInput(1) = {Triple};
		const auto Wide = MIR::BuildGraph(std::array{FMaterialExpressionInput{Node}});
		ASSERT_TRUE(Wide);
		EXPECT_EQ(Node->GetOutputValueType(0), EMaterialProgramValueType::Float3);
		const auto& Op = Wide.IR.GetValues()[Wide.Roots.front()];
		EXPECT_EQ(Op.ResultType, EMaterialProgramValueType::Float3);
		ASSERT_EQ(Op.GetUses().size(), 2u);
		EXPECT_EQ(Wide.IR.GetValues()[Op.GetUses()[0]].Get<MIR::FComposite>().Op, MIR::EComposite::MakeFloat3);
		EXPECT_FLOAT_EQ(Wide.IR.GetValues()[Op.GetUses()[1]].Get<Durin::MIR::FConstant>().Literal.X, 2.f);
	}
}

TEST(FMaterialExpressionTests, GroupedConstantsPreserveConnectionPrecedenceAndRetainedState)
{
	using namespace Durin;
	TStrongObjectPtr<DMaterialExpressionScalarConstant> Source(NewObject<DMaterialExpressionScalarConstant>());
	TStrongObjectPtr<DMaterialExpressionNegate> Negate(NewObject<DMaterialExpressionNegate>());
	Source->Id = FGuid::NewGuid(); Source->Value = 7.f;
	Negate->Id = FGuid::NewGuid(); Negate->Input.SetConstant({3.f});
	Negate->Input.Connection = {Source.Get()};
	const auto Build = [&] { return MIR::BuildGraph(std::array{FMaterialExpressionInput{Negate.Get()}}); };
	for (bool Enabled : {false, true})
	{
		Negate->Input.UseConstant = Enabled;
		const auto Result = Build();
		ASSERT_TRUE(Result);
		const auto& Op = Result.IR.GetValues()[Result.Roots[0]];
		ASSERT_EQ(Op.Get<MIR::FOperator>().Op, MIR::EOperator::Negate);
		EXPECT_FLOAT_EQ(Result.IR.GetValues()[Op.GetUses()[0]].Get<Durin::MIR::FConstant>().Literal.X, 7.f);
	}
	Negate->Input.Connection = {};
	for (bool Enabled : {false, true})
	{
		Negate->Input.UseConstant = Enabled;
		const auto Result = Build();
		ASSERT_TRUE(Result);
		const auto& Op = Result.IR.GetValues()[Result.Roots[0]];
		ASSERT_EQ(Op.Get<MIR::FOperator>().Op, MIR::EOperator::Negate);
		EXPECT_FLOAT_EQ(Result.IR.GetValues()[Op.GetUses()[0]].Get<Durin::MIR::FConstant>().Literal.X, Enabled ? 3.f : 0.f);
		EXPECT_EQ(Negate->Input.Constant, (std::vector<float>{3.f}));
	}
	Negate->Input.Connection = {Source.Get()}; Negate->Input.UseConstant = false;
	Negate->Input.Constant = {std::numeric_limits<float>::infinity()};
	EXPECT_FALSE(Build());
	Negate->Input.Constant.clear();
	EXPECT_FALSE(Build());
}

TEST(FMaterialExpressionTests, ClassDescriptionsPreserveAuthoredShapesWithoutOwningExpressions)
{
	using namespace Durin;
	const auto Descriptions = GetMaterialExpressionDescriptions();
	EXPECT_EQ(Descriptions.data(), GetMaterialExpressionDescriptions().data());
	std::set<const DClass*> Classes;
	for (const auto& Description : Descriptions)
	{
		ASSERT_NE(Description.ExpressionClass, nullptr);
		EXPECT_TRUE(Classes.insert(Description.ExpressionClass).second);
		EXPECT_EQ(FindMaterialExpressionDescription(Description.ExpressionClass), &Description);
		EXPECT_FALSE(Description.Name.empty());
		EXPECT_FALSE(Description.Description.empty());
		EXPECT_NE(Description.Name, "UV Channel");
		EXPECT_NE(Description.Name, "Decode Normal RG");
		TStrongObjectPtr<DMaterialExpression> Expression(NewObject<DMaterialExpression>(Description.ExpressionClass, Durin::GetTransientPackage(), NAME_None));
		ASSERT_TRUE(Expression);
		const auto* Default = Cast<DMaterialExpression>(Description.ExpressionClass->GetDefaultObject());
		ASSERT_NE(Default, nullptr);
		EXPECT_EQ(Default->GetAuthoredInputCount(), Expression->GetAuthoredInputCount());
	}
	EXPECT_EQ(FindMaterialExpressionDescription(DMaterialExpression::StaticClass()), nullptr);
	EXPECT_EQ(FindMaterialExpressionDescription(nullptr), nullptr);
	const auto* UV = FindMaterialExpressionDescription(DMaterialExpressionTextureCoordinates::StaticClass());
	ASSERT_NE(UV, nullptr);
	EXPECT_EQ(Cast<DMaterialExpression>(UV->ExpressionClass->GetDefaultObject())->GetOutputValueType(0), EMaterialProgramValueType::Float2);
	EXPECT_EQ(Cast<DMaterialExpression>(UV->ExpressionClass->GetDefaultObject())->GetInputInfo(0).GetCatalogName(), "Channel");
	EXPECT_EQ(UV->SearchKeywords, "UV Channel UVChannel");
	const auto* Scalar = FindMaterialExpressionDescription(DMaterialExpressionScalarConstant::StaticClass());
	const auto* Vector = FindMaterialExpressionDescription(DMaterialExpressionVector3Constant::StaticClass());
	ASSERT_NE(Scalar, nullptr); ASSERT_NE(Vector, nullptr);
	EXPECT_NE(Scalar, Vector);
	EXPECT_EQ(Cast<DMaterialExpression>(Scalar->ExpressionClass->GetDefaultObject())->GetOutputValueType(0), EMaterialProgramValueType::Float);
	EXPECT_EQ(Cast<DMaterialExpression>(Vector->ExpressionClass->GetDefaultObject())->GetOutputValueType(0), EMaterialProgramValueType::Float3);
	const auto* Add = FindMaterialExpressionDescription(DMaterialExpressionAdd::StaticClass());
	ASSERT_NE(Add, nullptr);
	const auto* Default = Cast<DMaterialExpression>(Add->ExpressionClass->GetDefaultObject());
	EXPECT_EQ(Default->GetInputName(0), "A");
	EXPECT_EQ(Default->GetInputName(1), "B");
	EXPECT_EQ(Default->GetInputInfo(0).GetAcceptedValueTypes().size(), 4u);
}


TEST(FMaterialExpressionTests, ContextExpressionPinsMatchEmittedTypesAndStages)
{
	using namespace Durin;

	using Type = EMaterialProgramValueType;
	using Stage = EMaterialEvaluationStage;
	struct FCase
	{
		DClass* Class;
		MIR::EExternal Selector;
		FMaterialValueSemantics Semantics;
	};
	const FCase Cases[]{
		{DMaterialExpressionTextureCoordinates::StaticClass(), MIR::EExternal::UVChannel, {Type::Float2}},
		{DMaterialExpressionWorldPosition::StaticClass(), MIR::EExternal::WorldPosition, {Type::Float3, Stage::Both}},
		{DMaterialExpressionObjectPosition::StaticClass(), MIR::EExternal::ObjectPosition, {Type::Float3, Stage::Both}},
		{DMaterialExpressionCameraPosition::StaticClass(), MIR::EExternal::CameraPosition, {Type::Float3, Stage::Both}},
		{DMaterialExpressionCameraVector::StaticClass(), MIR::EExternal::CameraVector, {Type::Float3, Stage::Pixel}},
		{DMaterialExpressionVertexNormal::StaticClass(), MIR::EExternal::VertexNormal, {Type::Float3, Stage::Vertex}},
		{DMaterialExpressionScreenPosition::StaticClass(), MIR::EExternal::ScreenPosition, {Type::Float2, Stage::Pixel}},
		{DMaterialExpressionViewSize::StaticClass(), MIR::EExternal::ViewSize, {Type::Float2}},
		{DMaterialExpressionTime::StaticClass(), MIR::EExternal::Time, {Type::Float}},
	};
	for (const auto& Case : Cases)
	{
		SCOPED_TRACE(Case.Class->GetName());
		TStrongObjectPtr<DMaterialExpression> Expression(NewObject<DMaterialExpression>(Case.Class, Durin::GetTransientPackage(), NAME_None));
		ASSERT_TRUE(Expression);
		Expression->Id = FGuid::NewGuid();
		const bool bCoordinates = Case.Selector == MIR::EExternal::UVChannel;
		const auto* Description = FindMaterialExpressionDescription(Case.Class);
		ASSERT_NE(Description, nullptr);
		EXPECT_EQ(Expression->GetClass(), Case.Class);
		EXPECT_EQ(Cast<DMaterialExpression>(Description->ExpressionClass->GetDefaultObject())->GetOutputValueType(0), Case.Semantics.Type);
		EXPECT_EQ(Expression->GetOutputValueType(0), Case.Semantics.Type);
		EXPECT_FALSE(Expression->GetOutput(1));

		const auto Built = MIR::BuildGraph(std::array{FMaterialExpressionInput{Expression.Get(), 0}});
		ASSERT_TRUE(Built) << FormatMaterialProgramDiagnostics(Built.Diagnostics);
		ASSERT_EQ(Built.Roots.size(), 1u);
		const auto& Output = Built.IR.GetValues().at(Built.Roots.front());
		EXPECT_EQ(Output.Get<MIR::FExternal>().Op, Case.Selector);
		EXPECT_EQ(Output.GetSemantics(), Case.Semantics);
		if (bCoordinates)
		{
			EXPECT_NE(Expression->GetInput(0), nullptr);
			EXPECT_EQ(Expression->GetInputName(0), "Channel");
			EXPECT_EQ(Expression->GetInputValueType(0), Type::Float);
			EXPECT_EQ(Expression->GetInput(1), nullptr);
			ASSERT_EQ(Output.GetUses().size(), 1u);
			EXPECT_FLOAT_EQ(Built.IR.GetValues().at(Output.GetUses()[0]).Get<Durin::MIR::FConstant>().Literal.X, 0.f);
		}
		else
		{
			EXPECT_EQ(Expression->GetInput(0), nullptr);
			EXPECT_FALSE(Expression->GetInputValueType(0));
		}
	}
}

TEST(FMaterialExpressionTests, TextureReadModesLowerOnlyActiveOperandsAndPreserveDefaults)
{
	using namespace Durin;
	using Mode = EMaterialTextureReadMode;
	TStrongObjectPtr<DMaterialExpressionTextureSampleParameter2D> Sample(NewObject<DMaterialExpressionTextureSampleParameter2D>());
	Sample->Id = FGuid::NewGuid();
	Sample->Metadata = {.Id = FGuid::NewGuid(), .Name = "ReadMode"};
	Sample->MipValue.SetConstant({2.f});
	Sample->DDX.SetConstant({.25f, 0.f});
	Sample->DDY.SetConstant({0.f, .25f});
	const auto Build = [&] { return MIR::BuildGraph(std::array{FMaterialExpressionInput{Sample.Get()}}); };
	for (const auto ReadMode : {Mode::Implicit, Mode::Level, Mode::Bias, Mode::Grad})
	{
		Sample->ReadMode = ReadMode;
		const auto Built = Build();
		ASSERT_TRUE(Built) << (Built.Diagnostics.empty() ? "" : Built.Diagnostics.front().Message);
		const auto& Read = Built.IR.GetValues()[Built.Roots.front()];
		EXPECT_EQ(Read.Get<MIR::FTextureRead>().Op, MIR::ETexture::TextureSample2D);
		EXPECT_EQ(Read.Get<Durin::MIR::FTextureRead>().Mode, ReadMode);
		ASSERT_EQ(Read.GetUses().size(), ReadMode == Mode::Implicit ? 2u : ReadMode == Mode::Grad ? 4u : 3u);
		if (ReadMode == Mode::Grad)
		{
			const auto& DDX = Built.IR.GetValues()[Read.GetUses()[2]].Get<MIR::FConstant>().Literal;
			const auto& DDY = Built.IR.GetValues()[Read.GetUses()[3]].Get<MIR::FConstant>().Literal;
			EXPECT_FLOAT_EQ(DDX.X, .25f);
			EXPECT_FLOAT_EQ(DDX.Y, 0.f);
			EXPECT_FLOAT_EQ(DDY.X, 0.f);
			EXPECT_FLOAT_EQ(DDY.Y, .25f);
		}
		EXPECT_EQ(Read.LegalStages, ReadMode == Mode::Level ? EMaterialEvaluationStage::Both : EMaterialEvaluationStage::Pixel);
		if (ReadMode == Mode::Level || ReadMode == Mode::Bias)
			EXPECT_FLOAT_EQ(Built.IR.GetValues()[Read.GetUses()[2]].Get<Durin::MIR::FConstant>().Literal.X, 2.f);
	}
	Sample->ReadMode = Mode::Level;
	Sample->DDX.Connection = {NewObject<DMaterialExpressionScalarConstant>()};
	EXPECT_TRUE(Build()); // Inactive gradient wiring is retained without becoming a dependency.
	Sample->ReadMode = Mode::Grad;
	EXPECT_FALSE(Build());
	Sample->ReadMode = Mode::Level;
	Sample->MipValue.UseConstant = false;
	const auto Inherited = Build();
	ASSERT_TRUE(Inherited);
	EXPECT_FLOAT_EQ(Inherited.IR.GetValues()[Inherited.IR.GetValues()[Inherited.Roots.front()].GetUses()[2]].Get<Durin::MIR::FConstant>().Literal.X, 0.f);
	EXPECT_EQ(Sample->MipValue.Constant, (std::vector<float>{2.f}));
	Sample->MipValue.Connection.OutputIndex = 1;
	EXPECT_FALSE(Build());
	Sample->MipValue.Connection = {};
	Sample->MipValue.Constant = {1.f,2.f};
	EXPECT_FALSE(Build());
	Sample->ReadMode = static_cast<Mode>(255);
	EXPECT_FALSE(Build());
}


TEST(FMaterialExpressionTests, CubeFunctionPortsRequireMatchingTextureResources)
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
	const std::array Roots{FMaterialExpressionInput{Sample.Get()}};
	EXPECT_FALSE(MIR::BuildGraph(Roots));
	ASSERT_TRUE(Call->GetInput(0));
	*Call->GetInput(0) = {Resource.Get()};
	const auto Bound = MIR::BuildGraph(Roots);
	ASSERT_TRUE(Bound) << FormatMaterialProgramDiagnostics(Bound.Diagnostics);
	ASSERT_EQ(Bound.Parameters.size(),1u);
	EXPECT_EQ(Bound.Parameters.front().TextureDimension, EMaterialTextureDimension::TextureCube);
	Resource->DefaultValue.Dimension = EMaterialTextureDimension::Texture2D;
	EXPECT_FALSE(MIR::BuildGraph(Roots));
	Resource->DefaultValue.Dimension = EMaterialTextureDimension::TextureCube;
	Sample->Direction.SetConstant({0,0,0});
	EXPECT_FALSE(MIR::BuildGraph(Roots));
	Sample->Direction.SetConstant({1,0,0}); Sample->ReadMode = EMaterialTextureReadMode::Grad; Sample->DDX.SetConstant({1,0});
	EXPECT_FALSE(MIR::BuildGraph(Roots));
}

TEST(FMaterialExpressionTests, SceneReadsInFunctionsInheritTheExecutingDomain)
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
    FMaterialRootInputs Roots; Roots.Get(EMaterialProperty::MP_EmissiveColor) = {Call.Get(),0,Output->Port.Id};
    auto Built = MIR::BuildSurface(Roots); ASSERT_TRUE(Built) << FormatMaterialProgramDiagnostics(Built.Diagnostics);
    MIR::FCompilerInput Input{{.IR = std::move(Built.IR), .Parameters = std::move(Built.Parameters)}};
    Input.StaticProperties.ShadingModel = EMaterialShadingModel::Unlit;
    ASSERT_TRUE(BuildDefaultMaterialCompilerEnvironment(Input.Environment));
    EXPECT_FALSE(Durin::Testing::TranslateMaterial(Input));
    auto PostProcess = MIR::BuildSurface(Roots, {}, EMaterialDomain::PostProcess);
    ASSERT_TRUE(PostProcess);
    Input.IR = std::move(PostProcess.IR);
    Input.Parameters = std::move(PostProcess.Parameters);
    EXPECT_TRUE(Durin::Testing::TranslateMaterial(Input));
}
