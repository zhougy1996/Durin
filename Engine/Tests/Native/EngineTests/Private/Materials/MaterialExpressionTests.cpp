#include "NativeDObjectTestSupport.h"
#include "../../../MaterialTestGraph.h"
#include "DObject/PackageCapture.h"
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
#include "Misc/UnifiedError.h"
#include "NativePackageUnloadTestSupport.h"
#include "Materials/MaterialShaderMap.h"
#include "Materials/MaterialObjectValidation.h"
#include "MaterialTestSupport.h"
#include "SurfaceFunctionTestSupport.h"
#include "Materials/MaterialExpressionEditing.h"
#include "Materials/MaterialFunction.h"
#include "Asset/OfflinePreparation.h"
#include "Asset/Load.h"
#include "Misc/MountPathTestSupport.h"
#include "NativeAssetTestSupport.h"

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

	// Check which channels an authored consumer can actually select.
	void ExpectWidth(FMaterialExpressionInput Source, size_t Width,
		EMaterialQualityLevel Quality = EMaterialQualityLevel::High, ERHIFeatureLevel Feature = ERHIFeatureLevel::SM5)
	{
		Testing::FMaterialTestGraph Graph;
		auto* Mask = Graph.Add<DMaterialExpressionComponentMask>();
		Mask->Input = Source;
		for (size_t Lane = Width - 1; Lane <= Width && Lane < 4; ++Lane)
		{
			Mask->SetChannels({Lane == 0, Lane == 1, Lane == 2, Lane == 3});
			EXPECT_EQ(bool(CompilePixel({Mask}, Quality, Feature)), Lane < Width);
		}
	}

	FMaterialExpressionInput ReadAttribute(Testing::FMaterialTestGraph& Graph,
		FMaterialExpressionInput Surface, EMaterialProperty Property)
	{
		auto* Get = Graph.Add<DMaterialExpressionGetMaterialAttributes>();
		Get->Surface = Surface;
		Get->AttributeIDs = {FMaterialAttributeDefinitionMap::GetID(Property)};
		return {Get, int32(Property)};
	}
}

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

TEST(FMaterialAttributeAuthoringTests, AggregateBlendExposesTypedFieldsAndRejectsInvalidPins)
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
	auto* Direction = NewObject<DMaterialExpressionVector3Constant>();
	Direction->Id = FGuid::NewGuid();
	Direction->Value = {1, 0, 0};
	B->Normal = {Direction};
	Blend->A = {A.Get()}; Blend->B = {B.Get()}; Blend->Alpha.SetConstant({.25f});
	FMaterialRootInputs Root;
	Root.bUseMaterialAttributes = true; Root.Attributes = {Blend.Get()};
	Testing::FMaterialTestGraph Graph;
	const auto Normal = ReadAttribute(Graph, Root.Attributes, EMaterialProperty::MP_Normal);
	const auto Metallic = ReadAttribute(Graph, Root.Attributes, EMaterialProperty::MP_Metallic);
	ExpectWidth(Normal, 3);
	ExpectWidth(Metallic, 1);

	B->BaseColor.OutputIndex = 1;
	EXPECT_FALSE(Testing::SurfaceGraph(Root).Compile());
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
	Scalar->Value = .75f;
	ExpectWidth(ReadAttribute(Graph, {Set}, EMaterialProperty::MP_Roughness), 1);
	ExpectWidth(ReadAttribute(Graph, {Set}, EMaterialProperty::MP_BaseColor), 3);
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
		return Map && Map->FindParameterInput({.Name = "Override"}).has_value();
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
}

