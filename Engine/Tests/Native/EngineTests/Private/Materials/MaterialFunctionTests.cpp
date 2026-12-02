#include "Asset/SceneAssetImportData.h"
#include "MaterialGraphPinTestSupport.h"
#include "DObject/Package.h"
#include "DObject/Property.h"
#include "MaterialGraph.h"
#include "Graph/MaterialGraphCommands.h"
#include "AssetDeleteModel.h"
#include "Materials/MaterialAttributeDefinitionMap.h"
#include "Materials/MaterialExpression.h"
#include "Materials/MaterialExpressionArithmetic.h"
#include "Materials/MaterialExpressionFunctionCall.h"
#include "Materials/MaterialExpressionFunctionIO.h"
#include "Materials/MaterialExpressionMaterialAttributes.h"
#include "Materials/MaterialExpressionIO.h"
#include "Materials/MaterialExpressionVector.h"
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
#include "FunctionPortTestFixture.h"
#include "MaterialFunctionTestSupport.h"
#include "MaterialResourceTestSupport.h"

TEST(FMaterialFunctionTests, StandardRecipesOwnTypedExpressionsAndPublishIndependentChildren)
{
	using namespace Durin;
	using namespace Durin::AssetForge::Builtins;
	InitializeDObjectSystem();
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
	InitializeDObjectSystem();
	FScopedOfflinePreparation Offline;
	TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
	ASSERT_NE(Material.Get(), nullptr);
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	auto Recipe = AssetForge::Builtins::MakePBRSurfaceMaterialMRExpressions();
	ASSERT_TRUE(Recipe.Apply(*Material));
	EXPECT_EQ(Material->GetParameterDefinitions().size(), 48u);
	EXPECT_EQ(Recipe.Presentation.Nodes.size(), Recipe.Expressions.size());
	EXPECT_TRUE(Recipe.MatchesGraph(*Material));
	EXPECT_FALSE(Recipe.Outputs.Attributes.IsConnected());
	for (const auto* Output : {&Recipe.Outputs.Get(EMaterialProperty::MP_BaseColor), &Recipe.Outputs.Get(EMaterialProperty::MP_Normal), &Recipe.Outputs.Get(EMaterialProperty::MP_Metallic),
		&Recipe.Outputs.Get(EMaterialProperty::MP_Roughness), &Recipe.Outputs.Get(EMaterialProperty::MP_AmbientOcclusion), &Recipe.Outputs.Get(EMaterialProperty::MP_EmissiveColor),
		&Recipe.Outputs.Get(EMaterialProperty::MP_Opacity), &Recipe.Outputs.Get(EMaterialProperty::MP_OpacityMask)}) EXPECT_TRUE(Output->Connection.IsConnected());
	CollectGarbage(Durin::EObjectFlags::Standalone);
	EXPECT_TRUE(Recipe.MatchesGraph(*Material));
	for (size_t I = 0; I < Recipe.Expressions.size(); ++I)
	{
		EXPECT_NE(Recipe.Expressions[I].Get(), Material->GetExpressionCollection().Expressions[I].Get());
		EXPECT_EQ(Material->GetExpressionCollection().Expressions[I]->GetOuter(), Material.Get());
	}
	using Kind = Durin::AssetForge::Builtins::MaterialParameters::EMaterialBuiltinParameterKind;
	for (uint32 Index = 0; Index < 8; ++Index)
	{
		const auto Role = Durin::AssetForge::Builtins::MaterialParameters::PBRMaterialProperties.at(Index);
		const auto Id = Durin::AssetForge::Builtins::GetMaterialSurfaceParameterId(Role, Kind::Texture);
		const auto Sample = std::ranges::find_if(Recipe.Expressions, [&](const auto& Expression) {
			const auto* Parameter = Cast<DMaterialExpressionTextureSampleParameter2D>(Expression.Get());
			return Parameter && Parameter->Metadata.Id == Id;
		});
		ASSERT_NE(Sample, Recipe.Expressions.end());
		EXPECT_TRUE(Cast<DMaterialExpressionTextureSampleParameter2D>(Sample->Get())->UV.Connection.IsConnected());
	}
	auto InputCapture = SnapshotMaterialCompilerInput(*Material, {.CompilerIdentity = "ExplicitMRTemplate"});
	ASSERT_TRUE(InputCapture);
	auto& Input = InputCapture.Snapshot->Input;
	const auto Normalized = MIR::Normalize(Input);
	ASSERT_TRUE(Normalized);
	EXPECT_EQ(Normalized.Layout.ResourceFieldCount, 6u);
	TStrongObjectPtr<DMaterialInstanceConstant> Instance(NewObject<DMaterialInstanceConstant>());
	ASSERT_TRUE(Instance->SetParentEditorOnly(Material.Get()));
	ASSERT_TRUE(Instance->SetParameterValueByInfo({.Name = AssetForge::Builtins::MaterialParameters::MetallicName()}, FMaterialParameterValue::MakeScalar(.8f)));
	ASSERT_TRUE(Instance->SetParameterValueByInfo({.Name = AssetForge::Builtins::MaterialParameters::RoughnessName()}, FMaterialParameterValue::MakeScalar(.2f)));
	FResolvedMaterialParameter Resolved;
	ASSERT_TRUE(Instance->ResolveParameterValueByInfo({.Name = AssetForge::Builtins::MaterialParameters::MetallicName()}, Resolved));
	EXPECT_FLOAT_EQ(Resolved.Value.GetScalar(), .8f);
	ASSERT_TRUE(Instance->ResolveParameterValueByInfo({.Name = AssetForge::Builtins::MaterialParameters::RoughnessName()}, Resolved));
	EXPECT_FLOAT_EQ(Resolved.Value.GetScalar(), .2f);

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
	const auto MaskedCapture = SnapshotMaterialCompilerInput(*Material, {.CompilerIdentity = "ExplicitMRTemplate"});
	ASSERT_TRUE(MaskedCapture);
	const auto MaskedNormalized = MIR::Normalize(MaskedCapture.Snapshot->Input);
	ASSERT_TRUE(MaskedNormalized);
	EXPECT_EQ(Normalized.CanonicalBytes, MaskedNormalized.CanonicalBytes);
}

TEST(FMaterialFunctionTests, StructuralImportRecipesExposeOnlyRequiredOwners)
{
	using namespace Durin;
	using namespace Durin::AssetForge::Builtins;
	InitializeDObjectSystem();
	FScopedOfflinePreparation Offline;
	std::array<FImportedSurfaceRole, 8> Roles;
	const FMaterialAttributeValues Defaults;
	for (uint32 I = 0; I < 8; ++I)
		Roles[I].Value = GetMaterialSurfaceOutputDefault(Defaults, Durin::AssetForge::Builtins::MaterialParameters::PBRMaterialProperties.at(I));
	const auto Empty = MakeImportedSurfaceRecipe(Roles);
	EXPECT_TRUE(Empty.Graph.Expressions.empty());
	EXPECT_TRUE(Empty.Owners.empty());
	Roles[0].Sample = FImportedSurfaceSample{.ResourceIdentity = "first"};
	Roles[0].Value = {1, 1, 1};
	const auto Plain = MakeImportedSurfaceRecipe(Roles);
	ASSERT_EQ(Plain.Graph.Expressions.size(), 1u);
	EXPECT_EQ(Plain.Owners.size(), 1u);
	Roles[0].Sample->ResourceIdentity = "second";
	Roles[0].Sample->Sampler.AddressU = EMaterialSamplerAddressMode::ClampToEdge;
	const auto Renamed = MakeImportedSurfaceRecipe(Roles);
	EXPECT_TRUE(Plain.Graph.MatchesGraph(Renamed.Graph));
	Roles[0].Value = {.2f, .3f, .4f};
	Roles[0].Sample->UVOffset = {.25f, .5f};
	const auto Transformed = MakeImportedSurfaceRecipe(Roles);
	EXPECT_EQ(Transformed.Graph.Expressions.size(), 7u);
	EXPECT_EQ(Transformed.Owners.size(), 3u);
	Roles[0].Value = {.6f, .7f, .8f};
	Roles[0].Sample->UVOffset = {.75f, .25f};
	const auto OtherValues = MakeImportedSurfaceRecipe(Roles);
	EXPECT_TRUE(Transformed.Graph.MatchesGraph(OtherValues.Graph));
	auto* Material = NewObject<DMaterial>();
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	ASSERT_TRUE(OtherValues.Graph.Apply(*Material));
	Roles[2].Value = {1};
	Roles[3].Value = {1};
	Roles[2].Sample = FImportedSurfaceSample{.ResourceIdentity = "packed", .Usage = ETextureUsage::DataMask, .OutputIndex = 4};
	Roles[3].Sample = FImportedSurfaceSample{.ResourceIdentity = "packed", .Usage = ETextureUsage::DataMask, .OutputIndex = 3};
	const auto Packed = MakeImportedSurfaceRecipe(Roles);
	EXPECT_EQ(Packed.Graph.Expressions.size(), 8u);
	EXPECT_EQ(Packed.Graph.Outputs.Get(EMaterialProperty::MP_Metallic).Connection.GetExpressionId(), Packed.Graph.Outputs.Get(EMaterialProperty::MP_Roughness).Connection.GetExpressionId());
	ASSERT_TRUE(Packed.Graph.Apply(*Material));
	Roles[3].Sample->UVChannel = {1};
	const auto Split = MakeImportedSurfaceRecipe(Roles);
	EXPECT_NE(Split.Graph.Outputs.Get(EMaterialProperty::MP_Metallic).Connection.GetExpressionId(), Split.Graph.Outputs.Get(EMaterialProperty::MP_Roughness).Connection.GetExpressionId());
	ASSERT_TRUE(Split.Graph.Apply(*Material));
	Roles[1].Sample = FImportedSurfaceSample{.ResourceIdentity = "normal", .Usage = ETextureUsage::Normal,
		.OutputIndex = 1};
	const auto Normal = MakeImportedSurfaceRecipe(Roles);
	EXPECT_EQ(Normal.Graph.Expressions.size(), Split.Graph.Expressions.size() + 1);
	ASSERT_TRUE(Normal.Graph.Apply(*Material));
	Roles[1].Sample.reset();
	EXPECT_TRUE(MakeImportedSurfaceRecipe(Roles).Graph.MatchesGraph(Split.Graph));
}

