#include "../../../../../Source/Runtime/Engine/Private/Materials/MaterialIRBuilder.h"
#include "../../../../../Source/Runtime/Engine/Private/Materials/MaterialValueEmitter.h"
#include "MaterialExpressionRecipeTestSupport.h"
#include "AssetForge/Builtins/PBRSurfaceMaterial.h"
#include "../../../MaterialTestCompilation.h"
#include "Shader/MaterialShader.h"
#include "ShaderCore.h"
#include "MaterialShaderRegistrationTestFixture.h"
#include "Materials/MaterialAttributeDefinitionMap.h"
#include "Materials/MaterialExpression.h"
#include "Materials/MaterialExpressionBuild.h"
#include "Materials/MaterialExpressionMaterialAttributes.h"
#include "Materials/MaterialExpressionArithmetic.h"
#include "Materials/MaterialExpressionSwitch.h"
#include "Materials/MaterialExpressionIO.h"
#include "Materials/MaterialExpressionParameter.h"
#include "Materials/MaterialExpressionScalarParameter.h"
#include "Materials/MaterialExpressionConstant.h"
#include "Materials/MaterialExpressionVector.h"
#include "Materials/MaterialExpressionScene.h"
#include "Materials/MaterialExpressionSingleLayerWaterOutput.h"
#include "Shader/ShaderCompilingManager.h"
#include "Materials/MaterialCompileTypes.h"
#include "MetalShaderFormat.h"
#include "Materials/MaterialShaderMap.h"
#include "Materials/PostProcessMaterialCompatibility.h"
#include "AssetForge/Builtins/PBRMaterialParameters.h"
#include "MaterialProgramTestFixture.h"
#include "Materials/MaterialTranslatedProgram.h"
#include "Materials/MaterialTranslation.h"
#include "Tasks/TaskScheduler.h"
#include "Misc/StringConvert.h"
#include "Shader/ShaderDiagnostics.h"
#include "NativeTestEnvironmentVariable.h"
#include "Components/StaticMeshComponent.h"
#include "Components/InstancedStaticMeshComponent.h"
#include "DObject/Class.h"
#include "DObject/Package.h"
#include "DObject/Property.h"
#include "DObject/TransactionSerialization.h"
#include "Misc/MountPathTestSupport.h"
#include "NativeTestSupport.h"

namespace
{
	using namespace Durin;

	auto FindCompiledMaterialStage(const Durin::FMaterialShaderMap& Map, std::string_view Name) -> const Durin::FShaderCode&
	{
		return std::ranges::find(Map.CompiledShaders, Name, [](const auto& Product) { return Product.Stage->SourceEntryPoint; })->Stage;
	}

}


TEST(FMaterialSceneTextureTests, BlendCompatibilityRequiresMatchingProgramsOrValidCookedMaps)
{
	using namespace Durin;
	FMaterialShaderMap A, B;
	EXPECT_FALSE(CanBlendPostProcessPrograms(nullptr, &B));
	EXPECT_FALSE(CanBlendPostProcessPrograms(&A, nullptr));
	EXPECT_FALSE(CanBlendPostProcessPrograms(&A, &B));
	A.ShaderMapId.Digest.HashLow = 1;
	B.ShaderMapId.Digest.HashLow = 2;
	EXPECT_FALSE(CanBlendPostProcessPrograms(&A, &B));
	B.ShaderMapId = A.ShaderMapId;
	EXPECT_TRUE(CanBlendPostProcessPrograms(&A, &B));
	A.MaterialIdentity.HashLow = 3;
	B.MaterialIdentity.HashLow = 4;
	EXPECT_FALSE(CanBlendPostProcessPrograms(&A, &B));
	B.ShaderMapId.Digest.HashLow++;
	B.MaterialIdentity = A.MaterialIdentity;
	EXPECT_TRUE(CanBlendPostProcessPrograms(&A, &B));
}

TEST(FMaterialCompilerTests, DetachedTextBudgetAppliesBeforeDeadCodeElimination)
{
	using namespace Durin;
	auto Input = MakeSyntheticMaterialCompilerInput();
	Input.IR = MakeDefaultMaterialCompilerIR();
	const auto Call = MIR::FShaderFunctionCall({.Result = {EMaterialProgramValueType::Float},
		.Body = std::string(MaterialProgramMaxStringBytes - 9, ' ') + "return 0;"});
	ASSERT_TRUE(Call.IsValid());
	for (size_t I = 0; I < MaterialProgramMaxInputTextBytes / MaterialProgramMaxStringBytes; ++I)
		MIR::FModuleBuilder::Append(Input.IR, MIR::MakeValue(Call));
	ASSERT_TRUE(PrepareMaterialProgram(Input));
	MIR::FModuleBuilder::Append(Input.IR, MIR::MakeValue(MIR::FParameter{MIR::EParameter::Parameter, "X"}));
	const auto Rejected = PrepareMaterialProgram(Input);
	ASSERT_FALSE(Rejected);
	ASSERT_FALSE(Rejected.Diagnostics.empty());
	EXPECT_EQ(Rejected.Diagnostics.front().Message, "Material IR input text exceeds the supported byte bound.");
}

TEST(FMaterialCompilerTests, GeneratedSourceBudgetRejectsOneExtraByteWithoutPublishing)
{
	using namespace Durin;
	using Type = EMaterialProgramValueType;
	const auto Build = [](size_t Padding) {
		auto Input = MakeSyntheticMaterialCompilerInput();
		Input.IR = MakeDefaultMaterialCompilerIR();
		Input.Parameters.clear();
		MIR::FValueEmitter E(Input.IR);
		uint32 Previous = MIR::InvalidIndex;
		for (uint32 I = 0; I < MaterialProgramMaxDepth; ++I)
		{
			MIR::FShaderFunction Function{.Result = {Type::Float}};
			if (I) Function.Parameters.push_back(Type::Float);
			Function.Body = std::format("return {}; // {}", I ? "arg0" : "0.0", I);
			const auto Count = std::min(Padding, MaterialProgramMaxStringBytes - Function.Body.size());
			Function.Body.append(Count, ' ');
			Padding -= Count;
			const std::array Args{Previous};
			Previous = E.Emit(MIR::FShaderFunctionCall(std::move(Function)), Type::Float, std::span(Args).first(I ? 1 : 0)).value();
		}
		EXPECT_EQ(Padding, 0u);
		auto& Root = MIR::FModuleBuilder::Attribute(Input.IR, EMaterialProperty::MP_Roughness);
		Root.bExpression = true;
		Root.ExpressionIndex = E.ValueIndex(Previous);
		return Input;
	};
	// Calibrate against the real generator so changes in boilerplate do not pin source bytes.
	const auto Size = [](const MIR::FCompilerInput& Input) {
		const auto Requests = MakeMaterialShaderStageRequests(MaterialBuildPrivate::TranslateMaterialInput(Input));
		size_t Largest = 0;
		for (const auto& Request : Requests) Largest = std::max(Largest, Request.Source.size());
		return Largest;
	};
	const auto Base = Size(Build(0));
	ASSERT_GT(Base, 0u);
	ASSERT_LT(Base, MaterialProgramMaxSourceBytes);
	const auto Padding = MaterialProgramMaxSourceBytes - Base;
	EXPECT_EQ(Size(Build(Padding)), MaterialProgramMaxSourceBytes);
	const auto Oversized = Build(Padding + 1);
	ASSERT_TRUE(PrepareMaterialProgram(Oversized));
	EXPECT_EQ(Size(Oversized), 0u);
	std::vector<FMaterialProgramDiagnostic> Diagnostics;
	EXPECT_FALSE(Testing::CompileMaterial(Oversized, &Diagnostics));
	ASSERT_FALSE(Diagnostics.empty());
	EXPECT_TRUE(Diagnostics.front().Message.contains("Generated material Slang exceeds"));
}

TEST(FMaterialAttributeContractTests, FrozenDefinitionsOwnTypesStagesDefaultsAndBlendPolicy)
{
	using namespace Durin;
	const auto Definitions = FMaterialAttributeDefinitionMap::GetDefinitions();
	ASSERT_EQ(Definitions.size(), 13u);
	std::unordered_set<FGuid> IDs;
	for (const auto& Definition : Definitions)
	{
		EXPECT_TRUE(IDs.insert(Definition.AttributeID).second);
		EXPECT_EQ(FMaterialAttributeDefinitionMap::Find(Definition.Property), &Definition);
		EXPECT_EQ(FMaterialAttributeDefinitionMap::Find(Definition.AttributeID), &Definition);
	}
	EXPECT_EQ(FMaterialAttributeDefinitionMap::GetID(EMaterialProperty::MP_WorldPositionOffset), (FGuid{0x4d415454,0x52505250,1,9}));
	const auto* Normal = FMaterialAttributeDefinitionMap::Find(EMaterialProperty::MP_Normal);
	EXPECT_EQ(Normal->DefaultValue, (FMaterialProgramLiteral{0,0,1}));
	EXPECT_EQ(FMaterialAttributeDefinitionMap::Find(EMaterialProperty::MP_WorldPositionOffset)->Semantics.Stages, EMaterialEvaluationStage::Vertex);
	const auto Unlit = FMaterialAttributeDefinitionMap::GetActiveProperties(EMaterialDomain::Surface, {.ShadingModel = EMaterialShadingModel::Unlit});
	EXPECT_FALSE(std::ranges::contains(Unlit, EMaterialProperty::MP_BaseColor));
	EXPECT_TRUE(std::ranges::contains(Unlit, EMaterialProperty::MP_EmissiveColor));
}

TEST(FMaterialAttributeContractTests, DetachedRootsRejectMalformedSchemaBeforeIndexedAccess)
{
	using namespace Durin;
	const auto Base = MakeSyntheticMaterialCompilerInput();
	for (uint32 Case = 0; Case < 7; ++Case)
	{
		auto Input = Base;
		if (Case == 0) MIR::FModuleBuilder::Attributes(Input.IR).pop_back();
		if (Case == 1) MIR::FModuleBuilder::Attributes(Input.IR).back().AttributeID = MIR::FModuleBuilder::Attributes(Input.IR).front().AttributeID;
		if (Case == 2) MIR::FModuleBuilder::Attributes(Input.IR).front().AttributeID = {99,98,97,96};
		if (Case == 3) MIR::FModuleBuilder::Attributes(Input.IR).front().Type = EMaterialProgramValueType::Float;
		if (Case == 4) MIR::FModuleBuilder::Attribute(Input.IR, EMaterialProperty::MP_WorldPositionOffset).LegalStages = EMaterialEvaluationStage::Pixel;
		if (Case == 5) MIR::FModuleBuilder::CustomOutputs(Input.IR).push_back(MIR::FModuleBuilder::Attributes(Input.IR).front());
		if (Case == 6) MIR::FModuleBuilder::CustomOutput(Input.IR, SingleLayerWater::Scattering).Type = EMaterialProgramValueType::Float;
		const auto Before = Input.IR;
		const auto Invalid = PrepareMaterialProgram(Input);
		EXPECT_FALSE(Invalid);
		EXPECT_FALSE(Invalid.Diagnostics.empty());
		EXPECT_EQ(Input.IR, Before);
	}
}

TEST(FMaterialAttributeContractTests, GuidRootOrderPreservesProgramIdentity)
{
	using namespace Durin;
	auto Input = MakeSyntheticMaterialCompilerInput();
	const auto First = PrepareMaterialProgram(Input);
	ASSERT_TRUE(First);
	std::ranges::reverse(MIR::FModuleBuilder::Attributes(Input.IR));
	const auto Reordered = PrepareMaterialProgram(Input);
	ASSERT_TRUE(Reordered);
	EXPECT_EQ(First.Identity, Reordered.Identity);
}

TEST(FMaterialShaderStageTests, SameTypePermutationsCompileReuseAndResolveIndependently)
{
	using namespace Durin;
	auto Input = MakeSyntheticMaterialCompilerInput();
	Input.StaticProperties.GeometryUsage = 8;
	Input.StaticProperties.PassUsage = 3;
	ASSERT_TRUE(BuildDefaultMaterialCompilerEnvironment(Input.Environment, VulkanShaderTarget));
	Input.Environment.Quality = EMaterialQualityLevel::Low;
	const auto Compiled = Testing::CompileMaterial(Input);
	ASSERT_TRUE(Compiled);
	const auto& Map = *Compiled;
	const auto& Type = FM15TestVertexShader::StaticType();
	const auto* Factory = GetM15TestFactory();
	const auto First = Map.FindShaderIndex(Type, Factory, 37);
	const auto Second = Map.FindShaderIndex(Type, Factory, 38);
	ASSERT_TRUE(First && Second);
	ASSERT_NE(*First, *Second);
	EXPECT_FALSE(Map.FindShaderIndex(Type, Factory, 39));
	EXPECT_NE(Map.CompiledShaders[*First].InputHash, Map.CompiledShaders[*Second].InputHash);
	EXPECT_NE(Map.CompiledShaders[*First].Stage.GetCodeHash(), Map.CompiledShaders[*Second].Stage.GetCodeHash());
	EXPECT_TRUE(Map.IsComplete(Map.RequiredEntries));
	const FShaderType* ShaderType = &Type;
	for (const size_t Slot : {*First, *Second})
	{
		const auto& Contract = Map.CompilationOutput.Entries[Slot];
		FMaterialShaderTypes Request;
		Request.AddShaderType(ShaderType, Contract.Shader.PermutationId);

		FMaterialShaders Runtime;
		ASSERT_TRUE(Compiled->TryGetShaders(Request, Factory, Runtime));
	}

	FMaterialShaderMap Prior(Map);
	Prior.CompiledShaders.erase(Prior.CompiledShaders.begin() + *First);
	EXPECT_FALSE(Prior.FinalizeContent());
	auto Translation = MaterialBuildPrivate::TranslateMaterialInput(Input);
	ASSERT_TRUE(Translation);
	auto Jobs = PrepareMaterialShaderJobs(Translation, &Prior);
	ASSERT_TRUE(Jobs) << Jobs.error();
	ASSERT_EQ(Jobs->size(), 1u);
	EXPECT_EQ(Jobs->front().MaterialStage->Variant, Map.CompiledShaders[*First].Variant);
	EXPECT_TRUE(Translation.CompiledShaders[*Second].Stage.GetCode().SharesStorageWith(Map.CompiledShaders[*Second].Stage.GetCode()));

	FMaterialShaderMap Swapped(Map);
	std::swap(Swapped.CompiledShaders[*First], Swapped.CompiledShaders[*Second]);
	EXPECT_FALSE(Swapped.FinalizeContent());
	EXPECT_FALSE(Swapped.IsComplete(Map.RequiredEntries));
}

TEST(FMaterialShaderStageTests, RegisteredFactoryPolicyCompilesAndRejectsEntryOnlySubstitution)
{
	using namespace Durin;
	auto Input = MakeSyntheticMaterialCompilerInput();
	Input.StaticProperties.GeometryUsage = 8;
	Input.StaticProperties.PassUsage = 1;
	const auto Environment = BuildDefaultMaterialCompilerEnvironment(Input.Environment, VulkanShaderTarget);
	ASSERT_TRUE(Environment) << Environment.error();
	Input.Environment.Quality = EMaterialQualityLevel::Low;
	const auto Translation = MaterialBuildPrivate::TranslateMaterialInput(Input);
	ASSERT_TRUE(Translation);
	ASSERT_EQ(Translation.Selection->GetVariants().size(), 2u);
	EXPECT_TRUE(std::ranges::contains(Translation.Selection->GetVariants(), std::string("FM15TestVertexShader"), &FMaterialShaderVariant::ShaderType));
	const auto Requests = MakeMaterialShaderStageRequests(Translation);
	const auto Vertex = std::ranges::find_if(Requests, [](const auto& R) { return R.Frequencies[0] == EShaderFrequency::Vertex; });
	ASSERT_NE(Vertex, Requests.end());
	EXPECT_TRUE(std::ranges::any_of(Vertex->Macros, [](const auto& M) { return M.Name == "DURIN_M15_VF_PROOF" && M.Value == "37"; }));
	EXPECT_TRUE(std::ranges::any_of(Vertex->Macros, [](const auto& M) { return M.Name == "DURIN_M15_POLICY_PROOF"; }));
	ASSERT_FALSE(Vertex->AdditionalSourceTrees.empty());
	auto CorruptSource = *Vertex;
	CorruptSource.AdditionalSourceTrees[0].ContentHash.HashLow ^= 1;
	const auto RejectedSource = FShaderCompilingManager::Get().CompileGeneratedSync(CorruptSource);
	EXPECT_FALSE(RejectedSource);
	const auto Compiled = Testing::CompileMaterial(Input);
	ASSERT_TRUE(Compiled);
	const auto& Map = *Compiled;
	EXPECT_EQ(Map.RequiredEntries, Translation.Selection->GetVariants());
	const auto Entry = std::ranges::find_if(Map.GetCompilationOutput().Entries, [](const auto& E) { return E.Shader.ShaderType == "FM15TestVertexShader"; });
	ASSERT_NE(Entry, Map.GetCompilationOutput().Entries.end());
	ASSERT_TRUE(Entry->Mesh);
	EXPECT_EQ(Entry->Mesh->VertexFactoryType, "M15TestVertexFactory");
	const FShaderType* Type = &FM15TestVertexShader::StaticType();
	FMaterialShaderTypes Admission;
	Admission.AddShaderType(Type, 37);

	FMaterialShaders Accepted;
	ASSERT_TRUE(Compiled->TryGetShaders(Admission, GetM15TestFactory(), Accepted));
    ASSERT_TRUE(Accepted);
    const auto* Runtime = TMaterialShaderRef<FM15TestVertexShader>(Accepted).GetShader();
    ASSERT_NE(Runtime, nullptr);
    const auto& Bindings = Runtime->GetShaderMap()->GetResource()->GetStage(Runtime->GetResourceIndex())->Reflection.ResourceBindings;
    const auto Offset = std::ranges::find(Bindings, "M15Offset", &FShaderResourceBinding::Name);
    ASSERT_NE(Offset, Bindings.end());
    EXPECT_FALSE(std::ranges::contains(Bindings, "M15Unused", &FShaderResourceBinding::Name));
    auto Buffer = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create("VFExtension", 64, 16, EBufferUsageFlags::UniformBuffer));
    EXPECT_FALSE(std::ranges::contains(Runtime->GetParameterBindings(), std::string("M15Offset"), &FShaderParameterBinding::Name));
    FM15Binding Element;
    std::vector<FRHIShaderParameterResource> Submitted;
    ASSERT_FALSE(Runtime->GetElementShaderBindings(Element, Submitted));
    for (uint32 ByteOffset : {16u, 32u})
    {
        Element.Offset = {Buffer.GetReference(), ByteOffset, 16};
        Submitted.clear();
        ASSERT_TRUE(Runtime->GetElementShaderBindings(Element, Submitted));
        ASSERT_EQ(Submitted.size(), 1u);
        EXPECT_EQ(Submitted[0].Resource, Buffer.GetReference());
        EXPECT_EQ(Submitted[0].SetIndex, Offset->SetIndex);
        EXPECT_EQ(Submitted[0].BindingIndex, Offset->BindingIndex);
        EXPECT_EQ(Submitted[0].Offset, ByteOffset);
    }
	Admission = {};
	Admission.AddShaderType(Type, 38);
	EXPECT_FALSE(Compiled->TryGetShaders(Admission, GetM15TestFactory(), Accepted));
	EXPECT_FALSE(Accepted);
	Admission = {};
	Admission.AddShaderType(Type, 37);
	EXPECT_FALSE(Compiled->TryGetShaders(Admission, nullptr, Accepted));
	// Local and extension factories both use VertexMain. The local pass type was excluded above.
	const auto& Types = FShaderType::GetTypeList();
	const auto LocalType = std::ranges::find_if(Types, [](const auto* Shader) {
		return Shader->GetName() == "FStaticMeshVertexShader";
	});
	ASSERT_NE(LocalType, Types.end());
	ASSERT_EQ((*LocalType)->GetEntryPoint(), Type->GetEntryPoint());
	const auto* Local = FindMaterialShaderEntry((*LocalType)->GetName());
	ASSERT_TRUE(Local && Local->VertexFactory);
	EXPECT_FALSE(Map.FindShaderIndex(**LocalType, Local->VertexFactory, Local->PermutationId));
	EXPECT_FALSE(Map.FindShaderIndex(*Type, Local->VertexFactory, Admission.GetPermutationId(EShaderFrequency::Vertex)));
	EXPECT_FALSE(Compiled->TryGetShaders(Admission, Local->VertexFactory, Accepted));
	Input.Environment.Quality = EMaterialQualityLevel::High;
	EXPECT_FALSE(std::ranges::contains(SelectMaterialShaderEntries(Input.StaticProperties, true, Input.IR.Domain, &Input.Environment), std::string("FM15TestVertexShader"), &FMaterialShaderVariant::ShaderType));
	Input.Environment.Quality = EMaterialQualityLevel::Low;
	Input.StaticProperties.GeometryUsage = 9;
	const auto SameEntry = Testing::CompileMaterial(Input);
	ASSERT_TRUE(SameEntry);
	EXPECT_EQ(std::ranges::count(SameEntry->CompiledShaders, std::string("VertexMain"), [](const auto& Product) { return Product.Stage->SourceEntryPoint; }), 2);
	const auto& Both = *SameEntry;
	EXPECT_TRUE(SameEntry->TryGetShaders(Admission, GetM15TestFactory(), Accepted));
	auto Swapped = Both.CompiledShaders;
	std::swap(Swapped[0], Swapped[2]);
	EXPECT_FALSE(ValidateMaterialCompilationOutput(Both.GetCompilationOutput(), Both.Target, Swapped));
}

TEST(FMaterialShaderStageTests, UnrelatedPixelViewReadsDoNotMakeCoverageOrVertexEntriesViewDependent)
{
	using namespace Durin;
	MIR::FCompilerInput Input{{.IR = MakeDefaultMaterialCompilerIR()}};
	ASSERT_TRUE(BuildDefaultMaterialCompilerEnvironment(Input.Environment));
	MIR::FModuleBuilder::Append(Input.IR, MIR::MakeValue(MIR::EExternal::Time, EMaterialProgramValueType::Float));
	MIR::FModuleBuilder::Append(Input.IR, MIR::MakeValue(MIR::EComposite::Splat3, EMaterialProgramValueType::Float3, {0}));
	auto& Root = MIR::FModuleBuilder::Attribute(Input.IR, EMaterialProperty::MP_EmissiveColor); Root.bExpression = true; Root.ExpressionIndex = 1;
	const auto Translation = MaterialBuildPrivate::TranslateMaterialInput(Input);
	ASSERT_TRUE(Translation) << FormatMaterialProgramDiagnostics(Translation.Diagnostics);
	EXPECT_TRUE(Translation.Requirements.bMaterialView);
	for (const auto& Entry : Translation.Entries)
		EXPECT_EQ(Entry.Requirements.Context.bMaterialView,
			Entry.Shader.ShaderType == "FSurfaceFragmentShader" || Entry.Shader.ShaderType == "FGBufferFragmentShader");
}

TEST(FMaterialShaderFunctionTests, NumericSignaturesIntersectStagesAndRejectInvalidCalls)
{
	using namespace Durin;
	using Type = EMaterialProgramValueType;
	using Stage = EMaterialEvaluationStage;
	const MIR::FShaderFunctionCall Call({{Type::Float, Stage::Pixel}, {Type::Float2}, "return arg0.x;"});
	const auto Resolve = [&](Type Input, Stage Available) {
		return ResolveMaterialProgramNodeSemantics(Call, Type::Float, std::array{FMaterialValueSemantics{Input, Available}});
	};
	const auto Valid = Resolve(Type::Float2, Stage::Both);
	ASSERT_TRUE(Valid);
	EXPECT_EQ(Valid->Stages, Stage::Pixel);
	EXPECT_FALSE(Resolve(Type::Float2, Stage::Vertex));
	EXPECT_FALSE(Resolve(Type::Float, Stage::Both));
	EXPECT_FALSE(ResolveMaterialProgramNodeSemantics(Call, Type::Float, {}));
	EXPECT_FALSE(GetMaterialProgramNodeSignature(Call, Type::Float3));
	EXPECT_FALSE(MIR::FShaderFunctionCall({{}, {Type::Texture2D}, "return 0;"}).IsValid());
	EXPECT_FALSE(MIR::FShaderFunctionCall({{}, {}, "#include \"other\""}).IsValid());
	EXPECT_FALSE(MIR::FShaderFunctionCall({{}, std::vector<Type>(MaterialProgramMaxNodeInputCount + 1), "return 0;"}).IsValid());
}

TEST(FMaterialShaderFunctionTests, SharedCallsAreEmittedOnceAndSourceChangesInvalidateOnlyUsers)
{
	using namespace Durin;
	using Type = EMaterialProgramValueType;
	MIR::FCompilerInput Input{{.IR = MakeDefaultMaterialCompilerIR()}};
	ASSERT_TRUE(BuildDefaultMaterialCompilerEnvironment(Input.Environment));
	const auto Build = [&](std::string Body) {
		Input.IR = MakeDefaultMaterialCompilerIR();
		MIR::FValueEmitter E(Input.IR);
		const auto Time = E.Emit(MIR::EExternal::Time, Type::Float, {}).value();
		const auto Call = [&] {
			return E.Emit(MIR::FShaderFunctionCall({{Type::Float3}, {Type::Float}, Body}), Type::Float3, std::array{Time}).value();
		};
		const auto Sum = E.Emit(MIR::FOperator{MIR::EOperator::Add}, Type::Float3, std::array{Call(), Call()}).value();
		auto& Root = MIR::FModuleBuilder::Attribute(Input.IR, EMaterialProperty::MP_EmissiveColor);
		Root.bExpression = true;
		Root.ExpressionIndex = E.ValueIndex(Sum);
	};
	Build("return arg0.xxx;");
	const auto Original = MaterialBuildPrivate::TranslateMaterialInput(Input);
	ASSERT_TRUE(Original) << FormatMaterialProgramDiagnostics(Original.Diagnostics);
	ASSERT_EQ(Original.TranslationData->IR.GetValues().size(), 3u);
	const auto Before = MakeMaterialShaderStageRequests(Original);
	ASSERT_FALSE(Before.empty());
	Build("return -arg0.xxx;");
	const auto Changed = MaterialBuildPrivate::TranslateMaterialInput(Input);
	ASSERT_TRUE(Changed);
	EXPECT_NE(Original.Identity, Changed.Identity);
	const auto After = MakeMaterialShaderStageRequests(Changed);
	ASSERT_EQ(Before.size(), After.size());
	size_t Users = 0;
	for (size_t I = 0; I < Before.size(); ++I)
	{
		const auto& Source = Before[I].Source;
		const bool UsesFunction = Source.contains("return arg0.xxx;");
		EXPECT_EQ(UsesFunction, After[I].Source.contains("return -arg0.xxx;"));
		EXPECT_EQ(UsesFunction, Before[I].VirtualPath != After[I].VirtualPath);
		if (!UsesFunction) continue;
		++Users;
		EXPECT_EQ(Before[I].Frequencies.front(), EShaderFrequency::Fragment);
		// One declaration and one shared call.
		const auto Call = Source.rfind("MaterialFn_");
		ASSERT_NE(Call, std::string::npos);
		EXPECT_EQ(Source.find("MaterialFn_", Source.find("MaterialFn_") + 1), Call);
	}
	EXPECT_GT(Users, 0u);
}