TEST(FMaterialExpressionSemanticTests, NormalCompositionAcceptsPlainFloat3Constants)
{
	using namespace Durin;
	TStrongObjectPtr<DMaterialExpressionBlendNormalsRNM> Blend(NewObject<DMaterialExpressionBlendNormalsRNM>());
	Blend->Id = FGuid::NewGuid();
	Blend->Base.SetConstant({0, 0, 1}); Blend->Detail.SetConstant({0, 0, 1});
	ASSERT_TRUE(CompilePixel({Blend.Get()}));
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

TEST(FMaterialExpressionTests, InvalidEditRetiresTheProgramAndAValidEditRestoresIt)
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

TEST(FMaterialExpressionTests, SurfaceBuildFollowsActiveRoots)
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
	ASSERT_EQ(Material->GetExpressionCollection().Expressions.size(), Expressions.size());
	EXPECT_NE(Material->GetExpressionCollection().Expressions[0].Get(), Parameter.Get());
	Parameter->DefaultValue = {.9, .9, .9, 0};
	const auto Applied = Material->GetExpressionCollection().Expressions;
	auto BrokenOutputs = Outputs; BrokenOutputs.Get(EMaterialProperty::MP_Normal) = {NewObject<DMaterialExpressionScalarConstant>()};
	EXPECT_FALSE(Material->SetMaterialExpressions(Expressions, BrokenOutputs));
	EXPECT_EQ(Material->GetExpressionCollection().Expressions, Applied);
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
	const auto Captured = CapturePackage(Material->GetPackage(), Linker);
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
	ExpectWidth({Call.Get(), 0, OutputPortId}, 2);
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
	ASSERT_TRUE(Testing::CompileForRendering(*Material));

	Output->Source = {Water};
	ASSERT_TRUE(Function->SetFunctionExpressions(Body));
	EXPECT_FALSE(CompilePixel({Call}));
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
	EXPECT_FALSE(CompilePixel({Call}));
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
	const FMaterialExpressionInput SourcePin{Sample.Get()};
	EXPECT_FALSE(CompilePixel(SourcePin));
	ASSERT_TRUE(Nested->SetMaterialFunction(Outer.Get()));
	OuterOutput->Source = {Nested, 0, OuterOutput->Port.Id};
	ASSERT_TRUE(Outer->SetFunctionExpressions(OuterBody));
	EXPECT_FALSE(CompilePixel(SourcePin));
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
		const FMaterialExpressionInput SourcePin{Call.Get(), 0, Output->Port.Id};
		ExpectWidth(SourcePin, static_cast<size_t>(Width) + 1);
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
	EXPECT_TRUE(CompilePixel(Roots[0]));
	EXPECT_TRUE(CompilePixel(Roots[1]));
	FMaterialRootInputs Outputs;
	Outputs.bUseMaterialAttributes = true;
	Outputs.Attributes = {Call.Get(), 0, SurfaceId};
	Testing::FMaterialTestGraph Graph;
	ExpectWidth(ReadAttribute(Graph, Outputs.Attributes, EMaterialProperty::MP_BaseColor), 3);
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

TEST(FMaterialExpressionTests, BinaryArithmeticDerivesWidthFromConnectedInputs)
{
	using namespace Durin;
	using Type = EMaterialProgramValueType;
	const auto Verify = []<class T>() {
		SCOPED_TRACE(T::StaticClass()->GetName());
		auto* Expression = NewObject<T>();
		auto* Pair = NewObject<DMaterialExpressionVector2Constant>();
		auto* Triple = NewObject<DMaterialExpressionVector3Constant>();
		for (auto* Node : std::array<DMaterialExpression*, 3>{Pair, Triple, Expression}) Node->Id = FGuid::NewGuid();
		Pair->Value = {2, 8};
		Triple->Value = {1, 4, 8};
		Expression->ConstA = Expression->ConstB = 4.f;
		Expression->B = {Triple};
		EXPECT_EQ(Expression->GetOutputValueType(0), Type::Float3);
		Expression->A = {Pair};
		EXPECT_EQ(Expression->GetOutputValueType(0), Type::Float3);
		Expression->B = {};
		EXPECT_EQ(Expression->GetOutputValueType(0), Type::Float2);
		Expression->A = {};
		EXPECT_EQ(Expression->GetOutputValueType(0), Type::Float);
	};
	Verify.operator()<DMaterialExpressionAdd>();
	Verify.operator()<DMaterialExpressionSubtract>();
	Verify.operator()<DMaterialExpressionMultiply>();
	Verify.operator()<DMaterialExpressionMinimum>();
	Verify.operator()<DMaterialExpressionMaximum>();
}

TEST(FMaterialExpressionTests, AddUsesDisconnectedDefaultsAndRejectsInvalidInputs)
{
	using namespace Durin;
	TStrongObjectPtr<DMaterialExpressionScalarConstant> Constant(NewObject<DMaterialExpressionScalarConstant>());
	TStrongObjectPtr<DMaterialExpressionAdd> Add(NewObject<DMaterialExpressionAdd>());
	Constant->Id = {1, 2, 3, 1};
	Constant->Value = .25f;
	Add->Id = {1, 2, 3, 2};
	Add->A = {Constant.Get()};
	Add->ConstA = .75f;
	Add->ConstB = .5f;
	EXPECT_TRUE(CompilePixel({Add.Get()}));
	Add->A = {};
	EXPECT_TRUE(CompilePixel({Add.Get()}));
	const auto Reject = [&] { EXPECT_FALSE(CompilePixel({Add.Get()})); };
	Add->A = {Add.Get()}; Reject();
	Add->A = {Constant.Get(), 1}; Reject();
	Add->A = {Constant.Get()};
	Add->ConstA = std::numeric_limits<float>::infinity(); Reject();
}

TEST(FMaterialExpressionTests, SamplesAcceptNumericSelectorsAndRejectUnknownPins)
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
			const auto Built = CompilePixel({Expression, Index});
			EXPECT_EQ(bool(Built), Index <= 5);
		}
	}
}