TEST(FMaterialFunctionTests, ExpandedAndFunctionRecipesPreserveCompilationAndIndependentOverrides)
{
	using namespace Durin;
	InitializeDObjectSystem();
	FScopedOfflinePreparation Offline;
	auto* Frozen = NewObject<DMaterial>();
	ASSERT_NE(Frozen, nullptr);
	ASSERT_TRUE(Durin::Testing::MakePBRMaterialExpressionsForTest().Apply(*Frozen));
	ASSERT_EQ(Frozen->GetParameterDefinitions().size(), 48u);

	auto* Current = NewObject<DMaterial>();
	ASSERT_NE(Current, nullptr);
	Current->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	ASSERT_TRUE(Testing::SetStandardMaterialExpressionsForTest(*Current));
	EXPECT_EQ(Current->GetExpressionCollection().Expressions.size(), 188u);
	for (const auto& Node : Current->GetExpressionCollection().Expressions)
	{
		EXPECT_FALSE(Node->IsA<DMaterialExpressionSaturate>());
		EXPECT_FALSE(Node->IsA<DMaterialExpressionClamp>());
	}
	EXPECT_FALSE(Current->GetExpressionInputForProperty(EMaterialProperty::MP_MaterialAttributes)->IsConnected());
	ASSERT_EQ(GetFunctionCalls(*Current).size(), 1u);
	EXPECT_EQ(GetFunctionCalls(*Current).front()->Function->GetName(), "StandardFunction2");
	const auto& Outputs = Current->CaptureRootInputs();
	for (const auto& Output : {Outputs.Get(EMaterialProperty::MP_BaseColor), Outputs.Get(EMaterialProperty::MP_Normal), Outputs.Get(EMaterialProperty::MP_Metallic), Outputs.Get(EMaterialProperty::MP_Roughness),
		Outputs.Get(EMaterialProperty::MP_AmbientOcclusion), Outputs.Get(EMaterialProperty::MP_EmissiveColor), Outputs.Get(EMaterialProperty::MP_Opacity), Outputs.Get(EMaterialProperty::MP_OpacityMask)})
		EXPECT_TRUE(Output.Connection.IsConnected());
	const FMaterialCompilerEnvironment Environment{.CompilerIdentity = "FunctionFixtureParity"};
	auto FrozenInputCapture = SnapshotMaterialCompilerInput(*Frozen, Environment);
	ASSERT_TRUE(FrozenInputCapture);
	auto& FrozenInput = FrozenInputCapture.Snapshot->Input;
	auto CurrentInputCapture = SnapshotMaterialCompilerInput(*Current, Environment);
	ASSERT_TRUE(CurrentInputCapture);
	auto& CurrentInput = CurrentInputCapture.Snapshot->Input;
	const auto Baseline = MIR::Normalize(FrozenInput);
	const auto Candidate = MIR::Normalize(CurrentInput);
	ASSERT_TRUE(Baseline);
	ASSERT_TRUE(Candidate);
	EXPECT_NE(Baseline.CanonicalBytes, Candidate.CanonicalBytes);
	EXPECT_EQ(Baseline.Layout.Fields, Candidate.Layout.Fields);
	const auto BaselineSource = GenerateMaterialProgramSlang(Baseline.IR, Baseline.Layout);
	const auto CandidateSource = GenerateMaterialProgramSlang(Candidate.IR, Candidate.Layout);
	ASSERT_TRUE(BaselineSource);
	ASSERT_TRUE(CandidateSource);
	EXPECT_NE(BaselineSource.Source, CandidateSource.Source);
	EXPECT_NE(CandidateSource.Source.find("return EvaluateMaterialSurface(result)"), std::string::npos);
	ASSERT_EQ(Baseline.Layout.Fields.size(), 36u);
	const auto ArtifactRoot = Testing::GetTestWorkDirectory() / "MaterialAuthoringBaseline";
	std::filesystem::create_directories(ArtifactRoot);
	ASSERT_TRUE(FFileHelper::SaveArrayToFile(Baseline.CanonicalBytes, ArtifactRoot / "canonical-ir.bin"));
	ASSERT_TRUE(FFileHelper::SaveArrayToFile(std::as_bytes(std::span(BaselineSource.Source)),
		ArtifactRoot / "generated.slang"));
	RecordProperty("BaselineExpressionCount", static_cast<int>(Baseline.IR.Nodes.size()));
	RecordProperty("BaselineParameterCount", static_cast<int>(Baseline.Layout.Fields.size()));

	// A nonidentity override on one map must never become a shared UV default.
	auto* Parent = NewObject<DMaterialInstanceConstant>();
	auto* Child = NewObject<DMaterialInstanceConstant>();
	ASSERT_TRUE(Parent->SetParentEditorOnly(Frozen));
	ASSERT_TRUE(Child->SetParentEditorOnly(Parent));
	using Kind = Durin::AssetForge::Builtins::MaterialParameters::EMaterialBuiltinParameterKind;
	for (uint32 Index = 0; Index < 8; ++Index)
	{
		const auto Role = Durin::AssetForge::Builtins::MaterialParameters::PBRMaterialProperties.at(Index);
		for (const auto ParameterKind : {Kind::UVChannel, Kind::UVScale, Kind::UVOffset, Kind::UVRotation})
		{
			const auto Id = Durin::AssetForge::Builtins::GetMaterialSurfaceParameterId(Role, ParameterKind);
			const auto* Definition = Frozen->FindParameterDefinition(Id);
			ASSERT_NE(Definition, nullptr);
			const auto Value = ParameterKind == Kind::UVScale || ParameterKind == Kind::UVOffset
				? FMaterialParameterValue::MakeVector4({1.25f + Index, -.125f * Index, 0, 0})
				: FMaterialParameterValue::MakeScalar(ParameterKind == Kind::UVChannel
					? static_cast<float>(Index % 4) : .2f * (Index + 1));
			ASSERT_TRUE(Parent->SetParameterValueByInfo(Definition->GetParameterInfo(), Value));
			FResolvedMaterialParameter Resolved;
			ASSERT_TRUE(Child->ResolveParameterValueByInfo(Definition->GetParameterInfo(), Resolved));
			EXPECT_EQ(Resolved.Value, Value);
			EXPECT_FALSE(Child->IsParameterValueOrphanByInfo(Definition->GetParameterInfo()));
		}
	}
	// Switching to the new recipe must preserve inherited values by GUID.
	ASSERT_TRUE(Parent->SetParentEditorOnly(Current));
	Parent->VisitLocalParameterOverrides([&](const auto& Info, const FGuid& Id, const FMaterialParameterValue& Value) {
		FResolvedMaterialParameter Resolved;
		ASSERT_TRUE(Child->ResolveParameterValueByInfo(Info, Resolved));
		EXPECT_EQ(Resolved.Value, Value);
		EXPECT_FALSE(Parent->IsParameterValueOrphanByInfo(Info));
	});
	MarkAsGarbage(Child);
	MarkAsGarbage(Parent);
	MarkAsGarbage(Current);
	CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialFunctionTests, LiteralDefaultsMatchExplicitConstantsAndValidateTypes)
{
	using namespace Durin;
	InitializeDObjectSystem();
	auto* Constant = NewObject<DMaterialExpressionScalarConstant>();
	auto* Product = NewObject<DMaterialExpressionMultiply>();
	auto* Value = NewObject<DMaterialExpressionScalarConstant>();
	Constant->Id = FGuid::NewGuid(); Constant->Value = .5f;
	Product->Id = FGuid::NewGuid(); Product->A = {Constant}; Product->ConstB = .25f;
	Value->Id = FGuid::NewGuid(); Value->Value = .25f;
	std::vector<DMaterialExpression*> Expressions{Constant, Product};
	FMaterialRootInputs Outputs;
	Outputs.Get(EMaterialProperty::MP_Roughness) = {Product};
	const auto Baseline = NormalizeTypedExpressions(Expressions, Outputs);
	ASSERT_TRUE(Baseline);
	EXPECT_TRUE(Baseline.ActiveParameters.empty());
	Expressions.push_back(Value);
	Product->B = {Value}; Product->ConstB = 1.f;
	const auto Expanded = NormalizeTypedExpressions(Expressions, Outputs);
	ASSERT_TRUE(Expanded);
	EXPECT_EQ(Baseline.CanonicalBytes, Expanded.CanonicalBytes);
	EXPECT_EQ(Baseline.Layout, Expanded.Layout);
	Product->B = {}; Product->ConstB = std::numeric_limits<float>::infinity();
	EXPECT_FALSE(NormalizeTypedExpressions(Expressions, Outputs));
	for (auto* Expression : Expressions) MarkAsGarbage(Expression);
	CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialFunctionTests, SamplingDefaultsToMeshUV0AndAcceptsSharedFloat2)
{
	using namespace Durin;
	InitializeDObjectSystem();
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
	const auto Implicit = NormalizeTypedExpressions(Expressions, Outputs);
	ASSERT_TRUE(Implicit);
	EXPECT_EQ(std::ranges::count_if(Implicit.IR.Nodes, [](const auto& Node) { return MIR::Matches(Node.Instruction, MIR::EExternal::UVChannel); }), 2);
	EXPECT_EQ(std::ranges::count_if(Implicit.IR.Nodes, [](const auto& Node) { return MIR::Matches(Node.Instruction, MIR::EOperator::Multiply); }), 0);
	FMaterialRootInputs SingleOutput;
	SingleOutput.Get(EMaterialProperty::MP_BaseColor) = {Owner, 1};
	const auto ImplicitSingle = NormalizeTypedExpressions(Expressions, SingleOutput);
	ASSERT_TRUE(ImplicitSingle);
	Owner->UV = Sample->UV = {UV};
	const auto Explicit = NormalizeTypedExpressions(Expressions, Outputs);
	ASSERT_TRUE(Explicit);
	EXPECT_EQ(std::ranges::count_if(Explicit.IR.Nodes, [](const auto& Node) { return MIR::Matches(Node.Instruction, MIR::EExternal::UVChannel); }), 1);
	const auto ExplicitSingle = NormalizeTypedExpressions(Expressions, SingleOutput);
	ASSERT_TRUE(ExplicitSingle);
	EXPECT_EQ(ImplicitSingle.CanonicalBytes, ExplicitSingle.CanonicalBytes);
	UV->Channel.SetConstant({1});
	const auto ChannelOne = NormalizeTypedExpressions(Expressions, Outputs);
	ASSERT_TRUE(ChannelOne);
	EXPECT_NE(Implicit.CanonicalBytes, ChannelOne.CanonicalBytes);
	Owner->UV = Sample->UV = {Constant};
	const auto Fixed = NormalizeTypedExpressions(Expressions, Outputs);
	ASSERT_TRUE(Fixed);
	EXPECT_EQ(std::ranges::count_if(Fixed.IR.Nodes, [](const auto& Node) { return MIR::Matches(Node.Instruction, MIR::EExternal::UVChannel); }), 0);
	Owner->UV = {WrongType};
	EXPECT_FALSE(NormalizeTypedExpressions(Expressions, Outputs));
	Owner->UV = {Constant}; Sample->UV = {WrongType};
	EXPECT_FALSE(NormalizeTypedExpressions(Expressions, Outputs));
	for (auto* Expression : Expressions) MarkAsGarbage(Expression);
	CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialFunctionTests, CompactSamplingSharesFetchAndPreservesUVParameterReachability)
{
	using namespace Durin;
	InitializeDObjectSystem();
	auto* Sample = NewObject<DMaterialExpressionTextureSampleParameter2D>();
	auto* Channel = NewObject<DMaterialExpressionScalarParameter>();
	auto* UV = NewObject<DMaterialExpressionTextureCoordinates>();
	auto* Coordinates = NewObject<DMaterialExpressionVector2Constant>();
	auto* Texture = NewObject<DMaterialExpressionTextureParameter>();
	auto* ExplicitSample = NewObject<DMaterialExpressionTextureSample2D>();
	Sample->Id = FGuid::NewGuid(); Sample->Metadata = {.Id = FGuid::NewGuid(), .Name = "Texture"};
	Channel->Id = FGuid::NewGuid(); Channel->Metadata = {.Id = FGuid::NewGuid(), .Name = "Channel"};
	UV->Id = FGuid::NewGuid(); UV->Channel = {Channel}; Sample->UV = {UV};
	Coordinates->Id = FGuid::NewGuid(); Coordinates->Value = FVector2{.25f, .75f};
	Texture->Id = FGuid::NewGuid(); Texture->Metadata = Sample->Metadata;
	ExplicitSample->Id = Sample->Id; ExplicitSample->Texture = {Texture}; ExplicitSample->UV = {UV};
	std::vector<DMaterialExpression*> Expressions{Sample, Channel, UV};
	FMaterialRootInputs Outputs;
	Outputs.Get(EMaterialProperty::MP_BaseColor) = {Sample, 1}; Outputs.Get(EMaterialProperty::MP_Roughness) = {Sample, 3}; Outputs.Get(EMaterialProperty::MP_Metallic) = {Sample, 4};
	const auto Baseline = NormalizeTypedExpressions(Expressions, Outputs);
	ASSERT_TRUE(Baseline);
	EXPECT_EQ(std::ranges::count_if(Baseline.IR.Nodes, [](const auto& Node) { return MIR::Matches(Node.Instruction, MIR::ETexture::TextureSample2D); }), 1);
	EXPECT_EQ(Baseline.ActiveParameters.size(), 2u);
	EXPECT_TRUE(GenerateMaterialProgramSlang(Baseline.IR, Baseline.Layout));
	const std::array<DMaterialExpression*, 4> Explicit{Texture, ExplicitSample, Channel, UV};
	auto ExplicitOutputs = Outputs;
	for (const auto& Field : FMaterialAttributeDefinitionMap::GetDefinitions())
		if (auto& Link = ExplicitOutputs.Get(Field.Property).Connection; Link.Expression == Sample) Link.Expression = ExplicitSample;
	const auto Expanded = NormalizeTypedExpressions(Explicit, ExplicitOutputs);
	ASSERT_TRUE(Expanded);
	EXPECT_EQ(Baseline.CanonicalBytes, Expanded.CanonicalBytes);
	EXPECT_EQ(Baseline.Layout, Expanded.Layout);
	Expressions.push_back(Coordinates); Sample->UV = {Coordinates};
	const auto Connected = NormalizeTypedExpressions(Expressions, Outputs);
	ASSERT_TRUE(Connected);
	EXPECT_EQ(Connected.ActiveParameters.size(), 1u);
	Sample->UV = {UV};
	EXPECT_EQ(NormalizeTypedExpressions(Expressions, Outputs).CanonicalBytes, Baseline.CanonicalBytes);
	Outputs.Get(EMaterialProperty::MP_Metallic).Connection.OutputIndex = 7;
	EXPECT_FALSE(NormalizeTypedExpressions(Expressions, Outputs));
	for (auto* Expression : Expressions) MarkAsGarbage(Expression);
	MarkAsGarbage(Texture); MarkAsGarbage(ExplicitSample);
	CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialFunctionTests, NormalRGBDecodesOnceAndRejectsRetiredSelectors)
{
	using namespace Durin;
	InitializeDObjectSystem();
	auto* Sample = NewObject<DMaterialExpressionTextureSampleParameter2D>();
	Sample->Id = FGuid::NewGuid();
	Sample->Metadata = {.Id = FGuid::NewGuid(), .Name = "NormalTexture"};
	Sample->TextureUsage = ETextureUsage::Normal;
	std::vector<DMaterialExpression*> Expressions{Sample};
	FMaterialRootInputs Outputs;
	Outputs.Get(EMaterialProperty::MP_Normal) = {Sample, 1}; Outputs.Get(EMaterialProperty::MP_Roughness) = {Sample, 3};
	const auto Normalized = NormalizeTypedExpressions(Expressions, Outputs);
	ASSERT_TRUE(Normalized);
	EXPECT_EQ(std::ranges::count_if(Normalized.IR.Nodes, [](const auto& Node) { return MIR::Matches(Node.Instruction, MIR::ETexture::TextureSample2D); }), 1);
	EXPECT_EQ(std::ranges::count_if(Normalized.IR.Nodes, [](const auto& Node) { return MIR::Matches(Node.Instruction, MIR::EOperator::DecodeNormalRG); }), 1);
	EXPECT_EQ(std::ranges::count_if(Normalized.IR.Nodes, [](const auto& Node) { return MIR::Matches(Node.Instruction, MIR::EOperator::BlendNormalsRNM); }), 0);
	auto* Separate = NewObject<DMaterialExpressionTextureSample2D>();
	Separate->Id = FGuid::NewGuid(); Separate->Texture = {Sample, 7};
	Expressions.push_back(Separate); Outputs.Get(EMaterialProperty::MP_Normal) = {Separate, 1};
	Outputs.Get(EMaterialProperty::MP_Roughness) = {Separate, 3};
	const auto SeparateRGB = NormalizeTypedExpressions(Expressions, Outputs);
	ASSERT_TRUE(SeparateRGB);
	EXPECT_EQ(SeparateRGB.CanonicalBytes, Normalized.CanonicalBytes);
	for (const uint8 Index : {6, 7, 8, 9})
	{
		Outputs.Get(EMaterialProperty::MP_Normal) = {Separate, Index};
		EXPECT_FALSE(NormalizeTypedExpressions(Expressions, Outputs));
	}
	Expressions.pop_back(); MarkAsGarbage(Separate);
	Outputs.Get(EMaterialProperty::MP_Roughness) = {Sample, 3};
	Sample->TextureUsage = ETextureUsage::Color; Outputs.Get(EMaterialProperty::MP_Normal) = {Sample, 1};
	const auto ColorRGB = NormalizeTypedExpressions(Expressions, Outputs);
	ASSERT_TRUE(ColorRGB);
	EXPECT_FALSE(std::ranges::any_of(ColorRGB.IR.Nodes, [](const auto& Node) {
		return MIR::Matches(Node.Instruction, MIR::EOperator::DecodeNormalRG);
	}));
	Sample->TextureUsage = ETextureUsage::Normal;
	for (const uint8 Index : {6, 8, 9})
	{
		Outputs.Get(EMaterialProperty::MP_Normal) = {Sample, Index};
		EXPECT_FALSE(NormalizeTypedExpressions(Expressions, Outputs));
	}
	for (auto* Expression : Expressions) MarkAsGarbage(Expression);
	CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialFunctionTests, ResourceOutputSkipsOwnerUVAndPreservesIndependentSamples)
{
	using namespace Durin;
	InitializeDObjectSystem();
	FScopedOfflinePreparation Offline;
	auto* Material = NewObject<DMaterial>(Durin::GetTransientPackage(), "ResourceFanOut");
	auto* Texture = NewObject<DTexture2D>();
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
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
	ASSERT_TRUE(Material->SetMaterialExpressions(std::array<DMaterialExpression*, 7>{Channel.Get(), Coordinates.Get(), Owner.Get(), UV1.Get(), UV2.Get(), Sample1.Get(), Sample2.Get()}, Outputs));
	EXPECT_EQ(Material->GetParameterDefinitions().size(), 2u);
	auto SnapshotCapture = SnapshotMaterialCompilerInput(*Material, {.CompilerIdentity = "ResourceFanOut"});
	ASSERT_TRUE(SnapshotCapture);
	auto& Snapshot = SnapshotCapture.Snapshot->Input;
	EXPECT_TRUE(std::ranges::any_of(Snapshot.Parameters, [&](const auto& Declaration) {
		return Declaration.Id == Owner->Metadata.Name.ToString() && Declaration.Type == EMaterialParameterType::Texture;
	}));
	for (const auto& Node : Snapshot.IR.Nodes) EXPECT_TRUE(Node.HasValidInstruction());
	const auto Normalized = MIR::Normalize(Snapshot);
	ASSERT_TRUE(Normalized) << (Normalized.Diagnostics.empty() ? "" : Normalized.Diagnostics.front().Message);
	ASSERT_EQ(Normalized.ActiveParameters.size(), 1u);
	EXPECT_EQ(Normalized.ActiveParameters.front().Id, Owner->Metadata.Name.ToString());
	EXPECT_EQ(std::ranges::count_if(Normalized.IR.Nodes, [](const auto& Node) { return MIR::Matches(Node.Instruction, MIR::ETexture::TextureSample2D); }), 2);
	EXPECT_EQ(std::ranges::count_if(Normalized.IR.Nodes, [](const auto& Node) { return MIR::Matches(Node.Instruction, MIR::EExternal::UVChannel); }), 0);
	EXPECT_EQ(Normalized.Layout.ResourceFieldCount, 1u);
	MarkAsGarbage(Material); MarkAsGarbage(Texture); CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialFunctionTests, InlineCallBindingsRespectFunctionDefaultsAndRootOwnership)
{
	using namespace Durin;
	InitializeDObjectSystem();
	auto* Function = NewObject<DMaterialFunction>();
	const auto In = FunctionPort(1, EMaterialProgramValueType::Float, "Value");
	const auto Out = FunctionPort(2, EMaterialProgramValueType::Float, "Result");
	FMaterialFunctionSignature Signature;
	Signature.Inputs = {In};
	Signature.Inputs[0].Default = {.Kind = EMaterialFunctionDefaultKind::Numeric, .Numeric = {.X = .75f}};
	Signature.Outputs = {Out};
	auto* Input = NewObject<DMaterialExpressionFunctionInput>();
	auto* Output = NewObject<DMaterialExpressionFunctionOutput>();
	Input->Id = FGuid::NewGuid(); Input->Port.Id = In.Id;
	Output->Id = FGuid::NewGuid(); Output->Port.Id = Out.Id; Output->Source = {Input};
	std::vector<DMaterialExpression*> Body{Input, Output};
	ASSERT_TRUE(Function->SetFunctionExpressions(Durin::Testing::WithFunctionPorts(Signature, Body)));
	auto* Call = NewObject<DMaterialExpressionFunctionCall>();
	Call->Id = FGuid::NewGuid(); Call->Function = Function;
	Call->FunctionInputs = {{In.Id, In.Type, {}, {.25f}}}; Call->FunctionOutputs = {{Out.Id, Out.Type}};
	const std::array<DMaterialExpression*, 1> Expressions{Call};
	FMaterialRootInputs Outputs;
	Outputs.Get(EMaterialProperty::MP_Roughness) = {Call, 0, Out.Id};
	const auto Bound = NormalizeTypedExpressions(Expressions, Outputs);
	ASSERT_TRUE(Bound);
	ASSERT_EQ(Bound.IR.Nodes.size(), 1u);
	EXPECT_EQ(Bound.IR.Nodes[0].GetLiteral().X, .25f);
	Call->FunctionInputs[0].InputDefault.clear();
	const auto Defaulted = NormalizeTypedExpressions(Expressions, Outputs);
	ASSERT_TRUE(Defaulted);
	EXPECT_EQ(Defaulted.IR.Nodes[0].GetLiteral().X, .75f);
	Signature.Inputs[0].bRequired = true; Signature.Inputs[0].Default = {};
	ASSERT_TRUE(Function->SetFunctionExpressions(Durin::Testing::WithFunctionPorts(Signature, Body)));
	EXPECT_FALSE(NormalizeTypedExpressions(Expressions, Outputs));
	auto* Forbidden = NewObject<DMaterialExpressionScalarParameter>();
	Forbidden->Id = FGuid::NewGuid();
	Forbidden->Metadata = {.Id = FGuid::NewGuid(), .Name = "ForbiddenOwner"};
	Body.push_back(Forbidden);
	EXPECT_FALSE(Function->SetFunctionExpressions(Durin::Testing::WithFunctionPorts(Signature, Body)));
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

TEST(FMaterialFunctionTests, GraphValidationRejectsCyclesParametersAndInvalidTerminals)
{
	using namespace Durin;
	InitializeDObjectSystem();
	TStrongObjectPtr<DMaterialFunction> Function(NewObject<DMaterialFunction>());
	auto Graph = CaptureFunctionExpressions(*Function);
	ASSERT_TRUE(Graph.Validate());
	Cast<DMaterialExpressionFunctionOutput>(Graph.Expressions.back().Get())->Port.Id = {};
	EXPECT_FALSE(Graph.Validate());
	Graph = CaptureFunctionExpressions(*Function);
	auto Parameter = Testing::MakeGraphExpression<DMaterialExpressionScalarParameter>();
	Parameter->Metadata.Id = FGuid::NewGuid(); Parameter->Metadata.Name = "ForbiddenRootParameter";
	Graph.Expressions.emplace_back(Parameter.Get());
	EXPECT_FALSE(Graph.Validate());
	Graph = CaptureFunctionExpressions(*Function);
	Cast<DMaterialExpressionFunctionOutput>(Graph.Expressions.back().Get())->Source.OutputIndex = 1;
	EXPECT_FALSE(Graph.Validate());
	Graph = CaptureFunctionExpressions(*Function);
	Graph.Expressions.emplace_back(Graph.Expressions.back().Get());
	EXPECT_FALSE(Graph.Validate());
	Graph = CaptureFunctionExpressions(*Function);
	auto Cycle = Testing::MakeGraphExpression<DMaterialExpressionAdd>({9, 8, 7, 6});
	Cycle->A = {Cycle.Get()}; Cycle->B = {Cycle.Get()};
	Graph.Expressions.emplace_back(Cycle.Get());
	EXPECT_FALSE(Graph.Validate());
}

TEST(FMaterialFunctionTests, CallBindingsUseGuidAndDiagnoseRemovedRetypedOrRequiredPorts)
{
	using namespace Durin;
	InitializeDObjectSystem();
	FMaterialFunctionSignature Signature;
	Signature.Inputs = {FunctionPort(1, EMaterialProgramValueType::Float, "Factor"),
		FunctionPort(2, EMaterialProgramValueType::Texture2D, "Map")};
	Signature.Inputs[0].bRequired = true;
	Signature.Inputs[1].Default.Kind = EMaterialFunctionDefaultKind::Texture;
	Signature.Outputs = {FunctionPort(3, EMaterialProgramValueType::MaterialAttributes, "Surface"),
		FunctionPort(4, EMaterialProgramValueType::Float, "Value")};
	auto Call = Testing::MakeGraphExpression<DMaterialExpressionFunctionCall>({4, 3, 2, 1});
	Call->FunctionInputs = {{Signature.Inputs[0].Id, EMaterialProgramValueType::Float, {NewObject<DMaterialExpressionScalarConstant>()}}};
	Call->FunctionOutputs = {{Signature.Outputs[0].Id, EMaterialProgramValueType::MaterialAttributes}};
	ASSERT_TRUE(ValidateMaterialFunctionCallSignature(*Call, Signature));
	std::ranges::reverse(Signature.Inputs);
	std::ranges::reverse(Signature.Outputs);
	Signature.Inputs[1].Name = "RenamedFactor";
	ASSERT_TRUE(ValidateMaterialFunctionCallSignature(*Call, Signature));
	Signature.Outputs[1].Type = EMaterialProgramValueType::Float3;
	const auto Retyped = ValidateMaterialFunctionCallSignature(*Call, Signature);
	EXPECT_FALSE(Retyped);
	ASSERT_FALSE(Retyped.Diagnostics.empty());
	EXPECT_EQ(Retyped.Diagnostics[0].NodeId, Call->Id);
	EXPECT_EQ(Retyped.Diagnostics[0].PortId, Call->FunctionOutputs[0].OutputId);
	Signature.Outputs.pop_back();
	EXPECT_FALSE(ValidateMaterialFunctionCallSignature(*Call, Signature));
	Call->FunctionOutputs.clear();
	Call->FunctionInputs.clear();
	EXPECT_FALSE(ValidateMaterialFunctionCallSignature(*Call, Signature));
}

TEST(FMaterialFunctionTests, CallRefreshRemapsOutputIndicesAndReplacementMatchesNames)
{
	using namespace Durin;
	InitializeDObjectSystem();
	TStrongObjectPtr<DMaterialFunction> First(NewObject<DMaterialFunction>());
	TStrongObjectPtr<DMaterialFunction> Second(NewObject<DMaterialFunction>());
	TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
	auto Graph = CaptureFunctionExpressions(*First);
	const auto Original = Graph.Signature.Outputs.front();
	auto Extra = Testing::MakeGraphExpression<DMaterialExpressionFunctionOutput>();
	Extra->Port = Original;
	Extra->Port.Id = FGuid::NewGuid();
	Extra->Port.Name = "Other";
	Extra->Port.DisplayOrder = 1;
	Extra->Source = {Graph.Expressions.front().Get()};
	Graph.Signature.Outputs.push_back(Extra->Port);
	Graph.Expressions.emplace_back(Extra.Get());
	ASSERT_TRUE(Graph.Apply(*First));
	auto Source = Testing::MakeGraphExpression<DMaterialExpressionMakeMaterialAttributes>();
	auto Draft = Testing::MakeGraphExpression<DMaterialExpressionFunctionCall>();
	ASSERT_TRUE(Draft->SetMaterialFunction(First.Get()));
	Draft->FunctionInputs.front().Input = {Source.Get()};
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
	Graph.Signature.Outputs.front().DisplayOrder = 2;
	Graph.Signature.Outputs.front().Name = "Renamed";
	ASSERT_TRUE(Graph.Apply(*First));
	ASSERT_EQ(Link.Expression.Get(), Call);
	EXPECT_EQ(Link.OutputIndex, 1);
	EXPECT_EQ(Link.GetOutputId(), Original.Id);
	EXPECT_FALSE(Call->UpdateFromFunctionResource());

	auto Replacement = CaptureFunctionExpressions(*Second);
	auto* NewInput = Cast<DMaterialExpressionFunctionInput>(Replacement.Expressions.front().Get());
	ASSERT_TRUE(NewInput);
	NewInput->Port.Id = FGuid::NewGuid();
	Replacement.Signature.Inputs = {NewInput->Port};
	auto* NewOutput = Cast<DMaterialExpressionFunctionOutput>(Replacement.Expressions.back().Get());
	ASSERT_TRUE(NewOutput);
	NewOutput->Port.Id = FGuid::NewGuid();
	NewOutput->Port.Name = "Renamed";
	Replacement.Signature.Outputs = {NewOutput->Port};
	ASSERT_TRUE(Replacement.Apply(*Second));
	ASSERT_TRUE(Call->SetMaterialFunction(Second.Get()));
	ASSERT_EQ(Call->FunctionInputs.size(), 1u);
	EXPECT_EQ(Call->FunctionInputs.front().InputId, NewInput->Port.Id);
	EXPECT_EQ(Call->FunctionInputs.front().Input.GetExpressionId(), Source->Id);
	EXPECT_EQ(Link.OutputIndex, 0);
	EXPECT_EQ(Link.GetOutputId(), NewOutput->Port.Id);
	EXPECT_FALSE(Call->SetMaterialFunction(nullptr));
	EXPECT_FALSE(Link.IsConnected());
	EXPECT_TRUE(Call->FunctionOutputs.empty());
}

TEST(FMaterialFunctionTests, BaseTypedCallsRoundTripAndSnapshotsDoNotRetainOwners)
{
	using namespace Durin;
	InitializeDObjectSystem();
	const auto Root = Testing::CreateTestFixtureDirectory("MaterialFunctionAssets");
	const std::array Mounts{FMountPoint{.VirtualRoot = "/FunctionTests/", .Owner = EMountOwner::Test,
		.Root = Root, .bAutoScan = true, .bContentWritable = true}};
	Testing::FScopedMountRegistryFixture Registry(Mounts);
	ASSERT_TRUE(Registry.IsValid()) << Registry.GetError();
	ASSERT_TRUE(RefreshAssetRegistry());
	FPackagePath CalleePath, CallerPath, AbstractPath;
	ASSERT_TRUE(FPackagePath::TryCreate("/FunctionTests/Callee", CalleePath));
	ASSERT_TRUE(FPackagePath::TryCreate("/FunctionTests/Caller", CallerPath));
	ASSERT_TRUE(FPackagePath::TryCreate("/FunctionTests/Abstract", AbstractPath));
	EXPECT_FALSE(([&] { Durin::FScopedFeedbackContext Scope(Durin::FFeedbackContext::Get()); const auto& PackagePath = AbstractPath; const auto Text = PackagePath.ToString(); return Durin::IAssetTools::Get().CreateAsset((AbstractPath).GetPackageName(), Text.substr(0, Text.find_last_of('/')), DMaterialFunctionInterface::StaticClass(), nullptr); }()));
	DMaterialFunction* Callee = nullptr;
	DMaterialFunction* Caller = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(CalleePath, Callee));
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(CallerPath, Caller));
	DMaterialFunctionInterface* Interface = Callee;
	ASSERT_TRUE(Interface->GetFunctionDependencies().empty());
	const auto OutputId = Interface->GetFunctionSignature().Outputs[0].Id;
	const FGuid CallId{0x341558ff, 1, 2, 3};
	auto Graph = CaptureFunctionExpressions(*Caller);
	auto Call = Testing::MakeGraphExpression<DMaterialExpressionFunctionCall>(CallId);
	Call->Function = Interface; Call->FunctionOutputs = {{OutputId, EMaterialProgramValueType::MaterialAttributes}};
	const FGuid GetId{0x341558ff, 1, 2, 4}, SetId{0x341558ff, 1, 2, 5};
	auto Get = Testing::MakeGraphExpression<DMaterialExpressionGetMaterialAttributes>(GetId);
	Get->Surface = {Call.Get(), 0, OutputId};
	Get->AttributeIDs = {FMaterialAttributeDefinitionMap::GetID(EMaterialProperty::MP_Metallic)};
	auto Set = Testing::MakeGraphExpression<DMaterialExpressionSetMaterialAttributes>(SetId);
	Set->Surface = {Call.Get(), 0, OutputId};
	Set->Attributes = {{EMaterialProperty::MP_Metallic, {Get.Get(), static_cast<uint8>(EMaterialProperty::MP_Metallic)}}};
	Cast<DMaterialExpressionFunctionOutput>(Graph.Expressions[1].Get())->Source = {Set.Get()};
	Graph.Expressions.emplace_back(Call.Get()); Graph.Expressions.emplace_back(Get.Get()); Graph.Expressions.emplace_back(Set.Get());
	ASSERT_TRUE(Graph.Apply(*Caller));
	const auto Capture = [](DMaterialFunction& Function) {
		auto* Call = NewObject<DMaterialExpressionFunctionCall>();
		Call->Id = {0x341558ff, 9, 9, 9}; Call->Function = &Function;
		const auto& Output = Function.GetFunctionSignature().Outputs[0];
		Call->FunctionOutputs = {{Output.Id, Output.Type}};
		const std::array<DMaterialExpression*, 1> Expressions{Call};
		FMaterialRootInputs Outputs;
		Outputs.Attributes = {Call, 0, Output.Id}; Outputs.bUseMaterialAttributes = true;
		auto Result = BuildTypedExpressions(Expressions, Outputs);
		MarkAsGarbage(Call);
		return Result;
	};
	const auto BeforeSignature = Caller->GetFunctionSignature();
	const auto Before = Capture(*Caller);
	ASSERT_TRUE(Before);
	const auto Revision = Caller->GetFunctionRevision();
	ASSERT_TRUE(Caller->SetFunctionPresentation({.Nodes = {{CallId, 140, 240}}}));
	EXPECT_EQ(Caller->GetFunctionRevision(), Revision);
	ASSERT_EQ(Caller->GetFunctionDependencies().size(), 1u);
	ASSERT_TRUE(SavePackage(Callee->GetPackage()));
	ASSERT_TRUE(SavePackage(Caller->GetPackage()));
	const auto CallerFile = FindPackageExact(CallerPath);
	ASSERT_TRUE(CallerFile);
	FAssetPackageInspection Inspection;
	ASSERT_TRUE(InspectAssetPackage(CallerFile->PhysicalPath, CallerPath, Inspection));
	std::vector<FAssetReferenceEdge> References;
	ASSERT_TRUE(ExtractAssetReferences(CallerPath, Inspection, References));
	ASSERT_EQ(References.size(), 1u);
	EXPECT_EQ(References[0].ExpectedClass, "Durin::DMaterialFunctionInterface");
	EXPECT_EQ(References[0].TargetPath.ToString(), Callee->GetObjectPath());
	Graph.Expressions.clear(); Call.Reset(); Get.Reset(); Set.Reset();
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(CallerPath));
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(CalleePath));
	CollectGarbage(Durin::EObjectFlags::Standalone);
	Caller = nullptr;
	{
		std::optional<Durin::UnifiedError::FError> LoadedValueError;
		auto LoadedValue = LoadObject<DMaterialFunction>(Testing::MakePackageLeafAssetObjectPathForTests(CallerPath), nullptr, &LoadedValueError);
		Caller = LoadedValue;
		ASSERT_TRUE(LoadedValue);
	}
	const auto After = Capture(*Caller);
	ASSERT_TRUE(After);
	EXPECT_EQ(Before.IR, After.IR);
	EXPECT_EQ(Before.Parameters, After.Parameters);
	ASSERT_EQ(Before.Sources.size(), After.Sources.size());
	for (size_t Index = 0; Index < Before.Sources.size(); ++Index)
	{
		const auto& A = Before.Sources[Index]; const auto& B = After.Sources[Index];
		EXPECT_EQ(std::tie(A.ExpressionIndex, A.NodeId, A.PortId, A.FunctionAssetPath, A.CallPath, A.InputIndex, A.UVFieldIndex),
			std::tie(B.ExpressionIndex, B.NodeId, B.PortId, B.FunctionAssetPath, B.CallPath, B.InputIndex, B.UVFieldIndex));
	}
	EXPECT_EQ(BeforeSignature, Caller->GetFunctionSignature());
	std::vector<FMaterialFunctionOutputBinding> CapturedCallOutputs;
	for (const auto& Expression : Caller->GetExpressionCollection().Expressions)
		if (const auto* Call = Cast<DMaterialExpressionFunctionCall>(Expression.Get())) CapturedCallOutputs = Call->FunctionOutputs;
	EXPECT_EQ(Caller->GetFunctionPresentation().Nodes.size(), 1u);
	ASSERT_EQ(Caller->GetFunctionDependencies().size(), 1u);
	EXPECT_EQ(Caller->GetFunctionDependencies()[0]->GetFunctionSignature().Outputs[0].Id, OutputId);
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(CallerPath));
	Callee = LoadObject<DMaterialFunction>(Testing::MakePackageLeafAssetObjectPathForTests(CalleePath));
	ASSERT_TRUE(Callee);
	// Only the callee is resident when its new output takes the saved call's slot zero.
	auto Revised = CaptureFunctionExpressions(*Callee);
	auto Earlier = Testing::MakeGraphExpression<DMaterialExpressionFunctionOutput>();
	Earlier->Port = Revised.Signature.Outputs.front();
	Earlier->Port.Id = FGuid::NewGuid();
	Earlier->Port.Name = "Earlier";
	Earlier->Port.DisplayOrder = -1;
	Earlier->Source = {Revised.Expressions.front().Get()};
	Revised.Expressions.emplace_back(Earlier.Get());
	Revised.Signature.Outputs.push_back(Earlier->Port);
	ASSERT_TRUE(Revised.Apply(*Callee));
	ASSERT_TRUE(SavePackage(Callee->GetPackage()));
	Caller = LoadObject<DMaterialFunction>(Testing::MakePackageLeafAssetObjectPathForTests(CallerPath));
	ASSERT_TRUE(Caller);
	auto* ReloadedGet = Cast<DMaterialExpressionGetMaterialAttributes>(
		FindMaterialExpression(Caller->GetExpressionCollection().Expressions, GetId));
	ASSERT_TRUE(ReloadedGet);
	EXPECT_EQ(ReloadedGet->Surface.OutputIndex, 1);
	EXPECT_EQ(ReloadedGet->Surface.GetOutputId(), OutputId);
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(CallerPath));
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(CalleePath));
	CollectGarbage(Durin::EObjectFlags::Standalone);
	ASSERT_EQ(CapturedCallOutputs.size(), 1u);
	EXPECT_EQ(CapturedCallOutputs[0].OutputId, OutputId);
}

