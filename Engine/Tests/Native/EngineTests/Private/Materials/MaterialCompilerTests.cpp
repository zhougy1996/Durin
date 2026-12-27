#include "../../../../../Source/Runtime/Engine/Private/Materials/MaterialUniformExpressionBuilder.h"
#include "Materials/MaterialParameterCollection.h"
#include "../../../../../Source/Runtime/Engine/Private/Materials/MaterialCookedProgram.h"
#include "Serialization/BinaryFormat.h"
#include "../../../../../Source/Runtime/Engine/Private/Materials/MaterialPreshaderSerialization.h"
#include "Materials/MaterialCompilationConfiguration.h"
#include "Materials/MaterialFunctionTypes.h"
#include "Serialization/Archive.h"
#include "Misc/TargetIdentity.h"
#include "ShaderBuildTrace.h"
#include "Misc/Paths.h"
#include "MaterialUniformTestSupport.h"
#include "../../../../../Source/Runtime/Engine/Private/Materials/MaterialIRBuilder.h"
#include "../../../../../Source/Runtime/Engine/Private/Materials/MaterialValueBuilder.h"
#include "../../../../../Source/Runtime/Engine/Private/Materials/MaterialNumericOperations.h"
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
#include "Materials/MaterialProgramCompiler.h"
#include "MetalShaderFormat.h"
#include "Materials/MaterialShaderMap.h"
#include "AssetForge/Builtins/PBRMaterialParameters.h"
#include "MaterialProgramTestFixture.h"
#include "Materials/MaterialTranslatedProgram.h"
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
		return *std::ranges::find(Map.CompiledShaders, Name, [](const auto& Product) { return Product->SourceEntryPoint; });
	}

}


TEST(FMaterialSceneTextureTests, BlendCompatibilityRejectsMissingPrograms)
{
	using namespace Durin;
	FMaterialShaderMap A, B;
	EXPECT_FALSE(FMaterialShaderMap::CanBlendPostProcessPrograms(nullptr, &B));
	EXPECT_FALSE(FMaterialShaderMap::CanBlendPostProcessPrograms(&A, nullptr));
	EXPECT_FALSE(FMaterialShaderMap::CanBlendPostProcessPrograms(&A, &B));
	A.ShaderMapId.Digest.HashLow = 1;
	B.ShaderMapId.Digest.HashLow = 2;
	EXPECT_FALSE(FMaterialShaderMap::CanBlendPostProcessPrograms(&A, &B));
	B.ShaderMapId = A.ShaderMapId;
	EXPECT_FALSE(FMaterialShaderMap::CanBlendPostProcessPrograms(&A, &B));
}

TEST(FMaterialCompilerTests, DetachedTextBudgetAppliesBeforeDeadCodeElimination)
{
	using namespace Durin;
	auto Input = MakeSyntheticMaterialCompilerInput();

	const auto Call = MIR::FShaderFunctionCall({.Result = {EMaterialProgramValueType::Float},
		.Body = std::string(MaterialProgramMaxStringBytes - 9, ' ') + "return 0;"}, {});
	ASSERT_TRUE(Call.IsValid());
	const auto Build = [&](bool ExtraByte) {
		Testing::FDetachedGraph Graph;
		for (size_t I = 0; I < MaterialProgramMaxInputTextBytes / MaterialProgramMaxStringBytes; ++I)
			Graph.Append(Call);
		if (ExtraByte) Graph.Append(MIR::FParameter{EMaterialProgramValueType::Float, MIR::EParameter::Parameter, "X"});
		return Graph.Freeze();
	};
	Input.IR = Build(false);
	ASSERT_TRUE(Durin::Testing::TranslateMaterial(Input));
	Input.IR = Build(true);
	const auto Rejected = Durin::Testing::TranslateMaterial(Input);
	ASSERT_FALSE(Rejected);
	ASSERT_FALSE(Rejected.Diagnostics.empty());
	EXPECT_FALSE(Rejected.Diagnostics.front().Message.empty());
}

TEST(FMaterialCompilerTests, GeneratedSourceBudgetRejectsOneExtraByteWithoutPublishing)
{
	using namespace Durin;
	using Type = EMaterialProgramValueType;
	const auto Build = [](size_t Padding) {
		auto Input = MakeSyntheticMaterialCompilerInput();
		Input.Parameters.clear();
		Testing::FDetachedGraph Graph;
		MIR::FValueBuilder E(Graph.Module);
		MIR::FValueRef Previous = nullptr;
		for (uint32 I = 0; I < MaterialProgramMaxDepth; ++I)
		{
			MIR::FShaderFunction Function{.Result = {Type::Float}};
			if (I) Function.Parameters.push_back(Type::Float);
			Function.Body = std::format("return {}; // {}", I ? "arg0" : "0.0", I);
			const auto Count = std::min(Padding, MaterialProgramMaxStringBytes - Function.Body.size());
			Function.Body.append(Count, ' ');
			Padding -= Count;
			const std::array Args{Previous};
			Previous = E.Emit(MIR::FShaderFunctionCall(std::move(Function)), std::span<const MIR::FValueRef>(Args).first(I ? 1 : 0)).value();
		}
		EXPECT_EQ(Padding, 0u);
		auto& Root = Graph.Roots.Attribute(EMaterialProperty::MP_Roughness);
		Root.bExpression = true;
		Root.ExpressionIndex = E.BindRoot(Previous).value();
		Input.IR = Graph.Freeze();
		return Input;
	};
	// Calibrate against the real generator so changes in boilerplate do not pin source bytes.
	const auto Size = [](const MIR::FCompilerInput& Input) {
		const auto Requests = Durin::Testing::InspectStageRequests(Durin::Testing::TranslateMaterial(Input));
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
	auto Translation = Testing::TranslateMaterial(Oversized);
	ASSERT_TRUE(Translation);
	auto Jobs = PrepareMaterialShaderJobs(Translation);
	ASSERT_FALSE(Jobs);
	EXPECT_TRUE(Jobs.error().contains("Generated material Slang exceeds"));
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
		MIR::FModuleRoots Roots;
		if (Case == 0) Roots.AttributeRoots.pop_back();
		if (Case == 1) Roots.AttributeRoots.back().AttributeID = Roots.AttributeRoots.front().AttributeID;
		if (Case == 2) Roots.AttributeRoots.front().AttributeID = {99,98,97,96};
		if (Case == 3) Roots.AttributeRoots.front().Type = EMaterialProgramValueType::Float;
		if (Case == 4) Roots.Attribute(EMaterialProperty::MP_WorldPositionOffset).LegalStages = EMaterialEvaluationStage::Pixel;
		if (Case == 5) Roots.CustomOutputRoots.push_back(Roots.AttributeRoots.front());
		if (Case == 6) Roots.CustomOutput(SingleLayerWater::Scattering).Type = EMaterialProgramValueType::Float;
		Input.IR = MIR::FModuleBuilder{}.Freeze(Roots);
		const auto Invalid = Durin::Testing::TranslateMaterial(Input);
		EXPECT_FALSE(Invalid);
		EXPECT_FALSE(Invalid.Diagnostics.empty());
		EXPECT_TRUE(Invalid.Evaluation.LiveNodes.empty());
	}
}

TEST(FMaterialAttributeContractTests, GuidRootOrderPreservesSource)
{
	using namespace Durin;
	auto Input = MakeSyntheticMaterialCompilerInput();
	MIR::FModuleRoots Roots;
	Input.IR = MIR::FModuleBuilder{}.Freeze(Roots);
	const auto First = Durin::Testing::TranslateMaterial(Input);
	ASSERT_TRUE(First);
	std::ranges::reverse(Roots.AttributeRoots);
	Input.IR = MIR::FModuleBuilder{}.Freeze(Roots);
	const auto Reordered = Durin::Testing::TranslateMaterial(Input);
	ASSERT_TRUE(Reordered);
	EXPECT_EQ(Durin::Testing::InspectMaterialSource(First).Source, Durin::Testing::InspectMaterialSource(Reordered).Source);
}

namespace Durin
{
	DURIN_IMPLEMENT_VERTEX_FACTORY_PARAMETER_TYPE(FM15Binding, EShaderFrequency::Fragment, FM15VFParameterOwner);
}

namespace
{
	// The two factories use identical fragment code but supply different draw values.
	struct FPassBinding final : FM15Binding
	{
		const FVertexFactoryType* Factory = nullptr;
		auto GetType() const -> const FVertexFactoryType& override { return *Factory; }
	};

	auto PassFactoryDescription() -> FVertexFactoryShaderDescription
	{
		auto D = GetM15TestFactory()->GetShaderDescription();
		D.ShouldCompile = [](const FShaderPermutationParameters& P) {
			if (P.Frequency == EShaderFrequency::Fragment) return P.EntryPoint == "M15FragmentMain";
			return P.VertexFactoryType->GetName() != "PassFactoryB" || P.ShaderType->GetName() != "CoverageVS";
		};
		return std::move(D).RegisterParameters<FM15Binding, EShaderFrequency::Fragment>();
	}

	class FPassVertex : public FMeshMaterialShader
	{
	public:
		using FMeshMaterialShader::FMeshMaterialShader;
		static constexpr auto ResolveStaticUniform = RendererPrivate::ResolveSurfaceStaticUniform;
		static auto GetMaterialCompilationDescription() -> FMaterialShaderEntryDescriptor
		{
			return {.Entry = EMaterialShaderEntry::LocalVertex,
				.GetRequiredProperties = MaterialShaderInputs::WorldPositionOffset,
				.GeometryUsage = 16, .PassUsage = 3, .PermutationId = 37, .AdditionalPermutationIds = {38}};
		}
	};
	template<uint8 Pass>
	class TPassFragment : public FMeshMaterialShader
	{
	public:
		using FMeshMaterialShader::FMeshMaterialShader;
		static constexpr auto ResolveStaticUniform = nullptr;
		static auto GetMaterialCompilationDescription() -> FMaterialShaderEntryDescriptor
		{
			return {.Entry = EMaterialShaderEntry::Forward,
				.GetRequiredProperties = [](const FMaterialStaticProperties&) { return std::vector<EMaterialProperty>{}; },
				.GeometryUsage = 16, .PassUsage = Pass, .PassSource = "Tests/M15MaterialEntry"};
		}
		static auto ShouldCompileMaterialPermutation(const FMaterialShaderPermutationParameters& P) -> bool
		{
			return P.VertexFactoryType && P.VertexFactoryType->GetName().starts_with("PassFactory");
		}
		static auto ModifyMaterialCompilationEnvironment(const FMaterialShaderPermutationParameters& P,
			FShaderCompileOptions& Options) -> void
		{
			if (P.Quality == EMaterialQualityLevel::Low) Options.Macros.emplace_back("M15_OMIT_OFFSET", "1");
		}
	};
}

TEST(FMaterialShaderStageTests, MeshPassSelectsExplicitVariantsAndBindsSharedFragmentPerFactory)
{
	using namespace Durin;
	static const FVertexFactoryType A("PassFactoryA", EVertexFactoryFlags::None, nullptr, PassFactoryDescription());
	static const FVertexFactoryType B("PassFactoryB", EVertexFactoryFlags::None, nullptr, PassFactoryDescription());
	constexpr auto Path = "/Engine/Tests/M15MaterialEntry";
	static const auto ForwardVS = MakeMeshMaterialShaderType<FPassVertex>("ForwardVS", Path, EShaderFrequency::Vertex,
		"VertexMain", FM15TestVertexShader::GetParametersMetadata());
	static const auto CoverageVS = MakeMeshMaterialShaderType<FPassVertex>("CoverageVS", Path, EShaderFrequency::Vertex,
		"VertexMain", FM15TestVertexShader::GetParametersMetadata());
	static const auto Forward = MakeMeshMaterialShaderType<TPassFragment<1>>("ForwardPS", Path, EShaderFrequency::Fragment, "M15FragmentMain");
	static const auto Coverage = MakeMeshMaterialShaderType<TPassFragment<2>>("CoveragePS", Path, EShaderFrequency::Fragment, "M15FragmentMain");
	static const FMeshMaterialShaderPass ForwardA(A, ForwardVS, 1, 37), ForwardB(B, ForwardVS, 1, 37);
	static const FMeshMaterialShaderPass CoverageA(A, CoverageVS, 2, 38), CoverageB(B, CoverageVS, 2, 38);

	auto Input = MakeSyntheticMaterialCompilerInput();
	Input.StaticProperties.GeometryUsage = 16;
	Input.StaticProperties.PassUsage = 3;
	ASSERT_TRUE(BuildDefaultMaterialCompilerEnvironment(Input.Environment, VulkanShaderTarget));
	Input.Environment.Quality = EMaterialQualityLevel::High;
	std::vector<FMaterialProgramDiagnostic> Diagnostics;
	const auto Map = Testing::CompileMaterial(Input, &Diagnostics);
	ASSERT_TRUE(Map) << FormatMaterialProgramDiagnostics(Diagnostics);
	auto Buffer = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create("PassOffset", 64, 16, EBufferUsageFlags::UniformBuffer));
	FMaterialShaderTypes Types;
	FMaterialShaders Shaders;
	std::optional<uint32> Shared;
	for (const auto* Factory : {&A, &B})
	{
		ASSERT_TRUE(Types.SelectMeshPass(*Factory, Forward));
		ASSERT_TRUE(Map->TryGetShaders(Types, Factory, Shaders));
		const auto* Vertex = Shaders.GetMeshShader(EShaderFrequency::Vertex);
		EXPECT_EQ(Vertex->GetType(), &ForwardVS);
		EXPECT_EQ(Vertex->GetPermutationId(), 37u);
		const auto* Fragment = Shaders.GetMeshShader(EShaderFrequency::Fragment);
		EXPECT_EQ(Fragment->GetVertexFactoryType(), Factory);
		if (Shared) EXPECT_EQ(*Shared, Fragment->GetResourceIndex());
		Shared = Fragment->GetResourceIndex();
		FPassBinding Binding;
		Binding.Factory = Factory;
		Binding.Offset = {Buffer.GetReference(), Factory == &A ? 16u : 32u, 16};
		std::vector<FRHIShaderParameterResource> Submitted;
		ASSERT_TRUE(Fragment->GetElementShaderBindings(Binding, Submitted));
		ASSERT_EQ(Submitted.size(), 1u);
		EXPECT_EQ(Submitted.front().Offset, Binding.Offset.Offset);
		Binding.Factory = Factory == &A ? &B : &A;
		EXPECT_FALSE(Fragment->GetElementShaderBindings(Binding, Submitted));
	}
	ASSERT_TRUE(Types.SelectMeshPass(A, Coverage));
	ASSERT_TRUE(Map->TryGetShaders(Types, &A, Shaders));
	EXPECT_EQ(Shaders.GetMeshShader(EShaderFrequency::Vertex)->GetType(), &CoverageVS);
	EXPECT_EQ(Shaders.GetMeshShader(EShaderFrequency::Vertex)->GetPermutationId(), 38u);
	EXPECT_FALSE(Map->TryGetShaders(Types, &B, Shaders));
	EXPECT_FALSE(Map->FindShaderIndex(Coverage, &B, 0));
	EXPECT_FALSE(Map->FindShaderIndex(CoverageVS, &B, 38));
	EXPECT_NE(Map->FindShaderIndex(ForwardVS, &A, 37), Map->FindShaderIndex(CoverageVS, &A, 38));

	Input.Environment.Quality = EMaterialQualityLevel::Low;
	EXPECT_FALSE(Testing::CompileMaterial(Input, &Diagnostics));
	EXPECT_TRUE(FormatMaterialProgramDiagnostics(Diagnostics).contains("M15Offset")) << FormatMaterialProgramDiagnostics(Diagnostics);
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
	EXPECT_NE(Map.CompiledShaders[*First].GetCodeHash(), Map.CompiledShaders[*Second].GetCodeHash());
	EXPECT_TRUE(Map.IsComplete(Map.RequiredEntries));
	const FShaderType* ShaderType = &Type;
	for (const uint32 Permutation : {37u, 38u})
	{
		FMaterialShaderTypes Request;
		Request.AddShaderType(ShaderType, Permutation);

		FMaterialShaders Runtime;
		ASSERT_TRUE(Compiled->TryGetShaders(Request, Factory, Runtime));
	}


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
	const auto Translation = Durin::Testing::TranslateMaterial(Input);
	ASSERT_TRUE(Translation);
	ASSERT_EQ(Translation.Selection->GetVariants().size(), 2u);
	EXPECT_TRUE(std::ranges::contains(Translation.Selection->GetVariants(), std::string("FM15TestVertexShader"), &FMaterialShaderVariant::ShaderType));
	const auto Requests = Durin::Testing::InspectStageRequests(Translation);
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
	EXPECT_EQ(Entry->VertexFactoryType, "M15TestVertexFactory");
	const FShaderType* Type = &FM15TestVertexShader::StaticType();
	FMaterialShaderTypes Admission;
	Admission.AddShaderType(Type, 37);

	FMaterialShaders Accepted;
	ASSERT_TRUE(Compiled->TryGetShaders(Admission, GetM15TestFactory(), Accepted));
    ASSERT_TRUE(Accepted);
    const auto* Runtime = TMaterialShaderRef<FM15TestVertexShader>(Accepted).GetShader();
    ASSERT_NE(Runtime, nullptr);
    const auto& Bindings = Runtime->GetShaderMap()->GetResource()->GetStage(Runtime->GetResourceIndex())->Descriptors;
    const auto Offset = std::ranges::find_if(Bindings, [](const auto& Slot) {
        return Slot.Type == ERHIBindingType::UniformBuffer && Slot.StaticUniform.Slot == ERHIUniformBufferStaticSlot::Count;
    });
    ASSERT_NE(Offset, Bindings.end());
    auto Buffer = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create("VFExtension", 64, 16, EBufferUsageFlags::UniformBuffer));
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
	const auto Local = ResolveMaterialShaderEntry({"FStaticMeshVertexShader", 0, "LocalVertexFactory"});
	ASSERT_TRUE(Local && Local->VertexFactory);
	EXPECT_FALSE(Map.FindShaderIndex(**LocalType, Local->VertexFactory, Local->PermutationId));
	EXPECT_FALSE(Map.FindShaderIndex(*Type, Local->VertexFactory, Admission.GetPermutationId(EShaderFrequency::Vertex)));
	EXPECT_FALSE(Compiled->TryGetShaders(Admission, Local->VertexFactory, Accepted));
	Input.Environment.Quality = EMaterialQualityLevel::High;
	EXPECT_FALSE(std::ranges::contains(SelectMaterialShaderEntries(Input.StaticProperties, Input.IR.GetDomain(), Input.Environment.GetShaderSelection()), std::string("FM15TestVertexShader"), &FMaterialShaderVariant::ShaderType));
	Input.Environment.Quality = EMaterialQualityLevel::Low;
	Input.StaticProperties.GeometryUsage = 9;
	const auto SameEntry = Testing::CompileMaterial(Input);
	ASSERT_TRUE(SameEntry);
	EXPECT_EQ(std::ranges::count(SameEntry->CompiledShaders, std::string("VertexMain"), [](const auto& Product) { return Product->SourceEntryPoint; }), 2);
	EXPECT_TRUE(SameEntry->TryGetShaders(Admission, GetM15TestFactory(), Accepted));

}

TEST(FMaterialShaderStageTests, UnrelatedPixelViewReadsDoNotMakeCoverageOrVertexEntriesViewDependent)
{
	using namespace Durin;
	MIR::FCompilerInput Input;
	ASSERT_TRUE(BuildDefaultMaterialCompilerEnvironment(Input.Environment));
	Testing::FDetachedGraph Graph;
	Graph.Append(MIR::FExternal{EMaterialProgramValueType::Float, MIR::EExternal::Time, {}});
	Graph.Append(MIR::FComposite{EMaterialProgramValueType::Float3, MIR::EComposite::Splat3, {0}});
	auto& Root = Graph.Roots.Attribute(EMaterialProperty::MP_EmissiveColor); Root.bExpression = true; Root.ExpressionIndex = 1;
	Input.IR = Graph.Freeze();
	const auto Translation = Durin::Testing::TranslateMaterial(Input);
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
	const MIR::FShaderFunctionCall Call({{Type::Float, Stage::Pixel}, {Type::Float2}, "return arg0.x;"}, {0});
	const auto Resolve = [&](Type Input, Stage Available) {
		return ResolveMaterialProgramNodeSemantics(Call, std::array{FMaterialValueSemantics{Input, Available}});
	};
	const auto Valid = Resolve(Type::Float2, Stage::Both);
	ASSERT_TRUE(Valid);
	EXPECT_EQ(Valid->Stages, Stage::Pixel);
	EXPECT_FALSE(Resolve(Type::Float2, Stage::Vertex));
	EXPECT_FALSE(Resolve(Type::Float, Stage::Both));
	EXPECT_FALSE(ResolveMaterialProgramNodeSemantics(Call, {}));
	EXPECT_FALSE(GetMaterialProgramNodeSignature(MIR::FShaderFunctionCall{Call.GetDefinition(), {}}));
	EXPECT_FALSE(MIR::FShaderFunctionCall({{}, {Type::Texture2D}, "return 0;"}, {}).IsValid());
	EXPECT_FALSE(MIR::FShaderFunctionCall({{}, {}, "#include \"other\""}, {}).IsValid());
	EXPECT_FALSE(MIR::FShaderFunctionCall({{}, std::vector<Type>(MaterialProgramMaxNodeInputCount + 1), "return 0;"}, {}).IsValid());
}

TEST(FMaterialShaderFunctionTests, SharedCallsAreEmittedOnceAndSourceChangesInvalidateOnlyUsers)
{
	using namespace Durin;
	using Type = EMaterialProgramValueType;
	MIR::FCompilerInput Input;
	ASSERT_TRUE(BuildDefaultMaterialCompilerEnvironment(Input.Environment));
	const auto Build = [&](std::string Body) {
		Testing::FDetachedGraph Graph;
		MIR::FValueBuilder E(Graph.Module);
		const auto Time = E.Emit(MIR::FExternal{Type::Float, MIR::EExternal::Time}).value();
		const auto Call = [&] {
			return E.Emit(MIR::FShaderFunctionCall({{Type::Float3}, {Type::Float}, Body}), {Time}).value();
		};
		const auto Sum = E.Emit(MIR::FOperator{Type::Float3, MIR::EOperator::Add}, {Call(), Call()}).value();
		auto& Root = Graph.Roots.Attribute(EMaterialProperty::MP_EmissiveColor);
		Root.bExpression = true;
		Root.ExpressionIndex = E.BindRoot(Sum).value();
		Input.IR = Graph.Freeze();
	};
	Build("return arg0.xxx;");
	const auto Original = Durin::Testing::TranslateMaterial(Input);
	ASSERT_TRUE(Original) << FormatMaterialProgramDiagnostics(Original.Diagnostics);
	ASSERT_EQ(Original.IR.GetValues().size(), 3u);
	const auto Before = Durin::Testing::InspectStageRequests(Original);
	ASSERT_FALSE(Before.empty());
	Build("return -arg0.xxx;");
	const auto Changed = Durin::Testing::TranslateMaterial(Input);
	ASSERT_TRUE(Changed);
	const auto After = Durin::Testing::InspectStageRequests(Changed);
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
	ASSERT_TRUE(BuildDefaultMaterialCompilerEnvironment(Input.Environment));
	const auto Build = [](uint32 ColorIndex) {
		Testing::FDetachedGraph Graph;
		const auto Color = Graph.Add(MIR::FCustomDataRead{EMaterialProgramValueType::Float3, ColorIndex, MIR::ECustomData::InstanceCustomData});
		const auto Offset = Graph.Add(MIR::FCustomDataRead{EMaterialProgramValueType::Float3, 29, MIR::ECustomData::PrimitiveCustomData});
		Graph.Roots.Attribute(EMaterialProperty::MP_EmissiveColor).bExpression = true;
		Graph.Roots.Attribute(EMaterialProperty::MP_EmissiveColor).ExpressionIndex = Color;
		Graph.Roots.Attribute(EMaterialProperty::MP_WorldPositionOffset).bExpression = true;
		Graph.Roots.Attribute(EMaterialProperty::MP_WorldPositionOffset).ExpressionIndex = Offset;
		return Graph.Freeze();
	};
	Input.IR = Build(3);

	const auto Compiled = Testing::CompileMaterial(Input);
	ASSERT_TRUE(Compiled);

	EXPECT_EQ(Compiled->GetUniformExpressionSet().InputCount(), 0u);
	EXPECT_NE(Testing::InspectMaterialSource(Testing::TranslateMaterial(Input)).Source.find("nointerpolation float4 customInstanceData"), std::string::npos);
	for (uint32 Width = 0; Width < 4; ++Width)
	{
		const auto Type = static_cast<EMaterialProgramValueType>(Width);
		EXPECT_TRUE(GetMaterialProgramNodeSignature(MIR::FCustomDataRead{Type, 31 - Width, MIR::ECustomData::InstanceCustomData}));
		EXPECT_FALSE(GetMaterialProgramNodeSignature(MIR::FCustomDataRead{Type, 32 - Width, MIR::ECustomData::InstanceCustomData}));
	}
	auto Changed = Input;
	Changed.IR = Build(4);
	const auto First = Durin::Testing::TranslateMaterial(Input), Second = Durin::Testing::TranslateMaterial(Changed);
	ASSERT_TRUE(First && Second);
	EXPECT_NE(Durin::Testing::InspectMaterialSource(First).Source, Durin::Testing::InspectMaterialSource(Second).Source);
}