TEST(FMaterialCustomDataTests, NumericRangesAndStableInstanceSnapshotsAreAtomic)
{
	using namespace Durin;
	TStrongObjectPtr<DInstancedStaticMeshComponent> Component(NewObject<DInstancedStaticMeshComponent>());
	const std::array<float, 4> Values{1.f, 2.f, 3.f, 4.f};
	ASSERT_TRUE(Component->SetCustomPrimitiveData(28, Values));
	const auto Before = Component->GetCustomPrimitiveData();
	EXPECT_FALSE(Component->SetCustomPrimitiveData(29, Values));
	const std::array<float, 2> NonFinite{9.f, std::numeric_limits<float>::infinity()};
	EXPECT_FALSE(Component->SetCustomPrimitiveData(0, NonFinite));
	EXPECT_EQ(Component->GetCustomPrimitiveData(), Before);
	std::array<FStaticMeshRenderInstance, 2> Instances{{{.Id = 11}, {.Id = 22}}};
	ASSERT_TRUE(Component->SetRenderInstances(Instances));
	const auto Original = Component->ExportRenderInstances();
	ASSERT_TRUE(Component->SetInstanceCustomData(22, 3, Values));
	EXPECT_EQ(Original[1].CustomData.Values[3], 0.f);
	EXPECT_EQ(Component->ExportRenderInstances()[1].CustomData.Values[3], 1.f);
	Instances[0].Id = 22;
	const auto Accepted = Component->ExportRenderInstances();
	EXPECT_FALSE(Component->SetRenderInstances(Instances));
	EXPECT_EQ(Component->ExportRenderInstances(), Accepted);
	Instances = {Accepted[1], Accepted[0]};
	ASSERT_TRUE(Component->SetRenderInstances(Instances));
	ASSERT_TRUE(Component->RemoveRenderInstance(11));
	EXPECT_EQ(Component->ExportRenderInstances().front().Id, 22u);
	EXPECT_EQ(Component->ExportRenderInstances().front().CustomData.Values[3], 1.f);
	EXPECT_FALSE(Component->SetInstanceCustomData(11, 0, Values));
	Instances[0].LocalToPrimitive = FMatrix(0.0);
	EXPECT_FALSE(Component->SetRenderInstances(Instances));
	Instances[0].LocalToPrimitive = FMatrix(1.0);
	Instances[0].LocalToPrimitive[0][3] = 1.0;
	EXPECT_FALSE(Component->SetRenderInstances(Instances));
	ASSERT_TRUE(Component->SetRenderInstances({}));
	EXPECT_TRUE(Component->ExportRenderInstances().empty());
	Component->ClearRenderInstances();
	EXPECT_TRUE(Component->ExportRenderInstances().empty());
}

TEST(FMaterialCustomDataTests, AuthoredRowsSurviveRemovalAndTransactionRestore)
{
	using namespace Durin;
	Testing::FScopedMountRegistryFixture Mounts;
	const auto Directory = Testing::CreateTestFixtureDirectory("InstanceAuthoring");
	Testing::RegisterMountPointForTests("/InstanceAuthoring/", Directory.generic_string() + "/");
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/InstanceAuthoring/Rows", Path));
	TStrongObjectPtr<DPackage> Package(CreatePackage(Path));
	ASSERT_TRUE(Package);
	TStrongObjectPtr<DInstancedStaticMeshComponent> Component(NewObject<DInstancedStaticMeshComponent>(Package.Get()));
	std::array<FStaticMeshRenderInstance, 3> Rows{{{.Id = 90}, {.Id = 2}, {.Id = 75}}};
	Rows[2].LocalToPrimitive[3] = FVector4(1, 2, 3, 1);
	Rows[2].CustomData.Values[31] = 5.f;
	ASSERT_TRUE(Component->SetRenderInstances(Rows));
	const auto Saved = CaptureSerializedObject(*Component);
	ASSERT_TRUE(Saved) << Saved.error();
	Package->ClearDirty();
	EXPECT_TRUE(Component->SetInstanceCustomData(75, 31, std::array{5.f}));
	EXPECT_TRUE(Component->SetRenderInstances(Rows));
	EXPECT_FALSE(Component->SetInstanceCustomData(75, 31, std::array{2.f, 3.f}));
	EXPECT_FALSE(Component->SetInstanceCustomData(75, 0, std::array{2.f, std::numeric_limits<float>::infinity()}));
	EXPECT_FALSE(Component->RemoveRenderInstance(17));
	EXPECT_FALSE(Package->IsDirty());
	EXPECT_TRUE(std::ranges::equal(Component->ExportRenderInstances(), Rows));

	ASSERT_TRUE(Component->RemoveRenderInstance(2));
	ASSERT_TRUE(Component->SetInstanceCustomData(75, 31, std::array{0.f}));
	EXPECT_TRUE(Package->IsDirty());
	auto Edited = Component->ExportRenderInstances();
	ASSERT_EQ(Edited.size(), 2u);
	EXPECT_EQ(Edited[0], Rows[0]);
	EXPECT_EQ(Edited[1].Id, 75u);
	EXPECT_EQ(Edited[1].CustomData, FPrimitiveCustomData{});

	Package->ClearDirty();
	ASSERT_NO_THROW(LoadSerializedObject(*Component, *Saved));
	EXPECT_FALSE(Package->IsDirty());
	EXPECT_TRUE(std::ranges::equal(Component->ExportRenderInstances(), Rows));
	ASSERT_TRUE(Component->SetInstanceCustomData(2, 3, std::array{7.f}));
	EXPECT_TRUE(Package->IsDirty());
	Rows[1].CustomData.Values[3] = 7.f;
	EXPECT_TRUE(std::ranges::equal(Component->ExportRenderInstances(), Rows));
}

TEST(FMaterialCustomDataTests, InvalidInstanceArchivesPreserveRowsAndStableIds)
{
	using namespace Durin;
	TStrongObjectPtr<DInstancedStaticMeshComponent> Component(NewObject<DInstancedStaticMeshComponent>());
	const std::array<FStaticMeshRenderInstance, 2> Rows{{{.Id = 4}, {.Id = 9}}};
	ASSERT_TRUE(Component->SetRenderInstances(Rows));
	// Construct malformed archives through reflection without relaxing the public setter.
	const auto* Property = Component->GetClass()->FindPropertyByName("PerInstanceData");
	ASSERT_TRUE(Property);
	auto& Stored = *Property->ContainerPtrToValuePtr<std::vector<FInstancedStaticMeshInstance>>(Component.Get());
	Stored.back().Id = 4;
	const auto Duplicate = CaptureSerializedObject(*Component);
	ASSERT_TRUE(Duplicate);
	Stored.back().Id = 9;
	Stored.back().CustomData.resize(PrimitiveCustomDataFloatCount + 1);
	const auto Oversize = CaptureSerializedObject(*Component);
	ASSERT_TRUE(Oversize);
	Stored.back().CustomData.clear();

	EXPECT_THROW(LoadSerializedObject(*Component, *Duplicate), std::runtime_error);
	EXPECT_THROW(LoadSerializedObject(*Component, *Oversize), std::runtime_error);
	EXPECT_TRUE(std::ranges::equal(Component->ExportRenderInstances(), Rows));
	ASSERT_TRUE(Component->SetInstanceCustomData(9, 0, std::array{3.f}));
	EXPECT_EQ(Component->ExportRenderInstances().back().CustomData.Values[0], 3.f);
}

TEST(FMaterialCustomDataTests, TypedCrossSlotReadsCompileWithoutMaterialParameters)
{
	using namespace Durin;
	MIR::FCompilerInput Input;
	Input.IR = MakeDefaultMaterialCompilerIR();
	ASSERT_TRUE(BuildDefaultMaterialCompilerEnvironment(Input.Environment));
	auto Add = [&](MIR::FPendingValue Node) {
		return MIR::FModuleBuilder::Append(Input.IR, std::move(Node));
	};
	const auto Color = Add(MIR::MakeValue(MIR::FCustomDataRead{3, MIR::ECustomData::InstanceCustomData}, EMaterialProgramValueType::Float3));
	const auto Offset = Add(MIR::MakeValue(MIR::FCustomDataRead{29, MIR::ECustomData::PrimitiveCustomData}, EMaterialProgramValueType::Float3));
	MIR::FModuleBuilder::Attribute(Input.IR, EMaterialProperty::MP_EmissiveColor).bExpression = true;
	MIR::FModuleBuilder::Attribute(Input.IR, EMaterialProperty::MP_EmissiveColor).ExpressionIndex = Color;
	MIR::FModuleBuilder::Attribute(Input.IR, EMaterialProperty::MP_WorldPositionOffset).bExpression = true;
	MIR::FModuleBuilder::Attribute(Input.IR, EMaterialProperty::MP_WorldPositionOffset).ExpressionIndex = Offset;

	const auto Compiled = Testing::CompileMaterial(Input);
	ASSERT_TRUE(Compiled);
	EXPECT_EQ(Compiled->CompiledShaders.size(), GetDefaultMaterialShaderEntries().size());
	EXPECT_TRUE(Compiled->GetUniformExpressionSet().ActiveParameters.empty());
	EXPECT_NE(Durin::GenerateMaterialProgramSlang(*Compiled).Source.find("nointerpolation float4 customInstanceData"), std::string::npos);
	for (uint32 Width = 0; Width < 4; ++Width)
	{
		auto Read = MIR::MakeValue(MIR::FCustomDataRead{31 - Width, MIR::ECustomData::InstanceCustomData}, static_cast<EMaterialProgramValueType>(Width));
		EXPECT_TRUE(Read->HasValidInstruction());
		Read = MIR::MakeValue(MIR::FCustomDataRead{32 - Width, MIR::ECustomData::InstanceCustomData}, static_cast<EMaterialProgramValueType>(Width));
		EXPECT_FALSE(Read->HasValidInstruction());
	}
	auto Changed = Input;
	MIR::FModuleBuilder::Replace(Changed.IR, Color, MIR::MakeValue(MIR::FCustomDataRead{4, MIR::ECustomData::InstanceCustomData}, Input.IR.GetValues()[Color].ResultType));
	const auto First = PrepareMaterialProgram(Input), Second = PrepareMaterialProgram(Changed);
	ASSERT_TRUE(First && Second);
	EXPECT_NE(First.Identity, Second.Identity);
}

TEST(FMaterialShaderStageTests, GeometryPassSelectionProducesExactStageRequests)
{
	using namespace Durin;
	MIR::FCompilerInput Input{{.IR = MakeDefaultMaterialCompilerIR()}};
	ASSERT_TRUE(BuildDefaultMaterialCompilerEnvironment(Input.Environment));
	for (uint8 Geometry = 1; Geometry <= 7; ++Geometry)
		for (uint8 Passes = 1; Passes <= 15; ++Passes)
			for (bool Editor : {false, true})
			{
				SCOPED_TRACE(std::format("geometry={} passes={} editor={}", Geometry, Passes, Editor));
				Input.StaticProperties.GeometryUsage = Geometry;
				Input.StaticProperties.PassUsage = Passes;
				Input.Environment.bIncludeEditorPasses = Editor;
				if ((Geometry & 4) && !(Geometry & 1))
				{
					EXPECT_FALSE(ValidateMaterialStaticProperties(Input.StaticProperties));
					continue;
				}
				ASSERT_TRUE(ValidateMaterialStaticProperties(Input.StaticProperties));
				const uint8 EffectivePasses = Passes & (Editor ? 15 : 7);

				const auto Translation = MaterialBuildPrivate::TranslateMaterialInput(Input);
				ASSERT_TRUE(Translation);
				const auto Requests = MakeMaterialShaderStageRequests(Translation);
				size_t Expected = std::popcount(uint8((Geometry & 3) ? EffectivePasses : (EffectivePasses & 2)));
				if (EffectivePasses)
				{
					Expected += bool(Geometry & 1) + bool(Geometry & 2);
				}
				EXPECT_EQ(Requests.size(), Expected);
				for (const auto& Request : Requests)
				{
					ASSERT_EQ(Request.EntryPoints.size(), 1u);
					EXPECT_EQ(Request.Frequencies.size(), 1u);
					if (!Editor) EXPECT_NE(Request.EntryPoints.front(), "HitProxyFragmentMain");
				}
			}
	Input.StaticProperties.GeometryUsage = 0;
	EXPECT_FALSE(ValidateMaterialStaticProperties(Input.StaticProperties));
	Input.StaticProperties.GeometryUsage = 128;
	EXPECT_FALSE(ValidateMaterialStaticProperties(Input.StaticProperties));
	Input.StaticProperties = {}; Input.StaticProperties.PassUsage = 16;
	EXPECT_FALSE(ValidateMaterialStaticProperties(Input.StaticProperties));
}

TEST(FMaterialShaderStageTests, PixelEditsShareVertexProductsAndRequiredSetsAdmitAtomically)
{
	using namespace Durin;
	Testing::FScopedEnvironmentVariable Backend("DURIN_RHI_BACKEND", "vulkan");
	MIR::FCompilerInput Input{{.IR = MakeDefaultMaterialCompilerIR()}};
	ASSERT_TRUE(BuildDefaultMaterialCompilerEnvironment(Input.Environment));
	const auto Cold = Testing::CompileMaterial(Input);
	ASSERT_TRUE(Cold);
	std::set<FXxHash128> UniqueCode;
	ASSERT_EQ(Cold->CompiledShaders.size(), 6u);
	const auto Layout = AcquireMaterialShaderMapLayout(Input.StaticProperties, Input.Environment, Input.IR.Domain);
	size_t InstanceCount = 0;
	for (const auto& Stage : Cold->CompiledShaders) UniqueCode.insert(Stage.Stage.GetCodeHash());
	EXPECT_EQ(UniqueCode.size(), 6u);
	const auto Warm = Testing::CompileMaterial(Input);
	ASSERT_EQ(Warm, Cold);
	MIR::FModuleBuilder::Attribute(Input.IR, EMaterialProperty::MP_EmissiveColor).Literal.X = 0.271828f;
	const auto Pixel = Testing::CompileMaterial(Input);
	ASSERT_TRUE(Pixel);
	EXPECT_NE(Cold->ShaderMapId, Pixel->ShaderMapId);
	for (size_t Index = 0; Index < Cold->CompiledShaders.size(); ++Index)
	{
		const auto& A = Cold->CompiledShaders[Index]; const auto& B = Pixel->CompiledShaders[Index];
		if (A.Stage->Frequency == EShaderFrequency::Vertex)
		{
			EXPECT_EQ(A.Stage.GetCodeHash(), B.Stage.GetCodeHash());
			EXPECT_TRUE(A.Stage.GetCode().SharesStorageWith(B.Stage.GetCode()));
		}
	}
	auto MakeRequests = [](const MIR::FCompilerInput& Value) {
		return MakeMaterialShaderStageRequests(MaterialBuildPrivate::TranslateMaterialInput(Value));
	};
	const auto OriginalRequests = MakeRequests(Input);
	auto SpecularChange = Input;
	MIR::FModuleBuilder::Attribute(SpecularChange.IR, EMaterialProperty::MP_Specular).Literal.X = .25f;
	const auto SpecularRequests = MakeRequests(SpecularChange);
	ASSERT_EQ(SpecularRequests.size(), OriginalRequests.size());
	for (size_t Index = 0; Index < OriginalRequests.size(); ++Index)
		if (OriginalRequests[Index].Frequencies.front() == EShaderFrequency::Vertex)
			EXPECT_EQ(OriginalRequests[Index].Source, SpecularRequests[Index].Source);
	auto VertexChange = Input; MIR::FModuleBuilder::Attribute(VertexChange.IR, EMaterialProperty::MP_WorldPositionOffset).Literal.X = 0.125f;
	const auto VertexRequests = MakeRequests(VertexChange);
	for (size_t Index = 0; Index < OriginalRequests.size(); ++Index)
		if (OriginalRequests[Index].Frequencies.front() == EShaderFrequency::Vertex) EXPECT_NE(OriginalRequests[Index].VirtualPath, VertexRequests[Index].VirtualPath);
		else EXPECT_EQ(OriginalRequests[Index].VirtualPath, VertexRequests[Index].VirtualPath);
	auto InterfaceChange = Input;
	MIR::FModuleBuilder::Append(InterfaceChange.IR, MIR::MakeValue(MIR::FCustomDataRead{3, MIR::ECustomData::InstanceCustomData}, EMaterialProgramValueType::Float3));
	auto& Emissive = MIR::FModuleBuilder::Attribute(InterfaceChange.IR, EMaterialProperty::MP_EmissiveColor);
	Emissive.bExpression = true; Emissive.ExpressionIndex = uint32(InterfaceChange.IR.GetValues().size() - 1);
	const auto InterfaceRequests = MakeRequests(InterfaceChange);
	ASSERT_EQ(InterfaceRequests.size(), 6u);
	for (size_t Index = 0; Index < OriginalRequests.size(); ++Index)
		if (OriginalRequests[Index].Frequencies.front() == EShaderFrequency::Vertex) EXPECT_NE(OriginalRequests[Index].VirtualPath, InterfaceRequests[Index].VirtualPath);
	auto LayoutChange = Input;
	const std::string ParameterId = "layoutchange";
	LayoutChange.Parameters.push_back({ParameterId, EMaterialParameterType::Scalar});
	MIR::FModuleBuilder::Append(LayoutChange.IR, MIR::MakeValue(MIR::FParameter{MIR::EParameter::Parameter, ParameterId}, EMaterialProgramValueType::Float));
	auto& ParameterRoot = MIR::FModuleBuilder::Attribute(LayoutChange.IR, EMaterialProperty::MP_Roughness);
	ParameterRoot.bExpression = true; ParameterRoot.ExpressionIndex = uint32(LayoutChange.IR.GetValues().size() - 1);
	const auto LayoutRequests = MakeRequests(LayoutChange);
	ASSERT_EQ(LayoutRequests.size(), 6u);
	for (size_t Index = 0; Index < OriginalRequests.size(); ++Index)
		if (OriginalRequests[Index].Frequencies.front() == EShaderFrequency::Vertex) EXPECT_NE(OriginalRequests[Index].VirtualPath, LayoutRequests[Index].VirtualPath);
	Input.Environment.bIncludeEditorPasses = false;
	const auto Game = Testing::CompileMaterial(Input);
	ASSERT_TRUE(Game);
	EXPECT_EQ(Game->CompiledShaders.size(), 5u);
	EXPECT_FALSE(std::ranges::contains(Game->RequiredEntries, std::string("FHitProxyFragmentShader"), &FMaterialShaderVariant::ShaderType));
	Input.StaticProperties.GeometryUsage = 1; Input.StaticProperties.PassUsage = 1;
	const auto Selected = Testing::CompileMaterial(Input);
	ASSERT_TRUE(Selected);
	ASSERT_EQ(Selected->CompiledShaders.size(), 2u);
	const auto* Local = FindMaterialShaderEntry("FStaticMeshVertexShader");
	const auto* Spline = FindMaterialShaderEntry("FSplineMeshVertexShader");
	ASSERT_TRUE(Local && Local->VertexFactory && Spline && Spline->VertexFactory);
	const auto& Types = FShaderType::GetTypeList();
	const auto Fragment = std::ranges::find(Types, "FSurfaceFragmentShader", &FShaderType::GetName);
	ASSERT_NE(Fragment, Types.end());
	EXPECT_FALSE(Selected->FindShaderIndex(**Fragment, nullptr, 0));
	EXPECT_FALSE(Selected->FindShaderIndex(**Fragment, Spline->VertexFactory, 0));
	EXPECT_TRUE(Selected->FindShaderIndex(**Fragment, Local->VertexFactory, 0));
	FMaterialShaderTypes Query;
	Query.AddShaderType(*Fragment);
	FMaterialShaders Stages;
	ASSERT_TRUE(Cold->TryGetShaders(Query, Local->VertexFactory, Stages));
	const auto* DefaultMap = Stages.GetShader(EShaderFrequency::Fragment)->GetShaderMap();
	ASSERT_TRUE(DefaultMap && DefaultMap->GetResource());
	ASSERT_EQ(DefaultMap->GetResource()->GetNumShaders(), Cold->CompiledShaders.size());
	EXPECT_EQ(DefaultMap->GetContent(nullptr)->GetNumShaders(), 0u);
	for (const auto* Factory : {Local->VertexFactory, Spline->VertexFactory})
	{
		const auto* Content = DefaultMap->GetContent(Factory);
		ASSERT_TRUE(Content);
		EXPECT_EQ(Content->GetNumShaders(), 5u);
		InstanceCount += Content->GetNumShaders();
	}
	EXPECT_EQ(InstanceCount, 10u);
	for (uint32 Index = 0; Index < Cold->CompiledShaders.size(); ++Index)
	{
		const auto& Variant = Cold->CompiledShaders[Index].Variant;
		const auto Type = std::ranges::find(Types, Variant.ShaderType, &FShaderType::GetName);
		ASSERT_NE(Type, Types.end());
		const auto& Factories = Layout->MeshPartitions.at(Variant);
		ASSERT_EQ(Factories.size(), Cold->CompiledShaders[Index].Stage->Frequency == EShaderFrequency::Vertex ? 1u : 2u);
		for (const auto* Factory : Factories)
		{
			const auto* Content = DefaultMap->GetContent(Factory);
			ASSERT_TRUE(Content);
			const auto* Shader = Content->GetShader(*Type, Variant.PermutationId);
			ASSERT_TRUE(Shader);
			EXPECT_EQ(Shader->GetResourceIndex(), Index);
		}
	}
	EXPECT_FALSE(Selected->TryGetShaders(Query, Spline->VertexFactory, Stages));
	EXPECT_FALSE(Stages);
	ASSERT_TRUE(Selected->TryGetShaders(Query, Local->VertexFactory, Stages));
	const auto* Owner = Stages.GetShader(EShaderFrequency::Fragment)->GetShaderMap();
	EXPECT_EQ(Owner->GetContent(Spline->VertexFactory), nullptr);
	EXPECT_EQ(Owner->GetContent(nullptr)->GetNumShaders(), 0u);
	EXPECT_EQ(Owner->GetContent(Local->VertexFactory)->GetNumShaders(), 2u);
	EXPECT_EQ(Selected->CompiledShaders[0].Stage->SourceEntryPoint, "VertexMain");
	EXPECT_EQ(Selected->CompiledShaders[1].Stage->SourceEntryPoint, "FragmentMain");
	EXPECT_TRUE(FindCompiledMaterialStage(*Selected, "FragmentMain").GetCode().SharesStorageWith(FindCompiledMaterialStage(*Pixel, "FragmentMain").GetCode()));
	EXPECT_TRUE(FindCompiledMaterialStage(*Selected, "VertexMain").GetCode().SharesStorageWith(FindCompiledMaterialStage(*Pixel, "VertexMain").GetCode()));
	EXPECT_TRUE(ValidateMaterialShaderMap(*Selected));
	for (uint32 Kind = 0; Kind < 3; ++Kind)
	{
		auto BrokenArtifact = std::make_shared<FMaterialShaderMap>(*Selected);
		if (Kind == 0) BrokenArtifact->CompiledShaders.pop_back();
		if (Kind == 1) BrokenArtifact->CompiledShaders.push_back(Cold->CompiledShaders[5]);
		if (Kind == 2) BrokenArtifact->CompilationOutput.Entries[0].Shader.OutputLayout.Version++;
		EXPECT_FALSE(ValidateMaterialShaderMap(*BrokenArtifact));
	}
}

TEST(FMaterialProgramCompilerTests, DiagnosticSummaryPreservesOrderAndBoundsPresentation)
{
	using namespace Durin;
	const std::array Diagnostics{
		FMaterialProgramDiagnostic{.Message = "first"},
		FMaterialProgramDiagnostic{.Message = "second"}};
	EXPECT_EQ(FormatMaterialProgramDiagnostics(Diagnostics),
		Diagnostics[0].Message + "\n" + Diagnostics[1].Message);
	EXPECT_EQ(FormatMaterialProgramDiagnostics({}, "fallback"), "fallback");
	EXPECT_TRUE(FormatMaterialProgramDiagnostics({}).empty());
	const std::vector<FMaterialProgramDiagnostic> Many(1000, Diagnostics.front());
	EXPECT_EQ(FormatMaterialProgramDiagnostics(Many).size(), 4096u);
	EXPECT_EQ(FormatMaterialProgramDiagnostics({}, std::string(8192, 'x')).size(), 4096u);
}

TEST(FMaterialProgramCompilerTests, ExplicitTargetDoesNotFollowHostBackend)
{
	using namespace Durin;
	FMaterialCompilerEnvironment First, Second;
	{
		Testing::FScopedEnvironmentVariable Backend("DURIN_RHI_BACKEND", "vulkan");
		ASSERT_TRUE(BuildDefaultMaterialCompilerEnvironment(First, VulkanShaderTarget));
	}
	{
		Testing::FScopedEnvironmentVariable Backend("DURIN_RHI_BACKEND", "metal");
		ASSERT_TRUE(BuildDefaultMaterialCompilerEnvironment(Second, VulkanShaderTarget));
	}
	EXPECT_EQ(First.Target, Second.Target);
	EXPECT_EQ(First.CompilerIdentity, Second.CompilerIdentity);
	EXPECT_EQ(First.Dependencies, Second.Dependencies);
	auto Invalid = VulkanShaderTarget;
	Invalid.OutputFormat = EShaderCodeFormat::MslSource;
	EXPECT_FALSE(BuildDefaultMaterialCompilerEnvironment(Second, Invalid));
}

namespace
{
	auto ResolveNodeSemantics(Durin::MIR::FModule& IR, Durin::MIR::FPendingValue& Node) -> void
	{
		std::vector<Durin::FMaterialValueSemantics> Inputs;
		for (const auto Index : Node->GetUses()) Inputs.push_back(IR.GetValues().at(Index).GetSemantics());
		const auto Result = Durin::ResolveMaterialProgramNodeSemantics(
			Node->GetOperation(), Node->ResultType, Inputs);
		if (!Result) return;
		Node->LegalStages = Result->Stages;
	}
}

TEST(FMaterialShaderStageTests, VertexClosureOrderIgnoresPixelReachabilityAndNodeRenumbering)
{
	using namespace Durin;
	MIR::FCompilerInput Input{{.IR = MakeDefaultMaterialCompilerIR()}};
	ASSERT_TRUE(BuildDefaultMaterialCompilerEnvironment(Input.Environment));
	auto Add = [&](MIR::FPendingValue Node) {
		ResolveNodeSemantics(Input.IR, Node);
		return MIR::FModuleBuilder::Append(Input.IR, std::move(Node));
	};
	const auto Data = Add(MIR::MakeValue(MIR::FCustomDataRead{0, MIR::ECustomData::PrimitiveCustomData}, EMaterialProgramValueType::Float3));
	const auto Value = Add(MIR::MakeValue(MIR::FConstant{FMaterialProgramLiteral{.1f, .2f, .3f}}, EMaterialProgramValueType::Float3));
	const auto Sum = Add(MIR::MakeValue(MIR::FOperator{MIR::EOperator::Add}, EMaterialProgramValueType::Float3, {Data, Value}));
	MIR::FModuleBuilder::Attribute(Input.IR, EMaterialProperty::MP_WorldPositionOffset).bExpression = true; MIR::FModuleBuilder::Attribute(Input.IR, EMaterialProperty::MP_WorldPositionOffset).ExpressionIndex = Sum;
	auto& Pixel = MIR::FModuleBuilder::Attribute(Input.IR, EMaterialProperty::MP_EmissiveColor);
	Pixel.bExpression = true; Pixel.ExpressionIndex = Data;
	const auto First = MaterialBuildPrivate::TranslateMaterialInput(Input);
	ASSERT_TRUE(First);
	// The same vertex DAG previously encountered through a pixel root is now
	// first emitted through WPO, reversing normalized dependency numbering.
	Pixel.bExpression = false; Pixel.Literal = {.17f, .23f, .31f};
	const auto Second = MaterialBuildPrivate::TranslateMaterialInput(Input);
	ASSERT_TRUE(Second);
	EXPECT_NE(First.Identity, Second.Identity);
	const auto A = MakeMaterialShaderStageRequests(First);
	const auto B = MakeMaterialShaderStageRequests(Second);
	ASSERT_EQ(A.size(), 6u); ASSERT_EQ(B.size(), 6u);
	for (size_t Index = 0; Index < A.size(); ++Index)
	{
		if (A[Index].Frequencies.front() != EShaderFrequency::Vertex) continue;
		EXPECT_EQ(A[Index].Source, B[Index].Source);
		EXPECT_EQ(A[Index].VirtualPath, B[Index].VirtualPath);
	}
}