TEST(FMaterialFunctionTests, DependencyStampsAreDetachedAndRejectRecursionAndMissingDependencies)
{
	using namespace Durin;
	InitializeDObjectSystem();
	auto* Caller = NewObject<DMaterialFunction>();
	auto* Callee = NewObject<DMaterialFunction>();
	ASSERT_NO_FATAL_FAILURE(AddFunctionCall(*Caller, *Callee));
	const std::array<DMaterialFunctionInterface*, 1> Roots{Caller};
	std::vector<FMaterialFunctionOwnerStamp> Closure;
	ASSERT_TRUE(ValidateMaterialFunctionDependencies(Roots, Closure));
	ASSERT_EQ(Closure.size(), 2u);
	const auto Original = Closure;
	auto Graph = CaptureFunctionExpressions(*Callee);
	Graph.Signature.Inputs[0].Default.Surface.Get(EMaterialProperty::MP_EmissiveColor).Literal.X = 2;
	ASSERT_TRUE(Graph.Apply(*Callee));
	std::vector<FMaterialFunctionOwnerStamp> Edited;
	ASSERT_TRUE(ValidateMaterialFunctionDependencies(Roots, Edited));
	EXPECT_NE(Original, Edited);
	EXPECT_EQ(Original, Closure);
	ASSERT_NO_FATAL_FAILURE(AddFunctionCall(*Callee, *Caller));
	const auto Recursive = ValidateMaterialFunctionDependencies(Roots, Closure);
	EXPECT_FALSE(Recursive);
	ASSERT_FALSE(Recursive.Diagnostics.empty());
	EXPECT_EQ(Recursive.Diagnostics[0].CallPath.size(), 2u);
	EXPECT_EQ(Closure, Original);
	Graph = CaptureFunctionExpressions(*Caller);
	for (const auto& Expression : Graph.Expressions)
		if (auto* Call = Cast<DMaterialExpressionFunctionCall>(Expression.Get())) Call->Function = nullptr;
	ASSERT_TRUE(Graph.Apply(*Caller));
	EXPECT_FALSE(ValidateMaterialFunctionDependencies(Roots, Closure));
	EXPECT_EQ(Closure, Original);
	MarkAsGarbage(Caller);
	MarkAsGarbage(Callee);
	CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialFunctionTests, ClosureBoundsIncludeRepeatedSharedSubtrees)
{
	using namespace Durin;
	InitializeDObjectSystem();
	std::vector<DMaterialFunction*> Chain;
	for (uint32 Index = 0; Index <= MaterialFunctionMaxCallDepth; ++Index)
		Chain.push_back(NewObject<DMaterialFunction>(Durin::GetTransientPackage(), FName(std::format("DepthFunction{}", Index))));
	for (size_t Index = 1; Index < Chain.size(); ++Index)
		ASSERT_NO_FATAL_FAILURE(AddFunctionCall(*Chain[Index], *Chain[Index - 1]));
	// The valid subtree is visited first so memoization must retain its depth.
	const std::array<DMaterialFunctionInterface*, 2> Roots{Chain[1], Chain.back()};
	std::vector<FMaterialFunctionOwnerStamp> Closure;
	const auto Result = ValidateMaterialFunctionDependencies(Roots, Closure);
	EXPECT_FALSE(Result);
	ASSERT_FALSE(Result.Diagnostics.empty());
	EXPECT_TRUE(Closure.empty());
	const std::array<DMaterialFunctionInterface*, 1> ValidRoots{Chain[MaterialFunctionMaxCallDepth - 1]};
	ASSERT_TRUE(ValidateMaterialFunctionDependencies(ValidRoots, Closure));
	EXPECT_EQ(Closure.size(), MaterialFunctionMaxCallDepth);
	const std::vector<DMaterialFunctionInterface*> RepeatedRoots(MaterialFunctionMaxDependencies + 1, Chain[0]);
	ASSERT_TRUE(ValidateMaterialFunctionDependencies(RepeatedRoots, Closure));
	EXPECT_EQ(Closure.size(), 1u);
	for (auto* Function : Chain) MarkAsGarbage(Function);
	CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialFunctionTests, ExpansionPreservesIndependentInputsMultipleOutputsAndEquivalentKeys)
{
	using namespace Durin;
	InitializeDObjectSystem();
	auto* Function = NewObject<DMaterialFunction>();
	FMaterialFunctionSignature Signature;
	Signature.Inputs = {FunctionPort(1, EMaterialProgramValueType::Float, "Value"),
		FunctionPort(2, EMaterialProgramValueType::Float, "Offset")};
	Signature.Inputs[0].bRequired = true;
	Signature.Inputs[1].Default = {.Kind = EMaterialFunctionDefaultKind::Numeric, .Numeric = {1}};
	Signature.Outputs = {FunctionPort(3, EMaterialProgramValueType::Float, "Sum"),
		FunctionPort(4, EMaterialProgramValueType::Float, "Original")};
	const FGuid ValueId{11, 1, 1, 1}, OffsetId{11, 1, 1, 2}, SumId{11, 1, 1, 3};
	auto* Value = NewObject<DMaterialExpressionFunctionInput>();
	auto* Offset = NewObject<DMaterialExpressionFunctionInput>();
	auto* Sum = NewObject<DMaterialExpressionAdd>();
	auto* SumOutput = NewObject<DMaterialExpressionFunctionOutput>();
	auto* OriginalOutput = NewObject<DMaterialExpressionFunctionOutput>();
	Value->Id = ValueId; Value->Port.Id = Signature.Inputs[0].Id;
	Offset->Id = OffsetId; Offset->Port.Id = Signature.Inputs[1].Id;
	Sum->Id = SumId; Sum->A = {Value}; Sum->B = {Offset};
	SumOutput->Id = FGuid::NewGuid(); SumOutput->Port.Id = Signature.Outputs[0].Id; SumOutput->Source = {Sum};
	OriginalOutput->Id = FGuid::NewGuid(); OriginalOutput->Port.Id = Signature.Outputs[1].Id; OriginalOutput->Source = {Value};
	std::vector<DMaterialExpression*> Body{Value, Offset, Sum, SumOutput, OriginalOutput};
	ASSERT_TRUE(Function->SetFunctionExpressions(Durin::Testing::WithFunctionPorts(Signature, Body)));
	const FGuid FirstValue{12, 1, 1, 1}, SecondValue{12, 1, 1, 2};
	const FGuid FirstCall{12, 1, 1, 3}, SecondCall{12, 1, 1, 4};
	std::vector<DMaterialExpression*> Expressions;
	for (const auto& Pair : {std::pair{FirstCall, FirstValue}, std::pair{SecondCall, SecondValue}})
	{
		auto* Constant = NewObject<DMaterialExpressionScalarConstant>();
		Constant->Id = Pair.second; Constant->Value = Pair.first == FirstCall ? 2.f : 9.f;
		auto* Call = NewObject<DMaterialExpressionFunctionCall>();
		Call->Id = Pair.first; Call->Function = Function;
		Call->FunctionInputs = {{Signature.Inputs[0].Id, EMaterialProgramValueType::Float, {Constant}}};
		Call->FunctionOutputs = {{Signature.Outputs[0].Id, EMaterialProgramValueType::Float},
			{Signature.Outputs[1].Id, EMaterialProgramValueType::Float}};
		Expressions.push_back(Constant); Expressions.push_back(Call);
	}
	FMaterialRootInputs Outputs;
	Outputs.Get(EMaterialProperty::MP_Metallic) = {Expressions[1], 0, Signature.Outputs[0].Id};
	Outputs.Get(EMaterialProperty::MP_Roughness) = {Expressions[3], 0, Signature.Outputs[0].Id};
	Outputs.Get(EMaterialProperty::MP_AmbientOcclusion) = {Expressions[1], 0, Signature.Outputs[1].Id};
	const auto Normalized = NormalizeTypedExpressions(Expressions, Outputs);
	ASSERT_TRUE(Normalized) << (Normalized.Diagnostics.empty() ? "" : Normalized.Diagnostics[0].Message);
	const auto& Metal = Normalized.IR.Nodes[Normalized.IR.GetAttribute(EMaterialProperty::MP_Metallic).ExpressionIndex];
	const auto& Rough = Normalized.IR.Nodes[Normalized.IR.GetAttribute(EMaterialProperty::MP_Roughness).ExpressionIndex];
	ASSERT_TRUE(MIR::Matches(Metal.GetInstruction(), MIR::FInstruction{MIR::FOperator{MIR::EOperator::Add}}));
	ASSERT_TRUE(MIR::Matches(Rough.GetInstruction(), MIR::FInstruction{MIR::FOperator{MIR::EOperator::Add}}));
	const auto HasConstant = [&](const MIR::FNode& Node, float Value) {
		return std::ranges::any_of(Node.Inputs, [&](uint32 Index) { return Normalized.IR.Nodes[Index].GetLiteral().X == Value; });
	};
	EXPECT_TRUE(HasConstant(Metal, 2));
	EXPECT_TRUE(HasConstant(Metal, 1));
	EXPECT_TRUE(HasConstant(Rough, 9));
	EXPECT_EQ(Normalized.IR.Nodes[Normalized.IR.GetAttribute(EMaterialProperty::MP_AmbientOcclusion).ExpressionIndex].GetLiteral().X, 2);
	EXPECT_TRUE(std::ranges::all_of(Normalized.IR.Nodes, [](const auto& Node) { return !std::holds_alternative<MIR::EAuthoring>(Node.Instruction); }));
	EXPECT_TRUE(std::ranges::any_of(Normalized.Sources, [&](const auto& Source) {
		return Source.NodeId == SumId && Source.FunctionAssetPath == Function->GetObjectPath()
			&& Source.CallPath == std::vector<FGuid>{FirstCall};
	}));
	std::ranges::reverse(Body);
	std::ranges::reverse(Signature.Inputs);
	Signature.Outputs[0].Name = "RenamedSum";
	ASSERT_TRUE(Function->SetFunctionExpressions(Durin::Testing::WithFunctionPorts(Signature, Body)));
	std::ranges::reverse(Expressions);
	const auto Reordered = NormalizeTypedExpressions(Expressions, Outputs);
	ASSERT_TRUE(Reordered);
	EXPECT_EQ(Normalized.CanonicalBytes, Reordered.CanonicalBytes);
	EXPECT_EQ(Normalized.Identity, Reordered.Identity);
	EXPECT_TRUE(GenerateMaterialProgramSlang(Normalized.IR, Normalized.Layout));
	for (auto* Expression : Body) MarkAsGarbage(Expression);
	for (auto* Expression : Expressions) MarkAsGarbage(Expression);
	MarkAsGarbage(Function);
	CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialFunctionTests, NestedPureMathPreservesCallPathAndGeneratedOperations)
{
	using namespace Durin;
	using Type = EMaterialProgramValueType;
	InitializeDObjectSystem();
	TStrongObjectPtr<DMaterialFunction> Leaf(NewObject<DMaterialFunction>());
	FMaterialFunctionSignature LeafSignature;
	LeafSignature.Inputs = {FunctionPort(101, Type::Float3, "Vector")};
	LeafSignature.Inputs[0].bRequired = true;
	LeafSignature.Inputs[0].Constraint.Mode = EMaterialFunctionValueConstraintMode::NonSpatial;
	LeafSignature.Outputs = {FunctionPort(102, Type::Float, "Length")};
	const FGuid LeafInputId = FGuid::NewGuid(), LengthId = FGuid::NewGuid();
	auto* LeafInput = NewObject<DMaterialExpressionFunctionInput>();
	auto* Length = NewObject<DMaterialExpressionLength>();
	auto* LeafOutput = NewObject<DMaterialExpressionFunctionOutput>();
	LeafInput->Id = LeafInputId; LeafInput->Port.Id = LeafSignature.Inputs[0].Id;
	Length->Id = LengthId; Length->Input = {LeafInput};
	LeafOutput->Id = FGuid::NewGuid(); LeafOutput->Port.Id = LeafSignature.Outputs[0].Id;
	LeafOutput->Source = {Length};
	std::vector<DMaterialExpression*> LeafBody{LeafInput, Length, LeafOutput};
	ASSERT_TRUE(Leaf->SetFunctionExpressions(Testing::WithFunctionPorts(LeafSignature, LeafBody)));

	TStrongObjectPtr<DMaterialFunction> Wrapper(NewObject<DMaterialFunction>());
	FMaterialFunctionSignature WrapperSignature;
	WrapperSignature.Inputs = {FunctionPort(103, Type::Float3, "Vector")};
	WrapperSignature.Inputs[0].bRequired = true;
	WrapperSignature.Inputs[0].Constraint.Mode = EMaterialFunctionValueConstraintMode::NonSpatial;
	WrapperSignature.Outputs = {FunctionPort(104, Type::Float, "SquaredLength")};
	const FGuid WrapperInputId = FGuid::NewGuid(), NestedCallId = FGuid::NewGuid();
	const FGuid ExponentId = FGuid::NewGuid(), PowerId = FGuid::NewGuid();
	auto* WrapperInput = NewObject<DMaterialExpressionFunctionInput>();
	auto* NestedCall = NewObject<DMaterialExpressionFunctionCall>();
	auto* Exponent = NewObject<DMaterialExpressionScalarConstant>();
	auto* Power = NewObject<DMaterialExpressionPow>();
	auto* WrapperOutput = NewObject<DMaterialExpressionFunctionOutput>();
	WrapperInput->Id = WrapperInputId; WrapperInput->Port.Id = WrapperSignature.Inputs[0].Id;
	NestedCall->Id = NestedCallId; NestedCall->Function = Leaf.Get();
	NestedCall->FunctionInputs = {{LeafSignature.Inputs[0].Id, Type::Float3, {WrapperInput}}};
	NestedCall->FunctionOutputs = {{LeafSignature.Outputs[0].Id, Type::Float}};
	Exponent->Id = ExponentId; Exponent->Value = 2;
	Power->Id = PowerId; Power->Base = FMaterialExpressionInput{
		NestedCall, 0, LeafSignature.Outputs[0].Id};
	Power->Exponent = {Exponent};
	WrapperOutput->Id = FGuid::NewGuid(); WrapperOutput->Port.Id = WrapperSignature.Outputs[0].Id;
	WrapperOutput->Source = {Power};
	std::vector<DMaterialExpression*> WrapperBody{
		WrapperInput, NestedCall, Exponent, Power, WrapperOutput};
	ASSERT_TRUE(Wrapper->SetFunctionExpressions(Testing::WithFunctionPorts(
		WrapperSignature, WrapperBody)));

	auto* Position = NewObject<DMaterialExpressionWorldPosition>();
	auto* Call = NewObject<DMaterialExpressionFunctionCall>();
	Position->Id = FGuid::NewGuid();
	Call->Id = FGuid::NewGuid(); Call->Function = Wrapper.Get();
	Call->FunctionInputs = {{WrapperSignature.Inputs[0].Id, Type::Float3, {Position}}};
	Call->FunctionOutputs = {{WrapperSignature.Outputs[0].Id, Type::Float}};
	std::vector<DMaterialExpression*> Expressions{Position, Call};
	FMaterialRootInputs Outputs;
	Outputs.Get(EMaterialProperty::MP_Roughness) = {Call, 0, WrapperSignature.Outputs[0].Id};
	const auto Normalized = NormalizeTypedExpressions(Expressions, Outputs);
	ASSERT_TRUE(Normalized) << (Normalized.Diagnostics.empty() ? ""
		: Normalized.Diagnostics.front().Message);
	const auto Generated = GenerateMaterialProgramSlang(Normalized.IR, Normalized.Layout);
	ASSERT_TRUE(Generated);
	EXPECT_NE(Generated.Source.find("length("), std::string::npos);
	EXPECT_NE(Generated.Source.find("<= 2.980233e-8f, 0.0f, pow("), std::string::npos);
	EXPECT_TRUE(std::ranges::any_of(Normalized.Sources, [&](const auto& Source) {
		return Source.NodeId == LengthId
			&& Source.CallPath == std::vector<FGuid>{Call->Id, NestedCallId};
	}));
}

