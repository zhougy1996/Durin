#include "../../../MaterialTestCompilation.h"
#include "Shader/MaterialShader.h"
#include "ShaderCore.h"
#include "MaterialShaderRegistrationTestFixture.h"
#include "Materials/MaterialAttributeDefinitionMap.h"
#include "Materials/MaterialExpression.h"
#include "Materials/MaterialExpressionArithmetic.h"
#include "Materials/MaterialExpressionSwitch.h"
#include "Materials/MaterialExpressionIO.h"
#include "Materials/MaterialExpressionParameter.h"
#include "Materials/MaterialExpressionConstant.h"
#include "Materials/MaterialExpressionVector.h"
#include "Materials/MaterialExpressionScene.h"
#include "Materials/MaterialExpressionSingleLayerWaterOutput.h"
#include "BuildServiceBackendPrivate.h"
#include "BuildCacheRecordPrivate.h"
#include "CacheDispatchPrivate.h"
#include "Shader/ShaderCompilingManager.h"
#include "Materials/MaterialDiagnosticSources.h"
#include "MetalShaderFormat.h"
#include "Materials/MaterialShaderMap.h"
#include "AssetForge/Builtins/PBRMaterialParameters.h"
#include "MaterialProgramTestFixture.h"
#include "Materials/MaterialTranslatedProgram.h"
#include "Materials/MaterialTranslation.h"
#include "Tasks/Task.h"
#include "Tasks/TaskScheduler.h"
#include "Misc/Paths.h"
#include "Misc/StringConvert.h"
#include "Threading/ThreadEvent.h"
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
#include "Shader/IShaderBuildModule.h"
#include "ShaderBuildTestSupport.h"

namespace
{
	using namespace Durin;

	auto FindCompiledMaterialStage(const Durin::FMaterialShaderMap& Map, std::string_view Name) -> const Durin::FShaderCode&
	{
		return *std::ranges::find(Map.CompiledShaders, Name, &Durin::FShaderCode::SourceEntryPoint);
	}

}


TEST(FMaterialCompilerTests, TypedInstructionsUseVersion34CanonicalNodeBytes)
{
	using namespace Durin;
	MIR::FModule Module;
	Module.Nodes = {
		{.Instruction = MIR::FConstant{{.25f}}},
		{.Instruction = MIR::FParameter{MIR::EParameter::Parameter, "Tint"}},
		{.Instruction = MIR::FOperator{MIR::EOperator::Add}, .Inputs = {0, 1}},
		{.Instruction = MIR::FSwizzle{1, {2}}, .Inputs = {2}},
		{.Instruction = MIR::FTextureRead{EMaterialTextureReadMode::Level, MIR::ETexture::TextureSampleCube},
			.ResultType = EMaterialProgramValueType::Float4, .Inputs = {1, 2, 0}},
		{.Instruction = MIR::FCustomDataRead{9}, .ResultType = EMaterialProgramValueType::Float3},
		{.Instruction = MIR::FSceneTextureRead{EMaterialSceneTextureId::SceneDepth,
			EMaterialSceneTextureFilter::Point, MIR::ESceneTexture::SceneDepth},
			.ResultType = EMaterialProgramValueType::Float3, .Inputs = {2}},
	};
	// The v33 header and node records precede the material domain and roots.
	static constexpr std::string_view ExpectedPrefix =
		"447572696e4d6174657269616c50726f6772616d4952002200000007000000"
		"00000300000000000000803e0000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000"
		"0100030000000000000000000000000000000000000000000400000054696e7400000000000000000000000000000000000000000000000000000000000000000000000000000000"
		"05000300020000000000000001000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000"
		"150003000100000002000000000000000000000000000000000000000000000001020000000000000000000000000000000000000000000000000000000000000000000000000000"
		"5003030003000000010000000200000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000001"
		"4d0203000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000009000000"
		"5302030001000000020000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000100";
	FByteBuffer Bytes;
	ASSERT_TRUE(MIR::EncodeCanonical(Module, Bytes));
	ASSERT_GE(Bytes.size(), ExpectedPrefix.size() / 2);
	EXPECT_EQ(StringUtils::BytesToHex(FByteView(Bytes).first(ExpectedPrefix.size() / 2)), ExpectedPrefix);
}

TEST(FMaterialCompilerTests, CanonicalSizeLimitIsCheckedBeforeEmittingBytes)
{
	using namespace Durin;
	MIR::FModule Module;
	Module.Nodes.push_back({.Instruction = MIR::FParameter{MIR::EParameter::Parameter, "Name"}});
	auto& Name = std::get<MIR::FParameter>(Module.Nodes.front().Instruction).Name;
	FByteBuffer Bytes;
	ASSERT_TRUE(MIR::EncodeCanonical(Module, Bytes));
	ASSERT_LT(Bytes.size(), MaterialProgramMaxCanonicalBytes);
	Name.resize(Name.size() + (MaterialProgramMaxCanonicalBytes - Bytes.size()), 'a');
	ASSERT_TRUE(MIR::EncodeCanonical(Module, Bytes));
	EXPECT_EQ(Bytes.size(), MaterialProgramMaxCanonicalBytes);

	Name.push_back('a');
	const auto Capacity = Bytes.capacity();
	const auto Oversized = MIR::EncodeCanonical(Module, Bytes);
	ASSERT_FALSE(Oversized);
	EXPECT_TRUE(Bytes.empty());
	EXPECT_EQ(Bytes.capacity(), Capacity);
	const auto Validation = MIR::Validate(Module, std::span<const FMaterialCompilerParameterDeclaration>{});
	ASSERT_FALSE(Validation);
	ASSERT_FALSE(Validation.Diagnostics.empty());
	EXPECT_EQ(Validation.Diagnostics.front().Message, Oversized.error());
	EXPECT_EQ(Oversized.error(), "Material IR canonical bytes exceed the supported byte bound.");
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
	EXPECT_EQ(Normal->Blend, EMaterialAttributeBlend::Linear);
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
		if (Case == 0) Input.IR.AttributeRoots.pop_back();
		if (Case == 1) Input.IR.AttributeRoots.back().AttributeID = Input.IR.AttributeRoots.front().AttributeID;
		if (Case == 2) Input.IR.AttributeRoots.front().AttributeID = {99,98,97,96};
		if (Case == 3) Input.IR.AttributeRoots.front().Type = EMaterialProgramValueType::Float;
		if (Case == 4) Input.IR.GetAttribute(EMaterialProperty::MP_WorldPositionOffset).LegalStages = EMaterialEvaluationStage::Pixel;
		if (Case == 5) Input.IR.CustomOutputRoots.push_back(Input.IR.AttributeRoots.front());
		if (Case == 6) Input.IR.GetCustomOutput(SingleLayerWater::Scattering).Type = EMaterialProgramValueType::Float;
		const auto Before = Input.IR;
		const auto Invalid = PrepareMaterialProgram(Input);
		EXPECT_FALSE(Invalid);
		EXPECT_FALSE(Invalid.Diagnostics.empty());
		EXPECT_TRUE(Invalid.CanonicalBytes.empty());
		EXPECT_EQ(Input.IR, Before);
	}
}

TEST(FMaterialAttributeContractTests, GuidRootOrderDoesNotChangeCanonicalIdentity)
{
	using namespace Durin;
	auto Input = MakeSyntheticMaterialCompilerInput();
	const auto First = PrepareMaterialProgram(Input);
	ASSERT_TRUE(First);
	std::ranges::reverse(Input.IR.AttributeRoots);
	const auto Reordered = PrepareMaterialProgram(Input);
	ASSERT_TRUE(Reordered);
	EXPECT_EQ(First.CanonicalBytes, Reordered.CanonicalBytes);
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
	EXPECT_NE(Map.CompiledShaders[*First].CodeHash, Map.CompiledShaders[*Second].CodeHash);
	EXPECT_TRUE(Map.IsComplete(Map.RequiredEntries));
	const FShaderType* ShaderType = &Type;
	for (const size_t Slot : {*First, *Second})
	{
		const auto& Contract = Map.CompilationOutput.Entries[Slot];
		FMaterialShaderTypes Request;
		Request.AddShaderType(ShaderType, Contract.Shader.PermutationId);

		FMaterialShaders Runtime;
		const auto Admitted = Compiled->TryGetShaders(Request, Factory, Runtime);
		ASSERT_TRUE(Admitted) << Admitted.error();
	}

	FMaterialShaderMap Prior(Map);
	Prior.CompiledShaders.erase(Prior.CompiledShaders.begin() + *First);
	EXPECT_FALSE(Prior.IsComplete(Map.RequiredEntries));
	auto Translation = MaterialBuildPrivate::TranslateMaterialInput(Input);
	ASSERT_TRUE(Translation);
	auto Jobs = PrepareMaterialShaderJobs(Translation, &Prior);
	ASSERT_TRUE(Jobs) << Jobs.error();
	ASSERT_EQ(Jobs->size(), 1u);
	EXPECT_EQ(Jobs->front().MaterialStage->Variant, Map.CompiledShaders[*First].Variant);
	EXPECT_TRUE(Translation.CompiledShaders[*Second].Code.SharesStorageWith(Map.CompiledShaders[*Second].Code));

	FMaterialShaderMap Swapped(Map);
	std::swap(Swapped.CompiledShaders[*First], Swapped.CompiledShaders[*Second]);
	EXPECT_FALSE(Swapped.IsComplete(Map.RequiredEntries));
	EXPECT_FALSE(Swapped.FindShaderIndex(Type, Factory, 37));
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
	const auto Resource = FMaterialProxyTestAccess::SubmitForCook(Input, Translation.Identity, Translation.Selection);
	Resource->FinishCompilation();
	const auto Compiled = Resource->GetGameThreadShaderMap();
	ASSERT_TRUE(Compiled);
	EXPECT_EQ(Translation.Selection, AcquireMaterialShaderMapLayout(Input.StaticProperties, Input.Environment, Input.IR.Domain));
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
	const auto Admitted = Compiled->TryGetShaders(Admission, GetM15TestFactory(), Accepted);
	ASSERT_TRUE(Admitted) << Admitted.error();
    ASSERT_TRUE(Accepted);
    const auto* Runtime = TMaterialShaderRef<FM15TestVertexShader>(Accepted).GetShader();
    ASSERT_NE(Runtime, nullptr);
    const auto Offset = std::ranges::find(Runtime->GetVertexFactoryParameters(), std::string("M15Offset"), &FShaderParameterBinding::Name);
    ASSERT_NE(Offset, Runtime->GetVertexFactoryParameters().end());
    EXPECT_FALSE(std::ranges::contains(Runtime->GetVertexFactoryParameters(), std::string("M15Unused"), &FShaderParameterBinding::Name));
    auto Buffer = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create("VFExtension", 64, 16, EBufferUsageFlags::UniformBuffer));
    EXPECT_FALSE(std::ranges::contains(Runtime->GetParameterBindings(), std::string("M15Offset"), &FShaderParameterBinding::Name));
    FM15Binding Element;
    std::vector<FRHIShaderParameterResource> Submitted;
    ASSERT_FALSE(Runtime->GetElementShaderBindings({}, Element, Submitted));
    Element.FactoryKey = GetM15TestFactory()->GetStableKey();
    for (uint32 ByteOffset : {16u, 32u})
    {
        Element.Offset = {Buffer.GetReference(), ByteOffset, 16};
        Submitted.clear();
        ASSERT_TRUE(Runtime->GetElementShaderBindings({}, Element, Submitted));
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
	EXPECT_FALSE(Map.FindShaderIndex(**LocalType, Local->VertexFactory(), Local->PermutationId));
	EXPECT_FALSE(Map.FindShaderIndex(*Type, Local->VertexFactory(), Admission.GetPermutationId(EShaderFrequency::Vertex)));
	EXPECT_FALSE(Compiled->TryGetShaders(Admission, Local->VertexFactory(), Accepted));
	Input.Environment.Quality = EMaterialQualityLevel::High;
	EXPECT_FALSE(std::ranges::contains(SelectMaterialShaderEntries(Input.StaticProperties, true, Input.IR.Domain, &Input.Environment), std::string("FM15TestVertexShader"), &FMaterialShaderVariant::ShaderType));
	Input.Environment.Quality = EMaterialQualityLevel::Low;
	Input.StaticProperties.GeometryUsage = 9;
	const auto SameEntry = Testing::CompileMaterial(Input);
	ASSERT_TRUE(SameEntry);
	EXPECT_EQ(std::ranges::count(SameEntry->CompiledShaders, std::string("VertexMain"), &FShaderCode::SourceEntryPoint), 2);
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
	Input.IR.Nodes = {{.Instruction = MIR::EExternal::Time, .ResultType = EMaterialProgramValueType::Float},
		{.Instruction = MIR::EComposite::Splat3, .ResultType = EMaterialProgramValueType::Float3, .Inputs = {0}}};
	auto& Root = Input.IR.GetAttribute(EMaterialProperty::MP_EmissiveColor); Root.bExpression = true; Root.ExpressionIndex = 1;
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
	const auto MakeCall = [](std::string Body) {
		return MIR::FShaderFunctionCall({{Type::Float3}, {Type::Float}, std::move(Body)});
	};
	Input.IR.Nodes = {
		{.Instruction = MIR::EExternal::Time},
		{.Instruction = MakeCall("return arg0.xxx;"), .ResultType = Type::Float3, .Inputs = {0}},
		{.Instruction = MakeCall("return arg0.xxx;"), .ResultType = Type::Float3, .Inputs = {0}},
		{.Instruction = MIR::FOperator{MIR::EOperator::Add}, .ResultType = Type::Float3, .Inputs = {1, 2}}};
	auto& Root = Input.IR.GetAttribute(EMaterialProperty::MP_EmissiveColor);
	Root.bExpression = true;
	Root.ExpressionIndex = 3;
	const auto Original = MaterialBuildPrivate::TranslateMaterialInput(Input);
	ASSERT_TRUE(Original) << FormatMaterialProgramDiagnostics(Original.Diagnostics);
	ASSERT_EQ(Original.TranslationData->IR.Nodes.size(), 3u);
	const auto Before = MakeMaterialShaderStageRequests(Original);
	ASSERT_FALSE(Before.empty());
	Input.IR.Nodes[1].Instruction = Input.IR.Nodes[2].Instruction = MakeCall("return -arg0.xxx;");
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
	auto Add = [&](MIR::FNode Node) {
		Input.IR.Nodes.push_back(Node);
		return uint32(Input.IR.Nodes.size() - 1);
	};
	const auto Color = Add({.Instruction = MIR::FCustomDataRead{3, MIR::ECustomData::InstanceCustomData},
		.ResultType = EMaterialProgramValueType::Float3});
	const auto Offset = Add({.Instruction = MIR::FCustomDataRead{29, MIR::ECustomData::PrimitiveCustomData},
		.ResultType = EMaterialProgramValueType::Float3});
	Input.IR.GetAttribute(static_cast<EMaterialProperty>(static_cast<size_t>(EMaterialProperty::MP_EmissiveColor))).bExpression = true;
	Input.IR.GetAttribute(static_cast<EMaterialProperty>(static_cast<size_t>(EMaterialProperty::MP_EmissiveColor))).ExpressionIndex = Color;
	Input.IR.GetAttribute(EMaterialProperty::MP_WorldPositionOffset).bExpression = true;
	Input.IR.GetAttribute(EMaterialProperty::MP_WorldPositionOffset).ExpressionIndex = Offset;

	const auto Compiled = Testing::CompileMaterial(Input);
	ASSERT_TRUE(Compiled);
	EXPECT_EQ(Compiled->CompiledShaders.size(), GetDefaultMaterialShaderEntries().size());
	EXPECT_TRUE(Compiled->GetUniformExpressionSet().ActiveParameters.empty());
	EXPECT_NE(Durin::GenerateMaterialProgramSlang(*Compiled).Source.find("nointerpolation float4 customInstanceData"), std::string::npos);
	for (uint32 Width = 0; Width < 4; ++Width)
	{
		MIR::FNode Read{.Instruction = MIR::FCustomDataRead{31 - Width, MIR::ECustomData::InstanceCustomData},
			.ResultType = static_cast<EMaterialProgramValueType>(Width)};
		EXPECT_TRUE(Read.HasValidInstruction());
		std::get<MIR::FCustomDataRead>(Read.Instruction).Index = 32 - Width;
		EXPECT_FALSE(Read.HasValidInstruction());
	}
	auto Changed = Input;
	std::get<MIR::FCustomDataRead>(Changed.IR.Nodes[Color].Instruction).Index = 4;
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
	const auto PreviousCache = FPaths::DerivedDataCacheDir();
	FPaths::SetDerivedDataCacheDir((Testing::GetTestWorkDirectory() / "StageProducts").generic_string());
	FMaterialShaderMap::ClearCache();
	ShaderBuildPrivate::ResetServiceForTests();
	struct FRestoreStageCache {
		std::string Path;
		~FRestoreStageCache() {
			FPaths::SetDerivedDataCacheDir(Path);
			ShaderBuildPrivate::ResetServiceForTests();
			FMaterialShaderMap::ClearCache();
		}
	} Restore{PreviousCache};
	const auto Before = GetShaderBuildStats();
	const auto Cold = Testing::CompileMaterial(Input);
	ASSERT_TRUE(Cold);
	const auto AfterCold = GetShaderBuildStats();
	std::set<FXxHash128> UniqueCode;
	ASSERT_EQ(Cold->CompiledShaders.size(), 6u);
	const auto Layout = AcquireMaterialShaderMapLayout(Input.StaticProperties, Input.Environment, Input.IR.Domain);
	size_t InstanceCount = 0;
	uint64 CodeBytes = 0, CodeCapacity = 0;
	for (const auto& Stage : Cold->CompiledShaders)
	{
		UniqueCode.insert(Stage.CodeHash);
		CodeBytes += Stage.Code.size();
		CodeCapacity += Stage.Code.GetRetainedCapacityBytes();
	}
	EXPECT_EQ(UniqueCode.size(), 6u);
	EXPECT_EQ(AfterCold.Compilations - Before.Compilations, 6u);
	const auto Warm = Testing::CompileMaterial(Input);
	ASSERT_TRUE(Warm);
	EXPECT_EQ(GetShaderBuildStats().Compilations, AfterCold.Compilations);
	Input.IR.GetAttribute(EMaterialProperty::MP_EmissiveColor).Literal.X = 0.271828f;
	const auto Pixel = Testing::CompileMaterial(Input);
	ASSERT_TRUE(Pixel);
	const auto AfterPixel = GetShaderBuildStats();
	EXPECT_NE(Cold->ShaderMapId, Pixel->ShaderMapId);
	EXPECT_GE(AfterPixel.MemoryHits - AfterCold.MemoryHits, 2u);
	EXPECT_LE(AfterPixel.Compilations - AfterCold.Compilations, 4u);
	uint64 TotalBytes = 0, SharedVertexBytes = 0;
	for (size_t Index = 0; Index < Cold->CompiledShaders.size(); ++Index)
	{
		const auto& A = Cold->CompiledShaders[Index]; const auto& B = Pixel->CompiledShaders[Index];
		TotalBytes += A.Code.GetRetainedCapacityBytes() + B.Code.GetRetainedCapacityBytes();
		if (A.Frequency == EShaderFrequency::Vertex)
		{
			EXPECT_EQ(A.CodeHash, B.CodeHash);
			EXPECT_TRUE(A.Code.SharesStorageWith(B.Code));
			SharedVertexBytes += A.Code.GetRetainedCapacityBytes();
		}
	}
	auto MakeRequests = [](const MIR::FCompilerInput& Value) {
		return MakeMaterialShaderStageRequests(MaterialBuildPrivate::TranslateMaterialInput(Value));
	};
	const auto OriginalRequests = MakeRequests(Input);
	auto VertexChange = Input; VertexChange.IR.GetAttribute(EMaterialProperty::MP_WorldPositionOffset).Literal.X = 0.125f;
	const auto VertexRequests = MakeRequests(VertexChange);
	for (size_t Index = 0; Index < OriginalRequests.size(); ++Index)
		if (OriginalRequests[Index].Frequencies.front() == EShaderFrequency::Vertex) EXPECT_NE(OriginalRequests[Index].VirtualPath, VertexRequests[Index].VirtualPath);
		else EXPECT_EQ(OriginalRequests[Index].VirtualPath, VertexRequests[Index].VirtualPath);
	auto InterfaceChange = Input;
	InterfaceChange.IR.Nodes.push_back({.Instruction = MIR::FCustomDataRead{3, MIR::ECustomData::InstanceCustomData},
		.ResultType = EMaterialProgramValueType::Float3});
	auto& Emissive = InterfaceChange.IR.GetAttribute(EMaterialProperty::MP_EmissiveColor);
	Emissive.bExpression = true; Emissive.ExpressionIndex = uint32(InterfaceChange.IR.Nodes.size() - 1);
	const auto InterfaceRequests = MakeRequests(InterfaceChange);
	ASSERT_EQ(InterfaceRequests.size(), 6u);
	for (size_t Index = 0; Index < OriginalRequests.size(); ++Index)
		if (OriginalRequests[Index].Frequencies.front() == EShaderFrequency::Vertex) EXPECT_NE(OriginalRequests[Index].VirtualPath, InterfaceRequests[Index].VirtualPath);
	auto LayoutChange = Input;
	const std::string ParameterId = "layoutchange";
	LayoutChange.Parameters.push_back({ParameterId, EMaterialParameterType::Scalar});
	LayoutChange.IR.Nodes.push_back({.Instruction = MIR::FParameter{MIR::EParameter::Parameter, ParameterId},
		.ResultType = EMaterialProgramValueType::Float});
	auto& ParameterRoot = LayoutChange.IR.GetAttribute(EMaterialProperty::MP_Roughness);
	ParameterRoot.bExpression = true; ParameterRoot.ExpressionIndex = uint32(LayoutChange.IR.Nodes.size() - 1);
	const auto LayoutRequests = MakeRequests(LayoutChange);
	ASSERT_EQ(LayoutRequests.size(), 6u);
	for (size_t Index = 0; Index < OriginalRequests.size(); ++Index)
		if (OriginalRequests[Index].Frequencies.front() == EShaderFrequency::Vertex) EXPECT_NE(OriginalRequests[Index].VirtualPath, LayoutRequests[Index].VirtualPath);
	Input.Environment.bIncludeEditorPasses = false;
	const auto Game = Testing::CompileMaterial(Input);
	ASSERT_TRUE(Game);
	EXPECT_EQ(Game->CompiledShaders.size(), 5u);
	EXPECT_FALSE(std::ranges::contains(Game->RequiredEntries, std::string("FHitProxyFragmentShader"), &FMaterialShaderVariant::ShaderType));
	EXPECT_EQ(GetShaderBuildStats().Compilations, AfterPixel.Compilations);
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
	EXPECT_FALSE(Selected->FindShaderIndex(**Fragment, Spline->VertexFactory(), 0));
	EXPECT_TRUE(Selected->FindShaderIndex(**Fragment, Local->VertexFactory(), 0));
	FMaterialShaderTypes Query;
	Query.AddShaderType(*Fragment);
	FMaterialShaders Stages;
	ASSERT_TRUE(Cold->TryGetShaders(Query, Local->VertexFactory(), Stages));
	const auto* DefaultMap = Stages.GetShader(EShaderFrequency::Fragment)->GetShaderMap();
	ASSERT_TRUE(DefaultMap && DefaultMap->GetCode());
	ASSERT_EQ(DefaultMap->GetCode()->GetNumShaders(), Cold->CompiledShaders.size());
	EXPECT_EQ(DefaultMap->GetContent(nullptr)->GetNumShaders(), 0u);
	for (const auto* Factory : {Local->VertexFactory(), Spline->VertexFactory()})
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
		ASSERT_EQ(Factories.size(), Cold->CompiledShaders[Index].Frequency == EShaderFrequency::Vertex ? 1u : 2u);
		for (const auto* Factory : Factories)
		{
			const auto* Content = DefaultMap->GetContent(Factory);
			ASSERT_TRUE(Content);
			const auto* Shader = Content->GetShader(*Type, Variant.PermutationId);
			ASSERT_TRUE(Shader);
			EXPECT_EQ(Shader->GetResourceIndex(), Index);
		}
	}
	EXPECT_FALSE(Selected->TryGetShaders(Query, Spline->VertexFactory(), Stages));
	EXPECT_FALSE(Stages);
	ASSERT_TRUE(Selected->TryGetShaders(Query, Local->VertexFactory(), Stages));
	const auto* Owner = Stages.GetShader(EShaderFrequency::Fragment)->GetShaderMap();
	EXPECT_EQ(Owner->GetContent(Spline->VertexFactory()), nullptr);
	EXPECT_EQ(Owner->GetContent(nullptr)->GetNumShaders(), 0u);
	EXPECT_EQ(Owner->GetContent(Local->VertexFactory())->GetNumShaders(), 2u);
	EXPECT_EQ(Selected->CompiledShaders[0].SourceEntryPoint, "VertexMain");
	EXPECT_EQ(Selected->CompiledShaders[1].SourceEntryPoint, "FragmentMain");
	EXPECT_TRUE(FindCompiledMaterialStage(*Selected, "FragmentMain").Code.SharesStorageWith(FindCompiledMaterialStage(*Pixel, "FragmentMain").Code));
	EXPECT_TRUE(FindCompiledMaterialStage(*Selected, "VertexMain").Code.SharesStorageWith(FindCompiledMaterialStage(*Pixel, "VertexMain").Code));
	EXPECT_TRUE(ValidateMaterialShaderMap(*Selected));
	for (uint32 Kind = 0; Kind < 5; ++Kind)
	{
		auto BrokenArtifact = std::make_shared<FMaterialShaderMap>(*Selected);
		if (Kind == 0) BrokenArtifact->CompiledShaders.pop_back();
		if (Kind == 1) BrokenArtifact->CompiledShaders.push_back(Cold->CompiledShaders[5]);
		if (Kind == 2) BrokenArtifact->CompilationOutput.Entries[0].Shader.OutputLayout.Version++;
		if (Kind == 3) BrokenArtifact->CompiledShaders[0].Frequency = EShaderFrequency::Fragment;
		if (Kind == 4) BrokenArtifact->CompiledShaders[0].Code = {};
		EXPECT_FALSE(ValidateMaterialShaderMap(*BrokenArtifact));
	}
	RecordProperty("cold_stage_compilations_count", AfterCold.Compilations - Before.Compilations);
	RecordProperty("pixel_edit_stage_compilations_count", AfterPixel.Compilations - AfterCold.Compilations);
	RecordProperty("shared_vertex_products_count", 2);
	RecordProperty("shared_vertex_capacity_bytes", SharedVertexBytes);
	RecordProperty("pair_code_capacity_upper_bound_bytes", TotalBytes - SharedVertexBytes);
	RecordProperty("authority", "structural_debug_observation");
	std::cout << "[StageProducts] cold_compiles=" << AfterCold.Compilations - Before.Compilations
		<< " logical_instances=" << InstanceCount << " variants=" << Cold->CompiledShaders.size()
		<< " unique_code=" << UniqueCode.size() << " code_bytes=" << CodeBytes
		<< " code_capacity_bytes=" << CodeCapacity << " map_cache_charge_bytes=" << Cold->GetRetainedBytes()
		<< " warm_compiles=0 pixel_edit_compiles=" << AfterPixel.Compilations - AfterCold.Compilations
		<< " shared_vertex_products=2 pair_retained_capacity_bytes=" << TotalBytes
		<< " shared_vertex_bytes=" << SharedVertexBytes << " pair_capacity_after_vertex_sharing_bytes=" << TotalBytes - SharedVertexBytes
		<< " game_stages=" << Game->CompiledShaders.size() << " local_forward_stages=" << Selected->CompiledShaders.size() << "\n";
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
	Invalid.OutputFormat = EShaderCodeFormat::Msl20Source;
	EXPECT_FALSE(BuildDefaultMaterialCompilerEnvironment(Second, Invalid));
}

