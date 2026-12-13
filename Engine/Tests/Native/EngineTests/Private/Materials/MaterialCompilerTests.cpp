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
#include "DerivedDataRequestOwner.h"
#include "BuildServiceBackendPrivate.h"
#include "BuildCacheRecordPrivate.h"
#include "CacheDispatchPrivate.h"
#include "Shader/ShaderCompilingManager.h"
#include "Materials/MaterialCompilation.h"
#include "Materials/MaterialCompileTestSupport.h"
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
#include "NativeRHIBackendTestSupport.h"
#include "Components/StaticMeshComponent.h"
#include "Components/InstancedStaticMeshComponent.h"
#include "Shader/IShaderBuildModule.h"
#include "ShaderBuildTestSupport.h"

namespace Durin
{
	static_assert(!std::is_invocable_v<decltype(&FMaterialShaderMap::FindId), FMaterialCompileRequestKey>);
	// Ownership tests inspect source remapping and cache flags before per-resource binding.
	struct FMaterialCompileTestAccess
	{
		static auto Submit(std::shared_ptr<const MIR::FCompilerInput> Input, MaterialBuildPrivate::FMaterialProgramCompileOptions Options,
			std::function<void(MaterialBuildPrivate::FMaterialBuildResult)> Completion)
		{
			return FShaderCompilingManager::Get().Submit(std::move(Input), std::move(Options), std::move(Completion)).value();
		}
	};
}

namespace
{
	using namespace Durin;

	auto FindCompiledMaterialStage(const Durin::FMaterialShaderMap& Map, std::string_view Name) -> const Durin::FShaderCode&
	{
		return *std::ranges::find(Map.CompiledShaders, Name, &Durin::FShaderCode::SourceEntryPoint);
	}

}


TEST(FMaterialCompilerTests, TypedInstructionsUseVersion32CanonicalNodeBytes)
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
	// The v32 header and node records precede the material domain and roots.
	static constexpr std::string_view ExpectedPrefix =
		"447572696e4d6174657269616c50726f6772616d4952002000000007000000"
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

TEST(FMaterialCompilerTests, ValidationDoesNotEncodeCanonicalBytes)
{
	using namespace Durin;
	const auto Input = MakeSyntheticMaterialCompilerInput();
	size_t Encodes = 0;
	struct FClearHook
	{
		~FClearHook() { MaterialBuildPrivate::SetTranslationStepHookForTests({}); }
	} ClearHook;
	MaterialBuildPrivate::SetTranslationStepHookForTests([&](MaterialBuildPrivate::ETranslationStep Step) {
		if (Step == MaterialBuildPrivate::ETranslationStep::EncodeCanonicalIR) ++Encodes;
	});

	ASSERT_TRUE(MIR::Validate(Input.IR, Input.Parameters));
	EXPECT_EQ(Encodes, 0u);
	const auto Prepared = PrepareMaterialProgram(Input);
	ASSERT_TRUE(Prepared) << FormatMaterialProgramDiagnostics(Prepared.Diagnostics);
	EXPECT_EQ(Encodes, 1u);
	EXPECT_FALSE(Prepared.CanonicalBytes.empty());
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
	const auto Compiled = MIR::Compile(Input);
	ASSERT_TRUE(Compiled) << (Compiled.Diagnostics.empty() ? "Missing diagnostic" : Compiled.Diagnostics.front().Message);
	const auto& Map = Compiled.GetShaderMap();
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
		FMeshMaterialShaderMapCompileInput Request{
			.Identity = Contract.Shader.Material, .Target = Map.Target,
			.VertexFactoryType = Factory,
			.AcceptedMap = Compiled.ShaderMap, .bCreateRHIShaders = false};
		Request.ShaderTypes.AddShaderType(ShaderType, Contract.Shader.PermutationId);
		Request.CompileOptions.Target = VulkanShaderTarget;
		FMeshMaterialShaderMap Runtime;
		const auto Admitted = FMeshMaterialShaderMap::TryCompileSync(Request, Runtime);
		ASSERT_TRUE(Admitted) << Admitted.Error;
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
	const auto PreviousRootSelections = M15RequiredPropertiesCalls.load();
	const auto Translation = MaterialBuildPrivate::TranslateMaterialInput(Input);
	ASSERT_TRUE(Translation);
	EXPECT_EQ(M15RequiredPropertiesCalls.load() - PreviousRootSelections, 1u);
	ASSERT_EQ(Translation.RequiredEntries.size(), 2u);
	EXPECT_TRUE(std::ranges::contains(Translation.RequiredEntries, std::string("FM15TestVertexShader"), &FMaterialShaderVariant::ShaderType));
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
	const auto Compiled = MIR::Compile(Input);
	ASSERT_TRUE(Compiled) << (Compiled.Diagnostics.empty() ? "Missing diagnostic" : Compiled.Diagnostics.front().Message);
	const auto& Map = Compiled.GetShaderMap();
	const auto Entry = std::ranges::find_if(Map.GetCompilationOutput().Entries, [](const auto& E) { return E.Shader.ShaderType == "FM15TestVertexShader"; });
	ASSERT_NE(Entry, Map.GetCompilationOutput().Entries.end());
	ASSERT_TRUE(Entry->Mesh);
	EXPECT_EQ(Entry->Mesh->VertexFactoryType, "M15TestVertexFactory");
	const FShaderType* Type = &FM15TestVertexShader::StaticType();
	FMeshMaterialShaderMapCompileInput Admission{
		.Identity = Entry->Shader.Material, .Target = Map.Target,
		.VertexFactoryType = GetM15TestFactory(),
		.AcceptedMap = Compiled.ShaderMap, .bCreateRHIShaders = false};
	Admission.ShaderTypes.AddShaderType(Type, 37);
	Admission.CompileOptions.Target = VulkanShaderTarget;
	FMeshMaterialShaderMap Accepted;
	const auto Admitted = FMeshMaterialShaderMap::TryCompileSync(Admission, Accepted);
	ASSERT_TRUE(Admitted) << Admitted.Error;
    ASSERT_TRUE(Accepted);
    const auto* Runtime = TMaterialShaderRef<FM15TestVertexShader>(Accepted).GetShader();
    ASSERT_NE(Runtime, nullptr);
    const auto Offset = std::ranges::find(Runtime->GetParameterBindings(), std::string("M15Offset"), &FShaderParameterBinding::Name);
    ASSERT_NE(Offset, Runtime->GetParameterBindings().end());
    EXPECT_FALSE(std::ranges::contains(Runtime->GetParameterBindings(), std::string("M15Unused"), &FShaderParameterBinding::Name));
    auto Buffer = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create("VFExtension", 64, 16, EBufferUsageFlags::UniformBuffer));
    FM15TestVertexShader::FParameters Values;
    Values.M15Offset = {Buffer.GetReference(), 16, 16};
    const auto Submitted = ResolveShaderParameterResources(*FM15TestVertexShader::GetParametersMetadata(), std::span(&*Offset, 1), &Values);
    ASSERT_EQ(Submitted.size(), 1u);
    EXPECT_EQ(Submitted[0].Resource, Buffer.GetReference());
    EXPECT_EQ(Submitted[0].SetIndex, Offset->SetIndex); EXPECT_EQ(Submitted[0].BindingIndex, Offset->BindingIndex);
    EXPECT_EQ(Submitted[0].Offset, 16u);
	Admission.ShaderTypes = {};
	Admission.ShaderTypes.AddShaderType(Type, 38);
	EXPECT_FALSE(FMeshMaterialShaderMap::TryCompileSync(Admission, Accepted));
	EXPECT_FALSE(Accepted);
	Admission.ShaderTypes = {};
	Admission.ShaderTypes.AddShaderType(Type, 37);
	Admission.VertexFactoryType = nullptr;
	EXPECT_FALSE(FMeshMaterialShaderMap::TryCompileSync(Admission, Accepted));
	Admission.VertexFactoryType = GetM15TestFactory();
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
	EXPECT_FALSE(Map.FindShaderIndex(*Type, Local->VertexFactory(), Admission.ShaderTypes.GetPermutationId(EShaderFrequency::Vertex)));
	Admission.Identity.ProgramIdentity.Digest.HashLow ^= 1;
	EXPECT_FALSE(FMeshMaterialShaderMap::TryCompileSync(Admission, Accepted));
	Input.Environment.Quality = EMaterialQualityLevel::High;
	EXPECT_FALSE(std::ranges::contains(SelectMaterialShaderEntries(Input.StaticProperties, true, Input.IR.Domain, &Input.Environment), std::string("FM15TestVertexShader"), &FMaterialShaderVariant::ShaderType));
	Input.Environment.Quality = EMaterialQualityLevel::Low;
	Input.StaticProperties.GeometryUsage = 9;
	const auto SameEntry = MIR::Compile(Input);
	ASSERT_TRUE(SameEntry) << (SameEntry.Diagnostics.empty() ? "Missing diagnostic" : SameEntry.Diagnostics.front().Message);
	EXPECT_EQ(std::ranges::count(SameEntry.GetShaderMap().CompiledShaders, std::string("VertexMain"), &FShaderCode::SourceEntryPoint), 2);
	const auto& Both = SameEntry.GetShaderMap();
	Admission.Identity = std::ranges::find_if(Both.CompilationOutput.Entries, [](const auto& E) { return E.Shader.ShaderType == "FM15TestVertexShader"; })->Shader.Material;
	Admission.AcceptedMap = SameEntry.ShaderMap;
	EXPECT_TRUE(FMeshMaterialShaderMap::TryCompileSync(Admission, Accepted));
	auto Swapped = Both.CompiledShaders;
	std::swap(Swapped[0], Swapped[2]);
	EXPECT_FALSE(ValidateMaterialCompilationOutput(Both.GetCompilationOutput(), Both.ShaderMapId, Both.Target, Swapped));
}

TEST(FMaterialShaderStageTests, UnrelatedPixelViewReadsDoNotMakeCoverageOrVertexEntriesViewDependent)
{
	using namespace Durin;
	MIR::FCompilerInput Input{.IR = MakeDefaultMaterialCompilerIR()};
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
	MIR::FCompilerInput Input{.IR = MakeDefaultMaterialCompilerIR()};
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
	InitializeDObjectSystem();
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
	const auto Original = Component->GetRenderInstances();
	ASSERT_TRUE(Component->SetInstanceCustomData(22, 3, Values));
	EXPECT_EQ((*Original)[1].CustomData.Values[3], 0.f);
	EXPECT_EQ((*Component->GetRenderInstances())[1].CustomData.Values[3], 1.f);
	Instances[0].Id = 22;
	const auto Accepted = Component->GetRenderInstances();
	EXPECT_FALSE(Component->SetRenderInstances(Instances));
	EXPECT_EQ(Component->GetRenderInstances(), Accepted);
	Instances = {(*Accepted)[1], (*Accepted)[0]};
	ASSERT_TRUE(Component->SetRenderInstances(Instances));
	ASSERT_TRUE(Component->RemoveRenderInstance(11));
	EXPECT_EQ(Component->GetRenderInstances()->front().Id, 22u);
	EXPECT_EQ(Component->GetRenderInstances()->front().CustomData.Values[3], 1.f);
	EXPECT_FALSE(Component->SetInstanceCustomData(11, 0, Values));
	Instances[0].LocalToPrimitive = FMatrix(0.0);
	EXPECT_FALSE(Component->SetRenderInstances(Instances));
	Instances[0].LocalToPrimitive = FMatrix(1.0);
	Instances[0].LocalToPrimitive[0][3] = 1.0;
	EXPECT_FALSE(Component->SetRenderInstances(Instances));
	ASSERT_TRUE(Component->SetRenderInstances({}));
	EXPECT_TRUE(Component->GetRenderInstances()->empty());
	Component->ClearRenderInstances();
	ASSERT_TRUE(Component->GetRenderInstances());
	EXPECT_TRUE(Component->GetRenderInstances()->empty());
}

