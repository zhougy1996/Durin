#include "DObject/PackagePersistence.h"
#include "Materials/MaterialAttributeDefinitionMap.h"
#include "Materials/MaterialExpression.h"
#include "Materials/MaterialExpressionArithmetic.h"
#include "Materials/MaterialExpressionVector.h"
#include "Materials/MaterialExpressionMaterialAttributes.h"
#include "Materials/MaterialExpressionScene.h"
#include "Materials/MaterialExpressionSwitch.h"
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
#include "FunctionPortTestFixture.h"
#include "Materials/MaterialExpressionInputs.h"
#include "MaterialTestSupport.h"
#include "Materials/MaterialExpressionDescription.h"
#include "Materials/MaterialExpressionBuild.h"
#include "Materials/MaterialFunction.h"
#include "Asset/OfflinePreparation.h"
#include "Misc/MountPathTestSupport.h"
#include "NativeAssetTestSupport.h"

TEST(FMaterialAttributeAuthoringTests, InvalidBindingsAndConfigurationRollBackAtomically)
{
	using namespace Durin;
	InitializeDObjectSystem();
	TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>(nullptr, NAME_None));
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
		if (Case == 2) { Invalid.bUseMaterialAttributes = true; Invalid.Get(EMaterialProperty::MP_Metallic) = {NewObject<DMaterialExpressionScalarConstant>(nullptr, NAME_None)}; }
		if (Case == 3) Invalid.Attributes = {NewObject<DMaterialExpressionScalarConstant>(nullptr, NAME_None)};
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
	InitializeDObjectSystem();
	TStrongObjectPtr<DMaterialExpressionMakeMaterialAttributes> A(NewObject<DMaterialExpressionMakeMaterialAttributes>(nullptr, NAME_None));
	TStrongObjectPtr<DMaterialExpressionMakeMaterialAttributes> B(NewObject<DMaterialExpressionMakeMaterialAttributes>(nullptr, NAME_None));
	TStrongObjectPtr<DMaterialExpressionBlendMaterialAttributes> Blend(NewObject<DMaterialExpressionBlendMaterialAttributes>(nullptr, NAME_None));
	A->Id = FGuid::NewGuid(); B->Id = FGuid::NewGuid(); Blend->Id = FGuid::NewGuid();
	auto* One = NewObject<DMaterialExpressionScalarConstant>(nullptr, NAME_None);
	One->Id = FGuid::NewGuid();
	One->Value = 1.f;
	B->Metallic = {One};
	Blend->A = {A.Get()}; Blend->B = {B.Get()}; Blend->Alpha.SetConstant({.25f});
	const std::array<DMaterialExpression*, 4> Expressions{A.Get(), B.Get(), Blend.Get(), One};
	FMaterialRootInputs Root;
	Root.bUseMaterialAttributes = true; Root.Attributes = {Blend.Get()};
	MIR::FGraphBuilder Builder(Expressions);
	const auto Built = Builder.FinishSurface(Root);
	ASSERT_TRUE(Built) << FormatMaterialProgramDiagnostics(Built.Diagnostics);
	const auto& Normal = Built.IR.Nodes[Built.IR.GetAttribute(EMaterialProperty::MP_Normal).ExpressionIndex];
	ASSERT_TRUE(MIR::Matches(Normal.GetInstruction(), MIR::EOperator::Lerp));
	EXPECT_EQ(Normal.SpatialKind, EMaterialSpatialKind::Normal);
	EXPECT_EQ(Normal.CoordinateSpace, EMaterialCoordinateSpace::Tangent);
	const auto& Metallic = Built.IR.Nodes[Built.IR.GetAttribute(EMaterialProperty::MP_Metallic).ExpressionIndex];
	EXPECT_TRUE(MIR::Matches(Metallic.GetInstruction(), MIR::FInstruction{MIR::FOperator{MIR::EOperator::Lerp}}));
	EXPECT_EQ(Built.IR.Nodes[Metallic.Inputs[2]].GetLiteral().X, .25f);
	EXPECT_TRUE(Built.IR.GetAttribute(EMaterialProperty::MP_WorldPositionOffset).bExpression);

	Blend->Alpha.UseConstant = false;
	MIR::FGraphBuilder FallbackBuilder(Expressions);
	const auto WithFallback = FallbackBuilder.FinishSurface(Root);
	ASSERT_TRUE(WithFallback) << FormatMaterialProgramDiagnostics(WithFallback.Diagnostics);
	const auto& FallbackMetallic = WithFallback.IR.Nodes[WithFallback.IR.GetAttribute(EMaterialProperty::MP_Metallic).ExpressionIndex];
	ASSERT_TRUE(MIR::Matches(FallbackMetallic.GetInstruction(), MIR::EOperator::Lerp));
	EXPECT_EQ(WithFallback.IR.Nodes[FallbackMetallic.Inputs[2]].GetLiteral().X, 0.f);
	EXPECT_EQ(GetMaterialExpressionInputFallback(*Blend, 2), (std::vector{0.f}));

	B->BaseColor.OutputIndex = 1;
	MIR::FGraphBuilder Invalid(Expressions);
	EXPECT_FALSE(Invalid.FinishSurface(Root));
}

TEST(FMaterialAttributeAuthoringTests, AggregateWorldOffsetRetainsTheExactFloat3Contract)
{
	using namespace Durin;
	InitializeDObjectSystem();
	TStrongObjectPtr<DMaterialExpressionMakeMaterialAttributes> Base(NewObject<DMaterialExpressionMakeMaterialAttributes>(nullptr, NAME_None));
	TStrongObjectPtr<DMaterialExpressionSetMaterialAttributes> Set(NewObject<DMaterialExpressionSetMaterialAttributes>(nullptr, NAME_None));
	Base->Id = FGuid::NewGuid(); Set->Id = FGuid::NewGuid(); Set->Surface = {Base.Get()};
	Set->Attributes.emplace_back(EMaterialProperty::MP_WorldPositionOffset, FMaterialExpressionInput{});
	auto* Scalar = NewObject<DMaterialExpressionScalarConstant>(nullptr, NAME_None);
	auto* Vector = NewObject<DMaterialExpressionVector3Constant>(nullptr, NAME_None);
	Scalar->Id = FGuid::NewGuid();
	Vector->Id = FGuid::NewGuid();
	Vector->Value = {1.f, 2.f, 3.f};
	Set->Attributes[0].Input = {Scalar};
	const std::array<DMaterialExpression*, 4> Expressions{Base.Get(), Set.Get(), Scalar, Vector};
	FMaterialRootInputs Root;
	Root.Attributes = {Set.Get()}; Root.bUseMaterialAttributes = true;
	MIR::FGraphBuilder Invalid(Expressions);
	EXPECT_FALSE(Invalid.FinishSurface(Root));
	Set->Attributes[0].Input = {Vector};
	MIR::FGraphBuilder Valid(Expressions);
	EXPECT_TRUE(Valid.FinishSurface(Root));
}

TEST(FMaterialAttributeAuthoringTests, SetWithoutPrototypeUsesTheSameDefaultsAndAssignmentsAsMake)
{
	using namespace Durin;
	InitializeDObjectSystem();
	TStrongObjectPtr<DMaterialExpressionMakeMaterialAttributes> Make(NewObject<DMaterialExpressionMakeMaterialAttributes>(nullptr, NAME_None));
	TStrongObjectPtr<DMaterialExpressionSetMaterialAttributes> Set(NewObject<DMaterialExpressionSetMaterialAttributes>(nullptr, NAME_None));
	TStrongObjectPtr<DMaterialExpressionScalarConstant> Scalar(NewObject<DMaterialExpressionScalarConstant>(nullptr, NAME_None));
	Make->Id = FGuid::NewGuid();
	Set->Id = FGuid::NewGuid();
	Scalar->Id = FGuid::NewGuid();
	Scalar->Value = .25f;
	Make->BaseColor = {Scalar.Get()};
	Set->Attributes.emplace_back(EMaterialProperty::MP_BaseColor, Make->BaseColor);
	Set->Attributes.emplace_back(EMaterialProperty::MP_Normal, FMaterialExpressionInput{});
	const std::array<DMaterialExpression*, 3> Expressions{Make.Get(), Set.Get(), Scalar.Get()};
	FMaterialRootInputs Root;
	Root.bUseMaterialAttributes = true;
	Root.Attributes = {Make.Get()};
	const auto Made = MIR::FGraphBuilder(Expressions).FinishSurface(Root);
	ASSERT_TRUE(Made) << FormatMaterialProgramDiagnostics(Made.Diagnostics);
	Root.Attributes = {Set.Get()};
	const auto Overridden = MIR::FGraphBuilder(Expressions).FinishSurface(Root);
	ASSERT_TRUE(Overridden) << FormatMaterialProgramDiagnostics(Overridden.Diagnostics);
	EXPECT_EQ(Made.IR, Overridden.IR);
	Set->Surface.OutputIndex = 1;
	EXPECT_FALSE(MIR::FGraphBuilder(Expressions).FinishSurface(Root));
}

TEST(FMaterialExpressionSemanticTests, SourcesAndConstantsCarryExplicitDetachedSemantics)
{
	using namespace Durin;
	InitializeDObjectSystem();
	TStrongObjectPtr<DMaterialExpressionWorldPosition> Position(NewObject<DMaterialExpressionWorldPosition>(nullptr, NAME_None));
	TStrongObjectPtr<DMaterialExpressionVector3Constant> Constant(NewObject<DMaterialExpressionVector3Constant>(nullptr, NAME_None));
	TStrongObjectPtr<DMaterialExpressionScalarConstant> Scale(NewObject<DMaterialExpressionScalarConstant>(nullptr, NAME_None));
	TStrongObjectPtr<DMaterialExpressionMultiply> Product(NewObject<DMaterialExpressionMultiply>(nullptr, NAME_None));
	Position->Id = FGuid::NewGuid(); Constant->Id = FGuid::NewGuid(); Scale->Id = FGuid::NewGuid(); Product->Id = FGuid::NewGuid();
	Scale->Value = 2;
	Product->A = {Position.Get()}; Product->B = {Scale.Get()};
	const std::array<DMaterialExpression*, 4> Expressions{Position.Get(), Constant.Get(), Scale.Get(), Product.Get()};
	const std::array Roots{FMaterialExpressionInput{Position.Get()}, FMaterialExpressionInput{Constant.Get()},
		FMaterialExpressionInput{Product.Get()}};
	const auto Built = MIR::BuildGraph(Expressions, Roots);
	ASSERT_TRUE(Built);
	EXPECT_EQ(Built.IR.Nodes[Built.Roots[0]].GetSemantics(),
		(FMaterialValueSemantics{EMaterialProgramValueType::Float3, EMaterialEvaluationStage::Both,
			EMaterialSpatialKind::Position, EMaterialCoordinateSpace::World}));
	EXPECT_EQ(Built.IR.Nodes[Built.Roots[1]].GetSemantics(),
		(FMaterialValueSemantics{EMaterialProgramValueType::Float3, EMaterialEvaluationStage::Both,
			EMaterialSpatialKind::None, EMaterialCoordinateSpace::None}));
	EXPECT_EQ(Built.IR.Nodes[Built.Roots[2]].GetSemantics(),
		Built.IR.Nodes[Built.Roots[0]].GetSemantics());
	EXPECT_EQ(Built.IR.Nodes[Built.Roots[2]].ScalarBroadcastMask, 2);
	Product->B = {};
	Product->ConstB = Scale->Value;
	const auto Inline = MIR::BuildGraph(Expressions, Roots);
	ASSERT_TRUE(Inline);
	EXPECT_EQ(Inline.IR, Built.IR);
}

TEST(FMaterialExpressionSemanticTests, InvalidNormalCompositionReportsTheConsumingExpression)
{
	using namespace Durin;
	InitializeDObjectSystem();
	TStrongObjectPtr<DMaterialExpressionBlendNormalsRNM> Blend(NewObject<DMaterialExpressionBlendNormalsRNM>(nullptr, NAME_None));
	Blend->Id = FGuid::NewGuid();
	Blend->Base.SetConstant({0, 0, 1}); Blend->Detail.SetConstant({0, 0, 1});
	const std::array<DMaterialExpression*, 1> Expressions{Blend.Get()};
	const auto Built = MIR::BuildGraph(Expressions, std::array{FMaterialExpressionInput{Blend.Get()}});
	ASSERT_FALSE(Built);
	ASSERT_FALSE(Built.Diagnostics.empty());
	EXPECT_EQ(Built.Diagnostics.front().Message, "Expression input has an incompatible evaluation stage, spatial kind, or coordinate space.");
	EXPECT_EQ(Built.Diagnostics.front().NodeId, Blend->Id);
}

TEST(FMaterialExpressionSemanticTests, FunctionConstraintsRejectIncompatibleBindingsBeforeExpansion)
{
	using namespace Durin;
	InitializeDObjectSystem();
	const FMaterialFunctionValueConstraint PixelNormal{
		.Mode = EMaterialFunctionValueConstraintMode::Exact,
		.Stages = EMaterialEvaluationStage::Pixel,
		.Kind = EMaterialSpatialKind::Normal,
		.Space = EMaterialCoordinateSpace::Tangent};
	EXPECT_FALSE(MatchesMaterialFunctionValueConstraint(
		{EMaterialProgramValueType::Float3, EMaterialEvaluationStage::Vertex,
			EMaterialSpatialKind::Normal, EMaterialCoordinateSpace::Tangent}, PixelNormal));

	TStrongObjectPtr<DMaterialFunction> Function(NewObject<DMaterialFunction>(nullptr, NAME_None));
	auto* Input = NewObject<DMaterialExpressionFunctionInput>(Function.Get(), NAME_None);
	auto* Output = NewObject<DMaterialExpressionFunctionOutput>(Function.Get(), NAME_None);
	Input->Id = FGuid::NewGuid(); Output->Id = FGuid::NewGuid();
	Input->Port = {.Id = FGuid::NewGuid(), .Type = EMaterialProgramValueType::Float3,
		.Name = "Normal", .bRequired = true, .Constraint = PixelNormal};
	Output->Port = {.Id = FGuid::NewGuid(), .Type = EMaterialProgramValueType::Float3,
		.Name = "Normal", .Constraint = PixelNormal};
	Output->Source = {Input};
	const std::array<DMaterialExpression*, 2> FunctionNodes{Input, Output};
	ASSERT_TRUE(Function->SetFunctionExpressions(FunctionNodes));

	TStrongObjectPtr<DMaterialExpressionVector3Constant> Generic(NewObject<DMaterialExpressionVector3Constant>(nullptr, NAME_None));
	TStrongObjectPtr<DMaterialExpressionFunctionCall> Call(NewObject<DMaterialExpressionFunctionCall>(nullptr, NAME_None));
	Generic->Id = FGuid::NewGuid(); Generic->Value = {0, 0, 1}; Call->Id = FGuid::NewGuid();
	Call->Function = Function.Get();
	Call->FunctionInputs = {{Input->Port.Id, Input->Port.Type, {Generic.Get()}}};
	Call->FunctionOutputs = {{Output->Port.Id, Output->Port.Type}};
	const std::array<DMaterialExpression*, 2> Graph{Generic.Get(), Call.Get()};
	MIR::FBuildEnvironment Environment{.FindFunction = [&](const DMaterialFunctionInterface& Candidate) {
		return &Candidate == Function.Get() ? std::optional(Function->GetExpressionBody()) : std::nullopt;
	}};
	const auto Built = MIR::BuildGraph(Graph,
		std::array{FMaterialExpressionInput{Call.Get(), 0, Output->Port.Id}}, Environment);
	ASSERT_FALSE(Built);
	ASSERT_FALSE(Built.Diagnostics.empty());
	EXPECT_EQ(Built.Diagnostics.front().Message, "Function binding does not satisfy its stage or spatial constraint.");
	EXPECT_EQ(Built.Diagnostics.front().PortId, Input->Port.Id);
}

TEST(FMaterialExpressionTests, SnapshotFailureHasNoPayloadAndCanBeRetried)
{
	using namespace Durin;
	static_assert(!std::is_convertible_v<FMaterialCompilerSnapshotResult, bool>);
	EXPECT_FALSE(FMaterialCompilerSnapshotResult{});
	InitializeDObjectSystem();
	FScopedOfflinePreparation Offline;
	TStrongObjectPtr<DMaterialInstanceConstant> Instance(NewObject<DMaterialInstanceConstant>(nullptr, "SnapshotInstance"));
	auto Capture = SnapshotMaterialCompilerInput(*Instance, {});
	ASSERT_FALSE(Capture);
	EXPECT_FALSE(Capture.Snapshot.has_value());
	ASSERT_FALSE(Capture.Diagnostics.empty());
	EXPECT_EQ(Capture.Diagnostics.front().Message, "Material has no typed expression owner.");
	TStrongObjectPtr<DMaterial> Root(NewObject<DMaterial>(nullptr, "SnapshotRoot"));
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
	InitializeDObjectSystem();
	FScopedOfflinePreparation Offline;
	TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>(nullptr, "DirectSnapshot"));
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	TStrongObjectPtr<DMaterialExpressionVector4Parameter> Color(NewObject<DMaterialExpressionVector4Parameter>(nullptr, "Color"));
	Color->Id = {1, 2, 3, 1}; Color->Metadata = {.Id = {4, 5, 6, 7}, .Name = "Color"}; Color->DefaultValue = {.2, .4, .6, 0};
	TStrongObjectPtr<DMaterialExpressionScalarConstant> Roughness(NewObject<DMaterialExpressionScalarConstant>(nullptr, "Roughness"));
	Roughness->Id = {1, 2, 3, 2}; Roughness->Value = .75f;
	TStrongObjectPtr<DMaterialExpressionComponentMask> Mask(NewObject<DMaterialExpressionComponentMask>(nullptr, NAME_None));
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
	const auto Before = MIR::Normalize(Initial);
	ASSERT_TRUE(Before);
	// Mutating a copied compiler input cannot affect either the owner or the original snapshot.
	auto Detached = Initial;
	Detached.IR.Nodes.clear();
	EXPECT_FALSE(Detached.IR == Initial.IR);
	auto SnapshotCapture = SnapshotMaterialCompilerInput(*Material, Environment);
	ASSERT_TRUE(SnapshotCapture);
	auto& Snapshot = SnapshotCapture.Snapshot->Input;
	const auto Direct = MIR::Normalize(Snapshot);
	ASSERT_TRUE(Direct);
	EXPECT_EQ(Direct.CanonicalBytes, Before.CanonicalBytes);
	EXPECT_EQ(Snapshot.IR, Initial.IR);
	EXPECT_EQ(Direct.Identity, Before.Identity);
	EXPECT_EQ(Direct.Layout, Before.Layout);
	const auto Captured = Snapshot.IR;
	auto* Owned = Cast<DMaterialExpressionScalarConstant>(Material->GetExpressionCollection().Expressions[1].Get());
	Owned->Value = .125f;
	EXPECT_EQ(Snapshot.IR, Captured);
	auto ChangedCapture = SnapshotMaterialCompilerInput(*Material, Environment);
	ASSERT_TRUE(ChangedCapture);
	auto& Changed = ChangedCapture.Snapshot->Input;
	EXPECT_NE(Changed.IR, Captured);
	const auto Retained = Changed.IR;
	Owned->Value = std::numeric_limits<float>::infinity();
	auto FailedCapture = SnapshotMaterialCompilerInput(*Material, Environment);
	EXPECT_FALSE(FailedCapture);
	EXPECT_FALSE(FailedCapture.Snapshot.has_value());
	ASSERT_FALSE(FailedCapture.Diagnostics.empty());
	FailedCapture.Diagnostics.clear();
	EXPECT_FALSE(FailedCapture);
	EXPECT_EQ(Changed.IR, Retained);
}