namespace
{
	auto InitializeSurfaceRootSemantics(Durin::MIR::FModule& IR) -> void
	{
		for (const auto& Definition : Durin::FMaterialAttributeDefinitionMap::GetDefinitions())
		{
			const auto Semantics = Durin::GetMaterialSurfaceOutputSemantics(
				Definition.Property);
			auto& Input = IR.GetAttribute(Definition.Property);
			Input.Type = Semantics.Type;
			Input.LegalStages = Semantics.Stages;
		}
	}

	auto ResolveNodeSemantics(Durin::MIR::FModule& IR, Durin::MIR::FNode& Node) -> void
	{
		std::vector<Durin::FMaterialValueSemantics> Inputs;
		for (size_t Slot = 0; Slot < Node.Inputs.size(); ++Slot)
		{
			auto Value = IR.Nodes.at(Node.Inputs[Slot]).GetSemantics();
			if (Node.ScalarBroadcastMask & (1u << Slot)) Value.Type = Durin::EMaterialProgramValueType::Float;
			Inputs.push_back(Value);
		}
		const auto Result = Durin::ResolveMaterialProgramNodeSemantics(
			Node.GetInstruction(), Node.ResultType, Inputs);
		if (!Result) return;
		Node.LegalStages = Result->Stages;
	}
}

TEST(FMaterialShaderStageTests, VertexClosureOrderIgnoresPixelReachabilityAndNodeRenumbering)
{
	using namespace Durin;
	MIR::FCompilerInput Input{{.IR = MakeDefaultMaterialCompilerIR()}};
	ASSERT_TRUE(BuildDefaultMaterialCompilerEnvironment(Input.Environment));
	auto Add = [&](MIR::FNode Node) {
		ResolveNodeSemantics(Input.IR, Node);
		Input.IR.Nodes.push_back(std::move(Node));
		return uint32(Input.IR.Nodes.size() - 1);
	};
	const auto Data = Add({.Instruction = MIR::FCustomDataRead{0, MIR::ECustomData::PrimitiveCustomData},
		.ResultType = EMaterialProgramValueType::Float3});
	const auto Value = Add({.Instruction = MIR::FConstant{FMaterialProgramLiteral{.1f, .2f, .3f}},
		.ResultType = EMaterialProgramValueType::Float3});
	const auto Sum = Add({.Instruction = MIR::FOperator{MIR::EOperator::Add},
		.ResultType = EMaterialProgramValueType::Float3, .Inputs = {Data, Value}});
	Input.IR.GetAttribute(EMaterialProperty::MP_WorldPositionOffset).bExpression = true; Input.IR.GetAttribute(EMaterialProperty::MP_WorldPositionOffset).ExpressionIndex = Sum;
	auto& Pixel = Input.IR.GetAttribute(EMaterialProperty::MP_EmissiveColor);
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
	auto& Offset = Input.IR.GetAttribute(EMaterialProperty::MP_WorldPositionOffset);
	Offset.bExpression = false;
	Offset.Literal = {.1f, .2f, .3f};
	auto Add = [&](MIR::FNode Node) {
		ResolveNodeSemantics(Input.IR, Node);
		Input.IR.Nodes.push_back(std::move(Node));
		return uint32(Input.IR.Nodes.size() - 1);
	};
	const auto Time = Add({.Instruction = MIR::EExternal::Time});
	const auto Interpolator = Add({.Instruction = MIR::FVertexInterpolator{}, .Inputs = {Time}});
	auto& Roughness = Input.IR.GetAttribute(EMaterialProperty::MP_Roughness);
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
	const auto Before = GetShaderBuildStats().Compilations;
	const auto Warm = Testing::CompileMaterial(Input);
	ASSERT_TRUE(Warm);
	EXPECT_EQ(Warm, First);
	EXPECT_EQ(GetShaderBuildStats().Compilations, Before);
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
	const auto RetainedBytes = First->GetRetainedBytes();
	{
		const auto Before = GetMaterialCompilationStatistics();
		const auto Cook = FMaterialProxyTestAccess::SubmitForCook(*Input, Identity);
		EXPECT_EQ(Cook->GetGameThreadShaderMap(), First);
		EXPECT_FALSE(Cook->HasPendingPreparation());
		EXPECT_EQ(Cook->GetGameThreadCompilingShaderMapId(), 0u);
		const auto After = GetMaterialCompilationStatistics();
		EXPECT_EQ(After.RetainedHits, Before.RetainedHits + 1);
		EXPECT_EQ(After.AcceptedRequests, Before.AcceptedRequests);
		EXPECT_EQ(After.PendingPublicationCount, Before.PendingPublicationCount);
	}
	{
		auto LowInput = *Input;
		LowInput.Environment.Quality = EMaterialQualityLevel::Low;
		// A synthetic content ID may match across qualities. Installation must still validate the resource.
		auto Low = FMaterialProxyTestAccess::SubmitForCook(LowInput, Identity);
		EXPECT_FALSE(Low->HasPendingPreparation());
		EXPECT_EQ(Low->GetCompileStatus().State, EMaterialCompileState::Failed);
		EXPECT_FALSE(Low->GetGameThreadShaderMap());
		EXPECT_FALSE(Low->GetCompileDiagnostics().empty());
	}
	auto Invalid = std::make_shared<FMaterialShaderMap>(*First);
	Invalid->ShaderMapId = {};
	EXPECT_EQ(FMaterialShaderMap::Register(Invalid), nullptr);
	EXPECT_EQ(FMaterialShaderMap::FindId({}), nullptr);

	const std::weak_ptr<const FMaterialShaderMap> Cached = First;
	First = {};
	const auto Resident = Cached.lock();
	ASSERT_TRUE(Resident);
	EXPECT_EQ(FMaterialShaderMap::FindId(Identity), Resident);
	EXPECT_EQ(FMaterialShaderMap::GetCacheStats().second, RetainedBytes);
	const auto Warm = Testing::CompileMaterial(*Input);
	ASSERT_TRUE(Warm);
	EXPECT_EQ(Warm, Resident);
	EXPECT_EQ(Warm->GetCompilationOutput().Quality, Input->Environment.Quality);
}

TEST(FMaterialProgramOwnershipTests, RetainedMapWithMissingCollectionReturnsRequestDiagnostic)
{
	using namespace Durin;
	FMaterialShaderMap::ClearCache();
	struct FRestore { ~FRestore() { FMaterialShaderMap::ClearCache(); } } Restore;
	MIR::FCompilerInput Input{{.IR = MakeDefaultMaterialCompilerIR()}};
	ASSERT_TRUE(BuildDefaultMaterialCompilerEnvironment(Input.Environment));
	const auto Original = Testing::CompileMaterial(Input);
	ASSERT_TRUE(Original);
	auto Map = std::make_shared<FMaterialShaderMap>(*Original);
	const auto Missing = FGuid::NewGuid();
	Map->CompilationOutput.UniformExpressionSet.CollectionLayouts.push_back({.CollectionId = Missing});
	ASSERT_EQ(FMaterialShaderMap::Register(Map, true), Map);
	const auto Rejected = FMaterialProxyTestAccess::SubmitForCook(Input, Original->ShaderMapId);
	Rejected->FinishCompilation();
	EXPECT_EQ(Rejected->GetCompileStatus().State, EMaterialCompileState::Failed);
	EXPECT_FALSE(Rejected->GetGameThreadShaderMap());
	const auto Diagnostics = Rejected->GetCompileDiagnostics();
	ASSERT_FALSE(Diagnostics.empty());
	EXPECT_NE(Diagnostics.back().Message.find(Missing.ToString()), std::string::npos);
	EXPECT_NE(Diagnostics.back().Message.find("missing from compile request"), std::string::npos);
}

TEST(FMaterialProgramOwnershipTests, SharedFailureUsesEachRequestingGraphsDiagnosticOrigin)
{
	using namespace Durin;
	MIR::FCompilerInput Producer;
	Producer.Sources.push_back({.NodeId = FGuid::NewGuid()});
	auto& Origin = Producer.Sources.emplace_back();
	Origin.NodeId = FGuid::NewGuid();
	Origin.PortId = FGuid::NewGuid();
	Origin.FunctionAssetPath = "Producer";
	Origin.CallPath = {FGuid::NewGuid()};
	const FMaterialProgramDiagnostic Shared{.LocationKind = EMaterialProgramDiagnosticLocationKind::Input,
		.NodeId = Origin.NodeId, .Message = "Shared failure", .PortId = Origin.PortId,
		.FunctionAssetPath = Origin.FunctionAssetPath, .CallPath = Origin.CallPath, .InputIndex = 1};
	auto Consumer = Producer;
	auto& Local = Consumer.Sources.back();
	Local.NodeId = FGuid::NewGuid();
	Local.PortId = FGuid::NewGuid();
	Local.FunctionAssetPath = "Subscriber";
	Local.CallPath = {FGuid::NewGuid(), FGuid::NewGuid()};
	for (const auto* Input : {&Consumer, &Producer})
	{
		auto Diagnostic = Shared;
		MaterialBuildPrivate::RemapMaterialDiagnostic(Diagnostic, Producer, *Input);
		EXPECT_TRUE(MaterialBuildPrivate::MatchesDiagnosticOrigin(Input->Sources.back(), Diagnostic));
		EXPECT_EQ(Diagnostic.PortId, Input->Sources.back().PortId);
		EXPECT_EQ(Diagnostic.InputIndex, 1u);
		EXPECT_EQ(Diagnostic.Message, "Shared failure");
	}
}