TEST(FMaterialShaderStageTests, SharedVertexInterfaceCoversOnlyTheConsumingPixelClosure)
{
	using namespace Durin;
	auto Input = MakeSyntheticMaterialCompilerInput();
	ASSERT_TRUE(BuildDefaultMaterialCompilerEnvironment(Input.Environment));
	Input.StaticProperties.BlendMode = EMaterialBlendMode::Masked;
	auto& Offset = MIR::FModuleBuilder::Attribute(Input.IR, EMaterialProperty::MP_WorldPositionOffset);
	Offset.bExpression = false;
	Offset.Literal = {.1f, .2f, .3f};
	auto Add = [&](MIR::FPendingValue Node) {
		ResolveNodeSemantics(Input.IR, Node);
		return MIR::FModuleBuilder::Append(Input.IR, std::move(Node));
	};
	const auto Time = Add(MIR::MakeValue(MIR::EExternal::Time));
	const auto Interpolator = Add(MIR::MakeValue(MIR::FVertexInterpolator{}, Durin::EMaterialProgramValueType::Float, {Time}));
	auto& Roughness = MIR::FModuleBuilder::Attribute(Input.IR, EMaterialProperty::MP_Roughness);
	Roughness.bExpression = true;
	Roughness.ExpressionIndex = Interpolator;
	const auto Translation = MaterialBuildPrivate::TranslateMaterialInput(Input);
	ASSERT_TRUE(Translation) << FormatMaterialProgramDiagnostics(Translation.Diagnostics);
	const auto Jobs = MakeMaterialShaderStageRequests(Translation);
	ASSERT_EQ(Jobs.size(), Translation.Entries.size());
	bool SawWriter = false, SawReader = false, SawNonReader = false;
	for (size_t Index = 0; Index < Jobs.size(); ++Index)
	{
		const auto& Entry = Translation.Entries[Index];
		const auto& Source = Jobs[Index].Source;
		EXPECT_TRUE(Source.contains("float interpolator0 : TEXCOORD7;"));
		const bool Vertex = Entry.Shader.Frequency == EShaderFrequency::Vertex;
		const bool Reads = std::ranges::contains(Entry.Requirements.AttributeIDs, Roughness.AttributeID);
		EXPECT_EQ(Source.contains("input.interpolator0 = "), Vertex);
		EXPECT_EQ(Source.contains("= input.interpolator0;"), Reads);
		EXPECT_EQ(Entry.Requirements.Interpolators.size(), size_t(Vertex || Reads));
		SawWriter |= Vertex;
		SawReader |= Reads;
		SawNonReader |= !Vertex && !Reads;
	}
	EXPECT_TRUE(SawWriter && SawReader && SawNonReader);
	const auto Compiled = Testing::CompileMaterial(Input);
	ASSERT_TRUE(Compiled);
}

TEST(FMaterialProgramOwnershipTests, OrdinaryMaterialReusesShaderMapAcrossWaterPassChanges)
{
	using namespace Durin;
	using namespace MaterialBuildPrivate;
	MIR::FCompilerInput Input;
	Input.IR = MakeDefaultMaterialCompilerIR();
	ASSERT_TRUE(BuildDefaultMaterialCompilerEnvironment(Input.Environment));
	const auto First = Testing::CompileMaterial(Input);
	ASSERT_TRUE(First);
	auto Water = std::ranges::find(Input.Environment.Dependencies, "/Engine/Material/SingleLayerWaterPass",
		&FMaterialCompilerDependency::VirtualPath);
	ASSERT_NE(Water, Input.Environment.Dependencies.end());
	Water->ContentHash.HashLow ^= 1;
	const auto Warm = Testing::CompileMaterial(Input);
	ASSERT_TRUE(Warm);
	EXPECT_EQ(Warm, First);
}

TEST(FMaterialProgramOwnershipTests, ShaderMapCacheSharesManagerResultsWithoutOwningRequestState)
{
	using namespace Durin;
	using namespace MaterialBuildPrivate;
	FMaterialShaderMap::ClearCache();
	struct FRestore { ~FRestore() { FMaterialShaderMap::ClearCache(); } } Restore;
	auto Input = std::make_shared<MIR::FCompilerInput>();
	Input->IR = MakeDefaultMaterialCompilerIR();
	ASSERT_TRUE(BuildDefaultMaterialCompilerEnvironment(Input->Environment));
	auto First = Testing::CompileMaterial(*Input);
	ASSERT_TRUE(First);
	ASSERT_TRUE(First->HasAuthoredTranslation());
	const auto Identity = First->ShaderMapId;
	const std::weak_ptr<const FMaterialShaderMap> Cached = First;
	First = {};
	const auto Resident = Cached.lock();
	ASSERT_TRUE(Resident);
	EXPECT_EQ(FMaterialShaderMap::FindId(Identity), Resident);
	const auto Warm = Testing::CompileMaterial(*Input);
	ASSERT_TRUE(Warm);
	EXPECT_EQ(Warm, Resident);
	EXPECT_EQ(Warm->GetCompilationOutput().Quality, Input->Environment.Quality);
}

TEST(FMaterialProgramOwnershipTests, FailedShaderRequestsDrainWithoutPublicationPump)
{
	using namespace Durin;
	using namespace MaterialBuildPrivate;
	auto Input = std::make_shared<MIR::FCompilerInput>(); Input->IR = MakeDefaultMaterialCompilerIR();
	ASSERT_TRUE(BuildDefaultMaterialCompilerEnvironment(Input->Environment));
	auto Dependency = std::ranges::find(Input->Environment.Dependencies, "/Engine/MaterialCompilerEnvironment", &FMaterialCompilerDependency::VirtualPath);
	ASSERT_NE(Dependency, Input->Environment.Dependencies.end());
	Dependency->ContentHash = FXxHash128::HashBuffer("MaterialParallelFailure");
	const auto Resource = Testing::BeginCompileMaterial(*Input);
	ASSERT_TRUE(Resource);
	Resource->FinishCompilation();
	EXPECT_FALSE(Resource->GetGameThreadShaderMap());
	EXPECT_FALSE(Resource->GetCompileDiagnostics().empty());
}

TEST(FMaterialProgramOwnershipTests, CompletedSubmissionProvidesShaderResultsWithoutPumping)
{
	using namespace Durin;
	using namespace MaterialBuildPrivate;
	const bool Inline = !IsTaskSchedulerRunning();
	auto Input = std::make_shared<MIR::FCompilerInput>(); Input->IR = MakeDefaultMaterialCompilerIR();
	ASSERT_TRUE(BuildDefaultMaterialCompilerEnvironment(Input->Environment));
	FMaterialShaderMap::ClearCache();
	struct FRestore { ~FRestore() { FShaderCompilingManager::Get().FinishAllCompilation(); FMaterialShaderMap::ClearCache(); } } Restore;
	const auto Result = Testing::CompileMaterial(*Input);
	ASSERT_TRUE(Result); EXPECT_EQ(Result->CompiledShaders.size(), GetDefaultMaterialShaderEntries().size());
	RecordProperty("InlineExecution", Inline ? 1 : 0);
}

TEST(FMaterialProgramOwnershipTests, ResidentMapCanBeReusedBeforeFirstResultIsConsumed)
{
	using namespace Durin;
	FMaterialShaderMap::ClearCache();
	struct FRestore { ~FRestore() { FMaterialShaderMap::ClearCache(); } } Restore;
	auto& Manager = FShaderCompilingManager::Get();
	const auto Input = std::make_shared<const MIR::FCompilerInput>(MakeSyntheticMaterialCompilerInput());
	auto First = Testing::BeginCompileMaterial(*Input);
	ASSERT_TRUE(First);
	Manager.FinishCompilation(First->GetGameThreadCompilingShaderMapId());
	auto Second = Testing::BeginCompileMaterial(*Input);
	ASSERT_TRUE(Second);
	EXPECT_NE(First->GetGameThreadCompilingShaderMapId(), Second->GetGameThreadCompilingShaderMapId());
	Second->FinishCompilation();
	ASSERT_TRUE(Second->GetGameThreadShaderMap());
	EXPECT_TRUE(First->HasPendingPreparation());
	First->FinishCompilation();
	EXPECT_EQ(Second->GetGameThreadShaderMap(), First->GetGameThreadShaderMap());
}

TEST(FMaterialTranslationTests, TranslationPreservesIdentityAndSelectedEntryHashes)
{
	using namespace Durin;
	auto Input = MakeSyntheticMaterialCompilerInput();
	for (const auto BaseId : {FGuid{}, FGuid::NewGuid()})
	{
		Input.Environment.BaseMaterialId = BaseId;
		const auto Prepared = PrepareMaterialProgram(Input);
		ASSERT_TRUE(Prepared);
		const auto Translation = MaterialBuildPrivate::TranslateMaterialInput(Input);
		ASSERT_TRUE(Translation);
		EXPECT_EQ(Translation.Identity, Prepared.Identity);
		ASSERT_FALSE(Translation.Selection->GetVariants().empty());
		ASSERT_EQ(Translation.CompiledShaders.size(), Translation.Selection->GetVariants().size());
		for (const auto& Stage : Translation.CompiledShaders) EXPECT_FALSE(Stage.DependencyHash.IsZero());
	}
}

TEST(FMaterialTranslationTests, FailedPreparationNeverConstructsShaderWork)
{
	using namespace Durin;
	auto Input = MakeSyntheticMaterialCompilerInput();
	MIR::FModuleBuilder::Attributes(Input.IR).pop_back();
	const auto Prepared = PrepareMaterialProgram(Input);
	ASSERT_FALSE(Prepared);
	const auto Translation = MaterialBuildPrivate::TranslateMaterialInput(Input);
	EXPECT_FALSE(Translation);
	EXPECT_EQ(Translation.Diagnostics, Prepared.Diagnostics);
	EXPECT_TRUE(MakeMaterialShaderStageRequests(Translation).empty());
}

TEST(FMaterialTranslationTests, SplitCompilationPreservesArtifactsAndRejectsMismatchedStages)
{
	using namespace Durin;
	auto Input = MakeSyntheticMaterialCompilerInput();
	ASSERT_TRUE(BuildDefaultMaterialCompilerEnvironment(Input.Environment));
	const auto Prepared = PrepareMaterialProgram(Input);
	ASSERT_TRUE(Prepared);
	auto Translation = MaterialBuildPrivate::TranslateMaterialInput(Input);
	ASSERT_TRUE(Translation);
	const auto Requests = MakeMaterialShaderStageRequests(Translation);
	ASSERT_EQ(Requests.size(), Translation.Selection->GetVariants().size());
	ASSERT_FALSE(Requests.empty());
	const auto& Request = Requests.front();
	ASSERT_TRUE(Request.ExpectedSourceTree);
	EXPECT_EQ(Request.ExpectedSourceTree->EntryPoints, Translation.Selection->ManifestOptions.EntryPoints);
	EXPECT_EQ(Request.ExpectedSourceTree->Frequencies, Translation.Selection->ManifestOptions.Frequencies);
	EXPECT_TRUE(Request.ExpectedSourceTree->bCompleteClosure);
	const auto Threshold = std::ranges::find(Request.ExpectedSourceTree->Macros,
		"DURIN_MATERIAL_OPACITY_MASK_THRESHOLD_BITS", &FShaderMacroDefinition::Name);
	ASSERT_NE(Threshold, Request.ExpectedSourceTree->Macros.end());
	EXPECT_EQ(Threshold->Value, "1056964608");
	auto Jobs = PrepareMaterialShaderJobs(Translation, nullptr);
	ASSERT_TRUE(Jobs);
	ASSERT_EQ(Jobs->size(), Requests.size());
	for (auto& Job : *Jobs)
	{
		auto Stage = FShaderCompilingManager::Get().CompileGeneratedSync(Job.Request);
		ASSERT_TRUE(Stage) << FormatShaderCompilerErrors(Stage.Errors);
		ASSERT_EQ(Stage.CompiledShaders.size(), 1u);
		Job.MaterialStage->Stage = std::move(Stage.CompiledShaders.front());
	}
	FMaterialShaderMap Split;
	std::vector<FMaterialProgramDiagnostic> SplitDiagnostics;
	ASSERT_EQ(Split.ProcessCompilationResults(Translation, {.Status = EShaderBuildStatus::Ok}, SplitDiagnostics), EMaterialProgramStatus::Ok);
	std::vector<FMaterialProgramDiagnostic> Diagnostics;
	const auto Synchronous = Testing::CompileMaterial(Input, &Diagnostics);
	ASSERT_TRUE(Synchronous);
	EXPECT_EQ(Split.ShaderMapId, Synchronous->ShaderMapId);
	EXPECT_EQ(Split.TranslationData->IR, Synchronous->TranslationData->IR);
	EXPECT_EQ(Split.GetUniformExpressionSet().Layout, Synchronous->GetUniformExpressionSet().Layout);
	EXPECT_EQ(Split.GetUniformExpressionSet().ActiveParameters, Synchronous->GetUniformExpressionSet().ActiveParameters);
	EXPECT_EQ(Split.GetCompilationOutput().Requirements, Synchronous->GetCompilationOutput().Requirements);
	const auto RetainedBytes = Split.GetRetainedBytes();
	const auto SplitSource = GenerateMaterialProgramSlang(Split);
	EXPECT_EQ(Split.GetRetainedBytes(), RetainedBytes);
	const auto SynchronousSource = GenerateMaterialProgramSlang(*Synchronous);
	ASSERT_TRUE(SplitSource);
	ASSERT_TRUE(SynchronousSource);
	EXPECT_NE(SplitSource.Source, Request.Source);
	EXPECT_EQ(SplitSource.Source, SynchronousSource.Source);
	EXPECT_EQ(SplitDiagnostics, Diagnostics);
	ASSERT_EQ(Split.CompiledShaders.size(), Synchronous->CompiledShaders.size());
	for (size_t Index = 0; Index < Split.CompiledShaders.size(); ++Index)
	{
		EXPECT_EQ(Split.CompiledShaders[Index].Stage.GetCodeHash(), Synchronous->CompiledShaders[Index].Stage.GetCodeHash());
		EXPECT_EQ(Split.CompiledShaders[Index].Stage->SourceEntryPoint,
			Synchronous->CompiledShaders[Index].Stage->SourceEntryPoint);
	}
	// Warnings belong to this request; retained maps keep only their original compile time.
	FShaderCompilerOutput WarnedOutput{.Status = EShaderBuildStatus::Ok};
	WarnedOutput.Errors.emplace_back("material compiler warning");
	auto TimedTranslation = Translation;
	TimedTranslation.CompileTime = .031f;
	auto Warned = std::make_shared<FMaterialShaderMap>();
	ASSERT_EQ(Warned->ProcessCompilationResults(std::move(TimedTranslation), std::move(WarnedOutput), Diagnostics), EMaterialProgramStatus::Ok);
	ASSERT_FALSE(Diagnostics.empty());
	EXPECT_FLOAT_EQ(Warned->CompileTime, .031f);
	FMaterialShaderMap::ClearCache();
	ASSERT_EQ(FMaterialShaderMap::Register(Warned), Warned);
	const auto Warm = Testing::CompileMaterial(Input, &Diagnostics);
	ASSERT_TRUE(Warm);
	EXPECT_EQ(Warm, Warned);
	EXPECT_TRUE(Diagnostics.empty());
	EXPECT_FLOAT_EQ(Warm->CompileTime, Warned->CompileTime);
	const FMaterialShaderMap Copy(*Warned);
	EXPECT_FLOAT_EQ(Copy.CompileTime, Warned->CompileTime);
	FMaterialShaderMap::ClearCache();
	for (uint32 Variant = 0; Variant < 2; ++Variant)
	{
		SCOPED_TRACE(Variant);
		auto Wrong = Translation;
		if (Variant == 0) Wrong.CompiledShaders.pop_back();
		else std::swap(Wrong.CompiledShaders.front().Stage, Wrong.CompiledShaders.back().Stage);
		FMaterialShaderMap Rejected;
		EXPECT_EQ(Rejected.ProcessCompilationResults(std::move(Wrong), {.Status = EShaderBuildStatus::Ok}, Diagnostics), EMaterialProgramStatus::Error);
		EXPECT_TRUE(Rejected.CompiledShaders.empty());
		EXPECT_FALSE(Diagnostics.empty());
	}
	FMaterialShaderMap Failed;
	EXPECT_EQ(Failed.ProcessCompilationResults(Translation, {.Status = EShaderBuildStatus::Canceled}, Diagnostics), EMaterialProgramStatus::Canceled);
	EXPECT_TRUE(Failed.CompiledShaders.empty());
	EXPECT_TRUE(Diagnostics.empty());
}

TEST(FMaterialVertexEvaluationTests, InterpolationRequiresVertexInputsAndProducesPixelValues)
{
	using namespace Durin;

	using Type = EMaterialProgramValueType;
	using Stage = EMaterialEvaluationStage;
	const FMaterialValueSemantics VertexNormal{Type::Float3, Stage::Vertex};
	const auto Interpolated = ResolveMaterialProgramNodeSemantics(MIR::FVertexInterpolator{},
		Type::Float3, std::array{VertexNormal});
	ASSERT_TRUE(Interpolated);
	EXPECT_EQ(Interpolated->Stages, Stage::Pixel);
	EXPECT_FALSE(ResolveMaterialProgramNodeSemantics(MIR::FVertexInterpolator{},
		Type::Float3, std::array{*Interpolated}));
}

TEST(FMaterialVertexEvaluationTests, VertexResourcesAndPixelInterpolationCompileAsOneCompleteProgram)
{
	using namespace Durin;

	using Type = EMaterialProgramValueType;
	MIR::FCompilerInput Input;
	Input.IR = MakeDefaultMaterialCompilerIR();

	const auto CompilerEnvironmentResult = BuildDefaultMaterialCompilerEnvironment(Input.Environment);
	ASSERT_TRUE(CompilerEnvironmentResult) << CompilerEnvironmentResult.error();
	const std::string ScaleId = "scale";
	Input.Parameters = {{ScaleId, EMaterialParameterType::Scalar}};
	auto Add = [&](MIR::FPendingValue Node) {
		ResolveNodeSemantics(Input.IR, Node);
		return MIR::FModuleBuilder::Append(Input.IR, std::move(Node));
	};
	const auto Scale = Add(MIR::MakeValue(MIR::FParameter{MIR::EParameter::Parameter, ScaleId}, Type::Float));
	const auto Scale3 = Add(MIR::MakeValue(MIR::EComposite::Splat3, Type::Float3, {Scale}));
	const auto Normal = Add(MIR::MakeValue(MIR::EExternal::VertexNormal, Type::Float3));
	const auto Offset = Add(MIR::MakeValue(MIR::FOperator{MIR::EOperator::Multiply}, Type::Float3, {Normal, Scale3}));
	const auto Time = Add(MIR::MakeValue(MIR::EExternal::Time, Type::Float));
	const auto Interpolator = Add(MIR::MakeValue(MIR::FVertexInterpolator{}, Type::Float, {Time}));
	const auto Color = Add(MIR::MakeValue(MIR::EComposite::Splat3, Type::Float3, {Interpolator}));
	MIR::FModuleBuilder::Attribute(Input.IR, EMaterialProperty::MP_WorldPositionOffset).bExpression = true;
	MIR::FModuleBuilder::Attribute(Input.IR, EMaterialProperty::MP_WorldPositionOffset).ExpressionIndex = Offset;
	auto& Emissive = MIR::FModuleBuilder::Attribute(Input.IR, EMaterialProperty::MP_EmissiveColor);
	Emissive.bExpression = true; Emissive.ExpressionIndex = Color;
	const auto Compiled = Testing::CompileMaterial(Input);
	ASSERT_TRUE(Compiled);
	ASSERT_EQ(Compiled->CompiledShaders.size(), GetDefaultMaterialShaderEntries().size());
	ASSERT_EQ(Compiled->GetUniformExpressionSet().ActiveParameters.size(), 1u);
	EXPECT_EQ(Compiled->GetUniformExpressionSet().ActiveParameters.front().Id, ScaleId);
	for (size_t Index = 0; Index < Compiled->CompiledShaders.size(); ++Index)
	{
		const auto& Shader = Compiled->CompiledShaders[Index];
		EXPECT_EQ(Shader.Stage->SourceEntryPoint, Compiled->GetCompilationOutput().Entries[Index].Shader.EntryPoint);
		EXPECT_EQ(Shader.Stage->Frequency, Compiled->GetCompilationOutput().Entries[Index].Shader.Frequency);
		const auto& Bindings = Shader.Stage->Reflection.ResourceBindings;
		EXPECT_EQ(std::ranges::contains(Bindings, "Material", &FShaderResourceBinding::Name), Shader.Stage->Frequency == EShaderFrequency::Vertex);
		if (Shader.Stage->Frequency == EShaderFrequency::Vertex) EXPECT_TRUE(std::ranges::contains(Bindings, "MaterialView", &FShaderResourceBinding::Name));
	}
	auto InvalidStages = Compiled->CompiledShaders;
	std::swap(InvalidStages.front().Stage, InvalidStages.back().Stage);
	EXPECT_FALSE(ValidateMaterialCompiledStages(InvalidStages, Compiled->GetUniformExpressionSet().Layout));
	auto PixelOffset = Input;
	MIR::FModuleBuilder::Attribute(PixelOffset.IR, EMaterialProperty::MP_WorldPositionOffset).ExpressionIndex = Color;
	EXPECT_FALSE(PrepareMaterialProgram(PixelOffset));
	auto NoOffset = Input;
	MIR::FModuleBuilder::Attribute(NoOffset.IR, EMaterialProperty::MP_WorldPositionOffset).bExpression = false;
	const auto Prepared = PrepareMaterialProgram(NoOffset);
	ASSERT_TRUE(Prepared);
	EXPECT_TRUE(Prepared.ActiveParameters.empty());
	EXPECT_NE(Prepared.Identity, Compiled->ShaderMapId);
}

TEST(FMaterialCompilerTests, TargetProfilesRoundTripAndReachEveryProjectedJob)
{
	using namespace Durin;
	auto Input = MakeSyntheticMaterialCompilerInput();
	std::set<std::string_view> Labels;
	for (const auto& Target : {VulkanShaderTarget, MetalShaderTarget, MetalLibraryShaderTarget})
	{
		const auto Label = GetMaterialTargetLabel(Target);
		ASSERT_FALSE(Label.empty());
		EXPECT_TRUE(Labels.insert(Label).second);
		EXPECT_EQ(ParseMaterialTargetLabel(Label), Target);
		Input.Environment.Target = Target;
		const auto Translation = MaterialBuildPrivate::TranslateMaterialInput(Input);
		ASSERT_TRUE(Translation);
		EXPECT_EQ(Translation.Selection->ManifestOptions.Target, Target);
		const auto Jobs = MakeMaterialShaderStageRequests(Translation);
		ASSERT_FALSE(Jobs.empty());
		for (const auto& Job : Jobs) EXPECT_EQ(Job.Target, Target);
		for (const auto& Entry : Translation.Entries) EXPECT_EQ(Entry.Shader.Target, Target);
		Input.Environment.Target.SettingsDigest.HashHigh ^= 1;
		EXPECT_TRUE(GetMaterialTargetLabel(Input.Environment.Target).empty());
		EXPECT_FALSE(MaterialBuildPrivate::TranslateMaterialInput(Input));
	}
	EXPECT_EQ(Labels, (std::set<std::string_view>{"vulkan-spirv-1.5", "metal-msl-2.0", "metal-library-1"}));
	EXPECT_FALSE(ParseMaterialTargetLabel("metal-msl-9.9"));
	EXPECT_FALSE(ParseMaterialTargetLabel("vulkan-spirv-1.6"));
	EXPECT_FALSE(ParseMaterialTargetLabel(""));
}

// Match ShaderBuilder's host target policy; unsupported hosts still test rejection.
#if defined(__APPLE__)
TEST(FMaterialCompilerTests, MetalMaterialProgramCompilesToLibraryStages)
{
	using namespace Durin;
	auto Input = MakeSyntheticMaterialCompilerInput();
	FMaterialCompilerEnvironment CurrentEnvironment;
	ASSERT_TRUE(BuildDefaultMaterialCompilerEnvironment(CurrentEnvironment));
	Input.Environment.CompilerIdentity = CurrentEnvironment.CompilerIdentity;
	Input.Environment.Target = MetalLibraryShaderTarget;
	const auto Compiled = Testing::CompileMaterial(Input);
	ASSERT_TRUE(Compiled);
	ASSERT_EQ(Compiled->CompiledShaders.size(), GetDefaultMaterialShaderEntries().size());
	for (const auto& Shader : Compiled->CompiledShaders)
	{
		EXPECT_EQ(Shader.Stage.GetTarget(), MetalLibraryShaderTarget);
		EXPECT_EQ(Shader.Stage.GetCodeFormat(), EShaderCodeFormat::MetalLibrary);
		EXPECT_NE(ShaderFormat::DecodeMetalMetadata(Shader.Stage->Frequency, Shader.Stage->PlatformData.GetBytes())->Identity, FXxHash128{});
	}
}

#else
TEST(FMaterialCompilerTests, MetalMaterialProgramIsRejectedOnUnsupportedHosts)
{
	using namespace Durin;
	auto Input = MakeSyntheticMaterialCompilerInput();
	FMaterialCompilerEnvironment CurrentEnvironment;
	ASSERT_TRUE(BuildDefaultMaterialCompilerEnvironment(CurrentEnvironment));
	Input.Environment.CompilerIdentity = CurrentEnvironment.CompilerIdentity;
	Input.Environment.Target = MetalShaderTarget;
	std::vector<FMaterialProgramDiagnostic> Diagnostics;
	ASSERT_FALSE(Testing::CompileMaterial(Input, &Diagnostics));
	ASSERT_FALSE(Diagnostics.empty());
	for (const auto& Diagnostic : Diagnostics) EXPECT_FALSE(Diagnostic.Message.empty());
}
#endif

TEST(FMaterialVertexEvaluationTests, ReachableInterpolatorsHaveABoundedInterface)
{
	using namespace Durin;

	using Type = EMaterialProgramValueType;
	MIR::FCompilerInput Input;
	Input.IR = MakeDefaultMaterialCompilerIR();
	ASSERT_TRUE(BuildDefaultMaterialCompilerEnvironment(Input.Environment));
	auto Add = [&](MIR::FPendingValue Node) {
		ResolveNodeSemantics(Input.IR, Node);
		return MIR::FModuleBuilder::Append(Input.IR, std::move(Node));
	};
	uint32 Sum = 0;
	for (uint32 Index = 0; Index <= MaterialProgramMaxVertexInterpolators; ++Index)
	{
		const auto Value = Add(MIR::MakeValue(MIR::FConstant{FMaterialProgramLiteral{static_cast<float>(Index)}}, Type::Float));
		const auto Interpolated = Add(MIR::MakeValue(MIR::FVertexInterpolator{}, Type::Float, {Value}));
		Sum = Index ? Add(MIR::MakeValue(MIR::FOperator{MIR::EOperator::Add}, Type::Float, {Sum, Interpolated})) : Interpolated;
		if (Index + 1 == MaterialProgramMaxVertexInterpolators)
		{
			auto& Root = MIR::FModuleBuilder::Attribute(Input.IR, EMaterialProperty::MP_Roughness);
			Root.bExpression = true; Root.ExpressionIndex = Sum;
			const auto Prepared = PrepareMaterialProgram(Input);
			ASSERT_TRUE(Prepared);
			EXPECT_TRUE(GenerateMaterialProgramSlang(Prepared));
		}
	}
	MIR::FModuleBuilder::Attribute(Input.IR, EMaterialProperty::MP_Roughness).ExpressionIndex = Sum;
	const auto Rejected = PrepareMaterialProgram(Input);
	EXPECT_FALSE(Rejected);
	ASSERT_FALSE(Rejected.Diagnostics.empty());
	EXPECT_TRUE(Rejected.Diagnostics.front().Message.contains("interpolator"));
	const auto Translation = MaterialBuildPrivate::TranslateMaterialInput(Input);
	EXPECT_FALSE(Translation);
	EXPECT_TRUE(MakeMaterialShaderStageRequests(Translation).empty());
}