TEST(FMaterialExpressionTests, AuthoringRejectsDisconnectedInvalidNodesAndSnapshotPrunesThem)
{
	using namespace Durin;
	InitializeDObjectSystem();
	TStrongObjectPtr<DMaterialExpressionScalarConstant> Constant(NewObject<DMaterialExpressionScalarConstant>(nullptr, "DeadConstant"));
	Constant->Id = {1, 2, 3, 4}; Constant->Value = std::numeric_limits<float>::infinity();
	const std::array<DMaterialExpression*, 1> Expressions{Constant.Get()};
	EXPECT_FALSE(MIR::FGraphBuilder::ValidateSurface(Expressions, {}));
	MIR::FGraphBuilder Invalid(Expressions);
	const auto Rejected = Invalid.FinishSurface({});
	EXPECT_TRUE(Rejected); EXPECT_TRUE(Rejected.IR.Nodes.empty()); EXPECT_TRUE(Rejected.Parameters.empty());
	Constant->Value = .5f;
	FMaterialRootInputs Wrong;
	Wrong.Get(EMaterialProperty::MP_BaseColor) = {Constant.Get()};
	MIR::FGraphBuilder Broadcast(Expressions);
	const auto BroadcastResult = Broadcast.FinishSurface(Wrong);
	ASSERT_TRUE(BroadcastResult);
	const auto& Color = BroadcastResult.IR.Nodes[BroadcastResult.IR.GetAttribute(EMaterialProperty::MP_BaseColor).ExpressionIndex];
	EXPECT_TRUE(MIR::Matches(Color.GetInstruction(), MIR::FInstruction{MIR::EComposite::Splat3}));
	EXPECT_EQ(Color.ResultType, EMaterialProgramValueType::Float3);
	Wrong.Get(EMaterialProperty::MP_BaseColor).Connection = {}; Wrong.Get(EMaterialProperty::MP_Roughness).SetConstant({std::numeric_limits<float>::quiet_NaN()});
	MIR::FGraphBuilder BadDefault(Expressions);
	EXPECT_FALSE(BadDefault.FinishSurface(Wrong));
	std::vector<TStrongObjectPtr<DMaterialExpressionMakeMaterialAttributes>> Owners;
	std::vector<DMaterialExpression*> Dense;
	for (uint32 Index = 0; Index < MaterialProgramMaxLinkCount / 8 + 1; ++Index)
	{
		Owners.emplace_back(NewObject<DMaterialExpressionMakeMaterialAttributes>(nullptr, FName(std::format("Dense{}", Index))));
		Owners.back()->Id = {2, 3, 4, Index + 1}; Dense.push_back(Owners.back().Get());
	}
	MIR::FGraphBuilder TooManyLinks(Dense);
	EXPECT_FALSE(TooManyLinks.FinishSurface({}));
}

TEST(FMaterialExpressionTests, MaterialPersistsTypedOutputsAndOwnedParameterDefaults)
{
	std::optional<Durin::UnifiedError::FError> LoadedError;
	using namespace Durin;
	InitializeDObjectSystem();
	FScopedOfflinePreparation Offline;
	const auto Root = Testing::CreateTestFixtureDirectory("OwnedMaterialExpressions");
	const std::array Mounts{FMountPoint{.VirtualRoot = "/OwnedMaterials/", .Owner = EMountOwner::Test,
		.Root = Root, .bAutoScan = true, .bContentWritable = true}};
	Testing::FScopedMountRegistryFixture Registry(Mounts);
	ASSERT_TRUE(Registry.IsValid()); ASSERT_TRUE(RefreshAssetRegistry());
	FPackagePath Path; ASSERT_TRUE(FPackagePath::TryCreate("/OwnedMaterials/Material", Path));
	DMaterial* Material = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Material));
	TStrongObjectPtr<DMaterialExpressionVector4Parameter> Parameter(NewObject<DMaterialExpressionVector4Parameter>(nullptr, "Color"));
	Parameter->Id = {1, 2, 3, 4}; Parameter->Metadata.Id = {5, 6, 7, 8}; Parameter->Metadata.Name = "Color";
	Parameter->DefaultValue = {.2, .3, .4, 0};
	const auto ParameterId = Parameter->Metadata.Id;
	TStrongObjectPtr<DMaterialExpressionComponentMask> Mask(NewObject<DMaterialExpressionComponentMask>(nullptr, NAME_None));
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
	auto BrokenOutputs = Outputs; BrokenOutputs.Get(EMaterialProperty::MP_Normal) = {NewObject<DMaterialExpressionScalarConstant>(nullptr, NAME_None)};
	EXPECT_FALSE(Material->SetMaterialExpressions(Expressions, BrokenOutputs));
	EXPECT_EQ(Material->GetExpressionCollection().Expressions, Applied);
	EXPECT_EQ(Material->GetMaterialProgramRevision(), AuthoredRevision);
	ASSERT_TRUE(Material->SetParameterValueByInfo({.Name = Parameter->Metadata.Name}, FMaterialParameterValue::MakeVector4({.6, .7, .8, 0})));
	const auto* Owned = Cast<DMaterialExpressionVector4Parameter>(Applied[0].Get());
	ASSERT_NE(Owned, nullptr); EXPECT_EQ(Owned->DefaultValue, FVector4(.6, .7, .8, 0));
	FAssetWriteResult Saved;
	SavePackage(Material->GetPackage(), {}, &Saved);
	ASSERT_TRUE(Saved) << (Saved.Error ? Saved.Error->ToString() : std::string{});
	ASSERT_TRUE(UnloadPackage(Path)); CollectGarbage(Durin::EObjectFlags::Standalone); Material = nullptr;
	const auto Loaded = LoadObject<DMaterial>(Testing::MakePackageLeafAssetObjectPathForTests(Path), nullptr, &LoadedError);
	Material = Loaded;
	ASSERT_TRUE(Loaded) << (LoadedError ? LoadedError->ToString() : "");
	EXPECT_EQ(CaptureMaterialOutputBindings(*Material), CaptureMaterialOutputBindings(Outputs));
	ASSERT_EQ(GDObjectArray.GetObjectsWithOuter(Material, EObjectQueryScope::LiveOnly).size(), Expressions.size() + 1);
	Owned = Cast<DMaterialExpressionVector4Parameter>(Material->GetExpressionCollection().Expressions[0].Get());
	ASSERT_NE(Owned, nullptr); EXPECT_EQ(Owned->DefaultValue, FVector4(.6, .7, .8, 0));
	ASSERT_NE(Material->FindParameterDefinition(ParameterId), nullptr);
	EXPECT_EQ(Material->FindParameterDefinition(ParameterId)->Value.GetVector4(), Owned->DefaultValue);
	TStrongObjectPtr<DMaterial> Duplicate(Cast<DMaterial>(DuplicateObject(Material, nullptr, "IndependentMaterial").value()));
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
	Orphan->SetOuterPrivate(nullptr);
	ASSERT_TRUE(UnloadPackage(Path)); CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialExpressionTests, MaterialCanReplaceItsOwnExpressionsAndClearOwnedChildren)
{
	using namespace Durin;
	InitializeDObjectSystem();
	FScopedOfflinePreparation Offline;
	TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>(nullptr, "ReplacingOwnedExpressions"));
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	TStrongObjectPtr<DMaterialExpressionScalarConstant> Source(NewObject<DMaterialExpressionScalarConstant>(nullptr, "Roughness"));
	Source->Id = {1, 2, 3, 4}; Source->Value = .75f;
	FMaterialRootInputs Outputs;
	Outputs.Get(EMaterialProperty::MP_Roughness) = {Source.Get()};
	const std::array<DMaterialExpression*, 1> Initial{Source.Get()};
	ASSERT_TRUE(Material->SetMaterialExpressions(Initial, Outputs));
	TStrongObjectPtr<DMaterialExpression> Previous(Material->GetExpressionCollection().Expressions[0].Get());
	const FGuid PreviousId = Previous->Id;
	const std::array<DMaterialExpression*, 1> Existing{Previous.Get()};
	ASSERT_TRUE(Material->SetMaterialExpressions(Existing, Material->CaptureRootInputs()));
	TStrongObjectPtr<DMaterialExpression> Current(Material->GetExpressionCollection().Expressions[0].Get());
	ASSERT_TRUE(Current.IsValid());
	EXPECT_FALSE(Previous.IsValid());
	EXPECT_NE(Current.GetKey(), Previous.GetKey());
	EXPECT_EQ(Current->Id, PreviousId);
	EXPECT_EQ(Current->GetOuter(), Material.Get());
	EXPECT_EQ(Cast<DMaterialExpressionScalarConstant>(Current.Get())->Value, .75f);
	ASSERT_TRUE(Material->ValidateLoadedObjectGraph({}));
	ASSERT_TRUE(Material->SetMaterialExpressions({}, {}));
	EXPECT_TRUE(Material->GetExpressionCollection().Expressions.empty());
	EXPECT_FALSE(Current.IsValid());
	EXPECT_EQ(GDObjectArray.GetObjectsWithOuter(Material.Get(), EObjectQueryScope::IncludeUnpublished, true),
		(std::vector<DObject*>{Material->GetEditorOnlyData()}));
	ASSERT_TRUE(Material->ValidateLoadedObjectGraph({}));
}

TEST(FMaterialExpressionTests, FunctionPersistsOnlyOwnedExpressionsAndAppliesIndependentCopies)
{
	using namespace Durin;
	InitializeDObjectSystem();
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
	TStrongObjectPtr<DObject> Working(NewObject<DObject>(nullptr, "WorkingFunctionGraph"));
	auto* Constant = NewObject<DMaterialExpressionVector2Constant>(Working.Get(), "Constant");
	auto* Output = NewObject<DMaterialExpressionFunctionOutput>(Working.Get(), "Output");
	Constant->Id = {1, 2, 3, 1}; Constant->Value = {.2, .4};
	Output->Id = {1, 2, 3, 2}; Output->Port.Id = {4, 5, 6, 7}; Output->Source = {Constant};
	const auto OutputPortId = Output->Port.Id;
	FMaterialFunctionSignature Signature;
	Signature.Outputs = {{.Id = Output->Port.Id, .Type = EMaterialProgramValueType::Float2, .Name = "Value"}};
	const std::array<DMaterialExpression*, 2> Expressions{Constant, Output};
	ASSERT_TRUE(Function->SetFunctionExpressions(Durin::Testing::WithFunctionPorts(Signature, Expressions)));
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
	FAssetWriteResult Saved;
	SavePackage(Function->GetPackage(), {}, &Saved);
	ASSERT_TRUE(Saved) << (Saved.Error ? Saved.Error->ToString() : std::string{});
	ASSERT_TRUE(UnloadPackage(Path)); CollectGarbage(Durin::EObjectFlags::Standalone); Function = nullptr;
	{
		std::optional<Durin::UnifiedError::FError> LoadedValueError;
		auto LoadedValue = LoadObject<DMaterialFunction>(Testing::MakePackageLeafAssetObjectPathForTests(Path), nullptr, &LoadedValueError);
		Function = LoadedValue;
		ASSERT_TRUE(LoadedValue);
	}
	ASSERT_EQ(Function->GetExpressionCollection().Expressions.size(), 2u);
	EXPECT_EQ(Function->GetFunctionPresentation().Nodes[0].DisplayName, "Retained value");
	ASSERT_NO_FATAL_FAILURE(CheckChildren(*Function));
	Owned = Cast<DMaterialExpressionVector2Constant>(Function->GetExpressionCollection().Expressions[0].Get());
	ASSERT_NE(Owned, nullptr); EXPECT_EQ(Owned->Value, PersistedValue);
	TStrongObjectPtr<DMaterialFunction> Duplicate(Cast<DMaterialFunction>(DuplicateObject(Function, nullptr, "IndependentFunction").value()));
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
	TStrongObjectPtr<DMaterialExpressionFunctionCall> Call(NewObject<DMaterialExpressionFunctionCall>(nullptr, "OwnedCall"));
	Call->Id = {8, 9, 10, 11}; Call->Function = Function; Call->FunctionOutputs = {{OutputPortId, EMaterialProgramValueType::Float2}};
	const std::array<DMaterialExpression*, 1> Calls{Call.Get()};
	const std::array Roots{FMaterialExpressionInput{Call.Get(), 0, OutputPortId}};
	const auto Built = MIR::BuildGraph(Calls, Roots, {.FindFunction = [](const DMaterialFunctionInterface& Owner)
		-> std::optional<MIR::FFunctionBody> {
		if (const auto* Concrete = Cast<DMaterialFunction>(&Owner)) return Concrete->GetExpressionBody();
		return std::nullopt;
	}});
	ASSERT_TRUE(Built);
	EXPECT_EQ(Built.IR.Nodes[Built.Roots[0]].GetLiteral(), (FMaterialProgramLiteral{.2f, .4f}));
	Call->Function = nullptr;
	ASSERT_TRUE(UnloadPackage(Path)); CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialExpressionTests, FunctionRejectsInvalidCandidatesAndUncollectedChildren)
{
	using namespace Durin;
	InitializeDObjectSystem();
	FScopedOfflinePreparation Offline;
	TStrongObjectPtr<DMaterialFunction> Function(NewObject<DMaterialFunction>(nullptr, "ValidatedFunction"));
	const auto Before = Function->GetFunctionSignature();
	const auto BeforeChildren = Function->GetExpressionCollection().Expressions;
	const auto Revision = Function->GetFunctionRevision();
	TStrongObjectPtr<DMaterialExpressionFunctionOutput> Output(NewObject<DMaterialExpressionFunctionOutput>(nullptr, "InvalidOutput"));
	Output->Id = {1, 2, 3, 4}; Output->Port.Id = Function->GetFunctionSignature().Outputs[0].Id;
	Output->Source = {Output.Get()};
	const std::array<DMaterialExpression*, 1> Invalid{Output.Get()};
	EXPECT_FALSE(Function->SetFunctionExpressions(Durin::Testing::WithFunctionPorts(Function->GetFunctionSignature(), Invalid)));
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
	Orphan->SetOuterPrivate(nullptr);
	ASSERT_TRUE(Function->ValidateLoadedObjectGraph({}));
	BeforeChildren[0]->SetOuterPrivate(Orphan.Get());
	EXPECT_FALSE(Function->ValidateLoadedObjectGraph({}));
	BeforeChildren[0]->SetOuterPrivate(Function.Get());
	ASSERT_TRUE(Function->ValidateLoadedObjectGraph({}));
}

TEST(FMaterialExpressionTests, BuildFunctionInvocationsBindGuidPortsAndRetainIndependentDefaults)
{
	using namespace Durin;
	InitializeDObjectSystem();
	FScopedOfflinePreparation Offline;
	TStrongObjectPtr<DMaterialFunction> Function(NewObject<DMaterialFunction>(nullptr, "DirectFunction"));
	auto* Input = NewObject<DMaterialExpressionFunctionInput>(Function.Get(), "Input");
	auto* Add = NewObject<DMaterialExpressionAdd>(Function.Get(), "Add");
	auto* OutputA = NewObject<DMaterialExpressionFunctionOutput>(Function.Get(), "OutputA");
	auto* OutputB = NewObject<DMaterialExpressionFunctionOutput>(Function.Get(), "OutputB");
	Input->Id = {1, 0, 0, 1}; Input->Port.Id = {2, 0, 0, 1};
	Add->Id = {1, 0, 0, 2}; Add->A = {Input}; Add->ConstB = .125f;
	OutputA->Id = {1, 0, 0, 3}; OutputA->Port.Id = {2, 0, 0, 2}; OutputA->Source = {Input};
	OutputB->Id = {1, 0, 0, 4}; OutputB->Port.Id = {2, 0, 0, 3}; OutputB->Source = {Add};
	MIR::FFunctionBody Body;
	Body.Signature.Inputs = {{.Id = Input->Port.Id, .Type = EMaterialProgramValueType::Float, .Name = "Value",
		.Default = {.Kind = EMaterialFunctionDefaultKind::Numeric, .Numeric = {.75f}}}};
	Body.Signature.Outputs = {{.Id = OutputA->Port.Id, .Type = EMaterialProgramValueType::Float, .Name = "A"},
		{.Id = OutputB->Port.Id, .Type = EMaterialProgramValueType::Float, .Name = "B"}};
	Body.Expressions = {Input, Add, OutputA, OutputB}; Body.AssetPath = "/Direct/Function"; Body.Revision = 7;
	TStrongObjectPtr<DMaterialExpressionScalarConstant> Constant(NewObject<DMaterialExpressionScalarConstant>(nullptr, "Constant"));
	TStrongObjectPtr<DMaterialExpressionFunctionCall> CallA(NewObject<DMaterialExpressionFunctionCall>(nullptr, "CallA"));
	TStrongObjectPtr<DMaterialExpressionFunctionCall> CallB(NewObject<DMaterialExpressionFunctionCall>(nullptr, "CallB"));
	Constant->Id = {3, 0, 0, 1}; Constant->Value = .5f;
	CallA->Id = {3, 0, 0, 2}; CallA->Function = Function.Get();
	CallA->FunctionInputs = {{.InputId = Input->Port.Id, .Input = {Constant.Get()}, .InputDefault = {.25f}}};
	CallA->FunctionOutputs = {{OutputA->Port.Id, EMaterialProgramValueType::Float}, {OutputB->Port.Id, EMaterialProgramValueType::Float}};
	CallB->Id = {3, 0, 0, 3}; CallB->Function = Function.Get(); CallB->FunctionOutputs = CallA->FunctionOutputs;
	const std::array<DMaterialExpression*, 3> Graph{Constant.Get(), CallA.Get(), CallB.Get()};
	const std::array Roots{FMaterialExpressionInput{CallA.Get(), 0, OutputA->Port.Id},
		FMaterialExpressionInput{CallA.Get(), 0, OutputB->Port.Id}, FMaterialExpressionInput{CallB.Get(), 0, OutputA->Port.Id}};
	uint32 Captures = 0;
	MIR::FBuildEnvironment Environment{.FindFunction = [&](const DMaterialFunctionInterface& Owner)
		-> std::optional<MIR::FFunctionBody> { ++Captures; return &Owner == Function.Get() ? std::optional(Body) : std::nullopt; }};
	const auto Built = MIR::BuildGraph(Graph, Roots, Environment);
	ASSERT_TRUE(Built);
	EXPECT_EQ(Captures, 1u);
	ASSERT_EQ(Built.Roots.size(), 3u);
	EXPECT_FLOAT_EQ(Built.IR.Nodes[Built.Roots[0]].GetLiteral().X, .5f);
	EXPECT_TRUE(MIR::Matches(Built.IR.Nodes[Built.Roots[1]].GetInstruction(), MIR::FInstruction{MIR::FOperator{MIR::EOperator::Add}}));
	EXPECT_FLOAT_EQ(Built.IR.Nodes[Built.Roots[2]].GetLiteral().X, .75f);
	// Shared function bodies still produce one independent computation per invocation.
	EXPECT_EQ(std::ranges::count_if(Built.IR.Nodes, [](const auto& Node) { return MIR::Matches(Node.Instruction, MIR::EOperator::Add); }), 2);
	const auto CallAOutput = Built.Roots[1];
	EXPECT_EQ(Built.IR.Nodes[CallAOutput].Inputs.front(), Built.Roots[0]);
	const std::array RepeatedRoots{Roots[1], Roots[2], Roots[1], Roots[0]};
	const auto Repeated = MIR::BuildGraph(Graph, RepeatedRoots, Environment);
	ASSERT_TRUE(Repeated);
	EXPECT_EQ(Repeated.Roots[0], Repeated.Roots[2]);
	EXPECT_EQ(Repeated.IR, Built.IR);
	ASSERT_EQ(Built.Dependencies.size(), 1u);
	EXPECT_EQ(Built.Dependencies[0].Revision, 7u);
	EXPECT_TRUE(std::ranges::any_of(Built.Sources, [&](const auto& Source) {
		return Source.FunctionAssetPath == Body.AssetPath && Source.CallPath == std::vector<FGuid>{CallB->Id}; }));
	auto* InvalidParameter = NewObject<DMaterialExpressionScalarParameter>(Function.Get(), "InvalidParameter");
	InvalidParameter->Id = {1, 0, 0, 5};
	Body.Expressions.push_back(InvalidParameter);
	const auto InvalidBody = MIR::BuildGraph(Graph, Roots, Environment);
	ASSERT_FALSE(InvalidBody);
	ASSERT_FALSE(InvalidBody.Diagnostics.empty());
	EXPECT_EQ(InvalidBody.Diagnostics.front().Message, "Parameter expressions require valid parameter GUIDs and a material owner.");
	Body.Expressions.pop_back();
	CallA->FunctionInputs[0].Input = {};
	const auto Disconnected = MIR::BuildGraph(Graph, Roots, Environment);
	ASSERT_TRUE(Disconnected);
	EXPECT_FLOAT_EQ(Disconnected.IR.Nodes[Disconnected.Roots[0]].GetLiteral().X, .25f);
	EXPECT_FLOAT_EQ(Built.IR.Nodes[Built.Roots[0]].GetLiteral().X, .5f);
	CallA->FunctionInputs[0].InputDefault = {1, 2};
	const auto Invalid = MIR::BuildGraph(Graph, Roots, Environment);
	EXPECT_FALSE(Invalid); EXPECT_TRUE(Invalid.IR.Nodes.empty()); EXPECT_TRUE(Invalid.Dependencies.empty());
	CallA->FunctionInputs[0].InputDefault = {.25f};
	Body.Signature.Inputs[0].bRequired = true; Body.Signature.Inputs[0].Default = {};
	EXPECT_FALSE(MIR::BuildGraph(Graph, Roots, Environment));
	Body.Signature.Inputs[0].bRequired = false; Body.Signature.Inputs[0].Default = {.Kind = EMaterialFunctionDefaultKind::Numeric};
	Body.Expressions.pop_back();
	EXPECT_FALSE(MIR::BuildGraph(Graph, Roots, Environment));
}