TEST(FMaterialProgramOwnershipTests, SharedProgramSubscriptionsCancelIndependentlyAndAssembleInCanonicalOrder)
{
	using namespace Durin;
	using namespace MaterialBuildPrivate;
	auto& Manager = FShaderCompilingManager::Get();
	for (int Canceled = -1; Canceled < 3; ++Canceled) {
		SCOPED_TRACE(Canceled);
		struct FGate final : DerivedData::ICacheBackend
		{
			mutable FThreadEvent FirstEntered, SecondEntered, FirstRelease, OthersRelease;
			mutable std::atomic_uint32_t Stores = 0;
			auto Get(const DerivedData::FCacheGetBackendRequest&) const -> DerivedData::FCacheGetResult override { return std::optional<DerivedData::FCacheRecord>{}; }
			auto Put(const DerivedData::FCachePutBackendRequest& Request) const -> DerivedData::FCachePutResult override
			{
				if (Stores.fetch_add(1) == 0) { FirstEntered.Trigger(); FirstRelease.WaitFor(15); }
				else { SecondEntered.Trigger(); }
				return DerivedData::GetCacheBackend().Put(Request);
			}
		};
		auto Cache = std::make_shared<FGate>();
		FMaterialShaderMap::ClearCache(); ShaderBuildPrivate::ResetServiceForTests({.Cache = Cache});
		struct FRestore { std::shared_ptr<FGate> Cache; ~FRestore() { Cache->FirstRelease.Trigger(); Cache->OthersRelease.Trigger(); FShaderCompilingManager::Get().FinishAllCompilation(); ShaderBuildPrivate::ResetServiceForTests(); FMaterialShaderMap::ClearCache(); } } Restore{Cache};
		auto Input = std::make_shared<MIR::FCompilerInput>(); Input->IR = MakeDefaultMaterialCompilerIR();
		Input->IR.Nodes = {
			{.Instruction = MIR::FConstant{FMaterialProgramLiteral{.25f}}, .ResultType = EMaterialProgramValueType::Float},
			{.Instruction = MIR::FConstant{FMaterialProgramLiteral{.5f}}, .ResultType = EMaterialProgramValueType::Float},
			{.Instruction = MIR::FOperator{MIR::EOperator::Add}, .ResultType = EMaterialProgramValueType::Float, .Inputs = {0, 1}},
			{.Instruction = MIR::EComposite::Splat3, .ResultType = EMaterialProgramValueType::Float3, .Inputs = {2}}};
		Input->IR.GetAttribute(EMaterialProperty::MP_BaseColor).bExpression = true;
		Input->IR.GetAttribute(EMaterialProperty::MP_BaseColor).ExpressionIndex = 3;
		ASSERT_TRUE(BuildDefaultMaterialCompilerEnvironment(Input->Environment));
		for (uint32 Node = 0; Node < Input->IR.Nodes.size(); ++Node)
			Input->Sources.push_back({.ExpressionIndex = Node, .NodeId = FGuid::NewGuid(), .FunctionAssetPath = "ProducerAsset"});
		std::ranges::reverse(Input->Sources);
		auto Other = std::make_shared<MIR::FCompilerInput>(*Input);
		for (auto& Source : Other->Sources) {
			Source.NodeId = FGuid::NewGuid();
			Source.PortId = FGuid::NewGuid();
			Source.FunctionAssetPath = "SubscriberAsset";
			Source.CallPath = {FGuid::NewGuid()};
		}
		const auto Id = PrepareMaterialProgram(*Input).Identity;
		ASSERT_EQ(Id, PrepareMaterialProgram(*Other).Identity);
		const auto Translations = GetTranslationStats().Producers;
		auto First = FMaterialProxyTestAccess::SubmitForCook(*Input, Id);
		ASSERT_TRUE(Cache->FirstEntered.WaitFor(10)); ASSERT_TRUE(Cache->SecondEntered.WaitFor(10));
		auto Second = FMaterialProxyTestAccess::SubmitForCook(*Other, Id);
		const auto CompilingId = First->GetGameThreadCompilingShaderMapId();
		ASSERT_NE(CompilingId, 0u);
		ASSERT_EQ(CompilingId, Second->GetGameThreadCompilingShaderMapId());
		EXPECT_EQ(GetTranslationStats().Producers, Translations + 1);
		if (Canceled == 2 || Canceled == 0) First->CancelCompilation();
		if (Canceled == 2 || Canceled == 1) Second->CancelCompilation();
		Cache->OthersRelease.Trigger();
		const auto DrainDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
		if (Canceled != 2) {
			while (Cache->Stores.load() < GetDefaultMaterialShaderEntries().size() && std::chrono::steady_clock::now() < DrainDeadline) std::this_thread::yield();
			EXPECT_EQ(Cache->Stores.load(), GetDefaultMaterialShaderEntries().size());
		}
		Cache->FirstRelease.Trigger();
		Manager.FinishCompilation(CompilingId);
		const std::array Resources{First, Second};
		for (size_t Index = 0; Index < Resources.size(); ++Index) {
			const auto& Resource = Resources[Index];
			Resource->FinishCompilation();
			if (Canceled == 2 || static_cast<int>(Index) == Canceled) {
				EXPECT_EQ(Resource->GetCompileStatus().State, EMaterialCompileState::Canceled);
				EXPECT_FALSE(Resource->GetGameThreadShaderMap());
				continue;
			}
			const auto& Map = Resource->GetGameThreadShaderMap();
			ASSERT_TRUE(Map);
			const auto& Consumer = Index == 0 ? *Input : *Other;
			const auto Expected = PrepareMaterialProgram(Consumer);
			ASSERT_TRUE(Expected);
			const auto& Indices = Map->SourceMap;
			ASSERT_TRUE(Indices);
			const auto Sources = RebindMaterialSources(Consumer.Sources, *Indices);
			ASSERT_FALSE(Sources.empty());
			ASSERT_EQ(Sources.size(), Expected.Sources.size());
			for (size_t Row = 0; Row < Sources.size(); ++Row) {
				const auto& Location = Sources[Row];
				const auto& Origin = Expected.Sources[Row];
				EXPECT_EQ(Location.SourceOrdinal, Origin.SourceOrdinal);
				EXPECT_EQ(Location.ExpressionIndex, Origin.ExpressionIndex);
				EXPECT_EQ(Location.NodeId, Origin.NodeId);
				EXPECT_EQ(Location.PortId, Origin.PortId);
				EXPECT_EQ(Location.FunctionAssetPath, Origin.FunctionAssetPath);
				EXPECT_EQ(Location.CallPath, Origin.CallPath);
			}
			const auto& Shaders = Map->CompiledShaders;
			ASSERT_EQ(Shaders.size(), GetDefaultMaterialShaderEntries().size());
			const std::array<std::string_view, 6> CanonicalNames{"GeometryFragmentMain", "HitProxyFragmentMain", "SplineVertexMain", "VertexMain", "FragmentMain", "ShadowFragmentMain"};
			for (size_t Stage = 0; Stage < Shaders.size(); ++Stage) EXPECT_EQ(Shaders[Stage].SourceEntryPoint, CanonicalNames[Stage]);
		}
		if (Canceled == -1) EXPECT_EQ(First->GetGameThreadShaderMap(), Second->GetGameThreadShaderMap());
		if (Canceled != 2) EXPECT_EQ(GetShaderBuildStats().Compilations, GetDefaultMaterialShaderEntries().size());
		EXPECT_EQ(FShaderCompilingManager::Get().GetPeakJobStats().first, 2u);
		EXPECT_LE(FShaderCompilingManager::Get().GetPeakJobStats().second, 2 * 256ull * 1024 * 1024);
	}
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
	const auto Resource = FMaterialProxyTestAccess::SubmitForCook(*Input, PrepareMaterialProgram(*Input).Identity);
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
	const auto Id = PrepareMaterialProgram(*Input).Identity;
	auto First = FMaterialProxyTestAccess::SubmitForCook(*Input, Id);
	Manager.FinishCompilation(First->GetGameThreadCompilingShaderMapId());
	const auto Before = GetShaderBuildStats();
	auto Second = FMaterialProxyTestAccess::SubmitForCook(*Input, Id);
	EXPECT_NE(First->GetGameThreadCompilingShaderMapId(), Second->GetGameThreadCompilingShaderMapId());
	Second->FinishCompilation();
	ASSERT_TRUE(Second->GetGameThreadShaderMap());
	EXPECT_TRUE(First->HasPendingPreparation());
	First->FinishCompilation();
	EXPECT_EQ(Second->GetGameThreadShaderMap(), First->GetGameThreadShaderMap());
	EXPECT_EQ(GetShaderBuildStats().Compilations, Before.Compilations);
}

TEST(FMaterialTranslationTests, TranslationPreservesIdentityAndSelectedEntryHashes)
{
	using namespace Durin;
	auto Input = MakeSyntheticMaterialCompilerInput();
	for (const auto BaseId : {FGuid{}, FGuid::NewGuid()})
	{
		Input.Environment.BaseMaterialId = BaseId;
		const auto Normalized = PrepareMaterialProgram(Input);
		ASSERT_TRUE(Normalized);
		const auto Translation = MaterialBuildPrivate::TranslateMaterialInput(Input);
		ASSERT_TRUE(Translation);
		EXPECT_EQ(Translation.Identity, Normalized.Identity);
		ASSERT_FALSE(Translation.Selection->GetVariants().empty());
		ASSERT_EQ(Translation.CompiledShaders.size(), Translation.Selection->GetVariants().size());
		for (const auto& Stage : Translation.CompiledShaders) EXPECT_FALSE(Stage.DependencyHash.IsZero());
	}
}

TEST(FMaterialTranslationTests, InvalidSourceCannotBypassValidationOnAuthoredCacheHit)
{
	using namespace Durin;
	using namespace MaterialBuildPrivate;
	auto Input = MakeSyntheticMaterialCompilerInput();
	Input.Environment.BaseMaterialId = FGuid::NewGuid();
	const auto First = Testing::CompileMaterial(Input);
	ASSERT_TRUE(First);
	ASSERT_EQ(Testing::CompileMaterial(Input), First);
	Input.Sources.push_back({.ExpressionIndex = static_cast<uint32>(Input.IR.Nodes.size()), .NodeId = FGuid::NewGuid()});
	std::vector<FMaterialProgramDiagnostic> Diagnostics;
	EXPECT_FALSE(Testing::CompileMaterial(Input, &Diagnostics));
	EXPECT_FALSE(Diagnostics.empty());
}

TEST(FMaterialTranslationTests, FailedNormalizationNeverConstructsShaderWork)
{
	using namespace Durin;
	auto Input = MakeSyntheticMaterialCompilerInput();
	Input.IR.Version = 0;
	const auto Normalized = PrepareMaterialProgram(Input);
	ASSERT_FALSE(Normalized);
	const auto Translation = MaterialBuildPrivate::TranslateMaterialInput(Input);
	EXPECT_FALSE(Translation);
	EXPECT_EQ(Translation.Diagnostics, Normalized.Diagnostics);
	EXPECT_TRUE(MakeMaterialShaderStageRequests(Translation).empty());
}