TEST(FMaterialVertexEvaluationTests, LiteralOffsetsParticipateInCanonicalIdentity)
{
	using namespace Durin;
	MIR::FCompilerInput Input;
	Input.IR = MakeDefaultMaterialCompilerIR();
	ASSERT_TRUE(BuildDefaultMaterialCompilerEnvironment(Input.Environment));
	const auto Zero = PrepareMaterialProgram(Input);
	ASSERT_TRUE(Zero);
	MIR::FModuleBuilder::Attribute(Input.IR, EMaterialProperty::MP_WorldPositionOffset).Literal = {1.f, 2.f, 3.f};
	const auto Offset = PrepareMaterialProgram(Input);
	ASSERT_TRUE(Offset);
	EXPECT_NE(Zero.Identity, Offset.Identity);
}

TEST(FMaterialCompilerTests, DetachedValidationIsIndependentOfCompilerEnvironment)
{
	using namespace Durin;
	auto Input = MakeSyntheticMaterialCompilerInput();
	const auto Prepared = PrepareMaterialProgram(Input);
	ASSERT_TRUE(Prepared) << FormatMaterialProgramDiagnostics(Prepared.Diagnostics);
	Input.Environment.ResourceLimits.UniformBuffers = 0;
	EXPECT_FALSE(PrepareMaterialProgram(Input));
	Input.Environment.CompilerIdentity.clear();
	EXPECT_TRUE(MIR::Validate(Input.IR, Input.Parameters));
	EXPECT_FALSE(PrepareMaterialProgram(Input));
}

TEST(FMaterialDiagnosticTests, SynchronousResultsRequireExplicitCompletedSuccess)
{
	using namespace Durin;
	static_assert(!std::is_convertible_v<MIR::FBuildResult, bool>);
	static_assert(!std::is_convertible_v<FMaterialProgramValidationResult, bool>);
	static_assert(!std::is_convertible_v<FMaterialProgramPreparationResult, bool>);
	static_assert(!std::is_convertible_v<FMaterialSourceGenerationResult, bool>);
	EXPECT_FALSE(MIR::FBuildResult{});
	EXPECT_FALSE(FMaterialProgramValidationResult{});
	EXPECT_FALSE(FMaterialProgramPreparationResult{});
	EXPECT_FALSE(FMaterialSourceGenerationResult{});

	// An empty detached graph is valid, unlike a result with no completed stage.
	const auto Built = MIR::BuildGraph({});
	ASSERT_TRUE(Built);
	EXPECT_TRUE(Built.IR.GetValues().empty());
	EXPECT_TRUE(Built.Roots.empty());
	MIR::FModule Invalid;
	MIR::FModuleBuilder::Attributes(Invalid).clear();
	auto Failed = GenerateMaterialProgramSlang(Invalid);
	ASSERT_FALSE(Failed);
	ASSERT_FALSE(Failed.Diagnostics.empty());
	Failed.Diagnostics.clear();
	Failed.Source = "retained diagnostic context";
	EXPECT_FALSE(Failed);
	FMaterialShaderMap DiagnosticMap;
	const auto UnavailableSource = GenerateMaterialProgramSlang(DiagnosticMap);
	EXPECT_FALSE(UnavailableSource);
	EXPECT_TRUE(UnavailableSource.Source.empty());
	EXPECT_FALSE(UnavailableSource.Diagnostics.empty());
	EXPECT_FALSE(ValidateMaterialShaderMap(DiagnosticMap));
}

TEST(FMaterialProgramSemanticTests, TransformNormalIsCanonicalAndRejectsInvalidSpacePairs)
{
	using namespace Durin;
	MIR::FCompilerInput Input;

	Input.Environment = MakeSyntheticMaterialCompilerInput().Environment;
	MIR::FModuleBuilder::Append(Input.IR, MIR::MakeValue(MIR::FConstant{FMaterialProgramLiteral{0, 0, 1, 0}}, EMaterialProgramValueType::Float3));
	MIR::FModuleBuilder::Append(Input.IR, MIR::MakeValue(MIR::FTransform{MIR::ETransform::TransformNormal, FMaterialTransformPayload{EMaterialCoordinateSpace::World,
			EMaterialCoordinateSpace::Tangent}}, EMaterialProgramValueType::Float3, {0}, EMaterialEvaluationStage::Pixel));
	MIR::FModuleBuilder::Attribute(Input.IR, EMaterialProperty::MP_Normal).bExpression = true;
	MIR::FModuleBuilder::Attribute(Input.IR, EMaterialProperty::MP_Normal).ExpressionIndex = 1;
	const auto Baseline = PrepareMaterialProgram(Input);
	ASSERT_TRUE(Baseline);
	auto Repeated = PrepareMaterialProgram(Input);
	ASSERT_TRUE(Repeated);
	EXPECT_EQ(Repeated.Identity, Baseline.Identity);

	auto Invalid = Input;
	MIR::FModuleBuilder::Replace(Invalid.IR, 1, MIR::MakeValue(MIR::FTransform{MIR::ETransform::TransformNormal, {
		EMaterialCoordinateSpace::Screen, EMaterialCoordinateSpace::Tangent}}, EMaterialProgramValueType::Float3, {0}));
	EXPECT_FALSE(PrepareMaterialProgram(Invalid));
	Invalid = Input;
	MIR::FModuleBuilder::Replace(Invalid.IR, 1, MIR::MakeValue(MIR::FTransform{MIR::ETransform::TransformNormal, {
		EMaterialCoordinateSpace::World, EMaterialCoordinateSpace::World}}, EMaterialProgramValueType::Float3, {0}));
	EXPECT_FALSE(PrepareMaterialProgram(Invalid));
}

TEST(FMaterialProgramSemanticTests, SpatialTransformsImplementTheFrozenSpaceMatrix)
{
	using namespace Durin;

	using Space = EMaterialCoordinateSpace;
	const std::array Spaces{Space::Object, Space::World, Space::View, Space::Tangent};
	for (const auto Opcode : {MIR::FTransform{MIR::ETransform::TransformPosition, {}}, MIR::FTransform{MIR::ETransform::TransformDirection, {}}, MIR::FTransform{MIR::ETransform::TransformNormal, {}}})
	{
		for (const auto Source : Spaces)
			for (const auto Destination : Spaces)
			{
				const std::array Inputs{FMaterialValueSemantics{EMaterialProgramValueType::Float3,
					EMaterialEvaluationStage::Both}};
				auto Instruction = Opcode;
				Instruction.Spaces = {Source, Destination};
				const auto Resolved = ResolveMaterialProgramNodeSemantics(Instruction,
					EMaterialProgramValueType::Float3, Inputs);
				const bool bPositionTangent = MIR::Matches(Opcode, MIR::ETransform::TransformPosition)
					&& (Source == Space::Tangent || Destination == Space::Tangent);
				const bool bExpected = Source != Destination && !bPositionTangent;
				EXPECT_EQ(static_cast<bool>(Resolved), bExpected)
					<< static_cast<uint32>(Opcode.Op) << " " << static_cast<uint32>(Source)
					<< " -> " << static_cast<uint32>(Destination);
			}
	}

}

TEST(FMaterialProgramSemanticTests, GeometricOperationsCheckWidthAndEvaluationStage)
{
	using namespace Durin;
	using Type = EMaterialProgramValueType;
	using Stage = EMaterialEvaluationStage;
	const FMaterialValueSemantics Axis{Type::Float3, Stage::Both};
	const FMaterialValueSemantics VertexNormal{Type::Float3, Stage::Vertex};
	const auto Multiply = MIR::FOperator{MIR::EOperator::Multiply};
	EXPECT_FALSE(ResolveMaterialProgramNodeSemantics(Multiply, Type::Float3,
		std::array{VertexNormal, FMaterialValueSemantics{Type::Float}}));
	const auto Dot = MIR::FOperator{MIR::EOperator::Dot};
	const auto Result = ResolveMaterialProgramNodeSemantics(Dot, Type::Float, std::array{VertexNormal, Axis});
	ASSERT_TRUE(Result);
	EXPECT_EQ(*Result, (FMaterialValueSemantics{Type::Float, Stage::Vertex}));
	EXPECT_FALSE(ResolveMaterialProgramNodeSemantics(Dot, Type::Float,
		std::array{VertexNormal, FMaterialValueSemantics{Type::Float2}}));
	EXPECT_FALSE(ResolveMaterialProgramNodeSemantics(Dot, Type::Float,
		std::array{VertexNormal, FMaterialValueSemantics{Type::Float3, Stage::Pixel}}));
	EXPECT_FALSE(GetMaterialProgramNodeSignature(MIR::FOperator{MIR::EOperator::Reflect}, Type::Float));
}

TEST(FMaterialProgramGeneratorTests, PureMathAndGeometryEmitDeterministicIntrinsics)
{
	using namespace Durin;
	using Type = EMaterialProgramValueType;
	MIR::FModule IR = MakeDefaultMaterialCompilerIR();
	auto Add = [&](MIR::FOperationView Opcode, Type ResultType,
		std::vector<uint32> Inputs = {}, FMaterialProgramLiteral Literal = {}) {
		auto Node = Opcode.As<MIR::FConstant>() ? MIR::MakeValue(MIR::FConstant{Literal}, ResultType) : MIR::MakeValue(Opcode, ResultType, Inputs);
		ResolveNodeSemantics(IR, Node);
		return MIR::FModuleBuilder::Append(IR, std::move(Node));
	};
	const auto A = Add(MIR::FConstant{}, Type::Float3, {}, {1, 2, 3});
	const auto B = Add(MIR::FConstant{}, Type::Float3, {}, {4, 5, 6});
	const auto Zero = Add(MIR::FConstant{}, Type::Float3, {}, {0, 0, 0});
	std::vector<uint32> Terms;
	const auto Splat = [&](uint32 Scalar) {
		return Add(MIR::EComposite::Splat3, Type::Float3, {Scalar});
	};
	Terms.push_back(Splat(Add(MIR::FOperator{MIR::EOperator::Dot}, Type::Float, {A, B})));
	Terms.push_back(Add(MIR::FOperator{MIR::EOperator::Cross}, Type::Float3, {A, B}));
	Terms.push_back(Splat(Add(MIR::FOperator{MIR::EOperator::Length}, Type::Float, {A})));
	Terms.push_back(Splat(Add(MIR::FOperator{MIR::EOperator::Distance}, Type::Float, {A, B})));
	const auto Time = Add(MIR::EExternal::Time, Type::Float);
	const auto Offset = Add(MIR::FConstant{}, Type::Float, {}, {-2});
	Terms.push_back(Splat(Add(MIR::FOperator{MIR::EOperator::Length}, Type::Float, {Time})));
	Terms.push_back(Splat(Add(MIR::FOperator{MIR::EOperator::Dot}, Type::Float, {Time, Offset})));
	Terms.push_back(Splat(Add(MIR::FOperator{MIR::EOperator::Distance}, Type::Float, {Offset, Time})));
	Terms.push_back(Add(MIR::FOperator{MIR::EOperator::Pow}, Type::Float3, {A, B}));
	for (const auto Opcode : {MIR::FOperator{MIR::EOperator::Sqrt}, MIR::FOperator{MIR::EOperator::Exp},
		MIR::FOperator{MIR::EOperator::Log}, MIR::FOperator{MIR::EOperator::Floor},
		MIR::FOperator{MIR::EOperator::Ceil}, MIR::FOperator{MIR::EOperator::Round},
		MIR::FOperator{MIR::EOperator::Frac}, MIR::FOperator{MIR::EOperator::Sign}})
		Terms.push_back(Add(Opcode, Type::Float3, {A}));
	Terms.push_back(Add(MIR::FOperator{MIR::EOperator::Fmod}, Type::Float3, {A, B}));
	Terms.push_back(Add(MIR::FOperator{MIR::EOperator::Step}, Type::Float3, {A, B}));
	Terms.push_back(Add(MIR::FOperator{MIR::EOperator::SmoothStep}, Type::Float3, {Zero, B, A}));
	Terms.push_back(Add(MIR::FOperator{MIR::EOperator::Reflect}, Type::Float3, {A, B}));
	uint32 Aggregate = Terms.front();
	for (size_t Index = 1; Index < Terms.size(); ++Index)
		Aggregate = Add(MIR::FOperator{MIR::EOperator::Add}, Type::Float3, {Aggregate, Terms[Index]});
	auto& BaseColor = MIR::FModuleBuilder::Attribute(IR, EMaterialProperty::MP_BaseColor);
	BaseColor.bExpression = true; BaseColor.ExpressionIndex = Aggregate;
	const auto Generated = GenerateMaterialProgramSlang(IR);
	ASSERT_TRUE(Generated) << (Generated.Diagnostics.empty() ? "missing diagnostic"
		: Generated.Diagnostics.front().Message);
	for (const std::string_view Intrinsic : {"dot(", "cross(", "length(", "distance(",
		"pow(", "sqrt(", "exp(", "log(", "floor(", "ceil(", "round(",
		"frac(", "fmod(", "step(", "smoothstep(", "sign(", "reflect("})
		EXPECT_NE(Generated.Source.find(Intrinsic), std::string::npos) << Intrinsic;
	const auto Repeated = GenerateMaterialProgramSlang(IR);
	ASSERT_TRUE(Repeated); EXPECT_EQ(Repeated.Source, Generated.Source);
	MIR::FCompilerInput Input;
	Input.IR = IR;
	Input.Environment = MakeSyntheticMaterialCompilerInput().Environment;
	const auto Compiled = Testing::CompileMaterial(Input);
	ASSERT_TRUE(Compiled);
	EXPECT_TRUE(ValidateMaterialShaderMap(*Compiled));
}

TEST(FMaterialProgramGeneratorTests, ContextAndSpatialTransformsCompileWithExactReachableBindings)
{
	using namespace Durin;
	using Type = EMaterialProgramValueType;

	MIR::FModule IR = MakeDefaultMaterialCompilerIR();
	auto Add = [&](MIR::FPendingValue Node) {
		ResolveNodeSemantics(IR, Node);
		return MIR::FModuleBuilder::Append(IR, std::move(Node));
	};
	const auto WorldPosition = Add(MIR::MakeValue(MIR::EExternal::WorldPosition, Type::Float3));
	const auto CameraPosition = Add(MIR::MakeValue(MIR::EExternal::CameraPosition, Type::Float3));
	const auto CameraVector = Add(MIR::MakeValue(MIR::EExternal::CameraVector, Type::Float3));
	const auto ObjectPosition = Add(MIR::MakeValue(MIR::EExternal::ObjectPosition, Type::Float3));
	const auto ScreenPosition = Add(MIR::MakeValue(MIR::EExternal::ScreenPosition, Type::Float2));
	const auto ViewSize = Add(MIR::MakeValue(MIR::EExternal::ViewSize, Type::Float2));
	const auto ViewPosition = Add(MIR::MakeValue(MIR::FTransform{MIR::ETransform::TransformPosition, FMaterialTransformPayload{
			EMaterialCoordinateSpace::World, EMaterialCoordinateSpace::View}}, Type::Float3, {WorldPosition}));
	const auto ObjectLocalPosition = Add(MIR::MakeValue(MIR::FTransform{MIR::ETransform::TransformPosition, FMaterialTransformPayload{
			EMaterialCoordinateSpace::World, EMaterialCoordinateSpace::Object}}, Type::Float3, {WorldPosition}));
	const auto TangentDirection = Add(MIR::MakeValue(MIR::FTransform{MIR::ETransform::TransformDirection, FMaterialTransformPayload{
			EMaterialCoordinateSpace::World, EMaterialCoordinateSpace::Tangent}}, Type::Float3, {CameraVector}));
	const auto WorldNormal = Add(MIR::MakeValue(MIR::FConstant{FMaterialProgramLiteral{0, 0, 1, 0}}, Type::Float3, {}, EMaterialEvaluationStage::Pixel));
	const auto TangentNormal = Add(MIR::MakeValue(MIR::FTransform{MIR::ETransform::TransformNormal, FMaterialTransformPayload{
			EMaterialCoordinateSpace::World, EMaterialCoordinateSpace::Tangent}}, Type::Float3, {WorldNormal}));
	auto Clear3 = [&](uint32 Input) {
		return Add(MIR::MakeValue(MIR::FSwizzle{3, {0, 1, 0, 0}}, Type::Float3, {Input}));
	};
	auto Expand2 = [&](uint32 Input) {
		const auto X = Add(MIR::MakeValue(MIR::FSwizzle{1, {0, 0, 0, 0}}, Type::Float, {Input}));
		const auto Y = Add(MIR::MakeValue(MIR::FSwizzle{1, {1, 0, 0, 0}}, Type::Float, {Input}));
		return Add(MIR::MakeValue(MIR::EComposite::MakeFloat3, Type::Float3, {X, Y, X}));
	};
	std::vector<uint32> Terms{Clear3(CameraPosition), Clear3(ObjectPosition),
		Clear3(ViewPosition), Clear3(ObjectLocalPosition), Clear3(TangentDirection), Clear3(TangentNormal),
		Expand2(ScreenPosition), Expand2(ViewSize)};
	uint32 Aggregate = Terms.front();
	for (size_t Index = 1; Index < Terms.size(); ++Index)
		Aggregate = Add(MIR::MakeValue(MIR::FOperator{MIR::EOperator::Add}, Type::Float3, {Aggregate, Terms[Index]}));
	auto& BaseColor = MIR::FModuleBuilder::Attribute(IR, EMaterialProperty::MP_BaseColor);
	BaseColor.bExpression = true;
	BaseColor.ExpressionIndex = Aggregate;

	MIR::FCompilerInput Input;
	Input.IR = IR;
	Input.Environment = MakeSyntheticMaterialCompilerInput().Environment;
	const auto Compiled = Testing::CompileMaterial(Input);
	ASSERT_TRUE(Compiled);
	EXPECT_TRUE(ValidateMaterialShaderMap(*Compiled));
	for (const std::string_view Text : {"MaterialView.CameraWorldPosition", "MaterialPrimitive.BoundsCenter",
		"MaterialView.Viewport", "MaterialPrimitive.WorldToLocal", "MaterialTangentToWorld(input)"})
		EXPECT_NE(Durin::GenerateMaterialProgramSlang(*Compiled).Source.find(Text), std::string::npos) << Text;
	EXPECT_TRUE(Compiled->GetCompilationOutput().Requirements.bMaterialView);
	EXPECT_TRUE(Compiled->GetCompilationOutput().Requirements.bMaterialPrimitive);
	EXPECT_TRUE(Compiled->GetCompilationOutput().Requirements.bCameraPosition);
	EXPECT_TRUE(Compiled->GetCompilationOutput().Requirements.bViewport);
	EXPECT_TRUE(Compiled->GetCompilationOutput().Requirements.bViewTransforms);
	EXPECT_TRUE(Compiled->GetCompilationOutput().Requirements.bObjectTransforms);
	EXPECT_TRUE(Compiled->GetCompilationOutput().Requirements.bBoundsCenter);
	EXPECT_TRUE(Compiled->GetCompilationOutput().Requirements.bTangentFrame);
	for (const auto& Stage : Compiled->CompiledShaders | std::views::filter([](const auto& S) { return S.Stage->Frequency == EShaderFrequency::Vertex; }))
	{
		EXPECT_NE(std::ranges::find(Stage.Stage->Reflection.ResourceBindings, "MaterialView",
			&FShaderResourceBinding::Name), Stage.Stage->Reflection.ResourceBindings.end());
		EXPECT_EQ(std::ranges::find(Stage.Stage->Reflection.ResourceBindings, "MaterialPrimitive",
			&FShaderResourceBinding::Name), Stage.Stage->Reflection.ResourceBindings.end());
		EXPECT_NE(std::ranges::find(Stage.Stage->Reflection.ResourceBindings, "GPUSceneInstanceSceneData",
			&FShaderResourceBinding::Name), Stage.Stage->Reflection.ResourceBindings.end());
	}

	auto VertexOnly = MakeDefaultMaterialCompilerIR();
	MIR::FModuleBuilder::Append(VertexOnly, MIR::MakeValue(MIR::EExternal::VertexNormal, Type::Float3, {}, EMaterialEvaluationStage::Vertex));
	auto& Normal = MIR::FModuleBuilder::Attribute(VertexOnly, EMaterialProperty::MP_Normal);
	Normal.bExpression = true;
	Normal.ExpressionIndex = 0;
	MIR::FCompilerInput Rejected;
	Rejected.IR = std::move(VertexOnly);
	Rejected.Environment = Input.Environment;
	EXPECT_FALSE(PrepareMaterialProgram(Rejected));
}

TEST(FMaterialProgramSemanticTests, StaticSelectorsPruneBeforeEmissionAndResourceDiscovery)
{
	using namespace Durin;
	using Type = EMaterialProgramValueType;
	Testing::FTestMaterialExpressionGraph Graph;
	FMaterialParameterDefinition SelectedParameter;
	SelectedParameter.Id = FGuid::NewGuid();
	SelectedParameter.Name = "SelectedVector";
	SelectedParameter.Type = EMaterialParameterType::Scalar;
	SelectedParameter.Value = FMaterialParameterValue::MakeScalar(0.8f);
	const std::array Definitions{SelectedParameter};
	auto& SelectorNode = Graph.Add(Durin::Testing::EAuthoring::StaticBool, Type::StaticBool,
		{}, {}, {}, Definitions);
	auto* Selector = Cast<DMaterialExpressionStaticBool>(&SelectorNode);
	ASSERT_NE(Selector, nullptr);
	Selector->Name = "UseParameter";
	Selector->DefaultValue = false;
	auto& Fallback = Graph.Add(MIR::FConstant{}, Type::Float,
		{}, {}, {0.1f}, Definitions);
	auto& Parameter = Graph.Add(MIR::FParameter{MIR::EParameter::Parameter, {}}, Type::Float,
		{}, SelectedParameter.Id, {}, Definitions);
	auto& SwitchNode = Graph.Add(Durin::Testing::EAuthoring::StaticSwitch, Type::Float,
		{},
		{}, {}, Definitions);
	auto* Switch = Cast<DMaterialExpressionStaticSwitch>(&SwitchNode);
	ASSERT_NE(Switch, nullptr);
	Switch->Condition = Testing::MakeLink(SelectorNode);
	Switch->FalseValue.Connection = Testing::MakeLink(Fallback);
	Switch->TrueValue.Connection = Testing::MakeLink(Parameter);
	Graph.Outputs.Get(EMaterialProperty::MP_Roughness).Connection = Testing::MakeLink(SwitchNode);

	auto NormalizeSelection = [&](bool bUseParameter) {
		MIR::FBuildEnvironment BuildEnvironment;
		BuildEnvironment.StaticBools.push_back({Selector->DeclarationId, bUseParameter});
		auto Built = MIR::BuildSurface(Graph.Outputs, BuildEnvironment);
		EXPECT_TRUE(Built) << (Built.Diagnostics.empty() ? "missing diagnostic"
			: Built.Diagnostics.front().Message);
		MIR::FCompilerInput Input{{.IR = std::move(Built.IR),
			.Parameters = std::move(Built.Parameters)}};
		Input.Environment = MakeSyntheticMaterialCompilerInput().Environment;
		Input.Environment.StaticBools = BuildEnvironment.StaticBools;
		return PrepareMaterialProgram(Input);
	};
	const auto Disabled = NormalizeSelection(false);
	ASSERT_TRUE(Disabled);
	EXPECT_TRUE(Disabled.ActiveParameters.empty());
	const auto Enabled = NormalizeSelection(true);
	ASSERT_TRUE(Enabled);
	ASSERT_EQ(Enabled.ActiveParameters.size(), 1u);
	EXPECT_EQ(Enabled.ActiveParameters.front().Id, SelectedParameter.Name.ToString());
	EXPECT_NE(Enabled.Identity, Disabled.Identity);
}

TEST(FMaterialProgramSemanticTests, QualityAndFeatureSelectorsUseExactBranchOrDefault)
{
	using namespace Durin;
	using Type = EMaterialProgramValueType;
	Testing::FTestMaterialExpressionGraph Graph;
	auto& QualityDefault = Graph.Add(MIR::FConstant{}, Type::Float,
		{}, {}, {.X = .25f});
	auto& QualityLow = Graph.Add(MIR::FConstant{}, Type::Float,
		{}, {}, {.X = .1f});
	auto& QualityNode = Graph.Add(Durin::Testing::EAuthoring::QualitySwitch, Type::Float,
		{} , {}, {});
	auto* Quality = Cast<DMaterialExpressionQualitySwitch>(&QualityNode);
	ASSERT_NE(Quality, nullptr);
	Quality->DefaultValue.Connection = Testing::MakeLink(QualityDefault);
	Quality->Low = Testing::MakeLink(QualityLow);
	auto& FeatureDefault = Graph.Add(MIR::FConstant{}, Type::Float,
		{}, {}, {.X = .4f});
	auto& FeatureSM5 = Graph.Add(MIR::FConstant{}, Type::Float,
		{}, {}, {.X = .5f});
	auto& FeatureNode = Graph.Add(Durin::Testing::EAuthoring::FeatureLevelSwitch, Type::Float,
		{}, {}, {});
	auto* Feature = Cast<DMaterialExpressionFeatureLevelSwitch>(&FeatureNode);
	ASSERT_NE(Feature, nullptr);
	Feature->DefaultValue.Connection = Testing::MakeLink(FeatureDefault);
	Feature->SM5 = Testing::MakeLink(FeatureSM5);
	Graph.Outputs.Get(EMaterialProperty::MP_Roughness).Connection = Testing::MakeLink(QualityNode);
	Graph.Outputs.Get(EMaterialProperty::MP_Metallic).Connection = Testing::MakeLink(FeatureNode);
	auto Build = [&](EMaterialQualityLevel InQuality, ERHIFeatureLevel InFeature) {
		return MIR::BuildSurface(Graph.Outputs, {.Quality = InQuality, .FeatureLevel = InFeature});
	};
	const auto LowSM5 = Build(EMaterialQualityLevel::Low, ERHIFeatureLevel::SM5);
	ASSERT_TRUE(LowSM5);
	EXPECT_FLOAT_EQ(LowSM5.IR.GetValues()[
		LowSM5.IR.GetAttribute(EMaterialProperty::MP_Roughness).ExpressionIndex]
		.Get<Durin::MIR::FConstant>().Literal.X, .1f);
	EXPECT_FLOAT_EQ(LowSM5.IR.GetValues()[
		LowSM5.IR.GetAttribute(EMaterialProperty::MP_Metallic).ExpressionIndex]
		.Get<Durin::MIR::FConstant>().Literal.X, .5f);
	const auto HighSM6 = Build(EMaterialQualityLevel::High, ERHIFeatureLevel::SM6);
	ASSERT_TRUE(HighSM6);
	EXPECT_FLOAT_EQ(HighSM6.IR.GetValues()[
		HighSM6.IR.GetAttribute(EMaterialProperty::MP_Roughness).ExpressionIndex]
		.Get<Durin::MIR::FConstant>().Literal.X, .25f);
	EXPECT_FLOAT_EQ(HighSM6.IR.GetValues()[
		HighSM6.IR.GetAttribute(EMaterialProperty::MP_Metallic).ExpressionIndex]
		.Get<Durin::MIR::FConstant>().Literal.X, .4f);
}