TEST(FMaterialFunctionTests, ExpandedVertexInterpolatorPreservesStageBoundaryAndCallPath)
{
	using namespace Durin;
	using Type = EMaterialProgramValueType;
	InitializeDObjectSystem();
	TStrongObjectPtr<DMaterialFunction> Function(NewObject<DMaterialFunction>());
	FMaterialFunctionSignature Signature;
	Signature.Inputs = {FunctionPort(1, Type::Float, "Value")};
	Signature.Inputs[0].bRequired = true;
	Signature.Outputs = {FunctionPort(2, Type::Float, "Interpolated")};
	auto* Input = NewObject<DMaterialExpressionFunctionInput>();
	auto* Interpolator = NewObject<DMaterialExpressionVertexInterpolator>();
	auto* Output = NewObject<DMaterialExpressionFunctionOutput>();
	Input->Id = FGuid::NewGuid(); Input->Port.Id = Signature.Inputs[0].Id;
	Interpolator->Id = FGuid::NewGuid(); Interpolator->Input = {Input};
	Output->Id = FGuid::NewGuid(); Output->Port.Id = Signature.Outputs[0].Id;
	Output->Source = {Interpolator};
	std::vector<DMaterialExpression*> Body{Input, Interpolator, Output};
	ASSERT_TRUE(Function->SetFunctionExpressions(Testing::WithFunctionPorts(Signature, Body)));

	auto* Time = NewObject<DMaterialExpressionTime>();
	auto* Call = NewObject<DMaterialExpressionFunctionCall>();
	Time->Id = FGuid::NewGuid(); Call->Id = FGuid::NewGuid(); Call->Function = Function.Get();
	Call->FunctionInputs = {{Signature.Inputs[0].Id, Type::Float, {Time}}};
	Call->FunctionOutputs = {{Signature.Outputs[0].Id, Type::Float}};
	std::vector<DMaterialExpression*> Expressions{Time, Call};
	FMaterialRootInputs Outputs;
	Outputs.Get(EMaterialProperty::MP_Roughness) = {Call, 0, Signature.Outputs[0].Id};
	const auto Normalized = NormalizeTypedExpressions(Expressions, Outputs);
	ASSERT_TRUE(Normalized) << (Normalized.Diagnostics.empty() ? ""
		: Normalized.Diagnostics.front().Message);
	const auto Generated = GenerateMaterialProgramSlang(Normalized.IR, Normalized.Layout);
	ASSERT_TRUE(Generated);
	EXPECT_NE(Generated.Source.find("interpolator0"), std::string::npos);
	EXPECT_TRUE(std::ranges::any_of(Normalized.Sources, [&](const auto& Source) {
		return Source.NodeId == Interpolator->Id && Source.CallPath == std::vector<FGuid>{Call->Id};
	}));
}