TEST(FMaterialShaderStageTests, GeometryPassSelectionProducesExactStageRequests)
{
	using namespace Durin;
	MIR::FCompilerInput Input;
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

				const auto Translation = Durin::Testing::TranslateMaterial(Input);
				ASSERT_TRUE(Translation);
				const auto Requests = Durin::Testing::InspectStageRequests(Translation);
				size_t Expected = std::popcount(uint8((Geometry & 3) ? EffectivePasses : (EffectivePasses & 2)));
				if (EffectivePasses)
				{
					Expected += bool(Geometry & 1) + bool(Geometry & 2);
				}
				const FMaterialShaderSelectionContext Context{Input.Environment.Target, EMaterialQualityLevel::High, ERHIFeatureLevel::SM5, Editor};
				EXPECT_EQ(SelectMaterialShaderEntries(Input.StaticProperties, EMaterialDomain::Surface, Context),
					Translation.Selection->GetVariants());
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

TEST(FMaterialShaderStageTests, PixelEditsHitWarmVertexCacheAndRequiredSetsAdmitAtomically)
{
	using namespace Durin;
	struct FCacheScope
	{
		std::string Previous = FPaths::DerivedDataCacheDir();
		~FCacheScope() { FPaths::SetDerivedDataCacheDir(Previous); }
	};
	std::optional<FCacheScope> Cache;
	if (const auto* Root = std::getenv("DURIN_MATERIAL_STAGE_DDC"))
	{
		Cache.emplace();
		FPaths::SetDerivedDataCacheDir(Root);
	}
	MIR::FCompilerInput Input;
	ASSERT_TRUE(BuildDefaultMaterialCompilerEnvironment(Input.Environment));
	Input.Environment.BaseMaterialId = FGuid{0x58A0, 0, 0, 1};
	ShaderBuildPrivate::FScopedStageTrace Trace;
	const auto Cold = Testing::CompileMaterial(Input);
	ASSERT_TRUE(Cold);
	std::set<FXxHash128> UniqueCode;
	EXPECT_LT(Cold->CompiledShaders.size(), Cold->RequiredEntries.size());
	size_t InstanceCount = 0;
	for (const auto& Stage : Cold->CompiledShaders) UniqueCode.insert(Stage.GetCodeHash());
	EXPECT_EQ(UniqueCode.size(), Cold->CompiledShaders.size());
	const auto FirstEvents = Trace.Drain();
	const auto Warm = Testing::CompileMaterial(Input);
	ASSERT_EQ(Warm, Cold);
	EXPECT_TRUE(Trace.Drain().empty());
	Input.Environment.BaseMaterialId = FGuid{0x58A0, 0, 0, 2};
	MIR::FModuleRoots PixelRoots;
	PixelRoots.Attribute(EMaterialProperty::MP_Roughness).Literal.X = 0.4876123f;
	Input.IR = MIR::FModuleBuilder{}.Freeze(PixelRoots);
	const auto Pixel = Testing::CompileMaterial(Input);
	ASSERT_TRUE(Pixel);
	EXPECT_NE(Cold->ShaderMapId, Pixel->ShaderMapId);
	const auto Events = Trace.Drain();
	using ShaderBuildPrivate::EStageEvent;
	const auto Report = [](std::string_view Phase, const auto& Samples) {
		for (const auto& Event : Samples)
			std::cout << "[MaterialStage] " << Phase << ' ' << Event.Entry << ' '
				<< std::array{"request", "memory", "ddc", "backend"}[static_cast<size_t>(Event.Kind)] << '\n';
	};
	EXPECT_EQ(std::ranges::count(FirstEvents, EStageEvent::Request, &ShaderBuildPrivate::FStageEvent::Kind),
		Cold->CompiledShaders.size());
	Report("first", FirstEvents);
	Report("pixel", Events);
	FMaterialShaderMap::ClearCache();
	const auto Replay = Testing::CompileMaterial(Input);
	ASSERT_TRUE(Replay);
	const auto ReplayEvents = Trace.Drain();
	Report("replay", ReplayEvents);
	EXPECT_EQ(std::ranges::count(ReplayEvents, EStageEvent::MemoryHit, &ShaderBuildPrivate::FStageEvent::Kind), Replay->CompiledShaders.size());
	ASSERT_EQ(std::ranges::count(Events, EStageEvent::Request, &ShaderBuildPrivate::FStageEvent::Kind), Pixel->CompiledShaders.size());
	for (const auto& Event : Events)
		if (Event.Frequency == EShaderFrequency::Vertex)
			EXPECT_NE(Event.Kind, EStageEvent::BackendCompile) << Event.Entry;
	for (size_t Index = 0; Index < Cold->CompiledShaders.size(); ++Index)
	{
		const auto& A = Cold->CompiledShaders[Index]; const auto& B = Pixel->CompiledShaders[Index];
		if (A->Frequency == EShaderFrequency::Vertex)
		{
			EXPECT_EQ(A.GetCodeHash(), B.GetCodeHash());
			EXPECT_TRUE(std::ranges::any_of(Events, [&](const auto& Event) {
				return Event.Entry == A->SourceEntryPoint &&
					(Event.Kind == EStageEvent::MemoryHit || Event.Kind == EStageEvent::DerivedDataHit);
			}));
		}
	}
	auto MakeRequests = [](const MIR::FCompilerInput& Value) {
		return Durin::Testing::InspectStageRequests(Durin::Testing::TranslateMaterial(Value));
	};
	const auto OriginalRequests = MakeRequests(Input);
	auto SpecularChange = Input;
	auto SpecularRoots = PixelRoots;
	SpecularRoots.Attribute(EMaterialProperty::MP_Specular).Literal.X = .25f;
	SpecularChange.IR = MIR::FModuleBuilder{}.Freeze(SpecularRoots);
	const auto SpecularRequests = MakeRequests(SpecularChange);
	ASSERT_EQ(SpecularRequests.size(), OriginalRequests.size());
	for (size_t Index = 0; Index < OriginalRequests.size(); ++Index)
		if (OriginalRequests[Index].Frequencies.front() == EShaderFrequency::Vertex)
			EXPECT_EQ(OriginalRequests[Index].Source, SpecularRequests[Index].Source);
	auto VertexChange = Input;
	auto VertexRoots = PixelRoots;
	VertexRoots.Attribute(EMaterialProperty::MP_WorldPositionOffset).Literal.X = 0.125f;
	VertexChange.IR = MIR::FModuleBuilder{}.Freeze(VertexRoots);
	const auto VertexRequests = MakeRequests(VertexChange);
	for (size_t Index = 0; Index < OriginalRequests.size(); ++Index)
		if (OriginalRequests[Index].Frequencies.front() == EShaderFrequency::Vertex) EXPECT_NE(OriginalRequests[Index].VirtualPath, VertexRequests[Index].VirtualPath);
		else EXPECT_EQ(OriginalRequests[Index].VirtualPath, VertexRequests[Index].VirtualPath);
	auto InterfaceChange = Input;
	Testing::FDetachedGraph InterfaceGraph;
	InterfaceGraph.Roots = PixelRoots;
	InterfaceGraph.Append(MIR::FCustomDataRead{EMaterialProgramValueType::Float3, 3, MIR::ECustomData::InstanceCustomData});
	auto& Emissive = InterfaceGraph.Roots.Attribute(EMaterialProperty::MP_EmissiveColor);
	Emissive.bExpression = true; Emissive.ExpressionIndex = 0;
	InterfaceChange.IR = InterfaceGraph.Freeze();
	const auto InterfaceRequests = MakeRequests(InterfaceChange);
	ASSERT_EQ(InterfaceRequests.size(), OriginalRequests.size());
	for (size_t Index = 0; Index < OriginalRequests.size(); ++Index)
		if (OriginalRequests[Index].Frequencies.front() == EShaderFrequency::Vertex) EXPECT_NE(OriginalRequests[Index].VirtualPath, InterfaceRequests[Index].VirtualPath);
	auto LayoutChange = Input;
	const std::string ParameterId = "layoutchange";
	LayoutChange.Parameters.push_back({ParameterId, EMaterialParameterType::Scalar});
	Testing::FDetachedGraph LayoutGraph;
	LayoutGraph.Roots = PixelRoots;
	LayoutGraph.Append(MIR::FParameter{EMaterialProgramValueType::Float, MIR::EParameter::Parameter, ParameterId});
	auto& ParameterRoot = LayoutGraph.Roots.Attribute(EMaterialProperty::MP_Roughness);
	ParameterRoot.bExpression = true; ParameterRoot.ExpressionIndex = 0;
	LayoutChange.IR = LayoutGraph.Freeze();
	const auto LayoutRequests = MakeRequests(LayoutChange);
	ASSERT_EQ(LayoutRequests.size(), OriginalRequests.size());
	for (size_t Index = 0; Index < OriginalRequests.size(); ++Index)
		if (OriginalRequests[Index].Frequencies.front() == EShaderFrequency::Vertex) EXPECT_NE(OriginalRequests[Index].VirtualPath, LayoutRequests[Index].VirtualPath);
	Input.Environment.bIncludeEditorPasses = false;
	const auto Game = Testing::CompileMaterial(Input);
	ASSERT_TRUE(Game);
	EXPECT_FALSE(std::ranges::contains(Game->RequiredEntries, std::string("FHitProxyFragmentShader"), &FMaterialShaderVariant::ShaderType));
	Input.StaticProperties.GeometryUsage = 1; Input.StaticProperties.PassUsage = 1;
	const auto Selected = Testing::CompileMaterial(Input);
	ASSERT_TRUE(Selected);
	const auto Local = ResolveMaterialShaderEntry({"FStaticMeshVertexShader", 0, "LocalVertexFactory"});
	const auto Spline = ResolveMaterialShaderEntry({"FSplineMeshVertexShader", 0, "SplineVertexFactory"});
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
		InstanceCount += Content->GetNumShaders();
	}
	EXPECT_EQ(Cold->RequiredEntries.size(), InstanceCount);
	for (const auto& Entry : Cold->GetCompilationOutput().Entries)
	{
		const auto Variant = Entry.GetVariant();
		const auto Type = std::ranges::find(Types, Variant.ShaderType, &FShaderType::GetName);
		ASSERT_NE(Type, Types.end());
		const auto Descriptor = ResolveMaterialShaderEntry(Variant);
		ASSERT_TRUE(Descriptor && Descriptor->VertexFactory);
		EXPECT_EQ(Cold->FindShaderIndex(**Type, Descriptor->VertexFactory, Variant.PermutationId), Entry.ResourceIndex);
	}
	EXPECT_EQ(Cold->FindShaderIndex(**Fragment, Local->VertexFactory, 0),
		Cold->FindShaderIndex(**Fragment, Spline->VertexFactory, 0));
	EXPECT_FALSE(Selected->TryGetShaders(Query, Spline->VertexFactory, Stages));
	EXPECT_FALSE(Stages);
	ASSERT_TRUE(Selected->TryGetShaders(Query, Local->VertexFactory, Stages));
	const auto* Owner = Stages.GetShader(EShaderFrequency::Fragment)->GetShaderMap();
	EXPECT_EQ(Owner->GetContent(Spline->VertexFactory), nullptr);
	EXPECT_EQ(Owner->GetContent(nullptr)->GetNumShaders(), 0u);
	EXPECT_EQ(Owner->GetContent(Local->VertexFactory)->GetNumShaders(), 2u);
	EXPECT_EQ(FindCompiledMaterialStage(*Selected, "FragmentMain").GetCodeHash(), FindCompiledMaterialStage(*Pixel, "FragmentMain").GetCodeHash());
	EXPECT_EQ(FindCompiledMaterialStage(*Selected, "VertexMain").GetCodeHash(), FindCompiledMaterialStage(*Pixel, "VertexMain").GetCodeHash());
	EXPECT_TRUE(Selected->IsComplete(Selected->RequiredEntries));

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
		ASSERT_TRUE(BuildDefaultMaterialCompilerEnvironment(First, VulkanShaderTarget));
	}
	{
		ASSERT_TRUE(BuildDefaultMaterialCompilerEnvironment(Second, VulkanShaderTarget));
	}
	EXPECT_EQ(First.Target, Second.Target);
	EXPECT_EQ(First.CompilerIdentity, Second.CompilerIdentity);
	EXPECT_EQ(First.Dependencies, Second.Dependencies);
	auto Invalid = VulkanShaderTarget;
	Invalid.OutputFormat = EShaderCodeFormat::MslSource;
	EXPECT_FALSE(BuildDefaultMaterialCompilerEnvironment(Second, Invalid));
}