TEST(FMaterialProgramSemanticTests, StaticSelectorDisconnectedBranchesUseRetainedValues)
{
	using namespace Durin;
	using Type = EMaterialProgramValueType;
	Testing::FTestMaterialExpressionGraph Graph;
	auto& SelectorNode = Graph.Add(Durin::Testing::EAuthoring::StaticBool,
		Type::StaticBool, {}, {}, {});
	auto* Selector = Cast<DMaterialExpressionStaticBool>(&SelectorNode);
	ASSERT_NE(Selector, nullptr);
	auto& SwitchNode = Graph.Add(Durin::Testing::EAuthoring::StaticSwitch,
		Type::Float, {}, {}, {});
	auto* Switch = Cast<DMaterialExpressionStaticSwitch>(&SwitchNode);
	ASSERT_NE(Switch, nullptr);
	Switch->Condition = Testing::MakeLink(SelectorNode);
	Switch->FalseValue.SetConstant({.2f});
	Switch->TrueValue.SetConstant({.8f});
	Graph.Outputs.Get(EMaterialProperty::MP_Roughness).Connection = Testing::MakeLink(SwitchNode);
	auto Build = [&](bool bSelected) {
		MIR::FBuildEnvironment Environment;
		Environment.StaticBools.push_back({Selector->DeclarationId, bSelected});
		return MIR::BuildSurface(Graph.Outputs, std::move(Environment));
	};
	const auto FalseBranch = Build(false);
	ASSERT_TRUE(FalseBranch);
	EXPECT_FLOAT_EQ(FalseBranch.IR.GetValues()[FalseBranch.IR.GetAttribute(static_cast<EMaterialProperty>(
		static_cast<uint32>(EMaterialProperty::MP_Roughness))).ExpressionIndex]
		.Get<Durin::MIR::FConstant>().Literal.X, .2f);
	const auto TrueBranch = Build(true);
	ASSERT_TRUE(TrueBranch);
	EXPECT_FLOAT_EQ(TrueBranch.IR.GetValues()[TrueBranch.IR.GetAttribute(static_cast<EMaterialProperty>(
		static_cast<uint32>(EMaterialProperty::MP_Roughness))).ExpressionIndex]
		.Get<Durin::MIR::FConstant>().Literal.X, .8f);
}

TEST(FMaterialDiagnosticTests, InvalidGraphsDoNotPublishPartialSource)
{
	using namespace Durin;
	MIR::FModule Invalid;
	MIR::FModuleBuilder::Attribute(Invalid, EMaterialProperty::MP_BaseColor).bExpression = true;
	const auto InvalidRoot = GenerateMaterialProgramSlang(Invalid);
	EXPECT_FALSE(InvalidRoot);
	EXPECT_TRUE(InvalidRoot.Source.empty());
	EXPECT_FALSE(InvalidRoot.Diagnostics.empty());
}

TEST(FMaterialProgramSchemaTests,
	SurfaceBuildDiagnosesInvalidValuesCyclesAndDepth)
{
	using namespace Durin;
	const auto ExpectFailure = [&](const FMaterialRootInputs& Outputs, std::string_view Message) {
		auto Validation = MIR::BuildSurface(Outputs);
		EXPECT_FALSE(Validation);
		EXPECT_FALSE(Validation.Diagnostics.empty());
		if (!Validation.Diagnostics.empty()) EXPECT_EQ(Validation.Diagnostics.front().Message, Message)
			<< Validation.Diagnostics.front().Message;
		return Validation;
	};
	{
		FMaterialRootInputs Outputs;
		auto* Vector = NewObject<DMaterialExpressionVector2Constant>();
		Vector->Id = FGuid::NewGuid();
		Vector->Value = {1, 2};
		Outputs.Get(EMaterialProperty::MP_BaseColor).Connection = {Vector};
		const auto Validation = ExpectFailure(Outputs, std::format(
			"Material output source has an incompatible type. [expected type {}] [actual type {}]",
			static_cast<uint8>(EMaterialProgramValueType::Float3), static_cast<uint8>(EMaterialProgramValueType::Float2)));
		ASSERT_FALSE(Validation.Diagnostics.empty());
		EXPECT_EQ(Validation.Diagnostics.front().AttributeID, FMaterialAttributeDefinitionMap::GetID(EMaterialProperty::MP_BaseColor));
	}
	{
		FMaterialRootInputs Outputs;
		TStrongObjectPtr<DMaterialExpressionScalarConstant> Constant(NewObject<DMaterialExpressionScalarConstant>());
		Constant->Id = FGuid::NewGuid(); Constant->Value = std::numeric_limits<float>::infinity();
		Outputs.Get(EMaterialProperty::MP_Roughness) = {Constant.Get()};
		ExpectFailure(Outputs, "Expression constant must be finite.");
	}
	{
		FMaterialRootInputs Outputs;
		TStrongObjectPtr<DMaterialExpressionNegate> Invalid(NewObject<DMaterialExpressionNegate>());
		Invalid->Id = FGuid::NewGuid(); Invalid->Input.SetConstant({0, 1, 2, 3, 4});
		Outputs.Get(EMaterialProperty::MP_Roughness) = {Invalid.Get()};
		ExpectFailure(Outputs, "Retained numeric default has an invalid width or non-finite component.");
	}
	{
		FMaterialRootInputs Outputs;
		TStrongObjectPtr<DMaterialExpressionNegate> A(NewObject<DMaterialExpressionNegate>());
		TStrongObjectPtr<DMaterialExpressionNegate> B(NewObject<DMaterialExpressionNegate>());
		A->Id = FGuid::NewGuid(); B->Id = FGuid::NewGuid(); A->Input = {B.Get()}; B->Input = {A.Get()};
		Outputs.Get(EMaterialProperty::MP_Roughness) = {A.Get()};
		const auto Cyclic = MIR::BuildSurface(Outputs);
		EXPECT_FALSE(Cyclic);
		EXPECT_FALSE(Cyclic.Diagnostics.empty());
	}
	{
		FMaterialRootInputs Outputs;
		std::vector<TStrongObjectPtr<DMaterialExpressionNegate>> Chain;
		for (uint32 Index = 0; Index < MaterialProgramMaxDepth; ++Index)
		{
			TStrongObjectPtr<DMaterialExpressionNegate> Node(NewObject<DMaterialExpressionNegate>());
			Node->Id = {0xde770001, 0, 0, Index + 1}; if (!Chain.empty()) Node->Input = {Chain.back().Get()};
			Node->Input.SetConstant({0});
			Chain.push_back(std::move(Node));
		}
		Outputs.Get(EMaterialProperty::MP_Roughness) = {Chain.back().Get()};
		ExpectFailure(Outputs, "Expression Build exceeds the IR depth bound.");
	}
}

TEST(FMaterialProgramSchemaTests,
	BaseOwnsExpressionsAndInstancesShareWithoutDuplicatingThem)
{
	using namespace Durin;
	TStrongObjectPtr<DMaterial> Base(NewObject<DMaterial>());
	TStrongObjectPtr<DMaterialInstanceConstant> Instance(NewObject<DMaterialInstanceConstant>());
	ASSERT_TRUE(Instance->SetParentEditorOnly(Base.Get()));
	auto Graph = Durin::AssetForge::Builtins::MakePBRSurfaceMaterialMRExpressions();
	std::ranges::reverse(Graph.Expressions);
	ASSERT_TRUE(Graph.Apply(*Base));
	const auto& Owned = Base->GetExpressionCollection().Expressions;
	ASSERT_EQ(Owned.size(), Graph.Expressions.size());
	for (size_t Index = 0; Index < Graph.Expressions.size(); ++Index)
	{
		EXPECT_EQ(Owned[Index]->Id, Graph.Expressions[Index]->Id);
		EXPECT_EQ(Owned[Index]->GetOuter(), Base.Get());
		EXPECT_NE(Owned[Index].Get(), Graph.Expressions[Index].Get());
	}
	EXPECT_EQ(Instance->GetParent(), Base.Get());
	const auto Children = GDObjectArray.GetObjectsWithOuter(Instance.Get(), EObjectQueryScope::LiveOnly);
	ASSERT_EQ(Children.size(), 1u);
	EXPECT_EQ(Children.front(), Instance->GetEditorOnlyData());
	const auto BeforeChildren = Owned;
	const auto BeforeOutputs = Base->CaptureRootInputs();
	Graph.Outputs.Get(EMaterialProperty::MP_BaseColor).Constant = {1.f, 2.f};
	EXPECT_FALSE(Graph.Apply(*Base));
	EXPECT_EQ(Base->GetExpressionCollection().Expressions, BeforeChildren);
	EXPECT_EQ(Base->CaptureRootInputs(), BeforeOutputs);
}

TEST(FMaterialProgramProjectionTests,
	SnapshotIsDetachedAndExcludesDynamicParameterValues)
{
	auto* Material = MakeExpandedMaterial("CompilerSnapshotMaterial");
	Durin::FMaterialCompilerEnvironment Environment =
		MakeSyntheticMaterialCompilerInput().Environment;
	auto BeforeCapture = Durin::SnapshotMaterialCompilerInput(*Material, Environment);
	ASSERT_TRUE(BeforeCapture);
	const auto& Before = BeforeCapture.Snapshot->Input;
	ASSERT_TRUE(Material->SetScalarParameterValue(
		Durin::AssetForge::Builtins::MaterialParameters::MetallicName(), 0.87f));
	auto AfterCapture = Durin::SnapshotMaterialCompilerInput(*Material, Environment);
	ASSERT_TRUE(AfterCapture);
	const auto& After = AfterCapture.Snapshot->Input;
	EXPECT_EQ(Before.IR, After.IR);
	EXPECT_EQ(Before.Parameters, After.Parameters);
	EXPECT_EQ(Before.StaticProperties, After.StaticProperties);
	EXPECT_EQ(Before.Environment, After.Environment);
	for (const auto& Node : Before.IR.GetValues().View()) EXPECT_TRUE(Node.HasValidInstruction());
	EXPECT_LT(Before.Parameters.size(), Material->GetParameterDefinitions().size());
	for (const auto& Parameter : Before.Parameters)
		EXPECT_NE(Material->FindParameterDefinitionByInfo({.Name = Parameter.Id.ToString()}), nullptr);
	Durin::MarkAsGarbage(Material);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
	const auto Prepared = Durin::PrepareMaterialProgram(Before);
	ASSERT_TRUE(Prepared);
	const auto Copy = Before;
	ASSERT_FALSE(Copy.IR.GetValues().empty());
	EXPECT_EQ(&Copy.IR.GetValues().front(), &Before.IR.GetValues().front());
	auto Reader = std::async(std::launch::async, [Copy] {
		return Durin::GenerateMaterialProgramSlang(Copy.IR);
	});
	const auto Local = Durin::GenerateMaterialProgramSlang(Before.IR);
	const auto Concurrent = Reader.get();
	ASSERT_TRUE(Local);
	ASSERT_TRUE(Concurrent);
	EXPECT_EQ(Local.Source, Concurrent.Source);
}

TEST(FMaterialProgramProjectionTests,
	DefaultProgramUsesLiteralSurfaceRootWithoutOrdinaryNodes)
{
	Durin::MIR::FCompilerInput Input = MakeSyntheticMaterialCompilerInput();
	Input.IR = Durin::MIR::BuildSurface({}).IR;
	Input.Parameters.clear();
	const Durin::FMaterialProgramPreparationResult Prepared =
		Durin::PrepareMaterialProgram(Input);
	ASSERT_TRUE(Prepared);
	EXPECT_TRUE(Input.IR.GetValues().empty());
	ASSERT_TRUE(Prepared.TranslationData->Evaluation.LiveNodes.empty());
	EXPECT_TRUE(Prepared.ActiveParameters.empty());
	EXPECT_EQ(Input.IR.GetAttribute(EMaterialProperty::MP_BaseColor).Literal,
		(Durin::FMaterialProgramLiteral{0.f, 0.f, 0.f, 0.f}));
	EXPECT_EQ(Input.IR.GetAttribute(EMaterialProperty::MP_Normal).Literal,
		(Durin::FMaterialProgramLiteral{0.0f, 0.0f, 1.0f, 0.0f}));
	std::string Source;

	const auto SourceGeneration = Durin::GenerateMaterialProgramSlang(Prepared);
	ASSERT_TRUE(SourceGeneration);
	Source = SourceGeneration.Source;
	EXPECT_EQ(Source.find("BaseColorTexture.Sample"), std::string::npos);
	EXPECT_EQ(Source.find("NormalTexture.Sample"), std::string::npos);
	Durin::FModuleManager::Get().LoadModule("RenderCore");
	const auto Compiled = Durin::Testing::CompileMaterial(Input);
	ASSERT_TRUE(Compiled);
	size_t ActiveBindings = 0;
	for (const auto& Shader : Compiled->CompiledShaders)
		ActiveBindings += Shader.Stage->Reflection.ResourceBindings.size();
	std::cout << "[MaterialOutputDefaultBaseline] input_ir_nodes="
		<< Input.IR.GetValues().size()
		<< " ir_nodes=" << Prepared.TranslationData->Evaluation.LiveNodes.size()
		<< " texture_samples=0 generated_bytes=" << Source.size()
		<< " source_hash=" << Durin::FXxHash128::HashBuffer(Source).ToString()
		<< " identity=" << Compiled->ShaderMapId.Digest.ToString()
		<< " compiled_stages=" << Compiled->CompiledShaders.size()
		<< " active_bindings=" << ActiveBindings << '\n';
}

TEST(FMaterialProgramSchemaTests, AggregateInputRequiresMaterialAttributesType)
{
	using namespace Durin;
	auto* Scalar = NewObject<DMaterialExpressionScalarConstant>();
	Scalar->Id = FGuid::NewGuid();
	FMaterialRootInputs Outputs;
	Outputs.Attributes = {Scalar};
	Outputs.bUseMaterialAttributes = true;
	const auto Validation = MIR::BuildSurface(Outputs);
	EXPECT_FALSE(Validation);
	ASSERT_FALSE(Validation.Diagnostics.empty());
	EXPECT_EQ(Validation.Diagnostics.front().Message, "Aggregate material output requires a Surface expression.");
}

TEST(FMaterialProgramProjectionTests,
	InactiveComponentsSignedZeroAndDeadNodesDoNotChangeProgram)
{
	auto BaselineInput = MakeSyntheticMaterialCompilerInput();
	auto& Offset = MIR::FModuleBuilder::Attribute(BaselineInput.IR, Durin::EMaterialProperty::MP_WorldPositionOffset);
	Offset.bExpression = true;
	Offset.ExpressionIndex = static_cast<uint32>(BaselineInput.IR.GetValues().size());
	MIR::FModuleBuilder::Append(BaselineInput.IR, MIR::MakeValue(MIR::FConstant{Durin::FMaterialProgramLiteral{0.f, 1.f, 0.f}}, Durin::EMaterialProgramValueType::Float3));
	const Durin::FMaterialProgramPreparationResult Baseline =
		Durin::PrepareMaterialProgram(BaselineInput);
	ASSERT_TRUE(Baseline);
	const auto ExpectEquivalent = [&](Durin::MIR::FCompilerInput Candidate) {
		const auto Result = Durin::PrepareMaterialProgram(Candidate);
		ASSERT_TRUE(Result);
		EXPECT_EQ(Result.Identity, Baseline.Identity);
		EXPECT_EQ(Result.ActiveParameters, Baseline.ActiveParameters);
	};

	Durin::MIR::FCompilerInput PresentationOnly = BaselineInput;
	MIR::FModuleBuilder::Replace(PresentationOnly.IR, Offset.ExpressionIndex, MIR::MakeValue(MIR::FConstant{{0, 1, 0, 123}}, Durin::EMaterialProgramValueType::Float3));
	ExpectEquivalent(std::move(PresentationOnly));

	auto SignedZero = BaselineInput;
	MIR::FModuleBuilder::Replace(SignedZero.IR, Offset.ExpressionIndex, MIR::MakeValue(MIR::FConstant{{-0.f, 1, 0}}, Durin::EMaterialProgramValueType::Float3));
	ExpectEquivalent(std::move(SignedZero));

	Durin::MIR::FCompilerInput WithDeadNode = BaselineInput;
	MIR::FModuleBuilder::Append(WithDeadNode.IR, MIR::MakeValue(MIR::FConstant{{-0.f}}));
	ExpectEquivalent(std::move(WithDeadNode));
}

TEST(FMaterialProgramProjectionTests, FreshGraphsPreserveIdentityAndSourceAcrossIndependentConstructionOrder)
{
	using namespace Durin;
	const auto Build = [](bool Reverse) {
		auto Input = MakeSyntheticMaterialCompilerInput();
		Input.IR = MakeDefaultMaterialCompilerIR();
		const auto Constant = [&](float X) { return MIR::FModuleBuilder::Append(Input.IR, MIR::MakeValue(MIR::FConstant{{X}})); };
		if (Reverse) Constant(99.f); // Shift every live value without changing the selected program.
		const auto First = Constant(Reverse ? .25f : .75f);
		const auto Second = Constant(Reverse ? .75f : .25f);
		auto& Root = MIR::FModuleBuilder::Attribute(Input.IR, EMaterialProperty::MP_Metallic);
		Root.bExpression = true;
		Root.ExpressionIndex = MIR::FModuleBuilder::Append(Input.IR, MIR::MakeValue(MIR::FOperator{MIR::EOperator::Subtract},
			EMaterialProgramValueType::Float, {Reverse ? Second : First, Reverse ? First : Second}));
		return PrepareMaterialProgram(Input);
	};
	const auto A = Build(false);
	const auto B = Build(true);
	ASSERT_TRUE(A);
	ASSERT_TRUE(B);
	EXPECT_EQ(A.Identity, B.Identity);
	const auto First = GenerateMaterialProgramSlang(A);
	const auto Second = GenerateMaterialProgramSlang(B);
	ASSERT_TRUE(First);
	ASSERT_TRUE(Second);
	EXPECT_EQ(First.Source, Second.Source);
}

TEST(FMaterialProgramProjectionTests, SubtractionPreservesOperandOrder)
{
	using namespace Durin;
	auto Input = MakeSyntheticMaterialCompilerInput();
	Input.IR = MakeDefaultMaterialCompilerIR();
	MIR::FModuleBuilder::Append(Input.IR, MIR::MakeValue(MIR::FConstant{{.75f}}));
	MIR::FModuleBuilder::Append(Input.IR, MIR::MakeValue(MIR::FConstant{{.25f}}));
	MIR::FModuleBuilder::Append(Input.IR, MIR::MakeValue(MIR::FOperator{MIR::EOperator::Subtract}, Durin::EMaterialProgramValueType::Float, {0, 1}));
	auto& Root = MIR::FModuleBuilder::Attribute(Input.IR, EMaterialProperty::MP_Metallic);
	Root.bExpression = true;
	Root.ExpressionIndex = 2;
	const auto A = PrepareMaterialProgram(Input);
	MIR::FModuleBuilder::Replace(Input.IR, 2, MIR::MakeValue(MIR::FOperator{MIR::EOperator::Subtract}, EMaterialProgramValueType::Float, {1, 0}));
	const auto B = PrepareMaterialProgram(Input);
	ASSERT_TRUE(A);
	ASSERT_TRUE(B);
	EXPECT_NE(A.Identity, B.Identity);
	EXPECT_NE(A.MaterialIdentity, B.MaterialIdentity);
}

TEST(FMaterialValueEmitterTests, DuplicateOrderedProductsShareOneLiveComputation)
{
	using namespace Durin;
	using Type = EMaterialProgramValueType;
	using P = EMaterialProperty;
	MIR::FCompilerInput Input{{.IR = MakeDefaultMaterialCompilerIR()}};
	ASSERT_TRUE(BuildDefaultMaterialCompilerEnvironment(Input.Environment));
	Input.Parameters = {{std::string("tint"), EMaterialParameterType::Vector4}, {std::string("strength"), EMaterialParameterType::Scalar}};
	MIR::FValueEmitter E(Input.IR);
	const auto Product = [&](const char* Name) {
		const auto RGBA = E.Emit(MIR::FParameter{MIR::EParameter::Parameter, Name}, Type::Float4, {}).value();
		const auto Tint = E.Emit(MIR::FSwizzle{3, {0, 1, 2}}, Type::Float3, std::array{RGBA}).value();
		const auto Strength = E.Emit(MIR::FParameter{MIR::EParameter::Parameter, "strength"}, Type::Float, {}).value();
		const auto Splat = E.Emit(MIR::EComposite::Splat3, Type::Float3, std::array{Strength}).value();
		return E.Emit(MIR::FOperator{MIR::EOperator::Multiply}, Type::Float3, std::array{Tint, Splat}).value();
	};
	const auto A = Product("Tint"), B = Product("tint");
	EXPECT_EQ(&E.GetValue(A), &E.GetValue(B));
	EXPECT_EQ(Input.IR.GetValues().size(), 5u);
	auto& Color = MIR::FModuleBuilder::Attribute(Input.IR, P::MP_BaseColor);
	auto& Emissive = MIR::FModuleBuilder::Attribute(Input.IR, P::MP_EmissiveColor);
	Color.bExpression = Emissive.bExpression = true;
	Color.ExpressionIndex = E.ValueIndex(A);
	Emissive.ExpressionIndex = E.ValueIndex(B);
	const auto Program = PrepareMaterialProgram(Input);
	ASSERT_TRUE(Program) << FormatMaterialProgramDiagnostics(Program.Diagnostics);
	EXPECT_EQ(Input.IR.GetAttribute(P::MP_BaseColor).ExpressionIndex, Input.IR.GetAttribute(P::MP_EmissiveColor).ExpressionIndex);
}

TEST(FMaterialValueEmitterTests, DistinctCalculationsAndIndependentReadsKeepTheirIdentity)
{
	using namespace Durin;
	using Type = EMaterialProgramValueType;
	MIR::FModule Module, Other;
	MIR::FValueEmitter E(Module), Independent(Other);
	const auto Scalar = [&](MIR::FOperationView Op, std::initializer_list<uint32> Args = {}) {
		return E.Emit(Op, Type::Float, Args).value();
	};
	const auto A = Scalar(MIR::FConstant{{.1f}}), B = Scalar(MIR::FParameter{MIR::EParameter::Parameter, "b"});
	EXPECT_NE(&E.GetValue(A), &E.GetValue(B));
	const auto Copy = Independent.Emit(MIR::FConstant{{.1f}}, Type::Float, {}).value();
	EXPECT_NE(&E.GetValue(A), &Independent.GetValue(Copy));
	const MIR::FOperator Subtract{MIR::EOperator::Subtract};
	const auto Index = [&](uint32 Handle) { return E.ValueIndex(Handle); };
	EXPECT_NE(Index(Scalar(Subtract, {A, B})), Index(Scalar(Subtract, {B, A})));
	EXPECT_NE(Index(Scalar(MIR::FVertexInterpolator{}, {A})), Index(Scalar(MIR::FVertexInterpolator{}, {A})));
	const auto Call = [&](std::string Body, uint32 Arg) {
		return Index(Scalar(MIR::FShaderFunctionCall({{Type::Float}, {Type::Float}, std::move(Body)}), {Arg}));
	};
	const auto FirstCall = Call("return arg0;", A);
	EXPECT_EQ(FirstCall, Call("return arg0;", A));
	EXPECT_NE(FirstCall, Call("return -arg0;", A));
	EXPECT_NE(FirstCall, Call("return arg0;", B));
	const auto Tex = E.Emit(MIR::FParameter{MIR::EParameter::TextureParameter, "texture"}, Type::Texture2D, {}).value();
	const auto UV = E.Emit(MIR::FConstant{}, Type::Float2, {}).value();
	const auto Read = [&] { return E.Emit(MIR::FTextureRead{}, Type::Float4, std::array{Tex, UV}).value(); };
	const auto Channel = [&](uint32 Sample, uint8 Lane) { return Index(Scalar(MIR::FSwizzle{1, {Lane}}, {Sample})); };
	const auto First = Read();
	const auto Pixel = Scalar(MIR::FSwizzle{1, {0}}, {First});
	const auto Unit = Scalar(MIR::FOperator{MIR::EOperator::Normalize}, {Pixel});
	EXPECT_EQ(E.GetValue(Unit).LegalStages, EMaterialEvaluationStage::Pixel);
	EXPECT_FALSE(E.Emit(MIR::FVertexInterpolator{}, Type::Float, std::array{Unit}));
	EXPECT_EQ(Channel(First, 0), Channel(First, 0));
	EXPECT_NE(Channel(First, 0), Channel(First, 1));
	EXPECT_NE(Channel(First, 0), Channel(Read(), 0));
	EXPECT_FALSE(E.Emit(MIR::FOperator{MIR::EOperator::Normalize}, Type::Float, std::array{Tex}));
	EXPECT_FALSE(E.Emit(MIR::FOperator{MIR::EOperator::Sqrt}, Type::Float, std::array{MIR::InvalidIndex}));
}

TEST(FMaterialValueEmitterTests, MaximumExpandedGraphRespectsInputBudget)
{
	using namespace Durin;
	using Type = EMaterialProgramValueType;
	MIR::FModule Nodes, Links, Text;
	MIR::FValueEmitter N(Nodes), L(Links), T(Text);
	for (uint32 I = 0; I < MaterialFunctionMaxExpandedNodes; ++I)
		ASSERT_TRUE(N.Emit(MIR::FConstant{}, Type::Float, {}));
	EXPECT_EQ(Nodes.GetValues().size(), 1u);
	EXPECT_FALSE(N.Emit(MIR::FConstant{}, Type::Float, {}));

	const MIR::FShaderFunctionCall Wide({{Type::Float}, std::vector<Type>(MaterialProgramMaxNodeInputCount, Type::Float), "return arg0;"});
	std::array<uint32, MaterialProgramMaxNodeInputCount> Args{};
	ASSERT_TRUE(L.Emit(MIR::FConstant{}, Type::Float, {}));
	for (uint32 I = 0; I < MaterialFunctionMaxExpandedLinks / Args.size(); ++I)
		ASSERT_TRUE(L.Emit(Wide, Type::Float, Args));
	EXPECT_EQ(Links.GetValues().size(), 2u);
	EXPECT_FALSE(L.Emit(MIR::FOperator{MIR::EOperator::Sqrt}, Type::Float, std::array{0u}));
	EXPECT_FALSE(L.BindRoot(0));

	const MIR::FShaderFunctionCall Large({{Type::Float}, {}, std::string(MaterialProgramMaxStringBytes, ' ')});
	for (uint32 I = 0; I < MaterialProgramMaxInputTextBytes / MaterialProgramMaxStringBytes; ++I)
		ASSERT_TRUE(T.Emit(Large, Type::Float, {}));
	EXPECT_EQ(Text.GetValues().size(), 1u);
	EXPECT_FALSE(T.Emit(MIR::FParameter{MIR::EParameter::Parameter, "x"}, Type::Float, {}));
}

TEST(FMaterialValueEmitterTests, SharedDagAtMaximumDepthRemainsDeterministic)
{
	using namespace Durin;
	using Type = EMaterialProgramValueType;
	MIR::FModule Module;
	MIR::FValueEmitter E(Module);
	const auto Branch = [&] {
		auto V = E.Emit(MIR::FParameter{MIR::EParameter::Parameter, "x"}, Type::Float, {}).value();
		for (uint32 I = 1; I < MaterialProgramMaxDepth; ++I)
			V = E.Emit(MIR::FOperator{MIR::EOperator::Add}, Type::Float, std::array{V, V}).value();
		return V;
	};
	const auto A = Branch(), B = Branch();
	EXPECT_EQ(E.ValueIndex(A), E.ValueIndex(B));
	EXPECT_EQ(Module.GetValues().size(), MaterialProgramMaxDepth);
	EXPECT_FALSE(E.Emit(MIR::FOperator{MIR::EOperator::Add}, Type::Float, std::array{A, B}));

	const auto One = E.Emit(MIR::FConstant{{1.f}}, Type::Float, {}).value();
	const auto Sqrt = [&](uint32 V) { return E.Emit(MIR::FOperator{MIR::EOperator::Sqrt}, Type::Float, std::array{V}); };
	auto Folded = One;
	for (uint32 I = 1; I < MaterialProgramMaxDepth; ++I) Folded = Sqrt(Folded).value();
	EXPECT_EQ(E.ValueIndex(One), E.ValueIndex(Folded));
	EXPECT_TRUE(Sqrt(One));
	EXPECT_FALSE(Sqrt(Folded));
}