TEST(FMaterialFunctionTests, NestedTextureDefaultsYieldToConnectedRootResource)
{
	using namespace Durin;
	InitializeDObjectSystem();
	auto* Leaf = NewObject<DMaterialFunction>();
	auto* Wrapper = NewObject<DMaterialFunction>();
	FFunctionTestExpressions Graph;
	Graph.Signature.Inputs = {FunctionPort(1, EMaterialProgramValueType::Texture2D, "Texture"),
		FunctionPort(2, EMaterialProgramValueType::Float2, "UV")};
	Graph.Signature.Inputs[0].Default = {.Kind = EMaterialFunctionDefaultKind::Texture,
		.TextureFallback = EMaterialTextureFallback::Black};
	Graph.Signature.Inputs[1].Default.Kind = EMaterialFunctionDefaultKind::UV0;
	Graph.Signature.Outputs = {FunctionPort(3, EMaterialProgramValueType::Float3, "Color")};
	const FGuid TextureId{31, 1, 1, 1}, UVId{31, 1, 1, 2}, SampleId{31, 1, 1, 3}, ColorId{31, 1, 1, 4};
	auto TextureInput = Testing::MakeGraphExpression<DMaterialExpressionFunctionInput>(TextureId);
	TextureInput->Port.Id = Graph.Signature.Inputs[0].Id;
	auto UVInput = Testing::MakeGraphExpression<DMaterialExpressionFunctionInput>(UVId);
	UVInput->Port.Id = Graph.Signature.Inputs[1].Id;
	auto Sample = Testing::MakeGraphExpression<DMaterialExpressionTextureSample2D>(SampleId);
	Sample->Texture = {TextureInput.Get()}; Sample->UV = {UVInput.Get()};
	auto Color = Testing::MakeGraphExpression<DMaterialExpressionComponentMask>(ColorId);
	Color->Input = {Sample.Get()}; Color->SetChannels({true, true, true, false});
	auto Terminal = Testing::MakeGraphExpression<DMaterialExpressionFunctionOutput>({31, 1, 1, 5});
	Terminal->Port.Id = Graph.Signature.Outputs[0].Id; Terminal->Source = {Color.Get()};
	for (DMaterialExpression* Expression : std::array<DMaterialExpression*, 5>{TextureInput.Get(), UVInput.Get(), Sample.Get(), Color.Get(), Terminal.Get()}) Graph.Expressions.emplace_back(Expression);
	ASSERT_TRUE(Graph.Apply(*Leaf));
	FFunctionTestExpressions Outer;
	Outer.Signature.Inputs = {Graph.Signature.Inputs[0]};
	Outer.Signature.Inputs[0].Default.TextureFallback = EMaterialTextureFallback::FlatRGNormal;
	Outer.Signature.Outputs = Graph.Signature.Outputs;
	const FGuid CallId{32, 1, 1, 1};
	Outer.Expressions.emplace_back(DuplicateObject(TextureInput.Get(), Durin::GetTransientPackage(), NAME_None).value());
	auto InnerCall = Testing::MakeGraphExpression<DMaterialExpressionFunctionCall>(CallId);
	InnerCall->Function = Leaf;
	InnerCall->FunctionInputs = {{Graph.Signature.Inputs[0].Id, EMaterialProgramValueType::Texture2D, {Outer.Expressions.front().Get()}}};
	InnerCall->FunctionOutputs = {{Graph.Signature.Outputs[0].Id, EMaterialProgramValueType::Float3}};
	auto OuterTerminal = Testing::MakeGraphExpression<DMaterialExpressionFunctionOutput>({32, 1, 1, 2});
	OuterTerminal->Port.Id = Graph.Signature.Outputs[0].Id;
	OuterTerminal->Source = {InnerCall.Get(), 0, Graph.Signature.Outputs[0].Id};
	Outer.Expressions.emplace_back(InnerCall.Get()); Outer.Expressions.emplace_back(OuterTerminal.Get());
	ASSERT_TRUE(Outer.Apply(*Wrapper));
	const FGuid RootCall{33, 1, 1, 1}, ParameterNode{33, 1, 1, 2}, ParameterId{33, 1, 1, 3};
	auto* Call = NewObject<DMaterialExpressionFunctionCall>();
	Call->Id = RootCall; Call->Function = Wrapper;
	Call->FunctionOutputs = {{Graph.Signature.Outputs[0].Id, EMaterialProgramValueType::Float3}};
	std::vector<DMaterialExpression*> Expressions{Call};
	FMaterialRootInputs Outputs;
	Outputs.Get(EMaterialProperty::MP_BaseColor) = {Call, 0, Graph.Signature.Outputs[0].Id};
	const auto Default = NormalizeTypedExpressions(Expressions, Outputs);
	ASSERT_TRUE(Default) << (Default.Diagnostics.empty() ? "" : Default.Diagnostics[0].Message);
	EXPECT_EQ(Default.Layout.ResourceFieldCount, 0u);
	EXPECT_TRUE(std::ranges::any_of(Default.IR.Nodes, [](const auto& Node) {
		return MIR::Matches(Node.GetInstruction(), MIR::FConstant{}) && Node.ResultType == EMaterialProgramValueType::Float4
			&& Node.GetLiteral() == FMaterialProgramLiteral{0.5f, 0.5f, 1, 1};
	}));
	auto* Parameter = NewObject<DMaterialExpressionTextureParameter>();
	Parameter->Id = ParameterNode; Parameter->Metadata = {.Id = ParameterId, .Name = "RootTexture"};
	Expressions.push_back(Parameter);
	Call->FunctionInputs.push_back({Graph.Signature.Inputs[0].Id, EMaterialProgramValueType::Texture2D, {Parameter}});
	const auto Connected = NormalizeTypedExpressions(Expressions, Outputs);
	ASSERT_TRUE(Connected) << (Connected.Diagnostics.empty() ? "" : Connected.Diagnostics[0].Message);
	EXPECT_EQ(Connected.Layout.ResourceFieldCount, 1u);
	EXPECT_EQ(std::ranges::count_if(Connected.IR.Nodes, [](const auto& Node) { return MIR::Matches(Node.Instruction, MIR::ETexture::TextureSample2D); }), 1);
	ASSERT_EQ(Connected.ActiveParameters.size(), 1u);
	EXPECT_EQ(Connected.ActiveParameters[0].Id, Parameter->Metadata.Name.ToString());
	EXPECT_TRUE(GenerateMaterialProgramSlang(Connected.IR, Connected.Layout));
	// Compose the sampled texture into a Surface function and compile real shaders.
	Graph.Signature.Inputs.push_back(FunctionPort(4, EMaterialProgramValueType::MaterialAttributes, "BaseSurface"));
	Graph.Signature.Inputs.back().Default.Kind = EMaterialFunctionDefaultKind::MaterialAttributes;
	Graph.Signature.Outputs[0].Type = EMaterialProgramValueType::MaterialAttributes;
	const FGuid SurfaceInput{34, 1, 1, 1}, SurfaceSet{34, 1, 1, 2};

	auto SurfaceParameter = Testing::MakeGraphExpression<DMaterialExpressionFunctionInput>(SurfaceInput);
	SurfaceParameter->Port.Id = Graph.Signature.Inputs.back().Id;
	auto SurfaceOverride = Testing::MakeGraphExpression<DMaterialExpressionSetMaterialAttributes>(SurfaceSet);
	Terminal->Source = {SurfaceOverride.Get()};
	SurfaceOverride->Surface = {SurfaceParameter.Get()};
	SurfaceOverride->Attributes = {{EMaterialProperty::MP_BaseColor, {Color.Get()}}};
	Graph.Expressions.emplace_back(SurfaceParameter.Get()); Graph.Expressions.emplace_back(SurfaceOverride.Get());
	ASSERT_TRUE(Graph.Apply(*Leaf));
	Call->Function = Leaf;
	Call->FunctionOutputs[0].ExpectedType = EMaterialProgramValueType::MaterialAttributes;
	Outputs = {}; Outputs.Attributes = {Call, 0, Graph.Signature.Outputs[0].Id}; Outputs.bUseMaterialAttributes = true;
	auto Built = BuildTypedExpressions(Expressions, Outputs);
	ASSERT_TRUE(Built);
	MIR::FCompilerInput Input;
	Input.IR = std::move(Built.IR); Input.Parameters = std::move(Built.Parameters); Input.Sources = std::move(Built.Sources);
	FModuleManager::Get().LoadModule("RenderCore");

	const auto CompilerEnvironmentResult = BuildDefaultMaterialCompilerEnvironment(Input.Environment);
	ASSERT_TRUE(CompilerEnvironmentResult) << CompilerEnvironmentResult.error();
	const auto Compiled = MIR::Compile(Input);
	ASSERT_TRUE(Compiled) << (Compiled.Diagnostics.empty() ? "" : Compiled.Diagnostics[0].Message);
	EXPECT_EQ(Compiled.GetShaderMap().Layout.ResourceFieldCount, 1u);
	EXPECT_FALSE(Compiled.GetShaderMap().CompiledShaders.empty());
	for (auto* Expression : Expressions) MarkAsGarbage(Expression);
	MarkAsGarbage(Wrapper);
	MarkAsGarbage(Leaf);
	CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialFunctionTests, RootCallsCommitAtomicallyAndSnapshotThroughInstances)
{
	using namespace Durin;
	InitializeDObjectSystem();
	auto* Function = NewObject<DMaterialFunction>();
	auto* Material = NewObject<DMaterial>();
	auto* Instance = NewObject<DMaterialInstanceConstant>();
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	ASSERT_TRUE(Instance->SetParentEditorOnly(Material));
	const auto& Output = Function->GetFunctionSignature().Outputs[0];
	const FGuid CallId{41, 1, 1, 1};
	auto Call = Testing::MakeGraphExpression<DMaterialExpressionFunctionCall>(CallId);
	Call->Function = Function;
	Call->FunctionOutputs = {{Output.Id, Output.Type}};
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
	auto InputCapture = SnapshotMaterialCompilerInput(*Instance, {.CompilerIdentity = "RootFunctionTest"});
	ASSERT_TRUE(InputCapture);
	auto& Input = InputCapture.Snapshot->Input;
	const auto& Owners = InputCapture.Snapshot->FunctionOwners;
	ASSERT_EQ(Owners.size(), 1u);
	EXPECT_EQ(Owners[0].Owner, FObjectKey(Function));
	EXPECT_TRUE(std::ranges::any_of(Input.Sources, [&](const auto& Source) {
		return !Source.CallPath.empty() && Source.CallPath.front() == CallId;
	}));
	const auto Normalized = MIR::Normalize(Input);
	ASSERT_TRUE(Normalized) << (Normalized.Diagnostics.empty() ? "" : Normalized.Diagnostics[0].Message);
	EXPECT_TRUE(GenerateMaterialProgramSlang(Normalized.IR, Normalized.Layout));
	Call->Function = nullptr;
	ASSERT_TRUE(Material->SetMaterialExpressions(Expressions, Outputs));
	const auto OldIR = Input.IR;
	const auto OldOwners = Owners;
	const auto Missing = SnapshotMaterialCompilerInput(*Material, {});
	EXPECT_FALSE(Missing.Snapshot.has_value());
	EXPECT_FALSE(Missing);
	ASSERT_FALSE(Missing.Diagnostics.empty());
	EXPECT_EQ(Missing.Diagnostics[0].NodeId, CallId);
	EXPECT_EQ(Input.IR, OldIR);
	EXPECT_EQ(Owners, OldOwners);
	MarkAsGarbage(Instance);
	MarkAsGarbage(Material);
	MarkAsGarbage(Function);
	CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialFunctionTests, ImportProvenanceRoundtripsWithoutChangingGraphOrCompileRevision)
{
	using namespace Durin;
	InitializeDObjectSystem();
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
	const auto Revision = Parent->GetMaterialCompileDebugInfo().AuthoredRevision;
	auto* ParentData = NewObject<DSceneAssetImportData>(Parent, "AssetImportData");
	ParentData->SourceIdentity = "source.gltf";
	ParentData->OutputIdentity = Parent->GetFName().ToString();
	ASSERT_TRUE(Parent->SetAssetImportData(*ParentData));

	auto* InstanceData = NewObject<DSceneAssetImportData>(Instance, "AssetImportData");
	InstanceData->SourceIdentity = "source.gltf";
	InstanceData->OutputIdentity = Instance->GetFName().ToString();
	ASSERT_TRUE(Instance->SetAssetImportData(*InstanceData));
	EXPECT_EQ(Parent->GetMaterialCompileDebugInfo().AuthoredRevision, Revision);
	EXPECT_EQ(CaptureMaterialOutputBindings(*Parent), CaptureMaterialOutputBindings(Outputs));
	EXPECT_EQ(Parent->GetExpressionCollection().Expressions.size(), ExpressionCount);
	EXPECT_TRUE(Parent->GetParameterDefinitions().empty());
	ASSERT_TRUE(SavePackage(Parent->GetPackage()));
	ASSERT_TRUE(SavePackage(Instance->GetPackage()));
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(InstancePath));
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(ParentPath));
	CollectGarbage(Durin::EObjectFlags::Standalone);
	{
		std::optional<Durin::UnifiedError::FError> LoadedValueError;
		auto LoadedValue = LoadObject<DMaterialInstanceConstant>(Testing::MakePackageLeafAssetObjectPathForTests(InstancePath), nullptr, &LoadedValueError);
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
	InitializeDObjectSystem();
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
	ASSERT_TRUE(Testing::CreateGraphCatalogNode(*FunctionAuthoringGraph, DMaterialExpressionMultiply::StaticClass()));
	const auto Call = AuthoringGraph->InsertFunctionCall(*Function, 300, 0, false).transform(Testing::GraphNodeId);
	ASSERT_TRUE(Call);
	ASSERT_TRUE(Testing::WriteConnection(Material, EMaterialProperty::MP_MaterialAttributes, FMaterialProgramLink{Call.value(), 0, Function->GetFunctionSignature().Outputs[0].Id}, true, false));
	const auto CaptureFields = [](const auto& Owner) {
		std::vector<FPropertyValueSnapshotPayload> Fields;
		std::vector<FGuid> Sources;
		for (const auto& Original : Owner.GetExpressionCollection().Expressions)
		{
			TStrongObjectPtr<DMaterialExpression> Expression(DuplicateObject(Original.Get(), Durin::GetTransientPackage(), NAME_None).value());
			VisitStoredMaterialInputs(*Expression, [&](FMaterialExpressionInput& Input) { Sources.push_back(Input.GetExpressionId()); Input.Expression.Reset(); });
			Expression->GetClass()->ForEachProperty([&](FProperty* Property) {
				// The callee is checked by asset path separately across package lifetimes.
				if (Property == DMaterialExpressionFunctionCall::StaticClass()->FindPropertyByName("Function")) return;
				Fields.emplace_back();
				EXPECT_TRUE(CapturePropertyValuePayload(Property, Expression.Get(), 0, Fields.back()));
			});
		}
		return std::pair{Fields, Sources};
	};
	const auto Expected = CaptureFields(*Material);
	const auto ExpectedFunction = CaptureFields(*Function);
	const auto ExpectedOutputs = CaptureMaterialOutputBindings(*Material);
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
		std::optional<Durin::UnifiedError::FError> LoadedValueError;
		auto LoadedValue = LoadObject<DMaterial>(Testing::MakePackageLeafAssetObjectPathForTests(MaterialPath), nullptr, &LoadedValueError);
		Material = LoadedValue;
		ASSERT_TRUE(LoadedValue);
	}
	{
		std::optional<Durin::UnifiedError::FError> LoadedValueError;
		auto LoadedValue = LoadObject<DMaterialFunction>(Testing::MakePackageLeafAssetObjectPathForTests(FunctionPath), nullptr, &LoadedValueError);
		Function = LoadedValue;
		ASSERT_TRUE(LoadedValue);
	}
	EXPECT_EQ(CaptureFields(*Material), Expected);
	EXPECT_EQ(CaptureFields(*Function), ExpectedFunction);
	EXPECT_EQ(CaptureMaterialOutputBindings(*Material), ExpectedOutputs);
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
	const auto Rejected = Material->SetMaterialExpressions(InvalidExpressions, {});
	EXPECT_FALSE(Rejected);
	ASSERT_FALSE(Rejected.Diagnostics.empty());
	EXPECT_EQ(Rejected.Diagnostics.front().NodeId, Invalid->Id);
	EXPECT_EQ(Rejected.Diagnostics.front().Message, "Disconnected UV input has an output selector.");
	EXPECT_EQ(CaptureFields(*Material), Expected);
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(MaterialPath));
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(FunctionPath));
	CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialFunctionTests, SavedRootCallReopensWithItsFunctionAndOutputBindings)
{
	using namespace Durin;
	InitializeDObjectSystem();
	const auto Root = Testing::CreateTestFixtureDirectory("RootFunctionAssets");
	const std::array Mounts{FMountPoint{.VirtualRoot = "/RootFunctionTests/", .Owner = EMountOwner::Test,
		.Root = Root, .bAutoScan = true, .bContentWritable = true}};
	Testing::FScopedMountRegistryFixture Registry(Mounts);
	ASSERT_TRUE(Registry.IsValid()) << Registry.GetError();
	ASSERT_TRUE(RefreshAssetRegistry());
	FPackagePath MaterialPath, FunctionPath;
	ASSERT_TRUE(FPackagePath::TryCreate("/RootFunctionTests/Material", MaterialPath));
	ASSERT_TRUE(FPackagePath::TryCreate("/RootFunctionTests/Function", FunctionPath));
	DMaterial* Material = nullptr;
	DMaterialFunction* Function = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(MaterialPath, Material));
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(FunctionPath, Function));
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	const FGuid CallId{42, 1, 1, 1};
	ASSERT_TRUE(PublishRootFunction(*Material, *Function, CallId));
	const auto OutputBindings = CaptureMaterialOutputBindings(*Material);
	ASSERT_TRUE(SavePackage(Function->GetPackage()));
	ASSERT_TRUE(SavePackage(Material->GetPackage()));
	FAssetPackageInspection Inspection;
	const auto File = FindPackageExact(MaterialPath);
	ASSERT_TRUE(File);
	ASSERT_TRUE(InspectAssetPackage(File->PhysicalPath, MaterialPath, Inspection));
	std::vector<FAssetReferenceEdge> References;
	ASSERT_TRUE(ExtractAssetReferences(MaterialPath, Inspection, References));
	EXPECT_TRUE(std::ranges::any_of(References, [&](const auto& Reference) {
		return Reference.ExpectedClass == "Durin::DMaterialFunctionInterface"
			&& Reference.TargetPath.ToString() == Function->GetObjectPath();
	}));
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(MaterialPath));
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(FunctionPath));
	CollectGarbage(Durin::EObjectFlags::Standalone);
	Material = LoadObject<DMaterial>(Testing::MakePackageLeafAssetObjectPathForTests(MaterialPath));
	ASSERT_TRUE(Material);
	EXPECT_EQ(CaptureMaterialOutputBindings(*Material), OutputBindings);
	const auto Calls = GetFunctionCalls(*Material);
	ASSERT_EQ(Calls.size(), 1u);
	EXPECT_EQ(Calls.front()->Id, CallId);
	ASSERT_TRUE(Calls.front()->Function);
	EXPECT_EQ(Calls.front()->Function->GetObjectPath(), Testing::MakePackageLeafAssetObjectPathForTests(FunctionPath).ToString());
	auto InputCapture = SnapshotMaterialCompilerInput(*Material, {.CompilerIdentity = "RootRoundTrip"});
	ASSERT_TRUE(InputCapture);
	auto& Input = InputCapture.Snapshot->Input;
	EXPECT_TRUE(MIR::Normalize(Input));
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(MaterialPath));
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(FunctionPath));
	CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialFunctionTests, NestedSurfaceOverridesAndSelectedOutputsPreserveAttributes)
{
	using namespace Durin;
	InitializeDObjectSystem();
	auto* Leaf = NewObject<DMaterialFunction>();
	auto* Wrapper = NewObject<DMaterialFunction>();
	auto Graph = CaptureFunctionExpressions(*Leaf);
	const FGuid ValueId{51, 1, 1, 1}, SetId{51, 1, 1, 2};
	auto Value = Testing::MakeGraphExpression<DMaterialExpressionScalarConstant>(ValueId);
	Value->Value = 0.75f;
	auto Set = Testing::MakeGraphExpression<DMaterialExpressionSetMaterialAttributes>(SetId);
	Set->Surface = {Graph.Expressions[0].Get()};
	Set->Attributes = {{EMaterialProperty::MP_Metallic, {Value.Get()}}};
	Cast<DMaterialExpressionFunctionOutput>(Graph.Expressions[1].Get())->Source = {Set.Get()};
	Graph.Expressions.emplace_back(Value.Get());
	Graph.Expressions.emplace_back(Set.Get());
	ASSERT_TRUE(Graph.Apply(*Leaf));
	ASSERT_NO_FATAL_FAILURE(AddFunctionCall(*Wrapper, *Leaf));
	const FGuid CallId{52, 1, 1, 1}, GetId{52, 1, 1, 2};
	const auto Output = Wrapper->GetFunctionSignature().Outputs[0];
	auto* Call = NewObject<DMaterialExpressionFunctionCall>();
	auto* Get = NewObject<DMaterialExpressionGetMaterialAttributes>();
	Call->Id = CallId; Call->Function = Wrapper; Call->FunctionOutputs = {{Output.Id, Output.Type}};
	Get->Id = GetId; Get->Surface = {Call, 0, Output.Id};
	Get->AttributeIDs = {FMaterialAttributeDefinitionMap::GetID(EMaterialProperty::MP_Normal),
		FMaterialAttributeDefinitionMap::GetID(EMaterialProperty::MP_Metallic)};
	const std::array<DMaterialExpression*, 2> Expressions{Call, Get};
	FMaterialRootInputs Outputs;
	Outputs.Get(EMaterialProperty::MP_Normal) = {Get, static_cast<uint8>(EMaterialProperty::MP_Normal)};
	Outputs.Get(EMaterialProperty::MP_Roughness) = {Get, static_cast<uint8>(EMaterialProperty::MP_Metallic)};
	const auto Normalized = NormalizeTypedExpressions(Expressions, Outputs);
	ASSERT_TRUE(Normalized) << (Normalized.Diagnostics.empty() ? "" : Normalized.Diagnostics[0].Message);
	EXPECT_EQ(Normalized.IR.Nodes[Normalized.IR.GetAttribute(EMaterialProperty::MP_Normal).ExpressionIndex].GetLiteral(), (FMaterialProgramLiteral{0, 0, 1}));
	EXPECT_EQ(Normalized.IR.Nodes[Normalized.IR.GetAttribute(EMaterialProperty::MP_Roughness).ExpressionIndex].GetLiteral().X, 0.75f);
	EXPECT_TRUE(std::ranges::all_of(Normalized.IR.Nodes, [](const auto& Node) { return !std::holds_alternative<MIR::EAuthoring>(Node.Instruction); }));
	EXPECT_TRUE(GenerateMaterialProgramSlang(Normalized.IR, Normalized.Layout));
	Get->AttributeIDs.push_back(FMaterialAttributeDefinitionMap::GetID(EMaterialProperty::MP_Roughness));
	const auto MoreVisible = NormalizeTypedExpressions(Expressions, Outputs);
	ASSERT_TRUE(MoreVisible);
	EXPECT_EQ(MoreVisible.Identity, Normalized.Identity);
	Get->AttributeIDs = {FMaterialAttributeDefinitionMap::GetID(EMaterialProperty::MP_Normal)};
	EXPECT_FALSE(NormalizeTypedExpressions(Expressions, Outputs));
	Set->Attributes[0].Input = {Set.Get()};
	EXPECT_FALSE(Graph.Apply(*Leaf));
	MarkAsGarbage(Call); MarkAsGarbage(Get);
	MarkAsGarbage(Wrapper);
	MarkAsGarbage(Leaf);
	CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialFunctionTests, SurfaceOverridesSupportAllEightAttributesAndRejectInvalidBindings)
{
	using namespace Durin;
	InitializeDObjectSystem();
	auto* Base = NewObject<DMaterialExpressionMakeMaterialAttributes>();
	auto* Set = NewObject<DMaterialExpressionSetMaterialAttributes>();
	Base->Id = FGuid::NewGuid(); Set->Id = FGuid::NewGuid(); Set->Surface = {Base};
	const std::array<FMaterialExpressionInput*, 8> Inputs{&Base->BaseColor, &Base->Normal,
		&Base->Metallic, &Base->Roughness, &Base->AmbientOcclusion, &Base->EmissiveColor,
		&Base->Opacity, &Base->OpacityMask};
	std::vector<DMaterialExpression*> Expressions{Base, Set};
	for (uint8 Index = 0; Index < 8; ++Index)
	{
		const auto Attribute = Durin::AssetForge::Builtins::MaterialParameters::PBRMaterialProperties.at(Index);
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
		*Inputs[Index] = {Constant}; Set->Attributes.push_back({Attribute, *Inputs[Index]});
	}
	FMaterialRootInputs Outputs;
	Outputs.Attributes = {Set}; Outputs.bUseMaterialAttributes = true;
	const auto Normalized = NormalizeTypedExpressions(Expressions, Outputs);
	ASSERT_TRUE(Normalized);
	EXPECT_TRUE(GenerateMaterialProgramSlang(Normalized.IR, Normalized.Layout));
	EXPECT_EQ(Set->GetAuthoredInputCount(), 9u);
	std::ranges::reverse(Set->Attributes);
	const auto Reordered = NormalizeTypedExpressions(Expressions, Outputs);
	ASSERT_TRUE(Reordered);
	EXPECT_EQ(Normalized.Identity, Reordered.Identity);
	Set->Attributes.clear();
	const auto Passthrough = NormalizeTypedExpressions(Expressions, Outputs);
	ASSERT_TRUE(Passthrough);
	EXPECT_EQ(Normalized.Identity, Passthrough.Identity);
	Set->Attributes = {{EMaterialProperty::MP_Metallic, *Inputs[0]}};
	EXPECT_TRUE(NormalizeTypedExpressions(Expressions, Outputs));
	Set->Attributes = {{EMaterialProperty::MP_BaseColor, *Inputs[1]}};
	EXPECT_TRUE(NormalizeTypedExpressions(Expressions, Outputs));
	Set->Attributes = {{EMaterialProperty::MP_Metallic, *Inputs[2]}, {EMaterialProperty::MP_Metallic, *Inputs[2]}};
	EXPECT_FALSE(NormalizeTypedExpressions(Expressions, Outputs));
	Set->Attributes = {{static_cast<EMaterialProperty>(255), *Inputs[2]}};
	EXPECT_FALSE(NormalizeTypedExpressions(Expressions, Outputs));
	for (auto* Expression : Expressions) MarkAsGarbage(Expression);
	CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialFunctionTests, NestedDiagnosticsIdentifyOwningDocumentAndRootInvocation)
{
	using namespace Durin;
	InitializeDObjectSystem();
	auto* Leaf = NewObject<DMaterialFunction>();
	auto* Wrapper = NewObject<DMaterialFunction>();
	ASSERT_NO_FATAL_FAILURE(AddFunctionCall(*Wrapper, *Leaf));
	auto* Call = NewObject<DMaterialExpressionFunctionCall>();
	Call->Id = FGuid::NewGuid(); Call->Function = Wrapper;
	const auto Output = Wrapper->GetFunctionSignature().Outputs[0];
	Call->FunctionOutputs = {{Output.Id, Output.Type}};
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
	const auto Broken = NormalizeTypedExpressions(Expressions, Outputs);
	EXPECT_FALSE(Broken);
	EXPECT_TRUE(std::ranges::any_of(Broken.Diagnostics, [&](const auto& Diagnostic) {
		return Diagnostic.NodeId == Terminal->Id && Diagnostic.FunctionAssetPath == Leaf->GetObjectPath()
			&& Diagnostic.CallPath == std::vector<FGuid>{Call->Id, Nested->Id};
	}));
	Terminal->Source = SavedSource;
	Nested->FunctionOutputs[0].OutputId = {98, 98, 98, 98};
	WrapperTerminal->Source.OutputIndex = 0;
	const auto InvalidPort = NormalizeTypedExpressions(Expressions, Outputs);
	EXPECT_FALSE(InvalidPort);
	ASSERT_FALSE(InvalidPort.Diagnostics.empty());
	EXPECT_EQ(InvalidPort.Diagnostics[0].NodeId, Nested->Id);
	EXPECT_EQ(InvalidPort.Diagnostics[0].FunctionAssetPath, Wrapper->GetObjectPath());
	EXPECT_EQ(InvalidPort.Diagnostics[0].CallPath, (std::vector<FGuid>{Call->Id}));
	MarkAsGarbage(Call); MarkAsGarbage(Wrapper); MarkAsGarbage(Leaf); CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialFunctionTests, CachedExpressionDependenciesSpanQualityLevelsAndRefreshAfterLeafEdit)
{
	using namespace Durin;
	InitializeDObjectSystem();
	FScopedOfflinePreparation Offline;
	TStrongObjectPtr<DMaterialFunction> Leaf(NewObject<DMaterialFunction>()), Wrapper(NewObject<DMaterialFunction>());
	ASSERT_NO_FATAL_FAILURE(AddFunctionCall(*Wrapper, *Leaf));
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
		ASSERT_TRUE(Resource && Resource->GetCompiledProgram());
		Ids[Index] = Resource->BuildShaderMapId();
		EXPECT_EQ(Ids[Index], Resource->GetCompiledProgram()->GetShaderMap().ShaderMapId);
		EXPECT_EQ(Before, Material->GetCachedExpressionData());
	}
	EXPECT_NE(Ids[0], Ids[1]);
	auto Graph = CaptureFunctionExpressions(*Leaf);
	Graph.Signature.Inputs[0].Default.Surface.Get(EMaterialProperty::MP_Roughness).Literal.X = 0.21f;
	ASSERT_TRUE(Graph.Apply(*Leaf));
	const auto After = Material->GetCachedExpressionData();
	EXPECT_NE(Before, After);
	EXPECT_EQ(BaseId, Material->GetStateId());
	for (size_t Index = 0; Index < Qualities.size(); ++Index)
	{
		auto* Resource = Material->GetMaterialResource(ERHIFeatureLevel::SM5, Qualities[Index]);
		ASSERT_TRUE(Resource);
		const auto NewId = Resource->BuildShaderMapId();
		EXPECT_TRUE(NewId.IsValid());
		EXPECT_NE(NewId, Ids[Index]);
		ASSERT_TRUE(Material->RequestPreviewProgramCompile(Qualities[Index], ERHIFeatureLevel::SM5));
		ASSERT_TRUE(Resource->GetCompiledProgram());
		EXPECT_EQ(NewId, Resource->GetCompiledProgram()->GetShaderMap().ShaderMapId);
		EXPECT_EQ(After, Material->GetCachedExpressionData());
	}
}