TEST(FMaterialExpressionTests, BuildNestedTextureDefaultsAreValuesAndRecursionIsRejected)
{
	using namespace Durin;
	InitializeDObjectSystem();
	FScopedOfflinePreparation Offline;
	TStrongObjectPtr<DMaterialFunction> Inner(NewObject<DMaterialFunction>(nullptr, "Inner"));
	TStrongObjectPtr<DMaterialFunction> Outer(NewObject<DMaterialFunction>(nullptr, "Outer"));
	auto* Input = NewObject<DMaterialExpressionFunctionInput>(Inner.Get(), "TextureInput");
	auto* Output = NewObject<DMaterialExpressionFunctionOutput>(Inner.Get(), "TextureOutput");
	Input->Id = {1, 0, 0, 1}; Input->Port.Id = {2, 0, 0, 1};
	Output->Id = {1, 0, 0, 2}; Output->Port.Id = {2, 0, 0, 2}; Output->Source = {Input};
	MIR::FFunctionBody InnerBody;
	InnerBody.Expressions = {Input, Output}; InnerBody.AssetPath = "/Direct/Inner";
	InnerBody.Signature.Inputs = {{.Id = Input->Port.Id, .Type = EMaterialProgramValueType::Texture2D, .Name = "Texture",
		.Default = {.Kind = EMaterialFunctionDefaultKind::Texture, .TextureFallback = EMaterialTextureFallback::FlatRGNormal}}};
	InnerBody.Signature.Outputs = {{.Id = Output->Port.Id, .Type = EMaterialProgramValueType::Texture2D, .Name = "Texture"}};
	auto* Nested = NewObject<DMaterialExpressionFunctionCall>(Outer.Get(), "Nested");
	auto* OuterOutput = NewObject<DMaterialExpressionFunctionOutput>(Outer.Get(), "OuterOutput");
	Nested->Id = {3, 0, 0, 1}; Nested->Function = Inner.Get(); Nested->FunctionOutputs = {{Output->Port.Id, EMaterialProgramValueType::Texture2D}};
	OuterOutput->Id = {3, 0, 0, 2}; OuterOutput->Port.Id = {4, 0, 0, 1}; OuterOutput->Source = {Nested, 0, Output->Port.Id};
	MIR::FFunctionBody OuterBody;
	OuterBody.Expressions = {Nested, OuterOutput}; OuterBody.AssetPath = "/Direct/Outer";
	OuterBody.Signature.Outputs = {{.Id = OuterOutput->Port.Id, .Type = EMaterialProgramValueType::Texture2D, .Name = "Texture"}};
	TStrongObjectPtr<DMaterialExpressionFunctionCall> Call(NewObject<DMaterialExpressionFunctionCall>(nullptr, "Call"));
	TStrongObjectPtr<DMaterialExpressionTextureSample2D> Sample(NewObject<DMaterialExpressionTextureSample2D>(nullptr, "Sample"));
	Call->Id = {5, 0, 0, 1}; Call->Function = Outer.Get(); Call->FunctionOutputs = {{OuterOutput->Port.Id, EMaterialProgramValueType::Texture2D}};
	Sample->Id = {5, 0, 0, 2}; Sample->Texture = {Call.Get(), 0, OuterOutput->Port.Id};
	const std::array<DMaterialExpression*, 2> Graph{Call.Get(), Sample.Get()};
	const std::array Roots{FMaterialExpressionInput{Sample.Get()}};
	MIR::FBuildEnvironment Environment{.FindFunction = [&](const DMaterialFunctionInterface& Owner)
		-> std::optional<MIR::FFunctionBody> {
		if (&Owner == Inner.Get()) return InnerBody;
		if (&Owner == Outer.Get()) return OuterBody;
		return std::nullopt;
	}};
	const auto Built = MIR::BuildGraph(Graph, Roots, Environment);
	ASSERT_TRUE(Built);
	EXPECT_EQ(Built.Dependencies.size(), 2u);
	EXPECT_TRUE(Built.Parameters.empty());
	EXPECT_EQ(std::ranges::count_if(Built.IR.Nodes, [](const auto& Node) { return MIR::Matches(Node.Instruction, MIR::ETexture::TextureSample2D); }), 0);
	EXPECT_EQ(Built.IR.Nodes[Built.Roots[0]].GetLiteral(), (FMaterialProgramLiteral{.5f, .5f, 1, 1}));
	const std::array TextureRoots{Sample->Texture};
	EXPECT_FALSE(MIR::BuildGraph(Graph, TextureRoots, Environment));
	auto* Dead = NewObject<DMaterialExpressionScalarConstant>(Inner.Get(), "Dead");
	Dead->Id = {1, 0, 0, 3}; Dead->Value = std::numeric_limits<float>::quiet_NaN();
	InnerBody.Expressions.push_back(Dead);
	EXPECT_FALSE(MIR::BuildGraph(Graph, Roots, Environment));
	InnerBody.Expressions.pop_back();
	Sample->UV = {NewObject<DMaterialExpressionScalarConstant>(nullptr, NAME_None)};
	EXPECT_FALSE(MIR::BuildGraph(Graph, Roots, Environment));
	Sample->UV.Connection = {};
	Sample->ReadMode = EMaterialTextureReadMode::Level;
	Sample->MipValue.Constant = {1.f, 2.f};
	EXPECT_FALSE(MIR::BuildGraph(Graph, Roots, Environment));
	Sample->MipValue.Constant = {1.f};
	EXPECT_TRUE(MIR::BuildGraph(Graph, Roots, Environment));
	Sample->ReadMode = EMaterialTextureReadMode::Implicit;
	Nested->Function = Outer.Get(); Nested->FunctionOutputs = Call->FunctionOutputs; OuterOutput->Source.OutputIndex = 0;
	const auto Recursive = MIR::BuildGraph(Graph, Roots, Environment);
	EXPECT_FALSE(Recursive); EXPECT_TRUE(Recursive.IR.Nodes.empty());
	ASSERT_FALSE(Recursive.Diagnostics.empty());
	EXPECT_EQ(Recursive.Diagnostics[0].CallPath, std::vector<FGuid>{Call->Id});
}

TEST(FMaterialExpressionTests, NormalRGBSamplingInFunctionsFollowsResourceUsageAndFlatFallback)
{
	using namespace Durin;
	InitializeDObjectSystem();
	FScopedOfflinePreparation Offline;
	using Type = EMaterialProgramValueType;
	TStrongObjectPtr<DMaterialFunction> Function(NewObject<DMaterialFunction>(nullptr, NAME_None));
	auto* Input = NewObject<DMaterialExpressionFunctionInput>(Function.Get(), NAME_None);
	auto* Sample = NewObject<DMaterialExpressionTextureSample2D>(Function.Get(), NAME_None);
	auto* Output = NewObject<DMaterialExpressionFunctionOutput>(Function.Get(), NAME_None);
	Input->Id = FGuid::NewGuid(); Input->Port.Id = FGuid::NewGuid();
	Sample->Id = FGuid::NewGuid(); Sample->Texture = {Input};
	Output->Id = FGuid::NewGuid(); Output->Port.Id = FGuid::NewGuid(); Output->Source = {Sample, 1};
	MIR::FFunctionBody Body;
	Body.Expressions = {Input, Sample, Output}; Body.AssetPath = "/Direct/SampleNormalRGB";
	Body.Signature.Inputs = {{.Id = Input->Port.Id, .Type = Type::Texture2D, .Name = "Texture",
		.Default = {.Kind = EMaterialFunctionDefaultKind::Texture, .TextureFallback = EMaterialTextureFallback::FlatRGNormal}}};
	Body.Signature.Outputs = {{.Id = Output->Port.Id, .Type = Type::Float3, .Name = "Normal"}};
	Body.Signature.Outputs[0].Constraint = {
		.Mode = EMaterialFunctionValueConstraintMode::Exact,
		.Stages = EMaterialEvaluationStage::Pixel,
		.Kind = EMaterialSpatialKind::Normal,
		.Space = EMaterialCoordinateSpace::Tangent};
	ASSERT_TRUE(Function->SetFunctionExpressions(Durin::Testing::WithFunctionPorts(Body.Signature, Body.Expressions)));
	TStrongObjectPtr<DMaterialExpressionTextureParameter> Texture(NewObject<DMaterialExpressionTextureParameter>(nullptr, NAME_None));
	Texture->Id = FGuid::NewGuid(); Texture->Metadata = {.Id = FGuid::NewGuid(), .Name = "NormalTexture"};
	TStrongObjectPtr<DMaterialExpressionFunctionCall> Call(NewObject<DMaterialExpressionFunctionCall>(nullptr, NAME_None));
	Call->Id = FGuid::NewGuid(); Call->Function = Function.Get();
	Call->FunctionInputs = {{Input->Port.Id, Type::Texture2D, {Texture.Get()}}};
	Call->FunctionOutputs = {{Output->Port.Id, Type::Float3}};
	const std::array<DMaterialExpression*, 2> Graph{Texture.Get(), Call.Get()};
	const std::array Roots{FMaterialExpressionInput{Call.Get(), 0, Output->Port.Id}};
	MIR::FBuildEnvironment Environment{.FindFunction = [&](const DMaterialFunctionInterface&) { return std::optional(Body); }};
	FXxHash128 ColorFingerprint, NormalFingerprint;
	FMaterialRootInputs Surface; Surface.Get(EMaterialProperty::MP_Normal) = Roots[0];
	ASSERT_TRUE(MIR::FGraphBuilder::ValidateSurface(Graph, Surface, &ColorFingerprint));
	const auto Color = MIR::BuildGraph(Graph, Roots, Environment);
	EXPECT_FALSE(Color);
	Texture->TextureUsage = ETextureUsage::Normal;
	ASSERT_TRUE(MIR::FGraphBuilder::ValidateSurface(Graph, Surface, &NormalFingerprint));
	EXPECT_NE(ColorFingerprint, NormalFingerprint);
	const auto Normal = MIR::BuildGraph(Graph, Roots, Environment);
	ASSERT_TRUE(Normal);
	EXPECT_TRUE(MIR::Matches(Normal.IR.Nodes[Normal.Roots[0]].GetInstruction(), MIR::FInstruction{MIR::FOperator{MIR::EOperator::DecodeNormalRG}}));
	EXPECT_EQ(std::ranges::count_if(Normal.IR.Nodes, [](const auto& Node) { return MIR::Matches(Node.Instruction, MIR::ETexture::TextureSample2D); }), 1);
	Call->FunctionInputs.clear();
	const auto Flat = MIR::BuildGraph(Graph, Roots, Environment);
	ASSERT_TRUE(Flat);
	const auto& Decoded = Flat.IR.Nodes[Flat.Roots[0]];
	ASSERT_TRUE(MIR::Matches(Decoded.GetInstruction(), MIR::FInstruction{MIR::FOperator{MIR::EOperator::DecodeNormalRG}}));
	const auto& RG = Flat.IR.Nodes[Decoded.Inputs[0]];
	EXPECT_EQ(Flat.IR.Nodes[RG.Inputs[0]].GetLiteral(), (FMaterialProgramLiteral{.5f, .5f, 1, 1}));
	EXPECT_EQ(std::ranges::count_if(Flat.IR.Nodes, [](const auto& Node) { return MIR::Matches(Node.Instruction, MIR::ETexture::TextureSample2D); }), 0);
}

TEST(FMaterialExpressionTests, FunctionPortsUseValidCast)
{
	using namespace Durin;
	InitializeDObjectSystem();
	FScopedOfflinePreparation Offline;
	using Type = EMaterialProgramValueType;
	for (const auto Width : {Type::Float2, Type::Float3, Type::Float4})
	for (const auto SourceType : {Type::Float, Type::Float4})
	for (const bool AtInput : {false, true})
	{
		TStrongObjectPtr<DMaterialFunction> Function(NewObject<DMaterialFunction>(nullptr, NAME_None));
		auto* Input = NewObject<DMaterialExpressionFunctionInput>(Function.Get(), NAME_None);
		auto* Output = NewObject<DMaterialExpressionFunctionOutput>(Function.Get(), NAME_None);
		Input->Id = FGuid::NewGuid(); Input->Port.Id = FGuid::NewGuid();
		Output->Id = FGuid::NewGuid(); Output->Port.Id = FGuid::NewGuid(); Output->Source = {Input};
		MIR::FFunctionBody Body;
		Body.Expressions = {Input, Output}; Body.AssetPath = "/Direct/Broadcast";
		const auto InputType = AtInput ? Width : SourceType;
		Body.Signature.Inputs = {{.Id = Input->Port.Id, .Type = InputType, .Name = "Value", .bRequired = true}};
		Body.Signature.Outputs = {{.Id = Output->Port.Id, .Type = Width, .Name = "Result"}};
		ASSERT_TRUE(Function->SetFunctionExpressions(Durin::Testing::WithFunctionPorts(Body.Signature, Body.Expressions)));
		TStrongObjectPtr<DMaterialExpressionScalarConstant> Scalar(NewObject<DMaterialExpressionScalarConstant>(nullptr, NAME_None));
		Scalar->Id = FGuid::NewGuid(); Scalar->Value = .25f;
		TStrongObjectPtr<DMaterialExpressionVector4Constant> Vector(NewObject<DMaterialExpressionVector4Constant>(nullptr, NAME_None));
		Vector->Id = FGuid::NewGuid(); Vector->Value = {1, 2, 3, 4};
		auto* Source = SourceType == Type::Float ? static_cast<DMaterialExpression*>(Scalar.Get()) : Vector.Get();
		TStrongObjectPtr<DMaterialExpressionFunctionCall> Call(NewObject<DMaterialExpressionFunctionCall>(nullptr, NAME_None));
		Call->Id = FGuid::NewGuid(); Call->Function = Function.Get();
		Call->FunctionInputs = {{Input->Port.Id, InputType, {Source}}};
		Call->FunctionOutputs = {{Output->Port.Id, Width}};
		const std::array<DMaterialExpression*, 2> Graph{Source, Call.Get()};
		ASSERT_TRUE(MIR::FGraphBuilder::ValidateSurface(Graph, {}));
		const std::array Roots{FMaterialExpressionInput{Call.Get(), 0, Output->Port.Id}};
		MIR::FBuildEnvironment Environment{.FindFunction = [&](const DMaterialFunctionInterface&) { return std::optional(Body); }};
		const auto Built = MIR::BuildGraph(Graph, Roots, Environment);
		ASSERT_TRUE(Built);
		const auto& Result = Built.IR.Nodes[Built.Roots[0]];
		EXPECT_EQ(Result.ResultType, Width);
		if (SourceType == Type::Float)
		{
			EXPECT_TRUE(MIR::Matches(Result.GetInstruction(), MIR::FInstruction(static_cast<MIR::EComposite>(static_cast<uint8>(MIR::EComposite::Splat2) + static_cast<uint8>(Width) - 1))));
			ASSERT_EQ(Result.Inputs.size(), 1u);
			EXPECT_FLOAT_EQ(Built.IR.Nodes[Result.Inputs[0]].GetLiteral().X, .25f);
		}
		else if (Width == Type::Float4)
			EXPECT_TRUE(MIR::Matches(Result.GetInstruction(), MIR::FInstruction{MIR::FConstant{}}));
		else
		{
			ASSERT_TRUE(MIR::Matches(Result.GetInstruction(), MIR::FInstruction{MIR::FSwizzle{}}));
			const auto Mask = Result.GetSwizzle();
			EXPECT_EQ(Mask.Length, static_cast<uint8>(Width) + 1);
			for (uint8 Lane = 0; Lane < Mask.Length; ++Lane) EXPECT_EQ(Mask.Components[Lane], Lane);
		}
	}
}

TEST(FMaterialExpressionTests, BuildFunctionDefaultsPreserveAliasUVAndSurfaceSemantics)
{
	using namespace Durin;
	InitializeDObjectSystem();
	FScopedOfflinePreparation Offline;
	TStrongObjectPtr<DMaterialFunction> Function(NewObject<DMaterialFunction>(nullptr, "DefaultKinds"));
	MIR::FFunctionBody Body;
	Body.AssetPath = "/Direct/DefaultKinds";
	const FGuid ScalarId{1, 0, 0, 1}, AliasId{1, 0, 0, 2}, UVId{1, 0, 0, 3}, SurfaceId{1, 0, 0, 4};
	Body.Signature.Inputs = {
		{.Id = ScalarId, .Type = EMaterialProgramValueType::Float, .Name = "Scalar", .Default = {.Kind = EMaterialFunctionDefaultKind::Numeric, .Numeric = {.625f}}},
		{.Id = AliasId, .Type = EMaterialProgramValueType::Float, .Name = "Alias", .Default = {.Kind = EMaterialFunctionDefaultKind::Input, .InputId = ScalarId}},
		{.Id = UVId, .Type = EMaterialProgramValueType::Float2, .Name = "UV", .Default = {.Kind = EMaterialFunctionDefaultKind::UV0}},
		{.Id = SurfaceId, .Type = EMaterialProgramValueType::MaterialAttributes, .Name = "Surface", .Default = {.Kind = EMaterialFunctionDefaultKind::MaterialAttributes}}};
	GetMaterialSurfaceOutputDefault(Body.Signature.Inputs[3].Default.Surface, EMaterialProperty::MP_BaseColor) = {.2f, .3f, .4f};
	TStrongObjectPtr<DMaterialExpressionFunctionCall> Call(NewObject<DMaterialExpressionFunctionCall>(nullptr, "DefaultsCall"));
	Call->Id = {3, 0, 0, 1}; Call->Function = Function.Get();
	std::vector<FMaterialExpressionInput> Roots;
	for (uint32 Index = 1; Index < 4; ++Index)
	{
		auto* Input = NewObject<DMaterialExpressionFunctionInput>(Function.Get(), FName(std::format("Input{}", Index)));
		auto* Output = NewObject<DMaterialExpressionFunctionOutput>(Function.Get(), FName(std::format("Output{}", Index)));
		Input->Id = {2, 0, 0, Index}; Input->Port.Id = Body.Signature.Inputs[Index].Id;
		Output->Id = {2, 0, 1, Index}; Output->Port.Id = {1, 0, 1, Index}; Output->Source = {Input};
		Body.Expressions.push_back(Input); Body.Expressions.push_back(Output);
		Body.Signature.Outputs.push_back({.Id = Output->Port.Id, .Type = Body.Signature.Inputs[Index].Type, .Name = std::format("Output{}", Index)});
		Call->FunctionOutputs.push_back({Output->Port.Id, Body.Signature.Inputs[Index].Type});
		Roots.push_back({Call.Get(), 0, Output->Port.Id});
	}
	const std::array<DMaterialExpression*, 1> Graph{Call.Get()};
	MIR::FBuildEnvironment Environment{.FindFunction = [&](const DMaterialFunctionInterface&) { return std::optional(Body); }};
	const auto Built = MIR::BuildGraph(Graph, Roots, Environment);
	ASSERT_TRUE(Built);
	EXPECT_FLOAT_EQ(Built.IR.Nodes[Built.Roots[0]].GetLiteral().X, .625f);
	const auto& UV = Built.IR.Nodes[Built.Roots[1]];
	EXPECT_TRUE(MIR::Matches(UV.GetInstruction(), MIR::FInstruction{MIR::EExternal::UVChannel}));
	EXPECT_FLOAT_EQ(Built.IR.Nodes[UV.Inputs[0]].GetLiteral().X, 0.f);
	const auto& Surface = Built.IR.Nodes[Built.Roots[2]];
	EXPECT_TRUE(MIR::Matches(Surface.GetInstruction(), MIR::FInstruction{MIR::FMakeMaterialAttributes{}}));
	EXPECT_EQ(Built.IR.Nodes[Surface.Inputs[0]].GetLiteral(), (FMaterialProgramLiteral{.2f, .3f, .4f}));
	Body.Signature.Inputs[0].Default = {.Kind = EMaterialFunctionDefaultKind::Input, .InputId = AliasId};
	const auto Cyclic = MIR::BuildGraph(Graph, Roots, Environment);
	EXPECT_FALSE(Cyclic); EXPECT_TRUE(Cyclic.IR.Nodes.empty());
	ASSERT_FALSE(Cyclic.Diagnostics.empty());
	EXPECT_TRUE(Cyclic.Diagnostics[0].PortId.IsValid());
	EXPECT_EQ(Cyclic.Diagnostics[0].FunctionAssetPath, Body.AssetPath);
	EXPECT_EQ(Cyclic.Diagnostics[0].CallPath, std::vector<FGuid>{Call->Id});
}