TEST(FMaterialProgramProjectionTests,
	CodeAffectingInputsParticipateInIdentityAndRuntimeStateDoesNot)
{
	const Durin::MIR::FCompilerInput BaselineInput =
		MakeSyntheticMaterialCompilerInput();
	const auto Baseline = Durin::PrepareMaterialProgram(BaselineInput);
	ASSERT_TRUE(Baseline);
	const auto ExpectDifferent = [&](Durin::MIR::FCompilerInput Candidate) {
		const auto Result = Durin::PrepareMaterialProgram(Candidate);
		ASSERT_TRUE(Result);
		EXPECT_NE(Result.Identity, Baseline.Identity);
	};

	Durin::MIR::FCompilerInput ProgramChange = BaselineInput;
	MIR::FModuleBuilder::Attribute(ProgramChange.IR, Durin::EMaterialProperty::MP_WorldPositionOffset).Literal.X = .125f;
	ExpectDifferent(std::move(ProgramChange));

	Durin::MIR::FCompilerInput DependencyChange = BaselineInput;
	DependencyChange.Environment.Dependencies.front().ContentHash.HashLow++;
	ExpectDifferent(std::move(DependencyChange));
	Durin::MIR::FCompilerInput CompilerChange = BaselineInput;
	CompilerChange.Environment.CompilerIdentity += ";revision=2";
	ExpectDifferent(std::move(CompilerChange));
	Durin::MIR::FCompilerInput TargetChange = BaselineInput;
	TargetChange.Environment.Target.SettingsDigest.HashLow ^= 1;
	EXPECT_FALSE(Durin::PrepareMaterialProgram(TargetChange));
	auto OtherPlatform = BaselineInput;
	OtherPlatform.Environment.Target = BaselineInput.Environment.Target == Durin::VulkanShaderTarget
		? Durin::MetalLibraryShaderTarget : Durin::VulkanShaderTarget;
	ExpectDifferent(std::move(OtherPlatform));
	Durin::MIR::FCompilerInput BlendChange = BaselineInput;
	BlendChange.StaticProperties.BlendMode =
		Durin::EMaterialBlendMode::Masked;
	ExpectDifferent(std::move(BlendChange));
	Durin::MIR::FCompilerInput ShadingChange = BaselineInput;
	ShadingChange.StaticProperties.ShadingModel =
		Durin::EMaterialShadingModel::Unlit;
	ExpectDifferent(std::move(ShadingChange));
	auto TwoSidedChange = BaselineInput;
	TwoSidedChange.StaticProperties.bTwoSided = !BaselineInput.StaticProperties.bTwoSided;
	ExpectDifferent(std::move(TwoSidedChange));
	Durin::MIR::FCompilerInput ThresholdChange = BaselineInput;
	ThresholdChange.StaticProperties.OpacityMaskThreshold = 0.5f;
	EXPECT_EQ(Durin::PrepareMaterialProgram(ThresholdChange).Identity, Baseline.Identity);
	ThresholdChange.StaticProperties.BlendMode = Durin::EMaterialBlendMode::Masked;
	const auto MaskedIdentity = Durin::PrepareMaterialProgram(ThresholdChange).Identity;
	ThresholdChange.StaticProperties.OpacityMaskThreshold = 0.75f;
	EXPECT_NE(Durin::PrepareMaterialProgram(ThresholdChange).Identity, MaskedIdentity);
	ThresholdChange.StaticProperties.OpacityMaskThreshold = -0.0f;
	const auto ZeroIdentity = Durin::PrepareMaterialProgram(ThresholdChange).Identity;
	ThresholdChange.StaticProperties.OpacityMaskThreshold = 0.0f;
	EXPECT_EQ(Durin::PrepareMaterialProgram(ThresholdChange).Identity, ZeroIdentity);

	Durin::MIR::FCompilerInput RuntimeOnly = BaselineInput;
	RuntimeOnly.StaticProperties.DepthWritePolicy =
		Durin::EMaterialDepthWritePolicy::Enabled;
	const auto RuntimeOnlyResult =
		Durin::PrepareMaterialProgram(RuntimeOnly);
	ASSERT_TRUE(RuntimeOnlyResult);
	EXPECT_EQ(RuntimeOnlyResult.Identity, Baseline.Identity);
	EXPECT_EQ(RuntimeOnlyResult.MaterialIdentity, Baseline.MaterialIdentity);

	auto SchedulingOnly = BaselineInput;
	SchedulingOnly.StaticProperties.BlendablePriority++;
	const auto Rescheduled = Durin::PrepareMaterialProgram(SchedulingOnly);
	ASSERT_TRUE(Rescheduled);
	EXPECT_EQ(Rescheduled.MaterialIdentity, Baseline.MaterialIdentity);

	Durin::MIR::FCompilerInput Invalid = BaselineInput;
	Invalid.Environment.Dependencies.push_back(
		Invalid.Environment.Dependencies.front());
	const auto InvalidResult = Durin::PrepareMaterialProgram(Invalid);
	EXPECT_FALSE(InvalidResult);
	ASSERT_FALSE(InvalidResult.Diagnostics.empty());
}

TEST(FMaterialProgramCompilerTests,
	RenormalizedIRPreservesSourceLayoutAndStageIdentity)
{
	Durin::FModuleManager::Get().LoadModule("RenderCore");
	Durin::MIR::FCompilerInput Input = MakeSyntheticMaterialCompilerInput();

	const auto CompilerEnvironmentResult = Durin::BuildDefaultMaterialCompilerEnvironment(
		Input.Environment);
	ASSERT_TRUE(CompilerEnvironmentResult) << CompilerEnvironmentResult.error();
	ASSERT_GE(Input.Environment.Dependencies.size(), 1u);
	const auto EnvironmentRoot = std::ranges::find(Input.Environment.Dependencies, "/Engine/MaterialCompilerEnvironment",
		&Durin::FMaterialCompilerDependency::VirtualPath);
	ASSERT_NE(EnvironmentRoot, Input.Environment.Dependencies.end());
	EXPECT_FALSE(EnvironmentRoot->ContentHash.IsZero());
	const auto Prepared = Durin::PrepareMaterialProgram(Input);
	ASSERT_TRUE(Prepared);
	const auto Repeated = Durin::PrepareMaterialProgram(Input);
	ASSERT_TRUE(Repeated);
	EXPECT_EQ(Repeated.Identity, Prepared.Identity);
	EXPECT_EQ(Repeated.Layout, Prepared.Layout);
	const auto Generated = Durin::GenerateMaterialProgramSlang(Prepared);
	const auto Regenerated = Durin::GenerateMaterialProgramSlang(Repeated);
	ASSERT_TRUE(Generated);
	ASSERT_TRUE(Regenerated);
	const auto& FirstSource = Generated.Source;
	EXPECT_EQ(FirstSource, Regenerated.Source);
	EXPECT_LE(FirstSource.size(), Durin::MaterialProgramMaxSourceBytes);
	EXPECT_NE(FirstSource.find("module DurinGeneratedMaterial"),
		std::string::npos);
	EXPECT_EQ(FirstSource.find(EnvironmentRoot->VirtualPath),
		std::string::npos);

	const auto Compiled = Durin::Testing::CompileMaterial(Input);
	ASSERT_TRUE(Compiled);
	EXPECT_EQ(Compiled->ShaderMapId, Prepared.Identity);
	ASSERT_EQ(Compiled->CompiledShaders.size(), Durin::GetDefaultMaterialShaderEntries().size());
	const auto Translation = Durin::MaterialBuildPrivate::TranslateMaterialInput(Input);
	ASSERT_TRUE(Translation);
	for (const auto& Job : Durin::MakeMaterialShaderStageRequests(Translation))
	{
		const bool GBuffer = Job.EntryPoints.front() == "GeometryFragmentMain";
		EXPECT_TRUE(Job.Source.contains("Material/MaterialVertexOutput.slang"));
		EXPECT_EQ(Job.Source.contains("Material/GBufferPass.slang"), GBuffer);
		EXPECT_EQ(std::ranges::contains(Job.AdditionalSourceTrees, "/Engine/Material/GBufferPass",
			&Durin::FShaderSourceTreeDescription::VirtualPath), GBuffer);
	}
	const auto& ForwardBindings = FindCompiledMaterialStage(*Compiled, "FragmentMain")->Reflection.ResourceBindings;
	EXPECT_EQ(ForwardBindings.size(), 22u);
	const auto LocalLights = std::ranges::find_if(ForwardBindings, [](const auto& Binding) {
		return Binding.Name == "LocalLights";
	});
	ASSERT_NE(LocalLights, ForwardBindings.end());
	EXPECT_EQ(LocalLights->Type, Durin::ERHIBindingType::BufferSRV);
	EXPECT_EQ(FindCompiledMaterialStage(*Compiled, "GeometryFragmentMain")->Reflection.ResourceBindings.size(), 14u);
	EXPECT_TRUE(FindCompiledMaterialStage(*Compiled, "ShadowFragmentMain")->Reflection.ResourceBindings.empty());

	Durin::MIR::FCompilerInput InvalidInput = Input;
	InvalidInput.Environment.Target.SettingsDigest.HashLow ^= 1;
	std::vector<Durin::FMaterialProgramDiagnostic> Diagnostics;
	EXPECT_FALSE(Durin::Testing::CompileMaterial(InvalidInput, &Diagnostics));
	EXPECT_FALSE(Diagnostics.empty());
}

TEST(FMaterialProgramCompilerTests, DirectIRProjectsOnlyLiveValuesAndBindings)
{
	using namespace Durin;
	MIR::FCompilerInput Input;
	Input.Environment = MakeSyntheticMaterialCompilerInput().Environment;

	MIR::FModuleBuilder::Append(Input.IR, MIR::MakeValue(MIR::FConstant{FMaterialProgramLiteral{.25f}}, EMaterialProgramValueType::Float));
	MIR::FModuleBuilder::Append(Input.IR, MIR::MakeValue(MIR::FConstant{FMaterialProgramLiteral{.5f}}, EMaterialProgramValueType::Float));
	MIR::FModuleBuilder::Append(Input.IR, MIR::MakeValue(MIR::FOperator{MIR::EOperator::Add}, EMaterialProgramValueType::Float, {0, 1}));
	MIR::FModuleBuilder::Append(Input.IR, MIR::MakeValue(MIR::EComposite::Splat3, EMaterialProgramValueType::Float3, {2}));
	MIR::FModuleBuilder::Append(Input.IR, MIR::MakeValue(MIR::FConstant{FMaterialProgramLiteral{9.f}}, EMaterialProgramValueType::Float));
	MIR::FModuleBuilder::Attribute(Input.IR, EMaterialProperty::MP_BaseColor).bExpression = true;
	MIR::FModuleBuilder::Attribute(Input.IR, EMaterialProperty::MP_BaseColor).ExpressionIndex = 3;
	for (uint32 Index = 0; Index < 40; ++Index) Input.Parameters.push_back({std::format("texture{}", Index), EMaterialParameterType::Texture});
	const auto Baseline = PrepareMaterialProgram(Input);
	ASSERT_TRUE(Baseline);
	const auto& Analysis = *Baseline.TranslationData;
	EXPECT_EQ(&Analysis.IR.GetValues()[0], &Input.IR.GetValues()[0]);
	EXPECT_EQ(Analysis.Evaluation.LiveNodes.size(), 4u);
	const auto Source = GenerateMaterialProgramSlang(Baseline);
	ASSERT_TRUE(Source);
	EXPECT_TRUE(Baseline.ActiveParameters.empty());
	MIR::FModuleBuilder::Attribute(Input.IR, EMaterialProperty::MP_BaseColor).Literal = {42, 43, 44};
	MIR::FModuleBuilder::Replace(Input.IR, 4, MIR::MakeValue(MIR::FParameter{MIR::EParameter::TextureParameter, "texture0"},
		EMaterialProgramValueType::Texture2D));
	const auto Reordered = PrepareMaterialProgram(Input);
	ASSERT_TRUE(Reordered);
	EXPECT_EQ(Reordered.Identity, Baseline.Identity);
	EXPECT_TRUE(Reordered.ActiveParameters.empty());
	EXPECT_EQ(Reordered.Layout.ResourceFieldCount, 0u);
	EXPECT_EQ(GenerateMaterialProgramSlang(Reordered).Source, Source.Source);
	const auto DetachedSource = GenerateMaterialProgramSlang(Input.IR);
	ASSERT_TRUE(DetachedSource);
	EXPECT_FALSE(DetachedSource.Source.contains("MaterialTexture0"));
	MIR::FModuleBuilder::Replace(Input.IR, 4, MIR::MakeValue(MIR::FConstant{{std::numeric_limits<float>::quiet_NaN()}}));
	EXPECT_FALSE(PrepareMaterialProgram(Input));
}

TEST(FMaterialProgramCompilerTests, DetachedIRRejectsMalformedInputsWithoutAuthoredGraphReconstruction)
{
	using namespace Durin;
	const auto Layout = CompileMaterialLayout({});
	ASSERT_TRUE(Layout);
	MIR::FModule IR;

	MIR::FModuleBuilder::Append(IR, MIR::MakeValue(MIR::FConstant{FMaterialProgramLiteral{.25f}}, EMaterialProgramValueType::Float));
	MIR::FModuleBuilder::Append(IR, MIR::MakeValue(MIR::FOperator{MIR::EOperator::Saturate}, EMaterialProgramValueType::Float, {0}));
	MIR::FModuleBuilder::Attribute(IR, EMaterialProperty::MP_Roughness).bExpression = true;
	MIR::FModuleBuilder::Attribute(IR, EMaterialProperty::MP_Roughness).ExpressionIndex = 1;
	ASSERT_TRUE(GenerateMaterialProgramSlang(IR, Layout.Layout));
	const auto Good = IR;
	const auto Reject = [&] {
		const auto Result = GenerateMaterialProgramSlang(IR, Layout.Layout);
		EXPECT_FALSE(Result);
		EXPECT_TRUE(Result.Source.empty());
		EXPECT_FALSE(Result.Diagnostics.empty());
		IR = Good;
	};
	const auto Invalid = [&](uint32 Index, MIR::FPendingValue Value) {
		MIR::FModuleBuilder::Replace(IR, Index, std::move(Value));
		Reject();
	};
	using Type = EMaterialProgramValueType;
	const MIR::FOperator Saturate{MIR::EOperator::Saturate};
	Invalid(1, MIR::MakeValue(Saturate, Type::Float, {1}));
	Invalid(1, MIR::MakeValue(Saturate, Type::Float, {0xffffffffu}));
	Invalid(1, MIR::MakeValue(Saturate));
	Invalid(0, MIR::MakeValue(MIR::FConstant{}, Type::Float2));
	Invalid(0, MIR::MakeValue(MIR::FConstant{{std::numeric_limits<float>::infinity()}}));
	Invalid(0, MIR::MakeValue(MIR::FParameter{MIR::EParameter::Parameter, "invalid"}));
	Invalid(1, MIR::MakeValue(Saturate, Type::Float, {0}, EMaterialEvaluationStage::Pixel));
	// A detached multiply requires an explicit splat.
	MIR::FModuleBuilder::Append(IR, MIR::MakeValue(MIR::EComposite::Splat3, EMaterialProgramValueType::Float3, {0}));
	MIR::FModuleBuilder::Append(IR, MIR::MakeValue(MIR::FOperator{MIR::EOperator::Multiply}, EMaterialProgramValueType::Float3, {2, 2}));
	ASSERT_TRUE(MIR::Validate(IR, Layout.Layout));
	Invalid(3, MIR::MakeValue(MIR::FOperator{MIR::EOperator::Multiply}, Type::Float3, {2, 0}));
	Invalid(1, MIR::MakeValue(MIR::FSwizzle{1, {1}}, Type::Float, {0}));
	for (uint32 Index = 2; Index <= MaterialProgramMaxDepth; ++Index)
		MIR::FModuleBuilder::Append(IR, MIR::MakeValue(MIR::FOperator{MIR::EOperator::Saturate}, EMaterialProgramValueType::Float, {Index - 1}));
	Reject();
	MIR::FModuleBuilder::Attribute(IR, EMaterialProperty::MP_Metallic).Literal.X = std::numeric_limits<float>::quiet_NaN(); Reject();
	const MIR::FShaderFunctionCall Call({.Result = {EMaterialProgramValueType::Float},
		.Parameters = std::vector(8, EMaterialProgramValueType::Float), .Body = "return arg0;"});
	for (uint32 Index = 0; Index < MaterialFunctionMaxExpandedLinks / 8; ++Index)
		MIR::FModuleBuilder::Append(IR, MIR::MakeValue(Call, Durin::EMaterialProgramValueType::Float, std::vector<uint32>(8, 0)));
	Reject();
}

TEST(FMaterialProgramCompilerTests, CompiledLayoutsAreTypedDeterministicAndDeviceBounded)
{
	using namespace Durin;
	std::vector<FMaterialCompilerParameterDeclaration> Parameters{
		{FGuid{0, 0, 0, 5}, EMaterialParameterType::Texture},
		{FGuid{0, 0, 0, 4}, EMaterialParameterType::Vector4},
		{FGuid{0, 0, 0, 3}, EMaterialParameterType::Vector},
		{FGuid{0, 0, 0, 2}, EMaterialParameterType::Vector2},
		{FGuid{0, 0, 0, 1}, EMaterialParameterType::Scalar}};
	const auto Built = CompileMaterialLayout(Parameters);
	ASSERT_TRUE(Built);
	EXPECT_TRUE(ValidateCompiledMaterialLayout(Built.Layout));
	EXPECT_EQ(Built.Layout.Identity.Version, CompiledMaterialRenderLayoutVersion);
	EXPECT_EQ(Built.Layout.UniformPayloadSize, 80u);
	EXPECT_EQ(Built.Layout.UniformFieldCount, 4u);
	EXPECT_EQ(Built.Layout.ResourceFieldCount, 1u);
	for (uint32 Index = 0; Index < 4; ++Index)
	{
		EXPECT_EQ(Built.Layout.Fields[Index].Offset, 16u * (Index + 1));
		EXPECT_EQ(Built.Layout.Fields[Index].Size, 4u * (Index + 1));
	}
	std::ranges::reverse(Parameters);
	EXPECT_EQ(CompileMaterialLayout(Parameters).Layout, Built.Layout);
	auto Broken = Built.Layout;
	Broken.Fields[1].Offset = Broken.Fields[0].Offset;
	EXPECT_EQ(ValidateCompiledMaterialLayout(Broken).Error, EMaterialLayoutError::InvalidField);
	Broken = Built.Layout;
	Broken.Fields[1].Type = EMaterialRenderValueType::Vector4;
	EXPECT_FALSE(ValidateCompiledMaterialLayout(Broken));
	Broken = Built.Layout;
	Broken.Identity.Id = FGuid::NewGuid();
	EXPECT_EQ(ValidateCompiledMaterialLayout(Broken).Error, EMaterialLayoutError::InvalidIdentity);
	Parameters.push_back(Parameters.front());
	EXPECT_EQ(CompileMaterialLayout(Parameters).Validation.Error, EMaterialLayoutError::DuplicateParameter);
	Parameters.pop_back();
	FMaterialCompilerResourceLimits Limits;
	Limits.Samplers = 2;
	EXPECT_EQ(CompileMaterialLayout(Parameters, Limits).Validation.Error, EMaterialLayoutError::ResourceLimit);
	Limits = {};
	Limits.UniformBufferBytes = 64;
	EXPECT_EQ(CompileMaterialLayout(Parameters, Limits).Validation.Error, EMaterialLayoutError::ResourceLimit);
	Parameters.clear();
	for (uint32 Index = 0; Index < MaterialMaxParameterDefinitionCount; ++Index)
		Parameters.push_back({FGuid{0, 0, 0, Index + 1}, EMaterialParameterType::Vector4});
	EXPECT_TRUE(CompileMaterialLayout(Parameters));
	Parameters.push_back({FGuid::NewGuid(), EMaterialParameterType::Scalar});
	EXPECT_FALSE(CompileMaterialLayout(Parameters));
}

TEST(FMaterialProgramCompilerTests, StaleProducerRequestsRejectBeforeGeneration)
{
	const auto Baseline = MakeSyntheticMaterialCompilerInput();
	const auto Current = Durin::Testing::CompileMaterial(Baseline);
	ASSERT_TRUE(Current);
	for (int Mutation = 0; Mutation < 3; ++Mutation)
	{
		auto Input = Baseline;
		if (Mutation == 0) Input.Environment.BuilderVersion ^= uint64{1} << 48;
		else if (Mutation == 1) --Input.Environment.AdapterVersion;
		else --Input.Environment.PassContractVersion;
		EXPECT_FALSE(Durin::PrepareMaterialProgram(Input));
		EXPECT_FALSE(Durin::MaterialBuildPrivate::TranslateMaterialInput(Input));
		std::vector<Durin::FMaterialProgramDiagnostic> Diagnostics;
		EXPECT_FALSE(Durin::Testing::CompileMaterial(Input, &Diagnostics));
		ASSERT_FALSE(Diagnostics.empty());
		EXPECT_EQ(Diagnostics.front().Message, "Material compiler environment identity, target, pass contract, or dependency bounds are invalid.");
	}
}

TEST(FMaterialProgramCompilerTests, CustomNumericTextureAndResourceFreeProgramsCompileWithTheirLayouts)
{
	using namespace Durin;
	MIR::FCompilerInput Input;
	Input.IR = MakeDefaultMaterialCompilerIR();
	std::expected<void, std::string> Error;
	const auto CompilerEnvironmentResult = BuildDefaultMaterialCompilerEnvironment(Input.Environment, VulkanShaderTarget);
	ASSERT_TRUE(CompilerEnvironmentResult) << CompilerEnvironmentResult.error();
	Input.StaticProperties.BlendMode = EMaterialBlendMode::Masked;
	const std::string Tint = "tint", UV = "uv", Texture = "texture", Amount = "amount";
	Input.Parameters = {{Tint, EMaterialParameterType::Vector4}, {UV, EMaterialParameterType::Vector4},
		{Texture, EMaterialParameterType::Texture}, {Amount, EMaterialParameterType::Scalar}};
	auto Add = [&](MIR::FOperationView Opcode, EMaterialProgramValueType Type,
		std::string Parameter, std::vector<uint32> Links = {}) {
		auto Node = Parameter.empty() ? MIR::MakeValue(Opcode, Type, Links)
			: MIR::MakeValue(MIR::FParameter{Opcode.As<MIR::FParameter>()->Op, std::move(Parameter)}, Type);
		ResolveNodeSemantics(Input.IR, Node);
		return MIR::FModuleBuilder::Append(Input.IR, std::move(Node));
	};
	const auto TintValue = Add(MIR::FParameter{MIR::EParameter::Parameter, {}}, EMaterialProgramValueType::Float4, Tint);
	const auto UVParameter = Add(MIR::FParameter{MIR::EParameter::Parameter, {}}, EMaterialProgramValueType::Float4, UV);
	const auto UVValue = Add(MIR::FSwizzle{2, {0, 1}}, EMaterialProgramValueType::Float2, {}, {UVParameter});

	const auto TextureValue = Add(MIR::FParameter{MIR::EParameter::TextureParameter, {}}, EMaterialProgramValueType::Texture2D, Texture);
	const auto Sample = Add(MIR::FTextureRead{EMaterialTextureReadMode::Implicit, MIR::ETexture::TextureSample2D}, EMaterialProgramValueType::Float4, {}, {TextureValue, UVValue});
	const auto Product = Add(MIR::FOperator{MIR::EOperator::Multiply}, EMaterialProgramValueType::Float4, {}, {TintValue, Sample});
	MIR::FModuleBuilder::Attribute(Input.IR, EMaterialProperty::MP_BaseColor).bExpression = true;
	MIR::FModuleBuilder::Attribute(Input.IR, EMaterialProperty::MP_BaseColor).ExpressionIndex = Add(MIR::FSwizzle{3, {0, 1, 2}}, EMaterialProgramValueType::Float3, {}, {Product});

	MIR::FModuleBuilder::Attribute(Input.IR, EMaterialProperty::MP_OpacityMask).bExpression = true;
	MIR::FModuleBuilder::Attribute(Input.IR, EMaterialProperty::MP_OpacityMask).ExpressionIndex = Add(MIR::FParameter{MIR::EParameter::Parameter, {}}, EMaterialProgramValueType::Float, Amount);
	const auto Compiled = Testing::CompileMaterial(Input);
	ASSERT_TRUE(Compiled);
	EXPECT_EQ(Compiled->GetUniformExpressionSet().Layout.Identity.Version, CompiledMaterialRenderLayoutVersion);
	EXPECT_EQ(Compiled->GetUniformExpressionSet().Layout.Fields.size(), 4u);
	const auto& Entries = Compiled->GetCompilationOutput().Entries;
	const auto Shadow = std::ranges::find(Entries, "FSurfaceMaskedShadowFragmentShader", [](const auto& E) { return E.Shader.ShaderType; });
	ASSERT_NE(Shadow, Entries.end());
	EXPECT_EQ(Shadow->Requirements.AttributeIDs, (std::vector{FMaterialAttributeDefinitionMap::GetID(EMaterialProperty::MP_OpacityMask)}));
	EXPECT_EQ(Shadow->Requirements.ParameterIDs, (std::vector<FMaterialFieldKey>{Amount}));
	EXPECT_TRUE(Shadow->Requirements.ResourceIndices.empty());
	EXPECT_TRUE(Shadow->Requirements.bUsesMask);
	for (const auto Name : {"ShadowFragmentMain", "HitProxyFragmentMain"})
		EXPECT_FALSE(std::ranges::any_of(FindCompiledMaterialStage(*Compiled, Name)->Reflection.ResourceBindings,
			[](const auto& B) { return B.Type == ERHIBindingType::Texture || B.Type == ERHIBindingType::Sampler; }));
	for (uint32 Mutation = 0; Mutation < 10; ++Mutation)
	{
		auto Map = std::make_shared<FMaterialShaderMap>(*Compiled);
		if (Mutation == 0) Map->CompilationOutput.Entries.front().Shader.PassContractVersion--;
		if (Mutation == 1) Map->CompilationOutput.Entries.front().Shader.ShaderType = "UnknownMaterialEntry";
		if (Mutation == 2) Map->CompilationOutput.Entries.push_back(Map->CompilationOutput.Entries.back());
		if (Mutation == 3) Map->CompilationOutput.Entries.front().Shader.Target.SettingsDigest.HashHigh ^= 1;
		if (Mutation == 4) {
			const auto Mesh = std::ranges::find_if(Map->CompilationOutput.Entries, [](const auto& E) { return E.Mesh.has_value(); });
			ASSERT_NE(Mesh, Map->CompilationOutput.Entries.end()); Mesh->Mesh->VertexFactoryType = "UnknownFactory";
		}
		if (Mutation == 5) Map->CompilationOutput.Entries.front().Requirements.ParameterIDs.push_back(FGuid::NewGuid());
		if (Mutation == 6) Map->CompilationOutput.Entries.front().Requirements.SceneTextures.push_back({});
		if (Mutation == 7) Map->CompilationOutput.Entries.front().Requirements.bUsesMask = !Map->CompilationOutput.Entries.front().Requirements.bUsesMask;
		if (Mutation == 8) Map->CompilationOutput.Entries.front().Requirements.Interpolators.push_back({.Type = EMaterialProgramValueType(255)});
		if (Mutation == 9) Map->PassContractVersion = MaterialPassContractVersion - 1;
		EXPECT_FALSE(ValidateMaterialShaderMap(*Map)) << Mutation;
	}
	// A coverage-only build removes the unrelated base-color texture from its
	// whole-module layout as well as both pixel entry closures.
	auto Coverage = Input; Coverage.StaticProperties.PassUsage = 4 | 8;
	const auto CoverageProgram = Testing::CompileMaterial(Coverage);
	ASSERT_TRUE(CoverageProgram);
	EXPECT_EQ(CoverageProgram->GetUniformExpressionSet().ActiveParameters, (std::vector<FMaterialCompilerParameterDeclaration>{{Amount, EMaterialParameterType::Scalar}}));
	EXPECT_EQ(CoverageProgram->GetUniformExpressionSet().Layout.ResourceFieldCount, 0u);

	EXPECT_EQ(Compiled->GetUniformExpressionSet().Layout.ResourceFieldCount, 1u);
	const auto& Map = *Compiled;
	EXPECT_TRUE(ValidateMaterialCompiledStages(Map.CompiledShaders, Map.GetUniformExpressionSet().Layout, {}, {}, Map.RequiredEntries));
	EXPECT_FALSE(ValidateMaterialCompiledStages(Map.CompiledShaders, Map.GetUniformExpressionSet().Layout, {}, {}, GetDefaultMaterialShaderEntries()));
	EXPECT_TRUE(ValidateMaterialShaderMap(*Compiled));

	auto InvalidArtifact = std::make_shared<FMaterialShaderMap>(*Compiled);
	InvalidArtifact->CompilationOutput.UniformExpressionSet.ActiveParameters.pop_back();
	EXPECT_FALSE(ValidateMaterialShaderMap(*InvalidArtifact));
	EXPECT_NE(Durin::GenerateMaterialProgramSlang(*Compiled).Source.find("MaterialTexture0.Sample(MaterialSampler0"), std::string::npos);
	std::ranges::reverse(Input.Parameters);
	const auto Reordered = PrepareMaterialProgram(Input);
	ASSERT_TRUE(Reordered);
	EXPECT_EQ(Reordered.Identity, Compiled->ShaderMapId);
	EXPECT_EQ(Reordered.Layout, Compiled->GetUniformExpressionSet().Layout);
	auto InvalidIR = Compiled->TranslationData->IR;
	MIR::FModuleBuilder::Replace(InvalidIR, 0, MIR::MakeValue(MIR::EExternal::UVChannel, EMaterialProgramValueType::Float2, {0xffffffffu}));
	EXPECT_FALSE(GenerateMaterialProgramSlang(InvalidIR, Compiled->GetUniformExpressionSet().Layout));

	Input.IR = MakeDefaultMaterialCompilerIR();
	Input.Parameters.clear();
	Input.StaticProperties = {.ShadingModel = EMaterialShadingModel::Unlit};
	const auto ResourceFree = Testing::CompileMaterial(Input);
	ASSERT_TRUE(ResourceFree);
	EXPECT_TRUE(ResourceFree->GetUniformExpressionSet().Layout.Fields.empty());
	for (const auto& Stage : ResourceFree->CompiledShaders)
	{
		if (Stage.Stage->SourceEntryPoint == "HitProxyFragmentMain")
		{
			ASSERT_EQ(Stage.Stage->Reflection.ResourceBindings.size(), 1u);
			EXPECT_EQ(Stage.Stage->Reflection.ResourceBindings.front().Name, "HitProxy");
		}
		else if (Stage.Stage->Frequency == EShaderFrequency::Fragment) EXPECT_TRUE(Stage.Stage->Reflection.ResourceBindings.empty()) << Stage.Stage->SourceEntryPoint;
	}
}