TEST(FMaterialTranslationTests, SplitCompilationPreservesArtifactsAndRejectsMismatchedStages)
{
	using namespace Durin;
	auto Input = MakeSyntheticMaterialCompilerInput();
	ASSERT_TRUE(BuildDefaultMaterialCompilerEnvironment(Input.Environment));
	const auto Normalized = PrepareMaterialProgram(Input);
	ASSERT_TRUE(Normalized);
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
	auto WithoutDiagnostics = Translation;
	WithoutDiagnostics.SourceMap.reset();
	const auto StageRequests = MakeMaterialShaderStageRequests(WithoutDiagnostics);
	ASSERT_EQ(StageRequests.size(), Requests.size());
	for (size_t Index = 0; Index < Requests.size(); ++Index)
		EXPECT_EQ(StageRequests[Index].Source, Requests[Index].Source);
	auto Jobs = PrepareMaterialShaderJobs(Translation, nullptr);
	ASSERT_TRUE(Jobs);
	ASSERT_EQ(Jobs->size(), StageRequests.size());
	for (auto& Job : *Jobs)
	{
		auto Stage = FShaderCompilingManager::Get().CompileGeneratedSync(Job.Request);
		ASSERT_TRUE(Stage) << FormatShaderCompilerErrors(Stage.Errors);
		ASSERT_EQ(Stage.CompiledShaders.size(), 1u);
		static_cast<FShaderCode&>(*Job.MaterialStage) = std::move(Stage.CompiledShaders.front());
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
	const auto CompilationsBeforeInspection = GetShaderBuildStats().Compilations;
	const auto SplitSource = GenerateMaterialProgramSlang(Split);
	EXPECT_EQ(Split.GetRetainedBytes(), RetainedBytes);
	const auto SynchronousSource = GenerateMaterialProgramSlang(*Synchronous);
	ASSERT_TRUE(SplitSource);
	ASSERT_TRUE(SynchronousSource);
	EXPECT_EQ(GetShaderBuildStats().Compilations, CompilationsBeforeInspection);
	EXPECT_NE(SplitSource.Source, Request.Source);
	EXPECT_EQ(SplitSource.Source, SynchronousSource.Source);
	EXPECT_EQ(SplitDiagnostics, Diagnostics);
	ASSERT_EQ(Split.CompiledShaders.size(), Synchronous->CompiledShaders.size());
	for (size_t Index = 0; Index < Split.CompiledShaders.size(); ++Index)
	{
		EXPECT_EQ(Split.CompiledShaders[Index].CodeHash, Synchronous->CompiledShaders[Index].CodeHash);
		EXPECT_EQ(Split.CompiledShaders[Index].SourceEntryPoint,
			Synchronous->CompiledShaders[Index].SourceEntryPoint);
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
	const auto Before = GetShaderBuildStats();
	const auto Warm = Testing::CompileMaterial(Input, &Diagnostics);
	ASSERT_TRUE(Warm);
	EXPECT_EQ(Warm, Warned);
	EXPECT_TRUE(Diagnostics.empty());
	EXPECT_FLOAT_EQ(Warm->CompileTime, Warned->CompileTime);
	EXPECT_EQ(GetShaderBuildStats().Compilations, Before.Compilations);
	const FMaterialShaderMap Copy(*Warned);
	EXPECT_FLOAT_EQ(Copy.CompileTime, Warned->CompileTime);
	FMaterialShaderMap::ClearCache();
	for (uint32 Variant = 0; Variant < 3; ++Variant)
	{
		SCOPED_TRACE(Variant);
		auto Wrong = Translation;
		if (Variant == 0) Wrong.CompiledShaders.pop_back();
		else if (Variant == 1) Wrong.CompiledShaders.front().SourceEntryPoint = "WrongEntry";
		else Wrong.CompiledShaders.front().Target = Request.Target == VulkanShaderTarget
			? MetalShaderTarget : VulkanShaderTarget;
		FMaterialShaderMap Rejected;
		EXPECT_EQ(Rejected.ProcessCompilationResults(std::move(Wrong), {.Status = EShaderBuildStatus::Ok}, Diagnostics), EMaterialProgramStatus::Error);
		EXPECT_TRUE(Rejected.CompiledShaders.empty());
		EXPECT_FALSE(Diagnostics.empty());
	}
	auto InvalidBinding = Translation;
	const auto Stage = std::ranges::find_if(InvalidBinding.CompiledShaders, [](const FShaderCode& Code) {
		return !Code.Reflection.ResourceBindings.empty();
	});
	ASSERT_NE(Stage, InvalidBinding.CompiledShaders.end());
	Stage->Reflection.ResourceBindings.front().StageFlags = EShaderStageFlags::None;
	const auto Slot = std::distance(InvalidBinding.CompiledShaders.begin(), Stage);
	FMaterialShaderMap Failed;
	ASSERT_EQ(Failed.ProcessCompilationResults(std::move(InvalidBinding), {.Status = EShaderBuildStatus::Ok}, Diagnostics), EMaterialProgramStatus::Error);
	EXPECT_TRUE(Failed.CompiledShaders.empty());
	ASSERT_FALSE(Diagnostics.empty());
	EXPECT_EQ(Diagnostics.back().Message, std::format("{}: Material parameter stage is incompatible",
		Translation.Entries[Slot].Shader.ShaderType));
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
	const auto Interpolated = ResolveMaterialProgramNodeSemantics(MIR::FInstruction{MIR::FVertexInterpolator{}},
		Type::Float3, std::array{VertexNormal});
	ASSERT_TRUE(Interpolated);
	EXPECT_EQ(Interpolated->Stages, Stage::Pixel);
	EXPECT_FALSE(ResolveMaterialProgramNodeSemantics(MIR::FInstruction{MIR::FVertexInterpolator{}},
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
	auto Add = [&](MIR::FNode Node) {
		ResolveNodeSemantics(Input.IR, Node);
		Input.IR.Nodes.push_back(std::move(Node));
		return static_cast<uint32>(Input.IR.Nodes.size() - 1);
	};
	const auto Scale = Add({.Instruction = MIR::FParameter{MIR::EParameter::Parameter, ScaleId}, .ResultType = Type::Float});
	const auto Scale3 = Add({.Instruction = MIR::EComposite::Splat3, .ResultType = Type::Float3, .Inputs = {Scale}});
	const auto Normal = Add({.Instruction = MIR::EExternal::VertexNormal, .ResultType = Type::Float3});
	const auto Offset = Add({.Instruction = MIR::FOperator{MIR::EOperator::Multiply}, .ResultType = Type::Float3,
		.ScalarBroadcastMask = 2, .Inputs = {Normal, Scale3}});
	const auto Time = Add({.Instruction = MIR::EExternal::Time, .ResultType = Type::Float});
	const auto Interpolator = Add({.Instruction = MIR::FVertexInterpolator{}, .ResultType = Type::Float, .Inputs = {Time}});
	const auto Color = Add({.Instruction = MIR::EComposite::Splat3, .ResultType = Type::Float3, .Inputs = {Interpolator}});
	Input.IR.GetAttribute(EMaterialProperty::MP_WorldPositionOffset).bExpression = true;
	Input.IR.GetAttribute(EMaterialProperty::MP_WorldPositionOffset).ExpressionIndex = Offset;
	auto& Emissive = Input.IR.GetAttribute(static_cast<EMaterialProperty>(static_cast<size_t>(EMaterialProperty::MP_EmissiveColor)));
	Emissive.bExpression = true; Emissive.ExpressionIndex = Color;
	const auto Compiled = Testing::CompileMaterial(Input);
	ASSERT_TRUE(Compiled);
	ASSERT_EQ(Compiled->CompiledShaders.size(), GetDefaultMaterialShaderEntries().size());
	ASSERT_EQ(Compiled->GetUniformExpressionSet().ActiveParameters.size(), 1u);
	EXPECT_EQ(Compiled->GetUniformExpressionSet().ActiveParameters.front().Id, ScaleId);
	for (size_t Index = 0; Index < Compiled->CompiledShaders.size(); ++Index)
	{
		const auto& Shader = Compiled->CompiledShaders[Index];
		EXPECT_EQ(Shader.SourceEntryPoint, Compiled->GetCompilationOutput().Entries[Index].Shader.EntryPoint);
		EXPECT_EQ(Shader.Frequency, Compiled->GetCompilationOutput().Entries[Index].Shader.Frequency);
		const auto& Bindings = Shader.Reflection.ResourceBindings;
		EXPECT_EQ(std::ranges::contains(Bindings, "Material", &FShaderResourceBinding::Name), Shader.Frequency == EShaderFrequency::Vertex);
		if (Shader.Frequency == EShaderFrequency::Vertex) EXPECT_TRUE(std::ranges::contains(Bindings, "MaterialView", &FShaderResourceBinding::Name));
	}
	auto InvalidStages = Compiled->CompiledShaders;
	InvalidStages.front().Frequency = InvalidStages.front().Frequency == EShaderFrequency::Vertex ? EShaderFrequency::Fragment : EShaderFrequency::Vertex;
	EXPECT_FALSE(ValidateMaterialCompiledStages(InvalidStages, Compiled->GetUniformExpressionSet().Layout));
	auto PixelOffset = Input;
	PixelOffset.IR.GetAttribute(EMaterialProperty::MP_WorldPositionOffset).ExpressionIndex = Color;
	EXPECT_FALSE(PrepareMaterialProgram(PixelOffset));
	auto NoOffset = Input;
	NoOffset.IR.GetAttribute(EMaterialProperty::MP_WorldPositionOffset).bExpression = false;
	const auto Normalized = PrepareMaterialProgram(NoOffset);
	ASSERT_TRUE(Normalized);
	EXPECT_TRUE(Normalized.ActiveParameters.empty());
	EXPECT_NE(Normalized.Identity, Compiled->ShaderMapId);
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
		EXPECT_EQ(Shader.Target, MetalLibraryShaderTarget);
		EXPECT_EQ(Shader.CodeFormat, EShaderCodeFormat::MetalLibrary);
		EXPECT_NE(ShaderFormat::DecodeMetalMetadata(Shader.Frequency, Shader.PlatformData.GetBytes())->Identity, FXxHash128{});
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
	auto Add = [&](MIR::FNode Node) {
		ResolveNodeSemantics(Input.IR, Node);
		Input.IR.Nodes.push_back(std::move(Node));
		return static_cast<uint32>(Input.IR.Nodes.size() - 1);
	};
	uint32 Sum = 0;
	for (uint32 Index = 0; Index <= MaterialProgramMaxVertexInterpolators; ++Index)
	{
		const auto Value = Add({.Instruction = MIR::FConstant{FMaterialProgramLiteral{static_cast<float>(Index)}}, .ResultType = Type::Float});
		const auto Interpolated = Add({.Instruction = MIR::FVertexInterpolator{}, .ResultType = Type::Float, .Inputs = {Value}});
		Sum = Index ? Add({.Instruction = MIR::FOperator{MIR::EOperator::Add}, .ResultType = Type::Float, .Inputs = {Sum, Interpolated}}) : Interpolated;
		if (Index + 1 == MaterialProgramMaxVertexInterpolators)
		{
			auto& Root = Input.IR.GetAttribute(static_cast<EMaterialProperty>(static_cast<size_t>(EMaterialProperty::MP_Roughness)));
			Root.bExpression = true; Root.ExpressionIndex = Sum;
			const auto Normalized = PrepareMaterialProgram(Input);
			ASSERT_TRUE(Normalized);
			EXPECT_TRUE(GenerateMaterialProgramSlang(Normalized.IR, Normalized.Layout));
		}
	}
	Input.IR.GetAttribute(static_cast<EMaterialProperty>(static_cast<size_t>(EMaterialProperty::MP_Roughness))).ExpressionIndex = Sum;
	const auto Normalized = PrepareMaterialProgram(Input);
	ASSERT_TRUE(Normalized);
	const auto Rejected = GenerateMaterialProgramSlang(Normalized.IR, Normalized.Layout);
	EXPECT_FALSE(Rejected);
	EXPECT_TRUE(Rejected.Source.empty());
}

TEST(FMaterialVertexEvaluationTests, LiteralOffsetsParticipateInCanonicalIdentity)
{
	using namespace Durin;
	MIR::FCompilerInput Input;
	Input.IR = MakeDefaultMaterialCompilerIR();
	ASSERT_TRUE(BuildDefaultMaterialCompilerEnvironment(Input.Environment));
	const auto Zero = PrepareMaterialProgram(Input);
	ASSERT_TRUE(Zero);
	Input.IR.GetAttribute(EMaterialProperty::MP_WorldPositionOffset).Literal = {1.f, 2.f, 3.f};
	const auto Offset = PrepareMaterialProgram(Input);
	ASSERT_TRUE(Offset);
	EXPECT_NE(Zero.Identity, Offset.Identity);
	EXPECT_NE(Zero.CanonicalBytes, Offset.CanonicalBytes);
}

TEST(FMaterialCompilerTests, NormalizedGraphIsIndependentOfBindingLimitsAndIdentity)
{
	using namespace Durin;
	auto Input = MakeSyntheticMaterialCompilerInput();
	const auto Prepared = PrepareMaterialProgram(Input);
	ASSERT_TRUE(Prepared) << FormatMaterialProgramDiagnostics(Prepared.Diagnostics);
	Input.Environment.ResourceLimits.UniformBuffers = 0;
	EXPECT_FALSE(PrepareMaterialProgram(Input));
	Input.Environment.CompilerIdentity.clear();
	const auto Graph = MIR::Normalize(Input);
	ASSERT_TRUE(Graph) << FormatMaterialProgramDiagnostics(Graph.Diagnostics);
	EXPECT_EQ(Graph.IR, Prepared.IR);
	ASSERT_FALSE(Graph.Sources.empty());
	ASSERT_EQ(Graph.Sources.size(), Prepared.Sources.size());
	for (size_t Index = 0; Index < Graph.Sources.size(); ++Index)
	{
		EXPECT_EQ(Graph.Sources[Index].SourceOrdinal, Prepared.Sources[Index].SourceOrdinal);
		EXPECT_EQ(Graph.Sources[Index].ExpressionIndex, Prepared.Sources[Index].ExpressionIndex);
	}
	FByteBuffer Encoded;
	ASSERT_TRUE(MIR::EncodeCanonical(Graph.IR, Encoded));
	EXPECT_EQ(Encoded, Prepared.CanonicalBytes);
	EXPECT_FALSE(PrepareMaterialProgram(Input));
}

TEST(FMaterialDiagnosticTests, SynchronousResultsRequireExplicitCompletedSuccess)
{
	using namespace Durin;
	static_assert(!std::is_convertible_v<MIR::FBuildResult, bool>);
	static_assert(!std::is_convertible_v<FMaterialProgramValidationResult, bool>);
	static_assert(!std::is_convertible_v<MIR::FNormalizationResult, bool>);
	static_assert(!std::is_convertible_v<FMaterialProgramPreparationResult, bool>);
	static_assert(!std::is_convertible_v<FMaterialSourceGenerationResult, bool>);
	EXPECT_FALSE(MIR::FBuildResult{});
	EXPECT_FALSE(FMaterialProgramValidationResult{});
	EXPECT_FALSE(MIR::FNormalizationResult{});
	EXPECT_FALSE(FMaterialProgramPreparationResult{});
	EXPECT_FALSE(FMaterialSourceGenerationResult{});

	// An empty detached graph is valid, unlike a result with no completed stage.
	const auto Built = MIR::BuildGraph({}, {});
	ASSERT_TRUE(Built);
	EXPECT_TRUE(Built.IR.Nodes.empty());
	EXPECT_TRUE(Built.Roots.empty());
	MIR::FModule Invalid;
	Invalid.Version = MaterialProgramFormatVersion - 1;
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
	InitializeSurfaceRootSemantics(Input.IR);
	Input.Environment = MakeSyntheticMaterialCompilerInput().Environment;
	Input.IR.Nodes.push_back({.Instruction = MIR::FConstant{FMaterialProgramLiteral{0, 0, 1, 0}},
		.ResultType = EMaterialProgramValueType::Float3});
	Input.IR.Nodes.push_back({.Instruction = MIR::FTransform{MIR::ETransform::TransformNormal, FMaterialTransformPayload{EMaterialCoordinateSpace::World,
			EMaterialCoordinateSpace::Tangent}},
		.ResultType = EMaterialProgramValueType::Float3,
		.LegalStages = EMaterialEvaluationStage::Pixel,
		.Inputs = {0}});
	Input.IR.GetAttribute(static_cast<EMaterialProperty>(static_cast<size_t>(EMaterialProperty::MP_Normal))).bExpression = true;
	Input.IR.GetAttribute(static_cast<EMaterialProperty>(static_cast<size_t>(EMaterialProperty::MP_Normal))).ExpressionIndex = 1;
	const auto Baseline = PrepareMaterialProgram(Input);
	ASSERT_TRUE(Baseline);
	auto Repeated = PrepareMaterialProgram(Input);
	ASSERT_TRUE(Repeated);
	EXPECT_EQ(Repeated.Identity, Baseline.Identity);
	EXPECT_EQ(Repeated.CanonicalBytes, Baseline.CanonicalBytes);

	auto Invalid = Input;
	std::get<MIR::FTransform>(Invalid.IR.Nodes[1].Instruction).Spaces = FMaterialTransformPayload{
		EMaterialCoordinateSpace::Screen, EMaterialCoordinateSpace::Tangent};
	EXPECT_FALSE(PrepareMaterialProgram(Invalid));
	Invalid = Input;
	std::get<MIR::FTransform>(Invalid.IR.Nodes[1].Instruction).Spaces = FMaterialTransformPayload{
		EMaterialCoordinateSpace::World, EMaterialCoordinateSpace::World};
	EXPECT_FALSE(PrepareMaterialProgram(Invalid));
}

TEST(FMaterialProgramSemanticTests, SpatialTransformsImplementTheFrozenSpaceMatrix)
{
	using namespace Durin;

	using Space = EMaterialCoordinateSpace;
	const std::array Spaces{Space::Object, Space::World, Space::View, Space::Tangent};
	for (const auto Opcode : {MIR::FInstruction{MIR::FTransform{MIR::ETransform::TransformPosition, {}}}, MIR::FInstruction{MIR::FTransform{MIR::ETransform::TransformDirection, {}}}, MIR::FInstruction{MIR::FTransform{MIR::ETransform::TransformNormal, {}}}})
	{
		for (const auto Source : Spaces)
			for (const auto Destination : Spaces)
			{
				const std::array Inputs{FMaterialValueSemantics{EMaterialProgramValueType::Float3,
					EMaterialEvaluationStage::Both}};
				auto Instruction = Opcode;
				std::get<MIR::FTransform>(Instruction).Spaces = {Source, Destination};
				const auto Resolved = ResolveMaterialProgramNodeSemantics(Instruction,
					EMaterialProgramValueType::Float3, Inputs);
				const bool bPositionTangent = MIR::Matches(Opcode, MIR::ETransform::TransformPosition)
					&& (Source == Space::Tangent || Destination == Space::Tangent);
				const bool bExpected = Source != Destination && !bPositionTangent;
				EXPECT_EQ(static_cast<bool>(Resolved), bExpected)
					<< Opcode.index() << " " << static_cast<uint32>(Source)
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
	const MIR::FInstruction Dot = MIR::FOperator{MIR::EOperator::Dot};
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
	auto Add = [&](MIR::FInstruction Opcode, Type ResultType,
		std::vector<uint32> Inputs = {}, FMaterialProgramLiteral Literal = {}) {
		MIR::FNode Node{.Instruction = Opcode, .ResultType = ResultType, .Inputs = std::move(Inputs)};
		if (MIR::Matches(Opcode, MIR::FConstant{})) Node.Instruction = MIR::FConstant{Literal};
		ResolveNodeSemantics(IR, Node);
		const uint32 Index = static_cast<uint32>(IR.Nodes.size());
		IR.Nodes.push_back(std::move(Node));
		return Index;
	};
	const auto A = Add(MIR::FInstruction{MIR::FConstant{}}, Type::Float3, {}, {1, 2, 3});
	const auto B = Add(MIR::FInstruction{MIR::FConstant{}}, Type::Float3, {}, {4, 5, 6});
	const auto Zero = Add(MIR::FInstruction{MIR::FConstant{}}, Type::Float3, {}, {0, 0, 0});
	std::vector<uint32> Terms;
	const auto Splat = [&](uint32 Scalar) {
		return Add(MIR::FInstruction{MIR::EComposite::Splat3}, Type::Float3, {Scalar});
	};
	Terms.push_back(Splat(Add(MIR::FInstruction{MIR::FOperator{MIR::EOperator::Dot}}, Type::Float, {A, B})));
	Terms.push_back(Add(MIR::FInstruction{MIR::FOperator{MIR::EOperator::Cross}}, Type::Float3, {A, B}));
	Terms.push_back(Splat(Add(MIR::FInstruction{MIR::FOperator{MIR::EOperator::Length}}, Type::Float, {A})));
	Terms.push_back(Splat(Add(MIR::FInstruction{MIR::FOperator{MIR::EOperator::Distance}}, Type::Float, {A, B})));
	const auto Time = Add(MIR::FInstruction{MIR::EExternal::Time}, Type::Float);
	const auto Offset = Add(MIR::FInstruction{MIR::FConstant{}}, Type::Float, {}, {-2});
	Terms.push_back(Splat(Add(MIR::FInstruction{MIR::FOperator{MIR::EOperator::Length}}, Type::Float, {Time})));
	Terms.push_back(Splat(Add(MIR::FInstruction{MIR::FOperator{MIR::EOperator::Dot}}, Type::Float, {Time, Offset})));
	Terms.push_back(Splat(Add(MIR::FInstruction{MIR::FOperator{MIR::EOperator::Distance}}, Type::Float, {Offset, Time})));
	Terms.push_back(Add(MIR::FInstruction{MIR::FOperator{MIR::EOperator::Pow}}, Type::Float3, {A, B}));
	for (const auto Opcode : {MIR::FInstruction{MIR::FOperator{MIR::EOperator::Sqrt}}, MIR::FInstruction{MIR::FOperator{MIR::EOperator::Exp}},
		MIR::FInstruction{MIR::FOperator{MIR::EOperator::Log}}, MIR::FInstruction{MIR::FOperator{MIR::EOperator::Floor}},
		MIR::FInstruction{MIR::FOperator{MIR::EOperator::Ceil}}, MIR::FInstruction{MIR::FOperator{MIR::EOperator::Round}},
		MIR::FInstruction{MIR::FOperator{MIR::EOperator::Frac}}, MIR::FInstruction{MIR::FOperator{MIR::EOperator::Sign}}})
		Terms.push_back(Add(Opcode, Type::Float3, {A}));
	Terms.push_back(Add(MIR::FInstruction{MIR::FOperator{MIR::EOperator::Fmod}}, Type::Float3, {A, B}));
	Terms.push_back(Add(MIR::FInstruction{MIR::FOperator{MIR::EOperator::Step}}, Type::Float3, {A, B}));
	Terms.push_back(Add(MIR::FInstruction{MIR::FOperator{MIR::EOperator::SmoothStep}}, Type::Float3, {Zero, B, A}));
	Terms.push_back(Add(MIR::FInstruction{MIR::FOperator{MIR::EOperator::Reflect}}, Type::Float3, {A, B}));
	uint32 Aggregate = Terms.front();
	for (size_t Index = 1; Index < Terms.size(); ++Index)
		Aggregate = Add(MIR::FInstruction{MIR::FOperator{MIR::EOperator::Add}}, Type::Float3, {Aggregate, Terms[Index]});
	auto& BaseColor = IR.GetAttribute(static_cast<EMaterialProperty>(static_cast<size_t>(EMaterialProperty::MP_BaseColor)));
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
	auto Add = [&](MIR::FNode Node) {
		ResolveNodeSemantics(IR, Node);
		const uint32 Index = static_cast<uint32>(IR.Nodes.size());
		IR.Nodes.push_back(std::move(Node));
		return Index;
	};
	const auto WorldPosition = Add({.Instruction = MIR::EExternal::WorldPosition, .ResultType = Type::Float3});
	const auto CameraPosition = Add({.Instruction = MIR::EExternal::CameraPosition, .ResultType = Type::Float3});
	const auto CameraVector = Add({.Instruction = MIR::EExternal::CameraVector, .ResultType = Type::Float3});
	const auto ObjectPosition = Add({.Instruction = MIR::EExternal::ObjectPosition, .ResultType = Type::Float3});
	const auto ScreenPosition = Add({.Instruction = MIR::EExternal::ScreenPosition, .ResultType = Type::Float2});
	const auto ViewSize = Add({.Instruction = MIR::EExternal::ViewSize, .ResultType = Type::Float2});
	const auto ViewPosition = Add({.Instruction = MIR::FTransform{MIR::ETransform::TransformPosition, FMaterialTransformPayload{
			EMaterialCoordinateSpace::World, EMaterialCoordinateSpace::View}}, .ResultType = Type::Float3,
		.Inputs = {WorldPosition}});
	const auto ObjectLocalPosition = Add({.Instruction = MIR::FTransform{MIR::ETransform::TransformPosition, FMaterialTransformPayload{
			EMaterialCoordinateSpace::World, EMaterialCoordinateSpace::Object}}, .ResultType = Type::Float3,
		.Inputs = {WorldPosition}});
	const auto TangentDirection = Add({.Instruction = MIR::FTransform{MIR::ETransform::TransformDirection, FMaterialTransformPayload{
			EMaterialCoordinateSpace::World, EMaterialCoordinateSpace::Tangent}}, .ResultType = Type::Float3,
		.Inputs = {CameraVector}});
	const auto WorldNormal = Add({.Instruction = MIR::FConstant{FMaterialProgramLiteral{0, 0, 1, 0}}, .ResultType = Type::Float3,
		.LegalStages = EMaterialEvaluationStage::Pixel});
	const auto TangentNormal = Add({.Instruction = MIR::FTransform{MIR::ETransform::TransformNormal, FMaterialTransformPayload{
			EMaterialCoordinateSpace::World, EMaterialCoordinateSpace::Tangent}}, .ResultType = Type::Float3,
		.Inputs = {WorldNormal}});
	auto Clear3 = [&](uint32 Input) {
		return Add({.Instruction = MIR::FSwizzle{3, {0, 1, 0, 0}}, .ResultType = Type::Float3, .Inputs = {Input}});
	};
	auto Expand2 = [&](uint32 Input) {
		const auto X = Add({.Instruction = MIR::FSwizzle{1, {0, 0, 0, 0}}, .ResultType = Type::Float, .Inputs = {Input}});
		const auto Y = Add({.Instruction = MIR::FSwizzle{1, {1, 0, 0, 0}}, .ResultType = Type::Float, .Inputs = {Input}});
		return Add({.Instruction = MIR::EComposite::MakeFloat3, .ResultType = Type::Float3,
			.Inputs = {X, Y, X}});
	};
	std::vector<uint32> Terms{Clear3(CameraPosition), Clear3(ObjectPosition),
		Clear3(ViewPosition), Clear3(ObjectLocalPosition), Clear3(TangentDirection), Clear3(TangentNormal),
		Expand2(ScreenPosition), Expand2(ViewSize)};
	uint32 Aggregate = Terms.front();
	for (size_t Index = 1; Index < Terms.size(); ++Index)
		Aggregate = Add({.Instruction = MIR::FOperator{MIR::EOperator::Add}, .ResultType = Type::Float3,
			.Inputs = {Aggregate, Terms[Index]}});
	auto& BaseColor = IR.GetAttribute(static_cast<EMaterialProperty>(static_cast<size_t>(EMaterialProperty::MP_BaseColor)));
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
	for (const auto& Stage : Compiled->CompiledShaders | std::views::filter([](const auto& S) { return S.Frequency == EShaderFrequency::Vertex; }))
	{
		EXPECT_NE(std::ranges::find(Stage.Reflection.ResourceBindings, "MaterialView",
			&FShaderResourceBinding::Name), Stage.Reflection.ResourceBindings.end());
		EXPECT_EQ(std::ranges::find(Stage.Reflection.ResourceBindings, "MaterialPrimitive",
			&FShaderResourceBinding::Name), Stage.Reflection.ResourceBindings.end());
		EXPECT_NE(std::ranges::find(Stage.Reflection.ResourceBindings, "GPUSceneInstanceSceneData",
			&FShaderResourceBinding::Name), Stage.Reflection.ResourceBindings.end());
	}

	auto VertexOnly = MakeDefaultMaterialCompilerIR();
	VertexOnly.Nodes.push_back({.Instruction = MIR::EExternal::VertexNormal, .ResultType = Type::Float3,
		.LegalStages = EMaterialEvaluationStage::Vertex});
	auto& Normal = VertexOnly.GetAttribute(static_cast<EMaterialProperty>(static_cast<size_t>(EMaterialProperty::MP_Normal)));
	Normal.bExpression = true;
	Normal.ExpressionIndex = 0;
	MIR::FCompilerInput Rejected;
	Rejected.IR = std::move(VertexOnly);
	Rejected.Environment = Input.Environment;
	EXPECT_FALSE(PrepareMaterialProgram(Rejected));
}

TEST(FMaterialProgramSemanticTests, StaticSelectorsPruneBeforeNormalizationAndResourceDiscovery)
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
	auto& SelectorNode = Graph.Add(MIR::FInstruction{MIR::EAuthoring::StaticBool}, Type::StaticBool,
		{}, {}, {}, Definitions);
	auto* Selector = Cast<DMaterialExpressionStaticBool>(&SelectorNode);
	ASSERT_NE(Selector, nullptr);
	Selector->Name = "UseParameter";
	Selector->DefaultValue = false;
	auto& Fallback = Graph.Add(MIR::FInstruction{MIR::FConstant{}}, Type::Float,
		{}, {}, {0.1f}, Definitions);
	auto& Parameter = Graph.Add(MIR::FInstruction{MIR::FParameter{MIR::EParameter::Parameter, {}}}, Type::Float,
		{}, SelectedParameter.Id, {}, Definitions);
	auto& SwitchNode = Graph.Add(MIR::FInstruction{MIR::EAuthoring::StaticSwitch}, Type::Float,
		{},
		{}, {}, Definitions);
	auto* Switch = Cast<DMaterialExpressionStaticSwitch>(&SwitchNode);
	ASSERT_NE(Switch, nullptr);
	Switch->Condition = Testing::MakeLink(SelectorNode);
	Switch->FalseValue.Connection = Testing::MakeLink(Fallback);
	Switch->TrueValue.Connection = Testing::MakeLink(Parameter);
	Graph.Outputs.Get(EMaterialProperty::MP_Roughness).Connection = Testing::MakeLink(SwitchNode);

	auto NormalizeSelection = [&](bool bUseParameter) {
		std::vector<DMaterialExpression*> Expressions;
		for (const auto& Expression : Graph.Expressions) Expressions.push_back(Expression.Get());
		MIR::FBuildEnvironment BuildEnvironment;
		BuildEnvironment.StaticBools.push_back({Selector->DeclarationId, bUseParameter});
		MIR::FGraphBuilder Builder(Expressions, BuildEnvironment);
		auto Built = Builder.FinishSurface(Graph.Outputs);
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
	for (const auto& Node : Enabled.IR.Nodes)
	{
		EXPECT_FALSE(MIR::Matches(Node.GetInstruction(), MIR::FInstruction{MIR::EAuthoring::StaticBool}));
		EXPECT_FALSE(MIR::Matches(Node.GetInstruction(), MIR::FInstruction{MIR::EAuthoring::StaticSwitch}));
	}
}

TEST(FMaterialProgramSemanticTests, QualityAndFeatureSelectorsUseExactBranchOrDefault)
{
	using namespace Durin;
	using Type = EMaterialProgramValueType;
	Testing::FTestMaterialExpressionGraph Graph;
	auto& QualityDefault = Graph.Add(MIR::FInstruction{MIR::FConstant{}}, Type::Float,
		{}, {}, {.X = .25f});
	auto& QualityLow = Graph.Add(MIR::FInstruction{MIR::FConstant{}}, Type::Float,
		{}, {}, {.X = .1f});
	auto& QualityNode = Graph.Add(MIR::FInstruction{MIR::EAuthoring::QualitySwitch}, Type::Float,
		{} , {}, {});
	auto* Quality = Cast<DMaterialExpressionQualitySwitch>(&QualityNode);
	ASSERT_NE(Quality, nullptr);
	Quality->DefaultValue.Connection = Testing::MakeLink(QualityDefault);
	Quality->Low = Testing::MakeLink(QualityLow);
	auto& FeatureDefault = Graph.Add(MIR::FInstruction{MIR::FConstant{}}, Type::Float,
		{}, {}, {.X = .4f});
	auto& FeatureSM5 = Graph.Add(MIR::FInstruction{MIR::FConstant{}}, Type::Float,
		{}, {}, {.X = .5f});
	auto& FeatureNode = Graph.Add(MIR::FInstruction{MIR::EAuthoring::FeatureLevelSwitch}, Type::Float,
		{}, {}, {});
	auto* Feature = Cast<DMaterialExpressionFeatureLevelSwitch>(&FeatureNode);
	ASSERT_NE(Feature, nullptr);
	Feature->DefaultValue.Connection = Testing::MakeLink(FeatureDefault);
	Feature->SM5 = Testing::MakeLink(FeatureSM5);
	Graph.Outputs.Get(EMaterialProperty::MP_Roughness).Connection = Testing::MakeLink(QualityNode);
	Graph.Outputs.Get(EMaterialProperty::MP_Metallic).Connection = Testing::MakeLink(FeatureNode);
	std::vector<DMaterialExpression*> Expressions;
	for (const auto& Expression : Graph.Expressions) Expressions.push_back(Expression.Get());
	ASSERT_TRUE(MIR::FGraphBuilder::ValidateSurface(Expressions, Graph.Outputs));
	auto Build = [&](EMaterialQualityLevel InQuality, ERHIFeatureLevel InFeature) {
		MIR::FGraphBuilder Builder(Expressions,
			{.Quality = InQuality, .FeatureLevel = InFeature});
		return Builder.FinishSurface(Graph.Outputs);
	};
	const auto LowSM5 = Build(EMaterialQualityLevel::Low, ERHIFeatureLevel::SM5);
	ASSERT_TRUE(LowSM5);
	EXPECT_FLOAT_EQ(LowSM5.IR.Nodes[
		LowSM5.IR.GetAttribute(static_cast<EMaterialProperty>(static_cast<uint32>(EMaterialProperty::MP_Roughness))).ExpressionIndex]
		.GetLiteral().X, .1f);
	EXPECT_FLOAT_EQ(LowSM5.IR.Nodes[
		LowSM5.IR.GetAttribute(static_cast<EMaterialProperty>(static_cast<uint32>(EMaterialProperty::MP_Metallic))).ExpressionIndex]
		.GetLiteral().X, .5f);
	const auto HighSM6 = Build(EMaterialQualityLevel::High, ERHIFeatureLevel::SM6);
	ASSERT_TRUE(HighSM6);
	EXPECT_FLOAT_EQ(HighSM6.IR.Nodes[
		HighSM6.IR.GetAttribute(static_cast<EMaterialProperty>(static_cast<uint32>(EMaterialProperty::MP_Roughness))).ExpressionIndex]
		.GetLiteral().X, .25f);
	EXPECT_FLOAT_EQ(HighSM6.IR.Nodes[
		HighSM6.IR.GetAttribute(static_cast<EMaterialProperty>(static_cast<uint32>(EMaterialProperty::MP_Metallic))).ExpressionIndex]
		.GetLiteral().X, .4f);
}

TEST(FMaterialProgramSemanticTests, StaticSelectorDisconnectedBranchesUseRetainedValues)
{
	using namespace Durin;
	using Type = EMaterialProgramValueType;
	Testing::FTestMaterialExpressionGraph Graph;
	auto& SelectorNode = Graph.Add(MIR::FInstruction{MIR::EAuthoring::StaticBool},
		Type::StaticBool, {}, {}, {});
	auto* Selector = Cast<DMaterialExpressionStaticBool>(&SelectorNode);
	ASSERT_NE(Selector, nullptr);
	auto& SwitchNode = Graph.Add(MIR::FInstruction{MIR::EAuthoring::StaticSwitch},
		Type::Float, {}, {}, {});
	auto* Switch = Cast<DMaterialExpressionStaticSwitch>(&SwitchNode);
	ASSERT_NE(Switch, nullptr);
	Switch->Condition = Testing::MakeLink(SelectorNode);
	Switch->FalseValue.SetConstant({.2f});
	Switch->TrueValue.SetConstant({.8f});
	Graph.Outputs.Get(EMaterialProperty::MP_Roughness).Connection = Testing::MakeLink(SwitchNode);
	std::vector<DMaterialExpression*> Expressions;
	for (const auto& Expression : Graph.Expressions)
		Expressions.push_back(Expression.Get());
	ASSERT_TRUE(MIR::FGraphBuilder::ValidateSurface(Expressions, Graph.Outputs));
	auto Build = [&](bool bSelected) {
		MIR::FBuildEnvironment Environment;
		Environment.StaticBools.push_back({Selector->DeclarationId, bSelected});
		MIR::FGraphBuilder Builder(Expressions, std::move(Environment));
		return Builder.FinishSurface(Graph.Outputs);
	};
	const auto FalseBranch = Build(false);
	ASSERT_TRUE(FalseBranch);
	EXPECT_FLOAT_EQ(FalseBranch.IR.Nodes[FalseBranch.IR.GetAttribute(static_cast<EMaterialProperty>(
		static_cast<uint32>(EMaterialProperty::MP_Roughness))).ExpressionIndex]
		.GetLiteral().X, .2f);
	const auto TrueBranch = Build(true);
	ASSERT_TRUE(TrueBranch);
	EXPECT_FLOAT_EQ(TrueBranch.IR.Nodes[TrueBranch.IR.GetAttribute(static_cast<EMaterialProperty>(
		static_cast<uint32>(EMaterialProperty::MP_Roughness))).ExpressionIndex]
		.GetLiteral().X, .8f);
}

TEST(FMaterialDiagnosticTests, FailedCodecsDoNotPublishPartialProducts)
{
	using namespace Durin;
	MIR::FModule Invalid;
	Invalid.Version = 0;
	FByteBuffer Bytes{std::byte{1}, std::byte{2}};
	const auto Encoded = MIR::EncodeCanonical(Invalid, Bytes);
	ASSERT_FALSE(Encoded);
	EXPECT_FALSE(Encoded.error().empty());
	EXPECT_TRUE(Bytes.empty());
	const auto Generated = GenerateMaterialProgramSlang(Invalid);
	EXPECT_FALSE(Generated);
	EXPECT_TRUE(Generated.Source.empty());
	ASSERT_FALSE(Generated.Diagnostics.empty());
	EXPECT_EQ(Generated.Diagnostics.front().Message, Encoded.error());

	// Reject an invalid aggregate root and clear the caller's existing bytes.
	Invalid.Version = MaterialProgramFormatVersion;
	Invalid.bAggregateAttributes = true;
	Invalid.AggregateAttributesIndex = 0;
	Bytes = {std::byte{3}};
	const auto InvalidRoot = MIR::EncodeCanonical(Invalid, Bytes);
	ASSERT_FALSE(InvalidRoot);
	EXPECT_FALSE(InvalidRoot.error().empty());
	EXPECT_TRUE(Bytes.empty());

}

TEST(FMaterialProgramSchemaTests,
	TypedExpressionsAreReflectedBoundedAndDeterministicallyValid)
{
	using namespace Durin;
	const auto First = Testing::MakePBRMaterialExpressionsForTest();
	const auto Second = Testing::MakePBRMaterialExpressionsForTest();
	ASSERT_EQ(First.Expressions.size(), Second.Expressions.size());
	EXPECT_EQ(CaptureMaterialOutputBindings(First.Outputs), CaptureMaterialOutputBindings(Second.Outputs));
	EXPECT_FALSE(First.Expressions.empty());
	EXPECT_LE(First.Expressions.size(), MaterialProgramMaxNodeCount);
	std::unordered_set<FGuid> NodeIds;
	size_t LinkCount = 8;
	std::vector<DMaterialExpression*> Expressions;
	for (size_t Index = 0; Index < First.Expressions.size(); ++Index)
	{
		const auto& Node = First.Expressions[Index];
		EXPECT_TRUE(Node->Id.IsValid()); EXPECT_TRUE(NodeIds.insert(Node->Id).second);
		EXPECT_LE(Node->GetAuthoredInputCount(), MaterialProgramMaxNodeInputCount);
		LinkCount += Node->GetAuthoredInputCount();
		ASSERT_EQ(Node->GetClass(), Second.Expressions[Index]->GetClass());
		EXPECT_TRUE(HaveSameMaterialExpressionFields(*Node, *Second.Expressions[Index]));
		Expressions.push_back(Node.Get());
	}
	EXPECT_LE(LinkCount, MaterialProgramMaxLinkCount);
	const auto Validation = MIR::FGraphBuilder::ValidateSurface(Expressions, First.Outputs);
	EXPECT_TRUE(Validation) << (Validation.Diagnostics.empty() ? std::string{}
		: std::format("{} at {}", Validation.Diagnostics.front().Message,
			Validation.Diagnostics.front().NodeId.ToString()));
	EXPECT_TRUE(Validation.Diagnostics.empty());
	EXPECT_NE(FMaterialExpressionCollection::StaticStruct()->FindPropertyByName("Expressions"), nullptr);
	EXPECT_NE(DMaterialEditorOnlyData::StaticClass()->FindPropertyByName("BaseColor"), nullptr);
	EXPECT_NE(DMaterialExpressionScalarConstant::StaticClass()->FindPropertyByName("Value"), nullptr);
	EXPECT_NE(DMaterialEditorOnlyData::StaticClass()->FindPropertyByName("ExpressionCollection"), nullptr);
	EXPECT_EQ(DMaterialInstance::StaticClass()->FindPropertyByName("ExpressionCollection"), nullptr);
}

TEST(FMaterialProgramSchemaTests,
	TypedValidatorRejectsMalformedOwnersLinksAndBoundsDeterministically)
{
	using namespace Durin;
	const auto ExpectFailure = [&](const Testing::FTestMaterialExpressionGraph& Graph, std::string_view Message) {
		std::vector<DMaterialExpression*> Expressions;
		for (const auto& Expression : Graph.Expressions) Expressions.push_back(Expression.Get());
		auto Validation = MIR::FGraphBuilder::ValidateSurface(Expressions, Graph.Outputs);
		EXPECT_FALSE(Validation);
		EXPECT_FALSE(Validation.Diagnostics.empty());
		if (!Validation.Diagnostics.empty()) EXPECT_EQ(Validation.Diagnostics.front().Message, Message)
			<< Validation.Diagnostics.front().Message;
		return Validation;
	};
	{
		auto Graph = Testing::MakePBRMaterialExpressionsForTest();
		Graph.Expressions[1]->Id = Graph.Expressions[0]->Id;
		ExpectFailure(Graph, "Expression collection contains a null owner, invalid GUID, or duplicate GUID.");
	}
	{
		auto Graph = Testing::MakePBRMaterialExpressionsForTest();
		Graph.Expressions.emplace_back();
		ExpectFailure(Graph, "Expression collection contains a null owner, invalid GUID, or duplicate GUID.");
	}
	{
		auto Graph = Testing::MakePBRMaterialExpressionsForTest();
		Graph.Outputs.Get(EMaterialProperty::MP_Metallic).Connection.Expression = NewObject<DMaterialExpressionScalarConstant>();
		ExpectFailure(Graph, "Expression input is disconnected or refers to a missing expression.");
	}
	{
		auto Graph = Testing::MakePBRMaterialExpressionsForTest();
		auto* Vector = NewObject<DMaterialExpressionVector2Constant>();
		Vector->Id = FGuid::NewGuid();
		Vector->Value = {1, 2};
		Graph.Expressions.emplace_back(Vector);
		Graph.Outputs.Get(EMaterialProperty::MP_BaseColor).Connection = {Vector};
		const auto Validation = ExpectFailure(Graph, std::format(
			"Material output source has an incompatible type. [expected type {}] [actual type {}]",
			static_cast<uint8>(EMaterialProgramValueType::Float3), static_cast<uint8>(EMaterialProgramValueType::Float2)));
		ASSERT_FALSE(Validation.Diagnostics.empty());
		EXPECT_EQ(Validation.Diagnostics.front().LocationKind, EMaterialProgramDiagnosticLocationKind::SurfaceOutput);
		EXPECT_EQ(Validation.Diagnostics.front().LocationIndex, static_cast<uint32>(EMaterialProperty::MP_BaseColor));
	}
	{
		Testing::FTestMaterialExpressionGraph Graph;
		TStrongObjectPtr<DMaterialExpressionScalarConstant> Constant(NewObject<DMaterialExpressionScalarConstant>());
		Constant->Id = FGuid::NewGuid(); Constant->Value = std::numeric_limits<float>::infinity();
		Graph.Expressions.emplace_back(Constant.Get());
		ExpectFailure(Graph, "Expression constant must be finite.");
	}
	{
		Testing::FTestMaterialExpressionGraph Graph;
		TStrongObjectPtr<DMaterialExpressionNegate> Invalid(NewObject<DMaterialExpressionNegate>());
		Invalid->Id = FGuid::NewGuid(); Invalid->Input.SetConstant({0, 1, 2, 3, 4});
		Graph.Expressions.emplace_back(Invalid.Get());
		ExpectFailure(Graph, "Retained numeric default has an invalid width or non-finite component.");
	}
	{
		Testing::FTestMaterialExpressionGraph Graph;
		TStrongObjectPtr<DMaterialExpressionNegate> A(NewObject<DMaterialExpressionNegate>());
		TStrongObjectPtr<DMaterialExpressionNegate> B(NewObject<DMaterialExpressionNegate>());
		A->Id = FGuid::NewGuid(); B->Id = FGuid::NewGuid(); A->Input = {B.Get()}; B->Input = {A.Get()};
		Graph.Expressions.emplace_back(A.Get()); Graph.Expressions.emplace_back(B.Get());
		ExpectFailure(Graph, "Expression inputs contain a cycle or exceed the traversal depth bound.");
	}
	{
		Testing::FTestMaterialExpressionGraph Graph;
		DMaterialExpression* Previous = nullptr;
		for (uint32 Index = 0; Index <= MaterialProgramMaxDepth; ++Index)
		{
			TStrongObjectPtr<DMaterialExpressionNegate> Node(NewObject<DMaterialExpressionNegate>());
			Node->Id = {0xde770001, 0, 0, Index + 1}; Node->Input = {Previous};
			Node->Input.SetConstant({0}); Previous = Node.Get();
			Graph.Expressions.emplace_back(Node.Get());
		}
		ExpectFailure(Graph, "Expression Build exceeds the IR depth bound.");
	}
	{
		Testing::FTestMaterialExpressionGraph Graph;
		while (Graph.Expressions.size() <= MaterialProgramMaxNodeCount)
		{
			TStrongObjectPtr<DMaterialExpressionScalarConstant> Node(NewObject<DMaterialExpressionScalarConstant>());
			Node->Id = FGuid::NewGuid(); Graph.Expressions.emplace_back(Node.Get());
		}
		ExpectFailure(Graph, "Expression collection exceeds the authored node bound.");
	}
	{
		auto Graph = Testing::MakePBRMaterialExpressionsForTest();
		const auto Found = std::ranges::find_if(Graph.Expressions, [](const auto& Node) { return Cast<DMaterialExpressionParameter>(Node.Get()) != nullptr; });
		ASSERT_NE(Found, Graph.Expressions.end());
		auto* Parameter = Cast<DMaterialExpressionParameter>(Found->Get());
		Parameter->Metadata.Id = {};
		ExpectFailure(Graph, "Parameter expressions require valid parameter GUIDs and a material owner.");
		Parameter->Metadata.Id = FGuid::NewGuid();
		Parameter->Metadata.DisplayName.assign(MaterialProgramMaxDisplayNameBytes + 1, 'x');
		const auto Forward = ExpectFailure(Graph, "Parameter expression metadata or default is invalid.");
		std::ranges::reverse(Graph.Expressions);
		const auto Reversed = ExpectFailure(Graph, "Parameter expression metadata or default is invalid.");
		EXPECT_EQ(Forward.Diagnostics, Reversed.Diagnostics);
	}
}

TEST(FMaterialProgramSchemaTests,
	BaseOwnsExpressionsAndInstancesShareWithoutDuplicatingThem)
{
	using namespace Durin;
	TStrongObjectPtr<DMaterial> Base(NewObject<DMaterial>());
	TStrongObjectPtr<DMaterialInstanceConstant> Instance(NewObject<DMaterialInstanceConstant>());
	ASSERT_TRUE(Instance->SetParentEditorOnly(Base.Get()));
	auto Graph = Testing::MakePBRMaterialExpressionsForTest();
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
	Graph.Outputs.Get(EMaterialProperty::MP_BaseColor).Constant[0] = std::numeric_limits<float>::quiet_NaN();
	EXPECT_FALSE(Graph.Apply(*Base));
	EXPECT_EQ(Base->GetExpressionCollection().Expressions, BeforeChildren);
	EXPECT_EQ(Base->CaptureRootInputs(), BeforeOutputs);
}

TEST(FMaterialProgramNormalizationTests,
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
	for (const auto& Node : Before.IR.Nodes) EXPECT_TRUE(Node.HasValidInstruction());
	EXPECT_LT(Before.Parameters.size(), Material->GetParameterDefinitions().size());
	for (const auto& Parameter : Before.Parameters)
		EXPECT_NE(Material->FindParameterDefinitionByInfo({.Name = Parameter.Id.ToString()}), nullptr);
	Durin::MarkAsGarbage(Material);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
	EXPECT_TRUE(Durin::PrepareMaterialProgram(Before));
}

TEST(FMaterialProgramNormalizationTests,
	DefaultProgramUsesLiteralSurfaceRootWithoutOrdinaryNodes)
{
	Durin::MIR::FCompilerInput Input = MakeSyntheticMaterialCompilerInput();
	Durin::MIR::FGraphBuilder Empty(std::span<Durin::DMaterialExpression* const>{});
	Input.IR = Empty.FinishSurface({}).IR;
	Input.Parameters.clear();
	Input.Sources.clear();
	const Durin::FMaterialProgramPreparationResult Normalized =
		Durin::PrepareMaterialProgram(Input);
	ASSERT_TRUE(Normalized);
	EXPECT_TRUE(Input.IR.Nodes.empty());
	ASSERT_TRUE(Normalized.IR.Nodes.empty());
	EXPECT_TRUE(Normalized.ActiveParameters.empty());
	EXPECT_FALSE(Normalized.IR.bAggregateAttributes);
	EXPECT_EQ(Normalized.IR.GetAttribute(EMaterialProperty::MP_BaseColor).Literal,
		(Durin::FMaterialProgramLiteral{0.f, 0.f, 0.f, 0.f}));
	EXPECT_EQ(Normalized.IR.GetAttribute(EMaterialProperty::MP_Normal).Literal,
		(Durin::FMaterialProgramLiteral{0.0f, 0.0f, 1.0f, 0.0f}));
	std::string Source;

	const auto SourceGeneration = Durin::GenerateMaterialProgramSlang(Normalized.IR);
	ASSERT_TRUE(SourceGeneration);
	Source = SourceGeneration.Source;
	EXPECT_EQ(Source.find("BaseColorTexture.Sample"), std::string::npos);
	EXPECT_EQ(Source.find("NormalTexture.Sample"), std::string::npos);
	Durin::FModuleManager::Get().LoadModule("RenderCore");
	const auto Compiled = Durin::Testing::CompileMaterial(Input);
	ASSERT_TRUE(Compiled);
	size_t ActiveBindings = 0;
	for (const Durin::FShaderCode& Shader : Compiled->CompiledShaders)
		ActiveBindings += Shader.Reflection.ResourceBindings.size();
	std::cout << "[MaterialOutputDefaultBaseline] input_ir_nodes="
		<< Input.IR.Nodes.size()
		<< " ir_nodes=" << Normalized.IR.Nodes.size()
		<< " texture_samples=0 generated_bytes=" << Source.size()
		<< " source_hash=" << Durin::FXxHash128::HashBuffer(Source).ToString()
		<< " identity=" << Compiled->ShaderMapId.Digest.ToString()
		<< " compiled_stages=" << Compiled->CompiledShaders.size()
		<< " active_bindings=" << ActiveBindings << '\n';
}

TEST(FMaterialProgramSchemaTests, AggregateInputRequiresMaterialAttributesType)
{
	auto Graph = Durin::Testing::MakePBRMaterialExpressionsForTest();
	Graph.Outputs.Attributes = Graph.Outputs.Get(EMaterialProperty::MP_BaseColor).Connection; Graph.Outputs.bUseMaterialAttributes = true;
	std::vector<Durin::DMaterialExpression*> Expressions;
	for (const auto& Expression : Graph.Expressions) Expressions.push_back(Expression.Get());
	auto Validation = Durin::MIR::FGraphBuilder::ValidateSurface(Expressions, Graph.Outputs);
	EXPECT_FALSE(Validation);
	ASSERT_FALSE(Validation.Diagnostics.empty());
	EXPECT_EQ(Validation.Diagnostics.front().Message, "Aggregate material output requires a Surface expression.");
}

TEST(FMaterialProgramNormalizationTests,
	EquivalentTypedInputsProduceIdenticalCanonicalIdentity)
{
	const Durin::MIR::FCompilerInput BaselineInput =
		MakeSyntheticMaterialCompilerInput();
	const Durin::FMaterialProgramPreparationResult Baseline =
		Durin::PrepareMaterialProgram(BaselineInput);
	ASSERT_TRUE(Baseline);
	EXPECT_FALSE(Baseline.CanonicalBytes.empty());
	EXPECT_LE(Baseline.CanonicalBytes.size(),
		Durin::MaterialProgramMaxCanonicalBytes);
	constexpr std::string_view Domain = "DurinMaterialProgramIR";
	ASSERT_GT(Baseline.CanonicalBytes.size(), Domain.size());
	EXPECT_EQ(std::memcmp(
		Baseline.CanonicalBytes.data(), Domain.data(), Domain.size()), 0);
	EXPECT_EQ(Baseline.CanonicalBytes[Domain.size()], std::byte{0});

	const auto ExpectEquivalent = [&](Durin::MIR::FCompilerInput Candidate) {
		const auto Result = Durin::PrepareMaterialProgram(Candidate);
		ASSERT_TRUE(Result);
		EXPECT_EQ(Result.IR, Baseline.IR);
		EXPECT_EQ(Result.CanonicalBytes, Baseline.CanonicalBytes);
		EXPECT_EQ(Result.Identity, Baseline.Identity);
		EXPECT_EQ(Result.ActiveParameters, Baseline.ActiveParameters);
	};

	Durin::MIR::FCompilerInput Reordered = BaselineInput;
	ReorderIndependentMaterialIRNodes(Reordered);
	ExpectEquivalent(std::move(Reordered));

	Durin::MIR::FCompilerInput Reidentified = BaselineInput;
	for (auto& Source : Reidentified.Sources) Source.NodeId = Durin::FGuid::NewGuid();
	ExpectEquivalent(std::move(Reidentified));

	Durin::MIR::FCompilerInput PresentationOnly = BaselineInput;
	for (auto& Source : PresentationOnly.Sources)
		Source.FunctionAssetPath = "ignored diagnostic source location";
	const auto Float3Constant = std::ranges::find_if(
		PresentationOnly.IR.Nodes, [](const auto& Node) {
			return MIR::Matches(Node.GetInstruction(), MIR::FConstant{})
				&& Node.ResultType
					== Durin::EMaterialProgramValueType::Float3;
		});
	ASSERT_NE(Float3Constant, PresentationOnly.IR.Nodes.end());
	std::get<Durin::MIR::FConstant>(Float3Constant->Instruction).Literal.W = 123.0f;
	ExpectEquivalent(std::move(PresentationOnly));

	Durin::MIR::FCompilerInput SignedZero = BaselineInput;
	const auto ZeroConstant = std::ranges::find_if(
		SignedZero.IR.Nodes, [](const auto& Node) {
			return MIR::Matches(Node.GetInstruction(), MIR::FConstant{})
				&& Node.GetLiteral().X == 0.0f;
		});
	ASSERT_NE(ZeroConstant, SignedZero.IR.Nodes.end());
	std::get<Durin::MIR::FConstant>(ZeroConstant->Instruction).Literal.X = -0.0f;
	ExpectEquivalent(std::move(SignedZero));

	Durin::MIR::FCompilerInput Swapped = BaselineInput;
	const auto Commutative = std::ranges::find_if(
		Swapped.IR.Nodes, [](const auto& Node) {
			return (MIR::Matches(Node.GetInstruction(), MIR::EOperator::Add)
				|| MIR::Matches(Node.GetInstruction(), MIR::EOperator::Multiply)
				|| MIR::Matches(Node.GetInstruction(), MIR::EOperator::Minimum)
				|| MIR::Matches(Node.GetInstruction(), MIR::EOperator::Maximum))
				&& Node.Inputs.size() == 2;
		});
	ASSERT_NE(Commutative, Swapped.IR.Nodes.end());
	std::swap(Commutative->Inputs[0], Commutative->Inputs[1]);
	ExpectEquivalent(std::move(Swapped));

	Durin::MIR::FCompilerInput WithDeadNode = BaselineInput;
	Durin::MIR::FNode DeadNode;
	DeadNode.ResultType = Durin::EMaterialProgramValueType::Float;
	DeadNode.Instruction = MIR::FConstant{Durin::FMaterialProgramLiteral{-0.0f}};
	WithDeadNode.IR.Nodes.push_back(std::move(DeadNode));
	ExpectEquivalent(std::move(WithDeadNode));
}

TEST(FMaterialProgramNormalizationTests, SharedAndDuplicatedProductsHaveOneIdentityAndKeepBothOrigins)
{
	using namespace Durin;
	using Type = EMaterialProgramValueType;
	using P = EMaterialProperty;
	MIR::FCompilerInput Input{{.IR = MakeDefaultMaterialCompilerIR()}};
	ASSERT_TRUE(BuildDefaultMaterialCompilerEnvironment(Input.Environment));
	Input.Parameters = {{std::string("tint"), EMaterialParameterType::Vector4}, {std::string("strength"), EMaterialParameterType::Scalar}};
	auto Add = [&](MIR::FNode Node) {
		ResolveNodeSemantics(Input.IR, Node);
		Input.IR.Nodes.push_back(std::move(Node));
		return uint32(Input.IR.Nodes.size() - 1);
	};
	auto Product = [&](bool Reverse) {
		const auto RGBA = Add({.Instruction = MIR::FParameter{MIR::EParameter::Parameter, Reverse ? "Tint" : "tint"}, .ResultType = Type::Float4});
		const auto Tint = Add({.Instruction = MIR::FSwizzle{3, {0, 1, 2}}, .ResultType = Type::Float3, .Inputs = {RGBA}});
		const auto Strength = Add({.Instruction = MIR::FParameter{MIR::EParameter::Parameter, "strength"}});
		const auto Splat = Add({.Instruction = MIR::EComposite::Splat3, .ResultType = Type::Float3, .Inputs = {Strength}});
		return Add({.Instruction = MIR::FOperator{MIR::EOperator::Multiply}, .ResultType = Type::Float3,
			.ScalarBroadcastMask = uint8(Reverse ? 1 : 2), .Inputs = {Reverse ? Splat : Tint, Reverse ? Tint : Splat}});
	};
	auto& Color = Input.IR.GetAttribute(P::MP_BaseColor);
	auto& Emissive = Input.IR.GetAttribute(P::MP_EmissiveColor);
	Color.bExpression = Emissive.bExpression = true;
	Color.ExpressionIndex = Emissive.ExpressionIndex = Product(false);
	const auto Shared = Input;
	Emissive.ExpressionIndex = Product(true);
	// The same function body and output pin occur at two distinct call sites.
	for (const auto Index : {Color.ExpressionIndex, Emissive.ExpressionIndex})
		Input.Sources.push_back({.ExpressionIndex = Index, .NodeId = {1, 2, 3, 4}, .PortId = {2, 3, 4, 5},
			.FunctionAssetPath = "/Game/Tint", .CallPath = {FGuid(1, 0, 0, Index)}});
	ReorderIndependentMaterialIRNodes(Input);

	const auto A = PrepareMaterialProgram(Shared), B = PrepareMaterialProgram(Input);
	ASSERT_TRUE(A) << FormatMaterialProgramDiagnostics(A.Diagnostics);
	ASSERT_TRUE(B) << FormatMaterialProgramDiagnostics(B.Diagnostics);
	EXPECT_EQ(A.CanonicalBytes, B.CanonicalBytes);
	EXPECT_EQ(A.Identity, B.Identity);
	EXPECT_EQ(B.IR.Nodes.size(), 5u);
	const auto Index = B.IR.GetAttribute(P::MP_BaseColor).ExpressionIndex;
	EXPECT_EQ(Index, B.IR.GetAttribute(P::MP_EmissiveColor).ExpressionIndex);
	const auto OldCache = FPaths::DerivedDataCacheDir();
	FPaths::SetDerivedDataCacheDir((Testing::GetTestWorkDirectory() / "SharedOrigins").generic_string());
	struct FRestore { std::string Path; ~FRestore() { FPaths::SetDerivedDataCacheDir(Path); } } Restore{OldCache};

	const auto Baseline = MaterialBuildPrivate::TranslateMaterialInput(Shared);
	ASSERT_TRUE(Baseline);
	const auto SharedJobs = MakeMaterialShaderStageRequests(Baseline);
	const auto CheckOrigins = [&](const FMaterialTranslatedProgram& T) {
		ASSERT_TRUE(T);
		const auto Sources = MaterialBuildPrivate::RebindMaterialSources(Input.Sources, *T.SourceMap);
		ASSERT_EQ(Sources.size(), 2u);
		ASSERT_EQ(B.Sources.size(), Sources.size());
		for (size_t Row = 0; Row < Sources.size(); ++Row)
		{
			const auto& Location = Sources[Row];
			const auto Ordinal = B.Sources[Row].SourceOrdinal;
			ASSERT_LT(Ordinal, Input.Sources.size());
			EXPECT_EQ(Location.SourceOrdinal, Ordinal);
			const auto& Source = Input.Sources[Ordinal];
			EXPECT_EQ(Location.ExpressionIndex, Index);
			EXPECT_EQ(Location.NodeId, Source.NodeId);
			EXPECT_EQ(Location.PortId, Source.PortId);
			EXPECT_EQ(Location.FunctionAssetPath, Source.FunctionAssetPath);
			EXPECT_EQ(Location.CallPath, Source.CallPath);
		}
		EXPECT_NE(Sources.front().SourceOrdinal, Sources.back().SourceOrdinal);
	};
	const auto BeforeCold = MaterialBuildPrivate::GetTranslationStats();
	const auto Cold = MaterialBuildPrivate::TranslateMaterialInput(Input);
	ASSERT_TRUE(Cold);
	EXPECT_EQ(MaterialBuildPrivate::GetTranslationStats().Producers, BeforeCold.Producers + 1);
	CheckOrigins(Cold);
	const auto Left = Testing::CompileMaterial(Shared), Right = Testing::CompileMaterial(Input);
	ASSERT_TRUE(Left); ASSERT_TRUE(Right);
	EXPECT_EQ(Left->MaterialIdentity, Right->MaterialIdentity);
	EXPECT_EQ(Left->ShaderMapId, Right->ShaderMapId);

	const auto CopiedJobs = MakeMaterialShaderStageRequests(Cold);
	ASSERT_EQ(SharedJobs.size(), CopiedJobs.size());
	ASSERT_EQ(SharedJobs.size(), Left->CompiledShaders.size());
	for (size_t I = 0; I < SharedJobs.size(); ++I)
	{
		EXPECT_EQ(SharedJobs[I].Source, CopiedJobs[I].Source);
		EXPECT_EQ(Left->CompiledShaders[I].InputHash, Right->CompiledShaders[I].InputHash);
	}
	for (auto& Origin : Input.Sources) { Origin.NodeId = FGuid::NewGuid(); Origin.CallPath.front() = FGuid::NewGuid(); }
	CheckOrigins(MaterialBuildPrivate::TranslateMaterialInput(Input));
}

TEST(FMaterialProgramNormalizationTests, DistinctCalculationsAndIndependentReadsKeepTheirIdentity)
{
	using namespace Durin;
	using Type = EMaterialProgramValueType;
	using P = EMaterialProperty;
	MIR::FCompilerInput Input{{.IR = MakeDefaultMaterialCompilerIR()}};
	ASSERT_TRUE(BuildDefaultMaterialCompilerEnvironment(Input.Environment));
	Input.Parameters = {{std::string("a"), EMaterialParameterType::Scalar}, {std::string("b"), EMaterialParameterType::Scalar},
		{std::string("texture"), EMaterialParameterType::Texture}};
	auto Add = [&](MIR::FNode Node) {
		ResolveNodeSemantics(Input.IR, Node);
		Input.IR.Nodes.push_back(std::move(Node));
		return uint32(Input.IR.Nodes.size() - 1);
	};
	const auto Distinct = [&](uint32 A, uint32 B) {
		auto& X = Input.IR.GetAttribute(P::MP_Metallic);
		auto& Y = Input.IR.GetAttribute(P::MP_Roughness);
		X.bExpression = Y.bExpression = true; X.ExpressionIndex = A; Y.ExpressionIndex = B;
		const auto Result = PrepareMaterialProgram(Input);
		ASSERT_TRUE(Result);
		EXPECT_NE(Result.IR.GetAttribute(P::MP_Metallic).ExpressionIndex, Result.IR.GetAttribute(P::MP_Roughness).ExpressionIndex);
	};
	const auto A = Add({.Instruction = MIR::FParameter{MIR::EParameter::Parameter, "a"}});
	const auto B = Add({.Instruction = MIR::FParameter{MIR::EParameter::Parameter, "b"}});
	Distinct(A, B);
	Distinct(Add({.Instruction = MIR::FConstant{FMaterialProgramLiteral{.1f}}}),
		Add({.Instruction = MIR::FConstant{FMaterialProgramLiteral{.2f}}}));
	Distinct(Add({.Instruction = MIR::FOperator{MIR::EOperator::Subtract}, .Inputs = {A, B}}),
		Add({.Instruction = MIR::FOperator{MIR::EOperator::Subtract}, .Inputs = {B, A}}));
	Distinct(Add({.Instruction = MIR::FVertexInterpolator{}, .Inputs = {A}}),
		Add({.Instruction = MIR::FVertexInterpolator{}, .Inputs = {A}}));
	const auto Tex = Add({.Instruction = MIR::FParameter{MIR::EParameter::TextureParameter, "texture"}, .ResultType = Type::Texture2D});
	const auto UV = Add({.Instruction = MIR::FConstant{}, .ResultType = Type::Float2});
	const auto Read = [&] { return Add({.Instruction = MIR::FTextureRead{}, .ResultType = Type::Float4, .Inputs = {Tex, UV}}); };
	const auto Channel = [&](uint32 Sample, uint8 Component) {
		return Add({.Instruction = MIR::FSwizzle{1, {Component}}, .Inputs = {Sample}});
	};
	const auto First = Read();
	Distinct(Channel(First, 0), Channel(First, 1));
	Distinct(Channel(First, 0), Channel(Read(), 0));
}

TEST(FMaterialProgramNormalizationTests, MaximumExpandedGraphPreservesCanonicalOrdering)
{
	using namespace Durin;
	auto Input = MakeSyntheticMaterialCompilerInput();
	Input.IR = MakeDefaultMaterialCompilerIR();
	Input.Parameters.clear(); Input.Sources.clear();
	// A balanced tree reaches the expanded-node bound without exceeding depth.
	for (uint32 Index = 0; Index < MaterialFunctionMaxExpandedNodes / 2; ++Index)
		Input.IR.Nodes.push_back({.Instruction = MIR::FConstant{FMaterialProgramLiteral{static_cast<float>(Index % 17) / 17.f}}});
	for (uint32 Index = 0; Input.IR.Nodes.size() < MaterialFunctionMaxExpandedNodes - 1; Index += 2)
		Input.IR.Nodes.push_back({.Instruction = MIR::FOperator{MIR::EOperator::Add}, .Inputs = {Index, Index + 1}});
	Input.IR.GetAttribute(EMaterialProperty::MP_Metallic).bExpression = true;
	Input.IR.GetAttribute(EMaterialProperty::MP_Metallic).ExpressionIndex = static_cast<uint32>(Input.IR.Nodes.size() - 1);
	Input.IR.Nodes.push_back({.Instruction = MIR::FConstant{FMaterialProgramLiteral{99.f}}}); // Unreachable.
	const auto Baseline = PrepareMaterialProgram(Input);
	ASSERT_TRUE(Baseline);
	// Each level has at most 17 unique subtrees from the repeating leaves.
	size_t Expected = 0;
	for (uint32 Width = MaterialFunctionMaxExpandedNodes / 2; Width; Width /= 2)
		Expected += std::min(Width, 17u);
	EXPECT_EQ(Baseline.IR.Nodes.size(), Expected);
	auto Oversized = Input;
	Oversized.IR.Nodes.push_back(Oversized.IR.Nodes.back());
	EXPECT_FALSE(PrepareMaterialProgram(Oversized));
	for (auto& Node : Input.IR.Nodes)
		if (MIR::Matches(Node.GetInstruction(), MIR::EOperator::Add)) std::swap(Node.Inputs[0], Node.Inputs[1]);
	ReorderIndependentMaterialIRNodes(Input);
	const auto Reordered = PrepareMaterialProgram(Input);
	ASSERT_TRUE(Reordered);
	EXPECT_EQ(Reordered.CanonicalBytes, Baseline.CanonicalBytes);
	EXPECT_EQ(Reordered.Identity, Baseline.Identity);
}

TEST(FMaterialProgramNormalizationTests, SharedDagKeysRemainBoundedAtMaximumDepth)
{
	using namespace Durin;
	auto Input = MakeSyntheticMaterialCompilerInput();
	MIR::FGraphBuilder Empty(std::span<DMaterialExpression* const>{});
	Input.IR = Empty.FinishSurface({}).IR;
	Input.Parameters.clear(); Input.Sources.clear();
	// Independent equal DAGs force structural comparisons at the depth boundary.
	std::array<uint32, 2> Roots;
	for (uint32 Branch = 0; Branch < 2; ++Branch)
	{
		uint32 Previous = 0;
		for (uint32 Level = 0; Level < MaterialProgramMaxDepth - 1; ++Level)
		{
			MIR::FNode Node{.Instruction = Level == 0 ? MIR::FInstruction{MIR::FConstant{}} : MIR::FInstruction{MIR::FOperator{MIR::EOperator::Add}}};
			if (Level == 0) Node.Instruction = MIR::FConstant{FMaterialProgramLiteral{.25f}};
			else Node.Inputs = {Previous, Previous};
			Previous = static_cast<uint32>(Input.IR.Nodes.size());
			Input.IR.Nodes.push_back(std::move(Node));
		}
		Roots[Branch] = Previous;
	}
	Input.IR.GetAttribute(EMaterialProperty::MP_Metallic).bExpression = true;
	Input.IR.GetAttribute(EMaterialProperty::MP_Metallic).ExpressionIndex = static_cast<uint32>(Input.IR.Nodes.size());
	Input.IR.Nodes.push_back({.Instruction = MIR::FOperator{MIR::EOperator::Add}, .Inputs = {Roots[0], Roots[1]}});
	const auto Baseline = PrepareMaterialProgram(Input);
	ASSERT_TRUE(Baseline);
	EXPECT_EQ(Baseline.IR.Nodes.size(), MaterialProgramMaxDepth);
	EXPECT_LT(Baseline.CanonicalBytes.size(), MaterialProgramMaxCanonicalBytes);
	std::swap(Input.IR.Nodes.back().Inputs[0], Input.IR.Nodes.back().Inputs[1]);
	ReorderIndependentMaterialIRNodes(Input);
	const auto Reordered = PrepareMaterialProgram(Input);
	ASSERT_TRUE(Reordered);
	EXPECT_EQ(Reordered.Identity, Baseline.Identity);
	EXPECT_EQ(Reordered.CanonicalBytes, Baseline.CanonicalBytes);
	for (auto& Node : Input.IR.Nodes)
		if (MIR::Matches(Node.GetInstruction(), MIR::FConstant{})) Node.Instruction = MIR::FConstant{FMaterialProgramLiteral{.5f}};
	const auto Changed = PrepareMaterialProgram(Input);
	ASSERT_TRUE(Changed);
	EXPECT_NE(Changed.Identity, Baseline.Identity);
}

TEST(FMaterialProgramNormalizationTests,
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
	const auto Constant = std::ranges::find_if(
		ProgramChange.IR.Nodes, [](const auto& Node) {
			return MIR::Matches(Node.GetInstruction(), MIR::FConstant{})
				&& Node.ResultType == Durin::EMaterialProgramValueType::Float;
		});
	ASSERT_NE(Constant, ProgramChange.IR.Nodes.end());
	std::get<Durin::MIR::FConstant>(Constant->Instruction).Literal.X += 0.125f;
	ExpectDifferent(std::move(ProgramChange));

	Durin::MIR::FCompilerInput DependencyChange = BaselineInput;
	DependencyChange.Environment.Dependencies.front().ContentHash.HashLow++;
	ExpectDifferent(std::move(DependencyChange));
	Durin::MIR::FCompilerInput CompilerChange = BaselineInput;
	CompilerChange.Environment.CompilerIdentity += ";revision=2";
	ExpectDifferent(std::move(CompilerChange));
	Durin::MIR::FCompilerInput BuilderChange = BaselineInput;
	BuilderChange.Environment.BuilderVersion ^= uint64{1} << 48;
	ExpectDifferent(std::move(BuilderChange));
	Durin::MIR::FCompilerInput AdapterChange = BaselineInput;
	AdapterChange.Environment.AdapterVersion++;
	ExpectDifferent(std::move(AdapterChange));
	Durin::MIR::FCompilerInput TargetChange = BaselineInput;
	TargetChange.Environment.Target.SettingsDigest.HashLow ^= 1;
	EXPECT_FALSE(Durin::PrepareMaterialProgram(TargetChange));
	auto OtherPlatform = BaselineInput;
	OtherPlatform.Environment.Target = BaselineInput.Environment.Target == Durin::VulkanShaderTarget
		? Durin::MetalLibraryShaderTarget : Durin::VulkanShaderTarget;
	ExpectDifferent(std::move(OtherPlatform));
	Durin::MIR::FCompilerInput PassChange = BaselineInput;
	PassChange.Environment.PassContractVersion++;
	ExpectDifferent(std::move(PassChange));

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
	const auto Normalized = Durin::PrepareMaterialProgram(Input);
	ASSERT_TRUE(Normalized);
	const Durin::MIR::FCompilerInput Direct{{.IR = Normalized.IR, .Parameters = Input.Parameters,
		.StaticProperties = Input.StaticProperties}, Input.Environment};
	const auto Repeated = Durin::PrepareMaterialProgram(Direct);
	ASSERT_TRUE(Repeated);
	EXPECT_EQ(Repeated.Identity, Normalized.Identity);
	EXPECT_EQ(Repeated.CanonicalBytes, Normalized.CanonicalBytes);
	EXPECT_EQ(Repeated.Layout, Normalized.Layout);
	const auto Generated = Durin::GenerateMaterialProgramSlang(Normalized.IR);
	const auto Regenerated = Durin::GenerateMaterialProgramSlang(Repeated.IR);
	ASSERT_TRUE(Generated);
	ASSERT_TRUE(Regenerated);
	const auto& FirstSource = Generated.Source;
	EXPECT_EQ(FirstSource, Regenerated.Source);
	EXPECT_LE(FirstSource.size(), Durin::MaterialProgramMaxCanonicalBytes);
	EXPECT_NE(FirstSource.find("module DurinGeneratedMaterial"),
		std::string::npos);
	EXPECT_EQ(FirstSource.find(EnvironmentRoot->VirtualPath),
		std::string::npos);

	const auto Compiled = Durin::Testing::CompileMaterial(Input);
	ASSERT_TRUE(Compiled);
	EXPECT_EQ(Compiled->ShaderMapId, Normalized.Identity);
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
	const auto& ForwardBindings = FindCompiledMaterialStage(*Compiled, "FragmentMain").Reflection.ResourceBindings;
	EXPECT_EQ(ForwardBindings.size(), 22u);
	const auto LocalLights = std::ranges::find_if(ForwardBindings, [](const auto& Binding) {
		return Binding.Name == "LocalLights";
	});
	ASSERT_NE(LocalLights, ForwardBindings.end());
	EXPECT_EQ(LocalLights->Type, Durin::ERHIBindingType::StorageBuffer);
	EXPECT_EQ(FindCompiledMaterialStage(*Compiled, "GeometryFragmentMain").Reflection.ResourceBindings.size(), 14u);
	EXPECT_TRUE(FindCompiledMaterialStage(*Compiled, "ShadowFragmentMain").Reflection.ResourceBindings.empty());

	Durin::MIR::FCompilerInput InvalidInput = Input;
	InvalidInput.Environment.Target.SettingsDigest.HashLow ^= 1;
	std::vector<Durin::FMaterialProgramDiagnostic> Diagnostics;
	EXPECT_FALSE(Durin::Testing::CompileMaterial(InvalidInput, &Diagnostics));
	EXPECT_FALSE(Diagnostics.empty());
}

TEST(FMaterialProgramCompilerTests, DirectIRNormalizationPrunesDeadCodeAndRemapsSourcesDeterministically)
{
	using namespace Durin;
	MIR::FCompilerInput Input;
	Input.Environment = MakeSyntheticMaterialCompilerInput().Environment;
	InitializeSurfaceRootSemantics(Input.IR);
	Input.IR.Nodes = {
		{.Instruction = MIR::FConstant{FMaterialProgramLiteral{.25f}}, .ResultType = EMaterialProgramValueType::Float},
		{.Instruction = MIR::FConstant{FMaterialProgramLiteral{.5f}}, .ResultType = EMaterialProgramValueType::Float},
		{.Instruction = MIR::FOperator{MIR::EOperator::Add}, .ResultType = EMaterialProgramValueType::Float, .Inputs = {0, 1}},
		{.Instruction = MIR::EComposite::Splat3, .ResultType = EMaterialProgramValueType::Float3, .Inputs = {2}},
		{.Instruction = MIR::FConstant{FMaterialProgramLiteral{9.f}}, .ResultType = EMaterialProgramValueType::Float}};
	Input.IR.GetAttribute(EMaterialProperty::MP_BaseColor).bExpression = true;
	Input.IR.GetAttribute(EMaterialProperty::MP_BaseColor).ExpressionIndex = 3;
	Input.Sources = {{.ExpressionIndex = 0, .NodeId = {1, 0, 0, 1}}, {.ExpressionIndex = 1, .NodeId = {1, 0, 0, 2}},
		{.ExpressionIndex = 4, .NodeId = {1, 0, 0, 3}}};
	for (uint32 Index = 0; Index < 40; ++Index) Input.Parameters.push_back({std::format("texture{}", Index), EMaterialParameterType::Texture});
	const auto Baseline = PrepareMaterialProgram(Input);
	ASSERT_TRUE(Baseline);
	EXPECT_EQ(Baseline.IR.Nodes.size(), 4u);
	EXPECT_EQ(Baseline.Sources.size(), 2u);
	EXPECT_TRUE(Baseline.ActiveParameters.empty());
	std::swap(Input.IR.Nodes[0], Input.IR.Nodes[1]);
	Input.IR.Nodes[2].Inputs = {1, 0};
	Input.Sources[0].ExpressionIndex = 1; Input.Sources[1].ExpressionIndex = 0;
	Input.IR.GetAttribute(EMaterialProperty::MP_BaseColor).Literal = {42, 43, 44};
	std::get<MIR::FConstant>(Input.IR.Nodes[0].Instruction).Literal.W = 88;
	std::get<MIR::FConstant>(Input.IR.Nodes[4].Instruction).Literal.X = 99;
	const auto Reordered = PrepareMaterialProgram(Input);
	ASSERT_TRUE(Reordered);
	EXPECT_EQ(Reordered.Identity, Baseline.Identity);
	EXPECT_EQ(Reordered.IR, Baseline.IR);
	EXPECT_EQ(Reordered.CanonicalBytes, Baseline.CanonicalBytes);
	for (const auto& Source : Baseline.Sources)
	{
		const auto Found = std::ranges::find(Reordered.Sources, Source.NodeId, &MIR::FSource::NodeId);
		ASSERT_NE(Found, Reordered.Sources.end()); EXPECT_EQ(Found->ExpressionIndex, Source.ExpressionIndex);
	}
	Input.IR.Nodes[4].Instruction = MIR::FConstant{FMaterialProgramLiteral{std::numeric_limits<float>::quiet_NaN()}};
	EXPECT_FALSE(PrepareMaterialProgram(Input));
}

TEST(FMaterialProgramCompilerTests, DetachedIRRejectsMalformedInputsWithoutAuthoredGraphReconstruction)
{
	using namespace Durin;
	const auto Layout = CompileMaterialLayout({});
	ASSERT_TRUE(Layout);
	MIR::FModule IR;
	InitializeSurfaceRootSemantics(IR);
	IR.Nodes.push_back({.Instruction = MIR::FConstant{FMaterialProgramLiteral{.25f}},
		.ResultType = EMaterialProgramValueType::Float});
	IR.Nodes.push_back({.Instruction = MIR::FOperator{MIR::EOperator::Saturate},
		.ResultType = EMaterialProgramValueType::Float, .Inputs = {0}});
	IR.GetAttribute(EMaterialProperty::MP_Roughness).bExpression = true;
	IR.GetAttribute(EMaterialProperty::MP_Roughness).ExpressionIndex = 1;
	ASSERT_TRUE(GenerateMaterialProgramSlang(IR, Layout.Layout));
	const auto Good = IR;
	const auto Reject = [&] {
		const auto Result = GenerateMaterialProgramSlang(IR, Layout.Layout);
		EXPECT_FALSE(Result);
		EXPECT_TRUE(Result.Source.empty());
		EXPECT_FALSE(Result.Diagnostics.empty());
		IR = Good;
	};
	IR.Nodes[1].Inputs = {1}; Reject();
	IR.Nodes[1].Inputs = {0xffffffffu}; Reject();
	IR.Nodes[1].Inputs.clear(); Reject();
	IR.Nodes[1].Instruction = MIR::EAuthoring::TextureCoordinates; Reject();
	IR.Nodes[0].Instruction = std::monostate{}; Reject();
	IR.Nodes[1].Instruction = std::monostate{}; Reject();
	IR.Nodes[0].ResultType = EMaterialProgramValueType::Float2; Reject();
	IR.Nodes[0].Instruction = MIR::FConstant{FMaterialProgramLiteral{std::numeric_limits<float>::infinity()}}; Reject();
	IR.Nodes[0].Instruction = MIR::FParameter{MIR::EParameter::Parameter, std::string("invalid")}; Reject();
	IR.Nodes[1].Instruction = MIR::FSwizzle{1, {1}}; Reject();
	for (uint32 Index = 2; Index <= MaterialProgramMaxDepth; ++Index)
		IR.Nodes.push_back({.Instruction = MIR::FOperator{MIR::EOperator::Saturate},
			.ResultType = EMaterialProgramValueType::Float, .Inputs = {Index - 1}});
	Reject();
	IR.GetAttribute(EMaterialProperty::MP_Metallic).Literal.X = std::numeric_limits<float>::quiet_NaN(); Reject();
	IR.Nodes.push_back({.Instruction = MIR::FConstant{FMaterialProgramLiteral{}},
		.ResultType = EMaterialProgramValueType::Float3});
	for (uint32 Index = 0; Index < MaterialFunctionMaxExpandedLinks / 8; ++Index)
		IR.Nodes.push_back({.Instruction = MIR::FMakeMaterialAttributes{},
			.ResultType = EMaterialProgramValueType::MaterialAttributes, .Inputs = {2, 2, 0, 0, 0, 2, 0, 0}});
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
	ASSERT_NE(Durin::GetMaterialBuildVersion(), uint64{0});
	for (int Mutation = 0; Mutation < 2; ++Mutation)
	{
		auto Input = Baseline;
		if (Mutation == 0) Input.Environment.BuilderVersion ^= uint64{1} << 48;
		else Input.Environment.AdapterVersion++;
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
	auto Add = [&](MIR::FInstruction Opcode, EMaterialProgramValueType Type,
		std::string Parameter, std::vector<uint32> Links = {}) {
		MIR::FNode Node{.Instruction = Opcode, .ResultType = Type, .Inputs = std::move(Links)};
		if (!Parameter.empty()) std::get<MIR::FParameter>(Node.Instruction).Name = std::move(Parameter);
		ResolveNodeSemantics(Input.IR, Node);
		const auto Index = static_cast<uint32>(Input.IR.Nodes.size());
		Input.IR.Nodes.push_back(std::move(Node));
		return Index;
	};
	const auto TintValue = Add(MIR::FInstruction{MIR::FParameter{MIR::EParameter::Parameter, {}}}, EMaterialProgramValueType::Float4, Tint);
	const auto UVParameter = Add(MIR::FInstruction{MIR::FParameter{MIR::EParameter::Parameter, {}}}, EMaterialProgramValueType::Float4, UV);
	const auto UVValue = Add(MIR::FInstruction{MIR::FSwizzle{}}, EMaterialProgramValueType::Float2, {}, {UVParameter});
	Input.IR.Nodes.back().Instruction = MIR::FSwizzle{2, {0, 1}};
	const auto TextureValue = Add(MIR::FInstruction{MIR::FParameter{MIR::EParameter::TextureParameter, {}}}, EMaterialProgramValueType::Texture2D, Texture);
	const auto Sample = Add(MIR::FInstruction{MIR::FTextureRead{EMaterialTextureReadMode::Implicit, MIR::ETexture::TextureSample2D, false}}, EMaterialProgramValueType::Float4, {}, {TextureValue, UVValue});
	const auto Product = Add(MIR::FInstruction{MIR::FOperator{MIR::EOperator::Multiply}}, EMaterialProgramValueType::Float4, {}, {TintValue, Sample});
	Input.IR.GetAttribute(EMaterialProperty::MP_BaseColor).bExpression = true;
	Input.IR.GetAttribute(EMaterialProperty::MP_BaseColor).ExpressionIndex = Add(MIR::FInstruction{MIR::FSwizzle{}}, EMaterialProgramValueType::Float3, {}, {Product});
	Input.IR.Nodes.back().Instruction = MIR::FSwizzle{3, {0, 1, 2}};
	Input.IR.GetAttribute(EMaterialProperty::MP_OpacityMask).bExpression = true;
	Input.IR.GetAttribute(EMaterialProperty::MP_OpacityMask).ExpressionIndex = Add(MIR::FInstruction{MIR::FParameter{MIR::EParameter::Parameter, {}}}, EMaterialProgramValueType::Float, Amount);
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
		EXPECT_FALSE(std::ranges::any_of(FindCompiledMaterialStage(*Compiled, Name).Reflection.ResourceBindings,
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
		if (Mutation == 9) Map->PassContractVersion = MaterialProgramFormatVersion - 1;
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
	ReorderIndependentMaterialIRNodes(Input);
	std::ranges::reverse(Input.Parameters);
	const auto Reordered = PrepareMaterialProgram(Input);
	ASSERT_TRUE(Reordered);
	EXPECT_EQ(Reordered.Identity, Compiled->ShaderMapId);
	EXPECT_EQ(Reordered.Layout, Compiled->GetUniformExpressionSet().Layout);
	auto InvalidIR = Compiled->TranslationData->IR;
	InvalidIR.Nodes.front().Inputs = {0xffffffffu};
	EXPECT_FALSE(GenerateMaterialProgramSlang(InvalidIR, Compiled->GetUniformExpressionSet().Layout));

	Input.IR = MakeDefaultMaterialCompilerIR();
	Input.Parameters.clear();
	Input.StaticProperties = {.ShadingModel = EMaterialShadingModel::Unlit};
	const auto ResourceFree = Testing::CompileMaterial(Input);
	ASSERT_TRUE(ResourceFree);
	EXPECT_TRUE(ResourceFree->GetUniformExpressionSet().Layout.Fields.empty());
	for (const auto& Stage : ResourceFree->CompiledShaders)
	{
		if (Stage.SourceEntryPoint == "HitProxyFragmentMain")
		{
			ASSERT_EQ(Stage.Reflection.ResourceBindings.size(), 1u);
			EXPECT_EQ(Stage.Reflection.ResourceBindings.front().Name, "HitProxy");
		}
		else if (Stage.Frequency == EShaderFrequency::Fragment) EXPECT_TRUE(Stage.Reflection.ResourceBindings.empty()) << Stage.SourceEntryPoint;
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
	auto Add = [&](MIR::FInstruction Op, EMaterialProgramValueType Type,
		std::vector<uint32> Links = {}, std::string Parameter = {}, FMaterialProgramLiteral Literal = {}) {
		MIR::FNode Node{.Instruction = Op, .ResultType = Type, .Inputs = std::move(Links)};
		if (MIR::Matches(Op, MIR::FConstant{})) Node.Instruction = MIR::FConstant{Literal};
		else if (!Parameter.empty()) std::get<MIR::FParameter>(Node.Instruction).Name = std::move(Parameter);
		ResolveNodeSemantics(Input.IR, Node);
		const auto Index = static_cast<uint32>(Input.IR.Nodes.size());
		Input.IR.Nodes.push_back(std::move(Node));
		return Index;
	};
	const auto ChannelValue = Add(MIR::FInstruction{MIR::FParameter{MIR::EParameter::Parameter, {}}}, EMaterialProgramValueType::Float, {}, Channel);
	const auto AngleValue = Add(MIR::FInstruction{MIR::FParameter{MIR::EParameter::Parameter, {}}}, EMaterialProgramValueType::Float, {}, Angle);
	const auto UV = Add(MIR::FInstruction{MIR::EExternal::UVChannel}, EMaterialProgramValueType::Float2, {ChannelValue});
	const auto Sin = Add(MIR::FInstruction{MIR::FOperator{MIR::EOperator::Sine}}, EMaterialProgramValueType::Float, {AngleValue});
	const auto Cos = Add(MIR::FInstruction{MIR::FOperator{MIR::EOperator::Cosine}}, EMaterialProgramValueType::Float, {AngleValue});
	const auto Factor = Add(MIR::FInstruction{MIR::EComposite::MakeFloat2}, EMaterialProgramValueType::Float2, {Sin, Cos});
	const auto Product = Add(MIR::FInstruction{MIR::FOperator{MIR::EOperator::Multiply}}, EMaterialProgramValueType::Float2, {UV, Factor});
	const auto X = Add(MIR::FInstruction{MIR::FSwizzle{}}, EMaterialProgramValueType::Float, {Product});
	Input.IR.Nodes[X].Instruction = MIR::FSwizzle{1, {0}};
	const auto Color = Add(MIR::FInstruction{MIR::EComposite::MakeFloat3}, EMaterialProgramValueType::Float3, {X, Sin, Cos});
	const auto Normal = Add(MIR::FInstruction{MIR::FConstant{}}, EMaterialProgramValueType::Float3, {}, {}, {0, 0, 1, 0});
	const auto Zero = Add(MIR::FInstruction{MIR::FConstant{}}, EMaterialProgramValueType::Float);
	const auto One = Add(MIR::FInstruction{MIR::FConstant{}}, EMaterialProgramValueType::Float, {}, {}, {1, 0, 0, 0});
	const auto WPO = Add(MIR::FInstruction{MIR::FConstant{}}, EMaterialProgramValueType::Float3);
	const auto Specular = Add(MIR::FInstruction{MIR::FConstant{}}, EMaterialProgramValueType::Float, {}, {}, {.5f});
	const auto CoatRoughness = Add(MIR::FInstruction{MIR::FConstant{}}, EMaterialProgramValueType::Float, {}, {}, {.1f});
	Input.IR.bAggregateAttributes = true;
	Input.IR.AggregateAttributesIndex = Add(MIR::FInstruction{MIR::FMakeMaterialAttributes{}}, EMaterialProgramValueType::MaterialAttributes,
		{Color, Normal, Zero, One, One, Color, One, One, WPO, Specular, One, CoatRoughness, One});
	const auto Unlowered = GenerateMaterialProgramSlang(Input.IR);
	EXPECT_FALSE(Unlowered);
	EXPECT_TRUE(Unlowered.Source.empty());
	ASSERT_FALSE(Unlowered.Diagnostics.empty());
	EXPECT_NE(Unlowered.Diagnostics.front().Message.find("normalize aggregate attributes first"), std::string::npos);
	const auto Normalized = PrepareMaterialProgram(Input);
	ASSERT_TRUE(Normalized);
	EXPECT_EQ(Normalized.Layout.Fields.size(), 2u);
	EXPECT_EQ(Normalized.Layout.ResourceFieldCount, 0u);
	const auto Source = GenerateMaterialProgramSlang(Normalized.IR, Normalized.Layout);
	ASSERT_TRUE(Source);
	EXPECT_NE(Source.Source.find("SelectAuthoredUV(input,"), std::string::npos);
	EXPECT_EQ(Source.Source.find("MakeAuthoredSurface"), std::string::npos);
	Input.IR.Nodes.back().Inputs.pop_back();
	EXPECT_FALSE(PrepareMaterialProgram(Input));
	Input.IR.Nodes.back().Inputs.push_back(One);
	Input.IR.Nodes[2].Inputs[0] = Color;
	EXPECT_FALSE(PrepareMaterialProgram(Input));
}

TEST(FMaterialProgramSchemaTests, InvalidTypedInstructionDoesNotMutateInput)
{
	using namespace Durin;
	auto Input = MakeSyntheticMaterialCompilerInput();
	ASSERT_FALSE(Input.IR.Nodes.empty());
	Input.IR.Nodes.front().Instruction = MIR::FOperator{static_cast<MIR::EOperator>(255)};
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
	const auto Normalized = PrepareMaterialProgram(Input);
	ASSERT_TRUE(Normalized);
	const auto Source = GenerateMaterialProgramSlang(Normalized.IR, Normalized.Layout);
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
		const auto Uniform = std::ranges::find(Stage.Reflection.ResourceBindings, "MaterialView",
			&FShaderResourceBinding::Name);
		ASSERT_NE(Uniform, Stage.Reflection.ResourceBindings.end()) << Stage.SourceEntryPoint;
		EXPECT_EQ(Uniform->Type, ERHIBindingType::UniformBuffer);
	}

	EXPECT_FALSE(GetMaterialProgramNodeSignature(MIR::FInstruction{MIR::EExternal::WorldPosition}, EMaterialProgramValueType::Float4));
	EXPECT_FALSE(GetMaterialProgramNodeSignature(MIR::FInstruction{MIR::EExternal::Time}, EMaterialProgramValueType::Float3));
}

TEST(FMaterialProgramNormalizationTests, PackedAndIndividualInputsSharePropertyActivation)
{
	using namespace Durin;
	auto Individual = MakeSyntheticMaterialCompilerInput();
	const std::array ExtendedValues{
		std::pair{EMaterialProperty::MP_Specular, FMaterialProgramLiteral{.25f}},
		std::pair{EMaterialProperty::MP_ClearCoat, FMaterialProgramLiteral{.75f}},
		std::pair{EMaterialProperty::MP_ClearCoatRoughness, FMaterialProgramLiteral{.33f}},
		std::pair{EMaterialProperty::MP_WorldPositionOffset, FMaterialProgramLiteral{.1f, .2f, .3f}}};
	for (const auto& [Property, Value] : ExtendedValues)
	{
		auto& Root = Individual.IR.GetAttribute(Property);
		Root.bExpression = false;
		Root.Literal = Value;
	}
	auto Packed = Individual;
	std::vector<uint32> Attributes;
	for (const auto& Definition : FMaterialAttributeDefinitionMap::GetDefinitions())
	{
		const auto& Root = Packed.IR.GetAttribute(Definition.Property);
		if (Root.bExpression) Attributes.push_back(Root.ExpressionIndex);
		else
		{
			Attributes.push_back(static_cast<uint32>(Packed.IR.Nodes.size()));
			Packed.IR.Nodes.push_back({.Instruction = MIR::FConstant{Root.Literal},
				.ResultType = Root.Type, .LegalStages = EMaterialEvaluationStage::Both});
		}
	}
	Individual.IR.Nodes = Packed.IR.Nodes;
	for (size_t Index = 0; Index < Attributes.size(); ++Index)
	{
		Individual.IR.GetAttribute(FMaterialAttributeDefinitionMap::GetDefinitions()[Index].Property).bExpression = true;
		Individual.IR.GetAttribute(FMaterialAttributeDefinitionMap::GetDefinitions()[Index].Property).ExpressionIndex = Attributes[Index];
	}
	Packed.IR.bAggregateAttributes = true;
	Packed.IR.AggregateAttributesIndex = static_cast<uint32>(Packed.IR.Nodes.size());
	Packed.IR.Nodes.push_back({.Instruction = MIR::FMakeMaterialAttributes{},
		.ResultType = EMaterialProgramValueType::MaterialAttributes,
		.LegalStages = EMaterialEvaluationStage::Both, .Inputs = Attributes});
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
			EXPECT_FALSE(A.IR.bAggregateAttributes); EXPECT_FALSE(B.IR.bAggregateAttributes);
			for (size_t Index = 0; Index < FMaterialAttributeDefinitionMap::GetDefinitions().size(); ++Index)
			{
				const bool bActive = IsMaterialSurfaceOutputActive(FMaterialAttributeDefinitionMap::GetDefinitions()[Index].Property, Individual.StaticProperties);
				if (!bActive)
				{
					EXPECT_FALSE(A.IR.GetAttribute(FMaterialAttributeDefinitionMap::GetDefinitions()[Index].Property).bExpression);
					EXPECT_FALSE(B.IR.GetAttribute(FMaterialAttributeDefinitionMap::GetDefinitions()[Index].Property).bExpression);
				}
			}
			// Every inactive property's exclusive source is absent in both normalized graphs.
			EXPECT_EQ(A.IR.Nodes.size(), B.IR.Nodes.size());
			FByteBuffer BytesA, BytesB;
			std::expected<void, std::string> Error;
			ASSERT_TRUE((Error = MIR::EncodeCanonical(A.IR, BytesA)));
			ASSERT_TRUE((Error = MIR::EncodeCanonical(B.IR, BytesB)));
			EXPECT_EQ(BytesA, BytesB);
			const auto SourceA = GenerateMaterialProgramSlang(A.IR, A.Layout);
			const auto SourceB = GenerateMaterialProgramSlang(B.IR, B.Layout);
			ASSERT_TRUE(SourceA); ASSERT_TRUE(SourceB);
			EXPECT_EQ(SourceA.Source, SourceB.Source);
			for (const auto& [Property, Value] : ExtendedValues)
				if (IsMaterialSurfaceOutputActive(Property, Individual.StaticProperties))
				{
					const auto& Root = B.IR.GetAttribute(Property);
					EXPECT_EQ(Root.bExpression ? B.IR.Nodes[Root.ExpressionIndex].GetLiteral() : Root.Literal, Value);
				}
		}
}

TEST(FMaterialProgramCompilerTests, NormalizedValidationRejectsAuthoredOnlyOperationsIncludingDeadSelectors)
{
	using namespace Durin;

	using Type = EMaterialProgramValueType;
	MIR::FCompilerInput Base;
	Base.Environment = MakeSyntheticMaterialCompilerInput().Environment;
	InitializeSurfaceRootSemantics(Base.IR);
	Base.IR.Nodes.push_back({.Instruction = MIR::FConstant{FMaterialProgramLiteral{.5f}}, .ResultType = Type::Float});
	Base.IR.GetAttribute(EMaterialProperty::MP_Roughness).bExpression = true;
	Base.IR.GetAttribute(EMaterialProperty::MP_Roughness).ExpressionIndex = 0;
	ASSERT_TRUE(MIR::Validate(Base.IR, Base.Parameters));
	for (const auto Opcode : {MIR::FInstruction{MIR::EAuthoring::FunctionInput}, MIR::FInstruction{MIR::EAuthoring::FunctionOutput}, MIR::FInstruction{MIR::EAuthoring::FunctionCall},
		MIR::FInstruction{MIR::EAuthoring::TextureSampleParameter2D}, MIR::FInstruction{MIR::EAuthoring::TextureCoordinates}, MIR::FInstruction{MIR::EAuthoring::GetMaterialAttributes},
		MIR::FInstruction{MIR::EAuthoring::SetMaterialAttributes}, MIR::FInstruction{MIR::EAuthoring::AppendVector}, MIR::FInstruction{MIR::EAuthoring::StaticBool}, MIR::FInstruction{MIR::EAuthoring::StaticSwitch},
		MIR::FInstruction{MIR::EAuthoring::QualitySwitch}, MIR::FInstruction{MIR::EAuthoring::FeatureLevelSwitch}})
	{
		SCOPED_TRACE(Opcode.index());
		for (const bool Reachable : {false, true})
		{
			SCOPED_TRACE(Reachable);
			auto Input = Base;
			const auto ResultType = MIR::Matches(Opcode, MIR::EAuthoring::StaticBool) ? Type::StaticBool : Type::Float;
			MIR::FNode Node{.Instruction = Opcode, .ResultType = ResultType};
			if (const auto Signature = GetMaterialProgramNodeSignature(Opcode, ResultType))
				Node.Inputs.assign(Signature->InputCount, 0);
			Input.IR.Nodes.push_back(std::move(Node));
			if (Reachable)
				Input.IR.GetAttribute(EMaterialProperty::MP_Roughness).ExpressionIndex = 1;
			const auto Validated = MIR::Validate(Input.IR, Input.Parameters);
			EXPECT_FALSE(Validated);
			EXPECT_FALSE(Validated.Diagnostics.empty());
			EXPECT_FALSE(GenerateMaterialProgramSlang(Input.IR));
			const auto Normalized = PrepareMaterialProgram(Input);
			EXPECT_FALSE(Normalized);
			EXPECT_TRUE(Normalized.IR.Nodes.empty());
			EXPECT_TRUE(Normalized.CanonicalBytes.empty());
		}
	}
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
		const auto Add = [&](MIR::FNode Node) {
			ResolveNodeSemantics(Input.IR, Node);
			const auto Index = uint32(Input.IR.Nodes.size());
			Input.IR.Nodes.push_back(std::move(Node));
			return Index;
		};
		const auto Texture = Add({.Instruction = MIR::FParameter{MIR::EParameter::TextureParameter, TextureId}, .ResultType = Cube ? Type::TextureCube : Type::Texture2D});
		const auto UV = Add({.Instruction = MIR::FConstant{FMaterialProgramLiteral{1.f,.25f,.75f}}, .ResultType = Cube ? Type::Float3 : Type::Float2});
		std::vector<uint32> Operands{Texture, UV};
		if (ReadMode == Mode::Level || ReadMode == Mode::Bias)
			Operands.push_back(Add({.Instruction = MIR::FConstant{FMaterialProgramLiteral{1}}, .ResultType = Type::Float}));
		if (ReadMode == Mode::Grad) { Operands.push_back(UV); Operands.push_back(UV); }
		const auto Sample = Add({.Instruction = MIR::FTextureRead{ReadMode, Cube ? MIR::ETexture::TextureSampleCube : MIR::ETexture::TextureSample2D}, .ResultType = Type::Float4,
			.Inputs = Operands});
		const auto RGB = Add({.Instruction = MIR::FSwizzle{3, {0,1,2}}, .ResultType = Type::Float3, .Inputs = {Sample}});
		auto& Emissive = Input.IR.GetAttribute(EMaterialProperty::MP_EmissiveColor);
		Emissive.bExpression = true; Emissive.ExpressionIndex = RGB;
		const auto Normalized = PrepareMaterialProgram(Input);
		ASSERT_TRUE(Normalized);
		EXPECT_TRUE(Identities.insert(Normalized.Identity.Digest).second);

		const auto Compiled = Testing::CompileMaterial(Input);
		ASSERT_TRUE(Compiled);
		for (const auto& Shader : Compiled->CompiledShaders)
		{
			const bool PixelSurface = Shader.SourceEntryPoint == "FragmentMain" || Shader.SourceEntryPoint == "GeometryFragmentMain";
			EXPECT_EQ(std::ranges::contains(Shader.Reflection.ResourceBindings, "MaterialTexture0", &FShaderResourceBinding::Name), PixelSurface);
		}
		Input.IR.GetAttribute(EMaterialProperty::MP_WorldPositionOffset).bExpression = true;
		Input.IR.GetAttribute(EMaterialProperty::MP_WorldPositionOffset).ExpressionIndex = RGB;
		const auto Vertex = PrepareMaterialProgram(Input);
		EXPECT_EQ(bool(Vertex), ReadMode == Mode::Level);
		if (ReadMode == Mode::Level)
		{
			const auto VertexCompiled = Testing::CompileMaterial(Input);
			ASSERT_TRUE(VertexCompiled);
			for (const auto& Shader : VertexCompiled->CompiledShaders)
				if (Shader.Frequency == EShaderFrequency::Vertex)
					EXPECT_TRUE(std::ranges::contains(Shader.Reflection.ResourceBindings, "MaterialTexture0", &FShaderResourceBinding::Name));
		}
		std::get<MIR::FTextureRead>(Input.IR.Nodes[Sample].Instruction).Mode = static_cast<Mode>(255);
		EXPECT_FALSE(PrepareMaterialProgram(Input));
	}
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
		const auto Add = [&](MIR::FNode Node) { ResolveNodeSemantics(Input.IR, Node); const auto I = uint32(Input.IR.Nodes.size()); Input.IR.Nodes.push_back(Node); return I; };
		const auto UV = Add({.Instruction = MIR::EExternal::ScreenPosition, .ResultType = Type::Float2});
		const auto Read = Add({.Instruction = MIR::FSceneTextureRead{Depth ? EMaterialSceneTextureId::SceneDepth : EMaterialSceneTextureId::PostProcessInput0,
				Depth ? EMaterialSceneTextureFilter::Point : EMaterialSceneTextureFilter::Linear, Depth ? MIR::ESceneTexture::SceneDepth : MIR::ESceneTexture::SceneTexture}, .ResultType = Depth ? Type::Float3 : Type::Float4,
			.Inputs = {UV}});
		const auto Color = Depth ? Read : Add({.Instruction = MIR::FSwizzle{3, {0,1,2}}, .ResultType = Type::Float3, .Inputs = {Read}});
		auto& Root = Input.IR.GetAttribute(EMaterialProperty::MP_EmissiveColor); Root.bExpression = true; Root.ExpressionIndex = Color;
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
		EXPECT_EQ(Map.CompiledShaders.front().SourceEntryPoint, "PostProcessMaterialMain");
		const auto& Bindings = Map.CompiledShaders.front().Reflection.ResourceBindings;
		EXPECT_TRUE(std::ranges::contains(Bindings, "PostProcessInput0", &FShaderResourceBinding::Name));
		EXPECT_EQ(std::ranges::contains(Bindings, "MaterialSceneDepth", &FShaderResourceBinding::Name), Depth);
		EXPECT_FALSE(std::ranges::contains(Bindings, "MaterialPrimitive", &FShaderResourceBinding::Name));
		Input.IR.Domain = EMaterialDomain::Surface; EXPECT_FALSE(MIR::Normalize(Input));
        Input.IR.GetAttribute(EMaterialProperty::MP_EmissiveColor).bExpression = false;
        auto& Inactive = Input.IR.GetAttribute(EMaterialProperty::MP_BaseColor); Inactive.bExpression = true; Inactive.ExpressionIndex = Color;
        EXPECT_TRUE(MIR::Normalize(Input)); // Unlit Surface does not execute BaseColor.
        Inactive.bExpression = false; Input.IR.GetAttribute(EMaterialProperty::MP_EmissiveColor).bExpression = true;
		Input.IR.Domain = EMaterialDomain::PostProcess;
		auto& SceneRead = std::get<MIR::FSceneTextureRead>(Input.IR.Nodes[Read].Instruction);
		SceneRead.SceneTextureId = EMaterialSceneTextureId::SceneDepth;
		SceneRead.Filter = EMaterialSceneTextureFilter::Linear;
		EXPECT_FALSE(MIR::Normalize(Input));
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
    Input.IR.GetAttribute(EMaterialProperty::MP_Specular).Literal = {0.f};
    const auto NonDefault = Testing::CompileMaterial(Input); ASSERT_TRUE(NonDefault);
    EXPECT_NE(Durin::GenerateMaterialProgramSlang(*NonDefault).Source.find("#define DURIN_MATERIAL_AUTHORED_SPECULAR 1"),std::string::npos);
    EXPECT_EQ(FindGBuffer(Baseline).Shader.OutputLayout, FindGBuffer(NonDefault).Shader.OutputLayout);
    EXPECT_NE(Baseline->ShaderMapId,NonDefault->ShaderMapId);
    Input.IR.GetAttribute(EMaterialProperty::MP_Specular).Literal = {.5f};
    const std::string Id = "specular";
    Input.Parameters = {{Id, EMaterialParameterType::Scalar}};
    Input.IR.Nodes.push_back({.Instruction = MIR::FParameter{MIR::EParameter::Parameter, Id}, .ResultType = EMaterialProgramValueType::Float});
    auto& Specular = Input.IR.GetAttribute(EMaterialProperty::MP_Specular);
    Specular.bExpression = true; Specular.ExpressionIndex = uint32(Input.IR.Nodes.size()-1);
    const auto Dynamic = Testing::CompileMaterial(Input); ASSERT_TRUE(Dynamic);
    EXPECT_NE(Durin::GenerateMaterialProgramSlang(*Dynamic).Source.find("#define DURIN_MATERIAL_AUTHORED_SPECULAR 1"),std::string::npos);
    EXPECT_EQ(Dynamic->GetUniformExpressionSet().Layout.Fields.size(), Baseline->GetUniformExpressionSet().Layout.Fields.size()+1);
    for (const auto& Entry : Dynamic->GetCompilationOutput().Entries)
        EXPECT_EQ(std::ranges::contains(Entry.Requirements.ParameterIDs,Id), Entry.Shader.ShaderType == "FSurfaceFragmentShader" || Entry.Shader.ShaderType == "FGBufferFragmentShader");
    Input.StaticProperties.ShadingModel = EMaterialShadingModel::Unlit;
    const auto Inactive = Testing::CompileMaterial(Input); ASSERT_TRUE(Inactive);
    EXPECT_TRUE(Inactive->GetUniformExpressionSet().Layout.Fields.empty());
    Input.StaticProperties.ShadingModel = EMaterialShadingModel::DefaultLit;
    Input.IR.Nodes[Specular.ExpressionIndex] = {.Instruction = MIR::FConstant{FMaterialProgramLiteral{.5f}},.ResultType = EMaterialProgramValueType::Float};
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
		Input.IR.Nodes.push_back({.Instruction = MIR::FParameter{MIR::EParameter::Parameter, Id}, .ResultType = EMaterialProgramValueType::Float});
		auto& Root = Input.IR.GetAttribute(Property);
		Root.bExpression = true;
		Root.ExpressionIndex = uint32(Input.IR.Nodes.size() - 1);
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
	const auto Add = [&](MIR::FNode Node) {
		ResolveNodeSemantics(Input.IR, Node);
		Input.IR.Nodes.push_back(std::move(Node));
		return uint32(Input.IR.Nodes.size() - 1);
	};
	const auto Object = Add({.Instruction = MIR::EExternal::ObjectPosition, .ResultType = Type::Float3});
	const auto Camera = Add({.Instruction = MIR::EExternal::CameraPosition, .ResultType = Type::Float3});
	auto& Phase = Input.IR.GetCustomOutput(SingleLayerWater::PhaseG);
	Phase.ExpressionIndex = Add({.Instruction = MIR::FOperator{MIR::EOperator::Distance}, .Inputs = {Object, Camera}});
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
	EXPECT_FALSE(Water->GetOutput(0));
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
	ASSERT_TRUE(Material->SetMaterialExpressions(Expressions, Outputs));
	const auto ColorOnly = SnapshotMaterialCompilerInput(*Material, Environment);
	ASSERT_FALSE(ColorOnly);
	EXPECT_NE(FormatMaterialProgramDiagnostics(ColorOnly.Diagnostics).find("No inputs to Single Layer Water Material."), std::string::npos);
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
		EXPECT_EQ(IR.CustomOutputRoots.size(), 4u);
		EXPECT_FALSE(std::ranges::contains(IR.AttributeRoots, SingleLayerWater::Absorption, &MIR::FModule::FAttributeRoot::AttributeID));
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
	EXPECT_TRUE(ShadowTranslation.TranslationData->IR.GetCustomOutput(SingleLayerWater::Absorption).bExpression);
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
		static_cast<FShaderCode&>(*Job.MaterialStage) = std::move(Output.CompiledShaders.front());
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
    const auto Admitted = Compiled->TryGetShaders(Admission, Descriptor->VertexFactory(), RuntimeMap);
    ASSERT_TRUE(Admitted) << Admitted.error();
    auto BadLayout = std::make_shared<FMaterialShaderMap>(Map);
    BadLayout->CompilationOutput.UniformExpressionSet.Layout.Identity.Id = FGuid{};
    EXPECT_FALSE(ValidateMaterialShaderMap(*BadLayout));
    for (uint32 Mutation = 0; Mutation < 17; ++Mutation)
    {
        SCOPED_TRACE(Mutation);
        auto Artifact = std::make_shared<FMaterialShaderMap>(Map);
        auto& Reflected = Artifact->CompiledShaders[Slot].Reflection.ResourceBindings;
        if (Mutation == 0) Artifact->CompilationOutput.Entries[Slot].Bindings.clear();
        if (Mutation == 1) Reflected.erase(Reflected.begin());
        if (Mutation == 2) Reflected.push_back(Reflected.front());
        if (Mutation == 3) Reflected.front().Type = Reflected.front().Type == ERHIBindingType::Sampler ? ERHIBindingType::Texture : ERHIBindingType::Sampler;
        if (Mutation == 4) Reflected.front().Name += "Undeclared";
        if (Mutation == 5) Reflected.front().ArraySize = 2;
        if (Mutation == 6) Reflected.front().BindingIndex = 65535;
        if (Mutation == 7) Artifact->CompilationOutput.Entries[Slot].Bindings.front().ResourceIndex++;
        if (Mutation == 8) Artifact->CompilationOutput.BindingSchemaVersion++;
        if (Mutation == 9) Artifact->CompilationOutput.Entries[Slot].ParameterSchemaIdentity.HashLow ^= 1;
        if (Mutation == 10) { auto Extra = Reflected.front(); Extra.BindingIndex = 60000; Extra.Name = "UndeclaredMaterialResource"; Reflected.push_back(Extra); }
        if (Mutation == 11) Artifact->CompilationOutput.Entries[Slot].Bindings.push_back(Artifact->CompilationOutput.Entries[Slot].Bindings.front());
        if (Mutation == 12) Artifact->CompilationOutput.Entries[Slot].ParameterMapIdentity.HashLow ^= 1;
        if (Mutation == 13) Reflected.front().ResourceShape = EShaderResourceShape::Texture3D;
        if (Mutation == 14) ++Reflected.front().ConstantBufferSize;
        if (Mutation == 15) {
            auto Uniform = std::ranges::find_if(Reflected, [](const auto& B) { return !B.ConstantMembers.empty(); });
            ASSERT_NE(Uniform, Reflected.end());
            ++Uniform->ConstantMembers.front().Offset;
        }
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