TEST(FMaterialExpressionTests, ConnectedAddDefaultsAffectEditFingerprintAndPreserveEmittedIR)
{
	using namespace Durin;
	InitializeDObjectSystem();
	TStrongObjectPtr<DMaterialExpressionScalarConstant> Source(NewObject<DMaterialExpressionScalarConstant>(nullptr, NAME_None));
	TStrongObjectPtr<DMaterialExpressionAdd> Add(NewObject<DMaterialExpressionAdd>(nullptr, NAME_None));
	Source->Id = FGuid::NewGuid();
	Add->Id = FGuid::NewGuid();
	EXPECT_EQ(Add->ConstA, 0.f);
	EXPECT_EQ(Add->ConstB, 1.f);
	Add->A = {Source.Get()};
	Add->B = {Source.Get()};
	const std::array<DMaterialExpression*, 2> Expressions{Source.Get(), Add.Get()};
	const std::array Roots{FMaterialExpressionInput{Add.Get()}};
	FMaterialRootInputs Surface;
	Surface.Get(EMaterialProperty::MP_Roughness) = Roots.front();
	FXxHash128 Initial, ChangedA, ChangedB;
	ASSERT_TRUE(MIR::FGraphBuilder::ValidateSurface(Expressions, Surface, &Initial));
	const auto Before = MIR::BuildGraph(Expressions, Roots);
	ASSERT_TRUE(Before);
	Add->ConstA = 2.f;
	ASSERT_TRUE(MIR::FGraphBuilder::ValidateSurface(Expressions, Surface, &ChangedA));
	EXPECT_NE(Initial, ChangedA);
	Add->ConstB = 3.f;
	ASSERT_TRUE(MIR::FGraphBuilder::ValidateSurface(Expressions, Surface, &ChangedB));
	EXPECT_NE(ChangedA, ChangedB);
	const auto After = MIR::BuildGraph(Expressions, Roots);
	ASSERT_TRUE(After);
	EXPECT_EQ(Before.IR, After.IR);
}