TEST(FMaterialProgramCompilerTests, ExplicitUVAndSurfaceCompositionUseOnlyAuthoredInputs)
{
	using namespace Durin;
	MIR::FCompilerInput Input;
	Input.IR = MakeDefaultMaterialCompilerIR();

	const auto CompilerEnvironmentResult = BuildDefaultMaterialCompilerEnvironment(Input.Environment);
	ASSERT_TRUE(CompilerEnvironmentResult) << CompilerEnvironmentResult.error();
	const std::string Channel = "channel", Angle = "angle";
	Input.Parameters = {{Channel, EMaterialParameterType::Scalar}, {Angle, EMaterialParameterType::Scalar}};
	auto Add = [&](MIR::FOperationView Op, EMaterialProgramValueType Type,
		std::vector<uint32> Links = {}, std::string Parameter = {}, FMaterialProgramLiteral Literal = {}) {
		auto Node = Op.As<MIR::FConstant>() ? MIR::MakeValue(MIR::FConstant{Literal}, Type)
			: Parameter.empty() ? MIR::MakeValue(Op, Type, Links)
			: MIR::MakeValue(MIR::FParameter{Op.As<MIR::FParameter>()->Op, std::move(Parameter)}, Type);
		ResolveNodeSemantics(Input.IR, Node);
		return MIR::FModuleBuilder::Append(Input.IR, std::move(Node));
	};
	const auto ChannelValue = Add(MIR::FParameter{MIR::EParameter::Parameter, {}}, EMaterialProgramValueType::Float, {}, Channel);
	const auto AngleValue = Add(MIR::FParameter{MIR::EParameter::Parameter, {}}, EMaterialProgramValueType::Float, {}, Angle);
	const auto UV = Add(MIR::EExternal::UVChannel, EMaterialProgramValueType::Float2, {ChannelValue});
	const auto Sin = Add(MIR::FOperator{MIR::EOperator::Sine}, EMaterialProgramValueType::Float, {AngleValue});
	const auto Cos = Add(MIR::FOperator{MIR::EOperator::Cosine}, EMaterialProgramValueType::Float, {AngleValue});
	const auto Factor = Add(MIR::EComposite::MakeFloat2, EMaterialProgramValueType::Float2, {Sin, Cos});
	const auto Product = Add(MIR::FOperator{MIR::EOperator::Multiply}, EMaterialProgramValueType::Float2, {UV, Factor});
	const auto X = Add(MIR::FSwizzle{1, {0}}, EMaterialProgramValueType::Float, {Product});

	const auto Color = Add(MIR::EComposite::MakeFloat3, EMaterialProgramValueType::Float3, {X, Sin, Cos});
	for (auto Property : {EMaterialProperty::MP_BaseColor, EMaterialProperty::MP_EmissiveColor})
	{
		auto& Root = MIR::FModuleBuilder::Attribute(Input.IR, Property);
		Root.bExpression = true;
		Root.ExpressionIndex = Color;
	}
	const auto Prepared = PrepareMaterialProgram(Input);
	ASSERT_TRUE(Prepared);
	EXPECT_EQ(Prepared.Layout.Fields.size(), 2u);
	EXPECT_EQ(Prepared.Layout.ResourceFieldCount, 0u);
	const auto Source = GenerateMaterialProgramSlang(Prepared);
	ASSERT_TRUE(Source);
	EXPECT_NE(Source.Source.find("SelectAuthoredUV(input,"), std::string::npos);
	EXPECT_EQ(Source.Source.find("MakeAuthoredSurface"), std::string::npos);
	MIR::FModuleBuilder::Replace(Input.IR, 2, MIR::MakeValue(MIR::EExternal::UVChannel, EMaterialProgramValueType::Float2, {Color}));
	EXPECT_FALSE(PrepareMaterialProgram(Input));
}

TEST(FMaterialProgramSchemaTests, InvalidTypedInstructionDoesNotMutateInput)
{
	using namespace Durin;
	auto Input = MakeSyntheticMaterialCompilerInput();
	ASSERT_FALSE(Input.IR.GetValues().empty());
	MIR::FModuleBuilder::Replace(Input.IR, 0, MIR::MakeValue(MIR::FOperator{static_cast<MIR::EOperator>(255)}));
	const auto Before = Input.IR;
	EXPECT_FALSE(PrepareMaterialProgram(Input));
	EXPECT_EQ(Input.IR, Before);
}

TEST(FMaterialProgramSchemaTests, EnvironmentInputsCompileWithoutMaterialParameters)
{
	using namespace Durin;
	TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	TStrongObjectPtr<DMaterialExpressionWorldPosition> Position(NewObject<DMaterialExpressionWorldPosition>());
	TStrongObjectPtr<DMaterialExpressionTime> Time(NewObject<DMaterialExpressionTime>());
	Position->Id = FGuid::NewGuid();
	Time->Id = FGuid::NewGuid();
	const std::array<DMaterialExpression*, 2> Expressions{Position.Get(), Time.Get()};
	FMaterialRootInputs Outputs;
	Outputs.Get(EMaterialProperty::MP_BaseColor) = {Position.Get()}; Outputs.Get(EMaterialProperty::MP_Roughness) = {Time.Get()};
	Outputs.Get(EMaterialProperty::MP_OpacityMask) = {Time.Get()};
	ASSERT_TRUE(Material->SetMaterialExpressions(Expressions, Outputs));
	EXPECT_TRUE(Material->GetParameterDefinitions().empty());
	FMaterialCompilerEnvironment Environment;

	const auto CompilerEnvironmentResult = BuildDefaultMaterialCompilerEnvironment(Environment);
	ASSERT_TRUE(CompilerEnvironmentResult) << CompilerEnvironmentResult.error();
	auto Properties = Material->GetStaticProperties();
	Properties.BlendMode = EMaterialBlendMode::Masked;
	ASSERT_TRUE(Material->SetStaticProperties(Properties));
	auto InputCapture = SnapshotMaterialCompilerInput(*Material, Environment);
	ASSERT_TRUE(InputCapture);
	auto& Input = InputCapture.Snapshot->Input;
	const auto Prepared = PrepareMaterialProgram(Input);
	ASSERT_TRUE(Prepared);
	const auto Source = GenerateMaterialProgramSlang(Prepared);
	ASSERT_TRUE(Source);
	EXPECT_NE(Source.Source.find("input.worldPosition"), std::string::npos);
	EXPECT_NE(Source.Source.find("MaterialView.Parameters.x"), std::string::npos);
	EXPECT_EQ(Source.Source.find("Material.SurfaceParams"), std::string::npos);
	EXPECT_EQ(Source.Source.find("materialTime :"), std::string::npos);
	const auto Compiled = Testing::CompileMaterial(Input);
	ASSERT_TRUE(Compiled);
	EXPECT_TRUE(ValidateMaterialShaderMap(*Compiled));
	for (const auto& Stage : Compiled->CompiledShaders | std::views::take(4))
	{
		const auto Uniform = std::ranges::find(Stage.Stage->Reflection.ResourceBindings, "MaterialView",
			&FShaderResourceBinding::Name);
		ASSERT_NE(Uniform, Stage.Stage->Reflection.ResourceBindings.end()) << Stage.Stage->SourceEntryPoint;
		EXPECT_EQ(Uniform->Type, ERHIBindingType::UniformBuffer);
	}

	EXPECT_FALSE(GetMaterialProgramNodeSignature(MIR::EExternal::WorldPosition, EMaterialProgramValueType::Float4));
	EXPECT_FALSE(GetMaterialProgramNodeSignature(MIR::EExternal::Time, EMaterialProgramValueType::Float3));
}

TEST(FMaterialProgramProjectionTests, PackedAndIndividualInputsSharePropertyActivation)
{
	using namespace Durin;
	auto* Make = NewObject<DMaterialExpressionMakeMaterialAttributes>();
	Make->Id = FGuid::NewGuid();
	FMaterialRootInputs Roots;
	for (const auto& Field : FMaterialAttributeDefinitionMap::GetDefinitions())
	{
		DMaterialExpression* Value;
		if (Field.Semantics.Type == EMaterialProgramValueType::Float3)
		{
			auto* Vector = NewObject<DMaterialExpressionVector3Constant>();
			Vector->Value = {.1f, .2f, .3f};
			Value = Vector;
		}
		else
		{
			auto* Scalar = NewObject<DMaterialExpressionScalarConstant>();
			Scalar->Value = .25f;
			Value = Scalar;
		}
		Value->Id = FGuid::NewGuid();
		*Make->GetExpressionInputForProperty(Field.Property) = {Value};
		Roots.Get(Field.Property) = {Value};
	}
	auto Direct = MIR::BuildSurface(Roots);
	ASSERT_TRUE(Direct);
	Roots = {};
	Roots.bUseMaterialAttributes = true;
	Roots.Attributes = {Make};
	auto Surface = MIR::BuildSurface(Roots);
	ASSERT_TRUE(Surface);
	EXPECT_EQ(Direct.IR, Surface.IR);
	MIR::FCompilerInput Individual{{.IR = std::move(Direct.IR)}}, Packed{{.IR = std::move(Surface.IR)}};
	ASSERT_TRUE(BuildDefaultMaterialCompilerEnvironment(Individual.Environment));
	Packed.Environment = Individual.Environment;
	for (const auto Shading : {EMaterialShadingModel::DefaultLit, EMaterialShadingModel::Unlit, EMaterialShadingModel::ClearCoat})
		for (const auto Blend : {EMaterialBlendMode::Opaque, EMaterialBlendMode::Masked, EMaterialBlendMode::Translucent})
		{
			Individual.StaticProperties.ShadingModel = Packed.StaticProperties.ShadingModel = Shading;
			Individual.StaticProperties.BlendMode = Packed.StaticProperties.BlendMode = Blend;
			const auto A = PrepareMaterialProgram(Individual), B = PrepareMaterialProgram(Packed);
			if (Shading == EMaterialShadingModel::ClearCoat && Blend == EMaterialBlendMode::Translucent)
			{
				EXPECT_FALSE(A); EXPECT_FALSE(B);
				continue;
			}
			ASSERT_TRUE(A); ASSERT_TRUE(B);
			for (const auto& Definition : FMaterialAttributeDefinitionMap::GetDefinitions())
				if (!IsMaterialSurfaceOutputActive(Definition.Property, Individual.StaticProperties))
					for (const auto* Prepared : {&A, &B})
						EXPECT_FALSE(std::ranges::contains(Prepared->TranslationData->Evaluation.WholePixel.AttributeRoots,
							Definition.AttributeID, &MIR::FModule::FAttributeRoot::AttributeID));
			EXPECT_EQ(A.ActiveParameters, B.ActiveParameters);
			EXPECT_EQ(A.MaterialIdentity, B.MaterialIdentity);
			const auto SourceA = GenerateMaterialProgramSlang(A);
			const auto SourceB = GenerateMaterialProgramSlang(B);
			ASSERT_TRUE(SourceA); ASSERT_TRUE(SourceB);
			EXPECT_EQ(SourceA.Source, SourceB.Source);
		}
}

TEST(FMaterialProgramCompilerTests, AuthoringSelectorsCannotEnterTheValueGraph)
{
	static_assert(!std::is_constructible_v<Durin::MIR::FOperationView, Durin::Testing::EAuthoring>);
}

TEST(FMaterialProgramOwnershipTests, ShaderDiagnosticsAreCollectedDirectlyByMaterialAssembly)
{
	using namespace Durin;
	FMaterialTranslatedProgram Translation; Translation.Status = EMaterialProgramStatus::Ok;
	FShaderCompilerOutput Output; Output.Errors.emplace_back("first compiler error");
	FShaderCompilerError Error{"second compiler error"}; Error.ErrorVirtualFilePath = "/Generated/Test.slang"; Error.ErrorLineString = "7";
	Output.Errors.push_back(std::move(Error));
	FMaterialShaderMap Map;
	std::vector<FMaterialProgramDiagnostic> Diagnostics;
	ASSERT_EQ(Map.ProcessCompilationResults(std::move(Translation), std::move(Output), Diagnostics), EMaterialProgramStatus::Error);
	ASSERT_EQ(Diagnostics.size(), 2u);
	EXPECT_TRUE(Map.CompiledShaders.empty());
	EXPECT_EQ(Diagnostics[0].Message, "first compiler error");
	EXPECT_EQ(Diagnostics[1].Message, "/Generated/Test.slang(7): second compiler error");
}


TEST(FMaterialTextureReadTests, ModesValidateOperandDimensionsAndStageIntersection)
{
	using namespace Durin;
	using Type = EMaterialProgramValueType;
	using Stage = EMaterialEvaluationStage;
	using Mode = EMaterialTextureReadMode;
	for (const auto ReadMode : {Mode::Implicit, Mode::Level, Mode::Bias, Mode::Grad})
	{
		std::vector<FMaterialValueSemantics> Inputs{{Type::Texture2D}, {Type::Float2}};
		if (ReadMode == Mode::Level || ReadMode == Mode::Bias) Inputs.push_back({Type::Float});
		if (ReadMode == Mode::Grad) { Inputs.push_back({Type::Float2}); Inputs.push_back({Type::Float2}); }
		const auto Resolve = [&] { return ResolveMaterialProgramNodeSemantics(
			MIR::FTextureRead{ReadMode, MIR::ETexture::TextureSample2D}, Type::Float4, Inputs); };
		const auto Result = Resolve();
		ASSERT_TRUE(Result);
		EXPECT_EQ(Result->Stages, ReadMode == Mode::Level ? Stage::Both : Stage::Pixel);
		Inputs[1].Type = Type::Float3;
		EXPECT_FALSE(Resolve());
		Inputs[1].Type = Type::Float;
		EXPECT_FALSE(Resolve());
		Inputs[1] = {Type::Float2, Stage::Vertex};
		EXPECT_EQ(bool(Resolve()), ReadMode == Mode::Level);
		Inputs[1] = {Type::Float2, Stage::Pixel};
		ASSERT_TRUE(Resolve());
		EXPECT_EQ(Resolve()->Stages, Stage::Pixel);
		Inputs.push_back({Type::Float});
		EXPECT_FALSE(Resolve());
	}
	EXPECT_FALSE(GetMaterialProgramNodeSignature(MIR::FTextureRead{static_cast<Mode>(255), MIR::ETexture::TextureSample2D}, Type::Float4));
}

TEST(FMaterialTextureReadTests, ModesProduceDistinctIdentitiesAndReflectActiveBindings)
{
	using namespace Durin;

	using Type = EMaterialProgramValueType;
	using Mode = EMaterialTextureReadMode;
	std::set<FXxHash128> Identities;
	for (const auto Dimension : {EMaterialTextureDimension::Texture2D, EMaterialTextureDimension::TextureCube})
	for (const auto ReadMode : {Mode::Implicit, Mode::Level, Mode::Bias, Mode::Grad})
	{
		SCOPED_TRACE(static_cast<uint32>(ReadMode));
		MIR::FCompilerInput Input;
		Input.IR = MakeDefaultMaterialCompilerIR();
		ASSERT_TRUE(BuildDefaultMaterialCompilerEnvironment(Input.Environment, VulkanShaderTarget));
		const std::string TextureId = "texture";
		Input.Parameters = {{TextureId, EMaterialParameterType::Texture, Dimension}};
		const bool Cube = Dimension == EMaterialTextureDimension::TextureCube;
		const auto Add = [&](MIR::FPendingValue Node) {
			ResolveNodeSemantics(Input.IR, Node);
			return MIR::FModuleBuilder::Append(Input.IR, std::move(Node));
		};
		const auto Texture = Add(MIR::MakeValue(MIR::FParameter{MIR::EParameter::TextureParameter, TextureId}, Cube ? Type::TextureCube : Type::Texture2D));
		const auto UV = Add(MIR::MakeValue(MIR::FConstant{FMaterialProgramLiteral{1.f,.25f,.75f}}, Cube ? Type::Float3 : Type::Float2));
		std::vector<uint32> Operands{Texture, UV};
		if (ReadMode == Mode::Level || ReadMode == Mode::Bias)
			Operands.push_back(Add(MIR::MakeValue(MIR::FConstant{FMaterialProgramLiteral{1}}, Type::Float)));
		if (ReadMode == Mode::Grad) { Operands.push_back(UV); Operands.push_back(UV); }
		const auto Sample = Add(MIR::MakeValue(MIR::FTextureRead{ReadMode, Cube ? MIR::ETexture::TextureSampleCube : MIR::ETexture::TextureSample2D}, Type::Float4, Operands));
		const auto RGB = Add(MIR::MakeValue(MIR::FSwizzle{3, {0,1,2}}, Type::Float3, {Sample}));
		auto& Emissive = MIR::FModuleBuilder::Attribute(Input.IR, EMaterialProperty::MP_EmissiveColor);
		Emissive.bExpression = true; Emissive.ExpressionIndex = RGB;
		const auto Prepared = PrepareMaterialProgram(Input);
		ASSERT_TRUE(Prepared);
		EXPECT_TRUE(Identities.insert(Prepared.Identity.Digest).second);

		const auto Compiled = Testing::CompileMaterial(Input);
		ASSERT_TRUE(Compiled);
		for (const auto& Shader : Compiled->CompiledShaders)
		{
			const bool PixelSurface = Shader.Stage->SourceEntryPoint == "FragmentMain" || Shader.Stage->SourceEntryPoint == "GeometryFragmentMain";
			EXPECT_EQ(std::ranges::contains(Shader.Stage->Reflection.ResourceBindings, "MaterialTexture0", &FShaderResourceBinding::Name), PixelSurface);
		}
		MIR::FModuleBuilder::Attribute(Input.IR, EMaterialProperty::MP_WorldPositionOffset).bExpression = true;
		MIR::FModuleBuilder::Attribute(Input.IR, EMaterialProperty::MP_WorldPositionOffset).ExpressionIndex = RGB;
		const auto Vertex = PrepareMaterialProgram(Input);
		EXPECT_EQ(bool(Vertex), ReadMode == Mode::Level);
		if (ReadMode == Mode::Level)
		{
			const auto VertexCompiled = Testing::CompileMaterial(Input);
			ASSERT_TRUE(VertexCompiled);
			for (const auto& Shader : VertexCompiled->CompiledShaders)
				if (Shader.Stage->Frequency == EShaderFrequency::Vertex)
					EXPECT_TRUE(std::ranges::contains(Shader.Stage->Reflection.ResourceBindings, "MaterialTexture0", &FShaderResourceBinding::Name));
		}
		MIR::FModuleBuilder::Replace(Input.IR, Sample, MIR::MakeValue(MIR::FTextureRead{static_cast<Mode>(255)}, Type::Float4, Operands));
		EXPECT_FALSE(PrepareMaterialProgram(Input));
	}
}

TEST(FMaterialSceneTextureTests, BlendableSchedulingReusesMapsAndAlphaChangesTheEntryContract)
{
	using namespace Durin;
	MIR::FCompilerInput Input{{.IR = MakeDefaultMaterialCompilerIR()}};
	Input.IR.Domain = EMaterialDomain::PostProcess;
	Input.StaticProperties.ShadingModel = EMaterialShadingModel::Unlit;
	ASSERT_TRUE(BuildDefaultMaterialCompilerEnvironment(Input.Environment, VulkanShaderTarget));
	const auto Initial = Testing::CompileMaterial(Input);
	ASSERT_TRUE(Initial);
	Input.StaticProperties.BlendablePriority = -50;
	EXPECT_EQ(Testing::CompileMaterial(Input), Initial);
	Input.StaticProperties.BlendableLocation = EBlendableLocation::BL_SceneColorBeforeBloom;
	EXPECT_EQ(Testing::CompileMaterial(Input), Initial);
	Input.StaticProperties.bBlendableOutputAlpha = true;
	const auto Alpha = Testing::CompileMaterial(Input);
	ASSERT_TRUE(Alpha);
	EXPECT_NE(Initial->ShaderMapId, Alpha->ShaderMapId);
	EXPECT_EQ(Testing::CompileMaterial(Input), Alpha);
	const auto& Output = Alpha->GetCompilationOutput();
	ASSERT_EQ(Output.Entries.size(), 1u);
	EXPECT_TRUE(std::ranges::contains(Output.Entries.front().Requirements.SceneTextures,
		FMaterialSceneTextureRequirement{EMaterialSceneTextureId::PostProcessInput0, EMaterialSceneTextureFilter::Point}));
	auto Stale = Initial->GetCompilationOutput();
	Stale.StaticProperties.bBlendableOutputAlpha = true;
	EXPECT_FALSE(ValidateMaterialCompilationOutput(Stale, Initial->Target, Initial->CompiledShaders));
}

TEST(FMaterialSceneTextureTests, PostProcessReadsCompileWithExactSceneBindings)
{
	using namespace Durin;
	using Type = EMaterialProgramValueType;
	for (const bool Depth : {false, true})
	{
		SCOPED_TRACE(Depth);
		MIR::FCompilerInput Input{{.IR = MakeDefaultMaterialCompilerIR()}};
		Input.IR.Domain = EMaterialDomain::PostProcess;
		Input.StaticProperties.ShadingModel = EMaterialShadingModel::Unlit;
		const auto EnvironmentResult = BuildDefaultMaterialCompilerEnvironment(Input.Environment, VulkanShaderTarget);
		ASSERT_TRUE(EnvironmentResult) << EnvironmentResult.error();
		const auto Add = [&](MIR::FPendingValue Node) { ResolveNodeSemantics(Input.IR, Node); const auto I = uint32(Input.IR.GetValues().size()); MIR::FModuleBuilder::Append(Input.IR, std::move(Node)); return I; };
		const auto UV = Add(MIR::MakeValue(MIR::EExternal::ScreenPosition, Type::Float2));
		const auto Read = Add(MIR::MakeValue(MIR::FSceneTextureRead{Depth ? EMaterialSceneTextureId::SceneDepth : EMaterialSceneTextureId::PostProcessInput0,
				Depth ? EMaterialSceneTextureFilter::Point : EMaterialSceneTextureFilter::Linear, Depth ? MIR::ESceneTexture::SceneDepth : MIR::ESceneTexture::SceneTexture}, Depth ? Type::Float3 : Type::Float4, {UV}));
		const auto Color = Depth ? Read : Add(MIR::MakeValue(MIR::FSwizzle{3, {0,1,2}}, Type::Float3, {Read}));
		auto& Root = MIR::FModuleBuilder::Attribute(Input.IR, EMaterialProperty::MP_EmissiveColor); Root.bExpression = true; Root.ExpressionIndex = Color;
		const auto Compiled = Testing::CompileMaterial(Input);
		ASSERT_TRUE(Compiled);
		const auto& Map = *Compiled;
		ASSERT_EQ(Map.GetCompilationOutput().Entries.size(), 1u);
		const auto& Entry = Map.GetCompilationOutput().Entries.front();
		EXPECT_FALSE(Entry.Mesh);
		EXPECT_EQ(Entry.Shader.ShaderType, "FPostProcessMaterialShader");
		const auto& SceneInputs = Entry.Requirements.SceneTextures;
		EXPECT_EQ(SceneInputs.size(), Depth ? 2u : 1u);
		EXPECT_TRUE(std::ranges::contains(SceneInputs, FMaterialSceneTextureRequirement{
			EMaterialSceneTextureId::PostProcessInput0, EMaterialSceneTextureFilter::Linear}));
		EXPECT_EQ(std::ranges::contains(SceneInputs, FMaterialSceneTextureRequirement{
			EMaterialSceneTextureId::SceneDepth, EMaterialSceneTextureFilter::Point}), Depth);
		ASSERT_EQ(Map.CompiledShaders.size(), 1u);
		EXPECT_EQ(Map.CompiledShaders.front().Stage->SourceEntryPoint, "PostProcessMaterialMain");
		const auto& Bindings = Map.CompiledShaders.front().Stage->Reflection.ResourceBindings;
		EXPECT_TRUE(std::ranges::contains(Bindings, "PostProcessInput0", &FShaderResourceBinding::Name));
		EXPECT_EQ(std::ranges::contains(Bindings, "MaterialSceneDepth", &FShaderResourceBinding::Name), Depth);
		EXPECT_FALSE(std::ranges::contains(Bindings, "MaterialPrimitive", &FShaderResourceBinding::Name));
		Input.IR.Domain = EMaterialDomain::Surface; EXPECT_FALSE(PrepareMaterialProgram(Input));
        MIR::FModuleBuilder::Attribute(Input.IR, EMaterialProperty::MP_EmissiveColor).bExpression = false;
        auto& Inactive = MIR::FModuleBuilder::Attribute(Input.IR, EMaterialProperty::MP_BaseColor); Inactive.bExpression = true; Inactive.ExpressionIndex = Color;
        EXPECT_TRUE(PrepareMaterialProgram(Input)); // Unlit Surface does not execute BaseColor.
        Inactive.bExpression = false; MIR::FModuleBuilder::Attribute(Input.IR, EMaterialProperty::MP_EmissiveColor).bExpression = true;
		Input.IR.Domain = EMaterialDomain::PostProcess;
		const auto RejectRead = [&](EMaterialSceneTextureId Id, EMaterialSceneTextureFilter Filter) {
			auto Payload = Input.IR.GetValues()[Read].Get<MIR::FSceneTextureRead>();
			Payload.SceneTextureId = Id;
			Payload.Filter = Filter;
			MIR::FModuleBuilder::Replace(Input.IR, Read, MIR::MakeValue(Payload, Input.IR.GetValues()[Read].ResultType, {UV}, EMaterialEvaluationStage::Pixel));
			EXPECT_FALSE(PrepareMaterialProgram(Input));
		};
		RejectRead(EMaterialSceneTextureId::SceneDepth, EMaterialSceneTextureFilter::Linear);
		RejectRead(EMaterialSceneTextureId::DeviceDepth, EMaterialSceneTextureFilter::Linear);
		RejectRead(static_cast<EMaterialSceneTextureId>(255), EMaterialSceneTextureFilter::Point);
	}
}