TEST(FMaterialExpressionTests, SamplingThroughAResourceOutputRejectsCyclesInCoordinates)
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

TEST(FMaterialExpressionTests, MultiOutputSampleRejectsNonTextureInput)
{
	using namespace Durin;
	TStrongObjectPtr<DMaterialExpressionScalarConstant> Scalar(NewObject<DMaterialExpressionScalarConstant>());
	TStrongObjectPtr<DMaterialExpressionTextureSample2D> Sample(NewObject<DMaterialExpressionTextureSample2D>());
	Scalar->Id = FGuid::NewGuid();
	Sample->Id = FGuid::NewGuid();
	Sample->Texture = {Scalar.Get()};
	EXPECT_FALSE(CompilePixel({Sample.Get(), 1}));
}

TEST(FMaterialExpressionTests, SampledSurfaceNormalExposesItsTextureParameter)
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
	EXPECT_TRUE(Compiled->FindParameterInput({.Name = "Sample"}));
	Get->AttributeIDs = {FMaterialAttributeDefinitionMap::GetID(EMaterialProperty::MP_Normal)};
	EXPECT_FALSE(CompilePixel({Get.Get()}));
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
	const FMaterialExpressionInput SourcePin{Lerp.Get()};
	ASSERT_TRUE(CompilePixel(SourcePin));
	Lerp->A = {};
	EXPECT_TRUE(CompilePixel(SourcePin));
	Lerp->Alpha = {Source.Get()};
	EXPECT_EQ(Lerp->GetOutputValueType(0), EMaterialProgramValueType::Float3);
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
	ExpectWidth({BR}, 2);
	FMaterialRootInputs MaskRoot;
	MaskRoot.Get(EMaterialProperty::MP_Roughness) = {Blue};
	Blue->SetChannels({});
	EXPECT_FALSE(CompilePixel({BR}));
	Blue->Input = {Source.Get()};
	Blue->SetChannels({false, false, false, true});
	EXPECT_FALSE(Testing::SurfaceGraph(MaskRoot).Compile());
}

TEST(FMaterialExpressionTests, PowerBroadcastsItsExponentAndInvalidLogReportsItsSource)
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
	ExpectWidth({Power.Get()}, 3);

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

TEST(FMaterialExpressionTests, MissingFunctionIsEditableButCannotCompile)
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

TEST(FMaterialExpressionTests, AppendTracksConnectedWidthsAndRejectsOverflow)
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
	const FMaterialExpressionInput SourcePin{Append.Get()};
	ExpectWidth(SourcePin, 4);
	Append->B = {Triple};
	EXPECT_FALSE(CompilePixel(SourcePin));
	Append->B = {Scalar};
	EXPECT_EQ(Append->GetOutputValueType(0), EMaterialProgramValueType::Float3);
	Append->B = {};
	EXPECT_EQ(Append->GetOutputValueType(0), EMaterialProgramValueType::Float2);
	Append->A = {Scalar};
	EXPECT_FALSE(CompilePixel(SourcePin));
	Append->A = {};
	Append->B = {First};
	EXPECT_FALSE(CompilePixel(SourcePin));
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