TEST(FMaterialFunctionTests, DependencyEditsInvalidateProgramsAndPreserveOwnerSourceMaps)
{
	using namespace Durin;
	InitializeDObjectSystem();
	FScopedOfflinePreparation Offline;
	auto* Leaf = NewObject<DMaterialFunction>();
	auto* Wrapper = NewObject<DMaterialFunction>();
	ASSERT_NO_FATAL_FAILURE(AddFunctionCall(*Wrapper, *Leaf));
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
	const auto Accepted = First->GetAcceptedCompiledProgram();
	ASSERT_TRUE(Accepted);
	const auto SecondAccepted = Second->GetAcceptedCompiledProgram();
	ASSERT_TRUE(SecondAccepted);
	EXPECT_NE(SecondAccepted->ShaderMap, Accepted->ShaderMap);
	EXPECT_EQ(SecondAccepted->GetShaderMap().MaterialIdentity, Accepted->GetShaderMap().MaterialIdentity);
	const auto ChildAccepted = Child->GetAcceptedCompiledProgram();
	ASSERT_TRUE(ChildAccepted);
	EXPECT_EQ(ChildAccepted->ShaderMap, Accepted->ShaderMap);
	InitRenderingThread();
	struct FRenderScope { ~FRenderScope() { ShutdownRenderingThread(); } } RenderScope;
	auto* Dynamic = DMaterialInstance::CreateDynamic(Child);
	ASSERT_TRUE(Dynamic);
	EXPECT_FALSE(Testing::CaptureMaterialRenderData(*Dynamic).IsError());
	ASSERT_FALSE(First->GetAcceptedExpressionSources().empty());
	ASSERT_FALSE(Second->GetAcceptedExpressionSources().empty());
	EXPECT_EQ(First->GetAcceptedExpressionSources()[0].CallPath[0], FirstCall);
	EXPECT_EQ(Second->GetAcceptedExpressionSources()[0].CallPath[0], SecondCall);
	const auto Before = First->GetMaterialCompileDebugInfo();
	ASSERT_TRUE(Leaf->SetFunctionPresentation({.Nodes = {{Leaf->GetExpressionCollection().Expressions[0]->Id, 70, 80}}}));
	EXPECT_EQ(First->GetMaterialCompileDebugInfo().AuthoredRevision, Before.AuthoredRevision);
	auto Graph = CaptureFunctionExpressions(*Leaf);
	Graph.Signature.Inputs[0].Default.Surface.Get(EMaterialProperty::MP_Roughness).Literal.X = 0.21f;
	ASSERT_TRUE(Graph.Apply(*Leaf));
	for (const DMaterialInterface* Caller : {static_cast<DMaterialInterface*>(First), static_cast<DMaterialInterface*>(Second),
		static_cast<DMaterialInterface*>(Child)})
	{
		EXPECT_TRUE(Caller->GetMaterialCompileStatus().HasUnsubmittedEdits());
		EXPECT_FALSE(Caller->GetAcceptedCompiledProgram());
	}

	EXPECT_FALSE(First->GetAcceptedCompiledProgram());
	EXPECT_TRUE(Testing::CaptureMaterialRenderData(*Dynamic).IsError());
	ASSERT_TRUE(First->CompileEdits());
	ASSERT_TRUE(Second->CompileEdits());
	EXPECT_NE(First->GetAcceptedCompiledProgram()->GetShaderMap().ShaderMapId, Accepted->GetShaderMap().ShaderMapId);
	EXPECT_EQ(First->GetAcceptedCompiledProgram()->ShaderMap, Child->GetAcceptedCompiledProgram()->ShaderMap);
	EXPECT_EQ(First->GetAcceptedCompiledProgram()->GetShaderMap().MaterialIdentity,
		Second->GetAcceptedCompiledProgram()->GetShaderMap().MaterialIdentity);
	const auto OriginalWrapper = CaptureFunctionExpressions(*Wrapper);
	auto BrokenWrapper = CaptureFunctionExpressions(*Wrapper);
	for (const auto& Expression : BrokenWrapper.Expressions)
		if (auto* Call = Cast<DMaterialExpressionFunctionCall>(Expression.Get())) Call->Function = nullptr;
	ASSERT_TRUE(BrokenWrapper.Apply(*Wrapper));
	EXPECT_FALSE(First->CompileEdits());
	EXPECT_FALSE(First->GetAcceptedCompiledProgram());
	EXPECT_FALSE(Child->GetAcceptedCompiledProgram());
	EXPECT_TRUE(First->GetAcceptedExpressionSources().empty());
	ASSERT_TRUE(OriginalWrapper.Apply(*Wrapper));
	ASSERT_TRUE(First->CompileEdits());
	EXPECT_TRUE(First->GetAcceptedCompiledProgram());
	const auto Current = First->GetMaterialCompileDebugInfo();
	const auto CurrentProgram = First->GetAcceptedCompiledProgram();
	// The supported function mutation invalidates every loaded caller before publication.
	Graph.Signature.Inputs[0].Default.Surface.Get(EMaterialProperty::MP_Roughness).Literal.X = 0.37f;
	ASSERT_TRUE(Graph.Apply(*Leaf));
	EXPECT_GT(First->GetMaterialCompileDebugInfo().AuthoredRevision, Current.AuthoredRevision);

	EXPECT_FALSE(First->GetAcceptedCompiledProgram());
	EXPECT_TRUE(First->GetMaterialCompileStatus().HasUnsubmittedEdits());
	ASSERT_TRUE(First->CompileEdits());
	EXPECT_NE(First->GetAcceptedCompiledProgram()->GetShaderMap().ShaderMapId, CurrentProgram->GetShaderMap().ShaderMapId);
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
	InitializeDObjectSystem();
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
	auto OriginalGraph = CaptureFunctionExpressions(*Wrapper);
	ASSERT_NO_FATAL_FAILURE(AddFunctionCall(*Wrapper, *Leaf));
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
	const auto Accepted = Material->GetAcceptedCompiledProgram();
	const auto Revision = Material->GetMaterialCompileDebugInfo().AuthoredRevision;
	const auto OriginalLeafPath = Leaf->GetObjectPath();
	ASSERT_TRUE(Testing::RenamePackageLeafAssetForTesting(LeafPath, MovedPath));
	EXPECT_EQ(Wrapper->GetFunctionDependencies()[0].Get(), Leaf);
	EXPECT_GT(Material->GetMaterialCompileDebugInfo().AuthoredRevision, Revision);
	EXPECT_TRUE(Material->GetMaterialCompileStatus().HasUnsubmittedEdits());
	EXPECT_FALSE(Material->GetAcceptedCompiledProgram());
	ASSERT_TRUE(Material->CompileEdits());
	EXPECT_EQ(Material->GetAcceptedCompiledProgram()->GetShaderMap().MaterialIdentity, Accepted->GetShaderMap().MaterialIdentity);
	EXPECT_TRUE(std::ranges::any_of(Material->GetAcceptedExpressionSources(), [&](const auto& Source) {
		return Source.FunctionAssetPath == Leaf->GetObjectPath();
	}));
	EXPECT_FALSE(std::ranges::any_of(Material->GetAcceptedExpressionSources(), [&](const auto& Source) {
		return Source.FunctionAssetPath == OriginalLeafPath;
	}));
	ASSERT_TRUE(OriginalGraph.Apply(*Wrapper));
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
	EXPECT_TRUE(Material->GetAcceptedCompiledProgram());
	MaterialRoot.Reset();
	MarkAsGarbage(Material);
	CollectGarbage(Durin::EObjectFlags::Standalone);
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(WrapperPath));
	CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialFunctionTests, ExpandedBoundsApplyAfterPruningWithoutRaisingAuthoredBounds)
{
	using namespace Durin;
	InitializeDObjectSystem();
	auto* Function = NewObject<DMaterialFunction>();
	FMaterialFunctionSignature Signature;
	Signature.Outputs = {FunctionPort(1, EMaterialProgramValueType::Float, "Result")};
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
	Terminal->Id = FGuid::NewGuid(); Terminal->Port.Id = Signature.Outputs[0].Id;
	Terminal->Source = FunctionResult; Body.push_back(Terminal);
	const auto SetResult = Function->SetFunctionExpressions(Durin::Testing::WithFunctionPorts(Signature, Body));
	ASSERT_TRUE(SetResult) << (SetResult.Diagnostics.empty() ? ""
		: SetResult.Diagnostics.front().Message);
	std::vector<DMaterialExpression*> Expressions;
	const auto AddCall = [&] -> DMaterialExpressionFunctionCall* {
		auto* Call = NewObject<DMaterialExpressionFunctionCall>();
		Call->Id = FGuid::NewGuid(); Call->Function = Function;
		Call->FunctionOutputs = {{Signature.Outputs[0].Id, EMaterialProgramValueType::Float}};
		Expressions.push_back(Call); return Call;
	};
	for (uint32 Index = 0; Index < 20; ++Index) AddCall();
	FMaterialRootInputs Outputs;
	Outputs.Get(EMaterialProperty::MP_Metallic) = {Expressions.front(), 0, Signature.Outputs[0].Id};
	const auto Valid = NormalizeTypedExpressions(Expressions, Outputs);
	ASSERT_TRUE(Valid);
	EXPECT_EQ(Valid.IR.Nodes.size(), 199u);
	AddCall();
	EXPECT_TRUE(NormalizeTypedExpressions(Expressions, Outputs));
	for (auto* Expression : Expressions) MarkAsGarbage(Expression);
	Expressions.clear();
	FMaterialExpressionInput Aggregate;
	for (uint32 Index = 0; Index < 20; ++Index)
	{
		auto* Call = AddCall();
		const FMaterialExpressionInput CallResult{Call, 0, Signature.Outputs[0].Id};
		if (!Aggregate.IsConnected()) { Aggregate = CallResult; continue; }
		auto* Sum = NewObject<DMaterialExpressionAdd>();
		Sum->Id = FGuid::NewGuid(); Sum->A = Aggregate; Sum->B = CallResult;
		Expressions.push_back(Sum); Aggregate = {Sum};
	}
	Outputs.Get(EMaterialProperty::MP_Metallic) = Aggregate;
	ASSERT_TRUE(NormalizeTypedExpressions(Expressions, Outputs));
	auto* ExcessCall = AddCall();
	auto* ExcessSum = NewObject<DMaterialExpressionAdd>();
	ExcessSum->Id = FGuid::NewGuid(); ExcessSum->A = Aggregate;
	ExcessSum->B = {ExcessCall, 0, Signature.Outputs[0].Id};
	Expressions.push_back(ExcessSum); Outputs.Get(EMaterialProperty::MP_Metallic) = {ExcessSum};
	const auto Excessive = NormalizeTypedExpressions(Expressions, Outputs);
	EXPECT_FALSE(Excessive);
	ASSERT_FALSE(Excessive.Diagnostics.empty());
	for (auto* Expression : Expressions) MarkAsGarbage(Expression);
	Expressions.clear();
	for (uint32 Index = 0; Index <= MaterialProgramMaxNodeCount; ++Index)
	{
		auto* Value = NewObject<DMaterialExpressionScalarConstant>();
		Value->Id = FGuid::NewGuid(); Expressions.push_back(Value);
	}
	EXPECT_FALSE(NormalizeTypedExpressions(Expressions, {}));
	for (auto* Expression : Expressions) MarkAsGarbage(Expression);
	for (auto* Expression : Body) MarkAsGarbage(Expression);
	MarkAsGarbage(Function); CollectGarbage(Durin::EObjectFlags::Standalone);
}