TEST(FMaterialSpecularTests, DefaultsAndReachabilityDetermineSpecularCodeAndBindings)
{
    using namespace Durin;
    MIR::FCompilerInput Input{{.IR = MakeDefaultMaterialCompilerIR()}};
    ASSERT_TRUE(BuildDefaultMaterialCompilerEnvironment(Input.Environment, VulkanShaderTarget));
    const auto Baseline = Testing::CompileMaterial(Input); ASSERT_TRUE(Baseline);
    EXPECT_EQ(Durin::GenerateMaterialProgramSlang(*Baseline).Source.find("#define DURIN_MATERIAL_AUTHORED_SPECULAR 1"),std::string::npos);
    const auto FindGBuffer = [](const auto& Program) -> const FMaterialShaderEntryRequest& {
        return *std::ranges::find(Program->GetCompilationOutput().Entries, "FGBufferFragmentShader", [](const auto& E) { return E.Shader.ShaderType; });
    };
    MIR::FModuleBuilder::Attribute(Input.IR, EMaterialProperty::MP_Specular).Literal = {0.f};
    const auto NonDefault = Testing::CompileMaterial(Input); ASSERT_TRUE(NonDefault);
    EXPECT_NE(Durin::GenerateMaterialProgramSlang(*NonDefault).Source.find("#define DURIN_MATERIAL_AUTHORED_SPECULAR 1"),std::string::npos);
    EXPECT_EQ(FindGBuffer(Baseline).Shader.OutputLayout, FindGBuffer(NonDefault).Shader.OutputLayout);
    EXPECT_NE(Baseline->ShaderMapId,NonDefault->ShaderMapId);
    MIR::FModuleBuilder::Attribute(Input.IR, EMaterialProperty::MP_Specular).Literal = {.5f};
    const std::string Id = "specular";
    Input.Parameters = {{Id, EMaterialParameterType::Scalar}};
    MIR::FModuleBuilder::Append(Input.IR, MIR::MakeValue(MIR::FParameter{MIR::EParameter::Parameter, Id}, EMaterialProgramValueType::Float));
    auto& Specular = MIR::FModuleBuilder::Attribute(Input.IR, EMaterialProperty::MP_Specular);
    Specular.bExpression = true; Specular.ExpressionIndex = uint32(Input.IR.GetValues().size()-1);
    const auto Dynamic = Testing::CompileMaterial(Input); ASSERT_TRUE(Dynamic);
    EXPECT_NE(Durin::GenerateMaterialProgramSlang(*Dynamic).Source.find("#define DURIN_MATERIAL_AUTHORED_SPECULAR 1"),std::string::npos);
    EXPECT_EQ(Dynamic->GetUniformExpressionSet().Layout.Fields.size(), Baseline->GetUniformExpressionSet().Layout.Fields.size()+1);
    for (const auto& Entry : Dynamic->GetCompilationOutput().Entries)
        EXPECT_EQ(std::ranges::contains(Entry.Requirements.ParameterIDs,Id), Entry.Shader.ShaderType == "FSurfaceFragmentShader" || Entry.Shader.ShaderType == "FGBufferFragmentShader");
    Input.StaticProperties.ShadingModel = EMaterialShadingModel::Unlit;
    const auto Inactive = Testing::CompileMaterial(Input); ASSERT_TRUE(Inactive);
    EXPECT_TRUE(Inactive->GetUniformExpressionSet().Layout.Fields.empty());
    Input.StaticProperties.ShadingModel = EMaterialShadingModel::DefaultLit;
    MIR::FModuleBuilder::Replace(Input.IR, Specular.ExpressionIndex, MIR::MakeValue(MIR::FConstant{{.5f}}));
    const auto ExplicitDefault = Testing::CompileMaterial(Input); ASSERT_TRUE(ExplicitDefault);
    EXPECT_EQ(Durin::GenerateMaterialProgramSlang(*ExplicitDefault).Source.find("#define DURIN_MATERIAL_AUTHORED_SPECULAR 1"),std::string::npos);
}

TEST(FMaterialClearCoatTests, ModelAttributesReachForwardAndGBufferEntries)
{
	using namespace Durin;
	MIR::FCompilerInput Input{{.IR = MakeDefaultMaterialCompilerIR()}};
	ASSERT_TRUE(BuildDefaultMaterialCompilerEnvironment(Input.Environment, VulkanShaderTarget));
	const auto Default = Testing::CompileMaterial(Input);
	ASSERT_TRUE(Default);
	Input.StaticProperties.ShadingModel = EMaterialShadingModel::ClearCoat;
	const std::string WeightId = "weight", RoughId = "roughness";
	Input.Parameters = {{WeightId, EMaterialParameterType::Scalar}, {RoughId, EMaterialParameterType::Scalar}};
	for (const auto [Property, Id] : {std::pair{EMaterialProperty::MP_ClearCoat, WeightId}, std::pair{EMaterialProperty::MP_ClearCoatRoughness, RoughId}})
	{
		MIR::FModuleBuilder::Append(Input.IR, MIR::MakeValue(MIR::FParameter{MIR::EParameter::Parameter, Id}, EMaterialProgramValueType::Float));
		auto& Root = MIR::FModuleBuilder::Attribute(Input.IR, Property);
		Root.bExpression = true;
		Root.ExpressionIndex = uint32(Input.IR.GetValues().size() - 1);
	}
	const auto Coat = Testing::CompileMaterial(Input);
	ASSERT_TRUE(Coat);
	EXPECT_NE(Coat->ShaderMapId, Default->ShaderMapId);
	const auto GBuffer = [](const auto& P) -> const FMaterialShaderEntryRequest& { return *std::ranges::find(P->GetCompilationOutput().Entries, "FGBufferFragmentShader", [](const auto& E) { return E.Shader.ShaderType; }); };
	EXPECT_NE(GBuffer(Coat).Shader.OutputLayout, GBuffer(Default).Shader.OutputLayout);
	for (const auto& Entry : Coat->GetCompilationOutput().Entries)
	{
		const bool Pixel = Entry.Shader.ShaderType == "FSurfaceFragmentShader" || Entry.Shader.ShaderType == "FGBufferFragmentShader";
		EXPECT_EQ(std::ranges::contains(Entry.Requirements.ParameterIDs, WeightId), Pixel);
		EXPECT_EQ(std::ranges::contains(Entry.Requirements.ParameterIDs, RoughId), Pixel);
	}
	Input.StaticProperties.BlendMode = EMaterialBlendMode::Masked;
	const auto Masked = Testing::CompileMaterial(Input);
	ASSERT_TRUE(Masked);
	Input.StaticProperties.BlendMode = EMaterialBlendMode::Translucent;
	EXPECT_FALSE(Testing::CompileMaterial(Input));
	Input.StaticProperties.BlendMode = EMaterialBlendMode::Opaque;
	Input.StaticProperties.ShadingModel = EMaterialShadingModel::DefaultLit;
	const auto Inactive = Testing::CompileMaterial(Input);
	ASSERT_TRUE(Inactive);
	EXPECT_TRUE(Inactive->GetUniformExpressionSet().Layout.Fields.empty());
}

TEST(FMaterialSingleLayerWaterTests, SharedVerticesSupplyPrimitiveIdForCustomOutputOnly)
{
	using namespace Durin;
	using Type = EMaterialProgramValueType;
	MIR::FCompilerInput Input{{.IR = MakeDefaultMaterialCompilerIR()}};
	Input.StaticProperties.ShadingModel = EMaterialShadingModel::SingleLayerWater;
	ASSERT_TRUE(BuildDefaultMaterialCompilerEnvironment(Input.Environment, VulkanShaderTarget));
	const auto Add = [&](MIR::FPendingValue Node) {
		ResolveNodeSemantics(Input.IR, Node);
		return MIR::FModuleBuilder::Append(Input.IR, std::move(Node));
	};
	const auto Object = Add(MIR::MakeValue(MIR::EExternal::ObjectPosition, Type::Float3));
	const auto Camera = Add(MIR::MakeValue(MIR::EExternal::CameraPosition, Type::Float3));
	auto& Phase = MIR::FModuleBuilder::CustomOutput(Input.IR, SingleLayerWater::PhaseG);
	Phase.ExpressionIndex = Add(MIR::MakeValue(MIR::FOperator{MIR::EOperator::Distance}, Durin::EMaterialProgramValueType::Float, {Object, Camera}));
	for (const bool Connected : {true, false})
	{
		Phase.bExpression = Connected;
		const auto Translation = MaterialBuildPrivate::TranslateMaterialInput(Input);
		ASSERT_TRUE(Translation) << FormatMaterialProgramDiagnostics(Translation.Diagnostics);
		const auto Jobs = MakeMaterialShaderStageRequests(Translation);
		ASSERT_EQ(Jobs.size(), Translation.Entries.size());
		bool SawVertex = false, SawColor = false, SawDepth = false;
		for (size_t Index = 0; Index < Jobs.size(); ++Index)
		{
			const auto& Entry = Translation.Entries[Index];
			SCOPED_TRACE(Entry.Shader.ShaderType);
			const bool Vertex = Entry.Shader.Frequency == EShaderFrequency::Vertex;
			const bool Color = Entry.Shader.EntryPoint == "SingleLayerWaterFragmentMain";
			SawVertex |= Vertex;
			SawColor |= Color;
			SawDepth |= Entry.Shader.EntryPoint == "SingleLayerWaterDepthFragmentMain";
			const auto& Source = Jobs[Index].Source;
			EXPECT_EQ(Entry.Requirements.Context.bMaterialPrimitive, Connected && Color);
			EXPECT_EQ(Source.contains("nointerpolation uint sceneInstanceId : TEXCOORD7;"), Connected && (Vertex || Color));
			EXPECT_EQ(Source.contains("#define DURIN_MATERIAL_PIXEL_PRIMITIVE_DATA 1"), Connected && (Vertex || Color));
			EXPECT_EQ(Source.contains("GetMaterialPrimitiveData(input.sceneInstanceId)"), Connected && Color);
		}
		EXPECT_TRUE(SawVertex && SawColor && SawDepth);
		const auto Compiled = Testing::CompileMaterial(Input);
		ASSERT_TRUE(Compiled);
	}
}

TEST(FMaterialSingleLayerWaterTests, TypedWaterOutputCompilesWithPassSpecificRequirements)
{
	using namespace Durin;
	using P = EMaterialProperty;
	TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	TStrongObjectPtr<DMaterialExpressionSingleLayerWaterOutput> Water(
		NewObject<DMaterialExpressionSingleLayerWaterOutput>());
	const auto Slots = Water->GetOutputDefinition().Outputs;
	ASSERT_EQ(Water->GetNumOutputs(), static_cast<int32>(Slots.size()));
	for (int32 Index = 0; Index < Water->GetNumOutputs(); ++Index)
	{
		EXPECT_EQ(Water->GetInputName(Index), Slots[Index].Name);
		EXPECT_EQ(Water->GetInputValueType(Index), Slots[Index].Semantics.Type);
		EXPECT_NE(Water->GetInput(Index), nullptr);
	}
	EXPECT_FALSE(Water->GetOutput(0));
	TStrongObjectPtr<DMaterialExpressionVector3Constant> Coefficient(
		NewObject<DMaterialExpressionVector3Constant>());
	Water->Id = FGuid::NewGuid();
	Coefficient->Id = FGuid::NewGuid();
	Water->ColorScaleBehindWater = {Coefficient.Get()};
	const std::array<DMaterialExpression*, 2> Expressions{Water.Get(), Coefficient.Get()};
	FMaterialRootInputs Outputs;
	Outputs.Get(P::MP_Opacity).SetConstant({.2f});
	Outputs.Get(P::MP_OpacityMask).SetConstant({.7f});
	Outputs.Get(P::MP_WorldPositionOffset).SetConstant({1, 2, 3});
	Outputs.Get(P::MP_Refraction).SetConstant({1.25f});
	FMaterialStaticProperties Properties{.ShadingModel = EMaterialShadingModel::SingleLayerWater};
	ASSERT_TRUE(Material->SetStaticProperties(Properties));
	FMaterialCompilerEnvironment Environment;
	ASSERT_TRUE(BuildDefaultMaterialCompilerEnvironment(Environment, VulkanShaderTarget));
	EXPECT_FALSE(SnapshotMaterialCompilerInput(*Material, Environment));
	auto* Duplicate = NewObject<DMaterialExpressionSingleLayerWaterOutput>();
	Duplicate->Id = FGuid::NewGuid();
	Water->AbsorptionCoefficients = {Coefficient.Get()};
	Duplicate->AbsorptionCoefficients = {Coefficient.Get()};
	ASSERT_TRUE(Material->SetMaterialExpressions(std::array<DMaterialExpression*, 3>{Water.Get(), Duplicate, Coefficient.Get()}, Outputs));
	EXPECT_FALSE(SnapshotMaterialCompilerInput(*Material, Environment));

	Water->AbsorptionCoefficients = {};
	ASSERT_TRUE(Material->SetMaterialExpressions(Expressions, Outputs));
	const auto ColorOnly = SnapshotMaterialCompilerInput(*Material, Environment);
	ASSERT_FALSE(ColorOnly);
	ASSERT_FALSE(ColorOnly.Diagnostics.empty());
	EXPECT_EQ(ColorOnly.Diagnostics.front().NodeId, Water->Id);
	auto* LiveWater = Cast<DMaterialExpressionSingleLayerWaterOutput>(
		FindMaterialExpression(Material->GetExpressionCollection().Expressions, Water->Id));
	ASSERT_NE(LiveWater, nullptr);
	LiveWater->AbsorptionCoefficients = LiveWater->ColorScaleBehindWater;
	LiveWater->ColorScaleBehindWater = {};
	using Method = EMaterialRefractionMethod;
	for (const auto& [Blend, Refraction] : {
		std::pair{EMaterialBlendMode::Opaque, Method::IndexOfRefractionFromF0},
		std::pair{EMaterialBlendMode::Masked, Method::IndexOfRefraction},
		std::pair{EMaterialBlendMode::Opaque, Method::PixelNormalOffset}})
	{
		SCOPED_TRACE(static_cast<int>(Refraction));
		Properties.BlendMode = Blend;
		Properties.RefractionMethod = Refraction;
		Properties.RefractionDepthBias = 2.0f;
		ASSERT_TRUE(Material->SetStaticProperties(Properties));
		const auto Capture = SnapshotMaterialCompilerInput(*Material, Environment);
		ASSERT_TRUE(Capture) << FormatMaterialProgramDiagnostics(Capture.Diagnostics);
		auto ChangedWater = Capture.Snapshot->Input;
		const auto WaterPass = std::ranges::find(ChangedWater.Environment.Dependencies, "/Engine/Material/SingleLayerWaterPass",
			&FMaterialCompilerDependency::VirtualPath);
		ASSERT_NE(WaterPass, ChangedWater.Environment.Dependencies.end());
		WaterPass->ContentHash.HashLow ^= 1;
		const auto Original = PrepareMaterialProgram(Capture.Snapshot->Input);
		const auto Changed = PrepareMaterialProgram(ChangedWater);
		ASSERT_TRUE(Original);
		ASSERT_TRUE(Changed);
		EXPECT_NE(Original.Identity, Changed.Identity);
		const auto& IR = Capture.Snapshot->Input.IR;
		EXPECT_EQ(IR.GetCustomOutput(SingleLayerWater::Scattering).Literal, FMaterialProgramLiteral{});
		EXPECT_EQ(IR.GetCustomOutput(SingleLayerWater::PhaseG).Literal, FMaterialProgramLiteral{});
		EXPECT_EQ(IR.GetCustomOutput(SingleLayerWater::ColorScale).Literal, (FMaterialProgramLiteral{1, 1, 1}));
		EXPECT_TRUE(IR.GetCustomOutput(SingleLayerWater::Absorption).bExpression);
		EXPECT_EQ(IR.GetCustomOutputRoots().size(), 4u);
		EXPECT_FALSE(std::ranges::contains(IR.GetAttributeRoots(), SingleLayerWater::Absorption, &MIR::FModule::FAttributeRoot::AttributeID));
		const auto Translation = MaterialBuildPrivate::TranslateMaterialInput(Capture.Snapshot->Input);
		ASSERT_TRUE(Translation);
		const auto Jobs = MakeMaterialShaderStageRequests(Translation);
		ASSERT_FALSE(Jobs.empty());
		for (const auto& Job : Jobs)
		{
			ASSERT_EQ(Job.EntryPoints.size(), 1u);
			const bool WaterColor = Job.EntryPoints[0] == "SingleLayerWaterFragmentMain";
			EXPECT_EQ(Job.Source.contains("FMaterialCustomOutputs"), WaterColor) << Job.EntryPoints[0];
			const bool WaterDepth = Job.EntryPoints[0] == "SingleLayerWaterDepthFragmentMain";
			EXPECT_EQ(Job.Source.contains("Material/SingleLayerWaterDepthPass.slang"), WaterDepth);
			EXPECT_EQ(Job.Source.contains("Material/SingleLayerWaterPass.slang"), WaterColor);
			EXPECT_EQ(std::ranges::contains(Job.AdditionalSourceTrees, "/Engine/Material/SingleLayerWaterPass",
				&FShaderSourceTreeDescription::VirtualPath), WaterColor);
		}
		EXPECT_EQ(IR.GetAttribute(P::MP_Opacity).Literal.X, .2f);
		EXPECT_EQ(IR.GetAttribute(P::MP_Refraction).Literal.X, Refraction == Method::IndexOfRefractionFromF0 ? 1.0f : 1.25f);
		const auto Compiled = Testing::CompileMaterial(Capture.Snapshot->Input);
		ASSERT_TRUE(Compiled);
		const auto& Entries = Compiled->GetCompilationOutput().Entries;
		const auto Entry = std::ranges::find(Entries, "FSingleLayerWaterFragmentShader",
			[](const auto& Request) { return Request.Shader.ShaderType; });
		ASSERT_NE(Entry, Entries.end());
		const auto ShaderType = [](const auto& Request) { return Request.Shader.ShaderType; };
		const auto Depth = std::ranges::find(Entries, "FSingleLayerWaterDepthFragmentShader", ShaderType);
		ASSERT_NE(Depth, Entries.end());
		std::vector<FGuid> DepthInputs;
		if (Blend == EMaterialBlendMode::Masked) DepthInputs.push_back(FMaterialAttributeDefinitionMap::GetID(P::MP_OpacityMask));
		EXPECT_EQ(Depth->Requirements.AttributeIDs, DepthInputs);
		EXPECT_EQ(Depth->Requirements.bUsesMask, Blend == EMaterialBlendMode::Masked);
		const auto Spline = std::ranges::find(Entries, "FSplineMeshVertexShader", ShaderType);
		ASSERT_NE(Spline, Entries.end());
		EXPECT_EQ(Spline->Requirements.AttributeIDs, std::vector{FMaterialAttributeDefinitionMap::GetID(P::MP_WorldPositionOffset)});
		EXPECT_TRUE(Spline->Requirements.bUsesWPO);
		EXPECT_EQ(Entry->Requirements.bUsesMask, Blend == EMaterialBlendMode::Masked);
		EXPECT_TRUE(std::ranges::contains(Entry->Requirements.AttributeIDs, FMaterialAttributeDefinitionMap::GetID(P::MP_Opacity)));
		EXPECT_FALSE(std::ranges::contains(Entries, "FGBufferFragmentShader",
			[](const auto& Request) { return Request.Shader.ShaderType; }));
	}
	auto ShadowOnly = Properties;
	ShadowOnly.PassUsage = 4;
	ASSERT_TRUE(Material->SetStaticProperties(ShadowOnly));
	const auto ShadowCapture = SnapshotMaterialCompilerInput(*Material, Environment);
	ASSERT_TRUE(ShadowCapture);
	EXPECT_TRUE(ShadowCapture.Snapshot->Input.IR.GetCustomOutput(SingleLayerWater::Absorption).bExpression);
	const auto ShadowTranslation = MaterialBuildPrivate::TranslateMaterialInput(ShadowCapture.Snapshot->Input);
	ASSERT_TRUE(ShadowTranslation);
	EXPECT_FALSE(std::ranges::contains(ShadowTranslation.Selection->GetVariants(), "FSingleLayerWaterFragmentShader", &FMaterialShaderVariant::ShaderType));
	EXPECT_TRUE(ShadowTranslation.TranslationData->Evaluation.WholePixel.CustomOutputRoots.empty());
	for (const auto& Entry : ShadowTranslation.Entries)
		EXPECT_FALSE(std::ranges::contains(Entry.Requirements.AttributeIDs, SingleLayerWater::Absorption));
	ASSERT_TRUE(Material->SetStaticProperties(Properties));

	Properties.BlendMode = EMaterialBlendMode::Translucent;
	EXPECT_FALSE(Material->SetStaticProperties(Properties));
	Properties.BlendMode = EMaterialBlendMode::Opaque;
	EXPECT_FALSE(ValidateMaterialConfiguration(EMaterialDomain::PostProcess, Properties));
	LiveWater->PhaseG = LiveWater->AbsorptionCoefficients;
	EXPECT_FALSE(SnapshotMaterialCompilerInput(*Material, Environment));
}

TEST(FMaterialBindingContractTests, AdmissionPreservesCompilerAssignedLocations)
{
	using namespace Durin;
	auto Input = MakeSyntheticMaterialCompilerInput();
	const auto Environment = BuildDefaultMaterialCompilerEnvironment(Input.Environment, VulkanShaderTarget);
	ASSERT_TRUE(Environment) << Environment.error();
	auto Translation = MaterialBuildPrivate::TranslateMaterialInput(Input);
	ASSERT_TRUE(Translation);
	auto Jobs = PrepareMaterialShaderJobs(Translation, nullptr);
	ASSERT_TRUE(Jobs);
	ASSERT_FALSE(Jobs->empty());
	const auto Original = GenerateShaderParameterDeclaration("ConstantBuffer<MaterialUniform>", "Material");
	constexpr std::string_view Relocated = "[[vk::binding(11, 2)]] ConstantBuffer<MaterialUniform> Material;\n";
	for (auto& Job : *Jobs)
	{
		auto& Request = Job.Request;
		const auto Position = Request.Source.find(Original);
		ASSERT_NE(Position, std::string::npos);
		Request.Source.replace(Position, Original.size(), Relocated);
		Request.VirtualPath = "/Generated/AllocationIndependence/" + FXxHash128::HashBuffer(Request.Source).ToString();
		auto Output = FShaderCompilingManager::Get().CompileGeneratedSync(Request);
		ASSERT_TRUE(Output) << FormatShaderCompilerErrors(Output.Errors);
		ASSERT_EQ(Output.CompiledShaders.size(), 1u);
		Job.MaterialStage->Stage = std::move(Output.CompiledShaders.front());
	}
	FMaterialShaderMap Accepted;
	std::vector<FMaterialProgramDiagnostic> Diagnostics;
	ASSERT_EQ(Accepted.ProcessCompilationResults(std::move(Translation), {.Status = EShaderBuildStatus::Ok}, Diagnostics),
		EMaterialProgramStatus::Ok) << FormatMaterialProgramDiagnostics(Diagnostics);
	ASSERT_TRUE(ValidateMaterialShaderMap(Accepted));
	bool FoundMaterial = false;
	for (const auto& Entry : Accepted.GetCompilationOutput().Entries)
	{
		for (const auto& Binding : Entry.Bindings)
		{
			if (Binding.Name != "Material") continue;
			FoundMaterial = true;
			EXPECT_EQ(Binding.SetIndex, 2u);
			EXPECT_EQ(Binding.BindingIndex, 11u);
		}
	}
	EXPECT_TRUE(FoundMaterial);
}

TEST(FMaterialBindingContractTests, AdmissionRejectsInvalidReflectionAndBindingMaps)
{
    using namespace Durin;
    auto Input = MakeSyntheticMaterialCompilerInput();
    ASSERT_TRUE(BuildDefaultMaterialCompilerEnvironment(Input.Environment, VulkanShaderTarget));
    const auto Compiled = Testing::CompileMaterial(Input);
    ASSERT_TRUE(Compiled);
    const auto& Map = *Compiled;
    const auto Entry = std::ranges::find_if(Map.GetCompilationOutput().Entries, [](const auto& E) {
        return E.Shader.Frequency == EShaderFrequency::Fragment && !E.Bindings.empty();
    });
    ASSERT_NE(Entry, Map.GetCompilationOutput().Entries.end());
    const auto Slot = Entry - Map.GetCompilationOutput().Entries.begin();
    const auto& Types = FShaderType::GetTypeList();
    const auto Type = std::ranges::find_if(Types, [&](const auto* T) { return T->GetName() == Entry->Shader.ShaderType; });
    ASSERT_NE(Type, Types.end());
    const FShaderType* RuntimeType = *Type;
    ASSERT_EQ(RuntimeType->GetCategory(), EShaderTypeCategory::MeshMaterial);
    const auto& Entries = Map.GetCompilationOutput().Entries;
    const auto Vertex = std::ranges::find_if(Entries, [](const auto& E) {
        return E.Shader.Frequency == EShaderFrequency::Vertex && E.Mesh.has_value();
    });
    ASSERT_NE(Vertex, Entries.end());
    const auto* Descriptor = FindMaterialShaderEntry(Vertex->Shader.ShaderType);
    ASSERT_NE(Descriptor, nullptr);
    ASSERT_NE(Descriptor->VertexFactory, nullptr);
    FMaterialShaderTypes Admission;
    Admission.AddShaderType(RuntimeType, Entry->Shader.PermutationId);

    FMaterialShaders RuntimeMap;
    EXPECT_FALSE(Compiled->TryGetShaders(Admission, nullptr, RuntimeMap));
    ASSERT_TRUE(Compiled->TryGetShaders(Admission, Descriptor->VertexFactory, RuntimeMap));
    auto BadLayout = std::make_shared<FMaterialShaderMap>(Map);
    BadLayout->CompilationOutput.UniformExpressionSet.Layout.Identity.Id = FGuid{};
    EXPECT_FALSE(ValidateMaterialShaderMap(*BadLayout));
    for (uint32 Mutation : {0u, 7u, 8u, 9u, 11u, 12u, 16u})
    {
        SCOPED_TRACE(Mutation);
        auto Artifact = std::make_shared<FMaterialShaderMap>(Map);
        if (Mutation == 0) Artifact->CompilationOutput.Entries[Slot].Bindings.clear();
        if (Mutation == 7) Artifact->CompilationOutput.Entries[Slot].Bindings.front().ResourceIndex++;
        if (Mutation == 8) Artifact->CompilationOutput.BindingSchemaVersion++;
        if (Mutation == 9) Artifact->CompilationOutput.Entries[Slot].ParameterSchemaIdentity.HashLow ^= 1;
        if (Mutation == 11) Artifact->CompilationOutput.Entries[Slot].Bindings.push_back(Artifact->CompilationOutput.Entries[Slot].Bindings.front());
        if (Mutation == 12) Artifact->CompilationOutput.Entries[Slot].ParameterMapIdentity.HashLow ^= 1;
        if (Mutation == 16) ++Artifact->CompilationOutput.Entries[Slot].Bindings.front().BindingIndex;
        EXPECT_FALSE(ValidateMaterialShaderMap(*Artifact));
    }
    auto ReorderedMap = std::make_shared<FMaterialShaderMap>(Map);
    const auto Multi = std::ranges::find_if(ReorderedMap->CompilationOutput.Entries, [](const auto& E) { return E.Bindings.size() > 1; });
    ASSERT_NE(Multi, ReorderedMap->CompilationOutput.Entries.end());
    std::ranges::reverse(Multi->Bindings);
    EXPECT_FALSE(ValidateMaterialShaderMap(*ReorderedMap));
    FShaderReflectionData Empty;
    EXPECT_FALSE(ValidateMaterialShaderBindings(Empty, "FHitProxyFragmentShader", EShaderFrequency::Fragment, {}, {}));
    EXPECT_FALSE(ValidateMaterialShaderBindings(Empty, "FPostProcessMaterialShader", EShaderFrequency::Fragment, {}, {}));
}