TEST(FMaterialExpressionTests, NumericAdditionRejectsStaticBools)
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
	const FMaterialExpressionInput SourcePin{Quality};
	ASSERT_TRUE(CompilePixel(SourcePin, EMaterialQualityLevel::High));
	EXPECT_FALSE(CompilePixel(SourcePin, EMaterialQualityLevel::Low));

	Vector->X = {Texture};
	EXPECT_FALSE(CompilePixel({Vector}));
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
	const FMaterialExpressionInput SourcePin{Feature};
	const auto Built = CompilePixel(SourcePin);
	ASSERT_TRUE(Built);
	EXPECT_FALSE(Built->FindParameterInput({.Name = "Resource"}));
	Bool->DefaultValue = true;
	EXPECT_FALSE(CompilePixel(SourcePin));
	Bool->DefaultValue = false;
	EXPECT_FALSE(CompilePixel(SourcePin, EMaterialQualityLevel::High, ERHIFeatureLevel::SM6));
	EXPECT_FALSE(CompilePixel(SourcePin, EMaterialQualityLevel::High, ERHIFeatureLevel::ES3_1));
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
	Pair->Value = {2, 3};
	Triple->Value = {4, 5, 6};
	Switch->Condition = {Bool};
	Switch->FalseValue = {Pair};
	Switch->TrueValue = {Triple};
	Quality->High = {Switch};
	Feature->DefaultValue.SetConstant({1, 2, 3, 4});
	Feature->SM5 = {Quality};
	Reflect->Incident = {Feature};

	EXPECT_EQ(Reflect->GetOutputValueType(0), Type::Float2);
	EXPECT_TRUE(CompilePixel({Reflect}));
	Bool->DefaultValue = true;
	EXPECT_EQ(Reflect->GetOutputValueType(0), Type::Float3);
	EXPECT_TRUE(CompilePixel({Reflect}));
	ExpectWidth({Feature}, 1, EMaterialQualityLevel::Low);
	ExpectWidth({Feature}, 4, EMaterialQualityLevel::High, ERHIFeatureLevel::SM6);
	Reflect->Normal = {Pair};
	EXPECT_FALSE(CompilePixel({Reflect}));
	Reflect->Normal = {Triple};
	EXPECT_TRUE(CompilePixel({Reflect}));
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
	Check(Smooth, Type::Float2);
	Smooth->Max = {Triple};
	Check(Smooth, Type::Float3);
	Smooth->Value = Smooth->Max = {};
	Check(Smooth, Type::Float);
	Lerp->A = {Triple};
	Check(Lerp, Type::Float3);
	Lerp->Alpha = {Pair};
	Check(Lerp, Type::Float3);
}

TEST(FMaterialExpressionTests, ClampModesExposeOnlyActiveBoundsAndRequireAValue)
{
	using namespace Durin;
	TStrongObjectPtr<DMaterialExpressionClamp> Clamp(NewObject<DMaterialExpressionClamp>());
	TStrongObjectPtr<DMaterialExpressionScalarConstant> Value(NewObject<DMaterialExpressionScalarConstant>());
	Value->Id = FGuid::NewGuid();
	Clamp->Id = FGuid::NewGuid();
	const auto Build = [&] { return CompilePixel({Clamp.Get()}); };
	EXPECT_FALSE(Build());
	Clamp->Input = {Value.Get()};
	Clamp->MinDefault = .2f;
	Clamp->MaxDefault = .8f;
	const auto Check = [&](EMaterialClampMode Mode) {
		Clamp->ClampMode = Mode;
		EXPECT_EQ(Clamp->GetInputInfo(1).bActive, Mode != EMaterialClampMode::ClampMax);
		EXPECT_EQ(Clamp->GetInputInfo(2).bActive, Mode != EMaterialClampMode::ClampMin);
		EXPECT_TRUE(Build());
	};
	Value->Value = -.5f;
	Check(EMaterialClampMode::Clamp);
	Check(EMaterialClampMode::ClampMin);
	Value->Value = 1.f;
	Check(EMaterialClampMode::ClampMax);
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
	FMaterialRootInputs Vertex;
	Vertex.Get(EMaterialProperty::MP_WorldPositionOffset).Connection = {Lerp};
	EXPECT_TRUE(Testing::SurfaceGraph(Vertex).Compile());
	EXPECT_FALSE(CompilePixel({Lerp}));
}

TEST(FMaterialExpressionTests, ComponentMasksRequireInputAndExposeSelectedWidth)
{
	using namespace Durin;
	auto* Source = NewObject<DMaterialExpressionVector4Constant>();
	auto* Mask = NewObject<DMaterialExpressionComponentMask>();
	Source->Id = FGuid::NewGuid();
	Source->Value = {2, 3, 5, 7};
	Mask->Id = FGuid::NewGuid();
	EXPECT_FALSE(CompilePixel({Mask}));
	Mask->Input = {Source};
	for (uint8 Bits : {0, 8, 5, 14, 15})
	{
		SCOPED_TRACE(Bits);
		std::array<bool, 4> Channels{};
		for (uint8 Lane = 0; Lane < Channels.size(); ++Lane)
		{
			Channels[Lane] = (Bits & (1u << Lane)) != 0;
		}
		Mask->SetChannels(Channels);
		if (!Bits) { EXPECT_FALSE(CompilePixel({Mask})); continue; }
		ExpectWidth({Mask}, std::ranges::count(Channels, true));
	}
}