TEST(FMaterialExpressionTests, BinaryArithmeticDerivesWidthFromInputsAndPadsOnlyMissingLanes)
{
	using namespace Durin;
	using Type = EMaterialProgramValueType;
	InitializeDObjectSystem();
	const auto Verify = []<class T>(MIR::EOperator Op) {
		SCOPED_TRACE(T::StaticClass()->GetName());
		auto* Expression = NewObject<T>(nullptr, NAME_None);
		auto* Pair = NewObject<DMaterialExpressionVector2Constant>(nullptr, NAME_None);
		auto* Triple = NewObject<DMaterialExpressionVector3Constant>(nullptr, NAME_None);
		const std::array<DMaterialExpression*, 3> Nodes{Pair, Triple, Expression};
		for (auto* Node : Nodes) Node->Id = FGuid::NewGuid();
		Pair->Value = {1, 2};
		Triple->Value = {10, 20, 30};

		const std::array Roots{FMaterialExpressionInput{Expression}};
		const auto Check = [&](Type Expected) {
			EXPECT_EQ(Expression->GetOutputValueType(0), Expected);
			const auto Built = MIR::BuildGraph(Nodes, Roots);
			EXPECT_TRUE(Built);
			if (Built) EXPECT_EQ(Built.IR.Nodes[Built.Roots.front()].ResultType, Expected);
			return Built;
		};
		Check(Type::Float);
		Expression->B = {Triple};
		const auto Broadcast = Check(Type::Float3);
		ASSERT_TRUE(Broadcast);
		const auto& OperatorNode = Broadcast.IR.Nodes[Broadcast.Roots.front()];
		EXPECT_TRUE(MIR::Matches(OperatorNode.GetInstruction(), Op));
		const bool TracksBroadcast = Op == MIR::EOperator::Multiply || Op == MIR::EOperator::Divide;
		EXPECT_EQ(OperatorNode.ScalarBroadcastMask, TracksBroadcast ? 1 : 0);
		const auto& Scalar = Broadcast.IR.Nodes[Broadcast.IR.Nodes[Broadcast.Roots.front()].Inputs[0]];
		EXPECT_TRUE(MIR::Matches(Scalar.GetInstruction(), MIR::EComposite::Splat3));
		Expression->A = {Pair};
		const auto Mixed = Check(Type::Float3);
		ASSERT_TRUE(Mixed);
		const auto& Padded = Mixed.IR.Nodes[Mixed.IR.Nodes[Mixed.Roots.front()].Inputs[0]];
		ASSERT_EQ(Padded.Inputs.size(), 3u);
		for (uint8 Lane = 0; Lane < 2; ++Lane)
			EXPECT_EQ(Mixed.IR.Nodes[Padded.Inputs[Lane]].GetSwizzle().Components[0], Lane);
		EXPECT_FLOAT_EQ(Mixed.IR.Nodes[Padded.Inputs[2]].GetLiteral().X, 0.f);
		Expression->B = {};
		const auto RightBroadcast = Check(Type::Float2);
		ASSERT_TRUE(RightBroadcast);
		EXPECT_EQ(RightBroadcast.IR.Nodes[RightBroadcast.Roots.front()].ScalarBroadcastMask, TracksBroadcast ? 2 : 0);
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
	InitializeDObjectSystem();
	TStrongObjectPtr<DMaterialExpressionScalarConstant> Constant(NewObject<DMaterialExpressionScalarConstant>(nullptr, "BuildConstant"));
	TStrongObjectPtr<DMaterialExpressionAdd> Add(NewObject<DMaterialExpressionAdd>(nullptr, "BuildAdd"));
	Constant->Id = {1, 2, 3, 1}; Constant->Value = .25f;
	Add->Id = {1, 2, 3, 2}; Add->A = {Constant.Get()}; Add->ConstA = .75f; Add->ConstB = .5f;
	const std::array<DMaterialExpression*, 2> Expressions{Constant.Get(), Add.Get()};
	const std::array Roots{FMaterialExpressionInput{Add.Get()}, FMaterialExpressionInput{Add.Get()}};
	const auto Built = MIR::BuildGraph(Expressions, Roots);
	ASSERT_TRUE(Built);
	ASSERT_EQ(Built.IR.Nodes.size(), 3u);
	EXPECT_EQ(Built.Roots[0], Built.Roots[1]);
	EXPECT_TRUE(MIR::Matches(Built.IR.Nodes.back().GetInstruction(), MIR::FInstruction{MIR::FOperator{MIR::EOperator::Add}}));
	EXPECT_FLOAT_EQ(Built.IR.Nodes[0].GetLiteral().X, .25f);
	EXPECT_FLOAT_EQ(Built.IR.Nodes[1].GetLiteral().X, .5f);
	EXPECT_EQ(Built.Sources.back().NodeId, Add->Id);
	Constant->Value = .125f;
	EXPECT_FLOAT_EQ(Built.IR.Nodes[0].GetLiteral().X, .25f);
	Add->A = {};
	const auto Disconnected = MIR::BuildGraph(Expressions, Roots);
	ASSERT_TRUE(Disconnected);
	EXPECT_FLOAT_EQ(Disconnected.IR.Nodes[Disconnected.IR.Nodes[Disconnected.Roots[0]].Inputs[0]].GetLiteral().X, .75f);
	const auto Reject = [&] {
		const auto Failed = MIR::BuildGraph(Expressions, Roots);
		EXPECT_FALSE(Failed);
		EXPECT_TRUE(Failed.IR.Nodes.empty());
		EXPECT_TRUE(Failed.Roots.empty());
		EXPECT_TRUE(Failed.Parameters.empty());
		EXPECT_TRUE(Failed.Sources.empty());
	};
	Add->A = {Add.Get()}; Reject();
	Add->A = {NewObject<DMaterialExpressionScalarConstant>(nullptr, NAME_None)}; Reject();
	Add->A = {Constant.Get(), 1}; Reject();
	Add->A = {Constant.Get()};
	Add->ConstA = std::numeric_limits<float>::infinity(); Reject();
}

TEST(FMaterialExpressionTests, ValidCastLowersEmissiveToTheSameIRAsAnExplicitRGBMask)
{
	using namespace Durin;
	InitializeDObjectSystem();
	TStrongObjectPtr<DMaterialExpressionVector4Constant> Vector(NewObject<DMaterialExpressionVector4Constant>(nullptr, NAME_None));
	TStrongObjectPtr<DMaterialExpressionComponentMask> Mask(NewObject<DMaterialExpressionComponentMask>(nullptr, NAME_None));
	Vector->Id = FGuid::NewGuid();
	Vector->Value = {5, 4, 3, 2};
	Mask->Id = FGuid::NewGuid();
	Mask->Input = {Vector.Get()};
	Mask->SetChannels({true, true, true, false});
	const std::array<DMaterialExpression*, 2> Expressions{Vector.Get(), Mask.Get()};
	FMaterialRootInputs Outputs;
	Outputs.Get(EMaterialProperty::MP_EmissiveColor) = {Vector.Get()};
	const auto Implicit = MIR::FGraphBuilder(Expressions).FinishSurface(Outputs);
	ASSERT_TRUE(Implicit);
	Outputs.Get(EMaterialProperty::MP_EmissiveColor) = {Mask.Get()};
	const auto Explicit = MIR::FGraphBuilder(Expressions).FinishSurface(Outputs);
	ASSERT_TRUE(Explicit);
	EXPECT_EQ(Implicit.IR.Nodes, Explicit.IR.Nodes);
	EXPECT_EQ(Implicit.IR.GetAttribute(EMaterialProperty::MP_EmissiveColor).ExpressionIndex,
		Explicit.IR.GetAttribute(EMaterialProperty::MP_EmissiveColor).ExpressionIndex);
}

TEST(FMaterialExpressionTests, SamplingOutputSelectorsPreserveChannelsAndRejectRetiredIndex)
{
	using namespace Durin;
	InitializeDObjectSystem();
	TStrongObjectPtr<DMaterialExpressionTextureSample2D> Sample(NewObject<DMaterialExpressionTextureSample2D>(nullptr, NAME_None));
	TStrongObjectPtr<DMaterialExpressionTextureSampleParameter2D> Parameter(NewObject<DMaterialExpressionTextureSampleParameter2D>(nullptr, NAME_None));
	Sample->Id = FGuid::NewGuid();
	Parameter->Id = FGuid::NewGuid();
	Parameter->Metadata.Id = FGuid::NewGuid();
	Parameter->Metadata.Name = "Sample";
	Sample->Texture = {Parameter.Get(), 7};
	const std::array<DMaterialExpression*, 2> Expressions{Sample.Get(), Parameter.Get()};
	for (auto* Expression : std::array<DMaterialExpression*, 2>{Sample.Get(), Parameter.Get()})
	{
		for (const uint8 Index : {0, 1, 2, 3, 4, 5, 6, 7, 8, 255})
		{
			SCOPED_TRACE(static_cast<int>(Index));
			const auto Built = MIR::BuildGraph(Expressions, std::array{FMaterialExpressionInput{Expression, Index}});
			const bool Valid = Index <= 5 || (Expression == Parameter.Get() && Index == 7);
			ASSERT_EQ(static_cast<bool>(Built), Valid) << (Built.Diagnostics.empty() ? "" : Built.Diagnostics.front().Message);
			if (!Valid) continue;
			const auto& Root = Built.IR.Nodes[Built.Roots.front()];
			EXPECT_EQ(Root.ResultType, Index == 0 ? EMaterialProgramValueType::Float4
				: Index == 1 ? EMaterialProgramValueType::Float3
				: Index == 7 ? EMaterialProgramValueType::Texture2D : EMaterialProgramValueType::Float);
			if (Index >= 1 && Index <= 5)
			{
				EXPECT_TRUE(MIR::Matches(Root.GetInstruction(), MIR::FInstruction{MIR::FSwizzle{}}));
				EXPECT_EQ(std::get<MIR::FSwizzle>(Root.Instruction).Components[0], Index == 1 ? 0 : Index - 2);
			}
		}
	}
}

TEST(FMaterialExpressionTests, MultiOutputEmissionSharesSampleAndResourceAcrossConsumers)
{
	using namespace Durin;
	InitializeDObjectSystem();
	TStrongObjectPtr<DMaterialExpressionTextureSampleParameter2D> Sample(NewObject<DMaterialExpressionTextureSampleParameter2D>(nullptr, NAME_None));
	Sample->Id = FGuid::NewGuid();
	Sample->Metadata = {.Id = FGuid::NewGuid(), .Name = "SharedSample"};
	Sample->TextureUsage = ETextureUsage::Normal;
	const std::array<DMaterialExpression*, 1> Expressions{Sample.Get()};
	const std::array Roots{FMaterialExpressionInput{Sample.Get(), 5}, FMaterialExpressionInput{Sample.Get(), 7},
		FMaterialExpressionInput{Sample.Get(), 1}, FMaterialExpressionInput{Sample.Get(), 0},
		FMaterialExpressionInput{Sample.Get(), 2}, FMaterialExpressionInput{Sample.Get(), 1}};
	const auto Built = MIR::BuildGraph(Expressions, Roots);
	ASSERT_TRUE(Built);
	ASSERT_EQ(Built.Roots.size(), Roots.size());
	EXPECT_EQ(Built.Roots[2], Built.Roots[5]);
	EXPECT_EQ(std::ranges::count_if(Built.IR.Nodes, [](const auto& Node) { return MIR::Matches(Node.Instruction, MIR::ETexture::TextureSample2D); }), 1);
	EXPECT_EQ(std::ranges::count_if(Built.IR.Nodes, [](const auto& Node) { return MIR::Matches(Node.Instruction, MIR::EParameter::TextureParameter); }), 1);
	const auto SampleIndex = Built.Roots[3];
	EXPECT_EQ(Built.IR.Nodes[SampleIndex].Inputs.front(), Built.Roots[1]);
	EXPECT_EQ(Built.IR.Nodes[Built.Roots[0]].Inputs.front(), SampleIndex);
	EXPECT_EQ(Built.IR.Nodes[Built.Roots[4]].Inputs.front(), SampleIndex);
	const auto& Normal = Built.IR.Nodes[Built.Roots[2]];
	EXPECT_TRUE(MIR::Matches(Normal.GetInstruction(), MIR::FInstruction{MIR::FOperator{MIR::EOperator::DecodeNormalRG}}));
	EXPECT_EQ(Built.IR.Nodes[Normal.Inputs.front()].Inputs.front(), SampleIndex);
	EXPECT_TRUE(std::ranges::all_of(Built.Sources, [&](const auto& Source) { return Source.NodeId == Sample->Id; }));

	// A previously registered resource output must not hide a cycle through another output.
	Sample->UV = {Sample.Get(), 1};
	const auto Cyclic = MIR::BuildGraph(Expressions, Roots);
	ASSERT_FALSE(Cyclic);
	ASSERT_FALSE(Cyclic.Diagnostics.empty());
	EXPECT_EQ(Cyclic.Diagnostics.front().Message, "Expression inputs contain a cycle or exceed the traversal depth bound.");
	EXPECT_EQ(Cyclic.Diagnostics.front().NodeId, Sample->Id);
	EXPECT_TRUE(Cyclic.IR.Nodes.empty());
	EXPECT_TRUE(Cyclic.Roots.empty());
	EXPECT_TRUE(Cyclic.Parameters.empty());
	EXPECT_TRUE(Cyclic.Sources.empty());
}

TEST(FMaterialExpressionTests, MultiOutputSampleRejectsNonTextureInput)
{
	using namespace Durin;
	InitializeDObjectSystem();
	TStrongObjectPtr<DMaterialExpressionScalarConstant> Scalar(NewObject<DMaterialExpressionScalarConstant>(nullptr, NAME_None));
	TStrongObjectPtr<DMaterialExpressionTextureSample2D> Sample(NewObject<DMaterialExpressionTextureSample2D>(nullptr, NAME_None));
	Scalar->Id = FGuid::NewGuid();
	Sample->Id = FGuid::NewGuid();
	Sample->Texture = {Scalar.Get()};
	const std::array<DMaterialExpression*, 2> Expressions{Sample.Get(), Scalar.Get()};
	const auto Built = MIR::BuildGraph(Expressions, std::array{FMaterialExpressionInput{Sample.Get(), 1}});
	ASSERT_FALSE(Built);
	ASSERT_FALSE(Built.Diagnostics.empty());
	EXPECT_EQ(Built.Diagnostics.front().Message, "Expression input has an incompatible type.");
	EXPECT_TRUE(Built.IR.Nodes.empty());
}

TEST(FMaterialExpressionTests, BuildSamplesAndSurfaceAttributesWithoutProgramNodes)
{
	using namespace Durin;
	InitializeDObjectSystem();
	TStrongObjectPtr<DMaterialExpressionTextureSampleParameter2D> Sample(NewObject<DMaterialExpressionTextureSampleParameter2D>(nullptr, "BuildSample"));
	TStrongObjectPtr<DMaterialExpressionMakeMaterialAttributes> Surface(NewObject<DMaterialExpressionMakeMaterialAttributes>(nullptr, "BuildSurface"));
	TStrongObjectPtr<DMaterialExpressionGetMaterialAttributes> Get(NewObject<DMaterialExpressionGetMaterialAttributes>(nullptr, "BuildGet"));
	Sample->Id = {1, 2, 3, 1}; Sample->Metadata.Id = {4, 5, 6, 7}; Sample->Metadata.Name = "Sample";
	Sample->TextureUsage = ETextureUsage::Normal;
	Surface->Id = {1, 2, 3, 2};
	EXPECT_EQ(Surface->GetExpressionInputForProperty(EMaterialProperty::MP_BaseColor), &Surface->BaseColor);
	EXPECT_EQ(std::as_const(*Surface).GetExpressionInputForProperty(EMaterialProperty::MP_MaterialAttributes), nullptr);
	EXPECT_EQ(Surface->GetExpressionInputForProperty(static_cast<EMaterialProperty>(254)), nullptr);
	Surface->Normal = {Sample.Get(), 1};
	Get->Id = {1, 2, 3, 3}; Get->Surface = {Surface.Get()};
	const std::array<DMaterialExpression*, 3> Expressions{Sample.Get(), Surface.Get(), Get.Get()};
	const std::array Roots{FMaterialExpressionInput{Surface.Get()}, FMaterialExpressionInput{Get.Get(), 0}, FMaterialExpressionInput{Sample.Get(), 7}};
	auto Built = MIR::BuildGraph(Expressions, Roots);
	ASSERT_TRUE(Built);
	EXPECT_EQ(std::ranges::count_if(Built.IR.Nodes, [](const auto& Node) { return MIR::Matches(Node.Instruction, MIR::ETexture::TextureSample2D); }), 1);
	EXPECT_EQ(Built.IR.Nodes[Built.Roots[1]].ResultType, EMaterialProgramValueType::Float3);
	EXPECT_EQ(Built.IR.Nodes[Built.Roots[2]].ResultType, EMaterialProgramValueType::Texture2D);
	ASSERT_EQ(Built.Parameters.size(), 1u);
	EXPECT_EQ(Built.Parameters[0].Id, Sample->Metadata.Name.ToString());
	Built.IR.bAggregateAttributes = true;
	Built.IR.AggregateAttributesIndex = Built.Roots[0];
	MIR::FCompilerInput CompilerInput{.IR = Built.IR, .Parameters = Built.Parameters, .Sources = Built.Sources};

	const auto CompilerEnvironmentResult = BuildDefaultMaterialCompilerEnvironment(CompilerInput.Environment);
	ASSERT_TRUE(CompilerEnvironmentResult) << CompilerEnvironmentResult.error();
	const auto Normalized = MIR::Normalize(CompilerInput);
	ASSERT_TRUE(Normalized);
	const auto Source = GenerateMaterialProgramSlang(Normalized.IR, Normalized.Layout);
	ASSERT_TRUE(Source);
	EXPECT_NE(Source.Source.find("Sample("), std::string::npos);
	const auto Compiled = MIR::Compile(CompilerInput);
	ASSERT_TRUE(Compiled) << (Compiled.Diagnostics.empty() ? "Missing diagnostic" : Compiled.Diagnostics.front().Message);
	EXPECT_EQ(Compiled.GetShaderMap().CompiledShaders.size(), GetDefaultMaterialShaderEntries().size());
	Get->AttributeIDs = {FMaterialAttributeDefinitionMap::GetID(EMaterialProperty::MP_Normal)};
	EXPECT_FALSE(MIR::BuildGraph(Expressions, Roots));
}

TEST(FMaterialExpressionTests, TypedOwnersRoundTripAndDuplicateOnlyApplicableFields)
{
	using namespace Durin;
	InitializeDObjectSystem();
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
	TStrongObjectPtr<DObject> Working(NewObject<DObject>(nullptr, "TypedWorkingGraph"));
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
	Texture->DefaultValue.SamplerState.AddressV = EMaterialSamplerAddressMode::ClampToEdge;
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
		std::optional<Durin::UnifiedError::FError> LoadedValueError;
		auto LoadedValue = LoadObject<DMaterial>(Testing::MakePackageLeafAssetObjectPathForTests(Path), nullptr, &LoadedValueError);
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
			EXPECT_EQ(Value->DefaultValue.SamplerState.AddressV, EMaterialSamplerAddressMode::ClampToEdge);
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
	InitializeDObjectSystem();
	TStrongObjectPtr<DMaterialExpressionVector3Constant> Source(NewObject<DMaterialExpressionVector3Constant>(nullptr, "Source"));
	TStrongObjectPtr<DMaterialExpressionLerp> Lerp(NewObject<DMaterialExpressionLerp>(nullptr, "Lerp"));
	Source->Id = {5, 6, 7, 8}; Source->Value = {1, 2, 3};
	Lerp->Id = {1, 2, 3, 4};

	Lerp->A = {Source.Get()};
	Lerp->ConstA = .1f;
	Lerp->ConstB = .4f;
	Lerp->ConstAlpha = .25f;
	const std::array<DMaterialExpression*, 2> Expressions{Source.Get(), Lerp.Get()};
	const std::array Roots{FMaterialExpressionInput{Lerp.Get()}};
	ASSERT_TRUE(MIR::BuildGraph(Expressions, Roots));
	Lerp->A = {};
	const auto Disconnected = MIR::BuildGraph(Expressions, Roots);
	ASSERT_TRUE(Disconnected);
	const auto& LerpNode = Disconnected.IR.Nodes[Disconnected.Roots[0]];
	EXPECT_EQ(LerpNode.ResultType, EMaterialProgramValueType::Float);
	EXPECT_FLOAT_EQ(Disconnected.IR.Nodes[LerpNode.Inputs[0]].GetLiteral().X, .1f);
	Lerp->Alpha = {Source.Get()};
	const auto VectorAlpha = MIR::BuildGraph(Expressions, Roots);
	ASSERT_TRUE(VectorAlpha);
	const auto& Blend = VectorAlpha.IR.Nodes[VectorAlpha.Roots[0]];
	EXPECT_EQ(Blend.ResultType, EMaterialProgramValueType::Float3);
	EXPECT_EQ(Lerp->GetOutputValueType(0), Blend.ResultType);
	EXPECT_TRUE(MIR::Matches(VectorAlpha.IR.Nodes[Blend.Inputs[0]].GetInstruction(), MIR::EComposite::Splat3));
	EXPECT_EQ(VectorAlpha.IR.Nodes[Blend.Inputs[2]].GetLiteral(), (FMaterialProgramLiteral{1, 2, 3}));
	Lerp->Alpha = {};
	Lerp->ConstAlpha = std::numeric_limits<float>::infinity();
	EXPECT_FALSE(MIR::BuildGraph(Expressions, Roots));
	auto* Vector = NewObject<DMaterialExpressionVector4Constant>(nullptr, NAME_None);
	Vector->Value = {1, 2, 3, 4};
	auto* Blue = NewObject<DMaterialExpressionComponentMask>(nullptr, NAME_None);
	auto* Red = NewObject<DMaterialExpressionComponentMask>(nullptr, NAME_None);
	auto* BR = NewObject<DMaterialExpressionAppendVector>(nullptr, NAME_None);
	const std::array<DMaterialExpression*, 4> Reordered{Vector, Blue, Red, BR};
	for (auto* Node : Reordered) Node->Id = FGuid::NewGuid();
	Blue->Input = Red->Input = {Vector};
	Blue->SetChannels({false, false, true, false});
	BR->A = {Blue};
	BR->B = {Red};
	const std::array ReorderedRoots{FMaterialExpressionInput{BR}};
	const auto Built = MIR::BuildGraph(Reordered, ReorderedRoots);
	ASSERT_TRUE(Built);
	const auto& Pair = Built.IR.Nodes[Built.Roots[0]];
	ASSERT_TRUE(MIR::Matches(Pair.GetInstruction(), MIR::FInstruction{MIR::EComposite::MakeFloat2}));
	EXPECT_EQ(Built.IR.Nodes[Pair.Inputs[0]].GetSwizzle().Components[0], 2);
	EXPECT_EQ(Built.IR.Nodes[Pair.Inputs[1]].GetSwizzle().Components[0], 0);
	Blue->SetChannels({});
	EXPECT_FALSE(MIR::BuildGraph(Reordered, ReorderedRoots));
}

TEST(FMaterialExpressionTests, NewMathConstantFoldingIsFiniteDeterministicAndSourceLocated)
{
	using namespace Durin;
	InitializeDObjectSystem();
	TStrongObjectPtr<DMaterialExpressionVector3Constant> Base(
		NewObject<DMaterialExpressionVector3Constant>(nullptr, "FoldBase"));
	TStrongObjectPtr<DMaterialExpressionScalarConstant> Exponent(
		NewObject<DMaterialExpressionScalarConstant>(nullptr, "FoldExponent"));
	TStrongObjectPtr<DMaterialExpressionPow> Power(
		NewObject<DMaterialExpressionPow>(nullptr, "FoldPower"));
	Base->Id = FGuid::NewGuid(); Base->Value = {2, 3, 4};
	Exponent->Id = FGuid::NewGuid(); Exponent->Value = 2;
	Power->Id = FGuid::NewGuid();
	Power->Base = {Base.Get()}; Power->Exponent = {Exponent.Get()};
	const std::array<DMaterialExpression*, 3> Expressions{Base.Get(), Exponent.Get(), Power.Get()};
	const std::array Roots{FMaterialExpressionInput{Power.Get()}};
	const auto First = MIR::BuildGraph(Expressions, Roots);
	ASSERT_TRUE(First); ASSERT_EQ(First.Roots.size(), 1u);
	const auto& Folded = First.IR.Nodes[First.Roots[0]];
	EXPECT_TRUE(MIR::Matches(Folded.GetInstruction(), MIR::FInstruction{MIR::FConstant{}}));
	EXPECT_EQ(Folded.ResultType, EMaterialProgramValueType::Float3);
	EXPECT_EQ(Folded.GetLiteral(), (FMaterialProgramLiteral{4, 9, 16, 0}));
	const auto Repeated = MIR::BuildGraph(Expressions, Roots);
	ASSERT_TRUE(Repeated); EXPECT_EQ(Repeated.IR, First.IR);

	TStrongObjectPtr<DMaterialExpressionScalarConstant> Negative(
		NewObject<DMaterialExpressionScalarConstant>(nullptr, "Negative"));
	TStrongObjectPtr<DMaterialExpressionLog> Log(
		NewObject<DMaterialExpressionLog>(nullptr, "InvalidLog"));
	Negative->Id = FGuid::NewGuid(); Negative->Value = -1;
	Log->Id = FGuid::NewGuid(); Log->Input = {Negative.Get()};
	const std::array<DMaterialExpression*, 2> InvalidExpressions{Negative.Get(), Log.Get()};
	const std::array InvalidRoots{FMaterialExpressionInput{Log.Get()}};
	const auto Invalid = MIR::BuildGraph(InvalidExpressions, InvalidRoots);
	ASSERT_FALSE(Invalid); ASSERT_FALSE(Invalid.Diagnostics.empty());
	EXPECT_EQ(Invalid.Diagnostics.front().Message, "Expression constant folding encountered an invalid domain or non-finite result.");
	EXPECT_EQ(Invalid.Diagnostics.front().NodeId, Log->Id);
}

TEST(FMaterialExpressionTests, EveryMappedConcreteClassExposesApplicableInputs)
{
	using namespace Durin;
	InitializeDObjectSystem();
	FScopedOfflinePreparation Offline;
	TStrongObjectPtr<DMaterialFunction> Function(NewObject<DMaterialFunction>(nullptr, "CatalogFunction"));
	struct FEntry { DClass* Class; MIR::FInstruction Instruction; EMaterialProgramValueType Type; };
	const std::array Entries{
		FEntry{DMaterialExpressionScalarConstant::StaticClass(), MIR::FInstruction{MIR::FConstant{}}, EMaterialProgramValueType::Float},
		FEntry{DMaterialExpressionScalarParameter::StaticClass(), MIR::FInstruction{MIR::FParameter{MIR::EParameter::Parameter, {}}}, EMaterialProgramValueType::Float},
		FEntry{DMaterialExpressionVector2Constant::StaticClass(), MIR::FInstruction{MIR::FConstant{}}, EMaterialProgramValueType::Float2},

		FEntry{DMaterialExpressionVector3Constant::StaticClass(), MIR::FInstruction{MIR::FConstant{}}, EMaterialProgramValueType::Float3},

		FEntry{DMaterialExpressionVector4Constant::StaticClass(), MIR::FInstruction{MIR::FConstant{}}, EMaterialProgramValueType::Float4},
		FEntry{DMaterialExpressionVector4Parameter::StaticClass(), MIR::FInstruction{MIR::FParameter{MIR::EParameter::Parameter, {}}}, EMaterialProgramValueType::Float4},
		FEntry{DMaterialExpressionTextureParameter::StaticClass(), MIR::FInstruction{MIR::FParameter{MIR::EParameter::TextureParameter, {}}}, EMaterialProgramValueType::Texture2D},
		FEntry{DMaterialExpressionAdd::StaticClass(), MIR::FInstruction{MIR::FOperator{MIR::EOperator::Add}}, EMaterialProgramValueType::Float},
		FEntry{DMaterialExpressionSubtract::StaticClass(), MIR::FInstruction{MIR::FOperator{MIR::EOperator::Subtract}}, EMaterialProgramValueType::Float},
		FEntry{DMaterialExpressionMultiply::StaticClass(), MIR::FInstruction{MIR::FOperator{MIR::EOperator::Multiply}}, EMaterialProgramValueType::Float},
		FEntry{DMaterialExpressionDivide::StaticClass(), MIR::FInstruction{MIR::FOperator{MIR::EOperator::Divide}}, EMaterialProgramValueType::Float},
		FEntry{DMaterialExpressionMinimum::StaticClass(), MIR::FInstruction{MIR::FOperator{MIR::EOperator::Minimum}}, EMaterialProgramValueType::Float},
		FEntry{DMaterialExpressionMaximum::StaticClass(), MIR::FInstruction{MIR::FOperator{MIR::EOperator::Maximum}}, EMaterialProgramValueType::Float},
		FEntry{DMaterialExpressionNegate::StaticClass(), MIR::FInstruction{MIR::FOperator{MIR::EOperator::Negate}}, EMaterialProgramValueType::Float},
		FEntry{DMaterialExpressionOneMinus::StaticClass(), MIR::FInstruction{MIR::FOperator{MIR::EOperator::OneMinus}}, EMaterialProgramValueType::Float},
		FEntry{DMaterialExpressionAbsolute::StaticClass(), MIR::FInstruction{MIR::FOperator{MIR::EOperator::Absolute}}, EMaterialProgramValueType::Float},
		FEntry{DMaterialExpressionSaturate::StaticClass(), MIR::FInstruction{MIR::FOperator{MIR::EOperator::Saturate}}, EMaterialProgramValueType::Float},
		FEntry{DMaterialExpressionClamp::StaticClass(), MIR::FInstruction{MIR::FOperator{MIR::EOperator::Clamp}}, EMaterialProgramValueType::Float},
		FEntry{DMaterialExpressionLerp::StaticClass(), MIR::FInstruction{MIR::FOperator{MIR::EOperator::Lerp}}, EMaterialProgramValueType::Float},
		FEntry{DMaterialExpressionSine::StaticClass(), MIR::FInstruction{MIR::FOperator{MIR::EOperator::Sine}}, EMaterialProgramValueType::Float},
		FEntry{DMaterialExpressionCosine::StaticClass(), MIR::FInstruction{MIR::FOperator{MIR::EOperator::Cosine}}, EMaterialProgramValueType::Float},
		FEntry{DMaterialExpressionDot::StaticClass(), MIR::FInstruction{MIR::FOperator{MIR::EOperator::Dot}}, EMaterialProgramValueType::Float},
		FEntry{DMaterialExpressionCross::StaticClass(), MIR::FInstruction{MIR::FOperator{MIR::EOperator::Cross}}, EMaterialProgramValueType::Float3},
		FEntry{DMaterialExpressionLength::StaticClass(), MIR::FInstruction{MIR::FOperator{MIR::EOperator::Length}}, EMaterialProgramValueType::Float},
		FEntry{DMaterialExpressionDistance::StaticClass(), MIR::FInstruction{MIR::FOperator{MIR::EOperator::Distance}}, EMaterialProgramValueType::Float},
		FEntry{DMaterialExpressionPow::StaticClass(), MIR::FInstruction{MIR::FOperator{MIR::EOperator::Pow}}, EMaterialProgramValueType::Float},
		FEntry{DMaterialExpressionSqrt::StaticClass(), MIR::FInstruction{MIR::FOperator{MIR::EOperator::Sqrt}}, EMaterialProgramValueType::Float},
		FEntry{DMaterialExpressionExp::StaticClass(), MIR::FInstruction{MIR::FOperator{MIR::EOperator::Exp}}, EMaterialProgramValueType::Float},
		FEntry{DMaterialExpressionLog::StaticClass(), MIR::FInstruction{MIR::FOperator{MIR::EOperator::Log}}, EMaterialProgramValueType::Float},
		FEntry{DMaterialExpressionFloor::StaticClass(), MIR::FInstruction{MIR::FOperator{MIR::EOperator::Floor}}, EMaterialProgramValueType::Float},
		FEntry{DMaterialExpressionCeil::StaticClass(), MIR::FInstruction{MIR::FOperator{MIR::EOperator::Ceil}}, EMaterialProgramValueType::Float},
		FEntry{DMaterialExpressionRound::StaticClass(), MIR::FInstruction{MIR::FOperator{MIR::EOperator::Round}}, EMaterialProgramValueType::Float},
		FEntry{DMaterialExpressionFrac::StaticClass(), MIR::FInstruction{MIR::FOperator{MIR::EOperator::Frac}}, EMaterialProgramValueType::Float},
		FEntry{DMaterialExpressionFmod::StaticClass(), MIR::FInstruction{MIR::FOperator{MIR::EOperator::Fmod}}, EMaterialProgramValueType::Float},
		FEntry{DMaterialExpressionStep::StaticClass(), MIR::FInstruction{MIR::FOperator{MIR::EOperator::Step}}, EMaterialProgramValueType::Float},
		FEntry{DMaterialExpressionSmoothStep::StaticClass(), MIR::FInstruction{MIR::FOperator{MIR::EOperator::SmoothStep}}, EMaterialProgramValueType::Float},
		FEntry{DMaterialExpressionSign::StaticClass(), MIR::FInstruction{MIR::FOperator{MIR::EOperator::Sign}}, EMaterialProgramValueType::Float},
		FEntry{DMaterialExpressionReflect::StaticClass(), MIR::FInstruction{MIR::FOperator{MIR::EOperator::Reflect}}, EMaterialProgramValueType::Float2},
		FEntry{DMaterialExpressionNormalize::StaticClass(), MIR::FInstruction{MIR::FOperator{MIR::EOperator::Normalize}}, EMaterialProgramValueType::Float3},
		FEntry{DMaterialExpressionMakeVector2::StaticClass(), MIR::FInstruction{MIR::EComposite::MakeFloat2}, EMaterialProgramValueType::Float2},
		FEntry{DMaterialExpressionSplat2::StaticClass(), MIR::FInstruction{MIR::EComposite::Splat2}, EMaterialProgramValueType::Float2},
		FEntry{DMaterialExpressionMakeVector3::StaticClass(), MIR::FInstruction{MIR::EComposite::MakeFloat3}, EMaterialProgramValueType::Float3},
		FEntry{DMaterialExpressionSplat3::StaticClass(), MIR::FInstruction{MIR::EComposite::Splat3}, EMaterialProgramValueType::Float3},
		FEntry{DMaterialExpressionMakeVector4::StaticClass(), MIR::FInstruction{MIR::EComposite::MakeFloat4}, EMaterialProgramValueType::Float4},
		FEntry{DMaterialExpressionSplat4::StaticClass(), MIR::FInstruction{MIR::EComposite::Splat4}, EMaterialProgramValueType::Float4},
		FEntry{DMaterialExpressionBlendNormalsRNM::StaticClass(), MIR::FInstruction{MIR::FOperator{MIR::EOperator::BlendNormalsRNM}}, EMaterialProgramValueType::Float3},
		FEntry{DMaterialExpressionComponentMask::StaticClass(), MIR::FInstruction{MIR::FSwizzle{}}, EMaterialProgramValueType::Float},
		FEntry{DMaterialExpressionTextureSample2D::StaticClass(), MIR::FInstruction{MIR::FTextureRead{EMaterialTextureReadMode::Implicit, MIR::ETexture::TextureSample2D, false}}, EMaterialProgramValueType::Float4},
		FEntry{DMaterialExpressionTextureSampleParameter2D::StaticClass(), MIR::FInstruction{MIR::EAuthoring::TextureSampleParameter2D}, EMaterialProgramValueType::Float4},
		FEntry{DMaterialExpressionWorldPosition::StaticClass(), MIR::FInstruction{MIR::EExternal::WorldPosition}, EMaterialProgramValueType::Float3},
		FEntry{DMaterialExpressionTime::StaticClass(), MIR::FInstruction{MIR::EExternal::Time}, EMaterialProgramValueType::Float},
		FEntry{DMaterialExpressionCameraPosition::StaticClass(), MIR::FInstruction{MIR::EExternal::CameraPosition}, EMaterialProgramValueType::Float3},
		FEntry{DMaterialExpressionCameraVector::StaticClass(), MIR::FInstruction{MIR::EExternal::CameraVector}, EMaterialProgramValueType::Float3},
		FEntry{DMaterialExpressionProceduralSkyRadiance::StaticClass(), MIR::FInstruction{MIR::EExternal::ProceduralSkyRadiance}, EMaterialProgramValueType::Float3},
		FEntry{DMaterialExpressionObjectPosition::StaticClass(), MIR::FInstruction{MIR::EExternal::ObjectPosition}, EMaterialProgramValueType::Float3},
		FEntry{DMaterialExpressionVertexNormal::StaticClass(), MIR::FInstruction{MIR::EExternal::VertexNormal}, EMaterialProgramValueType::Float3},
		FEntry{DMaterialExpressionScreenPosition::StaticClass(), MIR::FInstruction{MIR::EExternal::ScreenPosition}, EMaterialProgramValueType::Float2},
		FEntry{DMaterialExpressionViewSize::StaticClass(), MIR::FInstruction{MIR::EExternal::ViewSize}, EMaterialProgramValueType::Float2},
		FEntry{DMaterialExpressionStaticBool::StaticClass(), MIR::FInstruction{MIR::EAuthoring::StaticBool}, EMaterialProgramValueType::StaticBool},
		FEntry{DMaterialExpressionStaticSwitch::StaticClass(), MIR::FInstruction{MIR::EAuthoring::StaticSwitch}, EMaterialProgramValueType::Float},
		FEntry{DMaterialExpressionQualitySwitch::StaticClass(), MIR::FInstruction{MIR::EAuthoring::QualitySwitch}, EMaterialProgramValueType::Float},
		FEntry{DMaterialExpressionFeatureLevelSwitch::StaticClass(), MIR::FInstruction{MIR::EAuthoring::FeatureLevelSwitch}, EMaterialProgramValueType::Float},
		FEntry{DMaterialExpressionTransformPosition::StaticClass(), MIR::FInstruction{MIR::FTransform{MIR::ETransform::TransformPosition, {}}}, EMaterialProgramValueType::Float3},
		FEntry{DMaterialExpressionTransformDirection::StaticClass(), MIR::FInstruction{MIR::FTransform{MIR::ETransform::TransformDirection, {}}}, EMaterialProgramValueType::Float3},
		FEntry{DMaterialExpressionTransformNormal::StaticClass(), MIR::FInstruction{MIR::FTransform{MIR::ETransform::TransformNormal, {}}}, EMaterialProgramValueType::Float3},
		FEntry{DMaterialExpressionTextureCoordinates::StaticClass(), MIR::FInstruction{MIR::EAuthoring::TextureCoordinates}, EMaterialProgramValueType::Float2},
		FEntry{DMaterialExpressionMakeMaterialAttributes::StaticClass(), MIR::FInstruction{MIR::FMakeMaterialAttributes{}}, EMaterialProgramValueType::MaterialAttributes},
		FEntry{DMaterialExpressionGetMaterialAttributes::StaticClass(), MIR::FInstruction{MIR::EAuthoring::GetMaterialAttributes}, EMaterialProgramValueType::MaterialAttributes},
		FEntry{DMaterialExpressionSetMaterialAttributes::StaticClass(), MIR::FInstruction{MIR::EAuthoring::SetMaterialAttributes}, EMaterialProgramValueType::MaterialAttributes},
		FEntry{DMaterialExpressionFunctionInput::StaticClass(), MIR::FInstruction{MIR::EAuthoring::FunctionInput}, EMaterialProgramValueType::MaterialAttributes},
		FEntry{DMaterialExpressionFunctionOutput::StaticClass(), MIR::FInstruction{MIR::EAuthoring::FunctionOutput}, EMaterialProgramValueType::MaterialAttributes},
		FEntry{DMaterialExpressionFunctionCall::StaticClass(), MIR::FInstruction{MIR::EAuthoring::FunctionCall}, EMaterialProgramValueType::MaterialAttributes}};
	uint32 Index = 0;

	for (const auto& Entry : Entries)
	{
		TStrongObjectPtr<DMaterialExpression> Expression(Cast<DMaterialExpression>(
			NewObject(Entry.Class, nullptr, FName("CatalogExpression" + std::to_string(++Index)))));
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
			Call->Function = Function.Get();
			Call->FunctionOutputs = {{Function->GetFunctionSignature().Outputs[0].Id, EMaterialProgramValueType::MaterialAttributes}};
		}
		EXPECT_EQ(Expression->GetClass()->FindPropertyByName("Opcode"), nullptr);
		EXPECT_EQ(Expression->GetClass()->FindPropertyByName("Parameter"), nullptr);
		if (auto* Surface = Cast<DMaterialExpressionSetMaterialAttributes>(Expression.Get()))
			Surface->Attributes.push_back({EMaterialProperty::MP_Roughness, {}});
		if (auto* Call = Cast<DMaterialExpressionFunctionCall>(Expression.Get()))
			Call->FunctionInputs.push_back({Function->GetFunctionSignature().Inputs[0].Id, EMaterialProgramValueType::MaterialAttributes, {}});
		uint32 Visited = 0;
		Durin::VisitMaterialExpressionInputs(*Expression, [&](uint32 Pin, FMaterialExpressionInput& Input) {
			auto* Source = NewObject<DMaterialExpressionScalarConstant>(nullptr, NAME_None); Source->Id = {11, 12, Index, Pin + 1}; Input = {Source}; ++Visited;
		});
		EXPECT_EQ(Visited, Expression->GetAuthoredInputCount());
		Durin::VisitMaterialExpressionInputs(*Expression, [&](uint32 Pin, FMaterialExpressionInput& Input) {
			EXPECT_EQ(Expression->GetInput(static_cast<int32>(Pin)), &Input);
			EXPECT_EQ(Input.GetExpressionId(), (FGuid{11, 12, Index, Pin + 1}));
		});
		EXPECT_EQ(Expression->GetClass(), Entry.Class);
	}
}