TEST(FMaterialCustomDataTests, TypedCrossSlotReadsCompileWithoutMaterialParameters)
{
	using namespace Durin;
	InitializeDObjectSystem();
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

	const auto Compiled = MIR::Compile(Input);
	ASSERT_TRUE(Compiled) << (Compiled.Diagnostics.empty() ? "no diagnostic" : Compiled.Diagnostics.front().Message);
	EXPECT_EQ(Compiled.GetShaderMap().CompiledShaders.size(), GetDefaultMaterialShaderEntries().size());
	EXPECT_TRUE(Compiled.GetShaderMap().GetUniformExpressionSet().ActiveParameters.empty());
	EXPECT_NE(Durin::GenerateMaterialProgramSlang(Compiled.GetShaderMap()).Source.find("nointerpolation float4 customInstanceData"), std::string::npos);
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
	InitializeDObjectSystem();
	MIR::FCompilerInput Input{.IR = MakeDefaultMaterialCompilerIR()};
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
	Testing::FScopedRHIBackendOverride Backend("vulkan");
	InitializeDObjectSystem();
	MIR::FCompilerInput Input{.IR = MakeDefaultMaterialCompilerIR()};
	ASSERT_TRUE(BuildDefaultMaterialCompilerEnvironment(Input.Environment));
	const auto PreviousCache = FPaths::DerivedDataCacheDir();
	FPaths::SetDerivedDataCacheDirForTests((Testing::GetTestWorkDirectory() / "StageProducts").generic_string());
	FMaterialShaderMap::ClearCache();
	ShaderBuildPrivate::ResetServiceForTests();
	struct FRestoreStageCache {
		std::string Path;
		~FRestoreStageCache() {
			FPaths::SetDerivedDataCacheDirForTests(Path);
			ShaderBuildPrivate::ResetServiceForTests();
			FMaterialShaderMap::ClearCache();
		}
	} Restore{PreviousCache};
	const auto Before = GetShaderBuildStats();
	const auto Cold = MIR::Compile(Input);
	ASSERT_TRUE(Cold) << FormatMaterialProgramDiagnostics(Cold.Diagnostics);
	const auto AfterCold = GetShaderBuildStats();
	EXPECT_EQ(AfterCold.Compilations - Before.Compilations, 6u);
	const auto Warm = MIR::Compile(Input);
	ASSERT_TRUE(Warm);
	EXPECT_EQ(GetShaderBuildStats().Compilations, AfterCold.Compilations);
	Input.IR.GetAttribute(EMaterialProperty::MP_EmissiveColor).Literal.X = 0.271828f;
	const auto Pixel = MIR::Compile(Input);
	ASSERT_TRUE(Pixel) << FormatMaterialProgramDiagnostics(Pixel.Diagnostics);
	const auto AfterPixel = GetShaderBuildStats();
	EXPECT_NE(Cold.GetShaderMap().ShaderMapId, Pixel.GetShaderMap().ShaderMapId);
	EXPECT_GE(AfterPixel.MemoryHits - AfterCold.MemoryHits, 2u);
	EXPECT_LE(AfterPixel.Compilations - AfterCold.Compilations, 4u);
	uint64 TotalBytes = 0, SharedVertexBytes = 0;
	for (size_t Index = 0; Index < Cold.GetShaderMap().CompiledShaders.size(); ++Index)
	{
		const auto& A = Cold.GetShaderMap().CompiledShaders[Index]; const auto& B = Pixel.GetShaderMap().CompiledShaders[Index];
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
	const auto Game = MIR::Compile(Input);
	ASSERT_TRUE(Game);
	EXPECT_EQ(Game.GetShaderMap().CompiledShaders.size(), 5u);
	EXPECT_FALSE(std::ranges::contains(Game.GetShaderMap().RequiredEntries, std::string("FHitProxyFragmentShader"), &FMaterialShaderVariant::ShaderType));
	EXPECT_EQ(GetShaderBuildStats().Compilations, AfterPixel.Compilations);
	Input.StaticProperties.GeometryUsage = 1; Input.StaticProperties.PassUsage = 1;
	const auto Selected = MIR::Compile(Input);
	ASSERT_TRUE(Selected);
	ASSERT_EQ(Selected.GetShaderMap().CompiledShaders.size(), 2u);
	EXPECT_EQ(Selected.GetShaderMap().CompiledShaders[0].SourceEntryPoint, "VertexMain");
	EXPECT_EQ(Selected.GetShaderMap().CompiledShaders[1].SourceEntryPoint, "FragmentMain");
	EXPECT_TRUE(FindCompiledMaterialStage(Selected.GetShaderMap(), "FragmentMain").Code.SharesStorageWith(FindCompiledMaterialStage(Pixel.GetShaderMap(), "FragmentMain").Code));
	EXPECT_TRUE(FindCompiledMaterialStage(Selected.GetShaderMap(), "VertexMain").Code.SharesStorageWith(FindCompiledMaterialStage(Pixel.GetShaderMap(), "VertexMain").Code));
	EXPECT_TRUE(ValidateMaterialCompilerResult(Selected));
	for (uint32 Kind = 0; Kind < 5; ++Kind)
	{
		auto Broken = Selected;
		auto BrokenArtifact = std::make_shared<FMaterialShaderMap>(Selected.GetShaderMap());
		Broken.ShaderMap = BrokenArtifact;
		if (Kind == 0) BrokenArtifact->CompiledShaders.pop_back();
		if (Kind == 1) BrokenArtifact->CompiledShaders.push_back(Cold.GetShaderMap().CompiledShaders[5]);
		if (Kind == 2) BrokenArtifact->CompilationOutput.Entries[0].Shader.OutputLayout.Version++;
		if (Kind == 3) BrokenArtifact->CompiledShaders[0].Frequency = EShaderFrequency::Fragment;
		if (Kind == 4) BrokenArtifact->CompiledShaders[0].Code = {};
		EXPECT_FALSE(ValidateMaterialCompilerResult(Broken));
	}
	RecordProperty("cold_stage_compilations_count", AfterCold.Compilations - Before.Compilations);
	RecordProperty("pixel_edit_stage_compilations_count", AfterPixel.Compilations - AfterCold.Compilations);
	RecordProperty("shared_vertex_products_count", 2);
	RecordProperty("shared_vertex_capacity_bytes", SharedVertexBytes);
	RecordProperty("pair_code_capacity_upper_bound_bytes", TotalBytes - SharedVertexBytes);
	RecordProperty("authority", "structural_debug_observation");
	std::cout << "[StageProducts] cold_compiles=" << AfterCold.Compilations - Before.Compilations
		<< " warm_compiles=0 pixel_edit_compiles=" << AfterPixel.Compilations - AfterCold.Compilations
		<< " shared_vertex_products=2 pair_retained_capacity_bytes=" << TotalBytes
		<< " shared_vertex_bytes=" << SharedVertexBytes << " pair_capacity_after_vertex_sharing_bytes=" << TotalBytes - SharedVertexBytes
		<< " game_stages=5 local_forward_stages=2\n";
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
	InitializeDObjectSystem();
	FMaterialCompilerEnvironment First, Second;
	{
		Testing::FScopedRHIBackendOverride Backend("vulkan");
		ASSERT_TRUE(BuildDefaultMaterialCompilerEnvironment(First, VulkanShaderTarget));
	}
	{
		Testing::FScopedRHIBackendOverride Backend("metal");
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
	InitializeDObjectSystem();
	MIR::FCompilerInput Input{.IR = MakeDefaultMaterialCompilerIR()};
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
	const auto Compiled = MIR::Compile(Input);
	ASSERT_TRUE(Compiled) << FormatMaterialProgramDiagnostics(Compiled.Diagnostics);
}

TEST(FMaterialProgramOwnershipTests, OrdinaryMaterialReusesShaderMapAcrossWaterPassChanges)
{
	using namespace Durin;
	using namespace MaterialBuildPrivate;
	InitializeDObjectSystem();
	MIR::FCompilerInput Input;
	Input.IR = MakeDefaultMaterialCompilerIR();
	ASSERT_TRUE(BuildDefaultMaterialCompilerEnvironment(Input.Environment));
	const auto First = CompileMaterialInput(Input);
	ASSERT_TRUE(First);
	auto Water = std::ranges::find(Input.Environment.Dependencies, "/Engine/Material/SingleLayerWaterPass",
		&FMaterialCompilerDependency::VirtualPath);
	ASSERT_NE(Water, Input.Environment.Dependencies.end());
	Water->ContentHash.HashLow ^= 1;
	const auto Before = GetShaderBuildStats().Compilations;
	const auto Warm = CompileMaterialInput(Input);
	ASSERT_TRUE(Warm);
	EXPECT_TRUE(Warm.RetainedHit);
	EXPECT_EQ(Warm.Output.ShaderMap, First.Output.ShaderMap);
	EXPECT_EQ(GetShaderBuildStats().Compilations, Before);
}

TEST(FMaterialProgramOwnershipTests, ShaderMapCacheSharesManagerResultsWithoutOwningRequestState)
{
	using namespace Durin;
	using namespace MaterialBuildPrivate;
	InitializeDObjectSystem();
	FMaterialShaderMap::ClearCache();
	struct FRestore { ~FRestore() { FMaterialShaderMap::ClearCache(); } } Restore;
	auto Input = std::make_shared<MIR::FCompilerInput>();
	Input->IR = MakeDefaultMaterialCompilerIR();
	ASSERT_TRUE(BuildDefaultMaterialCompilerEnvironment(Input->Environment));
	FMaterialCompilerResult First;
	auto& Manager = FShaderCompilingManager::Get();
	{
		auto Submitted = Manager.CompileMaterial(Input, {}, [&](FMaterialCompilerResult Result) { First = std::move(Result); });
		ASSERT_TRUE(Submitted);
		Manager.FinishCompilation(*Submitted);
	}
	ASSERT_TRUE(First);
	ASSERT_TRUE(First.GetShaderMap().HasAuthoredTranslation());
	const auto Identity = First.GetShaderMap().ShaderMapId;
	const auto RetainedBytes = First.GetShaderMap().GetRetainedBytes();
	{
		auto LowInput = *Input;
		LowInput.Environment.Quality = EMaterialQualityLevel::Low;
		const auto Low = CompileMaterialInput(LowInput);
		ASSERT_TRUE(Low);
		EXPECT_TRUE(Low.RetainedHit);
		EXPECT_EQ(Low.Output.ShaderMap, First.ShaderMap);
		EXPECT_EQ(Low.Output.Quality, EMaterialQualityLevel::Low);
		EXPECT_EQ(First.Quality, Input->Environment.Quality);
		EXPECT_TRUE(ValidateMaterialCompilerResult(Low.Output));
	}
	auto Invalid = std::make_shared<FMaterialShaderMap>(First.GetShaderMap());
	Invalid->ShaderMapId = {};
	EXPECT_EQ(FMaterialShaderMap::Register(Invalid), nullptr);
	EXPECT_EQ(FMaterialShaderMap::FindId({}), nullptr);

	const std::weak_ptr<const FMaterialShaderMap> Cached = First.ShaderMap;
	First = {};
	const auto Resident = Cached.lock();
	ASSERT_TRUE(Resident);
	EXPECT_EQ(FMaterialShaderMap::FindId(Identity), Resident);
	EXPECT_EQ(FMaterialShaderMap::GetCacheStats().second, RetainedBytes);
	const auto Warm = MIR::Compile(*Input);
	ASSERT_TRUE(Warm);
	EXPECT_EQ(Warm.ShaderMap, Resident);
	EXPECT_EQ(Warm.Quality, Input->Environment.Quality);
}

TEST(FMaterialProgramOwnershipTests, RetainedMapWithMissingCollectionReturnsRequestDiagnostic)
{
	using namespace Durin;
	InitializeDObjectSystem();
	FMaterialShaderMap::ClearCache();
	struct FRestore { ~FRestore() { FMaterialShaderMap::ClearCache(); } } Restore;
	MIR::FCompilerInput Input{.IR = MakeDefaultMaterialCompilerIR()};
	ASSERT_TRUE(BuildDefaultMaterialCompilerEnvironment(Input.Environment));
	const auto Original = MaterialBuildPrivate::CompileMaterialInput(Input);
	ASSERT_TRUE(Original);
	auto Map = std::make_shared<FMaterialShaderMap>(Original.Output.GetShaderMap());
	const auto Missing = FGuid::NewGuid();
	Map->CompilationOutput.UniformExpressionSet.CollectionLayouts.push_back({.CollectionId = Missing});
	ASSERT_EQ(FMaterialShaderMap::Register(Map, true), Map);
	const auto Rejected = MaterialBuildPrivate::CompileMaterialInput(Input);
	ASSERT_FALSE(Rejected);
	EXPECT_EQ(Rejected.Output.Status, EMaterialProgramStatus::Error);
	EXPECT_FALSE(Rejected.Output.ShaderMap);
	ASSERT_FALSE(Rejected.Output.Diagnostics.empty());
	EXPECT_NE(Rejected.Output.Diagnostics.back().Message.find(Missing.ToString()), std::string::npos);
	EXPECT_NE(Rejected.Output.Diagnostics.back().Message.find("missing from compile request"), std::string::npos);
	EXPECT_TRUE(Original.Output.ActiveCollections.empty());
}

TEST(FMaterialProgramOwnershipTests, SharedProgramSubscriptionsCancelIndependentlyAndAssembleInCanonicalOrder)
{
	using namespace Durin;
	using namespace MaterialBuildPrivate;
	InitializeDObjectSystem();
	auto& Manager = FShaderCompilingManager::Get();
	for (bool Observe : {false, true}) for (int Canceled = -1; Canceled < 3; ++Canceled) {
		SCOPED_TRACE(std::format("observer={}, canceled={}", Observe, Canceled));
		std::array<Tasks::FCancellationToken, 2> Cancellation;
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
		Other->IR.Nodes.push_back({.Instruction = MIR::FConstant{FMaterialProgramLiteral{.739f}}, .ResultType = EMaterialProgramValueType::Float});
		ASSERT_EQ(PrepareMaterialProgram(*Input).Identity, PrepareMaterialProgram(*Other).Identity);
		const auto Before = GetMaterialProgramCompileStatsForTests();
		std::array<FMaterialBuildResult, 2> Results;
		std::array<std::atomic_uint32_t, 2> Calls{};
		auto First = FMaterialCompileTestAccess::Submit(Input, {.IsCancellationRequested = [&] { return Observe && Cancellation[0].IsCanceled(); }}, [&](auto Result) { Results[0] = std::move(Result); ++Calls[0]; });
		ASSERT_TRUE(First); ASSERT_TRUE(Cache->FirstEntered.WaitFor(10)); ASSERT_TRUE(Cache->SecondEntered.WaitFor(10));
		auto Second = FMaterialCompileTestAccess::Submit(Other, {.IsCancellationRequested = [&] { return Observe && Cancellation[1].IsCanceled(); }}, [&](auto Result) { Results[1] = std::move(Result); ++Calls[1]; });
		ASSERT_TRUE(Second);
		std::shared_ptr<DerivedData::FRequestOwner> FirstOwner, FirstBuildOwner, SecondOwner;
		{ std::lock_guard Lock((First)->Mutex); FirstOwner = (First)->Owner; FirstBuildOwner = (First)->BuildOwner; }
		{ std::lock_guard Lock((Second)->Mutex); SecondOwner = (Second)->Owner; }
		const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
		while (GetMaterialProgramCompileStatsForTests().Joins == Before.Joins && std::chrono::steady_clock::now() < Deadline) std::this_thread::yield();
		ASSERT_EQ(GetMaterialProgramCompileStatsForTests().Joins, Before.Joins + 1);
		ASSERT_NE(First->GetCompilingId(), 0u);
		EXPECT_EQ(Second->GetCompilingId(), First->GetCompilingId());
		if (Observe) {
			if (Canceled == 2) { Cancellation[0].Cancel(); Cancellation[1].Cancel(); }
			else if (Canceled >= 0) Cancellation[Canceled].Cancel();
			Manager.ProcessAsyncTasks({});
		}
		else {
			if (Canceled == 2) { Manager.CancelCompilation(First); Manager.CancelCompilation(Second); }
			else if (Canceled >= 0) Manager.CancelCompilation(Canceled == 0 ? First : Second);
		}
		EXPECT_FALSE(FirstOwner->IsCanceled());
		EXPECT_FALSE(FirstBuildOwner->IsCanceled());
		// Cancellation may finish inline or on the completion worker. A terminal
		// record can release its owner; a live subscription must keep its own.
		const auto CheckOwner = [](const auto& Request, const auto& Expected) {
			std::lock_guard Lock(Request->Mutex);
			EXPECT_TRUE(Request->Owner == Expected || (Request->ResultReady && !Request->Owner));
		};
		CheckOwner(First, FirstOwner); CheckOwner(Second, SecondOwner); EXPECT_NE(FirstOwner, SecondOwner);
		EXPECT_EQ((First)->BuildCancellation.IsCanceled(), Canceled == 2);
		Cache->OthersRelease.Trigger();
		const auto DrainDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
		if (Canceled != 2) {
			while (Cache->Stores.load() < GetDefaultMaterialShaderEntries().size() && std::chrono::steady_clock::now() < DrainDeadline) std::this_thread::yield();
			EXPECT_EQ(Cache->Stores.load(), GetDefaultMaterialShaderEntries().size());
		}
		Cache->FirstRelease.Trigger(); Manager.FinishCompilation(Second); Manager.FinishCompilation(First);
		EXPECT_EQ(First->GetCompilingId(), 0u);
		EXPECT_EQ(Second->GetCompilingId(), 0u);
		for (size_t Index = 0; Index < Results.size(); ++Index) {
			EXPECT_EQ(Calls[Index], 1u);
			if (Canceled == 2 || static_cast<int>(Index) == Canceled) { EXPECT_EQ(Results[Index].Output.Status, EMaterialProgramStatus::Canceled); continue; }
			ASSERT_TRUE(Results[Index]);
			const auto& Consumer = Index == 0 ? *Input : *Other;
			const auto Expected = PrepareMaterialProgram(Consumer);
			ASSERT_TRUE(Expected);
			const auto Sources = RebindMaterialSources(Consumer.Sources, Results[Index].SourceIndices);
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
			const auto& Shaders = Results[Index].Output.GetShaderMap().CompiledShaders;
			ASSERT_EQ(Shaders.size(), GetDefaultMaterialShaderEntries().size());
			const std::array<std::string_view, 6> CanonicalNames{"GeometryFragmentMain", "HitProxyFragmentMain", "SplineVertexMain", "VertexMain", "FragmentMain", "ShadowFragmentMain"};
			for (size_t Stage = 0; Stage < Shaders.size(); ++Stage) EXPECT_EQ(Shaders[Stage].SourceEntryPoint, CanonicalNames[Stage]);
		}
		if (Canceled == -1) EXPECT_EQ(Results[0].Output.ShaderMap, Results[1].Output.ShaderMap);
		if (Canceled != 2) EXPECT_EQ(GetShaderBuildStats().Compilations, GetDefaultMaterialShaderEntries().size());
		EXPECT_EQ(FShaderCompilingManager::Get().GetPeakJobStats().first, 2u);
		EXPECT_LE(FShaderCompilingManager::Get().GetPeakJobStats().second, 2 * 256ull * 1024 * 1024);
	}
}

TEST(FMaterialProgramOwnershipTests, FailedShaderRequestsDrainWithoutPublicationPump)
{
	using namespace Durin;
	using namespace MaterialBuildPrivate;
	InitializeDObjectSystem();
	auto Input = std::make_shared<MIR::FCompilerInput>(); Input->IR = MakeDefaultMaterialCompilerIR();
	ASSERT_TRUE(BuildDefaultMaterialCompilerEnvironment(Input->Environment));
	auto Dependency = std::ranges::find(Input->Environment.Dependencies, "/Engine/MaterialCompilerEnvironment", &FMaterialCompilerDependency::VirtualPath);
	ASSERT_NE(Dependency, Input->Environment.Dependencies.end());
	Dependency->ContentHash = FXxHash128::HashBuffer("MaterialParallelFailure");
	auto& Manager = FShaderCompilingManager::Get();
	std::atomic_uint32_t Calls = 0;
	FMaterialCompilerResult Result;
	auto Compile = Manager.CompileMaterial(Input, {}, [&](auto Value) { Result = std::move(Value); ++Calls; });
	ASSERT_TRUE(Compile); Manager.FinishCompilation(*Compile);
	EXPECT_FALSE(Manager.IsCompiling(*Compile)); EXPECT_EQ(Calls, 1u);
	ASSERT_FALSE(Result);
	ASSERT_FALSE(Result.Diagnostics.empty());
	EXPECT_TRUE(Result.GetShaderMap().CompiledShaders.empty());
}

TEST(FMaterialProgramOwnershipTests, SuccessfulSubmissionSupportsInlineShaderCallbacks)
{
	using namespace Durin;
	using namespace MaterialBuildPrivate;
	// Deliberately do not bootstrap Core: standalone execution exercises all
	// seven successful Shader callbacks before SubmitJobs returns.
	const bool Inline = !IsTaskSchedulerRunning();
	auto Input = std::make_shared<MIR::FCompilerInput>(); Input->IR = MakeDefaultMaterialCompilerIR();
	ASSERT_TRUE(BuildDefaultMaterialCompilerEnvironment(Input->Environment));
	FMaterialShaderMap::ClearCache();
	struct FRestore { ~FRestore() { FShaderCompilingManager::Get().FinishAllCompilation(); FMaterialShaderMap::ClearCache(); } } Restore;
	auto& Manager = FShaderCompilingManager::Get();
	std::atomic_uint32_t Calls = 0;
	FMaterialCompilerResult Result;
	auto Compile = Manager.CompileMaterial(Input, {}, [&](auto Value) { Result = std::move(Value); ++Calls; });
	ASSERT_TRUE(Compile);
	if (Inline) EXPECT_EQ(Calls, 1u);
	Manager.FinishCompilation(*Compile); EXPECT_EQ(Calls, 1u);
	ASSERT_TRUE(Result); EXPECT_EQ(Result.GetShaderMap().CompiledShaders.size(), GetDefaultMaterialShaderEntries().size());
	RecordProperty("InlineExecution", Inline ? 1 : 0);
}

TEST(FMaterialProgramOwnershipTests, CacheHandoffAllowsLookupBeforeDeliveryRetires)
{
	using namespace Durin;
	using namespace MaterialBuildPrivate;
	InitializeDObjectSystem(); FMaterialShaderMap::ClearCache();
	FThreadEvent Ready, Release;
	std::atomic_bool Blocked = false;
	struct FRestore { FThreadEvent& Release; ~FRestore() { Release.Trigger(); FShaderCompilingManager::Get().FinishAllCompilation(); SetMaterialBuildCompletionHookForTests({}); FMaterialShaderMap::ClearCache(); } } Restore{Release};
	SetMaterialBuildCompletionHookForTests([&](EMaterialQualityLevel, bool Before) {
		if (Before && !Blocked.exchange(true)) { Ready.Trigger(); EXPECT_TRUE(Release.WaitFor(10)); }
	});
	auto Input = std::make_shared<MIR::FCompilerInput>(); Input->IR = MakeDefaultMaterialCompilerIR();
	ASSERT_TRUE(BuildDefaultMaterialCompilerEnvironment(Input->Environment));
	auto& Manager = FShaderCompilingManager::Get();
	FMaterialBuildResult First, Second;
	auto Producer = FMaterialCompileTestAccess::Submit(Input, {}, [&](auto Result) { First = std::move(Result); });
	ASSERT_TRUE(Producer); ASSERT_TRUE(Ready.WaitFor(10));
	const auto Before = GetShaderBuildStats();
	auto Lookup = FMaterialCompileTestAccess::Submit(Input, {}, [&](auto Result) { Second = std::move(Result); });
	ASSERT_TRUE(Lookup); Manager.FinishCompilation(Lookup);
	ASSERT_TRUE(Second); EXPECT_TRUE(Second.RetainedHit);
	EXPECT_TRUE(Manager.IsCompiling(Producer));
	EXPECT_EQ(GetShaderBuildStats().Compilations, Before.Compilations);
	EXPECT_EQ(GetShaderBuildStats().MemoryHits, Before.MemoryHits);
	Release.Trigger(); Manager.FinishCompilation(Producer);
	ASSERT_TRUE(First); EXPECT_EQ(First.Output.ShaderMap, Second.Output.ShaderMap);
}

TEST(FMaterialProgramOwnershipTests, StableOwnersDoNotJoinOtherSubscriberCallbacks)
{
	using namespace Durin; using namespace MaterialBuildPrivate;
	InitializeDObjectSystem(); FMaterialShaderMap::ClearCache();
	struct FGate final : DerivedData::ICacheBackend
	{
		mutable FThreadEvent Entered, Release;
		mutable std::atomic_uint32_t Stores = 0;
		auto Get(const DerivedData::FCacheGetBackendRequest&) const -> DerivedData::FCacheGetResult override { return std::optional<DerivedData::FCacheRecord>{}; }
		auto Put(const DerivedData::FCachePutBackendRequest& Request) const -> DerivedData::FCachePutResult override
		{ if (Stores.fetch_add(1) == 0) { Entered.Trigger(); Release.WaitFor(10); } return Request.Record; }
	};
	auto Cache = std::make_shared<FGate>(); FThreadEvent PeerEntered, PeerRelease;
	ShaderBuildPrivate::ResetServiceForTests({.Cache = Cache});
	struct FRestore { std::shared_ptr<FGate> Cache; FThreadEvent& Peer; ~FRestore() { Cache->Release.Trigger(); Peer.Trigger(); FShaderCompilingManager::Get().FinishAllCompilation(); ShaderBuildPrivate::ResetServiceForTests(); FMaterialShaderMap::ClearCache(); } } Restore{Cache, PeerRelease};
	auto Input = std::make_shared<MIR::FCompilerInput>(); Input->IR = MakeDefaultMaterialCompilerIR();
	ASSERT_TRUE(BuildDefaultMaterialCompilerEnvironment(Input->Environment));
	auto& Manager = FShaderCompilingManager::Get(); const auto Before = GetMaterialProgramCompileStatsForTests();
	auto First = Manager.CompileMaterial(Input, {}, [](auto Result) { EXPECT_TRUE(Result); });
	ASSERT_TRUE(First); ASSERT_TRUE(Cache->Entered.WaitFor(10));
	auto Second = Manager.CompileMaterial(Input, {}, [&](auto Result) {
		EXPECT_TRUE(Result); Manager.FinishCompilation(*First);
		PeerEntered.Trigger(); EXPECT_TRUE(PeerRelease.WaitFor(10));
	});
	ASSERT_TRUE(Second);
	auto FirstOwner = (*First)->Owner; auto SecondOwner = (*Second)->Owner;
	const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
	while (GetMaterialProgramCompileStatsForTests().Joins == Before.Joins && std::chrono::steady_clock::now() < Deadline) std::this_thread::yield();
	ASSERT_EQ(GetMaterialProgramCompileStatsForTests().Joins, Before.Joins + 1);
	EXPECT_EQ((*First)->Owner, FirstOwner); EXPECT_EQ((*Second)->Owner, SecondOwner); EXPECT_NE(FirstOwner, SecondOwner);
	Cache->Release.Trigger(); ASSERT_TRUE(PeerEntered.WaitFor(10));
	Manager.FinishCompilation(*First); EXPECT_TRUE(FirstOwner->Poll()); EXPECT_TRUE(Manager.IsCompiling(*Second));
	PeerRelease.Trigger(); Manager.FinishCompilation(*Second);
}

TEST(FMaterialProgramOwnershipTests, ShaderMapOwnsCompiledContentAndCachedMapsDoNotConsumeCompileCapacity)
{
	using namespace Durin;
	using namespace MaterialBuildPrivate;
	InitializeDObjectSystem(); FMaterialShaderMap::ClearCache();
	struct FRestore { ~FRestore() { FShaderCompilingManager::Get().FinishAllCompilation(); FMaterialShaderMap::ClearCache(); } } Restore;
	auto Input = std::make_shared<MIR::FCompilerInput>(); Input->IR = MakeDefaultMaterialCompilerIR();
	ASSERT_TRUE(BuildDefaultMaterialCompilerEnvironment(Input->Environment));
	auto& Manager = FShaderCompilingManager::Get();
	FMaterialBuildResult First;
	auto Producer = FMaterialCompileTestAccess::Submit(Input, {}, [&](auto Result) { First = std::move(Result); });
	ASSERT_TRUE(Producer); Manager.FinishCompilation(Producer);
	ASSERT_TRUE(First);
	EXPECT_EQ((Producer)->GetShaderMapId(), First.Output.GetShaderMap().ShaderMapId);
	const FMaterialShaderMap Copy(First.Output.GetShaderMap());
	EXPECT_EQ(Copy.CompiledShaders.size(), GetDefaultMaterialShaderEntries().size());
	std::vector<FMaterialProgramCompileHandle> Kept{Producer};
	for (uint32 Index = 0; Index < 40; ++Index) {
		FMaterialBuildResult Next;
		auto Compile = FMaterialCompileTestAccess::Submit(Input, {}, [&](auto Result) { Next = std::move(Result); });
		ASSERT_TRUE(Compile) << Index;
		Manager.FinishCompilation(Compile);
		ASSERT_TRUE(Next); EXPECT_TRUE(Next.RetainedHit);
		EXPECT_EQ(Compile->GetCompilingId(), 0u);
		EXPECT_EQ(Next.Output.ShaderMap, First.Output.ShaderMap);
		EXPECT_NE(Compile, Producer);
		Kept.push_back(Compile);
	}
	ASSERT_NE(FMaterialShaderMap::FindId(First.Output.GetShaderMap().ShaderMapId), nullptr);
	EXPECT_FALSE(Manager.IsCompiling(Producer));
	Manager.PrioritizeCompilation(Producer);
	Manager.CancelCompilation(Producer);
	Manager.FinishCompilation(Producer);
	EXPECT_EQ(First.Output.GetShaderMap().CompiledShaders.size(), GetDefaultMaterialShaderEntries().size());
}

TEST(FMaterialProgramOwnershipTests, CancellationBeforeSubmissionRemainsLatchedAndRetires)
{
	using namespace Durin;
	using namespace MaterialBuildPrivate;
	auto Input = std::make_shared<const MIR::FCompilerInput>(MakeSyntheticMaterialCompilerInput());
	auto& Manager = FShaderCompilingManager::Get();
	Tasks::FCancellationToken Cancellation; Cancellation.Cancel();
	EXPECT_TRUE(Cancellation.IsCanceled());
	const auto Before = GetTranslationStats();
	std::atomic_uint32_t Calls = 0;
	auto Compile = FMaterialCompileTestAccess::Submit(Input, {.IsCancellationRequested = [&Cancellation] { return Cancellation.IsCanceled(); }}, [&](auto Result) {
		EXPECT_EQ(Result.Output.Status, EMaterialProgramStatus::Canceled);
		EXPECT_FALSE(Result.RetainedHit);
		++Calls;
	});
	ASSERT_TRUE(Compile);
	const auto Owner = Compile->Owner;
	const auto BuildOwner = Compile->BuildOwner;
	Manager.FinishCompilation(Compile);
	EXPECT_FALSE(Owner->IsCanceled());
	EXPECT_FALSE(BuildOwner->IsCanceled());
	EXPECT_FALSE(Manager.IsCompiling(Compile));
	EXPECT_TRUE(Cancellation.IsCanceled());
	EXPECT_EQ(Calls, 1u);
	EXPECT_EQ(GetTranslationStats().Producers, Before.Producers);
	EXPECT_TRUE((Compile)->BuildCancellation.IsCanceled());
}

TEST(FMaterialProgramOwnershipTests, FinishAllCompilationDrainsCallbackSubmissions)
{
	using namespace Durin;
	using namespace MaterialBuildPrivate;
	auto Input = std::make_shared<const MIR::FCompilerInput>(MakeSyntheticMaterialCompilerInput());
	auto& Manager = FShaderCompilingManager::Get();
	Tasks::FCancellationToken Cancellation; Cancellation.Cancel();
	std::atomic_uint32_t Calls = 0;
	std::function<void(FMaterialCompilerResult)> Completion;
	Completion = [&](auto Result) {
		EXPECT_EQ(Result.Status, EMaterialProgramStatus::Canceled);
		if (Calls.fetch_add(1) + 1 < 8) {
			auto Followup = Manager.CompileMaterial(Input, {.IsCancellationRequested = [&Cancellation] { return Cancellation.IsCanceled(); }}, Completion);
			EXPECT_TRUE(Followup);
		}
	};
	auto First = Manager.CompileMaterial(Input, {.IsCancellationRequested = [&Cancellation] { return Cancellation.IsCanceled(); }}, Completion);
	ASSERT_TRUE(First);
	Manager.FinishAllCompilation();
	const auto CallsAtReturn = Calls.load();
	// Keep callback captures alive even if a broken finish only drains one generation.
	for (uint32 Index = 0; Index < 8; ++Index) Manager.FinishAllCompilation();
	EXPECT_EQ(CallsAtReturn, 8u);
	EXPECT_FALSE(Manager.IsCompiling(*First));
}

TEST(FMaterialProgramOwnershipTests, CanceledSubmissionSupportsInlineAndTaskExecution)
{
	using namespace Durin;
	using namespace MaterialBuildPrivate;
	// This case runs without bootstrap when isolated, and with the suite's scheduler otherwise.
	const bool Inline = !IsTaskSchedulerRunning();
	auto& Manager = FShaderCompilingManager::Get();
	Tasks::FCancellationToken Cancellation; Cancellation.Cancel();
	std::atomic_uint32_t Calls = 0;
	auto Compile = Manager.CompileMaterial(std::make_shared<const MIR::FCompilerInput>(), {.IsCancellationRequested = [&Cancellation] { return Cancellation.IsCanceled(); }}, [&](auto Result) {
		EXPECT_EQ(Result.Status, EMaterialProgramStatus::Canceled); ++Calls;
	});
	ASSERT_TRUE(Compile);
	if (Inline) EXPECT_EQ(Calls, 1u);
	Manager.FinishCompilation(*Compile);
	EXPECT_EQ(Calls, 1u);
	EXPECT_FALSE(Manager.IsCompiling(*Compile));
	RecordProperty("InlineExecution", Inline ? 1 : 0);
}

TEST(FMaterialTranslationTests, HashesEachSelectedEntryOncePerTranslation)
{
	using namespace Durin;
	auto Input = MakeSyntheticMaterialCompilerInput();
	for (const auto BaseId : {FGuid{}, FGuid::NewGuid()})
	{
		Input.Environment.BaseMaterialId = BaseId;
		const auto Normalized = PrepareMaterialProgram(Input);
		ASSERT_TRUE(Normalized);
		std::vector<std::string> Fingerprinted;
		MaterialBuildPrivate::SetEntryDependencyHashHookForTests([&](std::string_view Name) {
			Fingerprinted.emplace_back(Name);
		});
		const auto Translation = MaterialBuildPrivate::TranslateMaterialInput(Input);
		MaterialBuildPrivate::SetEntryDependencyHashHookForTests({});
		ASSERT_TRUE(Translation);
		EXPECT_EQ(Translation.Identity, Normalized.Identity);
		ASSERT_FALSE(Translation.RequiredEntries.empty());
		std::vector<std::string> ExpectedEntryPoints;
		for (const auto& Type : Translation.RequiredEntries)
			ExpectedEntryPoints.emplace_back(FindMaterialShaderEntry(Type.ShaderType)->Name);
		EXPECT_EQ(Fingerprinted, ExpectedEntryPoints);
		ASSERT_EQ(Translation.CompiledShaders.size(), Fingerprinted.size());
		for (const auto& Stage : Translation.CompiledShaders) EXPECT_FALSE(Stage.DependencyHash.IsZero());
	}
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
	EXPECT_TRUE(MakeMaterialShaderCompileRequest(Translation).Source.empty());
	const auto Result = MaterialBuildPrivate::FinalizeMaterialShaderMap(Translation, {});
	EXPECT_FALSE(Result);
	EXPECT_EQ(Result.Diagnostics, Normalized.Diagnostics);
	EXPECT_TRUE(Result.GetShaderMap().CompiledShaders.empty());
}

TEST(FMaterialTranslationTests, ColdCompilationEmitsOnlyStagesUntilWholeSourceIsRequested)
{
	using namespace Durin;
	auto Input = MakeSyntheticMaterialCompilerInput();
	ASSERT_TRUE(BuildDefaultMaterialCompilerEnvironment(Input.Environment));
	FMaterialShaderMap::ClearCache();
	std::atomic_uint32_t WholeEmissions = 0, StageEmissions = 0;
	struct FCleanup
	{
		~FCleanup()
		{
			MaterialBuildPrivate::SetMaterialSlangGenerationHookForTests({});
			FMaterialShaderMap::ClearCache();
		}
	} Cleanup;
	MaterialBuildPrivate::SetMaterialSlangGenerationHookForTests([&](std::string_view Entry) {
		if (Entry.empty()) ++WholeEmissions;
		else ++StageEmissions;
	});
	const auto Compiled = MIR::Compile(Input);
	ASSERT_TRUE(Compiled) << FormatMaterialProgramDiagnostics(Compiled.Diagnostics);
	const auto& Map = Compiled.GetShaderMap();
	ASSERT_FALSE(Map.CompiledShaders.empty());
	EXPECT_EQ(StageEmissions.load(), Map.CompiledShaders.size());
	EXPECT_EQ(WholeEmissions.load(), 0u);
	const auto RetainedBytes = Map.GetRetainedBytes();
	const auto WholeSource = GenerateMaterialProgramSlang(Map);
	ASSERT_TRUE(WholeSource) << FormatMaterialProgramDiagnostics(WholeSource.Diagnostics);
	EXPECT_FALSE(WholeSource.Source.empty());
	EXPECT_EQ(WholeEmissions.load(), 1u);
	EXPECT_EQ(Map.GetRetainedBytes(), RetainedBytes);
}

TEST(FMaterialTranslationTests, SplitCompilationPreservesArtifactsAndRejectsMismatchedStages)
{
	using namespace Durin;
	InitializeDObjectSystem();
	auto Input = MakeSyntheticMaterialCompilerInput();
	ASSERT_TRUE(BuildDefaultMaterialCompilerEnvironment(Input.Environment));
	const auto Normalized = PrepareMaterialProgram(Input);
	ASSERT_TRUE(Normalized);
	const auto Translation = MaterialBuildPrivate::TranslateMaterialInput(Input);
	ASSERT_TRUE(Translation);
	const auto Request = MakeMaterialShaderCompileRequest(Translation);
	ASSERT_TRUE(Request.ExpectedSourceTree);
	EXPECT_EQ(Request.ExpectedSourceTree->EntryPoints, Request.EntryPoints);
	EXPECT_EQ(Request.ExpectedSourceTree->Frequencies, Request.Frequencies);
	EXPECT_TRUE(Request.ExpectedSourceTree->bCompleteClosure);
	const auto Threshold = std::ranges::find(Request.ExpectedSourceTree->Macros,
		"DURIN_MATERIAL_OPACITY_MASK_THRESHOLD_BITS", &FShaderMacroDefinition::Name);
	ASSERT_NE(Threshold, Request.ExpectedSourceTree->Macros.end());
	EXPECT_EQ(Threshold->Value, "1056964608");
	auto WithoutDiagnostics = Translation;
	WithoutDiagnostics.SourceMap.reset();
	EXPECT_EQ(MakeMaterialShaderCompileRequest(WithoutDiagnostics).Source, Request.Source);
	const auto StageRequests = MakeMaterialShaderStageRequests(WithoutDiagnostics);
	ASSERT_EQ(StageRequests.size(), Translation.RequiredEntries.size());
	FShaderCompilerOutput Output{.Status = EShaderBuildStatus::Ok};
	for (const auto& StageRequest : StageRequests)
	{
		auto Stage = FShaderCompilingManager::Get().CompileGeneratedSync(StageRequest);
		ASSERT_TRUE(Stage) << FormatShaderCompilerErrors(Stage.Errors);
		for (auto& Code : Stage.CompiledShaders) Output.CompiledShaders.push_back(std::move(Code));
	}
	const auto Split = MaterialBuildPrivate::FinalizeMaterialShaderMap(Translation, Output);
	const auto Synchronous = MIR::Compile(Input);
	ASSERT_TRUE(Split);
	ASSERT_TRUE(Synchronous);
	auto FailedRequest = Synchronous;
	FailedRequest.Status = EMaterialProgramStatus::Error;
	EXPECT_FALSE(ValidateMaterialCompilerResult(FailedRequest));
	EXPECT_TRUE(ValidateMaterialShaderMap(FailedRequest.GetShaderMap()));
	EXPECT_EQ(Split.GetShaderMap().ShaderMapId, Synchronous.GetShaderMap().ShaderMapId);
	EXPECT_EQ(Split.GetShaderMap().TranslationData->IR, Synchronous.GetShaderMap().TranslationData->IR);
	EXPECT_EQ(Split.GetShaderMap().GetUniformExpressionSet().Layout, Synchronous.GetShaderMap().GetUniformExpressionSet().Layout);
	EXPECT_EQ(Split.GetShaderMap().GetUniformExpressionSet().ActiveParameters, Synchronous.GetShaderMap().GetUniformExpressionSet().ActiveParameters);
	EXPECT_EQ(Split.GetShaderMap().GetCompilationOutput().Requirements, Synchronous.GetShaderMap().GetCompilationOutput().Requirements);
	const auto SplitSource = GenerateMaterialProgramSlang(Split.GetShaderMap());
	const auto SynchronousSource = GenerateMaterialProgramSlang(Synchronous.GetShaderMap());
	ASSERT_TRUE(SplitSource);
	ASSERT_TRUE(SynchronousSource);
	EXPECT_EQ(SplitSource.Source, Request.Source);
	EXPECT_EQ(SplitSource.Source, SynchronousSource.Source);
	EXPECT_EQ(Split.Diagnostics, Synchronous.Diagnostics);
	ASSERT_EQ(Split.GetShaderMap().CompiledShaders.size(), Synchronous.GetShaderMap().CompiledShaders.size());
	for (size_t Index = 0; Index < Split.GetShaderMap().CompiledShaders.size(); ++Index)
	{
		EXPECT_EQ(Split.GetShaderMap().CompiledShaders[Index].CodeHash, Synchronous.GetShaderMap().CompiledShaders[Index].CodeHash);
		EXPECT_EQ(Split.GetShaderMap().CompiledShaders[Index].SourceEntryPoint,
			Synchronous.GetShaderMap().CompiledShaders[Index].SourceEntryPoint);
	}
	// Warnings belong to this request; retained maps keep only their original compile time.
	auto WarnedOutput = Output;
	WarnedOutput.Errors.emplace_back("material compiler warning");
	auto TimedTranslation = Translation;
	TimedTranslation.CompileTime = .031f;
	const auto Warned = MaterialBuildPrivate::FinalizeMaterialShaderMap(std::move(TimedTranslation), std::move(WarnedOutput));
	ASSERT_TRUE(Warned);
	ASSERT_FALSE(Warned.Diagnostics.empty());
	EXPECT_FLOAT_EQ(Warned.GetShaderMap().CompileTime, .031f);
	FMaterialShaderMap::ClearCache();
	ASSERT_EQ(FMaterialShaderMap::Register(Warned.ShaderMap), Warned.ShaderMap);
	const auto Before = GetShaderBuildStats();
	const auto Warm = MaterialBuildPrivate::CompileMaterialInput(Input);
	ASSERT_TRUE(Warm);
	EXPECT_TRUE(Warm.RetainedHit);
	EXPECT_EQ(Warm.Output.ShaderMap, Warned.ShaderMap);
	EXPECT_TRUE(Warm.Output.Diagnostics.empty());
	EXPECT_FLOAT_EQ(Warm.Output.GetShaderMap().CompileTime, Warned.GetShaderMap().CompileTime);
	EXPECT_EQ(GetShaderBuildStats().Compilations, Before.Compilations);
	const FMaterialShaderMap Copy(*Warned.ShaderMap);
	EXPECT_FLOAT_EQ(Copy.CompileTime, Warned.GetShaderMap().CompileTime);
	FMaterialShaderMap::ClearCache();
	for (uint32 Variant = 0; Variant < 3; ++Variant)
	{
		SCOPED_TRACE(Variant);
		auto Wrong = Output;
		if (Variant == 0) Wrong.CompiledShaders.pop_back();
		else if (Variant == 1) Wrong.CompiledShaders.front().SourceEntryPoint = "WrongEntry";
		else Wrong.CompiledShaders.front().Target = Request.Target == VulkanShaderTarget
			? MetalShaderTarget : VulkanShaderTarget;
		const auto Rejected = MaterialBuildPrivate::FinalizeMaterialShaderMap(Translation, std::move(Wrong));
		EXPECT_FALSE(Rejected);
		EXPECT_TRUE(Rejected.GetShaderMap().CompiledShaders.empty());
		ASSERT_FALSE(Rejected.Diagnostics.empty());
	}
	auto InvalidBinding = Output;
	const auto Stage = std::ranges::find_if(InvalidBinding.CompiledShaders, [](const FShaderCode& Code) {
		return !Code.Reflection.ResourceBindings.empty();
	});
	ASSERT_NE(Stage, InvalidBinding.CompiledShaders.end());
	Stage->Reflection.ResourceBindings.front().StageFlags = EShaderStageFlags::None;
	const auto Slot = std::distance(InvalidBinding.CompiledShaders.begin(), Stage);
	const auto BindingFailure = MaterialBuildPrivate::FinalizeMaterialShaderMap(Translation, std::move(InvalidBinding));
	ASSERT_FALSE(BindingFailure);
	EXPECT_TRUE(BindingFailure.GetShaderMap().CompiledShaders.empty());
	ASSERT_FALSE(BindingFailure.Diagnostics.empty());
	EXPECT_EQ(BindingFailure.Diagnostics.back().Message, std::format("{}: Material parameter stage is incompatible",
		Translation.Entries[Slot].Shader.ShaderType));
	const auto Failed = MaterialBuildPrivate::FinalizeMaterialShaderMap(Translation,
		{.Status = EShaderBuildStatus::Canceled});
	EXPECT_FALSE(Failed);
	EXPECT_TRUE(Failed.GetShaderMap().CompiledShaders.empty());
	EXPECT_TRUE(Failed.Diagnostics.empty());
	EXPECT_EQ(Failed.Status, EMaterialProgramStatus::Canceled);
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
	InitializeDObjectSystem();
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
	const auto Compiled = MIR::Compile(Input);
	ASSERT_TRUE(Compiled) << (Compiled.Diagnostics.empty() ? "missing diagnostic" : Compiled.Diagnostics.front().Message);
	ASSERT_EQ(Compiled.GetShaderMap().CompiledShaders.size(), GetDefaultMaterialShaderEntries().size());
	ASSERT_EQ(Compiled.GetShaderMap().GetUniformExpressionSet().ActiveParameters.size(), 1u);
	EXPECT_EQ(Compiled.GetShaderMap().GetUniformExpressionSet().ActiveParameters.front().Id, ScaleId);
	for (size_t Index = 0; Index < Compiled.GetShaderMap().CompiledShaders.size(); ++Index)
	{
		const auto& Shader = Compiled.GetShaderMap().CompiledShaders[Index];
		EXPECT_EQ(Shader.SourceEntryPoint, Compiled.GetShaderMap().GetCompilationOutput().Entries[Index].Shader.EntryPoint);
		EXPECT_EQ(Shader.Frequency, Compiled.GetShaderMap().GetCompilationOutput().Entries[Index].Shader.Frequency);
		const auto& Bindings = Shader.Reflection.ResourceBindings;
		EXPECT_EQ(std::ranges::contains(Bindings, "Material", &FShaderResourceBinding::Name), Shader.Frequency == EShaderFrequency::Vertex);
		if (Shader.Frequency == EShaderFrequency::Vertex) EXPECT_TRUE(std::ranges::contains(Bindings, "MaterialView", &FShaderResourceBinding::Name));
	}
	auto InvalidStages = Compiled.GetShaderMap().CompiledShaders;
	InvalidStages.front().Frequency = InvalidStages.front().Frequency == EShaderFrequency::Vertex ? EShaderFrequency::Fragment : EShaderFrequency::Vertex;
	EXPECT_FALSE(ValidateMaterialCompiledStages(InvalidStages, Compiled.GetShaderMap().GetUniformExpressionSet().Layout));
	auto PixelOffset = Input;
	PixelOffset.IR.GetAttribute(EMaterialProperty::MP_WorldPositionOffset).ExpressionIndex = Color;
	EXPECT_FALSE(PrepareMaterialProgram(PixelOffset));
	auto NoOffset = Input;
	NoOffset.IR.GetAttribute(EMaterialProperty::MP_WorldPositionOffset).bExpression = false;
	const auto Normalized = PrepareMaterialProgram(NoOffset);
	ASSERT_TRUE(Normalized);
	EXPECT_TRUE(Normalized.ActiveParameters.empty());
	EXPECT_NE(Normalized.Identity, Compiled.GetShaderMap().ShaderMapId);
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
	Input.Environment.Target = "metal-library-1";
	const auto Compiled = MIR::Compile(Input);
	ASSERT_TRUE(Compiled) << (Compiled.Diagnostics.empty() ? "missing diagnostic"
		: Compiled.Diagnostics.front().Message);
	ASSERT_EQ(Compiled.GetShaderMap().CompiledShaders.size(), GetDefaultMaterialShaderEntries().size());
	for (const auto& Shader : Compiled.GetShaderMap().CompiledShaders)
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
	Input.Environment.Target = "metal-msl-2.0";
	const auto Compiled = MIR::Compile(Input);
	ASSERT_FALSE(Compiled);
	EXPECT_TRUE(Compiled.GetShaderMap().CompiledShaders.empty());
	ASSERT_FALSE(Compiled.Diagnostics.empty());
	for (const auto& Diagnostic : Compiled.Diagnostics) EXPECT_FALSE(Diagnostic.Message.empty());
}
#endif

TEST(FMaterialVertexEvaluationTests, ReachableInterpolatorsHaveABoundedInterface)
{
	using namespace Durin;

	using Type = EMaterialProgramValueType;
	InitializeDObjectSystem();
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
	InitializeDObjectSystem();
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
	static_assert(!std::is_convertible_v<FMaterialCompilerResult, bool>);
	EXPECT_FALSE(MIR::FBuildResult{});
	EXPECT_FALSE(FMaterialProgramValidationResult{});
	EXPECT_FALSE(MIR::FNormalizationResult{});
	EXPECT_FALSE(FMaterialProgramPreparationResult{});
	EXPECT_FALSE(FMaterialSourceGenerationResult{});
	EXPECT_FALSE(FMaterialCompilerResult{});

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
	FMaterialCompilerResult Unusable;
	auto DiagnosticMap = std::make_shared<FMaterialShaderMap>();
	Unusable.ShaderMap = DiagnosticMap;
	const auto UnavailableSource = GenerateMaterialProgramSlang(*DiagnosticMap);
	EXPECT_FALSE(UnavailableSource);
	EXPECT_TRUE(UnavailableSource.Source.empty());
	EXPECT_FALSE(UnavailableSource.Diagnostics.empty());
	EXPECT_FALSE(Unusable);
	EXPECT_FALSE(ValidateMaterialCompilerResult(Unusable));
	EXPECT_FALSE(ValidateMaterialShaderMap(*DiagnosticMap));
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
	const auto Compiled = MIR::Compile(Input);
	ASSERT_TRUE(Compiled) << (Compiled.Diagnostics.empty() ? "missing diagnostic"
		: Compiled.Diagnostics.front().Message);
	EXPECT_TRUE(ValidateMaterialCompilerResult(Compiled));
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
	const auto Compiled = MIR::Compile(Input);
	ASSERT_TRUE(Compiled) << (Compiled.Diagnostics.empty() ? "missing diagnostic"
		: Compiled.Diagnostics.front().Message);
	EXPECT_TRUE(ValidateMaterialCompilerResult(Compiled));
	for (const std::string_view Text : {"MaterialView.CameraWorldPosition", "MaterialPrimitive.BoundsCenter",
		"MaterialView.Viewport", "MaterialPrimitive.WorldToLocal", "MaterialTangentToWorld(input)"})
		EXPECT_NE(Durin::GenerateMaterialProgramSlang(Compiled.GetShaderMap()).Source.find(Text), std::string::npos) << Text;
	EXPECT_TRUE(Compiled.GetShaderMap().GetCompilationOutput().Requirements.bMaterialView);
	EXPECT_TRUE(Compiled.GetShaderMap().GetCompilationOutput().Requirements.bMaterialPrimitive);
	EXPECT_TRUE(Compiled.GetShaderMap().GetCompilationOutput().Requirements.bCameraPosition);
	EXPECT_TRUE(Compiled.GetShaderMap().GetCompilationOutput().Requirements.bViewport);
	EXPECT_TRUE(Compiled.GetShaderMap().GetCompilationOutput().Requirements.bViewTransforms);
	EXPECT_TRUE(Compiled.GetShaderMap().GetCompilationOutput().Requirements.bObjectTransforms);
	EXPECT_TRUE(Compiled.GetShaderMap().GetCompilationOutput().Requirements.bBoundsCenter);
	EXPECT_TRUE(Compiled.GetShaderMap().GetCompilationOutput().Requirements.bTangentFrame);
	for (const auto& Stage : Compiled.GetShaderMap().CompiledShaders | std::views::filter([](const auto& S) { return S.Frequency == EShaderFrequency::Vertex; }))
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
		MIR::FCompilerInput Input{.IR = std::move(Built.IR),
			.Parameters = std::move(Built.Parameters)};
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
	InitializeDObjectSystem();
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
	InitializeDObjectSystem();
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
	InitializeDObjectSystem();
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
	InitializeDObjectSystem();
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
	InitializeDObjectSystem();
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
	const Durin::FMaterialCompilerResult Compiled =
		Durin::MIR::Compile(Input);
	ASSERT_TRUE(Compiled) << (Compiled.Diagnostics.empty()
		? std::string("no diagnostic") : Compiled.Diagnostics.front().Message);
	size_t ActiveBindings = 0;
	for (const Durin::FShaderCode& Shader : Compiled.GetShaderMap().CompiledShaders)
		ActiveBindings += Shader.Reflection.ResourceBindings.size();
	std::cout << "[MaterialOutputDefaultBaseline] input_ir_nodes="
		<< Input.IR.Nodes.size()
		<< " ir_nodes=" << Normalized.IR.Nodes.size()
		<< " texture_samples=0 generated_bytes=" << Source.size()
		<< " source_hash=" << Durin::FXxHash128::HashBuffer(Source).ToString()
		<< " identity=" << Compiled.GetShaderMap().ShaderMapId.Digest.ToString()
		<< " compiled_stages=" << Compiled.GetShaderMap().CompiledShaders.size()
		<< " active_bindings=" << ActiveBindings << '\n';
}

TEST(FMaterialProgramSchemaTests, AggregateInputRequiresMaterialAttributesType)
{
	InitializeDObjectSystem();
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
	InitializeDObjectSystem();
	MIR::FCompilerInput Input{.IR = MakeDefaultMaterialCompilerIR()};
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
	FPaths::SetDerivedDataCacheDirForTests((Testing::GetTestWorkDirectory() / "SharedOrigins").generic_string());
	struct FRestore { std::string Path; ~FRestore() { FPaths::SetDerivedDataCacheDirForTests(Path); } } Restore{OldCache};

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
	const auto Left = MIR::Compile(Shared), Right = MIR::Compile(Input);
	ASSERT_TRUE(Left); ASSERT_TRUE(Right);
	EXPECT_EQ(Left.GetShaderMap().MaterialIdentity, Right.GetShaderMap().MaterialIdentity);
	EXPECT_EQ(Left.GetShaderMap().ShaderMapId, Right.GetShaderMap().ShaderMapId);

	const auto CopiedJobs = MakeMaterialShaderStageRequests(Cold);
	ASSERT_EQ(SharedJobs.size(), CopiedJobs.size());
	ASSERT_EQ(SharedJobs.size(), Left.GetShaderMap().CompiledShaders.size());
	for (size_t I = 0; I < SharedJobs.size(); ++I)
	{
		EXPECT_EQ(SharedJobs[I].Source, CopiedJobs[I].Source);
		EXPECT_EQ(Left.GetShaderMap().CompiledShaders[I].InputHash, Right.GetShaderMap().CompiledShaders[I].InputHash);
	}
	for (auto& Origin : Input.Sources) { Origin.NodeId = FGuid::NewGuid(); Origin.CallPath.front() = FGuid::NewGuid(); }
	CheckOrigins(MaterialBuildPrivate::TranslateMaterialInput(Input));
}

TEST(FMaterialProgramNormalizationTests, DistinctCalculationsAndIndependentReadsKeepTheirIdentity)
{
	using namespace Durin;
	using Type = EMaterialProgramValueType;
	using P = EMaterialProperty;
	InitializeDObjectSystem();
	MIR::FCompilerInput Input{.IR = MakeDefaultMaterialCompilerIR()};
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
		ASSERT_TRUE(Result) << FormatMaterialProgramDiagnostics(Result.Diagnostics);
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
	TargetChange.Environment.Target = "vulkan-spirv-1.6";
	ExpectDifferent(std::move(TargetChange));
	auto OtherPlatform = BaselineInput;
	OtherPlatform.Environment.Target = BaselineInput.Environment.Target.starts_with("metal")
		? "vulkan-spirv-1.3" : "metal-library-1";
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
	InitializeDObjectSystem();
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
	const Durin::MIR::FCompilerInput Direct{.IR = Normalized.IR, .Parameters = Input.Parameters,
		.StaticProperties = Input.StaticProperties, .Environment = Input.Environment};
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

	const Durin::FMaterialCompilerResult Compiled =
		Durin::MIR::Compile(Input);
	ASSERT_TRUE(Compiled) << (Compiled.Diagnostics.empty()
		? "missing diagnostic"
		: Compiled.Diagnostics.front().Message);
	EXPECT_EQ(Compiled.GetShaderMap().ShaderMapId, Normalized.Identity);
	ASSERT_EQ(Compiled.GetShaderMap().CompiledShaders.size(), Durin::GetDefaultMaterialShaderEntries().size());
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
	const auto& ForwardBindings = FindCompiledMaterialStage(Compiled.GetShaderMap(), "FragmentMain").Reflection.ResourceBindings;
	EXPECT_EQ(ForwardBindings.size(), 22u);
	const auto LocalLights = std::ranges::find_if(ForwardBindings, [](const auto& Binding) {
		return Binding.Name == "LocalLights";
	});
	ASSERT_NE(LocalLights, ForwardBindings.end());
	EXPECT_EQ(LocalLights->Type, Durin::ERHIBindingType::StorageBuffer);
	EXPECT_EQ(FindCompiledMaterialStage(Compiled.GetShaderMap(), "GeometryFragmentMain").Reflection.ResourceBindings.size(), 14u);
	EXPECT_TRUE(FindCompiledMaterialStage(Compiled.GetShaderMap(), "ShadowFragmentMain").Reflection.ResourceBindings.empty());

	Durin::MIR::FCompilerInput InvalidInput = Input;
	InvalidInput.Environment.Target.clear();
	const auto Failed = Durin::MIR::Compile(InvalidInput);
	EXPECT_FALSE(Failed);
	EXPECT_TRUE(Failed.GetShaderMap().CompiledShaders.empty());
	EXPECT_FALSE(Failed.Diagnostics.empty());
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
		const auto Result = Durin::MIR::Compile(Input);
		EXPECT_FALSE(Result);
		EXPECT_TRUE(Durin::GenerateMaterialProgramSlang(Result.GetShaderMap()).Source.empty());
		EXPECT_TRUE(Result.GetShaderMap().CompiledShaders.empty());
		ASSERT_FALSE(Result.Diagnostics.empty());
		EXPECT_EQ(Result.Diagnostics.front().Message, "Material compiler environment identity, target, pass contract, or dependency bounds are invalid.");
	}
}

TEST(FMaterialProgramCompilerTests, CustomNumericTextureAndResourceFreeProgramsCompileWithTheirLayouts)
{
	using namespace Durin;
	InitializeDObjectSystem();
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
	const auto Compiled = MIR::Compile(Input);
	ASSERT_TRUE(Compiled) << (Compiled.Diagnostics.empty() ? "missing diagnostic" : Compiled.Diagnostics.front().Message);
	EXPECT_EQ(Compiled.GetShaderMap().GetUniformExpressionSet().Layout.Identity.Version, CompiledMaterialRenderLayoutVersion);
	EXPECT_EQ(Compiled.GetShaderMap().GetUniformExpressionSet().Layout.Fields.size(), 4u);
	const auto& Entries = Compiled.GetShaderMap().GetCompilationOutput().Entries;
	const auto Shadow = std::ranges::find(Entries, "FSurfaceMaskedShadowFragmentShader", [](const auto& E) { return E.Shader.ShaderType; });
	ASSERT_NE(Shadow, Entries.end());
	EXPECT_EQ(Shadow->Requirements.AttributeIDs, (std::vector{FMaterialAttributeDefinitionMap::GetID(EMaterialProperty::MP_OpacityMask)}));
	EXPECT_EQ(Shadow->Requirements.ParameterIDs, (std::vector<FMaterialFieldKey>{Amount}));
	EXPECT_TRUE(Shadow->Requirements.ResourceIndices.empty());
	EXPECT_TRUE(Shadow->Requirements.bUsesMask);
	for (const auto Name : {"ShadowFragmentMain", "HitProxyFragmentMain"})
		EXPECT_FALSE(std::ranges::any_of(FindCompiledMaterialStage(Compiled.GetShaderMap(), Name).Reflection.ResourceBindings,
			[](const auto& B) { return B.Type == ERHIBindingType::Texture || B.Type == ERHIBindingType::Sampler; }));
	for (uint32 Mutation = 0; Mutation < 10; ++Mutation)
	{
		auto Broken = Compiled; auto Map = std::make_shared<FMaterialShaderMap>(Compiled.GetShaderMap()); Broken.ShaderMap = Map;
		if (Mutation == 0) Map->CompilationOutput.Entries.front().Shader.PassContractVersion--;
		if (Mutation == 1) Map->CompilationOutput.Entries.front().Shader.ShaderType = "UnknownMaterialEntry";
		if (Mutation == 2) Map->CompilationOutput.Entries.push_back(Map->CompilationOutput.Entries.back());
		if (Mutation == 3) Map->CompilationOutput.Entries.front().Shader.Target = "unsupported-target";
		if (Mutation == 4) {
			const auto Mesh = std::ranges::find_if(Map->CompilationOutput.Entries, [](const auto& E) { return E.Mesh.has_value(); });
			ASSERT_NE(Mesh, Map->CompilationOutput.Entries.end()); Mesh->Mesh->VertexFactoryType = "UnknownFactory";
		}
		if (Mutation == 5) Map->CompilationOutput.Entries.front().Requirements.ParameterIDs.push_back(FGuid::NewGuid());
		if (Mutation == 6) Map->CompilationOutput.Entries.front().Requirements.SceneTextures.push_back({});
		if (Mutation == 7) Map->CompilationOutput.Entries.front().Requirements.bUsesMask = !Map->CompilationOutput.Entries.front().Requirements.bUsesMask;
		if (Mutation == 8) Map->CompilationOutput.Entries.front().Requirements.Interpolators.push_back({.Type = EMaterialProgramValueType(255)});
		if (Mutation == 9) Map->PassContractVersion = MaterialProgramFormatVersion - 1;
		EXPECT_FALSE(ValidateMaterialCompilerResult(Broken)) << Mutation;
	}
	// A coverage-only build removes the unrelated base-color texture from its
	// whole-module layout as well as both pixel entry closures.
	auto Coverage = Input; Coverage.StaticProperties.PassUsage = 4 | 8;
	const auto CoverageProgram = MIR::Compile(Coverage);
	ASSERT_TRUE(CoverageProgram) << FormatMaterialProgramDiagnostics(CoverageProgram.Diagnostics);
	EXPECT_EQ(CoverageProgram.GetShaderMap().GetUniformExpressionSet().ActiveParameters, (std::vector<FMaterialCompilerParameterDeclaration>{{Amount, EMaterialParameterType::Scalar}}));
	EXPECT_EQ(CoverageProgram.GetShaderMap().GetUniformExpressionSet().Layout.ResourceFieldCount, 0u);

	EXPECT_EQ(Compiled.GetShaderMap().GetUniformExpressionSet().Layout.ResourceFieldCount, 1u);
	const auto& Map = Compiled.GetShaderMap();
	EXPECT_TRUE(ValidateMaterialCompiledStages(Map.CompiledShaders, Map.GetUniformExpressionSet().Layout, {}, {}, Map.RequiredEntries));
	EXPECT_FALSE(ValidateMaterialCompiledStages(Map.CompiledShaders, Map.GetUniformExpressionSet().Layout, {}, {}, GetDefaultMaterialShaderEntries()));
	EXPECT_TRUE(ValidateMaterialCompilerResult(Compiled));

	auto InvalidResult = Compiled;
	auto InvalidArtifact = std::make_shared<FMaterialShaderMap>(Compiled.GetShaderMap());
	InvalidResult.ShaderMap = InvalidArtifact;
	InvalidArtifact->CompilationOutput.UniformExpressionSet.ActiveParameters.pop_back();
	EXPECT_FALSE(ValidateMaterialCompilerResult(InvalidResult));
	EXPECT_NE(Durin::GenerateMaterialProgramSlang(Compiled.GetShaderMap()).Source.find("MaterialTexture0.Sample(MaterialSampler0"), std::string::npos);
	ReorderIndependentMaterialIRNodes(Input);
	std::ranges::reverse(Input.Parameters);
	const auto Reordered = PrepareMaterialProgram(Input);
	ASSERT_TRUE(Reordered);
	EXPECT_EQ(Reordered.Identity, Compiled.GetShaderMap().ShaderMapId);
	EXPECT_EQ(Reordered.Layout, Compiled.GetShaderMap().GetUniformExpressionSet().Layout);
	auto InvalidIR = Compiled.GetShaderMap().TranslationData->IR;
	InvalidIR.Nodes.front().Inputs = {0xffffffffu};
	EXPECT_FALSE(GenerateMaterialProgramSlang(InvalidIR, Compiled.GetShaderMap().GetUniformExpressionSet().Layout));

	Input.IR = MakeDefaultMaterialCompilerIR();
	Input.Parameters.clear();
	Input.StaticProperties = {.ShadingModel = EMaterialShadingModel::Unlit};
	const auto ResourceFree = MIR::Compile(Input);
	ASSERT_TRUE(ResourceFree) << (ResourceFree.Diagnostics.empty() ? "missing diagnostic" : ResourceFree.Diagnostics.front().Message);
	EXPECT_TRUE(ResourceFree.GetShaderMap().GetUniformExpressionSet().Layout.Fields.empty());
	for (const auto& Stage : ResourceFree.GetShaderMap().CompiledShaders)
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
	InitializeDObjectSystem();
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
	InitializeDObjectSystem();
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
	const auto Compiled = MIR::Compile(Input);
	ASSERT_TRUE(Compiled) << (Compiled.Diagnostics.empty() ? "missing diagnostic" : Compiled.Diagnostics.front().Message);
	EXPECT_TRUE(ValidateMaterialCompilerResult(Compiled));
	for (const auto& Stage : Compiled.GetShaderMap().CompiledShaders | std::views::take(4))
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
	const auto Result = MaterialBuildPrivate::FinalizeMaterialShaderMap(std::move(Translation), std::move(Output));
	ASSERT_FALSE(Result); ASSERT_EQ(Result.Diagnostics.size(), 2u);
	EXPECT_FLOAT_EQ(Result.GetShaderMap().CompileTime, 0.f);
	EXPECT_EQ(Result.Diagnostics[0].Message, "first compiler error");
	EXPECT_EQ(Result.Diagnostics[1].Message, "/Generated/Test.slang(7): second compiler error");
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
	InitializeDObjectSystem();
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

		const auto Compiled = MIR::Compile(Input);
		ASSERT_TRUE(Compiled) << (Compiled.Diagnostics.empty() ? "" : Compiled.Diagnostics.front().Message);
		for (const auto& Shader : Compiled.GetShaderMap().CompiledShaders)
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
			const auto VertexCompiled = MIR::Compile(Input);
			ASSERT_TRUE(VertexCompiled) << (VertexCompiled.Diagnostics.empty() ? "" : VertexCompiled.Diagnostics.front().Message);
			for (const auto& Shader : VertexCompiled.GetShaderMap().CompiledShaders)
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
	InitializeDObjectSystem();
	for (const bool Depth : {false, true})
	{
		SCOPED_TRACE(Depth);
		MIR::FCompilerInput Input{.IR = MakeDefaultMaterialCompilerIR()};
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
		const auto Compiled = MIR::Compile(Input);
		ASSERT_TRUE(Compiled) << FormatMaterialProgramDiagnostics(Compiled.Diagnostics);
		const auto& Map = Compiled.GetShaderMap();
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
    InitializeDObjectSystem();
    MIR::FCompilerInput Input{.IR = MakeDefaultMaterialCompilerIR()};
    ASSERT_TRUE(BuildDefaultMaterialCompilerEnvironment(Input.Environment, VulkanShaderTarget));
    const auto Baseline = MIR::Compile(Input); ASSERT_TRUE(Baseline) << FormatMaterialProgramDiagnostics(Baseline.Diagnostics);
    EXPECT_EQ(Durin::GenerateMaterialProgramSlang(Baseline.GetShaderMap()).Source.find("#define DURIN_MATERIAL_AUTHORED_SPECULAR 1"),std::string::npos);
    const auto FindGBuffer = [](const auto& Program) -> const FMaterialShaderEntryRequest& {
        return *std::ranges::find(Program.GetShaderMap().GetCompilationOutput().Entries, "FGBufferFragmentShader", [](const auto& E) { return E.Shader.ShaderType; });
    };
    Input.IR.GetAttribute(EMaterialProperty::MP_Specular).Literal = {0.f};
    const auto NonDefault = MIR::Compile(Input); ASSERT_TRUE(NonDefault) << FormatMaterialProgramDiagnostics(NonDefault.Diagnostics);
    EXPECT_NE(Durin::GenerateMaterialProgramSlang(NonDefault.GetShaderMap()).Source.find("#define DURIN_MATERIAL_AUTHORED_SPECULAR 1"),std::string::npos);
    EXPECT_EQ(FindGBuffer(Baseline).Shader.OutputLayout, FindGBuffer(NonDefault).Shader.OutputLayout);
    EXPECT_NE(Baseline.GetShaderMap().ShaderMapId,NonDefault.GetShaderMap().ShaderMapId);
    Input.IR.GetAttribute(EMaterialProperty::MP_Specular).Literal = {.5f};
    const std::string Id = "specular";
    Input.Parameters = {{Id, EMaterialParameterType::Scalar}};
    Input.IR.Nodes.push_back({.Instruction = MIR::FParameter{MIR::EParameter::Parameter, Id}, .ResultType = EMaterialProgramValueType::Float});
    auto& Specular = Input.IR.GetAttribute(EMaterialProperty::MP_Specular);
    Specular.bExpression = true; Specular.ExpressionIndex = uint32(Input.IR.Nodes.size()-1);
    const auto Dynamic = MIR::Compile(Input); ASSERT_TRUE(Dynamic) << FormatMaterialProgramDiagnostics(Dynamic.Diagnostics);
    EXPECT_NE(Durin::GenerateMaterialProgramSlang(Dynamic.GetShaderMap()).Source.find("#define DURIN_MATERIAL_AUTHORED_SPECULAR 1"),std::string::npos);
    EXPECT_EQ(Dynamic.GetShaderMap().GetUniformExpressionSet().Layout.Fields.size(), Baseline.GetShaderMap().GetUniformExpressionSet().Layout.Fields.size()+1);
    for (const auto& Entry : Dynamic.GetShaderMap().GetCompilationOutput().Entries)
        EXPECT_EQ(std::ranges::contains(Entry.Requirements.ParameterIDs,Id), Entry.Shader.ShaderType == "FSurfaceFragmentShader" || Entry.Shader.ShaderType == "FGBufferFragmentShader");
    Input.StaticProperties.ShadingModel = EMaterialShadingModel::Unlit;
    const auto Inactive = MIR::Compile(Input); ASSERT_TRUE(Inactive) << FormatMaterialProgramDiagnostics(Inactive.Diagnostics);
    EXPECT_TRUE(Inactive.GetShaderMap().GetUniformExpressionSet().Layout.Fields.empty());
    Input.StaticProperties.ShadingModel = EMaterialShadingModel::DefaultLit;
    Input.IR.Nodes[Specular.ExpressionIndex] = {.Instruction = MIR::FConstant{FMaterialProgramLiteral{.5f}},.ResultType = EMaterialProgramValueType::Float};
    const auto ExplicitDefault = MIR::Compile(Input); ASSERT_TRUE(ExplicitDefault) << FormatMaterialProgramDiagnostics(ExplicitDefault.Diagnostics);
    EXPECT_EQ(Durin::GenerateMaterialProgramSlang(ExplicitDefault.GetShaderMap()).Source.find("#define DURIN_MATERIAL_AUTHORED_SPECULAR 1"),std::string::npos);
}

TEST(FMaterialClearCoatTests, ModelAttributesReachForwardAndGBufferEntries)
{
	using namespace Durin;
	InitializeDObjectSystem();
	MIR::FCompilerInput Input{.IR = MakeDefaultMaterialCompilerIR()};
	ASSERT_TRUE(BuildDefaultMaterialCompilerEnvironment(Input.Environment, VulkanShaderTarget));
	const auto Default = MIR::Compile(Input);
	ASSERT_TRUE(Default) << FormatMaterialProgramDiagnostics(Default.Diagnostics);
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
	const auto Coat = MIR::Compile(Input);
	ASSERT_TRUE(Coat) << FormatMaterialProgramDiagnostics(Coat.Diagnostics);
	EXPECT_NE(Coat.GetShaderMap().ShaderMapId, Default.GetShaderMap().ShaderMapId);
	const auto GBuffer = [](const auto& P) -> const FMaterialShaderEntryRequest& { return *std::ranges::find(P.GetShaderMap().GetCompilationOutput().Entries, "FGBufferFragmentShader", [](const auto& E) { return E.Shader.ShaderType; }); };
	EXPECT_NE(GBuffer(Coat).Shader.OutputLayout, GBuffer(Default).Shader.OutputLayout);
	for (const auto& Entry : Coat.GetShaderMap().GetCompilationOutput().Entries)
	{
		const bool Pixel = Entry.Shader.ShaderType == "FSurfaceFragmentShader" || Entry.Shader.ShaderType == "FGBufferFragmentShader";
		EXPECT_EQ(std::ranges::contains(Entry.Requirements.ParameterIDs, WeightId), Pixel);
		EXPECT_EQ(std::ranges::contains(Entry.Requirements.ParameterIDs, RoughId), Pixel);
	}
	Input.StaticProperties.BlendMode = EMaterialBlendMode::Masked;
	const auto Masked = MIR::Compile(Input);
	ASSERT_TRUE(Masked) << FormatMaterialProgramDiagnostics(Masked.Diagnostics);
	Input.StaticProperties.BlendMode = EMaterialBlendMode::Translucent;
	EXPECT_FALSE(MIR::Compile(Input));
	Input.StaticProperties.BlendMode = EMaterialBlendMode::Opaque;
	Input.StaticProperties.ShadingModel = EMaterialShadingModel::DefaultLit;
	const auto Inactive = MIR::Compile(Input);
	ASSERT_TRUE(Inactive) << FormatMaterialProgramDiagnostics(Inactive.Diagnostics);
	EXPECT_TRUE(Inactive.GetShaderMap().GetUniformExpressionSet().Layout.Fields.empty());
}

TEST(FMaterialSingleLayerWaterTests, SharedVerticesSupplyPrimitiveIdForCustomOutputOnly)
{
	using namespace Durin;
	using Type = EMaterialProgramValueType;
	InitializeDObjectSystem();
	MIR::FCompilerInput Input{.IR = MakeDefaultMaterialCompilerIR()};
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
		const auto Compiled = MIR::Compile(Input);
		ASSERT_TRUE(Compiled) << FormatMaterialProgramDiagnostics(Compiled.Diagnostics);
	}
}

TEST(FMaterialSingleLayerWaterTests, TypedWaterOutputCompilesWithPassSpecificRequirements)
{
	using namespace Durin;
	using P = EMaterialProperty;
	InitializeDObjectSystem();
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
		const auto Compiled = MIR::Compile(Capture.Snapshot->Input);
		ASSERT_TRUE(Compiled) << FormatMaterialProgramDiagnostics(Compiled.Diagnostics);
		const auto& Entries = Compiled.GetShaderMap().GetCompilationOutput().Entries;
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
	EXPECT_FALSE(std::ranges::contains(ShadowTranslation.RequiredEntries, "FSingleLayerWaterFragmentShader", &FMaterialShaderVariant::ShaderType));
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
	const auto Translation = MaterialBuildPrivate::TranslateMaterialInput(Input);
	ASSERT_TRUE(Translation);
	auto Requests = MakeMaterialShaderStageRequests(Translation);
	ASSERT_FALSE(Requests.empty());
	FShaderCompilerOutput Batch{.Status = EShaderBuildStatus::Ok};
	const auto Original = GenerateShaderParameterDeclaration("ConstantBuffer<MaterialUniform>", "Material");
	constexpr std::string_view Relocated = "[[vk::binding(11, 2)]] ConstantBuffer<MaterialUniform> Material;\n";
	for (auto& Request : Requests)
	{
		const auto Position = Request.Source.find(Original);
		ASSERT_NE(Position, std::string::npos);
		Request.Source.replace(Position, Original.size(), Relocated);
		Request.VirtualPath = "/Generated/AllocationIndependence/" + FXxHash128::HashBuffer(Request.Source).ToString();
		auto Output = FShaderCompilingManager::Get().CompileGeneratedSync(Request);
		ASSERT_TRUE(Output) << FormatShaderCompilerErrors(Output.Errors);
		ASSERT_EQ(Output.CompiledShaders.size(), 1u);
		Batch.CompiledShaders.push_back(std::move(Output.CompiledShaders.front()));
	}
	const auto Accepted = MaterialBuildPrivate::FinalizeMaterialShaderMap(Translation, std::move(Batch));
	ASSERT_TRUE(Accepted) << FormatMaterialProgramDiagnostics(Accepted.Diagnostics);
	ASSERT_TRUE(ValidateMaterialCompilerResult(Accepted));
	bool FoundMaterial = false;
	for (const auto& Entry : Accepted.GetShaderMap().GetCompilationOutput().Entries)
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
    const auto Compiled = MIR::Compile(Input);
    ASSERT_TRUE(Compiled) << FormatMaterialProgramDiagnostics(Compiled.Diagnostics);
    const auto& Map = Compiled.GetShaderMap();
    const auto Entry = std::ranges::find_if(Map.GetCompilationOutput().Entries, [](const auto& E) { return !E.Bindings.empty(); });
    ASSERT_NE(Entry, Map.GetCompilationOutput().Entries.end());
    const auto Slot = Entry - Map.GetCompilationOutput().Entries.begin();
    const auto& Types = FShaderType::GetTypeList();
    const auto Type = std::ranges::find_if(Types, [&](const auto* T) { return T->GetName() == Entry->Shader.ShaderType; });
    ASSERT_NE(Type, Types.end());
    const FShaderType* RuntimeType = *Type;
    const auto* Descriptor = FindMaterialShaderEntry(Entry->Shader.ShaderType);
    ASSERT_NE(Descriptor, nullptr);
    FMeshMaterialShaderMapCompileInput Admission{
        .Identity = Entry->Shader.Material, .Target = Map.Target,
        .VertexFactoryType = Descriptor->VertexFactory ? Descriptor->VertexFactory() : nullptr,
        .AcceptedMap = Compiled.ShaderMap, .bCreateRHIShaders = false};
    Admission.ShaderTypes.AddShaderType(RuntimeType, Entry->Shader.PermutationId);
    Admission.CompileOptions.Target = VulkanShaderTarget;
    FMeshMaterialShaderMap RuntimeMap;
    const auto Admitted = FMeshMaterialShaderMap::TryCompileSync(Admission, RuntimeMap);
    ASSERT_TRUE(Admitted) << Admitted.Error;
    Admission.Identity.RenderLayout.Id = FGuid{};
    EXPECT_FALSE(FMeshMaterialShaderMap::TryCompileSync(Admission, RuntimeMap));
    EXPECT_FALSE(RuntimeMap);
    for (uint32 Mutation = 0; Mutation < 17; ++Mutation)
    {
        SCOPED_TRACE(Mutation);
        auto Bad = Compiled;
        auto Artifact = std::make_shared<FMaterialShaderMap>(Map);
        Bad.ShaderMap = Artifact;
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
        EXPECT_FALSE(ValidateMaterialCompilerResult(Bad));
    }
    auto Reordered = Compiled;
    auto ReorderedMap = std::make_shared<FMaterialShaderMap>(Map);
    Reordered.ShaderMap = ReorderedMap;
    const auto Multi = std::ranges::find_if(ReorderedMap->CompilationOutput.Entries, [](const auto& E) { return E.Bindings.size() > 1; });
    ASSERT_NE(Multi, ReorderedMap->CompilationOutput.Entries.end());
    std::ranges::reverse(Multi->Bindings);
    EXPECT_FALSE(ValidateMaterialCompilerResult(Reordered));
    FShaderReflectionData Empty;
    EXPECT_FALSE(ValidateMaterialShaderBindings(Empty, "FHitProxyFragmentShader", EShaderFrequency::Fragment, {}, {}));
    EXPECT_FALSE(ValidateMaterialShaderBindings(Empty, "FPostProcessMaterialShader", EShaderFrequency::Fragment, {}, {}));
}