TEST(FMaterialExpressionTests, GeometryInputsUseTheOperandWidthsAndRequireConnections)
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
	ExpectWidth({Cross}, 3);
	Cross->A = {Pair};
	EXPECT_FALSE(Build(Cross));
	Dot->A = {Pair};
	Dot->B = {Triple};
	EXPECT_TRUE(Build(Dot));
}

TEST(FMaterialExpressionTests, UnaryArithmeticTracksConnectionsAndOneMinusAllowsMissingInput)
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
		const auto Build = [&] { return CompilePixel({Node}); };
		ASSERT_EQ(Node->GetAuthoredInputCount(), 1u);
		ASSERT_TRUE(Node->GetInput(0));
		EXPECT_FALSE(Node->GetNumericInputDefault(0));
		if (Class == DMaterialExpressionOneMinus::StaticClass())
		{
			EXPECT_FALSE(Node->IsInputConnectionRequired(0));
			EXPECT_TRUE(Build());
		}
		else
		{
			EXPECT_TRUE(Node->IsInputConnectionRequired(0));
			EXPECT_FALSE(Build());
		}
		*Node->GetInput(0) = {Vector};
		EXPECT_EQ(Node->GetOutputValueType(0), EMaterialProgramValueType::Float3);
		*Node->GetInput(0) = {Source};
		EXPECT_EQ(Node->GetOutputValueType(0), EMaterialProgramValueType::Float);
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
		return CompilePixel({Node});
	};
	for (auto* Node : std::array<DMaterialExpression*, 5>{Base, Divisor, Power, Remainder, Step}) Node->Id = FGuid::NewGuid();
	EXPECT_FALSE(Build(Power));
	Power->Base = {Base};
	EXPECT_TRUE(Build(Power));
	Remainder->A = {Base};
	EXPECT_FALSE(Build(Remainder));
	Base->Value = 8.f;
	Divisor->Value = 3.f;
	Remainder->B = {Divisor};
	EXPECT_TRUE(Build(Remainder));
	Remainder->A = {};
	EXPECT_FALSE(Build(Remainder));
	EXPECT_EQ(Step->GetInput(0), &Step->Y);
	EXPECT_EQ(Step->GetInput(1), &Step->X);
	EXPECT_TRUE(Build(Step));
}

TEST(FMaterialExpressionTests, GroupedConstantsRetainStateAcrossConnectionChanges)
{
	using namespace Durin;
	TStrongObjectPtr<DMaterialExpressionScalarConstant> Source(NewObject<DMaterialExpressionScalarConstant>());
	TStrongObjectPtr<DMaterialExpressionNegate> Negate(NewObject<DMaterialExpressionNegate>());
	Source->Id = FGuid::NewGuid(); Source->Value = 7.f;
	Negate->Id = FGuid::NewGuid(); Negate->Input.SetConstant({3.f});
	Negate->Input.Connection = {Source.Get()};
	const auto Build = [&] { return CompilePixel({Negate.Get()}); };
	for (bool Enabled : {false, true})
	{
		Negate->Input.UseConstant = Enabled;
		EXPECT_TRUE(Build());
	}
	Negate->Input.Connection = {};
	for (bool Enabled : {false, true})
	{
		Negate->Input.UseConstant = Enabled;
		EXPECT_TRUE(Build());
		EXPECT_EQ(Negate->Input.Constant, (std::vector<float>{3.f}));
	}
	Negate->Input.Connection = {Source.Get()}; Negate->Input.UseConstant = false;
	Negate->Input.Constant = {std::numeric_limits<float>::infinity()};
	EXPECT_FALSE(Build());
	Negate->Input.Constant.clear();
	EXPECT_FALSE(Build());
}