TEST(FMaterialExpressionTests, LocalAuthoringValidationPreservesMissingDependenciesAndRejectsInvalidLinks)
{
	using namespace Durin;
	InitializeDObjectSystem();
	FScopedOfflinePreparation Offline;
	TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>(nullptr, "LocalValidation"));
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	TStrongObjectPtr<DMaterialExpressionVector3Constant> Value(NewObject<DMaterialExpressionVector3Constant>(nullptr, "Value"));
	Value->Id = FGuid::NewGuid();
	TStrongObjectPtr<DMaterialExpressionFunctionCall> Call(NewObject<DMaterialExpressionFunctionCall>(nullptr, "MissingDependency"));
	Call->Id = FGuid::NewGuid();
	const auto InputId = FGuid::NewGuid(), OutputId = FGuid::NewGuid();
	Call->FunctionInputs = {{InputId, EMaterialProgramValueType::Float3, {Value.Get()}}};
	Call->FunctionOutputs = {{OutputId, EMaterialProgramValueType::Float3}};
	const std::array<DMaterialExpression*, 2> Expressions{Value.Get(), Call.Get()};
	FMaterialRootInputs Outputs;
	Outputs.Get(EMaterialProperty::MP_BaseColor) = {Call.Get(), 0, OutputId};
	ASSERT_TRUE(MIR::FGraphBuilder::ValidateSurface(Expressions, Outputs));
	ASSERT_TRUE(Material->SetMaterialExpressions(Expressions, Outputs));
	const auto Snapshot = SnapshotMaterialCompilerInput(*Material, {});
	EXPECT_FALSE(Snapshot);
	EXPECT_FALSE(Snapshot.Snapshot.has_value());
	const auto Children = Material->GetExpressionCollection().Expressions;
	const auto Revision = Material->GetMaterialProgramRevision();
	Call->FunctionInputs[0].Input = {Call.Get(), 0, OutputId};
	EXPECT_FALSE(MIR::FGraphBuilder::ValidateSurface(Expressions, Outputs));
	EXPECT_FALSE(Material->SetMaterialExpressions(Expressions, Outputs));
	EXPECT_EQ(Material->GetExpressionCollection().Expressions, Children);
	EXPECT_EQ(Material->GetMaterialProgramRevision(), Revision);
	Call->FunctionInputs[0].Input = {Value.Get()};
	Call->FunctionInputs[0].InputId = OutputId;
	EXPECT_FALSE(MIR::FGraphBuilder::ValidateSurface(Expressions, Outputs));
}

TEST(FMaterialExpressionTests, LocalFunctionValidationUsesDeclaredPortsWithoutAnInvocation)
{
	using namespace Durin;
	InitializeDObjectSystem();
	FScopedOfflinePreparation Offline;
	const auto InputId = FGuid::NewGuid(), OutputId = FGuid::NewGuid();
	FMaterialFunctionSignature Signature;
	Signature.Inputs = {{.Id = InputId, .Type = EMaterialProgramValueType::Float3, .Name = "Input", .bRequired = true}};
	Signature.Outputs = {{.Id = OutputId, .Type = EMaterialProgramValueType::Float3, .Name = "Output"}};
	TStrongObjectPtr<DMaterialExpressionFunctionInput> Input(NewObject<DMaterialExpressionFunctionInput>(nullptr, "Input"));
	Input->Id = FGuid::NewGuid(); Input->Port.Id = InputId;
	TStrongObjectPtr<DMaterialExpressionFunctionOutput> Output(NewObject<DMaterialExpressionFunctionOutput>(nullptr, "Output"));
	Output->Id = FGuid::NewGuid(); Output->Port.Id = OutputId; Output->Source = {Input.Get()};
	const std::array<DMaterialExpression*, 2> Expressions{Input.Get(), Output.Get()};
	ASSERT_TRUE(MIR::FGraphBuilder::ValidateFunction(Durin::Testing::WithFunctionPorts(Signature, Expressions)));
	TStrongObjectPtr<DMaterialFunction> Function(NewObject<DMaterialFunction>(nullptr, "LocalFunction"));
	ASSERT_TRUE(Function->SetFunctionExpressions(Durin::Testing::WithFunctionPorts(Signature, Expressions)));
	Input->Port.Id = {};
	EXPECT_FALSE(MIR::FGraphBuilder::ValidateFunction(Durin::Testing::WithFunctionPorts(Signature, Expressions)));
	Input->Port.Id = InputId;
	Signature.Outputs[0].Type = EMaterialProgramValueType::Float4;
	EXPECT_FALSE(MIR::FGraphBuilder::ValidateFunction(Durin::Testing::WithFunctionPorts(Signature, Expressions)));
	Signature.Outputs[0].Type = EMaterialProgramValueType::Float3;
	EXPECT_FALSE(MIR::FGraphBuilder::ValidateFunction(Durin::Testing::WithFunctionPorts(Signature, std::span(Expressions).first(1))));
}

TEST(FMaterialExpressionTests, ParameterAdmissionSharesDeclarationCountAndIdentityBounds)
{
	using namespace Durin;
	InitializeDObjectSystem();
	std::vector<TStrongObjectPtr<DMaterialExpressionScalarParameter>> Owners;
	std::vector<DMaterialExpression*> Expressions;
	for (uint32 Index = 0; Index <= MaterialMaxParameterDefinitionCount; ++Index)
	{
		auto* Parameter = NewObject<DMaterialExpressionScalarParameter>(nullptr, NAME_None);
		Parameter->Id = FGuid::NewGuid();
		Parameter->Metadata = {.Id = FGuid::NewGuid(), .Name = FName(std::format("Parameter{}", Index))};
		Owners.emplace_back(Parameter);
		Expressions.push_back(Parameter);
	}
	EXPECT_TRUE(MIR::FGraphBuilder::ValidateSurface(std::span(Expressions).first(MaterialMaxParameterDefinitionCount), {}));
	EXPECT_FALSE(MIR::FGraphBuilder::ValidateSurface(Expressions, {}));
	Expressions.pop_back();
	Owners.front()->Metadata.Id = Owners[1]->Id;
	EXPECT_FALSE(MIR::FGraphBuilder::ValidateSurface(Expressions, {}));
}

TEST(FMaterialExpressionTests, LocalCallsAdmitAllPortTypesAtTheAuthoredNodeBound)
{
	using namespace Durin;
	InitializeDObjectSystem();
	std::vector<TStrongObjectPtr<DMaterialExpressionFunctionCall>> Owners;
	std::vector<DMaterialExpression*> Expressions;
	for (uint32 Index = 0; Index < MaterialProgramMaxNodeCount; ++Index)
	{
		auto* Call = NewObject<DMaterialExpressionFunctionCall>(nullptr, NAME_None);
		Call->Id = FGuid::NewGuid();
		for (uint32 Port = 0; Port < MaterialFunctionMaxOutputs; ++Port)
			Call->FunctionOutputs.push_back({FGuid::NewGuid(), static_cast<EMaterialProgramValueType>(Port % 6)});
		Owners.emplace_back(Call);
		Expressions.push_back(Call);
	}
	const auto Validation = MIR::FGraphBuilder::ValidateSurface(Expressions, {});
	ASSERT_TRUE(Validation) << (Validation.Diagnostics.empty() ? "" : Validation.Diagnostics.front().Message);
}

TEST(FMaterialExpressionTests, AuthoringFingerprintTracksCallPortsAndExcludesParameterDefaults)
{
	using namespace Durin;
	InitializeDObjectSystem();
	FScopedOfflinePreparation Offline;
	TStrongObjectPtr<DMaterialExpressionVector4Parameter> Parameter(NewObject<DMaterialExpressionVector4Parameter>(nullptr, NAME_None));
	Parameter->Id = FGuid::NewGuid(); Parameter->Metadata = {.Id = FGuid::NewGuid(), .Name = "Color"};
	TStrongObjectPtr<DMaterialExpressionFunctionCall> Call(NewObject<DMaterialExpressionFunctionCall>(nullptr, NAME_None));
	Call->Id = FGuid::NewGuid();
	Call->FunctionInputs = {{FGuid::NewGuid(), EMaterialProgramValueType::Float4, {Parameter.Get(), 5}}};
	Call->FunctionOutputs = {{FGuid::NewGuid(), EMaterialProgramValueType::Float3}, {FGuid::NewGuid(), EMaterialProgramValueType::Float3}};
	const std::array<DMaterialExpression*, 2> Expressions{Parameter.Get(), Call.Get()};
	FMaterialRootInputs Outputs;
	Outputs.Get(EMaterialProperty::MP_BaseColor) = {Call.Get(), 0, Call->FunctionOutputs[0].OutputId};
	FXxHash128 Before, After;
	ASSERT_TRUE(MIR::FGraphBuilder::ValidateSurface(Expressions, Outputs, &Before));
	Parameter->DefaultValue = {.2, .4, .6, 0}; Parameter->Metadata.DisplayName = "Display color";
	ASSERT_TRUE(MIR::FGraphBuilder::ValidateSurface(Expressions, Outputs, &After));
	EXPECT_EQ(After, Before);
	Outputs.Get(EMaterialProperty::MP_BaseColor).Connection.OutputIndex = 1;
	ASSERT_TRUE(MIR::FGraphBuilder::ValidateSurface(Expressions, Outputs, &After));
	EXPECT_NE(After, Before);
	Outputs.Get(EMaterialProperty::MP_BaseColor).Connection.OutputIndex = 0;
	const auto InputId = Call->FunctionInputs[0].InputId;
	Call->FunctionInputs[0].InputId = FGuid::NewGuid();
	ASSERT_TRUE(MIR::FGraphBuilder::ValidateSurface(Expressions, Outputs, &After));
	EXPECT_NE(After, Before);
	Call->FunctionInputs[0].InputId = InputId;
	TStrongObjectPtr<DMaterialFunction> Callee(NewObject<DMaterialFunction>(nullptr, NAME_None));
	Call->Function = Callee.Get();
	ASSERT_TRUE(MIR::FGraphBuilder::ValidateSurface(Expressions, Outputs, &After));
	EXPECT_NE(After, Before);
	const auto Retained = After;
	Parameter->DefaultValue.x = std::numeric_limits<float>::infinity();
	EXPECT_FALSE(MIR::FGraphBuilder::ValidateSurface(Expressions, Outputs, &After));
	EXPECT_EQ(After, Retained);
}

TEST(FMaterialExpressionTests, AppendLowersInOrderAndInfersWidthWithoutCachedType)
{
	using namespace Durin;
	InitializeDObjectSystem();
	TStrongObjectPtr<DMaterialExpressionAppendVector> Append(NewObject<DMaterialExpressionAppendVector>(nullptr, NAME_None));
	auto* First = NewObject<DMaterialExpressionVector2Constant>(nullptr, NAME_None);
	auto* Second = NewObject<DMaterialExpressionVector2Constant>(nullptr, NAME_None);
	auto* Triple = NewObject<DMaterialExpressionVector3Constant>(nullptr, NAME_None);
	auto* Scalar = NewObject<DMaterialExpressionScalarConstant>(nullptr, NAME_None);
	First->Value = {1.f, 2.f}; Second->Value = {3.f, 4.f};
	const std::array<DMaterialExpression*, 5> Expressions{First, Second, Triple, Scalar, Append.Get()};
	for (auto* Expression : Expressions) Expression->Id = FGuid::NewGuid();
	Append->A = {First}; Append->B = {Second};
	const std::array Roots{FMaterialExpressionInput{Append.Get()}};
	MIR::FGraphBuilder Context(Expressions);
	const auto Built = Context.Finish(Roots);
	ASSERT_TRUE(Built);
	const auto& Result = Built.IR.Nodes[Built.Roots.front()];
	EXPECT_TRUE(MIR::Matches(Result.GetInstruction(), MIR::FInstruction{MIR::EComposite::MakeFloat4}));
	EXPECT_EQ(Result.ResultType, EMaterialProgramValueType::Float4);
	ASSERT_EQ(Result.Inputs.size(), 4u);
	for (uint8 Channel = 0; Channel < 4; ++Channel)
	{
		const auto& Selection = Built.IR.Nodes[Result.Inputs[Channel]];
		EXPECT_TRUE(MIR::Matches(Selection.GetInstruction(), MIR::FInstruction{MIR::FSwizzle{}}));
		EXPECT_EQ(Selection.GetSwizzle().Components[0], Channel % 2);
		const auto& Source = Built.IR.Nodes[Selection.Inputs.front()];
		EXPECT_FLOAT_EQ(Source.GetLiteral().X, Channel < 2 ? 1.f : 3.f);
	}
	Append->B = {Triple};
	MIR::FGraphBuilder Overflow(Expressions);
	EXPECT_FALSE(Overflow.Finish(Roots));
	Append->B = {Scalar};
	MIR::FGraphBuilder Narrower(Expressions);
	const auto Three = Narrower.Finish(Roots);
	ASSERT_TRUE(Three);
	EXPECT_EQ(Three.IR.Nodes[Three.Roots.front()].ResultType, EMaterialProgramValueType::Float3);
	Append->B = {};
	auto Two = MIR::BuildGraph(Expressions, Roots);
	ASSERT_TRUE(Two);
	EXPECT_EQ(Two.IR.Nodes[Two.Roots.front()].ResultType, EMaterialProgramValueType::Float2);
	Append->A = {Scalar};
	EXPECT_FALSE(MIR::BuildGraph(Expressions, Roots));
	Append->A = {};
	Append->B = {First};
	EXPECT_FALSE(MIR::BuildGraph(Expressions, Roots));
	Append->A = {First};
	Append->B = {Scalar};
	auto* Nested = NewObject<DMaterialExpressionAppendVector>(nullptr, NAME_None);
	Nested->A = {Append.Get()};
	Nested->B = {Scalar};
	EXPECT_EQ(Nested->GetOutputValueType(0), EMaterialProgramValueType::Float4);
	Append->A = {Nested};
	EXPECT_EQ(Nested->GetOutputValueType(0), EMaterialProgramValueType::Float2);
}

TEST(FMaterialExpressionTests, GraphLoadValidationOwnsCompleteFunctionDiagnostics)
{
	using namespace Durin;
	InitializeDObjectSystem();
	FScopedOfflinePreparation Offline;
	TStrongObjectPtr<DMaterialFunction> Function(NewObject<DMaterialFunction>(nullptr, "InvalidFunctionGraph"));
	DMaterialExpressionFunctionOutput* Output = nullptr;
	for (const auto& Expression : Function->GetExpressionCollection().Expressions)
		if (auto* Candidate = Cast<DMaterialExpressionFunctionOutput>(Expression.Get())) { Output = Candidate; break; }
	ASSERT_NE(Output, nullptr);
	const auto Before = Output->Source;
	Output->Source = {Output};
	const auto Result = Function->ValidateLoadedObjectGraph({});
	ASSERT_FALSE(Result);
	EXPECT_EQ(Result.error().ObjectPath, Function->GetObjectPath());
	const auto Cause = std::dynamic_pointer_cast<const FMaterialObjectValidationCause>(Result.error().Cause);
	ASSERT_TRUE(Cause);
	ASSERT_FALSE(Cause->Diagnostics.empty());
	EXPECT_EQ(Cause->Format(), FormatMaterialProgramDiagnostics(Cause->Diagnostics));
	const auto Diagnostics = Cause->Diagnostics;
	Output->Source = Before;
	ASSERT_TRUE(Function->ValidateLoadedObjectGraph({}));
	EXPECT_EQ(Cause->Diagnostics, Diagnostics);
}

TEST(FMaterialExpressionTests, SwitchesForwardTheSelectedBranchTypeAndReflectRequiresMatchingVectors)
{
	using namespace Durin;
	using Type = EMaterialProgramValueType;
	InitializeDObjectSystem();
	auto* Pair = NewObject<DMaterialExpressionVector2Constant>(nullptr, NAME_None);
	auto* Triple = NewObject<DMaterialExpressionVector3Constant>(nullptr, NAME_None);
	auto* Bool = NewObject<DMaterialExpressionStaticBool>(nullptr, NAME_None);
	auto* Switch = NewObject<DMaterialExpressionStaticSwitch>(nullptr, NAME_None);
	auto* Quality = NewObject<DMaterialExpressionQualitySwitch>(nullptr, NAME_None);
	auto* Feature = NewObject<DMaterialExpressionFeatureLevelSwitch>(nullptr, NAME_None);
	auto* Reflect = NewObject<DMaterialExpressionReflect>(nullptr, NAME_None);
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
		const auto Result = MIR::BuildGraph(Nodes, std::array{FMaterialExpressionInput{Node}}, Env);
		ASSERT_TRUE(Result) << Result.Diagnostics.front().Message;
		EXPECT_EQ(Result.IR.Nodes.at(Result.Roots.front()).ResultType, Expected);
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
	EXPECT_FALSE(MIR::BuildGraph(Nodes, std::array{FMaterialExpressionInput{Reflect}}));
	Reflect->Normal = {Triple};
	Check(Reflect, {}, Type::Float3);
}