TEST(FMaterialShaderStageTests, VertexClosureOrderIgnoresPixelReachabilityAndNodeRenumbering)
{
	using namespace Durin;
	MIR::FCompilerInput Input;
	ASSERT_TRUE(BuildDefaultMaterialCompilerEnvironment(Input.Environment));
	const auto Build = [](bool UseData) {
		Testing::FDetachedGraph Graph;
		const auto Data = Graph.Add(MIR::FCustomDataRead{EMaterialProgramValueType::Float3, 0, MIR::ECustomData::PrimitiveCustomData});
		const auto Value = Graph.Add(MIR::FConstant{EMaterialProgramValueType::Float3, FMaterialProgramLiteral{.1f, .2f, .3f}});
		const auto Sum = Graph.Add(MIR::FOperator{EMaterialProgramValueType::Float3, MIR::EOperator::Add, {Data, Value}});
		Graph.Roots.Attribute(EMaterialProperty::MP_WorldPositionOffset).bExpression = true; Graph.Roots.Attribute(EMaterialProperty::MP_WorldPositionOffset).ExpressionIndex = Sum;
		auto& Pixel = Graph.Roots.Attribute(EMaterialProperty::MP_EmissiveColor);
		Pixel.bExpression = UseData;
		Pixel.ExpressionIndex = Data;
		Pixel.Literal = {.17f, .23f, .31f};
		return Graph.Freeze();
	};
	Input.IR = Build(true);
	const auto First = Durin::Testing::TranslateMaterial(Input);
	ASSERT_TRUE(First);
	// The same vertex DAG previously encountered through a pixel root is now
	// first emitted through WPO, reversing normalized dependency numbering.
	Input.IR = Build(false);
	const auto Second = Durin::Testing::TranslateMaterial(Input);
	ASSERT_TRUE(Second);
	const auto A = Durin::Testing::InspectStageRequests(First);
	const auto B = Durin::Testing::InspectStageRequests(Second);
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
	Testing::FDetachedGraph Graph;
	auto& Offset = Graph.Roots.Attribute(EMaterialProperty::MP_WorldPositionOffset);
	Offset.bExpression = false;
	Offset.Literal = {.1f, .2f, .3f};
	MIR::FValueBuilder Builder(Graph.Module);
	const auto Cross = [&] {
		const auto Time = Builder.Emit(MIR::FExternal{EMaterialProgramValueType::Float, MIR::EExternal::Time}).value();
		return Builder.Emit(MIR::FVertexInterpolator{EMaterialProgramValueType::Float}, {Time}).value();
	};
	const auto First = Cross(), Second = Cross();
	EXPECT_EQ(First, Second);
	const auto Sum = Builder.Emit(MIR::FOperator{EMaterialProgramValueType::Float, MIR::EOperator::Add}, {First, Second}).value();
	auto& Roughness = Graph.Roots.Attribute(EMaterialProperty::MP_Roughness);
	Roughness.bExpression = true;
	Roughness.ExpressionIndex = Builder.BindRoot(Sum).value();
	Input.IR = Graph.Freeze();
	auto Translation = Durin::Testing::TranslateMaterial(Input);
	ASSERT_TRUE(Translation) << FormatMaterialProgramDiagnostics(Translation.Diagnostics);
	const auto Jobs = PrepareMaterialShaderJobs(Translation);
	ASSERT_TRUE(Jobs);
	bool SawWriter = false, SawReader = false, SawNonReader = false;
	for (size_t Index = 0; Index < Translation.Entries.size(); ++Index)
	{
		const auto& Entry = Translation.Entries[Index];
		const auto& Source = Jobs->at(Entry.ResourceIndex).Source;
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
	ASSERT_TRUE(BuildDefaultMaterialCompilerEnvironment(Input.Environment));
	Input.Environment.BaseMaterialId = FGuid::NewGuid();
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
	ASSERT_TRUE(BuildDefaultMaterialCompilerEnvironment(Input->Environment));
	Input->Environment.BaseMaterialId = FGuid::NewGuid();
	auto First = Testing::CompileMaterial(*Input);
	ASSERT_TRUE(First);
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
	EXPECT_TRUE(Warm->IsComplete(Warm->RequiredEntries));
	EXPECT_TRUE(Resident->IsComplete(Resident->RequiredEntries));
}

TEST(FMaterialProgramOwnershipTests, CookRejectsResealedInvalidProgramsBeforePublication)
{
	using namespace Durin;
	const auto Platform = GetHostCookPlatform();
	auto Input = MakeSyntheticMaterialCompilerInput();
	const auto Target = Platform == ECookTargetPlatform::MacOS ? MetalLibraryShaderTarget : VulkanShaderTarget;
	ASSERT_TRUE(BuildDefaultMaterialCompilerEnvironment(Input.Environment, Target));
	Input.Environment.bIncludeEditorPasses = false;
	Input.Environment.BaseMaterialId = FGuid::NewGuid();
	std::vector<std::shared_ptr<FMaterialResource>> Resources;
	for (auto Level : SupportedMaterialFeatureLevels)
		for (auto Quality : SupportedMaterialQualityLevels)
		{
			Input.Environment.FeatureLevel = Level;
			Input.Environment.Quality = Quality;
			auto Resource = Testing::BeginCompileMaterial(Input);
			ASSERT_TRUE(Resource);
			Resource->FinishCompilation();
			ASSERT_TRUE(Resource->GetGameThreadShaderMap());
			const auto& Product = *Resource->GetGameThreadShaderMap();
			const auto& Output = Product.GetCompilationOutput();
			const FMaterialShaderSelectionContext Context{Target, Quality, Level, false};
			EXPECT_EQ(Output.GetShaderSelection(Product.Target), Context);
			EXPECT_EQ(SelectMaterialShaderEntries(Output.StaticProperties, Output.Domain, Context), Product.RequiredEntries);
			Resources.push_back(std::move(Resource));
		}

	FByteBuffer Bytes;
	ASSERT_TRUE(FMaterialCookedMapCodec::Encode(Resources, Platform, Bytes));
	Bytes.resize(Bytes.size() - 16);
	const auto& Map = *Resources.front()->GetGameThreadShaderMap();
	FMaterialShaderMap::ClearCache();
	const FMaterialCompilationConfiguration Key{SupportedMaterialFeatureLevels.front(), SupportedMaterialQualityLevels.front()};
	const auto Reject = [&](FByteBuffer Payload, std::string_view Reason = {}) {
		auto Hash = FXxHash128::HashBuffer(Payload);
		FByteBuffer Trailer;
		FCanonicalMemoryWriter Writer(Trailer);
		Writer << Hash.HashLow << Hash.HashHigh;
		Payload.insert(Payload.end(), Trailer.begin(), Trailer.end());
		const auto Result = FMaterialCookedMapCodec::Open(Payload, Platform).and_then([&](const auto& Program) {
			return Program.Decode(Key.FeatureLevel, Key.Quality);
		});
		ASSERT_FALSE(Result);
		EXPECT_FALSE(Result.error().empty());
		if (!Reason.empty()) EXPECT_TRUE(Result.error().contains(Reason)) << Result.error();
		EXPECT_FALSE(FMaterialShaderMap::FindId(Map.ShaderMapId));
	};

	FCanonicalMemoryReader Header(Bytes);
	uint32 Magic{}, Version{};
	ECookTargetPlatform Stored{};
	ERHIFeatureLevel Level{};
	EMaterialQualityLevel Quality{};
	uint64 Size{};
	Header << Magic << Version << Stored << Level << Quality << Size;
	const auto SectionOffset = Header.Tell();
	FByteView Section;
	ASSERT_TRUE(Header.ReadRegion(Size, Section));
	const auto& Entries = Map.GetCompilationOutput().Entries;
	const auto Bound = std::ranges::find_if(Entries, [](const auto& E) { return !E.Content.Members.empty(); });
	ASSERT_NE(Bound, Entries.end());
	const auto EncodeContent = [](const FShaderBindingContent& Content) {
		FBinaryWriter Writer;
		Writer.WriteU32(FShaderBindingContent::Version);
		Content.Write(Writer);
		return Writer.TakeBytes();
	};
	const auto Original = EncodeContent(Bound->Content);
	const auto Block = std::ranges::search(Section, Original);
	ASSERT_FALSE(Block.empty());
	const auto Position = Header.Tell() - Size + (Block.begin() - Section.begin());
	for (int Case = 0; Case < 3; ++Case)
	{
		auto Content = Bound->Content;
		if (Case == 0) Content.SchemaIdentity.HashLow ^= 1;
		if (Case == 1) Content.Members.front().ArraySize = 0;
		if (Case == 2) Content.Members.front().MemberIndex = UINT32_MAX;
		auto Invalid = Bytes;
		std::ranges::copy(EncodeContent(Content), Invalid.begin() + Position);
		Reject(std::move(Invalid), "Invalid typed material entry");
	}

	auto BadReference = Bytes;
	const auto ReferenceOffset = Position + Original.size();
	std::fill_n(BadReference.begin() + ReferenceOffset, sizeof(uint32), std::byte{0xff});
	Reject(std::move(BadReference), "Invalid typed material entry");

	auto Program = Map.GetUniformExpressionSet().Preshader;
	ASSERT_FALSE(Program.Loads.empty());
	const auto Serialize = [](const FMaterialPreshader& Value) {
		FByteBuffer Record;
		FCanonicalMemoryWriter Writer(Record, EArchivePurpose::CookedPayload);
		MaterialCookedPrivate::SerializePreshader(Writer, Value);
		return Record;
	};
	const auto Record = Serialize(Program);
	const auto Range = std::ranges::search(Section, Record);
	ASSERT_FALSE(Range.empty());
	ASSERT_TRUE(std::ranges::search(Range.end(), Section.end(), Record.begin(), Record.end()).empty());
	const auto Offset = Header.Tell() - Size + (Range.begin() - Section.begin());
	auto Damaged = Bytes;
	Program.Loads.front().Destination = UINT16_MAX;
	std::ranges::copy(Serialize(Program), Damaged.begin() + Offset);
	Reject(std::move(Damaged));

	Damaged = Bytes;
	Damaged[Offset] = Damaged[Offset + 1] = std::byte{0xff};
	Reject(std::move(Damaged));
	Damaged = Bytes;
	Damaged[sizeof(Magic) + sizeof(Version)] ^= std::byte{1};
	Reject(std::move(Damaged));
	Damaged = Bytes;
	Damaged[SectionOffset - 1] = std::byte{0xff};
	Reject(std::move(Damaged));
	Damaged = Bytes;
	Damaged[SectionOffset + 2 * sizeof(uint64)] ^= std::byte{1}; // Pass contract follows the map digest.
	Reject(std::move(Damaged));

	Damaged = Bytes;
	Damaged[sizeof(Magic)] ^= std::byte{1};
	Reject(std::move(Damaged));
	Damaged = Bytes;
	Damaged.resize(Header.Tell() - 1);
	Reject(std::move(Damaged));

	FByteBuffer Extended;
	FCanonicalMemoryWriter Writer(Extended);
	++Size;
	Writer << Magic << Version << Stored << Level << Quality << Size;
	Extended.insert(Extended.end(), Section.begin(), Section.end());
	Extended.push_back(std::byte{});
	Extended.insert(Extended.end(), Bytes.begin() + Header.Tell(), Bytes.end());
	Reject(std::move(Extended));
}

TEST(FMaterialProgramOwnershipTests, FailedShaderRequestsDrainWithoutPublicationPump)
{
	using namespace Durin;
	using namespace MaterialBuildPrivate;
	auto Input = std::make_shared<MIR::FCompilerInput>();
	ASSERT_TRUE(BuildDefaultMaterialCompilerEnvironment(Input->Environment));
	auto Dependency = std::ranges::find(Input->Environment.Dependencies, "/Engine/MaterialCompilerEnvironment", &FMaterialCompilerDependency::VirtualPath);
	ASSERT_NE(Dependency, Input->Environment.Dependencies.end());
	Dependency->ContentHash = FXxHash128::HashBuffer("MaterialParallelFailure");
	const auto Resource = Testing::BeginCompileMaterial(*Input);
	ASSERT_TRUE(Resource);
	Resource->FinishCompilation();
	EXPECT_FALSE(Resource->GetGameThreadShaderMap());
	EXPECT_FALSE(Resource->GetResourceDiagnostics().empty());
}

TEST(FMaterialProgramOwnershipTests, CompletedSubmissionProvidesShaderResultsWithoutPumping)
{
	using namespace Durin;
	using namespace MaterialBuildPrivate;
	const bool Inline = !IsTaskSchedulerRunning();
	auto Input = std::make_shared<MIR::FCompilerInput>();
	ASSERT_TRUE(BuildDefaultMaterialCompilerEnvironment(Input->Environment));
	FMaterialShaderMap::ClearCache();
	struct FRestore { ~FRestore() { FShaderCompilingManager::Get().FinishAllCompilation(); FMaterialShaderMap::ClearCache(); } } Restore;
	const auto Result = Testing::CompileMaterial(*Input);
	ASSERT_TRUE(Result);
	RecordProperty("InlineExecution", Inline ? 1 : 0);
}

TEST(FMaterialProgramOwnershipTests, ResidentMapCanBeReusedBeforeFirstResultIsConsumed)
{
	using namespace Durin;
	FMaterialShaderMap::ClearCache();
	struct FRestore { ~FRestore() { FMaterialShaderMap::ClearCache(); } } Restore;
	auto& Manager = FShaderCompilingManager::Get();
	auto Input = MakeSyntheticMaterialCompilerInput();
	Input.Environment.BaseMaterialId = FGuid::NewGuid();
	auto First = Testing::BeginCompileMaterial(Input);
	ASSERT_TRUE(First);
	Manager.FinishCompilation(First->GetGameThreadCompilingShaderMapId());
	auto Second = Testing::BeginCompileMaterial(Input);
	ASSERT_TRUE(Second);
	EXPECT_NE(First->GetGameThreadCompilingShaderMapId(), Second->GetGameThreadCompilingShaderMapId());
	Second->FinishCompilation();
	ASSERT_TRUE(Second->GetGameThreadShaderMap());
	EXPECT_TRUE(First->HasPendingPreparation());
	First->FinishCompilation();
	EXPECT_EQ(Second->GetGameThreadShaderMap(), First->GetGameThreadShaderMap());
}

TEST(FMaterialTranslationTests, TranslationPreservesAuthoredIdentityAndSelectedEntries)
{
	using namespace Durin;
	auto Input = MakeSyntheticMaterialCompilerInput();
	const auto Layout = AcquireMaterialShaderMapLayout(Input.StaticProperties, Input.Environment.GetShaderSelection(), Input.IR.GetDomain());
	EXPECT_FALSE(BuildAuthoredShaderMapId(Input.Environment, *Layout).IsValid());
	Input.Environment.BaseMaterialId = FGuid::NewGuid();
	const auto Translation = Durin::Testing::TranslateMaterial(Input);
	ASSERT_TRUE(Translation);
	const auto Published = Testing::CompileMaterial(Input);
	ASSERT_TRUE(Published);
	EXPECT_EQ(Translation.Identity, Published->ShaderMapId);
	EXPECT_EQ(Translation.UniformProgram->Layout, Published->GetUniformExpressionSet().Layout);
	EXPECT_EQ(Translation.Selection->GetVariants(), Published->RequiredEntries);
	ASSERT_FALSE(Translation.Selection->GetVariants().empty());
	for (const auto& Entry : Translation.Entries) EXPECT_TRUE(Published->FindCompiledShader(Entry.GetVariant()));
}

TEST(FMaterialTranslationTests, FailedPreparationNeverConstructsShaderWork)
{
	using namespace Durin;
	auto Input = MakeSyntheticMaterialCompilerInput();
	MIR::FModuleRoots Roots;
	Roots.AttributeRoots.pop_back();
	Input.IR = MIR::FModuleBuilder{}.Freeze(Roots);
	const auto Translation = Testing::TranslateMaterial(Input);
	ASSERT_FALSE(Translation);
	ASSERT_FALSE(Translation.Diagnostics.empty());
	std::vector<FMaterialProgramDiagnostic> Diagnostics;
	EXPECT_FALSE(Testing::CompileMaterial(Input, &Diagnostics));
	EXPECT_EQ(Translation.Diagnostics, Diagnostics);
	EXPECT_TRUE(Translation.Entries.empty());
}

TEST(FMaterialTranslationTests, SplitCompilationPreservesArtifactsAndRejectsMismatchedStages)
{
	using namespace Durin;
	auto Input = MakeSyntheticMaterialCompilerInput();
	ASSERT_TRUE(BuildDefaultMaterialCompilerEnvironment(Input.Environment));
	Input.Environment.BaseMaterialId = FGuid::NewGuid();
	auto Translation = Testing::TranslateMaterial(Input);
	ASSERT_TRUE(Translation);
	auto Jobs = PrepareMaterialShaderJobs(Translation);
	ASSERT_TRUE(Jobs);
	ASSERT_LT(Jobs->size(), Translation.Selection->GetVariants().size());
	ASSERT_FALSE(Jobs->empty());
	const auto& Request = Jobs->front();
	ASSERT_TRUE(Request.ExpectedSourceTree);
	EXPECT_EQ(Request.ExpectedSourceTree->EntryPoints, Translation.Selection->ManifestOptions.EntryPoints);
	EXPECT_EQ(Request.ExpectedSourceTree->Frequencies, Translation.Selection->ManifestOptions.Frequencies);
	EXPECT_TRUE(Request.ExpectedSourceTree->bCompleteClosure);
	const auto Threshold = std::ranges::find(Request.ExpectedSourceTree->Macros,
		"DURIN_MATERIAL_OPACITY_MASK_THRESHOLD_BITS", &FShaderMacroDefinition::Name);
	ASSERT_NE(Threshold, Request.ExpectedSourceTree->Macros.end());
	EXPECT_EQ(Threshold->Value, "1056964608");
	FShaderCompilerResult Products{.Status = EShaderBuildStatus::Ok};
	for (auto& Job : *Jobs)
	{
		auto Stage = FShaderCompilingManager::Get().CompileGeneratedSync(Job);
		ASSERT_TRUE(Stage) << FormatShaderCompilerErrors(Stage.Errors);
		ASSERT_EQ(Stage.CompiledShaders.size(), 1u);
		Products.CompiledShaders.push_back(std::move(Stage.CompiledShaders.front()));
	}
	FMaterialShaderMap Split;
	std::vector<FMaterialProgramDiagnostic> SplitDiagnostics;
	auto Constrained = Translation;
	Constrained.ResourceLimits.UniformBufferBytes = Translation.UniformProgram->Layout.UniformPayloadSize - 1;
	FMaterialShaderMap RejectedByDevice;
	EXPECT_EQ(RejectedByDevice.ProcessCompilationResults(std::move(Constrained), Products, SplitDiagnostics), EMaterialProgramStatus::Error);
	EXPECT_FALSE(RejectedByDevice.GetUniformProgram());
	ASSERT_EQ(Split.ProcessCompilationResults(Translation, Products, SplitDiagnostics), EMaterialProgramStatus::Ok);
	EXPECT_EQ(Split.GetUniformProgram(), Translation.UniformProgram);
	std::vector<FMaterialProgramDiagnostic> Diagnostics;
	const auto Synchronous = Testing::CompileMaterial(Input, &Diagnostics);
	ASSERT_TRUE(Synchronous);
	EXPECT_EQ(Split.ShaderMapId, Synchronous->ShaderMapId);
	EXPECT_EQ(Split.GetUniformExpressionSet().Layout, Synchronous->GetUniformExpressionSet().Layout);
	EXPECT_EQ(Split.GetUniformExpressionSet().NumericParameters, Synchronous->GetUniformExpressionSet().NumericParameters);
	EXPECT_EQ(Split.GetUniformExpressionSet().TextureParameters, Synchronous->GetUniformExpressionSet().TextureParameters);
	EXPECT_EQ(Split.GetUniformExpressionSet().Preshader, Synchronous->GetUniformExpressionSet().Preshader);
	EXPECT_EQ(Split.GetCompilationOutput().Requirements, Synchronous->GetCompilationOutput().Requirements);
	const auto WholeSource = Testing::InspectMaterialSource(Translation);
	ASSERT_TRUE(WholeSource);
	EXPECT_NE(WholeSource.Source, Request.Source);
	EXPECT_EQ(SplitDiagnostics, Diagnostics);
	ASSERT_EQ(Split.CompiledShaders.size(), Synchronous->CompiledShaders.size());
	for (size_t Index = 0; Index < Split.CompiledShaders.size(); ++Index)
	{
		EXPECT_EQ(Split.CompiledShaders[Index].GetCodeHash(), Synchronous->CompiledShaders[Index].GetCodeHash());
		EXPECT_EQ(Split.CompiledShaders[Index]->SourceEntryPoint,
			Synchronous->CompiledShaders[Index]->SourceEntryPoint);
	}
	// Warnings belong to this request; retained maps keep only their original compile time.
	auto WarnedOutput = Products;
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
	const auto Admitted = Warned->GetUniformProgram();
	EXPECT_EQ(Warned->ProcessCompilationResults(Translation, Products, Diagnostics), EMaterialProgramStatus::Error);
	EXPECT_EQ(Warned->GetUniformProgram(), Admitted);
	const FMaterialShaderMap Copy(*Warned);
	EXPECT_EQ(Copy.GetUniformProgram(), Admitted);
	EXPECT_FLOAT_EQ(Copy.CompileTime, Warned->CompileTime);
	FMaterialShaderMap::ClearCache();
	for (uint32 Variant = 0; Variant < 2; ++Variant)
	{
		SCOPED_TRACE(Variant);
		auto Wrong = Products;
		if (Variant == 0) Wrong.CompiledShaders.pop_back();
		else std::swap(Wrong.CompiledShaders.front(), Wrong.CompiledShaders.back());
		FMaterialShaderMap Rejected;
		EXPECT_EQ(Rejected.ProcessCompilationResults(Translation, std::move(Wrong), Diagnostics), EMaterialProgramStatus::Error);
		EXPECT_FALSE(Rejected.GetUniformProgram());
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
	const auto Interpolated = ResolveMaterialProgramNodeSemantics(MIR::FVertexInterpolator{Type::Float3, {0}}, std::array{VertexNormal});
	ASSERT_TRUE(Interpolated);
	EXPECT_EQ(Interpolated->Stages, Stage::Pixel);
	EXPECT_FALSE(ResolveMaterialProgramNodeSemantics(MIR::FVertexInterpolator{Type::Float3, {0}}, std::array{*Interpolated}));
}

TEST(FMaterialVertexEvaluationTests, VertexResourcesAndPixelInterpolationCompileAsOneCompleteProgram)
{
	using namespace Durin;

	using Type = EMaterialProgramValueType;
	MIR::FCompilerInput Input;

	const auto CompilerEnvironmentResult = BuildDefaultMaterialCompilerEnvironment(Input.Environment);
	ASSERT_TRUE(CompilerEnvironmentResult) << CompilerEnvironmentResult.error();
	const std::string ScaleId = "scale";
	Input.Parameters = {{ScaleId, EMaterialParameterType::Scalar}};
	enum class EOffset { Vertex, Pixel, Disabled };
	const auto Build = [&](EOffset Mode) {
		Testing::FDetachedGraph Graph;
		const auto Scale = Graph.Add(MIR::FParameter{Type::Float, MIR::EParameter::Parameter, ScaleId});
		const auto Scale3 = Graph.Add(MIR::FComposite{Type::Float3, MIR::EComposite::Splat3, {Scale}});
		const auto Normal = Graph.Add(MIR::FExternal{Type::Float3, MIR::EExternal::VertexNormal, {}});
		const auto Offset = Graph.Add(MIR::FOperator{Type::Float3, MIR::EOperator::Multiply, {Normal, Scale3}});
		const auto Time = Graph.Add(MIR::FExternal{Type::Float, MIR::EExternal::Time, {}});
		const auto Interpolator = Graph.Add(MIR::FVertexInterpolator{Type::Float, {Time}});
		const auto Color = Graph.Add(MIR::FComposite{Type::Float3, MIR::EComposite::Splat3, {Interpolator}});
		Graph.Roots.Attribute(EMaterialProperty::MP_WorldPositionOffset).bExpression = Mode != EOffset::Disabled;
		Graph.Roots.Attribute(EMaterialProperty::MP_WorldPositionOffset).ExpressionIndex = Mode == EOffset::Pixel ? Color : Offset;
		auto& Emissive = Graph.Roots.Attribute(EMaterialProperty::MP_EmissiveColor);
		Emissive.bExpression = true; Emissive.ExpressionIndex = Color;
		return Graph.Freeze();
	};
	Input.IR = Build(EOffset::Vertex);
	const auto Compiled = Testing::CompileMaterial(Input);
	ASSERT_TRUE(Compiled);

	ASSERT_EQ(Compiled->GetUniformExpressionSet().InputCount(), 1u);
	EXPECT_EQ(Compiled->GetUniformExpressionSet().NumericParameters.front().Id, ScaleId);
	for (const auto& Entry : Compiled->GetCompilationOutput().Entries)
	{
		const auto& Shader = Compiled->CompiledShaders[Entry.ResourceIndex];
		EXPECT_EQ(Shader->SourceEntryPoint, Entry.Shader.EntryPoint);
		EXPECT_EQ(Shader->Frequency, Entry.Shader.Frequency);
		const auto& Members = Entry.Content.Members;
		EXPECT_EQ(std::ranges::any_of(Members, [](const auto& M) { return M.MemberIndex == 0; }),
			Shader->Frequency == EShaderFrequency::Vertex);
		if (Shader->Frequency == EShaderFrequency::Vertex)
			EXPECT_TRUE(std::ranges::any_of(Shader->Descriptors, [](const auto& D) {
				return D.StaticUniform.Slot == ERHIUniformBufferStaticSlot::View;
			}));
	}
	auto PixelOffset = Input;
	PixelOffset.IR = Build(EOffset::Pixel);
	EXPECT_FALSE(Durin::Testing::TranslateMaterial(PixelOffset));
	auto NoOffset = Input;
	NoOffset.IR = Build(EOffset::Disabled);
	const auto Prepared = Durin::Testing::TranslateMaterial(NoOffset);
	ASSERT_TRUE(Prepared);
	EXPECT_EQ(Prepared.UniformProgram->InputCount(), 0u);
	EXPECT_NE(Prepared.UniformProgram->Layout, Compiled->GetUniformExpressionSet().Layout);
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
		const auto Translation = Durin::Testing::TranslateMaterial(Input);
		ASSERT_TRUE(Translation);
		EXPECT_EQ(Translation.Selection->ManifestOptions.Target, Target);
		const auto Jobs = Durin::Testing::InspectStageRequests(Translation);
		ASSERT_FALSE(Jobs.empty());
		for (const auto& Job : Jobs) EXPECT_EQ(Job.Target, Target);
		for (const auto& Entry : Translation.Entries) EXPECT_EQ(Entry.Shader.Target, Target);
		Input.Environment.Target.SettingsDigest.HashHigh ^= 1;
		EXPECT_TRUE(GetMaterialTargetLabel(Input.Environment.Target).empty());
		EXPECT_FALSE(Durin::Testing::TranslateMaterial(Input));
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

	for (const auto& Shader : Compiled->CompiledShaders)
	{
		EXPECT_EQ(Shader.GetTarget(), MetalLibraryShaderTarget);
		EXPECT_EQ(Shader.GetCodeFormat(), EShaderCodeFormat::MetalLibrary);
		EXPECT_NE(ShaderFormat::DecodeMetalMetadata(Shader->Frequency, Shader->PlatformData.GetBytes())->Identity, FXxHash128{});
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
	ASSERT_TRUE(BuildDefaultMaterialCompilerEnvironment(Input.Environment));
	const auto Build = [](uint32 Count) {
		Testing::FDetachedGraph Graph;
		uint32 Sum = 0;
		for (uint32 Index = 0; Index < Count; ++Index)
		{
			const auto Value = Graph.Add(MIR::FConstant{Type::Float, FMaterialProgramLiteral{static_cast<float>(Index)}});
			const auto Interpolated = Graph.Add(MIR::FVertexInterpolator{Type::Float, {Value}});
			Sum = Index ? Graph.Add(MIR::FOperator{Type::Float, MIR::EOperator::Add, {Sum, Interpolated}}) : Interpolated;
		}
		auto& Root = Graph.Roots.Attribute(EMaterialProperty::MP_Roughness);
		Root.bExpression = true;
		Root.ExpressionIndex = Sum;
		return Graph.Freeze();
	};
	Input.IR = Build(MaterialProgramMaxVertexInterpolators);
	const auto Prepared = Durin::Testing::TranslateMaterial(Input);
	ASSERT_TRUE(Prepared);
	EXPECT_TRUE(Durin::Testing::InspectMaterialSource(Prepared));
	Input.IR = Build(MaterialProgramMaxVertexInterpolators + 1);
	const auto Rejected = Durin::Testing::TranslateMaterial(Input);
	EXPECT_FALSE(Rejected);
	ASSERT_FALSE(Rejected.Diagnostics.empty());
	EXPECT_TRUE(Rejected.Diagnostics.front().Message.contains("interpolator"));
	EXPECT_TRUE(Rejected.Entries.empty());
}

TEST(FMaterialVertexEvaluationTests, LiteralOffsetsChangeVertexSource)
{
	using namespace Durin;
	MIR::FCompilerInput Input;
	ASSERT_TRUE(BuildDefaultMaterialCompilerEnvironment(Input.Environment));
	const auto Zero = Durin::Testing::TranslateMaterial(Input);
	ASSERT_TRUE(Zero);
	MIR::FModuleRoots Roots;
	Roots.Attribute(EMaterialProperty::MP_WorldPositionOffset).Literal = {1.f, 2.f, 3.f};
	Input.IR = MIR::FModuleBuilder{}.Freeze(Roots);
	const auto Offset = Durin::Testing::TranslateMaterial(Input);
	ASSERT_TRUE(Offset);
	EXPECT_NE(Durin::Testing::InspectMaterialSource(Zero).Source, Durin::Testing::InspectMaterialSource(Offset).Source);
}

TEST(FMaterialCompilerTests, DetachedValidationIsIndependentOfCompilerEnvironment)
{
	using namespace Durin;
	auto Input = MakeSyntheticMaterialCompilerInput();
	const auto Prepared = Durin::Testing::TranslateMaterial(Input);
	ASSERT_TRUE(Prepared) << FormatMaterialProgramDiagnostics(Prepared.Diagnostics);
	Input.Environment.ResourceLimits.UniformBuffers = 0;
	EXPECT_FALSE(Durin::Testing::TranslateMaterial(Input));
	Input.Environment.CompilerIdentity.clear();
	EXPECT_TRUE(MIR::Validate(Input.IR, Input.Parameters));
	EXPECT_FALSE(Durin::Testing::TranslateMaterial(Input));
}

TEST(FMaterialDiagnosticTests, SynchronousResultsRequireExplicitCompletedSuccess)
{
	using namespace Durin;
	static_assert(!std::is_convertible_v<MIR::FBuildResult, bool>);
	static_assert(!std::is_convertible_v<FMaterialProgramValidationResult, bool>);
	static_assert(!std::is_convertible_v<FMaterialTranslatedProgram, bool>);
	static_assert(!std::is_convertible_v<FMaterialSourceGenerationResult, bool>);
	EXPECT_FALSE(MIR::FBuildResult{});
	EXPECT_FALSE(FMaterialProgramValidationResult{});
	EXPECT_FALSE(FMaterialTranslatedProgram{});
	EXPECT_FALSE(FMaterialSourceGenerationResult{});

	// An empty detached graph is valid, unlike a result with no completed stage.
	const auto Built = MIR::BuildGraph({});
	ASSERT_TRUE(Built);
	EXPECT_TRUE(Built.IR.GetValues().empty());
	EXPECT_TRUE(Built.Roots.empty());
	FMaterialShaderMap DiagnosticMap;
	EXPECT_FALSE(DiagnosticMap.IsCompleteDefaultSurface());
}

TEST(FMaterialProgramSemanticTests, TransformNormalIsCanonicalAndRejectsInvalidSpacePairs)
{
	using namespace Durin;
	MIR::FCompilerInput Input;

	Input.Environment = MakeSyntheticMaterialCompilerInput().Environment;
	using Space = EMaterialCoordinateSpace;
	const auto Build = [](Space From, Space To) {
		Testing::FDetachedGraph Graph;
		Graph.Append(MIR::FConstant{EMaterialProgramValueType::Float3, {0, 0, 1}});
		auto& Root = Graph.Roots.Attribute(EMaterialProperty::MP_Normal);
		Root.bExpression = true;
		Root.ExpressionIndex = Graph.Append(MIR::FTransform{EMaterialProgramValueType::Float3,
			MIR::ETransform::TransformNormal, {From, To}, {0}, EMaterialEvaluationStage::Pixel});
		return Graph.Freeze();
	};
	Input.IR = Build(Space::World, Space::Tangent);
	const auto Baseline = Durin::Testing::TranslateMaterial(Input);
	ASSERT_TRUE(Baseline);
	auto Repeated = Durin::Testing::TranslateMaterial(Input);
	ASSERT_TRUE(Repeated);
	EXPECT_EQ(Durin::Testing::InspectMaterialSource(Repeated).Source, Durin::Testing::InspectMaterialSource(Baseline).Source);

	auto Invalid = Input;
	Invalid.IR = Build(Space::Screen, Space::Tangent);
	EXPECT_FALSE(Durin::Testing::TranslateMaterial(Invalid));
	Invalid.IR = Build(Space::World, Space::World);
	EXPECT_FALSE(Durin::Testing::TranslateMaterial(Invalid));
}

TEST(FMaterialProgramSemanticTests, SpatialTransformsImplementTheFrozenSpaceMatrix)
{
	using namespace Durin;

	using Space = EMaterialCoordinateSpace;
	const std::array Spaces{Space::Object, Space::World, Space::View, Space::Tangent};
	for (const auto Opcode : {MIR::ETransform::TransformPosition, MIR::ETransform::TransformDirection, MIR::ETransform::TransformNormal})
	{
		for (const auto Source : Spaces)
			for (const auto Destination : Spaces)
			{
				const std::array Inputs{FMaterialValueSemantics{EMaterialProgramValueType::Float3,
					EMaterialEvaluationStage::Both}};
				const MIR::FTransform Instruction{EMaterialProgramValueType::Float3, Opcode, {Source, Destination}, {0}};
				const auto Resolved = ResolveMaterialProgramNodeSemantics(Instruction, Inputs);
				const bool bPositionTangent = Opcode == MIR::ETransform::TransformPosition
					&& (Source == Space::Tangent || Destination == Space::Tangent);
				const bool bExpected = Source != Destination && !bPositionTangent;
				EXPECT_EQ(static_cast<bool>(Resolved), bExpected)
					<< static_cast<uint32>(Opcode) << " " << static_cast<uint32>(Source)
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
	const MIR::FOperator Multiply{Type::Float3, MIR::EOperator::Multiply, {0, 1}};
	EXPECT_FALSE(ResolveMaterialProgramNodeSemantics(Multiply,
		std::array{VertexNormal, FMaterialValueSemantics{Type::Float}}));
	const MIR::FOperator Dot{Type::Float, MIR::EOperator::Dot, {0, 1}};
	const auto Result = ResolveMaterialProgramNodeSemantics(Dot, std::array{VertexNormal, Axis});
	ASSERT_TRUE(Result);
	EXPECT_EQ(*Result, (FMaterialValueSemantics{Type::Float, Stage::Vertex}));
	EXPECT_FALSE(ResolveMaterialProgramNodeSemantics(Dot,
		std::array{VertexNormal, FMaterialValueSemantics{Type::Float2}}));
	EXPECT_FALSE(ResolveMaterialProgramNodeSemantics(Dot,
		std::array{VertexNormal, FMaterialValueSemantics{Type::Float3, Stage::Pixel}}));
	EXPECT_FALSE(GetMaterialProgramNodeSignature(MIR::FOperator{Type::Float, MIR::EOperator::Reflect, {0, 1}}));
}

namespace
{
	using FTestOperand = std::pair<uint8, Durin::MaterialNumeric::FLanes>;

	auto BuildNumericProgram(Durin::EPreshaderOpcode Op, uint8 Width,
		std::initializer_list<FTestOperand> Operands, uint8 Swizzle = 0) -> Durin::FUniformProgramResult
	{
		using namespace Durin;
		FUniformExpressionData Candidate;
		auto& P = Candidate.Preshader;
		P.OutputWidths = {Width};
		FPreshaderInstruction Instruction{.Op = Op, .Width = Width, .Swizzle = Swizzle};
		for (const auto& [Size, Value] : Operands)
		{
			const auto Offset = static_cast<uint16>(4 * ++P.ScratchSlots);
			Instruction.Sources[Instruction.Arity++] = {Offset, Size};
			FPreshaderConstant Constant{Offset, Size, {}};
			std::copy_n(Value.begin(), Size, Constant.Value.begin());
			P.Constants.push_back(Constant);
		}
		P.Instructions.push_back(Instruction);
		return Testing::MakeUniformProgram(std::move(Candidate));
	}

	auto RunNumericProgram(Durin::EPreshaderOpcode Op, uint8 Width,
		std::initializer_list<FTestOperand> Operands, uint8 Swizzle = 0) -> std::optional<Durin::MaterialNumeric::FLanes>
	{
		using namespace Durin;
		const auto Program = BuildNumericProgram(Op, Width, Operands, Swizzle);
		EXPECT_TRUE(Program);
		FMaterialRenderRepresentation Result;
		if (!Program || !FUniformExpressionSet::Evaluate(*Program, FMaterialUniformInputs(*Program), Result)) return {};
		MaterialNumeric::FLanes Value;
		std::memcpy(Value.data(), Result.GetUniformPayload().data() + MaterialUniformHeaderBytes, sizeof(Value));
		return Value;
	}
}

TEST(FMaterialNumericTests, UniformOperationsMatchIndependentLaneReferences)
{
	using namespace Durin;
	using namespace MaterialNumeric;
	using enum EOperator;
	const FLanes X{-.25f, .5f, 2.f, -1.f}, Y{.5f, 2.f, 1.f, .25f};
	const auto Check = [&](EOperator Op, uint8 Arity, FLanes Expected) {
		SCOPED_TRACE(static_cast<int>(Op));
		const auto Code = Describe(Op).UniformOpcode;
		ASSERT_TRUE(Code);
		for (uint8 Width = 1; Width <= 4; ++Width)
		{
			SCOPED_TRACE(Width);
			const auto Result = Arity == 1 ? RunNumericProgram(*Code, Width, {{Width, X}})
				: RunNumericProgram(*Code, Width, {{Width, X}, {Width, Y}});
			ASSERT_TRUE(Result);
			for (uint32 I = 0; I < 4; ++I)
				EXPECT_EQ((*Result)[I], I < Width ? Expected[I] : 0.f);
		}
	};
	Check(Add, 2, {.25f, 2.5f, 3.f, -.75f});
	Check(Subtract, 2, {-.75f, -1.5f, 1.f, -1.25f});
	Check(Multiply, 2, {-.125f, 1.f, 2.f, -.25f});
	Check(Minimum, 2, {-.25f, .5f, 1.f, -1.f});
	Check(Maximum, 2, {.5f, 2.f, 2.f, .25f});
	Check(Negate, 1, {.25f, -.5f, -2.f, 1.f});
	Check(OneMinus, 1, {1.25f, .5f, -1.f, 2.f});
	Check(Absolute, 1, {.25f, .5f, 2.f, 1.f});
	Check(Saturate, 1, {0.f, .5f, 1.f, 0.f});

	const auto Blend = Describe(Lerp).UniformOpcode.value();
	const auto Reduce = Describe(Dot).UniformOpcode.value();
	const FLanes Dots{-.125f, .875f, 2.875f, 2.625f};
	for (uint8 Width = 1; Width <= 4; ++Width)
	{
		SCOPED_TRACE(Width);
		FLanes Half{.125f, 1.25f, 1.5f, -.375f}, Weighted{-.25f, 2.f, 1.75f, -.0625f};
		std::fill(Half.begin() + Width, Half.end(), 0.f);
		std::fill(Weighted.begin() + Width, Weighted.end(), 0.f);
		EXPECT_EQ(RunNumericProgram(Blend, Width, {{Width, X}, {Width, Y}, {1, {.5f}}}), Half);
		EXPECT_EQ(RunNumericProgram(Blend, Width, {{Width, X}, {Width, Y}, {Width, {0, 1, .25f, .75f}}}), Weighted);
		EXPECT_EQ(RunNumericProgram(Reduce, 1, {{Width, X}, {Width, Y}}), FLanes{Dots[Width - 1]});
	}
	const auto Product = Describe(Multiply).UniformOpcode.value();
	const auto SignedZero = RunNumericProgram(Product, 1, {{1, {-0.f}}, {1, {1.f}}});
	ASSERT_TRUE(SignedZero);
	EXPECT_TRUE(std::signbit(SignedZero->front()));
	EXPECT_FALSE(RunNumericProgram(Product, 1, {{1, {std::numeric_limits<float>::max()}}, {1, {2.f}}}));
}

TEST(FMaterialNumericTests, ConstructionAndProjectionUseOnlySelectedLanes)
{
	using namespace Durin;
	using MaterialNumeric::FLanes;
	using enum EPreshaderOpcode;
	const FTestOperand A{1, {1}}, B{1, {2}}, C{1, {3}}, D{1, {4}};
	EXPECT_EQ(RunNumericProgram(Make, 2, {B, A}), (FLanes{2, 1}));
	EXPECT_EQ(RunNumericProgram(Make, 3, {C, A, B}), (FLanes{3, 1, 2}));
	EXPECT_EQ(RunNumericProgram(Make, 4, {D, C, B, A}), (FLanes{4, 3, 2, 1}));
	for (uint8 SourceWidth = 1; SourceWidth <= 4; ++SourceWidth)
		for (uint8 Width = 1; Width <= 4; ++Width)
		{
			uint8 Mask = 0;
			FLanes Expected{};
			for (uint8 Lane = 0; Lane < Width; ++Lane)
			{
				const auto Index = SourceWidth - 1 - Lane % SourceWidth;
				Mask |= Index << (2 * Lane);
				Expected[Lane] = float(Index + 1);
			}
			EXPECT_EQ(RunNumericProgram(Swizzle, Width, {{SourceWidth, {1, 2, 3, 4}}}, Mask), Expected);
		}

	const FTestOperand Pair{2, {1, 2}}, Triple{3, {1, 2, 3}};
	EXPECT_FALSE(BuildNumericProgram(Make, 2, {Pair, A}));
	EXPECT_FALSE(BuildNumericProgram(Swizzle, 1, {Pair}, 2));
	EXPECT_FALSE(BuildNumericProgram(Lerp, 3, {Triple, Triple, Pair}));
	EXPECT_FALSE(BuildNumericProgram(Add, 2, {Pair, A}));
	EXPECT_FALSE(BuildNumericProgram(Cross, 2, {Pair, Pair}));
	EXPECT_FALSE(BuildNumericProgram(Dot, 2, {Pair, Pair}));
	EXPECT_FALSE(BuildNumericProgram(Negate, 1, {A, B}));
}

TEST(FMaterialNumericTests, ReductionsAndCrossMatchFoldedMIR)
{
	using namespace Durin;
	using namespace MaterialNumeric;
	using Type = EMaterialProgramValueType;
	MIR::FModuleBuilder Module;
	MIR::FValueBuilder Builder(Module);
	const auto X = Builder.Emit(MIR::FConstant{Type::Float3, {1, 2, 3}}).value();
	const auto Y = Builder.Emit(MIR::FConstant{Type::Float3, {4, 5, 6}}).value();
	for (const auto Op : {EOperator::Dot, EOperator::Cross})
	{
		ASSERT_TRUE(Describe(Op).UniformOpcode);
		const bool Dot = Op == EOperator::Dot;
		const FLanes Reference = Dot ? FLanes{32} : FLanes{-3, 6, -3};
		EXPECT_EQ(RunNumericProgram(*Describe(Op).UniformOpcode, Dot ? 1 : 3, {{3, {1, 2, 3}}, {3, {4, 5, 6}}}), Reference);
		const auto Folded = Builder.Emit(MIR::FOperator{Dot ? Type::Float : Type::Float3, Op}, {X, Y});
		ASSERT_TRUE(Folded);
		const auto* Constant = (*Folded)->As<MIR::FConstant>();
		ASSERT_TRUE(Constant);
		const auto& V = Constant->Literal;
		EXPECT_EQ((FLanes{V.X, V.Y, V.Z, V.W}), Reference);
	}
}

TEST(FMaterialNumericTests, LiteralOnlyRulesDoNotEnableUnsafeUniformOperations)
{
	using namespace Durin;
	using namespace MaterialNumeric;
	using Type = EMaterialProgramValueType;
	for (const auto Op : {EOperator::Round, EOperator::Normalize, EOperator::Pow, EOperator::Divide, EOperator::Fmod})
		EXPECT_FALSE(Describe(Op).UniformOpcode);
	EXPECT_EQ(FoldLiteral(EOperator::Round, 4, {-1.5f, -.5f, .5f, 2.5f}), (FLanes{-1, 0, 1, 3}));
	constexpr float Cutoff = 2.980233e-8f;
	EXPECT_EQ(FoldLiteral(EOperator::Pow, 3, {-1, Cutoff, std::nextafter(Cutoff, 1.f)}, {0, 0, 0}), (FLanes{0, 0, 1}));
	EXPECT_FALSE(FoldLiteral(EOperator::Fmod, 1, {1}, {0}));
	EXPECT_FALSE(FoldLiteral(EOperator::Log, 1, {-1}));
	MIR::FModuleBuilder Module;
	MIR::FValueBuilder Builder(Module);
	const auto Zero = Builder.Emit(MIR::FConstant{Type::Float, {}}).value();
	const auto Vector = Builder.Emit(MIR::FConstant{Type::Float3, {}}).value();
	const auto ScalarUnit = Builder.Emit(MIR::FOperator{Type::Float, EOperator::Normalize}, {Zero}).value();
	EXPECT_EQ(ScalarUnit->Get<MIR::FConstant>().Literal.X, 1.f);
	EXPECT_TRUE(Builder.Emit(MIR::FOperator{Type::Float3, EOperator::Normalize}, {Vector}).value()->As<MIR::FOperator>());
	EXPECT_FALSE(Builder.Emit(MIR::FOperator{Type::Float, EOperator::Dot}, {Zero, Vector}));
	EXPECT_FALSE(Builder.Emit(MIR::FOperator{Type::Float3, EOperator::Add}, {Vector}));
}

TEST(FMaterialProgramGeneratorTests, PureMathAndGeometryCompileDeterministically)
{
	using namespace Durin;
	using Type = EMaterialProgramValueType;
	Testing::FDetachedGraph Graph;
	const auto A = Graph.Add(MIR::FConstant{Type::Float3, {1, 2, 3}});
	const auto B = Graph.Add(MIR::FConstant{Type::Float3, {4, 5, 6}});
	const auto Zero = Graph.Add(MIR::FConstant{Type::Float3, {0, 0, 0}});
	std::vector<uint32> Terms;
	const auto Splat = [&](uint32 Scalar) {
		return Graph.Add(MIR::FComposite{Type::Float3, MIR::EComposite::Splat3, {Scalar}});
	};
	Terms.push_back(Splat(Graph.Add(MIR::FOperator{Type::Float, MIR::EOperator::Dot, {A, B}})));
	Terms.push_back(Graph.Add(MIR::FOperator{Type::Float3, MIR::EOperator::Cross, {A, B}}));
	Terms.push_back(Splat(Graph.Add(MIR::FOperator{Type::Float, MIR::EOperator::Length, {A}})));
	Terms.push_back(Splat(Graph.Add(MIR::FOperator{Type::Float, MIR::EOperator::Distance, {A, B}})));
	const auto Time = Graph.Add(MIR::FExternal{Type::Float, MIR::EExternal::Time, {}});
	const auto Offset = Graph.Add(MIR::FConstant{Type::Float, {-2}});
	Terms.push_back(Splat(Graph.Add(MIR::FOperator{Type::Float, MIR::EOperator::Length, {Time}})));
	Terms.push_back(Splat(Graph.Add(MIR::FOperator{Type::Float, MIR::EOperator::Dot, {Time, Offset}})));
	Terms.push_back(Splat(Graph.Add(MIR::FOperator{Type::Float, MIR::EOperator::Distance, {Offset, Time}})));
	Terms.push_back(Graph.Add(MIR::FOperator{Type::Float3, MIR::EOperator::Pow, {A, B}}));
	for (const auto Opcode : {MIR::EOperator::Sqrt, MIR::EOperator::Exp,
		MIR::EOperator::Log, MIR::EOperator::Floor,
		MIR::EOperator::Ceil, MIR::EOperator::Round,
		MIR::EOperator::Frac, MIR::EOperator::Sign})
		Terms.push_back(Graph.Add(MIR::FOperator{Type::Float3, Opcode, {A}}));
	Terms.push_back(Graph.Add(MIR::FOperator{Type::Float3, MIR::EOperator::Fmod, {A, B}}));
	Terms.push_back(Graph.Add(MIR::FOperator{Type::Float3, MIR::EOperator::Step, {A, B}}));
	Terms.push_back(Graph.Add(MIR::FOperator{Type::Float3, MIR::EOperator::SmoothStep, {Zero, B, A}}));
	Terms.push_back(Graph.Add(MIR::FOperator{Type::Float3, MIR::EOperator::Reflect, {A, B}}));
	uint32 Aggregate = Terms.front();
	for (size_t Index = 1; Index < Terms.size(); ++Index)
		Aggregate = Graph.Add(MIR::FOperator{Type::Float3, MIR::EOperator::Add, {Aggregate, Terms[Index]}});
	auto& BaseColor = Graph.Roots.Attribute(EMaterialProperty::MP_BaseColor);
	BaseColor.bExpression = true; BaseColor.ExpressionIndex = Aggregate;
	MIR::FCompilerInput Input;
	Input.IR = Graph.Freeze();
	Input.Environment = MakeSyntheticMaterialCompilerInput().Environment;
	const auto Generated = Testing::InspectMaterialSource(Testing::TranslateMaterial(Input));
	ASSERT_TRUE(Generated) << (Generated.Diagnostics.empty() ? "missing diagnostic"
		: Generated.Diagnostics.front().Message);
	const auto Repeated = Testing::InspectMaterialSource(Testing::TranslateMaterial(Input));
	ASSERT_TRUE(Repeated); EXPECT_EQ(Repeated.Source, Generated.Source);
	const auto Compiled = Testing::CompileMaterial(Input);
	ASSERT_TRUE(Compiled);
	EXPECT_TRUE(Compiled->IsComplete(Compiled->RequiredEntries));
}

TEST(FMaterialProgramGeneratorTests, ContextAndSpatialTransformsCompileWithExactReachableBindings)
{
	using namespace Durin;
	using Type = EMaterialProgramValueType;

	Testing::FDetachedGraph Graph;
	const auto WorldPosition = Graph.Add(MIR::FExternal{Type::Float3, MIR::EExternal::WorldPosition, {}});
	const auto CameraPosition = Graph.Add(MIR::FExternal{Type::Float3, MIR::EExternal::CameraPosition, {}});
	const auto CameraVector = Graph.Add(MIR::FExternal{Type::Float3, MIR::EExternal::CameraVector, {}});
	const auto ObjectPosition = Graph.Add(MIR::FExternal{Type::Float3, MIR::EExternal::ObjectPosition, {}});
	const auto ScreenPosition = Graph.Add(MIR::FExternal{Type::Float2, MIR::EExternal::ScreenPosition, {}});
	const auto ViewSize = Graph.Add(MIR::FExternal{Type::Float2, MIR::EExternal::ViewSize, {}});
	const auto ViewPosition = Graph.Add(MIR::FTransform{Type::Float3, MIR::ETransform::TransformPosition, FMaterialTransformPayload{
			EMaterialCoordinateSpace::World, EMaterialCoordinateSpace::View}, {WorldPosition}});
	const auto ObjectLocalPosition = Graph.Add(MIR::FTransform{Type::Float3, MIR::ETransform::TransformPosition, FMaterialTransformPayload{
			EMaterialCoordinateSpace::World, EMaterialCoordinateSpace::Object}, {WorldPosition}});
	const auto TangentDirection = Graph.Add(MIR::FTransform{Type::Float3, MIR::ETransform::TransformDirection, FMaterialTransformPayload{
			EMaterialCoordinateSpace::World, EMaterialCoordinateSpace::Tangent}, {CameraVector}});
	const auto WorldNormal = Graph.Add(MIR::FConstant{Type::Float3, FMaterialProgramLiteral{0, 0, 1, 0}, EMaterialEvaluationStage::Pixel});
	const auto TangentNormal = Graph.Add(MIR::FTransform{Type::Float3, MIR::ETransform::TransformNormal, FMaterialTransformPayload{
			EMaterialCoordinateSpace::World, EMaterialCoordinateSpace::Tangent}, {WorldNormal}});
	auto Clear3 = [&](uint32 Input) {
		return Graph.Add(MIR::FSwizzle{Type::Float3, 3, {0, 1, 0, 0}, {Input}});
	};
	auto Expand2 = [&](uint32 Input) {
		const auto X = Graph.Add(MIR::FSwizzle{Type::Float, 1, {0, 0, 0, 0}, {Input}});
		const auto Y = Graph.Add(MIR::FSwizzle{Type::Float, 1, {1, 0, 0, 0}, {Input}});
		return Graph.Add(MIR::FComposite{Type::Float3, MIR::EComposite::MakeFloat3, {X, Y, X}});
	};
	std::vector<uint32> Terms{Clear3(CameraPosition), Clear3(ObjectPosition),
		Clear3(ViewPosition), Clear3(ObjectLocalPosition), Clear3(TangentDirection), Clear3(TangentNormal),
		Expand2(ScreenPosition), Expand2(ViewSize)};
	uint32 Aggregate = Terms.front();
	for (size_t Index = 1; Index < Terms.size(); ++Index)
		Aggregate = Graph.Add(MIR::FOperator{Type::Float3, MIR::EOperator::Add, {Aggregate, Terms[Index]}});
	auto& BaseColor = Graph.Roots.Attribute(EMaterialProperty::MP_BaseColor);
	BaseColor.bExpression = true;
	BaseColor.ExpressionIndex = Aggregate;

	MIR::FCompilerInput Input{{.IR = Graph.Freeze()}};
	Input.Environment = MakeSyntheticMaterialCompilerInput().Environment;
	const auto Compiled = Testing::CompileMaterial(Input);
	ASSERT_TRUE(Compiled);
	EXPECT_TRUE(Compiled->IsComplete(Compiled->RequiredEntries));
	const auto Source = Testing::InspectMaterialSource(Testing::TranslateMaterial(Input));
	ASSERT_TRUE(Source);
	for (const std::string_view Text : {"MaterialView.CameraWorldPosition", "MaterialPrimitive.BoundsCenter",
		"MaterialView.Viewport", "MaterialPrimitive.WorldToLocal", "MaterialTangentToWorld(input)"})
		EXPECT_NE(Source.Source.find(Text), std::string::npos) << Text;
	EXPECT_TRUE(Compiled->GetCompilationOutput().Requirements.bMaterialView);
	EXPECT_TRUE(Compiled->GetCompilationOutput().Requirements.bMaterialPrimitive);
	EXPECT_TRUE(Compiled->GetCompilationOutput().Requirements.bCameraPosition);
	EXPECT_TRUE(Compiled->GetCompilationOutput().Requirements.bViewport);
	EXPECT_TRUE(Compiled->GetCompilationOutput().Requirements.bViewTransforms);
	EXPECT_TRUE(Compiled->GetCompilationOutput().Requirements.bObjectTransforms);
	EXPECT_TRUE(Compiled->GetCompilationOutput().Requirements.bBoundsCenter);
	EXPECT_TRUE(Compiled->GetCompilationOutput().Requirements.bTangentFrame);
	for (const auto& Stage : Compiled->CompiledShaders | std::views::filter([](const auto& S) { return S->Frequency == EShaderFrequency::Vertex; }))
	{
		const auto& Slots = Stage->Descriptors;
		EXPECT_TRUE(std::ranges::any_of(Slots, [](const auto& D) {
			return D.StaticUniform.Slot == ERHIUniformBufferStaticSlot::View;
		}));
		EXPECT_TRUE(std::ranges::any_of(Slots, [](const auto& D) {
			return D.Type == ERHIBindingType::BufferSRV && D.StaticUniform.Slot == ERHIUniformBufferStaticSlot::Scene;
		}));
	}

	Testing::FDetachedGraph VertexOnly;
	VertexOnly.Append(MIR::FExternal{Type::Float3, MIR::EExternal::VertexNormal, {}, EMaterialEvaluationStage::Vertex});
	auto& Normal = VertexOnly.Roots.Attribute(EMaterialProperty::MP_Normal);
	Normal.bExpression = true;
	Normal.ExpressionIndex = 0;
	MIR::FCompilerInput Rejected;
	Rejected.IR = VertexOnly.Freeze();
	Rejected.Environment = Input.Environment;
	EXPECT_FALSE(Durin::Testing::TranslateMaterial(Rejected));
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
	auto& Fallback = Graph.Add(MIR::EValueKind::Constant, Type::Float,
		{}, {}, {0.1f}, Definitions);
	auto& Parameter = Graph.Add(MIR::EParameter::Parameter, Type::Float,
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

	const auto OwnerId = Durin::FGuid::NewGuid();
	auto NormalizeSelection = [&](bool bUseParameter) {
		MIR::FBuildEnvironment BuildEnvironment;
		BuildEnvironment.StaticBools.push_back({Selector->DeclarationId, bUseParameter});
		auto Built = MIR::BuildSurface(Graph.Outputs, BuildEnvironment);
		EXPECT_TRUE(Built) << (Built.Diagnostics.empty() ? "missing diagnostic"
			: Built.Diagnostics.front().Message);
		MIR::FCompilerInput Input{{.IR = std::move(Built.IR),
			.Parameters = std::move(Built.Parameters)}};
		Input.Environment = MakeSyntheticMaterialCompilerInput().Environment;
		Input.Environment.BaseMaterialId = OwnerId;
		Input.Environment.StaticBools = BuildEnvironment.StaticBools;
		return Durin::Testing::TranslateMaterial(Input);
	};
	const auto Disabled = NormalizeSelection(false);
	ASSERT_TRUE(Disabled);
	EXPECT_EQ(Disabled.UniformProgram->InputCount(), 0u);
	const auto Enabled = NormalizeSelection(true);
	ASSERT_TRUE(Enabled);
	ASSERT_EQ(Enabled.UniformProgram->InputCount(), 1u);
	EXPECT_EQ(Enabled.UniformProgram->NumericParameters.front().Id, SelectedParameter.Name.ToString());
	EXPECT_NE(Enabled.Identity, Disabled.Identity);
}

TEST(FMaterialProgramSemanticTests, QualityAndFeatureSelectorsUseExactBranchOrDefault)
{
	using namespace Durin;
	using Type = EMaterialProgramValueType;
	Testing::FTestMaterialExpressionGraph Graph;
	auto& QualityDefault = Graph.Add(MIR::EValueKind::Constant, Type::Float,
		{}, {}, {.X = .25f});
	auto& QualityLow = Graph.Add(MIR::EValueKind::Constant, Type::Float,
		{}, {}, {.X = .1f});
	auto& QualityNode = Graph.Add(Durin::Testing::EAuthoring::QualitySwitch, Type::Float,
		{} , {}, {});
	auto* Quality = Cast<DMaterialExpressionQualitySwitch>(&QualityNode);
	ASSERT_NE(Quality, nullptr);
	Quality->DefaultValue.Connection = Testing::MakeLink(QualityDefault);
	Quality->Low = Testing::MakeLink(QualityLow);
	auto& FeatureDefault = Graph.Add(MIR::EValueKind::Constant, Type::Float,
		{}, {}, {.X = .4f});
	auto& FeatureSM5 = Graph.Add(MIR::EValueKind::Constant, Type::Float,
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
	auto Invalid = MakeSyntheticMaterialCompilerInput();
	MIR::FModuleRoots InvalidRoots;
	InvalidRoots.Attribute(EMaterialProperty::MP_BaseColor).bExpression = true;
	Invalid.IR = MIR::FModuleBuilder{}.Freeze(InvalidRoots);
	const auto InvalidRoot = Testing::InspectMaterialSource(Testing::TranslateMaterial(Invalid));
	EXPECT_FALSE(InvalidRoot);
	EXPECT_TRUE(InvalidRoot.Source.empty());
	EXPECT_FALSE(InvalidRoot.Diagnostics.empty());
}

TEST(FMaterialProgramSchemaTests,
	SurfaceBuildDiagnosesInvalidValuesCyclesAndDepth)
{
	using namespace Durin;
	const auto ExpectFailure = [](const FMaterialRootInputs& Outputs) {
		auto Validation = MIR::BuildSurface(Outputs);
		EXPECT_FALSE(Validation);
		EXPECT_FALSE(Validation.Diagnostics.empty());
		if (!Validation.Diagnostics.empty()) EXPECT_FALSE(Validation.Diagnostics.front().Message.empty());
		return Validation;
	};
	{
		FMaterialRootInputs Outputs;
		auto* Vector = NewObject<DMaterialExpressionVector2Constant>();
		Vector->Id = FGuid::NewGuid();
		Vector->Value = {1, 2};
		Outputs.Get(EMaterialProperty::MP_BaseColor).Connection = {Vector};
		const auto Validation = ExpectFailure(Outputs);
		ASSERT_FALSE(Validation.Diagnostics.empty());
		EXPECT_EQ(Validation.Diagnostics.front().AttributeID, FMaterialAttributeDefinitionMap::GetID(EMaterialProperty::MP_BaseColor));
	}
	{
		FMaterialRootInputs Outputs;
		TStrongObjectPtr<DMaterialExpressionScalarConstant> Constant(NewObject<DMaterialExpressionScalarConstant>());
		Constant->Id = FGuid::NewGuid(); Constant->Value = std::numeric_limits<float>::infinity();
		Outputs.Get(EMaterialProperty::MP_Roughness) = {Constant.Get()};
		ExpectFailure(Outputs);
	}
	{
		FMaterialRootInputs Outputs;
		TStrongObjectPtr<DMaterialExpressionNegate> Invalid(NewObject<DMaterialExpressionNegate>());
		Invalid->Id = FGuid::NewGuid(); Invalid->Input.SetConstant({0, 1, 2, 3, 4});
		Outputs.Get(EMaterialProperty::MP_Roughness) = {Invalid.Get()};
		ExpectFailure(Outputs);
	}
	{
		FMaterialRootInputs Outputs;
		TStrongObjectPtr<DMaterialExpressionNegate> A(NewObject<DMaterialExpressionNegate>());
		TStrongObjectPtr<DMaterialExpressionNegate> B(NewObject<DMaterialExpressionNegate>());
		A->Id = FGuid::NewGuid(); B->Id = FGuid::NewGuid(); A->Input = {B.Get()}; B->Input = {A.Get()};
		Outputs.Get(EMaterialProperty::MP_Roughness) = {A.Get()};
		ExpectFailure(Outputs);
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
		ExpectFailure(Outputs);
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
	const auto& Before = *BeforeCapture.Snapshot;
	ASSERT_TRUE(Material->SetScalarParameterValue(
		Durin::AssetForge::Builtins::MaterialParameters::MetallicName(), 0.87f));
	auto AfterCapture = Durin::SnapshotMaterialCompilerInput(*Material, Environment);
	ASSERT_TRUE(AfterCapture);
	const auto& After = *AfterCapture.Snapshot;
	const auto Updated = Durin::Testing::TranslateMaterial(After);
	ASSERT_TRUE(Updated);
	EXPECT_EQ(Before.Parameters, After.Parameters);
	EXPECT_EQ(Before.StaticProperties, After.StaticProperties);
	EXPECT_EQ(Before.Environment, After.Environment);
	for (const auto& Node : Before.IR.GetValues().View()) EXPECT_TRUE(GetMaterialProgramNodeSignature(Node));
	EXPECT_LT(Before.Parameters.size(), Material->GetParameterDefinitions().size());
	for (const auto& Parameter : Before.Parameters)
		EXPECT_NE(Material->FindParameterDefinitionByInfo({.Name = Parameter.Id.ToString()}), nullptr);
	Durin::MarkAsGarbage(Material);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
	const auto Prepared = Durin::Testing::TranslateMaterial(Before);
	ASSERT_TRUE(Prepared);
	auto Reader = std::async(std::launch::async, [Before] {
		return Durin::Testing::InspectMaterialSource(Durin::Testing::TranslateMaterial(Before));
	});
	const auto Local = Durin::Testing::InspectMaterialSource(Prepared);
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
	const Durin::FMaterialTranslatedProgram Prepared =
		Durin::Testing::TranslateMaterial(Input);
	ASSERT_TRUE(Prepared);
	EXPECT_TRUE(Input.IR.GetValues().empty());
	ASSERT_TRUE(Prepared.Evaluation.LiveNodes.empty());
	EXPECT_EQ(Prepared.UniformProgram->InputCount(), 0u);
	EXPECT_EQ(Input.IR.GetAttribute(EMaterialProperty::MP_BaseColor).Literal,
		(Durin::FMaterialProgramLiteral{0.f, 0.f, 0.f, 0.f}));
	EXPECT_EQ(Input.IR.GetAttribute(EMaterialProperty::MP_Normal).Literal,
		(Durin::FMaterialProgramLiteral{0.0f, 0.0f, 1.0f, 0.0f}));
	std::string Source;

	const auto SourceGeneration = Durin::Testing::InspectMaterialSource(Prepared);
	ASSERT_TRUE(SourceGeneration);
	Source = SourceGeneration.Source;
	EXPECT_EQ(Source.find("BaseColorTexture.Sample"), std::string::npos);
	EXPECT_EQ(Source.find("NormalTexture.Sample"), std::string::npos);
	Durin::FModuleManager::Get().LoadModule("RenderCore");
	const auto Compiled = Durin::Testing::CompileMaterial(Input);
	ASSERT_TRUE(Compiled);
	size_t ActiveBindings = 0;
	for (const auto& Shader : Compiled->CompiledShaders)
		ActiveBindings += Shader->Descriptors.size();
	std::cout << "[MaterialOutputDefaultBaseline] input_ir_nodes="
		<< Input.IR.GetValues().size()
		<< " ir_nodes=" << Prepared.Evaluation.LiveNodes.size()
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
	EXPECT_FALSE(Validation.Diagnostics.front().Message.empty());
}

TEST(FMaterialProgramProjectionTests,
	InactiveComponentsSignedZeroAndDeadNodesDoNotChangeProgram)
{
	using namespace Durin;
	const auto Build = [](FMaterialProgramLiteral Literal, bool Dead = false) {
		auto Input = MakeSyntheticMaterialCompilerInput();
		Testing::FDetachedGraph Graph;
		auto& Offset = Graph.Roots.Attribute(EMaterialProperty::MP_WorldPositionOffset);
		Offset.bExpression = true;
		Offset.ExpressionIndex = Graph.Append(MIR::FConstant{EMaterialProgramValueType::Float3, Literal});
		if (Dead) Graph.Append(MIR::FConstant{EMaterialProgramValueType::Float, {-0.f}});
		Input.IR = Graph.Freeze();
		return Input;
	};
	const auto BaselineInput = Build({0, 1, 0});
	const Durin::FMaterialTranslatedProgram Baseline =
		Durin::Testing::TranslateMaterial(BaselineInput);
	ASSERT_TRUE(Baseline);
	const auto ExpectEquivalent = [&](Durin::MIR::FCompilerInput Candidate) {
		const auto Result = Durin::Testing::TranslateMaterial(Candidate);
		ASSERT_TRUE(Result);
		EXPECT_EQ(Durin::Testing::InspectMaterialSource(Result).Source, Durin::Testing::InspectMaterialSource(Baseline).Source);
		EXPECT_EQ(Result.UniformProgram->NumericParameters, Baseline.UniformProgram->NumericParameters);
		EXPECT_EQ(Result.UniformProgram->TextureParameters, Baseline.UniformProgram->TextureParameters);
		EXPECT_EQ(Result.UniformProgram->Preshader, Baseline.UniformProgram->Preshader);
	};

	ExpectEquivalent(Build({0, 1, 0, 123}));
	ExpectEquivalent(Build({-0.f, 1, 0}));
	ExpectEquivalent(Build({0, 1, 0}, true));
}

TEST(FMaterialProgramProjectionTests, FreshGraphsPreserveSourceAcrossIndependentConstructionOrder)
{
	using namespace Durin;
	const auto Build = [](bool Reverse) {
		auto Input = MakeSyntheticMaterialCompilerInput();
		Testing::FDetachedGraph Graph;
		const auto Constant = [&](float X) { return Graph.Append(MIR::FConstant{EMaterialProgramValueType::Float, {X}}); };
		if (Reverse) Constant(99.f); // Shift every live value without changing the selected program.
		const auto First = Constant(Reverse ? .25f : .75f);
		const auto Second = Constant(Reverse ? .75f : .25f);
		auto& Root = Graph.Roots.Attribute(EMaterialProperty::MP_Metallic);
		Root.bExpression = true;
		Root.ExpressionIndex = Graph.Append(MIR::FOperator{EMaterialProgramValueType::Float, MIR::EOperator::Subtract, {Reverse ? Second : First, Reverse ? First : Second}});
		Input.IR = Graph.Freeze();
		return Durin::Testing::TranslateMaterial(Input);
	};
	const auto A = Build(false);
	const auto B = Build(true);
	ASSERT_TRUE(A);
	ASSERT_TRUE(B);
	const auto First = Durin::Testing::InspectMaterialSource(A);
	const auto Second = Durin::Testing::InspectMaterialSource(B);
	ASSERT_TRUE(First);
	ASSERT_TRUE(Second);
	EXPECT_EQ(First.Source, Second.Source);
}

TEST(FMaterialProgramProjectionTests, SubtractionPreservesOperandOrder)
{
	using namespace Durin;
	auto Input = MakeSyntheticMaterialCompilerInput();
	const auto Build = [](uint32 Left, uint32 Right) {
		Testing::FDetachedGraph Graph;
		Graph.Append(MIR::FConstant{EMaterialProgramValueType::Float, {.75f}});
		Graph.Append(MIR::FConstant{EMaterialProgramValueType::Float, {.25f}});
		Graph.Append(MIR::FOperator{Durin::EMaterialProgramValueType::Float, MIR::EOperator::Subtract, {Left, Right}});
		auto& Root = Graph.Roots.Attribute(EMaterialProperty::MP_Metallic);
		Root.bExpression = true;
		Root.ExpressionIndex = 2;
		return Graph.Freeze();
	};
	Input.IR = Build(0, 1);
	const auto A = Durin::Testing::TranslateMaterial(Input);
	Input.IR = Build(1, 0);
	const auto B = Durin::Testing::TranslateMaterial(Input);
	ASSERT_TRUE(A);
	ASSERT_TRUE(B);
	EXPECT_NE(Durin::Testing::InspectMaterialSource(A).Source, Durin::Testing::InspectMaterialSource(B).Source);
}

TEST(FMaterialModuleTests, GrowthAndFreezePreserveOnlyOwnedReferences)
{
	using namespace Durin;
	using Type = EMaterialProgramValueType;
	static_assert(!std::is_copy_constructible_v<MIR::FModuleBuilder>);
	static_assert(!std::is_copy_constructible_v<MIR::FValueList>);
	MIR::FModuleBuilder Builder;
	const auto& First = Builder.Append(MIR::FConstant{Type::Float, {.25f}});
	MIR::FModuleBuilder Foreign;
	const auto& Other = Foreign.Append(MIR::FConstant{Type::Float, {.25f}});
	EXPECT_FALSE(Builder.GetValues().IndexOf(Other));
	EXPECT_FALSE(Foreign.GetValues().IndexOf(First));
	const auto FirstIndex = Builder.GetValues().IndexOf(First);
	ASSERT_EQ(FirstIndex, 0u);
	for (uint32 I = 1; I < MaterialFunctionMaxExpandedNodes; ++I)
		Builder.Append(MIR::FOperator{Type::Float, MIR::EOperator::Add, {*FirstIndex, *FirstIndex}});
	MIR::FModuleRoots Roots;
	auto& Root = Roots.Attribute(EMaterialProperty::MP_Roughness);
	Root.bExpression = true;
	Root.ExpressionIndex = MaterialFunctionMaxExpandedNodes - 1;
	const auto Frozen = std::move(Builder).Freeze(Roots);
	Roots.AttributeRoots.clear();
	const auto Reader = Frozen;
	EXPECT_EQ(&Reader.GetValues().front(), &First);
	EXPECT_EQ(&Reader.GetValues(), &Frozen.GetValues());
	EXPECT_EQ(&Reader.GetAttribute(EMaterialProperty::MP_Roughness), &Frozen.GetAttribute(EMaterialProperty::MP_Roughness));
	EXPECT_EQ(Reader.GetAttribute(EMaterialProperty::MP_Roughness).ExpressionIndex, MaterialFunctionMaxExpandedNodes - 1);
	EXPECT_EQ(Reader.GetValues().IndexOf(First), FirstIndex);
	EXPECT_FALSE(Reader.GetValues().IndexOf(Other));
	EXPECT_GT(Reader.GetArenaBlockCount(), 1u);
	EXPECT_LT(Reader.GetArenaBlockCount(), Reader.GetValues().size());
	EXPECT_TRUE(std::ranges::equal(Reader.GetValues().back().GetUses(), std::array{0u, 0u}));
}

TEST(FMaterialModuleTests, NativeBodySurvivesTheBuilderAndOriginatingReader)
{
	using namespace Durin;
	using Type = EMaterialProgramValueType;
	const auto Populate = [](MIR::FModuleBuilder& Builder, size_t Padding) {
		Builder.Append(MIR::FParameter{Type::Float, MIR::EParameter::Parameter, "long_material_parameter_name"});
		Builder.Append(MIR::FShaderFunctionCall{{{Type::Float}, {Type::Float}, std::string(Padding, ' ') + "return arg0;"}, {0}});
	};
	const auto Build = [&](size_t Padding) {
		MIR::FModuleBuilder Builder;
		Populate(Builder, Padding);
		MIR::FModuleRoots Roots;
		auto& Root = Roots.Attribute(EMaterialProperty::MP_Roughness);
		Root.bExpression = true;
		Root.ExpressionIndex = 1;
		return std::move(Builder).Freeze(Roots);
	};
	{
		MIR::FModuleBuilder Aborted;
		Populate(Aborted, 4096);
	}
	const auto Small = Build(0);
	auto Large = Build(4096);
	const auto Bytes = Large.GetRetainedBytes();
	EXPECT_GT(Bytes, Small.GetRetainedBytes() + 4000);
	const auto* First = &Large.GetValues().front();
	std::promise<void> Release;
	auto Worker = std::async(std::launch::async, [Module = Large, First, Gate = Release.get_future()] {
		Gate.wait();
		const auto& Values = Module.GetValues();
		const auto& Call = Values.back().Get<MIR::FShaderFunctionCall>();
		return &Values.front() == First && Call.GetDefinition().Body == std::string(4096, ' ') + "return arg0;"
			&& Values.front().Get<MIR::FParameter>().GetName() == "long_material_parameter_name"
			&& Module.GetAttribute(EMaterialProperty::MP_Roughness).ExpressionIndex == 1;
	});
	Large = {};
	Release.set_value();
	EXPECT_TRUE(Worker.get());
	std::cout << "[MIR storage] native_small=" << Small.GetRetainedBytes() << " native_large=" << Bytes << '\n';
}

TEST(FMaterialValueBuilderTests, DuplicateOrderedProductsShareOneLiveComputation)
{
	using namespace Durin;
	using Type = EMaterialProgramValueType;
	using P = EMaterialProperty;
	MIR::FCompilerInput Input;
	ASSERT_TRUE(BuildDefaultMaterialCompilerEnvironment(Input.Environment));
	Input.Parameters = {{std::string("tint"), EMaterialParameterType::Vector4}, {std::string("strength"), EMaterialParameterType::Scalar}};
	Testing::FDetachedGraph Graph;
	MIR::FValueBuilder E(Graph.Module);
	const auto Product = [&](const char* Name) {
		const auto RGBA = E.Emit(MIR::FParameter{Type::Float4, MIR::EParameter::Parameter, Name}).value();
		const auto Tint = E.Emit(MIR::FSwizzle{Type::Float3, 3, {0, 1, 2}}, {RGBA}).value();
		const auto Strength = E.Emit(MIR::FParameter{Type::Float, MIR::EParameter::Parameter, "strength"}).value();
		const auto Splat = E.Emit(MIR::FComposite{Type::Float3, MIR::EComposite::Splat3}, {Strength}).value();
		return E.Emit(MIR::FOperator{Type::Float3, MIR::EOperator::Multiply}, {Tint, Splat}).value();
	};
	const auto A = Product("Tint"), B = Product("tint");
	EXPECT_EQ(A, B);
	EXPECT_EQ(Graph.Module.GetValues().size(), 5u);
	auto& Color = Graph.Roots.Attribute(P::MP_BaseColor);
	auto& Emissive = Graph.Roots.Attribute(P::MP_EmissiveColor);
	Color.bExpression = Emissive.bExpression = true;
	Color.ExpressionIndex = E.BindRoot(A).value();
	Emissive.ExpressionIndex = E.BindRoot(B).value();
	Input.IR = Graph.Freeze();
	const auto Program = Durin::Testing::TranslateMaterial(Input);
	ASSERT_TRUE(Program) << FormatMaterialProgramDiagnostics(Program.Diagnostics);
	EXPECT_EQ(Input.IR.GetAttribute(P::MP_BaseColor).ExpressionIndex, Input.IR.GetAttribute(P::MP_EmissiveColor).ExpressionIndex);
}

TEST(FMaterialValueBuilderTests, OperandOrderNativeBodiesAndModuleOwnershipSeparateValues)
{
	using namespace Durin;
	using Type = EMaterialProgramValueType;
	MIR::FModuleBuilder Module, Other;
	MIR::FValueBuilder E(Module), Independent(Other);
	const auto A = E.Emit(MIR::FConstant{Type::Float, {.1f}}).value(), B = E.Emit(MIR::FParameter{Type::Float, MIR::EParameter::Parameter, "b"}).value();
	EXPECT_NE(A, B);
	const auto Copy = Independent.Emit(MIR::FConstant{Type::Float, {.1f}}).value();
	EXPECT_NE(A, Copy);
	EXPECT_FALSE(E.Emit(MIR::FOperator{Type::Float, MIR::EOperator::Subtract}, {A, Copy}));
	const auto Sub = MIR::FOperator{Type::Float, MIR::EOperator::Subtract};
	EXPECT_NE(E.Emit(MIR::FOperator(Sub), {A, B}).value(), E.Emit(MIR::FOperator(Sub), {B, A}).value());
	const auto Call = [&](std::string Body, MIR::FValueRef Arg) {
		return E.Emit(MIR::FShaderFunctionCall({{Type::Float}, {Type::Float}, std::move(Body)}), {Arg}).value();
	};
	const auto FirstCall = Call("return arg0;", A);
	EXPECT_EQ(FirstCall, Call("return arg0;", A));
	EXPECT_NE(FirstCall, Call("return -arg0;", A));
	EXPECT_NE(FirstCall, Call("return arg0;", B));
}

TEST(FMaterialValueBuilderTests, IdenticalSamplesShareAcrossChannelsButRespectBindingsAndGradients)
{
	using namespace Durin;
	using Type = EMaterialProgramValueType;
	using Mode = EMaterialTextureReadMode;
	using P = EMaterialProperty;
	auto Input = MakeSyntheticMaterialCompilerInput();
	Input.Parameters = {{std::string("other"), EMaterialParameterType::Texture}, {std::string("texture"), EMaterialParameterType::Texture}};
	Testing::FDetachedGraph Graph;
	MIR::FValueBuilder E(Graph.Module);
	const auto Tex = E.Emit(MIR::FParameter{Type::Texture2D, MIR::EParameter::TextureParameter, "texture"}).value();
	const auto UV = E.Emit(MIR::FConstant{Type::Float2, {}}).value();
	const auto Read = [&] { return E.Emit(MIR::FTextureRead{Type::Float4, EMaterialTextureReadMode::Implicit, MIR::ETexture::TextureSample2D}, {Tex, UV}).value(); };
	const auto Channel = [&](MIR::FValueRef Sample, uint8 Lane) { return E.Emit(MIR::FSwizzle{Type::Float, 1, {Lane}}, {Sample}).value(); };
	const auto First = Read();
	const auto Pixel = Channel(First, 0);
	const auto Unit = E.Emit(MIR::FOperator{Type::Float, MIR::EOperator::Normalize}, {Pixel}).value();
	EXPECT_EQ(Unit->LegalStages, EMaterialEvaluationStage::Pixel);
	EXPECT_FALSE(E.Emit(MIR::FVertexInterpolator{Type::Float}, {Unit}));
	EXPECT_EQ(Pixel, Channel(Read(), 0));
	EXPECT_NE(Channel(First, 0), Channel(First, 1));
	EXPECT_EQ(First, Read());
	const auto Other = E.Emit(MIR::FParameter{Type::Texture2D, MIR::EParameter::TextureParameter, "other"}).value();
	const auto DX = E.Emit(MIR::FConstant{Type::Float2, {1.f, 0.f}}).value();
	const auto DY = E.Emit(MIR::FConstant{Type::Float2, {0.f, 1.f}}).value();
	const auto Grad = [&](auto Binding, auto X, auto Y) {
		return E.Emit(MIR::FTextureRead{Type::Float4, Mode::Grad, MIR::ETexture::TextureSample2D}, {Binding, UV, X, Y}).value();
	};
	EXPECT_EQ(Grad(Tex, DX, DY), Grad(Tex, DX, DY));
	EXPECT_NE(Grad(Tex, DX, DY), Grad(Tex, DY, DX));
	EXPECT_NE(Grad(Tex, DX, DY), Grad(Other, DX, DY));
	EXPECT_NE(Grad(Tex, DX, DY), First);
	const auto Zero = E.Emit(MIR::FConstant{Type::Float, {}}).value();
	const auto One = E.Emit(MIR::FConstant{Type::Float, {1.f}}).value();
	const auto Mip = [&](Mode ReadMode, auto Coordinates, auto MipValue) {
		return E.Emit(MIR::FTextureRead{Type::Float4, ReadMode, MIR::ETexture::TextureSample2D},
			{Tex, Coordinates, MipValue}).value();
	};
	EXPECT_NE(Mip(Mode::Bias, UV, Zero), Mip(Mode::Level, UV, Zero));
	EXPECT_NE(Mip(Mode::Bias, UV, Zero), Mip(Mode::Bias, UV, One));
	EXPECT_NE(Mip(Mode::Bias, UV, Zero), Mip(Mode::Bias, DX, Zero));
	const auto Simplified = E.Emit(MIR::FOperator{Type::Float, MIR::EOperator::Multiply}, {Pixel, One}).value();
	EXPECT_EQ(Simplified, Pixel);
	EXPECT_FALSE(E.Emit(MIR::FVertexInterpolator{Type::Float}, {Simplified}));
	auto& Roughness = Graph.Roots.Attribute(P::MP_Roughness);
	auto& Metallic = Graph.Roots.Attribute(P::MP_Metallic);
	Roughness.bExpression = Metallic.bExpression = true;
	Roughness.ExpressionIndex = E.BindRoot(Pixel).value();
	Metallic.ExpressionIndex = E.BindRoot(Channel(Read(), 1)).value();
	Input.IR = Graph.Freeze();
	auto Translation = Testing::TranslateMaterial(Input);
	ASSERT_TRUE(Translation) << FormatMaterialProgramDiagnostics(Translation.Diagnostics);
	const auto Jobs = PrepareMaterialShaderJobs(Translation);
	ASSERT_TRUE(Jobs);
	bool SawBoth = false;
	for (size_t I = 0; I < Translation.Entries.size(); ++I)
	{
		const auto& Fields = Translation.Entries[I].Requirements.AttributeIDs;
		const bool R = std::ranges::contains(Fields, Roughness.AttributeID);
		const bool M = std::ranges::contains(Fields, Metallic.AttributeID);
		SawBoth |= R && M;
		const auto& Source = Jobs->at(Translation.Entries[I].ResourceIndex).Source;
		const auto Pos = Source.find(".Sample(");
		EXPECT_EQ(Pos != std::string::npos, R || M);
		if (Pos != std::string::npos) EXPECT_EQ(Source.find(".Sample(", Pos + 1), std::string::npos);
	}
	EXPECT_TRUE(SawBoth);
}

TEST(FMaterialValueBuilderTests, OnlyExactWidthPreservingIdentitiesDisappear)
{
	using namespace Durin;
	using Type = EMaterialProgramValueType;
	MIR::FModuleBuilder Module;
	MIR::FValueBuilder Builder(Module);
	const auto Scalar = [&](float X) { return Builder.Emit(MIR::FConstant{Type::Float, {X}}); };
	const auto X = Builder.Emit(MIR::FExternal{Type::Float, MIR::EExternal::Time}).value();
	const auto Multiply = [&](auto Left, auto Right) {
		return Builder.Emit(MIR::FOperator{Type::Float, MIR::EOperator::Multiply}, {Left, Right});
	};
	const auto One = Scalar(1.f).value();
	EXPECT_EQ(Multiply(One, X).value(), X);
	EXPECT_EQ(Multiply(X, One).value(), X);
	EXPECT_NE(Multiply(X, Scalar(std::nextafter(1.f, 2.f)).value()).value(), X);
	for (float Zero : {0.f, -0.f})
		EXPECT_TRUE(Multiply(X, Scalar(Zero).value()).value()->As<MIR::FOperator>());
	EXPECT_FALSE(Scalar(std::numeric_limits<float>::infinity()));
	EXPECT_FALSE(Scalar(std::numeric_limits<float>::quiet_NaN()));
	EXPECT_FALSE(Builder.Emit(MIR::FOperator{Type::Float, MIR::EOperator::Sqrt}, {Scalar(-1.f).value()}));
	const auto Vector = Builder.Emit(MIR::FConstant{Type::Float3, {2, 3, 4}}).value();
	const auto Ones = Builder.Emit(MIR::FComposite{Type::Float3, MIR::EComposite::Splat3}, {One}).value();
	EXPECT_FALSE(Multiply(Vector, One));
	EXPECT_EQ(Builder.Emit(MIR::FOperator{Type::Float3, MIR::EOperator::Multiply}, {Vector, Ones}).value(), Vector);
}

TEST(FMaterialValueBuilderTests, OrderedArgumentsDetermineTheSelectedProgram)
{
	using namespace Durin;
	using Type = EMaterialProgramValueType;
	const auto Build = [](bool ReverseStorage, bool ReverseUses) {
		auto Input = MakeSyntheticMaterialCompilerInput();
		Testing::FDetachedGraph Graph;
		MIR::FValueBuilder E(Graph.Module);
		const auto Time = [&] { return E.Emit(MIR::FExternal{Type::Float, MIR::EExternal::Time}).value(); };
		const auto One = [&] { return E.Emit(MIR::FConstant{Type::Float, {1, 2, 3, 4}}).value(); };
		const auto A = ReverseStorage ? One() : Time();
		const auto B = ReverseStorage ? Time() : One();
		const bool Swap = ReverseStorage != ReverseUses;
		const auto Difference = E.Emit(MIR::FOperator{Type::Float, MIR::EOperator::Subtract}, {Swap ? B : A, Swap ? A : B}).value();
		const auto Args = std::array{Difference, ReverseStorage ? B : A, Difference};
		const auto Call = E.Emit(MIR::FShaderFunctionCall{
			{{Type::Float3}, {Type::Float, Type::Float, Type::Float}, "return float3(arg0, arg1, arg2);"}}, std::span<const MIR::FValueRef>(Args)).value();
		EXPECT_TRUE(std::ranges::equal(Call->GetUses(), Args, {}, std::identity{}, [&](auto Ref) { return Graph.Module.GetValues().IndexOf(*Ref).value(); }));
		auto& Root = Graph.Roots.Attribute(EMaterialProperty::MP_EmissiveColor);
		Root.bExpression = true;
		Root.ExpressionIndex = E.BindRoot(Call).value();
		Input.IR = Graph.Freeze();
		return Testing::TranslateMaterial(Input);
	};
	const auto Original = Build(false, false);
	const auto Reordered = Build(true, false);
	const auto Reversed = Build(false, true);
	ASSERT_TRUE(Original);
	ASSERT_TRUE(Reordered);
	ASSERT_TRUE(Reversed);
	const auto Source = Testing::InspectMaterialSource(Original).Source;
	EXPECT_EQ(Source, Testing::InspectMaterialSource(Reordered).Source);
	EXPECT_NE(Source, Testing::InspectMaterialSource(Reversed).Source);
}

TEST(FMaterialValueBuilderTests, InvalidArityCannotExposeMissingOrTruncatedOperands)
{
	using namespace Durin;
	using Type = EMaterialProgramValueType;
	const MIR::FTextureRead Short{Type::Float4, EMaterialTextureReadMode::Grad, MIR::ETexture::TextureSample2D, {0, 1, 2}};
	EXPECT_EQ(Short.GetUses().size(), 3u);
	EXPECT_FALSE(GetMaterialProgramNodeSignature(Short));
	const MIR::FTextureRead Long{Type::Float4, EMaterialTextureReadMode::Grad, MIR::ETexture::TextureSample2D, {0, 1, 2, 3, 4}};
	EXPECT_TRUE(Long.GetUses().empty());
	EXPECT_FALSE(GetMaterialProgramNodeSignature(Long));
	const MIR::FOperator Add{Type::Float, MIR::EOperator::Add, {1, 0}};
	EXPECT_TRUE(std::ranges::equal(Add.GetUses(), std::array{1u, 0u}));
	EXPECT_EQ(Add.As<MIR::FTextureRead>(), nullptr);
}

TEST(FMaterialValueBuilderTests, MaximumExpandedGraphRespectsInputBudget)
{
	using namespace Durin;
	using Type = EMaterialProgramValueType;
	MIR::FModuleBuilder Nodes, Links, Text;
	MIR::FValueBuilder N(Nodes), L(Links), T(Text);
	for (uint32 I = 0; I < MaterialFunctionMaxExpandedNodes; ++I)
		ASSERT_TRUE(N.Emit(MIR::FConstant{Type::Float, {}}));
	EXPECT_EQ(Nodes.GetValues().size(), 1u);
	EXPECT_FALSE(N.Emit(MIR::FConstant{Type::Float, {}}));

	std::array<MIR::FValueRef, MaterialProgramMaxNodeInputCount> Args;
	const MIR::FShaderFunctionCall Wide({{Type::Float}, std::vector<Type>(MaterialProgramMaxNodeInputCount, Type::Float), "return arg0;"});
	Args.fill(L.Emit(MIR::FConstant{Type::Float, {}}).value());
	for (uint32 I = 0; I < MaterialFunctionMaxExpandedLinks / Args.size(); ++I)
		ASSERT_TRUE(L.Emit(MIR::FShaderFunctionCall(Wide), Args));
	EXPECT_EQ(Links.GetValues().size(), 2u);
	EXPECT_FALSE(L.Emit(MIR::FOperator{Type::Float, MIR::EOperator::Sqrt}, {Args.front()}));
	EXPECT_FALSE(L.BindRoot(Args.front()));

	const MIR::FShaderFunctionCall Large({{Type::Float}, {}, std::string(MaterialProgramMaxStringBytes, ' ')}, {});
	for (uint32 I = 0; I < MaterialProgramMaxInputTextBytes / MaterialProgramMaxStringBytes; ++I)
		ASSERT_TRUE(T.Emit(MIR::FShaderFunctionCall(Large)));
	EXPECT_EQ(Text.GetValues().size(), 1u);
	EXPECT_FALSE(T.Emit(MIR::FParameter{Type::Float, MIR::EParameter::Parameter, "x"}));
}

TEST(FMaterialValueBuilderTests, SharedDagAtMaximumDepthRemainsDeterministic)
{
	using namespace Durin;
	using Type = EMaterialProgramValueType;
	MIR::FModuleBuilder Module;
	MIR::FValueBuilder E(Module);
	const auto Branch = [&] {
		auto V = E.Emit(MIR::FParameter{Type::Float, MIR::EParameter::Parameter, "x"}).value();
		for (uint32 I = 1; I < MaterialProgramMaxDepth; ++I)
			V = E.Emit(MIR::FOperator{Type::Float, MIR::EOperator::Add}, {V, V}).value();
		return V;
	};
	const auto A = Branch(), B = Branch();
	EXPECT_EQ(A, B);
	EXPECT_EQ(Module.GetValues().size(), MaterialProgramMaxDepth);
	EXPECT_FALSE(E.Emit(MIR::FOperator{Type::Float, MIR::EOperator::Add}, {A, B}));

	const auto One = E.Emit(MIR::FConstant{Type::Float, {1.f}}).value();
	auto Folded = One;
	for (uint32 I = 0; I < MaterialProgramMaxDepth * 2; ++I)
		Folded = E.Emit(MIR::FOperator{Type::Float, MIR::EOperator::Sqrt}, {Folded}).value();
	EXPECT_EQ(One, Folded);
	EXPECT_EQ(E.Emit(MIR::FOperator{Type::Float, MIR::EOperator::Multiply}, {Folded, A}).value(), A);
	EXPECT_EQ(Module.GetValues().size(), MaterialProgramMaxDepth + 1);
}

TEST(FMaterialProgramProjectionTests,
	CodeAffectingInputsParticipateInIdentityAndRuntimeStateDoesNot)
{
	auto BaselineInput = MakeSyntheticMaterialCompilerInput();
	BaselineInput.Environment.BaseMaterialId = FGuid::NewGuid();
	const auto Baseline = Durin::Testing::TranslateMaterial(BaselineInput);
	ASSERT_TRUE(Baseline);
	const auto ExpectDifferent = [&](Durin::MIR::FCompilerInput Candidate) {
		const auto Result = Durin::Testing::TranslateMaterial(Candidate);
		ASSERT_TRUE(Result);
		EXPECT_NE(Result.Identity, Baseline.Identity);
	};

	Durin::MIR::FCompilerInput ProgramChange = BaselineInput;
	ProgramChange.Environment.BaseMaterialId = FGuid::NewGuid();
	MIR::FModuleRoots ChangedRoots;
	ChangedRoots.Attribute(EMaterialProperty::MP_WorldPositionOffset).Literal.X = .125f;
	ProgramChange.IR = MIR::FModuleBuilder{}.Freeze(ChangedRoots);
	ExpectDifferent(std::move(ProgramChange));

	Durin::MIR::FCompilerInput DependencyChange = BaselineInput;
	DependencyChange.Environment.Dependencies.front().ContentHash.HashLow++;
	ExpectDifferent(std::move(DependencyChange));
	Durin::MIR::FCompilerInput CompilerChange = BaselineInput;
	CompilerChange.Environment.CompilerIdentity += ";revision=2";
	ExpectDifferent(std::move(CompilerChange));
	Durin::MIR::FCompilerInput TargetChange = BaselineInput;
	TargetChange.Environment.Target.SettingsDigest.HashLow ^= 1;
	EXPECT_FALSE(Durin::Testing::TranslateMaterial(TargetChange));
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
	EXPECT_EQ(Durin::Testing::TranslateMaterial(ThresholdChange).Identity, Baseline.Identity);
	ThresholdChange.StaticProperties.BlendMode = Durin::EMaterialBlendMode::Masked;
	const auto MaskedIdentity = Durin::Testing::TranslateMaterial(ThresholdChange).Identity;
	ThresholdChange.StaticProperties.OpacityMaskThreshold = 0.75f;
	EXPECT_NE(Durin::Testing::TranslateMaterial(ThresholdChange).Identity, MaskedIdentity);
	ThresholdChange.StaticProperties.OpacityMaskThreshold = -0.0f;
	const auto ZeroIdentity = Durin::Testing::TranslateMaterial(ThresholdChange).Identity;
	ThresholdChange.StaticProperties.OpacityMaskThreshold = 0.0f;
	EXPECT_EQ(Durin::Testing::TranslateMaterial(ThresholdChange).Identity, ZeroIdentity);

	Durin::MIR::FCompilerInput RuntimeOnly = BaselineInput;
	RuntimeOnly.StaticProperties.DepthWritePolicy =
		Durin::EMaterialDepthWritePolicy::Enabled;
	const auto RuntimeOnlyResult =
		Durin::Testing::TranslateMaterial(RuntimeOnly);
	ASSERT_TRUE(RuntimeOnlyResult);
	EXPECT_EQ(RuntimeOnlyResult.Identity, Baseline.Identity);

	auto SchedulingOnly = BaselineInput;
	SchedulingOnly.StaticProperties.BlendablePriority++;
	const auto Rescheduled = Durin::Testing::TranslateMaterial(SchedulingOnly);
	ASSERT_TRUE(Rescheduled);

	Durin::MIR::FCompilerInput Invalid = BaselineInput;
	Invalid.Environment.Dependencies.push_back(
		Invalid.Environment.Dependencies.front());
	const auto InvalidResult = Durin::Testing::TranslateMaterial(Invalid);
	EXPECT_FALSE(InvalidResult);
	ASSERT_FALSE(InvalidResult.Diagnostics.empty());
}

TEST(FMaterialProgramCompilerTests,
	RepeatedTranslationPreservesSourceLayoutAndStageIdentity)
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
	Input.Environment.BaseMaterialId = Durin::FGuid::NewGuid();
	const auto Prepared = Durin::Testing::TranslateMaterial(Input);
	ASSERT_TRUE(Prepared);
	const auto Repeated = Durin::Testing::TranslateMaterial(Input);
	ASSERT_TRUE(Repeated);
	EXPECT_EQ(Repeated.Identity, Prepared.Identity);
	EXPECT_EQ(Repeated.UniformProgram->Layout, Prepared.UniformProgram->Layout);
	const auto Generated = Durin::Testing::InspectMaterialSource(Prepared);
	const auto Regenerated = Durin::Testing::InspectMaterialSource(Repeated);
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

	for (const auto& Job : Durin::Testing::InspectStageRequests(Prepared))
	{
		const bool GBuffer = Job.EntryPoints.front() == "GeometryFragmentMain";
		EXPECT_TRUE(Job.Source.contains("Material/MaterialVertexOutput.slang"));
		EXPECT_EQ(Job.Source.contains("Material/GBufferPass.slang"), GBuffer);
		EXPECT_EQ(std::ranges::contains(Job.AdditionalSourceTrees, "/Engine/Material/GBufferPass",
			&Durin::FShaderSourceTreeDescription::VirtualPath), GBuffer);
	}
	const auto& ForwardBindings = FindCompiledMaterialStage(*Compiled, "FragmentMain")->Descriptors;
	EXPECT_EQ(ForwardBindings.size(), 22u);
	const auto LocalLights = std::ranges::find_if(ForwardBindings, [](const auto& Binding) {
		return Binding.Type == Durin::ERHIBindingType::BufferSRV;
	});
	ASSERT_NE(LocalLights, ForwardBindings.end());
	EXPECT_EQ(LocalLights->Type, Durin::ERHIBindingType::BufferSRV);
	EXPECT_EQ(FindCompiledMaterialStage(*Compiled, "GeometryFragmentMain")->Descriptors.size(), 14u);
	EXPECT_TRUE(FindCompiledMaterialStage(*Compiled, "ShadowFragmentMain")->Descriptors.empty());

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

	const auto Build = [](auto Dead, FMaterialProgramLiteral Inactive = {}) {
		Testing::FDetachedGraph Graph;
		Graph.Append(MIR::FConstant{EMaterialProgramValueType::Float, FMaterialProgramLiteral{.25f}});
		Graph.Append(MIR::FConstant{EMaterialProgramValueType::Float, FMaterialProgramLiteral{.5f}});
		Graph.Append(MIR::FOperator{EMaterialProgramValueType::Float, MIR::EOperator::Add, {0, 1}});
		Graph.Append(MIR::FComposite{EMaterialProgramValueType::Float3, MIR::EComposite::Splat3, {2}});
		Graph.Append(std::move(Dead));
		auto& Root = Graph.Roots.Attribute(EMaterialProperty::MP_BaseColor);
		Root.bExpression = true;
		Root.ExpressionIndex = 3;
		Root.Literal = Inactive;
		return Graph.Freeze();
	};
	Input.IR = Build(MIR::FConstant{EMaterialProgramValueType::Float, {9.f}});
	for (uint32 Index = 0; Index < 40; ++Index) Input.Parameters.push_back({std::format("texture{}", Index), EMaterialParameterType::Texture});
	const auto Baseline = Durin::Testing::TranslateMaterial(Input);
	ASSERT_TRUE(Baseline);
	const auto& Analysis = Baseline;
	EXPECT_EQ(&Analysis.IR.GetValues()[0], &Input.IR.GetValues()[0]);
	EXPECT_EQ(Analysis.Evaluation.LiveNodes.size(), 4u);
	const auto Source = Durin::Testing::InspectMaterialSource(Baseline);
	ASSERT_TRUE(Source);
	EXPECT_EQ(Baseline.UniformProgram->InputCount(), 0u);
	Input.IR = Build(MIR::FParameter{EMaterialProgramValueType::Texture2D, MIR::EParameter::TextureParameter, "texture0"},
		{42, 43, 44});
	const auto Reordered = Durin::Testing::TranslateMaterial(Input);
	ASSERT_TRUE(Reordered);
	EXPECT_EQ(Durin::Testing::InspectMaterialSource(Reordered).Source, Durin::Testing::InspectMaterialSource(Baseline).Source);
	EXPECT_EQ(Reordered.UniformProgram->InputCount(), 0u);
	EXPECT_EQ(Reordered.UniformProgram->Layout.Resources.size(), 0u);
	EXPECT_EQ(Durin::Testing::InspectMaterialSource(Reordered).Source, Source.Source);
	EXPECT_FALSE(Source.Source.contains("MaterialTexture0"));
	Input.IR = Build(MIR::FConstant{EMaterialProgramValueType::Float, {std::numeric_limits<float>::quiet_NaN()}});
	EXPECT_FALSE(Durin::Testing::TranslateMaterial(Input));
}

TEST(FMaterialProgramCompilerTests, DetachedIRRejectsMalformedInputsWithoutAuthoredGraphReconstruction)
{
	using namespace Durin;
	const std::vector<FMaterialCompilerParameterDeclaration> Parameters;
	using Type = EMaterialProgramValueType;
	const auto Validate = [&](auto A, auto B, auto Extend) {
		Testing::FDetachedGraph Graph;
		Graph.Append(std::move(A));
		Graph.Append(std::move(B));
		auto& Root = Graph.Roots.Attribute(EMaterialProperty::MP_Roughness);
		Root.bExpression = true;
		Root.ExpressionIndex = 1;
		Extend(Graph);
		const auto Result = MIR::Validate(Graph.Freeze(), Parameters);
		EXPECT_EQ(bool(Result), Result.Diagnostics.empty());
		return bool(Result);
	};
	const MIR::FConstant Scalar{Type::Float, {.25f}};
	const MIR::FOperator Saturate{Type::Float, MIR::EOperator::Saturate, {0}};
	const auto Done = [](auto&) {};
	ASSERT_TRUE(Validate(Scalar, Saturate, Done));
	EXPECT_FALSE(Validate(Scalar, MIR::FOperator{Type::Float, MIR::EOperator::Saturate, {1}}, Done));
	EXPECT_FALSE(Validate(Scalar, MIR::FOperator{Type::Float, MIR::EOperator::Saturate, {0xffffffffu}}, Done));
	EXPECT_FALSE(Validate(Scalar, MIR::FOperator{Type::Float, MIR::EOperator::Saturate, {}}, Done));
	EXPECT_FALSE(Validate(MIR::FConstant{Type::Float2, {}}, Saturate, Done));
	EXPECT_FALSE(Validate(MIR::FConstant{Type::Float, {std::numeric_limits<float>::infinity()}}, Saturate, Done));
	EXPECT_FALSE(Validate(MIR::FParameter{Type::Float, MIR::EParameter::Parameter, "invalid"}, Saturate, Done));
	EXPECT_FALSE(Validate(Scalar, MIR::FOperator{Type::Float, MIR::EOperator::Saturate, {0}, EMaterialEvaluationStage::Pixel}, Done));
	EXPECT_FALSE(Validate(Scalar, MIR::FSwizzle{Type::Float, 1, {1}, {0}}, Done));
	for (const bool Splat : {false, true})
	{
		const auto Multiply = [Splat](Testing::FDetachedGraph& Graph) {
			Graph.Append(MIR::FComposite{Type::Float3, MIR::EComposite::Splat3, {0}});
			Graph.Append(MIR::FOperator{Type::Float3, MIR::EOperator::Multiply, {2, Splat ? 2u : 0u}});
		};
		EXPECT_EQ(Validate(Scalar, Saturate, Multiply), Splat);
	}
	EXPECT_FALSE(Validate(Scalar, Saturate, [](Testing::FDetachedGraph& Graph) {
		for (uint32 Index = 2; Index <= MaterialProgramMaxDepth; ++Index)
			Graph.Append(MIR::FOperator{Type::Float, MIR::EOperator::Saturate, {Index - 1}});
	}));
	EXPECT_FALSE(Validate(Scalar, Saturate, [](Testing::FDetachedGraph& Graph) {
		Graph.Roots.Attribute(EMaterialProperty::MP_Metallic).Literal.X = std::numeric_limits<float>::quiet_NaN();
	}));
	EXPECT_FALSE(Validate(Scalar, Saturate, [](Testing::FDetachedGraph& Graph) {
		const MIR::FShaderFunctionCall Call({.Result = {Type::Float}, .Parameters = std::vector(8, Type::Float),
			.Body = "return arg0;"}, {0, 0, 0, 0, 0, 0, 0, 0});
		for (uint32 Index = 0; Index < MaterialFunctionMaxExpandedLinks / 8; ++Index) Graph.Append(Call);
	}));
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
	auto Builder = FUniformExpressionBuilder::DeclareInputs(Parameters).value();
	Builder.AddLoad({0, Builder.AllocateOutput(4).value(), 0, 4});
	Builder.AddLoad({1, Builder.AllocateOutput(3).value(), 0, 3});
	Builder.AddLoad({2, Builder.AllocateOutput(2).value(), 0, 2});
	Builder.AddLoad({3, Builder.AllocateOutput(1).value(), 0, 1});
	const auto Built = std::move(Builder).Finalize();
	ASSERT_TRUE(Built);
	EXPECT_TRUE(*Built);
	EXPECT_EQ((*Built)->Layout.Identity.Version, CompiledMaterialRenderLayoutVersion);
	EXPECT_EQ((*Built)->Layout.UniformPayloadSize, 64u);
	EXPECT_EQ((*Built)->Layout.OutputSlotCount(), 3u);
	EXPECT_EQ((*Built)->Layout.Resources.size(), 1u);
	FUniformExpressionData Reordered = **Built;
	std::ranges::reverse(Reordered.NumericParameters);
	for (auto& Load : Reordered.Preshader.Loads) Load.InputIndex = 3 - Load.InputIndex;
	EXPECT_EQ(FUniformProgramAdmission::Admit(Reordered).value()->Layout, (*Built)->Layout);
	for (auto Corrupt : {0, 1, 2, 3, 4, 5, 6})
	{
		FUniformExpressionData Broken = **Built;
		switch (Corrupt)
		{
		case 0: Broken.Preshader.Loads[1].Destination = Broken.Preshader.Loads[0].Destination; break;
		case 1: Broken.Preshader.Loads.front().InputIndex = 4; break;
		case 2: Broken.Preshader.Loads.pop_back(); break;
		case 3: Broken.Preshader.Loads.front().Destination = 16; break;
		case 4: Broken.TextureParameters.front().ResourceIndex = 1; break;
		case 5: Broken.NumericParameters.front().Type = EMaterialParameterType::Texture; break;
		case 6: Broken.Layout.Identity.Id = FGuid::NewGuid(); break;
		}
		EXPECT_FALSE(FUniformProgramAdmission::Admit(Broken)) << Corrupt;
	}
	FUniformExpressionData Duplicate = **Built;
	Duplicate.NumericParameters.front().Id = Duplicate.TextureParameters.front().Id;
	EXPECT_EQ(FUniformProgramAdmission::Admit(Duplicate).error().Error, EMaterialLayoutError::DuplicateParameter);
	FMaterialResourceLimits Limits;
	Limits.Samplers = 2;
	EXPECT_EQ(FUniformProgramAdmission::Admit(**Built, Limits).error().Error, EMaterialLayoutError::ResourceLimit);
	Limits = {};
	Limits.UniformBufferBytes = 64;
	EXPECT_TRUE(FUniformProgramAdmission::Admit(**Built, Limits));
	Limits.UniformBufferBytes = 63;
	EXPECT_EQ(FUniformProgramAdmission::Admit(**Built, Limits).error().Error, EMaterialLayoutError::ResourceLimit);
	Parameters.clear();
	for (uint32 Index = 0; Index < MaterialMaxParameterDefinitionCount; ++Index)
		Parameters.push_back({FGuid{0, 0, 0, Index + 1}, EMaterialParameterType::Vector4});
	auto Maximum = FUniformExpressionBuilder::DeclareInputs(Parameters).value();
	for (uint16 Index = 0; Index < Parameters.size(); ++Index)
		Maximum.AddLoad({Index, Maximum.AllocateOutput(4).value(), 0, 4});
	EXPECT_TRUE(std::move(Maximum).Finalize());
	Parameters.push_back({FGuid::NewGuid(), EMaterialParameterType::Scalar});
	EXPECT_FALSE(FUniformExpressionBuilder::DeclareInputs(Parameters));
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
		EXPECT_FALSE(Durin::Testing::TranslateMaterial(Input));
		std::vector<Durin::FMaterialProgramDiagnostic> Diagnostics;
		EXPECT_FALSE(Durin::Testing::CompileMaterial(Input, &Diagnostics));
		ASSERT_FALSE(Diagnostics.empty());
		EXPECT_FALSE(Diagnostics.front().Message.empty());
	}
}

TEST(FMaterialProgramCompilerTests, CustomNumericTextureAndResourceFreeProgramsCompileWithTheirLayouts)
{
	using namespace Durin;
	MIR::FCompilerInput Input;
	std::expected<void, std::string> Error;
	const auto CompilerEnvironmentResult = BuildDefaultMaterialCompilerEnvironment(Input.Environment, VulkanShaderTarget);
	ASSERT_TRUE(CompilerEnvironmentResult) << CompilerEnvironmentResult.error();
	Input.StaticProperties.BlendMode = EMaterialBlendMode::Masked;
	const std::string Tint = "tint", UV = "uv", Texture = "texture", Amount = "amount";
	Input.Parameters = {{Tint, EMaterialParameterType::Vector4}, {UV, EMaterialParameterType::Vector4},
		{Texture, EMaterialParameterType::Texture}, {Amount, EMaterialParameterType::Scalar}};
	Testing::FDetachedGraph Graph;
	const auto TintValue = Graph.Add(MIR::FParameter{EMaterialProgramValueType::Float4, MIR::EParameter::Parameter, Tint});
	const auto UVParameter = Graph.Add(MIR::FParameter{EMaterialProgramValueType::Float4, MIR::EParameter::Parameter, UV});
	const auto UVValue = Graph.Add(MIR::FSwizzle{EMaterialProgramValueType::Float2, 2, {0, 1}, {UVParameter}});

	const auto TextureValue = Graph.Add(MIR::FParameter{EMaterialProgramValueType::Texture2D, MIR::EParameter::TextureParameter, Texture});
	const auto Sample = Graph.Add(MIR::FTextureRead{EMaterialProgramValueType::Float4, EMaterialTextureReadMode::Implicit, MIR::ETexture::TextureSample2D, {TextureValue, UVValue}});
	const auto Product = Graph.Add(MIR::FOperator{EMaterialProgramValueType::Float4, MIR::EOperator::Multiply, {TintValue, Sample}});
	Graph.Roots.Attribute(EMaterialProperty::MP_BaseColor).bExpression = true;
	Graph.Roots.Attribute(EMaterialProperty::MP_BaseColor).ExpressionIndex = Graph.Add(MIR::FSwizzle{EMaterialProgramValueType::Float3, 3, {0, 1, 2}, {Product}});

	Graph.Roots.Attribute(EMaterialProperty::MP_OpacityMask).bExpression = true;
	const auto MaskInput = Graph.Add(MIR::FParameter{EMaterialProgramValueType::Float, MIR::EParameter::Parameter, Amount});
	const auto Bias = Graph.Add(MIR::FConstant{EMaterialProgramValueType::Float, {.125f}});
	Graph.Roots.Attribute(EMaterialProperty::MP_OpacityMask).ExpressionIndex =
		Graph.Add(MIR::FOperator{EMaterialProgramValueType::Float, MIR::EOperator::Add, {MaskInput, Bias}});
	// This literal is also needed in a GPU-only operation outside the mask closure.
	auto& Roughness = Graph.Roots.Attribute(EMaterialProperty::MP_Roughness);
	Roughness.bExpression = true;
	Roughness.ExpressionIndex = Graph.Add(MIR::FOperator{EMaterialProgramValueType::Float, MIR::EOperator::Sine, {Bias}});
	Input.IR = Graph.Freeze();
	const auto Compiled = Testing::CompileMaterial(Input);
	ASSERT_TRUE(Compiled);
	EXPECT_EQ(Compiled->GetUniformExpressionSet().Layout.Identity.Version, CompiledMaterialRenderLayoutVersion);
	EXPECT_EQ(Compiled->GetUniformExpressionSet().InputCount(), 4u);
	const auto& Entries = Compiled->GetCompilationOutput().Entries;
	const auto Shadow = std::ranges::find(Entries, "FSurfaceMaskedShadowFragmentShader", [](const auto& E) { return E.Shader.ShaderType; });
	ASSERT_NE(Shadow, Entries.end());
	EXPECT_EQ(Shadow->Requirements.AttributeIDs, (std::vector{FMaterialAttributeDefinitionMap::GetID(EMaterialProperty::MP_OpacityMask)}));
	EXPECT_TRUE(std::ranges::any_of(Entries, [](const auto& Entry) {
		return Entry.Requirements.ResourceIndices == std::vector<uint16>{0};
	}));
	EXPECT_TRUE(Shadow->Requirements.ResourceIndices.empty());
	EXPECT_TRUE(Shadow->Requirements.bUsesMask);
	for (const auto Name : {"ShadowFragmentMain", "HitProxyFragmentMain"})
		EXPECT_FALSE(std::ranges::any_of(FindCompiledMaterialStage(*Compiled, Name)->Descriptors,
			[](const auto& B) { return B.Type == ERHIBindingType::Texture || B.Type == ERHIBindingType::Sampler; }));
	// A coverage-only build removes the unrelated base-color texture from its
	// whole-module layout as well as both pixel entry closures.
	auto Coverage = Input; Coverage.StaticProperties.PassUsage = 4 | 8;
	const auto CoverageProgram = Testing::CompileMaterial(Coverage);
	ASSERT_TRUE(CoverageProgram);
	const auto& Mask = CoverageProgram->GetUniformExpressionSet();
	ASSERT_EQ(Mask.Preshader.Loads.size(), 1u);
	ASSERT_EQ(Mask.Preshader.Constants.size(), 1u);
	ASSERT_EQ(Mask.Preshader.Instructions.size(), 1u);
	EXPECT_EQ(Mask.Preshader.Instructions.front().Op, EPreshaderOpcode::Add);
	EXPECT_EQ(Mask.Layout.OutputSlotCount(), 1u);
	EXPECT_TRUE(Mask.Layout.Resources.empty());
	FMaterialRenderRepresentation MaskData;
	ASSERT_TRUE(Testing::EvaluateTestUniforms(CoverageProgram->GetUniformProgram(), MaskData, {{Amount, .5f}}));
	float CoverageValue;
	std::memcpy(&CoverageValue, MaskData.GetUniformPayload().data() + MaterialUniformHeaderBytes, sizeof(CoverageValue));
	EXPECT_FLOAT_EQ(CoverageValue, .625f);
	const auto Full = Testing::TranslateMaterial(Input);
	ASSERT_TRUE(Full);
	EXPECT_TRUE(std::ranges::contains(Full.Evaluation.WholePixel.Nodes, Bias));
	EXPECT_FALSE(std::ranges::contains(Full.Evaluation.WholePixel.Nodes, MaskInput));

	EXPECT_EQ(Compiled->GetUniformExpressionSet().Layout.Resources.size(), 1u);

	FUniformExpressionData Malformed = Compiled->GetUniformExpressionSet();
	Malformed.NumericParameters.pop_back();
	EXPECT_FALSE(FUniformProgramAdmission::Admit(Malformed));
	Malformed = Compiled->GetUniformExpressionSet();
	ASSERT_FALSE(Malformed.Preshader.Loads.empty());
	Malformed.Preshader.Loads.front().Destination = UINT16_MAX;
	EXPECT_FALSE(FUniformProgramAdmission::Admit(Malformed));
	EXPECT_NE(Testing::InspectMaterialSource(Testing::TranslateMaterial(Input)).Source.find("MaterialTexture0.Sample(MaterialSampler0"), std::string::npos);
	std::ranges::reverse(Input.Parameters);
	const auto Reordered = Durin::Testing::TranslateMaterial(Input);
	ASSERT_TRUE(Reordered);
	EXPECT_EQ(Reordered.UniformProgram->Layout, Compiled->GetUniformExpressionSet().Layout);
	Testing::FDetachedGraph Invalid;
	Invalid.Append(MIR::FExternal{EMaterialProgramValueType::Float2, MIR::EExternal::UVChannel, {0xffffffffu}});
	EXPECT_FALSE(MIR::Validate(Invalid.Freeze(), Input.Parameters));

	Input.IR = {};
	Input.Parameters.clear();
	Input.StaticProperties = {.ShadingModel = EMaterialShadingModel::Unlit};
	const auto ResourceFree = Testing::CompileMaterial(Input);
	ASSERT_TRUE(ResourceFree);
	EXPECT_EQ(ResourceFree->GetUniformExpressionSet().InputCount(), 0u);
	for (const auto& Stage : ResourceFree->CompiledShaders)
	{
		if (Stage->SourceEntryPoint == "HitProxyFragmentMain")
		{
			ASSERT_EQ(Stage->Descriptors.size(), 1u);
			EXPECT_EQ(Stage->Descriptors.front().StaticUniform.Slot, ERHIUniformBufferStaticSlot::HitProxy);
		}
		else if (Stage->Frequency == EShaderFrequency::Fragment) EXPECT_TRUE(Stage->Descriptors.empty()) << Stage->SourceEntryPoint;
	}
}

TEST(FMaterialProgramCompilerTests, SampleReadsOneComputedOutputAndKeepsOnlyGpuArithmetic)
{
	using namespace Durin;
	using Type = EMaterialProgramValueType;
	MIR::FCompilerInput Input;
	ASSERT_TRUE(BuildDefaultMaterialCompilerEnvironment(Input.Environment));
	Testing::FDetachedGraph Graph;
	const auto Parameter = [&](const std::string& Name) {
		Input.Parameters.push_back({Name, EMaterialParameterType::Vector4});
		return Graph.Add(MIR::FParameter{Type::Float4, MIR::EParameter::Parameter, Name});
	};
	const auto Tint = Parameter("Tint"), Gain = Parameter("Intensity"), Bias = Parameter("Bias");
	Parameter("Dead");
	const auto Product = Graph.Add(MIR::FOperator{Type::Float4, MIR::EOperator::Multiply, {Tint, Gain}});
	const auto Scale = Graph.Add(MIR::FOperator{Type::Float4, MIR::EOperator::Add, {Product, Bias}});
	Input.Parameters.push_back({std::string("Image"), EMaterialParameterType::Texture});
	const auto Image = Graph.Add(MIR::FParameter{Type::Texture2D, MIR::EParameter::TextureParameter, "Image"});
	const auto UV = Graph.Add(MIR::FConstant{Type::Float2, {.25f, .5f}});
	const auto Sample = Graph.Add(MIR::FTextureRead{Type::Float4, EMaterialTextureReadMode::Implicit,
		MIR::ETexture::TextureSample2D, {Image, UV}});
	const auto Color = Graph.Add(MIR::FOperator{Type::Float4, MIR::EOperator::Multiply, {Sample, Scale}});
	auto& Root = Graph.Roots.Attribute(EMaterialProperty::MP_BaseColor);
	Root.bExpression = true;
	Root.ExpressionIndex = Graph.Add(MIR::FSwizzle{Type::Float3, 3, {0, 1, 2}, {Color}});
	Input.IR = Graph.Freeze();
	const auto Translation = Testing::TranslateMaterial(Input);
	ASSERT_TRUE(Translation);
	const auto& Set = *Translation.UniformProgram;
	const auto& Program = Set.Preshader;
	ASSERT_EQ(Program.Loads.size(), 3u);
	EXPECT_EQ(Set.Layout.OutputSlotCount(), 1u);
	const auto& Evaluation = Translation.Evaluation;
	ASSERT_TRUE(Evaluation.Outputs[Scale]);
	EXPECT_EQ(Evaluation.LiveNodes.size(), 10u);
	EXPECT_FALSE(std::ranges::contains(Evaluation.WholePixel.Nodes, Product));
	EXPECT_TRUE(std::ranges::contains(Evaluation.WholePixel.Nodes, Color));
	const auto Inspection = Testing::InspectMaterialSource(Translation);
	ASSERT_TRUE(Inspection);
	EXPECT_TRUE(std::ranges::contains(Evaluation.WholePixel.Nodes, Sample));
	EXPECT_FALSE(Evaluation.Outputs[Sample]);
	EXPECT_FALSE(Evaluation.Outputs[Color]);
	const auto Map = Testing::CompileMaterial(Input);
	ASSERT_TRUE(Map);
	EXPECT_EQ(Map->GetUniformExpressionSet().Preshader, Program);
	FMaterialRenderRepresentation Data;
	ASSERT_TRUE(Testing::EvaluateTestUniforms(Map->GetUniformProgram(), Data, {
		{std::string("Tint"), FMaterialParameterValue::MakeVector4({1, 2, 3, 4})},
		{std::string("Intensity"), FMaterialParameterValue::MakeVector4({2, 3, 4, 5})},
		{std::string("Bias"), FMaterialParameterValue::MakeVector4({.5, .25, .5, .25})}}));
	const std::array<float, 4> Reference{2.5f, 6.25f, 12.5f, 20.25f};
	ASSERT_EQ(Data.GetUniformPayload().size(), MaterialUniformHeaderBytes + sizeof(Reference));
	EXPECT_EQ(0, std::memcmp(Data.GetUniformPayload().data() + MaterialUniformHeaderBytes, Reference.data(), sizeof(Reference)));
}

TEST(FMaterialProgramCompilerTests, CpuOpcodesDoNotAffectShaderRequests)
{
	using namespace Durin;
	using Type = EMaterialProgramValueType;
	TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	FMaterialCompilerEnvironment Environment;
	ASSERT_TRUE(BuildDefaultMaterialCompilerEnvironment(Environment));
	const FMaterialParameterDefinition Left{.Id = FGuid::NewGuid(), .Name = "Left",
		.Type = EMaterialParameterType::Scalar, .Value = FMaterialParameterValue::MakeScalar(.5f)};
	const FMaterialParameterDefinition Right{.Id = FGuid::NewGuid(), .Name = "Right",
		.Type = EMaterialParameterType::Scalar, .Value = FMaterialParameterValue::MakeScalar(.25f)};
	const std::array Definitions{Left, Right};
	ShaderBuildPrivate::FScopedStageTrace Trace;
	const auto Compile = [&](MIR::EOperator Op) -> std::shared_ptr<const FMaterialShaderMap> {
		Testing::FTestMaterialExpressionGraph Graph;
		auto& A = Graph.Add(MIR::EParameter::Parameter, Type::Float, {}, Left.Id, {}, Definitions);
		auto& B = Graph.Add(MIR::EParameter::Parameter, Type::Float, {}, Right.Id, {}, Definitions);
		auto& Result = Graph.Add(Op, Type::Float, {Testing::MakeLink(A), Testing::MakeLink(B)}, {}, {});
		Graph.Outputs.Get(EMaterialProperty::MP_Roughness) = Testing::MakeLink(Result);
		if (!Graph.Apply(*Material)) return {};
		Environment.BaseMaterialId = Material->GetStateId();
		const auto Capture = SnapshotMaterialCompilerInput(*Material, Environment);
		if (!Capture) return {};
		return Testing::CompileMaterial(*Capture.Snapshot);
	};
	const auto Sum = Compile(MIR::EOperator::Add);
	ASSERT_TRUE(Sum);
	ASSERT_FALSE(Trace.Drain().empty());
	const auto Product = Compile(MIR::EOperator::Multiply);
	ASSERT_TRUE(Product);
	ASSERT_NE(Sum->ShaderMapId, Product->ShaderMapId);
	EXPECT_EQ(Sum->GetUniformExpressionSet().Layout, Product->GetUniformExpressionSet().Layout);
	EXPECT_NE(Sum->GetUniformExpressionSet().Preshader, Product->GetUniformExpressionSet().Preshader);
	using ShaderBuildPrivate::EStageEvent;
	const auto Events = Trace.Drain();
	ASSERT_FALSE(Product->RequiredEntries.empty());
	EXPECT_EQ(std::ranges::count(Events, EStageEvent::MemoryHit, &ShaderBuildPrivate::FStageEvent::Kind),
		Product->CompiledShaders.size());

	FUniformExpressionCache Cache;
	for (const auto& Map : {Sum, Product, Sum})
	{
		FMaterialUniformInputs Inputs(Map->GetUniformProgram());
		for (const auto& Definition : Definitions)
		{
			const auto Input = Map->FindParameterInput(Definition.GetParameterInfo());
			ASSERT_TRUE(Input);
			ASSERT_TRUE(Inputs.SetParameter(*Input, Definition.Value));
		}
		ASSERT_TRUE(Cache.Evaluate(Map, Inputs));
		float Result;
		std::memcpy(&Result, Cache.GetRepresentation().GetUniformPayload().data() + MaterialUniformHeaderBytes, sizeof(Result));
		EXPECT_FLOAT_EQ(Result, Map == Sum ? .75f : .125f);
		EXPECT_EQ(Cache.GetRepresentation().GetProgram(), Map->GetUniformProgram().get());
	}
	EXPECT_TRUE(Trace.Drain().empty());
}

namespace
{
	// Read the same projection as the shader without assuming an allocation order.
	auto ExpectUniformOutput(const Durin::FMaterialRenderRepresentation& Data,
		Durin::FPreshaderRange Range, std::initializer_list<float> Expected) -> void
	{
		ASSERT_EQ(Range.Width, Expected.size());
		const auto Offset = Durin::MaterialUniformHeaderBytes + Range.Offset * sizeof(float);
		const auto Bytes = Data.GetUniformPayload();
		ASSERT_LE(Offset + Expected.size() * sizeof(float), Bytes.size());
		EXPECT_EQ(std::memcmp(Bytes.data() + Offset, Expected.begin(), Expected.size() * sizeof(float)), 0);
	}
}

TEST(FMaterialProgramCompilerTests, FourScalarOutputsPackDeterministicallyAndRespectTheByteLimit)
{
	using namespace Durin;
	MIR::FCompilerInput Input;
	ASSERT_TRUE(BuildDefaultMaterialCompilerEnvironment(Input.Environment));
	Testing::FDetachedGraph Graph;
	std::vector<uint32> Roots;
	for (const auto Property : {EMaterialProperty::MP_Metallic, EMaterialProperty::MP_Roughness,
		EMaterialProperty::MP_Specular, EMaterialProperty::MP_AmbientOcclusion})
	{
		const auto Name = std::format("Edit{}", Roots.size());
		Input.Parameters.push_back({Name, EMaterialParameterType::Scalar});
		auto& Root = Graph.Roots.Attribute(Property);
		Root.bExpression = true;
		Root.ExpressionIndex = Graph.Add(MIR::FParameter{EMaterialProgramValueType::Float, MIR::EParameter::Parameter, Name});
		Roots.push_back(Root.ExpressionIndex);
	}
	Input.IR = Graph.Freeze();
	Input.Environment.ResourceLimits.UniformBufferBytes = MaterialUniformHeaderBytes + 16;
	const auto First = Testing::TranslateMaterial(Input);
	ASSERT_TRUE(First);
	const auto& Set = *First.UniformProgram;
	EXPECT_EQ(Set.Layout.OutputSlotCount(), 1u);
	ASSERT_EQ(Set.Preshader.Loads.size(), 4u);
	EXPECT_TRUE(Set.Preshader.Instructions.empty());
	EXPECT_EQ(Set.Preshader.ScratchSlots, 0u);
	const auto Verify = [&](const FMaterialTranslatedProgram& Translation) {
		FMaterialRenderRepresentation Data;
		ASSERT_TRUE(Testing::EvaluateTestUniforms(Translation.UniformProgram, Data, {
			{std::string("Edit0"), .125f}, {std::string("Edit1"), .25f},
			{std::string("Edit2"), .375f}, {std::string("Edit3"), .5f}}));
		for (size_t Index = 0; Index < Roots.size(); ++Index)
		{
			const auto Output = Translation.Evaluation.Outputs[Roots[Index]];
			ASSERT_TRUE(Output);
			ExpectUniformOutput(Data, *Output, {.125f * (Index + 1)});
		}
	};
	Verify(First);
	std::ranges::reverse(Input.Parameters);
	const auto Second = Testing::TranslateMaterial(Input);
	ASSERT_TRUE(Second);
	EXPECT_EQ(Set.Layout, Second.UniformProgram->Layout);
	Verify(Second);
	--Input.Environment.ResourceLimits.UniformBufferBytes;
	EXPECT_FALSE(Testing::TranslateMaterial(Input));
}

TEST(FMaterialProgramCompilerTests, ContiguousViewsShareStorageAndPermutationsExecute)
{
	using namespace Durin;
	using Type = EMaterialProgramValueType;
	MIR::FCompilerInput Input;
	ASSERT_TRUE(BuildDefaultMaterialCompilerEnvironment(Input.Environment));
	Testing::FDetachedGraph Graph;
	const std::string Name = "Color";
	Input.Parameters.push_back({Name, EMaterialParameterType::Vector4});
	const auto Value = Graph.Add(MIR::FParameter{Type::Float4, MIR::EParameter::Parameter, Name});
	const auto RGB = Graph.Add(MIR::FSwizzle{Type::Float3, 3, {1, 2, 3}, {Value}});
	const auto Green = Graph.Add(MIR::FSwizzle{Type::Float, 1, {1}, {RGB}});
	const auto Reverse = Graph.Add(MIR::FSwizzle{Type::Float3, 3, {2, 1, 0}, {RGB}});
	const auto Root = [&](EMaterialProperty Property, uint32 Index) {
		auto& Output = Graph.Roots.Attribute(Property);
		Output.bExpression = true;
		Output.ExpressionIndex = Index;
	};
	Root(EMaterialProperty::MP_BaseColor, RGB);
	Root(EMaterialProperty::MP_Roughness, Green);
	Root(EMaterialProperty::MP_EmissiveColor, Reverse);
	Input.IR = Graph.Freeze();
	const auto Translation = Testing::TranslateMaterial(Input);
	ASSERT_TRUE(Translation);
	const auto& Outputs = Translation.Evaluation.Outputs;
	ASSERT_TRUE(Outputs[Green] && Outputs[RGB] && Outputs[Reverse]);
	EXPECT_EQ(Outputs[Green]->Offset, Outputs[RGB]->Offset + 1);
	const auto& Program = Translation.UniformProgram->Preshader;
	ASSERT_EQ(Program.Loads.size(), 1u);
	EXPECT_EQ(Program.Loads.front().FirstLane, 1u);
	EXPECT_EQ(Program.Loads.front().Width, 3u);
	EXPECT_EQ(Program.ScratchSlots, 0u);
	ASSERT_EQ(Program.Instructions.size(), 1u);
	EXPECT_EQ(Program.Instructions.front().Op, EPreshaderOpcode::Swizzle);
	const auto Map = Testing::CompileMaterial(Input);
	ASSERT_TRUE(Map);
	FMaterialRenderRepresentation Data;
	ASSERT_TRUE(Testing::EvaluateTestUniforms(Map->GetUniformProgram(), Data,
		{{Name, FMaterialParameterValue::MakeVector4({1, 2, 3, 4})}}));
	ExpectUniformOutput(Data, *Outputs[RGB], {2.f, 3.f, 4.f});
	ExpectUniformOutput(Data, *Outputs[Green], {3.f});
	ExpectUniformOutput(Data, *Outputs[Reverse], {4.f, 3.f, 2.f});
}

TEST(FMaterialProgramCompilerTests, SharedWpoAndPixelResultsStopAtGpuOnlyUses)
{
	using namespace Durin;
	using Type = EMaterialProgramValueType;
	MIR::FCompilerInput Input;
	ASSERT_TRUE(BuildDefaultMaterialCompilerEnvironment(Input.Environment));
	Testing::FDetachedGraph Graph;
	const auto Scalar = [&](const std::string& Name) {
		Input.Parameters.push_back({Name, EMaterialParameterType::Scalar});
		return Graph.Add(MIR::FParameter{Type::Float, MIR::EParameter::Parameter, Name});
	};
	const auto Edit = Scalar("Edit"), Pixel = Scalar("Pixel");
	const auto Shared = Graph.Add(MIR::FComposite{Type::Float3, MIR::EComposite::Splat3, {Edit}});
	const auto Extra = Graph.Add(MIR::FComposite{Type::Float3, MIR::EComposite::Splat3, {Pixel}});
	const auto Sum = Graph.Add(MIR::FOperator{Type::Float3, MIR::EOperator::Add, {Shared, Extra}});
	const auto Sine = Graph.Add(MIR::FOperator{Type::Float3, MIR::EOperator::Sine, {Sum}});
	TStrongObjectPtr<DMaterialParameterCollection> Asset(NewObject<DMaterialParameterCollection>());
	const auto Collection = Asset->GetCollectionId(), Member = FGuid::NewGuid();
	ASSERT_TRUE(Asset->SetDeclarations(std::array{FMaterialParameterCollectionDeclaration{
		.Id = Member, .Name = FName("Direction"), .Type = EMaterialParameterType::Vector}}));
	auto Layout = Asset->BuildLayout();
	ASSERT_TRUE(Layout);
	Input.Collections.push_back(std::move(*Layout));
	const auto World = Graph.Add(MIR::FCollectionParameter{Type::Float3, Collection, Member});
	const auto Mixed = Graph.Add(MIR::FOperator{Type::Float3, MIR::EOperator::Multiply, {Shared, World}});
	const auto Root = [&](EMaterialProperty Property, uint32 Value) {
		auto& Output = Graph.Roots.Attribute(Property);
		Output.bExpression = true;
		Output.ExpressionIndex = Value;
	};
	Root(EMaterialProperty::MP_WorldPositionOffset, Shared);
	Root(EMaterialProperty::MP_BaseColor, Sine);
	Root(EMaterialProperty::MP_EmissiveColor, Mixed);
	Input.IR = Graph.Freeze();
	const auto Translation = Testing::TranslateMaterial(Input);
	ASSERT_TRUE(Translation);
	const auto& Eval = Translation.Evaluation;
	const auto& Uniforms = *Translation.UniformProgram;
	ASSERT_EQ(Uniforms.Layout.OutputSlotCount(), 2u);
	ASSERT_TRUE(Eval.Outputs[Shared]);
	ASSERT_TRUE(Eval.Outputs[Sum]);
	EXPECT_FALSE(Eval.Outputs[Sine]);
	EXPECT_FALSE(Eval.Outputs[Mixed]);
	EXPECT_TRUE(std::ranges::contains(Eval.VertexNodes, Shared));
	EXPECT_FALSE(std::ranges::contains(Eval.VertexNodes, Sum));
	EXPECT_TRUE(std::ranges::contains(Eval.WholePixel.Nodes, Shared));
	EXPECT_TRUE(std::ranges::contains(Eval.WholePixel.Nodes, Sum));
	EXPECT_TRUE(std::ranges::contains(Eval.WholePixel.Nodes, Sine));
	EXPECT_TRUE(std::ranges::contains(Eval.WholePixel.Nodes, World));
	EXPECT_FALSE(std::ranges::contains(Eval.WholePixel.Nodes, Extra));
	for (const auto& Entry : Translation.Entries)
		EXPECT_EQ(std::ranges::contains(Entry.Requirements.CollectionIDs, Collection),
			std::ranges::contains(Entry.Requirements.AttributeIDs, FMaterialAttributeDefinitionMap::GetID(EMaterialProperty::MP_EmissiveColor)));
	std::vector<FMaterialProgramDiagnostic> Diagnostics;
	const auto Map = Testing::CompileMaterial(Input, &Diagnostics);
	ASSERT_TRUE(Map) << FormatMaterialProgramDiagnostics(Diagnostics);
	FMaterialRenderRepresentation Data;
	ASSERT_TRUE(Testing::EvaluateTestUniforms(Map->GetUniformProgram(), Data,
		{{std::string("Edit"), .25f}, {std::string("Pixel"), .5f}}));
	ExpectUniformOutput(Data, *Eval.Outputs[Shared], {.25f, .25f, .25f});
	ExpectUniformOutput(Data, *Eval.Outputs[Sum], {.75f, .75f, .75f});
}

TEST(FMaterialProgramCompilerTests, ExplicitUVAndSurfaceCompositionUseOnlyAuthoredInputs)
{
	using namespace Durin;
	MIR::FCompilerInput Input;

	const auto CompilerEnvironmentResult = BuildDefaultMaterialCompilerEnvironment(Input.Environment);
	ASSERT_TRUE(CompilerEnvironmentResult) << CompilerEnvironmentResult.error();
	const std::string Channel = "channel", Angle = "angle";
	Input.Parameters = {{Channel, EMaterialParameterType::Scalar}, {Angle, EMaterialParameterType::Scalar}};
	Testing::FDetachedGraph Graph;
	const auto ChannelValue = Graph.Add(MIR::FParameter{EMaterialProgramValueType::Float, MIR::EParameter::Parameter, Channel});
	const auto AngleValue = Graph.Add(MIR::FParameter{EMaterialProgramValueType::Float, MIR::EParameter::Parameter, Angle});
	const auto UV = Graph.Add(MIR::FExternal{EMaterialProgramValueType::Float2, MIR::EExternal::UVChannel, {ChannelValue}});
	const auto Sin = Graph.Add(MIR::FOperator{EMaterialProgramValueType::Float, MIR::EOperator::Sine, {AngleValue}});
	const auto Cos = Graph.Add(MIR::FOperator{EMaterialProgramValueType::Float, MIR::EOperator::Cosine, {AngleValue}});
	const auto Factor = Graph.Add(MIR::FComposite{EMaterialProgramValueType::Float2, MIR::EComposite::MakeFloat2, {Sin, Cos}});
	const auto Product = Graph.Add(MIR::FOperator{EMaterialProgramValueType::Float2, MIR::EOperator::Multiply, {UV, Factor}});
	const auto X = Graph.Add(MIR::FSwizzle{EMaterialProgramValueType::Float, 1, {0}, {Product}});

	const auto Color = Graph.Add(MIR::FComposite{EMaterialProgramValueType::Float3, MIR::EComposite::MakeFloat3, {X, Sin, Cos}});
	for (auto Property : {EMaterialProperty::MP_BaseColor, EMaterialProperty::MP_EmissiveColor})
	{
		auto& Root = Graph.Roots.Attribute(Property);
		Root.bExpression = true;
		Root.ExpressionIndex = Color;
	}
	Input.IR = Graph.Freeze();
	const auto Prepared = Durin::Testing::TranslateMaterial(Input);
	ASSERT_TRUE(Prepared);
	EXPECT_EQ(Prepared.UniformProgram->InputCount(), 2u);
	EXPECT_EQ(Prepared.UniformProgram->Layout.Resources.size(), 0u);
	const auto Source = Durin::Testing::InspectMaterialSource(Prepared);
	ASSERT_TRUE(Source);
	EXPECT_NE(Source.Source.find("SelectAuthoredUV(input,"), std::string::npos);
	EXPECT_EQ(Source.Source.find("MakeAuthoredSurface"), std::string::npos);
	Testing::FDetachedGraph ForwardReference;
	ForwardReference.Append(MIR::FExternal{EMaterialProgramValueType::Float2, MIR::EExternal::UVChannel, {1}});
	ForwardReference.Append(MIR::FConstant{EMaterialProgramValueType::Float, {}});
	Input.IR = ForwardReference.Freeze();
	EXPECT_FALSE(Durin::Testing::TranslateMaterial(Input));
}

TEST(FMaterialProgramSchemaTests, InvalidTypedInstructionDoesNotMutateInput)
{
	using namespace Durin;
	auto Input = MakeSyntheticMaterialCompilerInput();
	Testing::FDetachedGraph Graph;
	Graph.Append(MIR::FOperator{EMaterialProgramValueType::Float, static_cast<MIR::EOperator>(255), {}});
	Input.IR = Graph.Freeze();
	EXPECT_FALSE(Durin::Testing::TranslateMaterial(Input));
	EXPECT_EQ(Input.IR.GetValues().front().Get<MIR::FOperator>().Op, static_cast<MIR::EOperator>(255));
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
	auto& Input = *InputCapture.Snapshot;
	const auto Prepared = Durin::Testing::TranslateMaterial(Input);
	ASSERT_TRUE(Prepared);
	const auto Source = Durin::Testing::InspectMaterialSource(Prepared);
	ASSERT_TRUE(Source);
	EXPECT_NE(Source.Source.find("input.worldPosition"), std::string::npos);
	EXPECT_NE(Source.Source.find("MaterialView.Parameters.x"), std::string::npos);
	EXPECT_TRUE(Prepared.UniformProgram->Preshader.Loads.empty());
	EXPECT_EQ(Prepared.UniformProgram->Layout.OutputSlotCount(), 0u);
	EXPECT_EQ(Source.Source.find("materialTime :"), std::string::npos);
	const auto Compiled = Testing::CompileMaterial(Input);
	ASSERT_TRUE(Compiled);
	EXPECT_TRUE(Compiled->IsComplete(Compiled->RequiredEntries));
	for (const auto& Stage : Compiled->CompiledShaders | std::views::take(4))
	{
		const auto Uniform = std::ranges::find_if(Stage->Descriptors, [](const auto& D) {
			return D.StaticUniform.Slot == ERHIUniformBufferStaticSlot::View;
		});
		ASSERT_NE(Uniform, Stage->Descriptors.end()) << Stage->SourceEntryPoint;
		EXPECT_EQ(Uniform->Type, ERHIBindingType::UniformBuffer);
	}

	EXPECT_FALSE(GetMaterialProgramNodeSignature(MIR::FExternal{EMaterialProgramValueType::Float4, MIR::EExternal::WorldPosition, {}}));
	EXPECT_FALSE(GetMaterialProgramNodeSignature(MIR::FExternal{EMaterialProgramValueType::Float3, MIR::EExternal::Time, {}}));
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
	MIR::FCompilerInput Individual{{.IR = std::move(Direct.IR)}}, Packed{{.IR = std::move(Surface.IR)}};
	ASSERT_TRUE(BuildDefaultMaterialCompilerEnvironment(Individual.Environment));
	Packed.Environment = Individual.Environment;
	for (const auto Shading : {EMaterialShadingModel::DefaultLit, EMaterialShadingModel::Unlit, EMaterialShadingModel::ClearCoat})
		for (const auto Blend : {EMaterialBlendMode::Opaque, EMaterialBlendMode::Masked, EMaterialBlendMode::Translucent})
		{
			Individual.StaticProperties.ShadingModel = Packed.StaticProperties.ShadingModel = Shading;
			Individual.StaticProperties.BlendMode = Packed.StaticProperties.BlendMode = Blend;
			const auto A = Durin::Testing::TranslateMaterial(Individual), B = Durin::Testing::TranslateMaterial(Packed);
			if (Shading == EMaterialShadingModel::ClearCoat && Blend == EMaterialBlendMode::Translucent)
			{
				EXPECT_FALSE(A); EXPECT_FALSE(B);
				continue;
			}
			ASSERT_TRUE(A); ASSERT_TRUE(B);
			for (const auto& Definition : FMaterialAttributeDefinitionMap::GetDefinitions())
				if (!IsMaterialSurfaceOutputActive(Definition.Property, Individual.StaticProperties))
					for (const auto* Prepared : {&A, &B})
						EXPECT_FALSE(std::ranges::contains(Prepared->Evaluation.WholePixel.AttributeRoots,
							Definition.AttributeID, &MIR::FModule::FAttributeRoot::AttributeID));
			EXPECT_EQ(A.UniformProgram->NumericParameters, B.UniformProgram->NumericParameters);
			EXPECT_EQ(A.UniformProgram->TextureParameters, B.UniformProgram->TextureParameters);
			EXPECT_EQ(A.UniformProgram->Preshader, B.UniformProgram->Preshader);
			const auto SourceA = Durin::Testing::InspectMaterialSource(A);
			const auto SourceB = Durin::Testing::InspectMaterialSource(B);
			ASSERT_TRUE(SourceA); ASSERT_TRUE(SourceB);
			EXPECT_EQ(SourceA.Source, SourceB.Source);
		}
}

TEST(FMaterialProgramOwnershipTests, ShaderDiagnosticsAreCollectedDirectlyByMaterialAssembly)
{
	using namespace Durin;
	auto Translation = Testing::TranslateMaterial(MakeSyntheticMaterialCompilerInput());
	ASSERT_TRUE(Translation);
	FShaderCompilerResult Output; Output.Errors.emplace_back("first compiler error");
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
		const std::array<uint32, 4> Slots{0, 1, 2, 3};
		const MIR::FTextureRead Read{Type::Float4, ReadMode, MIR::ETexture::TextureSample2D,
			std::span<const uint32>(Slots).first(Inputs.size())};
		const auto Resolve = [&] { return ResolveMaterialProgramNodeSemantics(Read, Inputs); };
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
	EXPECT_FALSE(GetMaterialProgramNodeSignature(MIR::FTextureRead{Type::Float4, static_cast<Mode>(255), MIR::ETexture::TextureSample2D, {}}));
}

TEST(FMaterialTextureReadTests, ModesProduceDistinctSourceAndReflectActiveBindings)
{
	using namespace Durin;

	using Type = EMaterialProgramValueType;
	using Mode = EMaterialTextureReadMode;
	std::set<std::string> Sources;
	for (const auto Dimension : {EMaterialTextureDimension::Texture2D, EMaterialTextureDimension::TextureCube})
	for (const auto ReadMode : {Mode::Implicit, Mode::Level, Mode::Bias, Mode::Grad})
	{
		SCOPED_TRACE(static_cast<uint32>(ReadMode));
		MIR::FCompilerInput Input;
		ASSERT_TRUE(BuildDefaultMaterialCompilerEnvironment(Input.Environment, VulkanShaderTarget));
		const std::string TextureId = "texture";
		Input.Parameters = {{TextureId, EMaterialParameterType::Texture, Dimension}};
		const bool Cube = Dimension == EMaterialTextureDimension::TextureCube;
		const auto Build = [&](Mode Sampling, bool Vertex, bool ChangeGradient) {
			Testing::FDetachedGraph Graph;
			const auto Texture = Graph.Add(MIR::FParameter{Cube ? Type::TextureCube : Type::Texture2D, MIR::EParameter::TextureParameter, TextureId});
			const auto UV = Graph.Add(MIR::FConstant{Cube ? Type::Float3 : Type::Float2, FMaterialProgramLiteral{1.f,.25f,.75f}});
			std::vector<uint32> Operands{Texture, UV};
			if (ReadMode == Mode::Level || ReadMode == Mode::Bias)
				Operands.push_back(Graph.Add(MIR::FConstant{Type::Float, FMaterialProgramLiteral{1}}));
			if (ReadMode == Mode::Grad)
			{
				Operands.push_back(UV);
				Operands.push_back(ChangeGradient ? Graph.Add(MIR::FConstant{Cube ? Type::Float3 : Type::Float2, {0, 1}}) : UV);
			}
			const auto Sample = Graph.Append(MIR::FTextureRead{Type::Float4, Sampling,
				Cube ? MIR::ETexture::TextureSampleCube : MIR::ETexture::TextureSample2D, std::span<const uint32>(Operands),
				ReadMode == Mode::Level ? EMaterialEvaluationStage::Both : EMaterialEvaluationStage::Pixel});
			EXPECT_TRUE(std::ranges::equal(Graph.Module.GetValues()[Sample].GetUses(), Operands));
			const auto RGB = Graph.Add(MIR::FSwizzle{Type::Float3, 3, {0, 1, 2}, {Sample}});
			auto& Emissive = Graph.Roots.Attribute(EMaterialProperty::MP_EmissiveColor);
			Emissive.bExpression = true;
			Emissive.ExpressionIndex = RGB;
			auto& Offset = Graph.Roots.Attribute(EMaterialProperty::MP_WorldPositionOffset);
			Offset.bExpression = Vertex;
			Offset.ExpressionIndex = RGB;
			return Graph.Freeze();
		};
		Input.IR = Build(ReadMode, false, false);
		const auto Prepared = Durin::Testing::TranslateMaterial(Input);
		ASSERT_TRUE(Prepared);
		EXPECT_TRUE(Sources.insert(Testing::InspectMaterialSource(Prepared).Source).second);

		if (ReadMode == Mode::Grad)
		{
			auto Changed = Input;
			Changed.IR = Build(ReadMode, false, true);
			const auto Other = Testing::TranslateMaterial(Changed);
			ASSERT_TRUE(Other);
			EXPECT_NE(Testing::InspectMaterialSource(Other).Source, Testing::InspectMaterialSource(Prepared).Source);
		}

		const auto Compiled = Testing::CompileMaterial(Input);
		ASSERT_TRUE(Compiled);
		for (const auto& Entry : Compiled->GetCompilationOutput().Entries)
		{
			const auto& Shader = Compiled->CompiledShaders[Entry.ResourceIndex];
			const bool PixelSurface = Shader->SourceEntryPoint == "FragmentMain" || Shader->SourceEntryPoint == "GeometryFragmentMain";
			EXPECT_EQ(std::ranges::any_of(Entry.Content.Members,
				[](const auto& M) { return M.MemberIndex == 1; }), PixelSurface);
		}
		Input.IR = Build(ReadMode, true, false);
		const auto Vertex = Durin::Testing::TranslateMaterial(Input);
		EXPECT_EQ(bool(Vertex), ReadMode == Mode::Level);
		if (ReadMode == Mode::Level)
		{
			const auto VertexCompiled = Testing::CompileMaterial(Input);
			ASSERT_TRUE(VertexCompiled);
			for (const auto& Entry : VertexCompiled->GetCompilationOutput().Entries)
				if (Entry.Shader.Frequency == EShaderFrequency::Vertex)
					EXPECT_TRUE(std::ranges::any_of(Entry.Content.Members,
				[](const auto& M) { return M.MemberIndex == 1; }));
		}
		Input.IR = Build(static_cast<Mode>(255), false, false);
		EXPECT_FALSE(Durin::Testing::TranslateMaterial(Input));
	}
}

TEST(FMaterialSceneTextureTests, BlendableSchedulingReusesMapsAndAlphaChangesTheEntryContract)
{
	using namespace Durin;
	MIR::FCompilerInput Input;
	MIR::FModuleRoots Roots;
	Roots.Domain = EMaterialDomain::PostProcess;
	Input.IR = MIR::FModuleBuilder{}.Freeze(Roots);
	Input.StaticProperties.ShadingModel = EMaterialShadingModel::Unlit;
	ASSERT_TRUE(BuildDefaultMaterialCompilerEnvironment(Input.Environment, VulkanShaderTarget));
	Input.Environment.BaseMaterialId = FGuid::NewGuid();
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
	EXPECT_FALSE(FMaterialShaderMap::CanBlendPostProcessPrograms(Initial.get(), Alpha.get()));
	auto Equivalent = Input;
	Equivalent.Environment.StaticBools.push_back({FGuid::NewGuid(), true});
	const auto Other = Testing::CompileMaterial(Equivalent);
	ASSERT_TRUE(Other);
	EXPECT_NE(Other->ShaderMapId, Alpha->ShaderMapId);
	EXPECT_TRUE(FMaterialShaderMap::CanBlendPostProcessPrograms(Alpha.get(), Alpha.get()));
	EXPECT_FALSE(FMaterialShaderMap::CanBlendPostProcessPrograms(Alpha.get(), Other.get()));
	EXPECT_EQ(Testing::CompileMaterial(Input), Alpha);
	const auto& Output = Alpha->GetCompilationOutput();
	ASSERT_EQ(Output.Entries.size(), 1u);
	EXPECT_TRUE(std::ranges::contains(Output.Entries.front().Requirements.SceneTextures,
		FMaterialSceneTextureRequirement{EMaterialSceneTextureId::PostProcessInput0, EMaterialSceneTextureFilter::Point}));

}

TEST(FMaterialSceneTextureTests, PostProcessReadsCompileWithExactSceneBindings)
{
	using namespace Durin;
	using Type = EMaterialProgramValueType;
	for (const bool Depth : {false, true})
	{
		SCOPED_TRACE(Depth);
		MIR::FCompilerInput Input;
		Input.StaticProperties.ShadingModel = EMaterialShadingModel::Unlit;
		const auto EnvironmentResult = BuildDefaultMaterialCompilerEnvironment(Input.Environment, VulkanShaderTarget);
		ASSERT_TRUE(EnvironmentResult) << EnvironmentResult.error();
		const auto Scene = Depth ? EMaterialSceneTextureId::SceneDepth : EMaterialSceneTextureId::PostProcessInput0;
		const auto Filtering = Depth ? EMaterialSceneTextureFilter::Point : EMaterialSceneTextureFilter::Linear;
		const auto Build = [&](EMaterialDomain Domain, EMaterialProperty Property,
			EMaterialSceneTextureId Id, EMaterialSceneTextureFilter Filter) {
			Testing::FDetachedGraph Graph;
			Graph.Roots.Domain = Domain;
			const auto UV = Graph.Add(MIR::FExternal{Type::Float2, MIR::EExternal::ScreenPosition, {}});
			const auto Read = Graph.Append(MIR::FSceneTextureRead{Depth ? Type::Float3 : Type::Float4, Id, Filter,
				Depth ? MIR::ESceneTexture::SceneDepth : MIR::ESceneTexture::SceneTexture, {UV}, EMaterialEvaluationStage::Pixel});
			auto& Root = Graph.Roots.Attribute(Property);
			Root.bExpression = true;
			Root.ExpressionIndex = Depth ? Read : Graph.Add(MIR::FSwizzle{Type::Float3, 3, {0, 1, 2}, {Read}});
			return Graph.Freeze();
		};
		Input.IR = Build(EMaterialDomain::PostProcess, EMaterialProperty::MP_EmissiveColor, Scene, Filtering);
		const auto Compiled = Testing::CompileMaterial(Input);
		ASSERT_TRUE(Compiled);
		const auto& Map = *Compiled;
		ASSERT_EQ(Map.GetCompilationOutput().Entries.size(), 1u);
		const auto& Entry = Map.GetCompilationOutput().Entries.front();
		EXPECT_TRUE(Entry.VertexFactoryType.empty());
		EXPECT_EQ(Entry.Shader.ShaderType, "FPostProcessMaterialShader");
		const auto& SceneInputs = Entry.Requirements.SceneTextures;
		EXPECT_EQ(SceneInputs.size(), Depth ? 2u : 1u);
		EXPECT_TRUE(std::ranges::contains(SceneInputs, FMaterialSceneTextureRequirement{
			EMaterialSceneTextureId::PostProcessInput0, EMaterialSceneTextureFilter::Linear}));
		EXPECT_EQ(std::ranges::contains(SceneInputs, FMaterialSceneTextureRequirement{
			EMaterialSceneTextureId::SceneDepth, EMaterialSceneTextureFilter::Point}), Depth);
		ASSERT_EQ(Map.CompiledShaders.size(), 1u);
		EXPECT_EQ(Map.CompiledShaders.front()->SourceEntryPoint, "PostProcessMaterialMain");
		const auto& Bindings = Map.CompiledShaders.front()->Descriptors;
		EXPECT_EQ(std::ranges::count(Bindings, ERHIBindingType::Texture, &FShaderDescriptor::Type), Depth ? 2 : 1);
		Input.IR = Build(EMaterialDomain::Surface, EMaterialProperty::MP_EmissiveColor, Scene, Filtering);
		EXPECT_FALSE(Durin::Testing::TranslateMaterial(Input));
		Input.IR = Build(EMaterialDomain::Surface, EMaterialProperty::MP_BaseColor, Scene, Filtering);
		EXPECT_TRUE(Durin::Testing::TranslateMaterial(Input)); // Unlit ignores BaseColor.
		const auto RejectRead = [&](EMaterialSceneTextureId Id, EMaterialSceneTextureFilter Filter) {
			Input.IR = Build(EMaterialDomain::PostProcess, EMaterialProperty::MP_EmissiveColor, Id, Filter);
			EXPECT_FALSE(Durin::Testing::TranslateMaterial(Input));
		};
		RejectRead(EMaterialSceneTextureId::SceneDepth, EMaterialSceneTextureFilter::Linear);
		RejectRead(EMaterialSceneTextureId::DeviceDepth, EMaterialSceneTextureFilter::Linear);
		RejectRead(static_cast<EMaterialSceneTextureId>(255), EMaterialSceneTextureFilter::Point);
	}
}

TEST(FMaterialSpecularTests, DefaultsAndReachabilityDetermineSpecularCodeAndBindings)
{
    using namespace Durin;
    MIR::FCompilerInput Input;
    ASSERT_TRUE(BuildDefaultMaterialCompilerEnvironment(Input.Environment, VulkanShaderTarget));
    const auto Baseline = Testing::CompileMaterial(Input); ASSERT_TRUE(Baseline);
    EXPECT_EQ(Testing::InspectMaterialSource(Testing::TranslateMaterial(Input)).Source.find("#define DURIN_MATERIAL_AUTHORED_SPECULAR 1"),std::string::npos);
    const auto FindGBuffer = [](const auto& Program) -> const FMaterialShaderEntryRequest& {
        return *std::ranges::find(Program->GetCompilationOutput().Entries, "FGBufferFragmentShader", [](const auto& E) { return E.Shader.ShaderType; });
    };
	MIR::FModuleRoots Roots;
	Roots.Attribute(EMaterialProperty::MP_Specular).Literal = {0.f};
	Input.IR = MIR::FModuleBuilder{}.Freeze(Roots);
    const auto NonDefault = Testing::CompileMaterial(Input); ASSERT_TRUE(NonDefault);
    EXPECT_NE(Testing::InspectMaterialSource(Testing::TranslateMaterial(Input)).Source.find("#define DURIN_MATERIAL_AUTHORED_SPECULAR 1"),std::string::npos);
    EXPECT_EQ(FindGBuffer(Baseline).Shader.OutputLayout, FindGBuffer(NonDefault).Shader.OutputLayout);
    EXPECT_NE(Baseline->ShaderMapId,NonDefault->ShaderMapId);
    const std::string Id = "specular";
    Input.Parameters = {{Id, EMaterialParameterType::Scalar}};
	const auto Build = [](auto Value) {
		Testing::FDetachedGraph Graph;
		auto& Specular = Graph.Roots.Attribute(EMaterialProperty::MP_Specular);
		Specular.bExpression = true;
		Specular.ExpressionIndex = Graph.Add(std::move(Value));
		return Graph.Freeze();
	};
	Input.IR = Build(MIR::FParameter{EMaterialProgramValueType::Float, MIR::EParameter::Parameter, Id});
    const auto Dynamic = Testing::CompileMaterial(Input); ASSERT_TRUE(Dynamic);
    EXPECT_NE(Testing::InspectMaterialSource(Testing::TranslateMaterial(Input)).Source.find("#define DURIN_MATERIAL_AUTHORED_SPECULAR 1"),std::string::npos);
    EXPECT_EQ(Dynamic->GetUniformExpressionSet().InputCount(), Baseline->GetUniformExpressionSet().InputCount()+1);
    for (const auto& Entry : Dynamic->GetCompilationOutput().Entries)
        EXPECT_EQ(std::ranges::contains(Entry.Requirements.AttributeIDs, FMaterialAttributeDefinitionMap::GetID(EMaterialProperty::MP_Specular)), Entry.Shader.ShaderType == "FSurfaceFragmentShader" || Entry.Shader.ShaderType == "FGBufferFragmentShader");
    Input.StaticProperties.ShadingModel = EMaterialShadingModel::Unlit;
    const auto Inactive = Testing::CompileMaterial(Input); ASSERT_TRUE(Inactive);
    EXPECT_EQ(Inactive->GetUniformExpressionSet().InputCount(), 0u);
    Input.StaticProperties.ShadingModel = EMaterialShadingModel::DefaultLit;
	Input.IR = Build(MIR::FConstant{EMaterialProgramValueType::Float, {.5f}});
    const auto ExplicitDefault = Testing::CompileMaterial(Input); ASSERT_TRUE(ExplicitDefault);
    EXPECT_EQ(Testing::InspectMaterialSource(Testing::TranslateMaterial(Input)).Source.find("#define DURIN_MATERIAL_AUTHORED_SPECULAR 1"),std::string::npos);
}

TEST(FMaterialClearCoatTests, ModelAttributesReachForwardAndGBufferEntries)
{
	using namespace Durin;
	MIR::FCompilerInput Input;
	ASSERT_TRUE(BuildDefaultMaterialCompilerEnvironment(Input.Environment, VulkanShaderTarget));
	const auto Default = Testing::CompileMaterial(Input);
	ASSERT_TRUE(Default);
	Input.StaticProperties.ShadingModel = EMaterialShadingModel::ClearCoat;
	const std::string WeightId = "weight", RoughId = "roughness";
	Input.Parameters = {{WeightId, EMaterialParameterType::Scalar}, {RoughId, EMaterialParameterType::Scalar}};
	Testing::FDetachedGraph Graph;
	for (const auto [Property, Id] : {std::pair{EMaterialProperty::MP_ClearCoat, WeightId}, std::pair{EMaterialProperty::MP_ClearCoatRoughness, RoughId}})
	{
		auto& Root = Graph.Roots.Attribute(Property);
		Root.bExpression = true;
		Root.ExpressionIndex = Graph.Add(MIR::FParameter{EMaterialProgramValueType::Float, MIR::EParameter::Parameter, Id});
	}
	Input.IR = Graph.Freeze();
	const auto Coat = Testing::CompileMaterial(Input);
	ASSERT_TRUE(Coat);
	EXPECT_NE(Coat->ShaderMapId, Default->ShaderMapId);
	const auto GBuffer = [](const auto& P) -> const FMaterialShaderEntryRequest& { return *std::ranges::find(P->GetCompilationOutput().Entries, "FGBufferFragmentShader", [](const auto& E) { return E.Shader.ShaderType; }); };
	EXPECT_NE(GBuffer(Coat).Shader.OutputLayout, GBuffer(Default).Shader.OutputLayout);
	for (const auto& Entry : Coat->GetCompilationOutput().Entries)
	{
		const bool Pixel = Entry.Shader.ShaderType == "FSurfaceFragmentShader" || Entry.Shader.ShaderType == "FGBufferFragmentShader";
		EXPECT_EQ(std::ranges::contains(Entry.Requirements.AttributeIDs, FMaterialAttributeDefinitionMap::GetID(EMaterialProperty::MP_ClearCoat)), Pixel);
		EXPECT_EQ(std::ranges::contains(Entry.Requirements.AttributeIDs, FMaterialAttributeDefinitionMap::GetID(EMaterialProperty::MP_ClearCoatRoughness)), Pixel);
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
	EXPECT_EQ(Inactive->GetUniformExpressionSet().InputCount(), 0u);
}

TEST(FMaterialSingleLayerWaterTests, SharedVerticesSupplyPrimitiveIdForCustomOutputOnly)
{
	using namespace Durin;
	using Type = EMaterialProgramValueType;
	MIR::FCompilerInput Input;
	Input.StaticProperties.ShadingModel = EMaterialShadingModel::SingleLayerWater;
	ASSERT_TRUE(BuildDefaultMaterialCompilerEnvironment(Input.Environment, VulkanShaderTarget));
	for (const bool Connected : {true, false})
	{
		Testing::FDetachedGraph Graph;
		const auto Object = Graph.Add(MIR::FExternal{Type::Float3, MIR::EExternal::ObjectPosition, {}});
		const auto Camera = Graph.Add(MIR::FExternal{Type::Float3, MIR::EExternal::CameraPosition, {}});
		auto& Phase = Graph.Roots.CustomOutput(SingleLayerWater::PhaseG);
		Phase.ExpressionIndex = Graph.Add(MIR::FOperator{Durin::EMaterialProgramValueType::Float, MIR::EOperator::Distance, {Object, Camera}});
		Phase.bExpression = Connected;
		Input.IR = Graph.Freeze();
		auto Translation = Durin::Testing::TranslateMaterial(Input);
		ASSERT_TRUE(Translation) << FormatMaterialProgramDiagnostics(Translation.Diagnostics);
		const auto Jobs = PrepareMaterialShaderJobs(Translation);
		ASSERT_TRUE(Jobs);
		bool SawVertex = false, SawColor = false, SawDepth = false;
		for (size_t Index = 0; Index < Translation.Entries.size(); ++Index)
		{
			const auto& Entry = Translation.Entries[Index];
			SCOPED_TRACE(Entry.Shader.ShaderType);
			const bool Vertex = Entry.Shader.Frequency == EShaderFrequency::Vertex;
			const bool Color = Entry.Shader.EntryPoint == "SingleLayerWaterFragmentMain";
			SawVertex |= Vertex;
			SawColor |= Color;
			SawDepth |= Entry.Shader.EntryPoint == "SingleLayerWaterDepthFragmentMain";
			const auto& Source = Jobs->at(Entry.ResourceIndex).Source;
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
		auto ChangedWater = *Capture.Snapshot;
		const auto WaterPass = std::ranges::find(ChangedWater.Environment.Dependencies, "/Engine/Material/SingleLayerWaterPass",
			&FMaterialCompilerDependency::VirtualPath);
		ASSERT_NE(WaterPass, ChangedWater.Environment.Dependencies.end());
		WaterPass->ContentHash.HashLow ^= 1;
		const auto Original = Durin::Testing::TranslateMaterial(*Capture.Snapshot);
		const auto Changed = Durin::Testing::TranslateMaterial(ChangedWater);
		ASSERT_TRUE(Original);
		ASSERT_TRUE(Changed);
		EXPECT_NE(Original.Identity, Changed.Identity);
		const auto& IR = Capture.Snapshot->IR;
		EXPECT_EQ(IR.GetCustomOutput(SingleLayerWater::Scattering).Literal, FMaterialProgramLiteral{});
		EXPECT_EQ(IR.GetCustomOutput(SingleLayerWater::PhaseG).Literal, FMaterialProgramLiteral{});
		EXPECT_EQ(IR.GetCustomOutput(SingleLayerWater::ColorScale).Literal, (FMaterialProgramLiteral{1, 1, 1}));
		EXPECT_TRUE(IR.GetCustomOutput(SingleLayerWater::Absorption).bExpression);
		EXPECT_EQ(IR.GetCustomOutputRoots().size(), 4u);
		EXPECT_FALSE(std::ranges::contains(IR.GetAttributeRoots(), SingleLayerWater::Absorption, &MIR::FModule::FAttributeRoot::AttributeID));
		const auto Translation = Durin::Testing::TranslateMaterial(*Capture.Snapshot);
		ASSERT_TRUE(Translation);
		const auto Jobs = Durin::Testing::InspectStageRequests(Translation);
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
		const auto Compiled = Testing::CompileMaterial(*Capture.Snapshot);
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
	EXPECT_TRUE(ShadowCapture.Snapshot->IR.GetCustomOutput(SingleLayerWater::Absorption).bExpression);
	const auto ShadowTranslation = Durin::Testing::TranslateMaterial(*ShadowCapture.Snapshot);
	ASSERT_TRUE(ShadowTranslation);
	EXPECT_FALSE(std::ranges::contains(ShadowTranslation.Selection->GetVariants(), "FSingleLayerWaterFragmentShader", &FMaterialShaderVariant::ShaderType));
	EXPECT_TRUE(ShadowTranslation.Evaluation.WholePixel.CustomOutputRoots.empty());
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
	auto Translation = Durin::Testing::TranslateMaterial(Input);
	ASSERT_TRUE(Translation);
	auto Jobs = PrepareMaterialShaderJobs(Translation);
	ASSERT_TRUE(Jobs);
	ASSERT_FALSE(Jobs->empty());
	constexpr std::string_view Original = "ConstantBuffer<MaterialUniform> Material;\n";
	constexpr std::string_view Relocated = "[[vk::binding(11, 2)]] ConstantBuffer<MaterialUniform> Material;\n";
	FShaderCompilerResult Products{.Status = EShaderBuildStatus::Ok};
	for (auto& Job : *Jobs)
	{
		auto& Request = Job;
		const auto Position = Request.Source.find(Original);
		ASSERT_NE(Position, std::string::npos);
		Request.Source.replace(Position, Original.size(), Relocated);
		Request.VirtualPath = "/Generated/AllocationIndependence/" + FXxHash128::HashBuffer(Request.Source).ToString();
		auto Output = FShaderCompilingManager::Get().CompileGeneratedSync(Request);
		ASSERT_TRUE(Output) << FormatShaderCompilerErrors(Output.Errors);
		ASSERT_EQ(Output.CompiledShaders.size(), 1u);
		Products.CompiledShaders.push_back(std::move(Output.CompiledShaders.front()));
	}
	// Compile a valid stage with the same buffer size but a different constant member.
	const auto Live = std::ranges::find_if(Products.CompiledShaders, [](const auto& Product) {
		return Product.GetParameterMap().FindParameterAllocation("Material") != nullptr;
	});
	ASSERT_NE(Live, Products.CompiledShaders.end());
	const size_t Index = Live - Products.CompiledShaders.begin();
	auto Incompatible = (*Jobs)[Index];
	constexpr std::string_view Header = "float4 Reserved;";
	const auto Offset = Incompatible.Source.find(Header);
	ASSERT_NE(Offset, std::string::npos);
	Incompatible.Source.replace(Offset, Header.size(), "float4 Unexpected;");
	Incompatible.VirtualPath = "/Generated/IncompatibleLayout/" + FXxHash128::HashBuffer(Incompatible.Source).ToString();
	auto Invalid = FShaderCompilingManager::Get().CompileGeneratedSync(Incompatible);
	ASSERT_TRUE(Invalid) << FormatShaderCompilerErrors(Invalid.Errors);
	ASSERT_EQ(Invalid.CompiledShaders.size(), 1u);
	auto Wrong = Products;
	Wrong.CompiledShaders[Index] = std::move(Invalid.CompiledShaders.front());
	FMaterialShaderMap Rejected;
	std::vector<FMaterialProgramDiagnostic> Diagnostics;
	EXPECT_EQ(Rejected.ProcessCompilationResults(Translation, std::move(Wrong), Diagnostics), EMaterialProgramStatus::Error);
	EXPECT_FALSE(Rejected.GetUniformProgram());
	EXPECT_TRUE(FormatMaterialProgramDiagnostics(Diagnostics).contains("Incompatible shader resource layout Material"));
	Diagnostics.clear();

	FMaterialShaderMap Accepted;
	ASSERT_EQ(Accepted.ProcessCompilationResults(std::move(Translation), std::move(Products), Diagnostics),
		EMaterialProgramStatus::Ok) << FormatMaterialProgramDiagnostics(Diagnostics);
	ASSERT_TRUE(Accepted.IsComplete(Accepted.RequiredEntries));
	bool FoundMaterial = false;
	for (const auto& Entry : Accepted.GetCompilationOutput().Entries)
	{
		for (const auto& Binding : Entry.Content.Members)
		{
			if (Binding.MemberIndex != 0) continue;
			FoundMaterial = true;
			EXPECT_EQ(Binding.SetIndex, 2u);
			EXPECT_EQ(Binding.BindingIndex, 11u);
		}
	}
	EXPECT_TRUE(FoundMaterial);
}

TEST(FMaterialBindingContractTests, MeshBindingsRequireAnEligibleFactory)
{
    using namespace Durin;
    auto Input = MakeSyntheticMaterialCompilerInput();
    ASSERT_TRUE(BuildDefaultMaterialCompilerEnvironment(Input.Environment, VulkanShaderTarget));
    const auto Compiled = Testing::CompileMaterial(Input);
    ASSERT_TRUE(Compiled);
    const auto& Map = *Compiled;
    const auto Entry = std::ranges::find_if(Map.GetCompilationOutput().Entries, [](const auto& E) {
        return E.Shader.Frequency == EShaderFrequency::Fragment && !E.Content.Members.empty();
    });
    ASSERT_NE(Entry, Map.GetCompilationOutput().Entries.end());
    const auto& Types = FShaderType::GetTypeList();
    const auto Type = std::ranges::find_if(Types, [&](const auto* T) { return T->GetName() == Entry->Shader.ShaderType; });
    ASSERT_NE(Type, Types.end());
    const FShaderType* RuntimeType = *Type;
    ASSERT_EQ(RuntimeType->GetCategory(), EShaderTypeCategory::MeshMaterial);
    const auto& Entries = Map.GetCompilationOutput().Entries;
    const auto Vertex = std::ranges::find_if(Entries, [](const auto& E) {
        return E.Shader.Frequency == EShaderFrequency::Vertex && !E.VertexFactoryType.empty();
    });
    ASSERT_NE(Vertex, Entries.end());
    const auto Descriptor = ResolveMaterialShaderEntry(Vertex->GetVariant());
    ASSERT_TRUE(Descriptor);
    ASSERT_NE(Descriptor->VertexFactory, nullptr);
    FMaterialShaderTypes Admission;
    Admission.AddShaderType(RuntimeType, Entry->Shader.PermutationId);

    FMaterialShaders RuntimeMap;
    EXPECT_FALSE(Compiled->TryGetShaders(Admission, nullptr, RuntimeMap));
    ASSERT_TRUE(Compiled->TryGetShaders(Admission, Descriptor->VertexFactory, RuntimeMap));

}