TEST(FMaterialExpressionTests, ContextPinsRespectVertexAndPixelConsumers)
{
	using namespace Durin;

	using Type = EMaterialProgramValueType;
	using Stage = EMaterialEvaluationStage;
	struct FCase
	{
		DClass* Class;
		FMaterialValueSemantics Semantics;
	};
	const FCase Cases[]{
		{DMaterialExpressionTextureCoordinates::StaticClass(), {Type::Float2}},
		{DMaterialExpressionWorldPosition::StaticClass(), {Type::Float3, Stage::Both}},
		{DMaterialExpressionObjectPosition::StaticClass(), {Type::Float3, Stage::Both}},
		{DMaterialExpressionCameraPosition::StaticClass(), {Type::Float3, Stage::Both}},
		{DMaterialExpressionCameraVector::StaticClass(), {Type::Float3, Stage::Pixel}},
		{DMaterialExpressionVertexNormal::StaticClass(), {Type::Float3, Stage::Vertex}},
		{DMaterialExpressionScreenPosition::StaticClass(), {Type::Float2, Stage::Pixel}},
		{DMaterialExpressionViewSize::StaticClass(), {Type::Float2}},
		{DMaterialExpressionTime::StaticClass(), {Type::Float}},
	};
	for (const auto& Case : Cases)
	{
		SCOPED_TRACE(Case.Class->GetName());
		TStrongObjectPtr<DMaterialExpression> Expression(NewObject<DMaterialExpression>(Case.Class, Durin::GetTransientPackage(), NAME_None));
		ASSERT_TRUE(Expression);
		Expression->Id = FGuid::NewGuid();
		const bool bCoordinates = Case.Class == DMaterialExpressionTextureCoordinates::StaticClass();
		EXPECT_EQ(Expression->GetClass(), Case.Class);
		EXPECT_EQ(Expression->GetOutputValueType(0), Case.Semantics.Type);
		EXPECT_FALSE(Expression->GetOutput(1));

		EXPECT_EQ(bool(CompilePixel({Expression.Get()})), MaterialStagesContain(Case.Semantics.Stages, Stage::Pixel));
		Testing::FMaterialTestGraph Graph;
		auto* Offset = Graph.Add<DMaterialExpressionSplat3>();
		Offset->Input.Connection = {Expression.Get()};
		Graph.Outputs.Get(EMaterialProperty::MP_WorldPositionOffset).Connection = {Offset};
		EXPECT_EQ(bool(Testing::SurfaceGraph(Graph.Outputs).Compile()), MaterialStagesContain(Case.Semantics.Stages, Stage::Vertex));
		if (bCoordinates)
		{
			EXPECT_NE(Expression->GetInput(0), nullptr);
			EXPECT_EQ(Expression->GetInputName(0), "Channel");
			EXPECT_EQ(Expression->GetInputValueType(0), Type::Float);
			EXPECT_EQ(Expression->GetInput(1), nullptr);
		}
		else
		{
			EXPECT_EQ(Expression->GetInput(0), nullptr);
			EXPECT_FALSE(Expression->GetInputValueType(0));
		}
	}
}

TEST(FMaterialExpressionTests, TextureReadsIgnoreInactiveGradientsAndRetainMipDefaults)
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
	const FMaterialExpressionInput SourcePin{Sample.Get()};
	EXPECT_FALSE(CompilePixel(SourcePin));
	ASSERT_TRUE(Call->GetInput(0));
	*Call->GetInput(0) = {Resource.Get()};
	const auto Bound = CompilePixel(SourcePin);
	ASSERT_TRUE(Bound);
	EXPECT_TRUE(Bound->FindParameterInput({.Name = "Cube"}));
	Resource->DefaultValue.Dimension = EMaterialTextureDimension::Texture2D;
	EXPECT_FALSE(CompilePixel(SourcePin));
	Resource->DefaultValue.Dimension = EMaterialTextureDimension::TextureCube;
	Sample->Direction.SetConstant({0,0,0});
	EXPECT_FALSE(CompilePixel(SourcePin));
	Sample->Direction.SetConstant({1,0,0}); Sample->ReadMode = EMaterialTextureReadMode::Grad; Sample->DDX.SetConstant({1,0});
	EXPECT_FALSE(CompilePixel(SourcePin));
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
    Testing::FMaterialTestGraph Graph;
    Graph.Nodes.emplace_back(Call.Get());
    Graph.Outputs.Get(EMaterialProperty::MP_EmissiveColor).Connection = {Call.Get(), 0, Output->Port.Id};
    Graph.Config.Properties.ShadingModel = EMaterialShadingModel::Unlit;
    EXPECT_FALSE(Graph.Compile());
    Graph.Config.Domain = EMaterialDomain::PostProcess;
    EXPECT_TRUE(Graph.Compile());
}