TEST(FMaterialExpressionTests, TernaryWidthsFollowActiveOperandsAndDefaults)
{
	using namespace Durin;
	using Type = EMaterialProgramValueType;
	InitializeDObjectSystem();
	auto* Scalar = NewObject<DMaterialExpressionScalarConstant>(nullptr, NAME_None);
	auto* Pair = NewObject<DMaterialExpressionVector2Constant>(nullptr, NAME_None);
	auto* Triple = NewObject<DMaterialExpressionVector3Constant>(nullptr, NAME_None);
	Scalar->Value = .5f;
	Pair->Value = {.25f, .75f};
	Triple->Value = {1, 2, 3};
	auto* Clamp = NewObject<DMaterialExpressionClamp>(nullptr, NAME_None);
	auto* Smooth = NewObject<DMaterialExpressionSmoothStep>(nullptr, NAME_None);
	auto* Lerp = NewObject<DMaterialExpressionLerp>(nullptr, NAME_None);
	for (auto* Node : std::array<DMaterialExpression*, 6>{Scalar, Pair, Triple, Clamp, Smooth, Lerp}) Node->Id = FGuid::NewGuid();

	const auto Check = [&](DMaterialExpression* Node, Type Expected) {
		EXPECT_EQ(Node->GetOutputValueType(0), Expected);
		const auto Built = MIR::BuildGraph(std::array<DMaterialExpression*, 4>{Scalar, Pair, Triple, Node},
			std::array{FMaterialExpressionInput{Node}});
		EXPECT_TRUE(Built);
		if (Built) EXPECT_EQ(Built.IR.Nodes[Built.Roots.front()].ResultType, Expected);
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
	const auto& Value = Folded.IR.Nodes[Folded.Roots.front()];
	ASSERT_TRUE(MIR::Matches(Value.GetInstruction(), MIR::FConstant{}));
	EXPECT_FLOAT_EQ(Value.GetLiteral().X, .15625f);
	EXPECT_FLOAT_EQ(Value.GetLiteral().Y, .84375f);
	Smooth->Max = {Triple};
	Check(Smooth, Type::Float3);
	Smooth->Value = Smooth->Max = {};
	Check(Smooth, Type::Float);
	Lerp->A = {Triple};
	const auto ScalarAlpha = Check(Lerp, Type::Float3);
	ASSERT_TRUE(ScalarAlpha);
	const auto& Weight = ScalarAlpha.IR.Nodes[ScalarAlpha.IR.Nodes[ScalarAlpha.Roots.front()].Inputs[2]];
	ASSERT_TRUE(MIR::Matches(Weight.GetInstruction(), MIR::EComposite::Splat3));
	EXPECT_FLOAT_EQ(ScalarAlpha.IR.Nodes[Weight.Inputs.front()].GetLiteral().X, .5f);
	Lerp->Alpha = {Pair};
	const auto Mixed = Check(Lerp, Type::Float3);
	ASSERT_TRUE(Mixed);
	const auto& Padded = Mixed.IR.Nodes[Mixed.IR.Nodes[Mixed.Roots.front()].Inputs[2]];
	ASSERT_TRUE(MIR::Matches(Padded.GetInstruction(), MIR::EComposite::MakeFloat3));
	EXPECT_FLOAT_EQ(Mixed.IR.Nodes[Padded.Inputs[2]].GetLiteral().X, 0.f);
}

TEST(FMaterialExpressionTests, ClampModesEmitTheirActiveBoundsAndRequireAValue)
{
	using namespace Durin;
	InitializeDObjectSystem();
	TStrongObjectPtr<DMaterialExpressionClamp> Clamp(NewObject<DMaterialExpressionClamp>(nullptr, NAME_None));
	TStrongObjectPtr<DMaterialExpressionScalarConstant> Value(NewObject<DMaterialExpressionScalarConstant>(nullptr, NAME_None));
	Value->Id = FGuid::NewGuid();
	Clamp->Id = FGuid::NewGuid();
	const std::array<DMaterialExpression*, 2> Nodes{Value.Get(), Clamp.Get()};
	const auto Build = [&] { return MIR::BuildGraph(Nodes, std::array{FMaterialExpressionInput{Clamp.Get()}}); };
	EXPECT_FALSE(Build());
	Clamp->Input = {Value.Get()};
	Clamp->MinDefault = .2f;
	Clamp->MaxDefault = .8f;
	for (const auto [Mode, Opcode] : {std::pair{EMaterialClampMode::Clamp, MIR::FInstruction{MIR::FOperator{MIR::EOperator::Clamp}}},
		std::pair{EMaterialClampMode::ClampMin, MIR::FInstruction{MIR::FOperator{MIR::EOperator::Maximum}}},
		std::pair{EMaterialClampMode::ClampMax, MIR::FInstruction{MIR::FOperator{MIR::EOperator::Minimum}}}})
	{
		Clamp->ClampMode = Mode;
		EXPECT_EQ(Clamp->GetInputInfo(1).bActive, Mode != EMaterialClampMode::ClampMax);
		EXPECT_EQ(Clamp->GetInputInfo(2).bActive, Mode != EMaterialClampMode::ClampMin);
		const auto Result = Build();
		ASSERT_TRUE(Result);
		const auto& Op = Result.IR.Nodes[Result.Roots[0]];
		EXPECT_TRUE(MIR::Matches(Op.GetInstruction(), Opcode));
		ASSERT_EQ(Op.Inputs.size(), Mode == EMaterialClampMode::Clamp ? 3u : 2u);
		EXPECT_EQ(Result.IR.Nodes[Op.Inputs[1]].GetLiteral().X, Mode == EMaterialClampMode::ClampMax ? .8f : .2f);
		if (Mode == EMaterialClampMode::Clamp) EXPECT_EQ(Result.IR.Nodes[Op.Inputs[2]].GetLiteral().X, .8f);
	}
}

TEST(FMaterialExpressionTests, LerpInfersNormalSpaceOnlyForTheConnectedLiteralUse)
{
	using namespace Durin;
	InitializeDObjectSystem();
	auto* Literal = NewObject<DMaterialExpressionVector3Constant>(nullptr, NAME_None);
	auto* World = NewObject<DMaterialExpressionVertexNormal>(nullptr, NAME_None);
	auto* Lerp = NewObject<DMaterialExpressionLerp>(nullptr, NAME_None);
	const std::array<DMaterialExpression*, 3> Expressions{Literal, World, Lerp};
	for (auto* Node : Expressions) Node->Id = FGuid::NewGuid();
	Literal->Value = {0, 0, 1};

	Lerp->A = {World};
	Lerp->B = {Literal};
	const std::array Roots{FMaterialExpressionInput{Lerp}, FMaterialExpressionInput{Literal}};
	const auto Result = MIR::BuildGraph(Expressions, Roots);
	ASSERT_TRUE(Result);
	EXPECT_EQ(Result.IR.Nodes[Result.Roots[0]].CoordinateSpace, EMaterialCoordinateSpace::World);
	EXPECT_EQ(Result.IR.Nodes[Result.Roots[1]].SpatialKind, EMaterialSpatialKind::None);
	Literal->bTangentSpaceNormal = true;
	EXPECT_FALSE(MIR::BuildGraph(Expressions, Roots));
}

TEST(FMaterialExpressionTests, VectorParameterPinsSelectChannelsFromOneFullWidthParameter)
{
	using namespace Durin;
	using Type = EMaterialProgramValueType;
	InitializeDObjectSystem();
	auto* Vector = NewObject<DMaterialExpressionVector4Parameter>(nullptr, NAME_None);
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
	const auto Built = MIR::BuildGraph(std::array<DMaterialExpression*, 1>{Vector}, Roots);
	ASSERT_TRUE(Built);
	const auto Full = Built.Roots.back();
	EXPECT_TRUE(MIR::Matches(Built.IR.Nodes[Full].GetInstruction(), (MIR::FInstruction{MIR::FParameter{MIR::EParameter::Parameter, {}}})));
	EXPECT_EQ(Built.IR.Nodes[Full].ResultType, Type::Float4);
	for (uint8 Pin = 0; Pin < 5; ++Pin)
	{
		const auto& Node = Built.IR.Nodes[Built.Roots[Pin]];
		EXPECT_EQ(Node.Inputs, std::vector<uint32>{Full});
		EXPECT_EQ(Node.ResultType, Pin == 0 ? Type::Float3 : Type::Float);
		const MIR::FSwizzle Expected = Pin == 0 ? MIR::FSwizzle{3, {0, 1, 2}}
			: MIR::FSwizzle{1, {static_cast<uint8>(Pin - 1)}};
		EXPECT_EQ(Node.GetSwizzle(), Expected);
	}
}

TEST(FMaterialExpressionTests, ComponentMasksBuildTheSelectedChannelsInRGBAOrder)
{
	using namespace Durin;
	InitializeDObjectSystem();
	auto* Source = NewObject<DMaterialExpressionVector4Constant>(nullptr, NAME_None);
	auto* Mask = NewObject<DMaterialExpressionComponentMask>(nullptr, NAME_None);
	Source->Id = FGuid::NewGuid();
	Source->Value = {2, 3, 5, 7};
	Mask->Id = FGuid::NewGuid();
	const auto Build = [&](DMaterialExpression* Node) {
		return MIR::BuildGraph(std::array<DMaterialExpression*, 2>{Source, Node}, std::array{FMaterialExpressionInput{Node}});
	};
	EXPECT_FALSE(Build(Mask));
	Mask->Input = {Source};
	for (uint8 Bits = 0; Bits < 16; ++Bits)
	{
		SCOPED_TRACE(Bits);
		std::array<bool, 4> Channels{};
		MIR::FSwizzle Expected{};
		for (uint8 Lane = 0; Lane < Channels.size(); ++Lane)
			if ((Channels[Lane] = (Bits & (1u << Lane)) != 0)) Expected.Components[Expected.Length++] = Lane;
		Mask->SetChannels(Channels);
		const auto Result = Build(Mask);
		if (!Bits) { EXPECT_FALSE(Result); continue; }
		ASSERT_TRUE(Result);
		EXPECT_EQ(Result.IR.Nodes[Result.Roots[0]].GetSwizzle(), Expected);
	}
}

TEST(FMaterialExpressionTests, GeometryInputsUseTheOperandWidthsAndRequireConnections)
{
	using namespace Durin;

	using Type = EMaterialProgramValueType;
	InitializeDObjectSystem();
	auto* Scalar = NewObject<DMaterialExpressionScalarConstant>(nullptr, NAME_None);
	auto* Pair = NewObject<DMaterialExpressionVector2Constant>(nullptr, NAME_None);
	auto* Triple = NewObject<DMaterialExpressionVector3Constant>(nullptr, NAME_None);
	auto* Dot = NewObject<DMaterialExpressionDot>(nullptr, NAME_None);
	auto* Cross = NewObject<DMaterialExpressionCross>(nullptr, NAME_None);
	auto* Length = NewObject<DMaterialExpressionLength>(nullptr, NAME_None);
	auto* Distance = NewObject<DMaterialExpressionDistance>(nullptr, NAME_None);
	Scalar->Value = -3.f;
	Pair->Value = {2.f, 4.f};
	Triple->Value = {1.f, 2.f, 3.f};
	for (auto* Node : std::array<DMaterialExpression*, 7>{Scalar, Pair, Triple, Dot, Cross, Length, Distance})
		Node->Id = FGuid::NewGuid();
	const auto Build = [&](DMaterialExpression* Node) {
		return MIR::BuildGraph(std::array<DMaterialExpression*, 4>{Scalar, Pair, Triple, Node},
			std::array{FMaterialExpressionInput{Node}});
	};
	for (auto* Node : std::array<DMaterialExpression*, 4>{Dot, Cross, Length, Distance})
		EXPECT_FALSE(Build(Node));
	Length->Input = {Scalar};
	Dot->A = Dot->B = Distance->A = Distance->B = {Scalar};
	const auto CheckScalar = [&](DMaterialExpression* Node, float Expected) {
		const auto Result = Build(Node);
		ASSERT_TRUE(Result);
		const auto& Root = Result.IR.Nodes[Result.Roots.front()];
		ASSERT_TRUE(MIR::Matches(Root.GetInstruction(), MIR::FInstruction{MIR::FConstant{}}));
		EXPECT_FLOAT_EQ(Root.GetLiteral().X, Expected);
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
		const auto& Root = Result.IR.Nodes[Result.Roots.front()];
		const auto& Padded = Result.IR.Nodes[Root.Inputs.at(Slot)];
		ASSERT_TRUE(MIR::Matches(Padded.GetInstruction(), MIR::FInstruction{MIR::EComposite::MakeFloat3}));
		ASSERT_EQ(Padded.Inputs.size(), 3u);
		for (uint8 Lane = 0; Lane < 2; ++Lane)
			EXPECT_EQ(Result.IR.Nodes[Padded.Inputs[Lane]].GetSwizzle().Components[0], Lane);
		const auto& Zero = Result.IR.Nodes[Padded.Inputs[2]];
		ASSERT_TRUE(MIR::Matches(Zero.GetInstruction(), MIR::FInstruction{MIR::FConstant{}}));
		EXPECT_FLOAT_EQ(Zero.GetLiteral().X, 0.f);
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
	const auto& Swizzle = Truncated.IR.Nodes[Truncated.IR.Nodes[Truncated.Roots.front()].Inputs.at(1)];
	ASSERT_TRUE(MIR::Matches(Swizzle.GetInstruction(), MIR::FInstruction{MIR::FSwizzle{}}));
	EXPECT_EQ(Swizzle.ResultType, Type::Float2);
}

TEST(FMaterialExpressionTests, TrigonometricPeriodsScaleTheAngleAndScalarNormalizeReturnsOne)
{
	using namespace Durin;
	InitializeDObjectSystem();
	auto* Source = NewObject<DMaterialExpressionScalarConstant>(nullptr, NAME_None);
	Source->Id = FGuid::NewGuid();
	Source->Value = -.25f;
	const auto Build = [&](DMaterialExpression* Node) {
		return MIR::BuildGraph(std::array<DMaterialExpression*, 2>{Source, Node}, std::array{FMaterialExpressionInput{Node}});
	};
	const auto Check = [&]<class T>(MIR::FInstruction Opcode) {
		auto* Trig = NewObject<T>(nullptr, NAME_None);
		Trig->Id = FGuid::NewGuid();
		EXPECT_EQ(Trig->Period, 1.f);
		EXPECT_FALSE(Build(Trig));
		Trig->Input = {Source};
		for (float Period : {1.f, 4.f, 0.f, -1.f})
		{
			Trig->Period = Period;
			const auto Result = Build(Trig);
			ASSERT_TRUE(Result);
			const auto& Op = Result.IR.Nodes[Result.Roots.front()];
			ASSERT_TRUE(MIR::Matches(Op.GetInstruction(), Opcode));
			const auto& Angle = Result.IR.Nodes[Op.Inputs.front()];
			if (Period > 0.f)
			{
				ASSERT_TRUE(MIR::Matches(Angle.GetInstruction(), MIR::FInstruction{MIR::FOperator{MIR::EOperator::Multiply}}));
				EXPECT_FLOAT_EQ(Result.IR.Nodes[Angle.Inputs[0]].GetLiteral().X, Source->Value);
				EXPECT_FLOAT_EQ(Result.IR.Nodes[Angle.Inputs[1]].GetLiteral().X, 6.28318530718f / Period);
			}
			else EXPECT_FLOAT_EQ(Angle.GetLiteral().X, Source->Value);
		}
	};
	Check.operator()<DMaterialExpressionSine>(MIR::FInstruction{MIR::FOperator{MIR::EOperator::Sine}});
	Check.operator()<DMaterialExpressionCosine>(MIR::FInstruction{MIR::FOperator{MIR::EOperator::Cosine}});
	auto* Normalize = NewObject<DMaterialExpressionNormalize>(nullptr, NAME_None);
	Normalize->Id = FGuid::NewGuid();
	EXPECT_FALSE(Build(Normalize));
	Normalize->VectorInput = {Source};
	for (float Value : {-1.f, 0.f, 1.f})
	{
		Source->Value = Value;
		const auto Result = Build(Normalize);
		ASSERT_TRUE(Result);
		const auto& Op = Result.IR.Nodes[Result.Roots.front()];
		ASSERT_TRUE(MIR::Matches(Op.GetInstruction(), MIR::FInstruction{MIR::FConstant{}}));
		EXPECT_EQ(Op.GetLiteral().X, 1.f);
	}
}

TEST(FMaterialExpressionTests, UnaryArithmeticStoresConnectionsAndOneMinusDefaultsToZero)
{
	using namespace Durin;
	InitializeDObjectSystem();
	auto* Source = NewObject<DMaterialExpressionScalarConstant>(nullptr, NAME_None);
	Source->Id = FGuid::NewGuid();
	Source->Value = 2.f;
	auto* Vector = NewObject<DMaterialExpressionVector3Constant>(nullptr, NAME_None);
	Vector->Id = FGuid::NewGuid();
	Vector->Value = {1, 2, 3};
	for (auto* Class : {DMaterialExpressionAbsolute::StaticClass(), DMaterialExpressionSqrt::StaticClass(),
		DMaterialExpressionExp::StaticClass(), DMaterialExpressionLog::StaticClass(), DMaterialExpressionFloor::StaticClass(),
		DMaterialExpressionCeil::StaticClass(), DMaterialExpressionRound::StaticClass(), DMaterialExpressionFrac::StaticClass(),
		DMaterialExpressionSign::StaticClass(), DMaterialExpressionOneMinus::StaticClass(), DMaterialExpressionNormalize::StaticClass(),
		DMaterialExpressionSaturate::StaticClass(), DMaterialExpressionSine::StaticClass(), DMaterialExpressionCosine::StaticClass()})
	{
		SCOPED_TRACE(Class->GetQualifiedName().ToString());
		auto* Node = NewObject<DMaterialExpression>(Class, nullptr, NAME_None);
		Node->Id = FGuid::NewGuid();
		const auto Build = [&] { return MIR::BuildGraph(std::array<DMaterialExpression*, 3>{Source, Vector, Node},
			std::array{FMaterialExpressionInput{Node}}); };
		ASSERT_EQ(Node->GetAuthoredInputCount(), 1u);
		ASSERT_TRUE(Node->GetInput(0));
		EXPECT_FALSE(Node->GetNumericInputDefault(0));
		if (Class == DMaterialExpressionOneMinus::StaticClass())
		{
			EXPECT_FALSE(Node->IsInputConnectionRequired(0));
			const auto Result = Build();
			ASSERT_TRUE(Result);
			const auto& Op = Result.IR.Nodes[Result.Roots.front()];
			ASSERT_TRUE(MIR::Matches(Op.GetInstruction(), MIR::FInstruction{MIR::FOperator{MIR::EOperator::OneMinus}}));
			EXPECT_EQ(Result.IR.Nodes[Op.Inputs.front()].GetLiteral().X, 0.f);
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
		EXPECT_EQ(Wide.IR.Nodes[Wide.Roots.front()].ResultType, EMaterialProgramValueType::Float3);
		*Node->GetInput(0) = {Source};
		const auto Narrow = Build();
		ASSERT_TRUE(Narrow);
		EXPECT_EQ(Node->GetOutputValueType(0), EMaterialProgramValueType::Float);
		EXPECT_EQ(Narrow.IR.Nodes[Narrow.Roots.front()].ResultType, EMaterialProgramValueType::Float);
		if (Class == DMaterialExpressionRound::StaticClass())
		{
			Source->Value = -1.5f;
			const auto Rounded = Build();
			ASSERT_TRUE(Rounded);
			EXPECT_EQ(Rounded.IR.Nodes[Rounded.Roots.front()].GetLiteral().X, -1.f);
			Source->Value = 2.f;
		}
	}
}

TEST(FMaterialExpressionTests, PowerFmodAndStepUseTheirDeclaredPinsAndDefaults)
{
	using namespace Durin;
	InitializeDObjectSystem();
	auto* Base = NewObject<DMaterialExpressionScalarConstant>(nullptr, NAME_None);
	auto* Divisor = NewObject<DMaterialExpressionScalarConstant>(nullptr, NAME_None);
	auto* Power = NewObject<DMaterialExpressionPow>(nullptr, NAME_None);
	auto* Remainder = NewObject<DMaterialExpressionFmod>(nullptr, NAME_None);
	auto* Step = NewObject<DMaterialExpressionStep>(nullptr, NAME_None);
	const auto Build = [&](DMaterialExpression* Node) {
		return MIR::BuildGraph(std::array<DMaterialExpression*, 3>{Base, Divisor, Node},
			std::array{FMaterialExpressionInput{Node}});
	};
	for (auto* Node : std::array<DMaterialExpression*, 5>{Base, Divisor, Power, Remainder, Step}) Node->Id = FGuid::NewGuid();
	EXPECT_FALSE(Build(Power));
	Power->Base = {Base};
	const auto ExpectLiteral = [&](DMaterialExpression* Node, float Expected) {
		const auto Graph = Build(Node);
		ASSERT_TRUE(Graph);
		const auto& Root = Graph.IR.Nodes[Graph.Roots.front()];
		ASSERT_TRUE(MIR::Matches(Root.GetInstruction(), MIR::FInstruction{MIR::FConstant{}}));
		EXPECT_FLOAT_EQ(Root.GetLiteral().X, Expected);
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
	auto* Pair = NewObject<DMaterialExpressionVector2Constant>(nullptr, NAME_None);
	auto* Triple = NewObject<DMaterialExpressionVector3Constant>(nullptr, NAME_None);
	Pair->Id = FGuid::NewGuid();
	Triple->Id = FGuid::NewGuid();
	Pair->Value = {4, 6};
	Triple->Value = {2, 3, 1};
	for (auto* Node : std::array<DMaterialExpression*, 3>{Power, Remainder, Step})
	{
		SCOPED_TRACE(Node->GetClass()->GetName());
		*Node->GetInput(0) = {Pair};
		*Node->GetInput(1) = {Triple};
		const auto Wide = MIR::BuildGraph(std::array<DMaterialExpression*, 3>{Pair, Triple, Node},
			std::array{FMaterialExpressionInput{Node}});
		ASSERT_TRUE(Wide);
		EXPECT_EQ(Node->GetOutputValueType(0), EMaterialProgramValueType::Float3);
		const auto& Op = Wide.IR.Nodes[Wide.Roots.front()];
		EXPECT_EQ(Op.ResultType, EMaterialProgramValueType::Float3);
		ASSERT_EQ(Op.Inputs.size(), 2u);
		EXPECT_TRUE(MIR::Matches(Wide.IR.Nodes[Op.Inputs[0]].GetInstruction(), MIR::EComposite::MakeFloat3));
		EXPECT_FLOAT_EQ(Wide.IR.Nodes[Op.Inputs[1]].GetLiteral().X, 2.f);
	}
}

TEST(FMaterialExpressionTests, GroupedConstantsPreserveConnectionPrecedenceAndRetainedState)
{
	using namespace Durin;
	InitializeDObjectSystem();
	TStrongObjectPtr<DMaterialExpressionScalarConstant> Source(NewObject<DMaterialExpressionScalarConstant>(nullptr, NAME_None));
	TStrongObjectPtr<DMaterialExpressionNegate> Negate(NewObject<DMaterialExpressionNegate>(nullptr, NAME_None));
	Source->Id = FGuid::NewGuid(); Source->Value = 7.f;
	Negate->Id = FGuid::NewGuid(); Negate->Input.SetConstant({3.f});
	Negate->Input.Connection = {Source.Get()};
	const std::array<DMaterialExpression*, 2> Nodes{Source.Get(), Negate.Get()};
	const auto Build = [&] { return MIR::BuildGraph(Nodes, std::array{FMaterialExpressionInput{Negate.Get()}}); };
	for (bool Enabled : {false, true})
	{
		Negate->Input.UseConstant = Enabled;
		const auto Result = Build();
		ASSERT_TRUE(Result);
		const auto& Op = Result.IR.Nodes[Result.Roots[0]];
		ASSERT_TRUE(MIR::Matches(Op.GetInstruction(), MIR::FInstruction{MIR::FOperator{MIR::EOperator::Negate}}));
		EXPECT_FLOAT_EQ(Result.IR.Nodes[Op.Inputs[0]].GetLiteral().X, 7.f);
	}
	Negate->Input.Connection = {};
	for (bool Enabled : {false, true})
	{
		Negate->Input.UseConstant = Enabled;
		const auto Result = Build();
		ASSERT_TRUE(Result);
		const auto& Op = Result.IR.Nodes[Result.Roots[0]];
		ASSERT_TRUE(MIR::Matches(Op.GetInstruction(), MIR::FInstruction{MIR::FOperator{MIR::EOperator::Negate}}));
		EXPECT_FLOAT_EQ(Result.IR.Nodes[Op.Inputs[0]].GetLiteral().X, Enabled ? 3.f : 0.f);
		EXPECT_EQ(Negate->Input.Constant, (std::vector<float>{3.f}));
	}
	Negate->Input.Connection = {NewObject<DMaterialExpressionScalarConstant>(nullptr, NAME_None)};
	EXPECT_FALSE(Build());
	Negate->Input.Connection = {Source.Get()}; Negate->Input.UseConstant = false;
	Negate->Input.Constant = {std::numeric_limits<float>::infinity()};
	EXPECT_FALSE(Build());
	Negate->Input.Constant.clear();
	EXPECT_FALSE(Build());
}

TEST(FMaterialExpressionTests, ClassDescriptionsPreserveAuthoredShapesWithoutOwningExpressions)
{
	using namespace Durin;
	InitializeDObjectSystem();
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
		TStrongObjectPtr<DMaterialExpression> Expression(NewObject<DMaterialExpression>(Description.ExpressionClass, nullptr, NAME_None));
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


TEST(FMaterialExpressionTests, ContextExpressionPinsMatchEmittedTypesSpacesAndStages)
{
	using namespace Durin;

	using Type = EMaterialProgramValueType;
	using Stage = EMaterialEvaluationStage;
	using Kind = EMaterialSpatialKind;
	using Space = EMaterialCoordinateSpace;
	InitializeDObjectSystem();
	struct FCase
	{
		DClass* Class;
		MIR::FInstruction Instruction;
		FMaterialValueSemantics Semantics;
	};
	const FCase Cases[]{
		{DMaterialExpressionTextureCoordinates::StaticClass(), MIR::FInstruction{MIR::EExternal::UVChannel}, {Type::Float2}},
		{DMaterialExpressionWorldPosition::StaticClass(), MIR::FInstruction{MIR::EExternal::WorldPosition}, {Type::Float3, Stage::Both, Kind::Position, Space::World}},
		{DMaterialExpressionObjectPosition::StaticClass(), MIR::FInstruction{MIR::EExternal::ObjectPosition}, {Type::Float3, Stage::Both, Kind::Position, Space::World}},
		{DMaterialExpressionCameraPosition::StaticClass(), MIR::FInstruction{MIR::EExternal::CameraPosition}, {Type::Float3, Stage::Both, Kind::Position, Space::World}},
		{DMaterialExpressionCameraVector::StaticClass(), MIR::FInstruction{MIR::EExternal::CameraVector}, {Type::Float3, Stage::Pixel, Kind::Direction, Space::World}},
		{DMaterialExpressionVertexNormal::StaticClass(), MIR::FInstruction{MIR::EExternal::VertexNormal}, {Type::Float3, Stage::Vertex, Kind::Normal, Space::World}},
		{DMaterialExpressionScreenPosition::StaticClass(), MIR::FInstruction{MIR::EExternal::ScreenPosition}, {Type::Float2, Stage::Pixel, Kind::ScreenCoordinate, Space::Screen}},
		{DMaterialExpressionViewSize::StaticClass(), MIR::FInstruction{MIR::EExternal::ViewSize}, {Type::Float2}},
		{DMaterialExpressionTime::StaticClass(), MIR::FInstruction{MIR::EExternal::Time}, {Type::Float}},
		{DMaterialExpressionProceduralSkyRadiance::StaticClass(), MIR::FInstruction{MIR::EExternal::ProceduralSkyRadiance}, {Type::Float3, Stage::Pixel}},
	};
	for (const auto& Case : Cases)
	{
		SCOPED_TRACE(Case.Class->GetName());
		TStrongObjectPtr<DMaterialExpression> Expression(NewObject<DMaterialExpression>(Case.Class, nullptr, NAME_None));
		ASSERT_TRUE(Expression);
		Expression->Id = FGuid::NewGuid();
		const bool bCoordinates = MIR::Matches(Case.Instruction, MIR::EExternal::UVChannel);
		const auto* Description = FindMaterialExpressionDescription(Case.Class);
		ASSERT_NE(Description, nullptr);
		EXPECT_EQ(Expression->GetClass(), Case.Class);
		EXPECT_EQ(Cast<DMaterialExpression>(Description->ExpressionClass->GetDefaultObject())->GetOutputValueType(0), Case.Semantics.Type);
		EXPECT_EQ(Expression->GetOutputValueType(0), Case.Semantics.Type);
		EXPECT_FALSE(Expression->GetOutput(1));

		const auto Built = MIR::BuildGraph(std::array{Expression.Get()}, std::array{FMaterialExpressionInput{Expression.Get(), 0}});
		ASSERT_TRUE(Built) << FormatMaterialProgramDiagnostics(Built.Diagnostics);
		ASSERT_EQ(Built.Roots.size(), 1u);
		const auto& Output = Built.IR.Nodes.at(Built.Roots.front());
		EXPECT_TRUE(MIR::Matches(Output.GetInstruction(), Case.Instruction));
		EXPECT_EQ(Output.GetSemantics(), Case.Semantics);
		if (bCoordinates)
		{
			EXPECT_NE(Expression->GetInput(0), nullptr);
			EXPECT_EQ(Expression->GetInputName(0), "Channel");
			EXPECT_EQ(Expression->GetInputValueType(0), Type::Float);
			EXPECT_EQ(Expression->GetInput(1), nullptr);
			ASSERT_EQ(Output.Inputs.size(), 1u);
			EXPECT_FLOAT_EQ(Built.IR.Nodes.at(Output.Inputs[0]).GetLiteral().X, 0.f);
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
	InitializeDObjectSystem();
	TStrongObjectPtr<DMaterialExpressionTextureSampleParameter2D> Sample(NewObject<DMaterialExpressionTextureSampleParameter2D>(nullptr, NAME_None));
	Sample->Id = FGuid::NewGuid();
	Sample->Metadata = {.Id = FGuid::NewGuid(), .Name = "ReadMode"};
	Sample->MipValue.SetConstant({2.f});
	Sample->DDX.SetConstant({.25f, 0.f});
	Sample->DDY.SetConstant({0.f, .25f});
	const std::array<DMaterialExpression*, 1> Expressions{Sample.Get()};
	const auto Build = [&] { return MIR::BuildGraph(Expressions, std::array{FMaterialExpressionInput{Sample.Get()}}); };
	for (const auto ReadMode : {Mode::Implicit, Mode::Level, Mode::Bias, Mode::Grad})
	{
		Sample->ReadMode = ReadMode;
		const auto Built = Build();
		ASSERT_TRUE(Built) << (Built.Diagnostics.empty() ? "" : Built.Diagnostics.front().Message);
		const auto& Read = Built.IR.Nodes[Built.Roots.front()];
		EXPECT_TRUE(MIR::Matches(Read.GetInstruction(), (MIR::FInstruction{MIR::FTextureRead{EMaterialTextureReadMode::Implicit, MIR::ETexture::TextureSample2D, false}})));
		EXPECT_EQ(Read.GetTextureReadMode(), ReadMode);
		EXPECT_EQ(Read.Inputs.size(), ReadMode == Mode::Implicit ? 2u : ReadMode == Mode::Grad ? 4u : 3u);
		EXPECT_EQ(Read.LegalStages, ReadMode == Mode::Level ? EMaterialEvaluationStage::Both : EMaterialEvaluationStage::Pixel);
		if (ReadMode == Mode::Level || ReadMode == Mode::Bias)
			EXPECT_FLOAT_EQ(Built.IR.Nodes[Read.Inputs[2]].GetLiteral().X, 2.f);
	}
	Sample->ReadMode = Mode::Level;
	Sample->DDX.Connection = {NewObject<DMaterialExpressionScalarConstant>(nullptr, NAME_None)};
	EXPECT_TRUE(Build()); // Inactive gradient wiring is retained without becoming a dependency.
	Sample->ReadMode = Mode::Grad;
	EXPECT_FALSE(Build());
	Sample->ReadMode = Mode::Level;
	Sample->MipValue.UseConstant = false;
	const auto Inherited = Build();
	ASSERT_TRUE(Inherited);
	EXPECT_FLOAT_EQ(Inherited.IR.Nodes[Inherited.IR.Nodes[Inherited.Roots.front()].Inputs[2]].GetLiteral().X, 0.f);
	EXPECT_EQ(Sample->MipValue.Constant, (std::vector<float>{2.f}));
	Sample->MipValue.Connection.OutputIndex = 1;
	EXPECT_FALSE(Build());
	Sample->MipValue.Connection = {};
	Sample->MipValue.Constant = {1.f,2.f};
	EXPECT_FALSE(Build());
	Sample->ReadMode = static_cast<Mode>(255);
	EXPECT_FALSE(Build());
}


TEST(FMaterialExpressionTests, CubeFunctionPortsPreserveResourceDimensionAndValidateFallbacks)
{
	using namespace Durin;
	using Type = EMaterialProgramValueType;
	InitializeDObjectSystem();
	TStrongObjectPtr<DMaterialFunction> Function(NewObject<DMaterialFunction>(nullptr, NAME_None));
	TStrongObjectPtr<DMaterialExpressionFunctionInput> Input(NewObject<DMaterialExpressionFunctionInput>(Function.Get(), NAME_None));
	Input->Id = FGuid::NewGuid(); Input->Port.Id = FGuid::NewGuid(); Input->Port.Type = Type::TextureCube; Input->Port.Name = "Cube";
	Input->Port.Default.Kind = EMaterialFunctionDefaultKind::Texture;
	TStrongObjectPtr<DMaterialExpressionFunctionOutput> Output(NewObject<DMaterialExpressionFunctionOutput>(Function.Get(), NAME_None));
	Output->Id = FGuid::NewGuid(); Output->Port.Id = FGuid::NewGuid(); Output->Port.Type = Type::TextureCube; Output->Port.Name = "Result"; Output->Source = {Input.Get()};
	MIR::FFunctionBody Body; Body.Expressions = {Input.Get(),Output.Get()}; Body.AssetPath = "/Test/CubeFunction";
	const auto UpdateSignature = [&] { Body.Signature.Inputs = {Input->Port}; Body.Signature.Outputs = {Output->Port}; };
	UpdateSignature();
	TStrongObjectPtr<DMaterialExpressionFunctionCall> Call(NewObject<DMaterialExpressionFunctionCall>(nullptr, NAME_None));
	Call->Id = FGuid::NewGuid(); Call->Function = Function.Get(); Call->FunctionOutputs = {{Output->Port.Id,Type::TextureCube}};
	TStrongObjectPtr<DMaterialExpressionTextureSampleCube> Sample(NewObject<DMaterialExpressionTextureSampleCube>(nullptr, NAME_None));
	Sample->Id = FGuid::NewGuid(); Sample->Texture = {Call.Get(),0,Output->Port.Id}; Sample->ReadMode = EMaterialTextureReadMode::Level;
	TStrongObjectPtr<DMaterialExpressionTextureParameter> Resource(NewObject<DMaterialExpressionTextureParameter>(nullptr, NAME_None));
	Resource->Id = FGuid::NewGuid(); Resource->Metadata = {.Id = FGuid::NewGuid(), .Name = "Cube"}; Resource->DefaultValue.Dimension = EMaterialTextureDimension::TextureCube;
	const std::array<DMaterialExpression*,3> Expressions{Call.Get(), Sample.Get(), Resource.Get()};
	const std::array Roots{FMaterialExpressionInput{Sample.Get()}};
	MIR::FBuildEnvironment Environment{.FindFunction = [&](const DMaterialFunctionInterface&) -> std::optional<MIR::FFunctionBody> { return Body; }};
	const auto Fallback = MIR::BuildGraph(Expressions,Roots,Environment);
	ASSERT_TRUE(Fallback) << FormatMaterialProgramDiagnostics(Fallback.Diagnostics);
	EXPECT_EQ(Fallback.IR.Nodes[Fallback.Roots.front()].GetLiteral(), (FMaterialProgramLiteral{1,1,1,1}));
	EXPECT_TRUE(Fallback.Parameters.empty());
	Input->Port.Default.TextureFallback = EMaterialTextureFallback::FlatRGNormal; UpdateSignature();
	EXPECT_FALSE(MIR::BuildGraph(Expressions,Roots,Environment));
	Input->Port.Default.TextureFallback = EMaterialTextureFallback::White; UpdateSignature();
	Call->FunctionInputs = {{Input->Port.Id,Type::TextureCube,{Resource.Get()}}};
	const auto Bound = MIR::BuildGraph(Expressions,Roots,Environment);
	ASSERT_TRUE(Bound) << FormatMaterialProgramDiagnostics(Bound.Diagnostics);
	ASSERT_EQ(Bound.Parameters.size(),1u);
	EXPECT_EQ(Bound.Parameters.front().TextureDimension, EMaterialTextureDimension::TextureCube);
	Resource->DefaultValue.Dimension = EMaterialTextureDimension::Texture2D;
	EXPECT_FALSE(MIR::BuildGraph(Expressions,Roots,Environment));
	Resource->DefaultValue.Dimension = EMaterialTextureDimension::TextureCube;
	Sample->Direction.SetConstant({0,0,0});
	EXPECT_FALSE(MIR::BuildGraph(Expressions,Roots,Environment));
	Sample->Direction.SetConstant({1,0,0}); Sample->ReadMode = EMaterialTextureReadMode::Grad; Sample->DDX.SetConstant({1,0});
	EXPECT_FALSE(MIR::BuildGraph(Expressions,Roots,Environment));
}

TEST(FMaterialExpressionTests, SceneReadsInFunctionsInheritTheExecutingDomain)
{
    using namespace Durin;
    InitializeDObjectSystem();
    TStrongObjectPtr<DMaterialFunction> Function(NewObject<DMaterialFunction>(nullptr, NAME_None));
    TStrongObjectPtr<DMaterialExpressionSceneDepth> Depth(NewObject<DMaterialExpressionSceneDepth>(Function.Get(), NAME_None));
    Depth->Id = FGuid::NewGuid();
    TStrongObjectPtr<DMaterialExpressionFunctionOutput> Output(NewObject<DMaterialExpressionFunctionOutput>(Function.Get(), NAME_None));
    Output->Id = FGuid::NewGuid(); Output->Port.Id = FGuid::NewGuid(); Output->Port.Name = "Depth";
    Output->Port.Type = EMaterialProgramValueType::Float3; Output->Port.Constraint.Stages = EMaterialEvaluationStage::Pixel;
    Output->Source = {Depth.Get()};
    MIR::FFunctionBody Body; Body.Expressions = {Depth.Get(),Output.Get()}; Body.Signature.Outputs = {Output->Port}; Body.AssetPath = "/Test/SceneDepthFunction";
    TStrongObjectPtr<DMaterialExpressionFunctionCall> Call(NewObject<DMaterialExpressionFunctionCall>(nullptr, NAME_None));
    Call->Id = FGuid::NewGuid(); Call->Function = Function.Get(); Call->FunctionOutputs = {{Output->Port.Id, EMaterialProgramValueType::Float3}};
    MIR::FBuildEnvironment Environment{.FindFunction = [&](const DMaterialFunctionInterface&) -> std::optional<MIR::FFunctionBody> { return Body; }};
    const std::array<DMaterialExpression*,1> Nodes{Call.Get()}; MIR::FGraphBuilder Builder(Nodes,Environment);
    FMaterialRootInputs Roots; Roots.Get(EMaterialProperty::MP_EmissiveColor) = {Call.Get(),0,Output->Port.Id};
    auto Built = Builder.FinishSurface(Roots); ASSERT_TRUE(Built) << FormatMaterialProgramDiagnostics(Built.Diagnostics);
    MIR::FCompilerInput Input{.IR = std::move(Built.IR), .Parameters = std::move(Built.Parameters)};
    Input.StaticProperties.ShadingModel = EMaterialShadingModel::Unlit;
    ASSERT_TRUE(BuildDefaultMaterialCompilerEnvironment(Input.Environment));
    EXPECT_FALSE(MIR::Normalize(Input));
    Input.IR.Domain = EMaterialDomain::PostProcess; EXPECT_TRUE(MIR::Normalize(Input));
}
