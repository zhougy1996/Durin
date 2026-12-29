#include "MaterialDrawBindings.h"
#include "Materials/MaterialFunctionTypes.h"
#include "Modules/ModuleManager.h"
#include "../../../MaterialTestGraph.h"
#include "Materials/MaterialExpressionCustomData.h"
#include "Materials/MaterialExpressionTransform.h"
#include "Materials/MaterialExpressionVertexInterpolator.h"
#include "Materials/MaterialExpressionTextureSample.h"
#include "MaterialExpressionRecipeTestSupport.h"
#include "AssetForge/Builtins/PBRSurfaceMaterial.h"
#include "Shader/MaterialShader.h"
#include "ShaderCore.h"
#include "MaterialShaderRegistrationTestFixture.h"
#include "Materials/MaterialAttributeDefinitionMap.h"
#include "Materials/MaterialExpression.h"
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
#include "Materials/MaterialExpressionEditing.h"
#include "Materials/MaterialShaderMap.h"
#include "AssetForge/Builtins/PBRMaterialParameters.h"
#include "MaterialProgramTestFixture.h"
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

	auto MakePBRGraph() -> Durin::Testing::FMaterialTestGraph
	{
		auto Recipe = Durin::AssetForge::Builtins::MakePBRSurfaceMaterialMRExpressions();
		Durin::Testing::FMaterialTestGraph Graph;
		Graph.Outputs = std::move(Recipe.Outputs);
		Graph.Nodes = std::move(Recipe.Expressions);
		return Graph;
	}
}

TEST(FMaterialAttributeContractTests, AttributeLookupAndActivePropertiesRespectShadingModel)
{
	using namespace Durin;
	const auto Definitions = FMaterialAttributeDefinitionMap::GetDefinitions();
	std::unordered_set<FGuid> IDs;
	for (const auto& Definition : Definitions)
	{
		EXPECT_TRUE(IDs.insert(Definition.AttributeID).second);
		EXPECT_EQ(FMaterialAttributeDefinitionMap::Find(Definition.Property), &Definition);
		EXPECT_EQ(FMaterialAttributeDefinitionMap::Find(Definition.AttributeID), &Definition);
	}
	const auto* Normal = FMaterialAttributeDefinitionMap::Find(EMaterialProperty::MP_Normal);
	EXPECT_EQ(Normal->DefaultValue, (FMaterialProgramLiteral{0,0,1}));
	EXPECT_EQ(FMaterialAttributeDefinitionMap::Find(EMaterialProperty::MP_WorldPositionOffset)->Semantics.Stages, EMaterialEvaluationStage::Vertex);
	const auto Unlit = FMaterialAttributeDefinitionMap::GetActiveProperties(EMaterialDomain::Surface, {.ShadingModel = EMaterialShadingModel::Unlit});
	EXPECT_FALSE(std::ranges::contains(Unlit, EMaterialProperty::MP_BaseColor));
	EXPECT_TRUE(std::ranges::contains(Unlit, EMaterialProperty::MP_EmissiveColor));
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

TEST(FMaterialShaderStageTests, MeshPassSelectsVariantsAndBindsEachFactory)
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

	auto Graph = MakePBRGraph();
	Graph.Config.Properties.GeometryUsage = 16;
	Graph.Config.Properties.PassUsage = 3;
	TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
	ASSERT_TRUE(Graph.ApplyTo(*Material));
	const auto Map = Testing::CompileForRendering(*Material);
	ASSERT_TRUE(Map) << FormatMaterialProgramDiagnostics(Material->GetMaterialResourceDiagnostics(ERHIFeatureLevel::SM5, EMaterialQualityLevel::High));
	auto Buffer = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create("PassOffset", 64, 16, EBufferUsageFlags::UniformBuffer));
	FMaterialShaderTypes Types;
	FMaterialShaders Shaders;
	for (const auto* Factory : {&A, &B})
	{
		ASSERT_TRUE(Types.SelectMeshPass(*Factory, Forward));
		EXPECT_FALSE(Map->TryGetShaders(Types, nullptr, Shaders));
		ASSERT_TRUE(Map->TryGetShaders(Types, Factory, Shaders));
		const auto* Vertex = Shaders.GetMeshShader(EShaderFrequency::Vertex);
		EXPECT_EQ(Vertex->GetType(), &ForwardVS);
		EXPECT_EQ(Vertex->GetPermutationId(), 37u);
		const auto* Fragment = Shaders.GetMeshShader(EShaderFrequency::Fragment);
		EXPECT_EQ(Fragment->GetVertexFactoryType(), Factory);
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

	// Low quality omits the offset required by this factory.
	constexpr auto Level = ERHIFeatureLevel::SM5;
	constexpr auto Low = EMaterialQualityLevel::Low;
	EXPECT_FALSE(Testing::CompileForRendering(*Material, Low));
	EXPECT_EQ(Material->GetMaterialResourceStatus(Level, Low).State, EMaterialResourceState::Failed);
	EXPECT_FALSE(Material->GetMaterialResourceDiagnostics(Level, Low).empty());
	EXPECT_EQ(Material->GetGameThreadShaderMap(Level, EMaterialQualityLevel::High), Map);
}

TEST(FMaterialShaderStageTests, SameTypePermutationsResolveIndependently)
{
	using namespace Durin;
	auto Graph = MakePBRGraph();
	Graph.Config.Properties.GeometryUsage = 8;
	Graph.Config.Properties.PassUsage = 3;
	const auto Compiled = Graph.Compile(EMaterialQualityLevel::Low);
	ASSERT_TRUE(Compiled);
	const auto* Factory = GetM15TestFactory();
	const auto* ShaderType = &FM15TestVertexShader::StaticType();
	for (const uint32 Permutation : {37u, 38u})
	{
		FMaterialShaderTypes Request;
		Request.AddShaderType(ShaderType, Permutation);

		FMaterialShaders Runtime;
		ASSERT_TRUE(Compiled->TryGetShaders(Request, Factory, Runtime));
		ASSERT_TRUE(Runtime.GetMeshShader(EShaderFrequency::Vertex));
		EXPECT_EQ(Runtime.GetMeshShader(EShaderFrequency::Vertex)->GetPermutationId(), Permutation);
	}
	FMaterialShaderTypes Missing;
	Missing.AddShaderType(ShaderType, 39);
	FMaterialShaders Runtime;
	EXPECT_FALSE(Compiled->TryGetShaders(Missing, Factory, Runtime));
}

TEST(FMaterialShaderStageTests, RegisteredFactoryPolicyCompilesAndRejectsEntryOnlySubstitution)
{
	using namespace Durin;
	auto Graph = MakePBRGraph();
	Graph.Config.Properties.GeometryUsage = 8;
	Graph.Config.Properties.PassUsage = 1;
	const auto Compiled = Graph.Compile(EMaterialQualityLevel::Low);
	ASSERT_TRUE(Compiled);
	const FShaderType* Type = &FM15TestVertexShader::StaticType();
	FMaterialShaderTypes Admission;
	Admission.AddShaderType(Type, 37);

	FMaterialShaders Accepted;
	ASSERT_TRUE(Compiled->TryGetShaders(Admission, GetM15TestFactory(), Accepted));
	ASSERT_TRUE(Accepted);
	const auto* Runtime = TMaterialShaderRef<FM15TestVertexShader>(Accepted).GetShader();
	ASSERT_NE(Runtime, nullptr);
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
	const auto Local = ResolveMaterialShaderEntry({"FStaticMeshVertexShader", 0, "LocalVertexFactory"});
	ASSERT_TRUE(Local && Local->VertexFactory);
	FMaterialShaderTypes LocalRequest;
	LocalRequest.AddShaderType(*LocalType);
	EXPECT_FALSE(Compiled->TryGetShaders(LocalRequest, Local->VertexFactory, Accepted));
	EXPECT_FALSE(Compiled->TryGetShaders(Admission, Local->VertexFactory, Accepted));
	Graph.Config.Properties.GeometryUsage = 9;
	const auto SameEntry = Graph.Compile(EMaterialQualityLevel::Low);
	ASSERT_TRUE(SameEntry);
	EXPECT_TRUE(SameEntry->TryGetShaders(LocalRequest, Local->VertexFactory, Accepted));
	EXPECT_TRUE(SameEntry->TryGetShaders(Admission, GetM15TestFactory(), Accepted));
}

TEST(FMaterialShaderStageTests, PixelTimeRequiresViewOnlyForTheConsumingPass)
{
	using namespace Durin;
	Testing::FMaterialTestGraph Graph;
	Graph.Outputs.Get(EMaterialProperty::MP_EmissiveColor).Connection = {Graph.Add<DMaterialExpressionTime>()};
	const auto Compiled = Graph.Compile();
	ASSERT_TRUE(Compiled);
	const auto Surface = Testing::SelectDrawShader(*Compiled, {"FSurfaceFragmentShader", 0, "LocalVertexFactory"});
	const auto Vertex = Testing::SelectDrawShader(*Compiled, {"FStaticMeshVertexShader", 0, "LocalVertexFactory"});
	ASSERT_TRUE(Surface && Vertex);
	EXPECT_TRUE(Surface.UsesMaterialView());
	EXPECT_FALSE(Vertex.UsesMaterialView());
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

TEST(FMaterialCustomDataTests, CrossSlotReadsCompileWithinTheAvailableRange)
{
	using namespace Durin;
	Testing::FMaterialTestGraph Graph;
	auto* Color = Graph.Add<DMaterialExpressionInstanceCustomData>();
	auto* Offset = Graph.Add<DMaterialExpressionPrimitiveCustomData>();
	Color->ComponentCount = Offset->ComponentCount = 3;
	Color->DataIndex = 3;
	Offset->DataIndex = 29;
	Graph.Outputs.Get(EMaterialProperty::MP_EmissiveColor).Connection = {Color};
	Graph.Outputs.Get(EMaterialProperty::MP_WorldPositionOffset).Connection = {Offset};
	const auto Compiled = Graph.Compile();
	ASSERT_TRUE(Compiled);

	Color->DataIndex = 30;
	EXPECT_FALSE(Graph.Compile());
}

TEST(FMaterialShaderStageTests, AuthoredGeometryUsageSelectsVertexFactories)
{
	using namespace Durin;
	const FMaterialShaderVariant HitProxy{"FHitProxyFragmentShader", 0, "LocalVertexFactory"};
	const FMaterialShaderVariant Local{"FSurfaceFragmentShader", 0, "LocalVertexFactory"};
	const FMaterialShaderVariant Spline{"FSurfaceFragmentShader", 0, "SplineVertexFactory"};
	Testing::FMaterialTestGraph Graph;
	const auto Editor = Graph.Compile();
	ASSERT_TRUE(Editor);
	EXPECT_TRUE(Testing::SelectDrawShader(*Editor, HitProxy));
	EXPECT_TRUE(Testing::SelectDrawShader(*Editor, Local));
	EXPECT_TRUE(Testing::SelectDrawShader(*Editor, Spline));

	Graph.Config.Properties.GeometryUsage = 1;
	const auto Selected = Graph.Compile();
	ASSERT_TRUE(Selected);
	EXPECT_TRUE(Testing::SelectDrawShader(*Selected, Local));
	EXPECT_FALSE(Testing::SelectDrawShader(*Selected, Spline));
}

TEST(FMaterialVertexEvaluationTests, VertexResourcesAndPixelInterpolationCompileAsOneCompleteProgram)
{
	using namespace Durin;
	Testing::FMaterialTestGraph Graph;
	auto* Normal = Graph.Add<DMaterialExpressionVertexNormal>();
	auto* Offset = Graph.Binary<DMaterialExpressionMultiply>(Normal, Graph.Parameter("scale"));
	auto* Crossing = Graph.Add<DMaterialExpressionVertexInterpolator>();
	Crossing->Input.Connection = {Graph.Add<DMaterialExpressionTime>()};
	auto* Color = Graph.Add<DMaterialExpressionSplat3>();
	Color->Input.Connection = {Crossing};
	auto& Wpo = Graph.Outputs.Get(EMaterialProperty::MP_WorldPositionOffset);
	Wpo.Connection = {Offset};
	Graph.Outputs.Get(EMaterialProperty::MP_EmissiveColor).Connection = {Color};
	const auto Compiled = Graph.Compile();
	ASSERT_TRUE(Compiled);
	EXPECT_TRUE(Compiled->MaterialModifiesMeshPosition());
	EXPECT_TRUE(Compiled->FindParameterInput({.Name = "scale"}));
	Wpo.Connection = {Color};
	EXPECT_FALSE(Graph.Compile());
	Wpo.Connection = {};
	const auto NoOffset = Graph.Compile();
	ASSERT_TRUE(NoOffset);
	EXPECT_FALSE(NoOffset->MaterialModifiesMeshPosition());
	EXPECT_FALSE(NoOffset->FindParameterInput({.Name = "scale"}));
}

TEST(FMaterialCompilerTests, TargetProfilesRoundTrip)
{
	using namespace Durin;
	for (const auto& Target : {VulkanShaderTarget, MetalShaderTarget, MetalLibraryShaderTarget})
		EXPECT_EQ(ParseMaterialTargetLabel(GetMaterialTargetLabel(Target)), Target);
	EXPECT_FALSE(ParseMaterialTargetLabel("unknown"));
}


TEST(FMaterialVertexEvaluationTests, ReachableInterpolatorsHaveABoundedInterface)
{
	using namespace Durin;

	Testing::FMaterialTestGraph Graph;
	DMaterialExpression* Sum = nullptr;
	const auto AddInterpolator = [&](float Value) {
		auto* Crossing = Graph.Add<DMaterialExpressionVertexInterpolator>();
		Crossing->Input.SetConstant({Value});
		if (Sum) Sum = Graph.Binary<DMaterialExpressionAdd>(Sum, Crossing);
		else Sum = Crossing;
		Graph.Outputs.Get(EMaterialProperty::MP_Roughness).Connection = {Sum};
	};
	for (uint32 Index = 0; Index < MaterialProgramMaxVertexInterpolators; ++Index)
		AddInterpolator(float(Index));
	ASSERT_TRUE(Graph.Compile());
	AddInterpolator(float(MaterialProgramMaxVertexInterpolators));
	EXPECT_FALSE(Graph.Compile());
}

TEST(FMaterialProgramGeneratorTests, SpatialTransformsCompileAndRejectInvalidNormalSpace)
{
	using namespace Durin;
	using Space = EMaterialCoordinateSpace;
	Testing::FMaterialTestGraph Graph;
	const auto Transform = [&]<class T>(T* Node, DMaterialExpression* Input, Space Destination) {
		Node->Input.Connection = {Input};
		Node->Source = Space::World;
		Node->Destination = Destination;
		return Node;
	};
	auto* Position = Graph.Add<DMaterialExpressionWorldPosition>();
	auto* View = Transform(Graph.Add<DMaterialExpressionTransformPosition>(), Position, Space::View);
	auto* Object = Transform(Graph.Add<DMaterialExpressionTransformPosition>(), Position, Space::Object);
	auto* Direction = Transform(Graph.Add<DMaterialExpressionTransformDirection>(), Graph.Add<DMaterialExpressionCameraVector>(), Space::Tangent);
	auto* Normal = Transform(Graph.Add<DMaterialExpressionTransformNormal>(), Graph.Add<DMaterialExpressionVector3Constant>(), Space::Tangent);
	Graph.Outputs.Get(EMaterialProperty::MP_Normal).Connection = {Normal};
	Graph.Outputs.Get(EMaterialProperty::MP_BaseColor).Connection = {Graph.Binary<DMaterialExpressionAdd>(View, Object)};
	Graph.Outputs.Get(EMaterialProperty::MP_EmissiveColor).Connection = {Direction};
	const auto Compiled = Graph.Compile();
	ASSERT_TRUE(Compiled);
	Normal->Source = Space::Screen;
	EXPECT_FALSE(Graph.Compile());
}

TEST(FMaterialProgramSemanticTests, StaticSelectorsPruneBeforeEmissionAndResourceDiscovery)
{
	using namespace Durin;
	Testing::FMaterialTestGraph Graph;
	auto* Selector = Graph.Add<DMaterialExpressionStaticBool>();
	Selector->DeclarationId = FGuid::NewGuid();
	auto* Switch = Graph.Add<DMaterialExpressionStaticSwitch>();
	Switch->Condition = {Selector};
	Switch->FalseValue.SetConstant({.1f});
	Switch->TrueValue.Connection = {Graph.Parameter("SelectedScalar")};
	Graph.Outputs.Get(EMaterialProperty::MP_Roughness).Connection = {Switch};
	const auto NormalizeSelection = [&](bool bUseParameter) {
		Selector->DefaultValue = bUseParameter;
		return Graph.Compile();
	};
	const auto Disabled = NormalizeSelection(false);
	ASSERT_TRUE(Disabled);
	EXPECT_FALSE(Disabled->FindParameterInput({.Name = "SelectedScalar"}));
	const auto Enabled = NormalizeSelection(true);
	ASSERT_TRUE(Enabled);
	EXPECT_TRUE(Enabled->FindParameterInput({.Name = "SelectedScalar"}));
}

TEST(FMaterialProgramSchemaTests,
	SurfaceBuildDiagnosesInvalidValuesCyclesAndDepth)
{
	using namespace Durin;
	const auto ExpectFailure = [](const FMaterialRootInputs& Outputs) {
		EXPECT_FALSE(Testing::SurfaceGraph(Outputs).Compile());
	};
	{
		FMaterialRootInputs Outputs;
		auto* Vector = NewObject<DMaterialExpressionVector2Constant>();
		Vector->Id = FGuid::NewGuid();
		Vector->Value = {1, 2};
		Outputs.Get(EMaterialProperty::MP_BaseColor).Connection = {Vector};
		ExpectFailure(Outputs);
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
	ScalarEditsPreserveTheInstalledProgram)
{
	auto* Material = MakeExpandedMaterial("CompilerSnapshotMaterial");
	ASSERT_TRUE(Material);
	const auto Original = Material->GetGameThreadShaderMap();
	ASSERT_TRUE(Original);
	ASSERT_TRUE(Material->SetScalarParameterValue(
		Durin::AssetForge::Builtins::MaterialParameters::MetallicName(), 0.87f));
	EXPECT_EQ(Material->GetGameThreadShaderMap(), Original);
	Durin::MarkAsGarbage(Material);
}

TEST(FMaterialProgramSchemaTests, AggregateInputRequiresMaterialAttributesType)
{
	using namespace Durin;
	auto* Scalar = NewObject<DMaterialExpressionScalarConstant>();
	Scalar->Id = FGuid::NewGuid();
	FMaterialRootInputs Outputs;
	Outputs.Attributes = {Scalar};
	Outputs.bUseMaterialAttributes = true;
	EXPECT_FALSE(Testing::SurfaceGraph(Outputs).Compile());
}

TEST(FMaterialProgramCompilerTests, CoverageShadersIgnoreUnrelatedColorResources)
{
	using namespace Durin;
	Testing::FMaterialTestGraph Graph;
	Graph.Config.Properties.BlendMode = EMaterialBlendMode::Masked;
	Graph.Outputs.Get(EMaterialProperty::MP_BaseColor).Connection = {Testing::AddTintedTexture(Graph)};
	auto* Bias = Graph.Add<DMaterialExpressionScalarConstant>();
	Bias->Value = .125f;
	auto* Mask = Graph.Binary<DMaterialExpressionAdd>(Graph.Parameter("amount"), Bias);
	Graph.Outputs.Get(EMaterialProperty::MP_OpacityMask).Connection = {Mask};
	const auto Compiled = Graph.Compile();
	ASSERT_TRUE(Compiled);
	EXPECT_TRUE(Compiled->FindParameterInput({.Name = "texture"}));
	EXPECT_TRUE(Compiled->FindParameterInput({.Name = "amount"}));
	Graph.Config.Properties.PassUsage = 4 | 8;
	const auto CoverageProgram = Graph.Compile();
	ASSERT_TRUE(CoverageProgram);
	EXPECT_TRUE(CoverageProgram->FindParameterInput({.Name = "amount"}));
	EXPECT_FALSE(CoverageProgram->FindParameterInput({.Name = "texture"}));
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
	auto Properties = Material->GetStaticProperties();
	Properties.BlendMode = EMaterialBlendMode::Masked;
	ASSERT_TRUE(Material->SetStaticProperties(Properties));
	EXPECT_TRUE(Testing::CompileForRendering(*Material));
}

TEST(FMaterialTextureReadTests, PixelReadsAcceptAllModesAndVertexReadsRequireExplicitLevel)
{
	using namespace Durin;

	using Mode = EMaterialTextureReadMode;
	for (const auto Dimension : {EMaterialTextureDimension::Texture2D, EMaterialTextureDimension::TextureCube})
	for (const auto ReadMode : {Mode::Implicit, Mode::Level, Mode::Bias, Mode::Grad})
	{
		SCOPED_TRACE(static_cast<uint32>(ReadMode));
		Testing::FMaterialTestGraph Graph;
		const auto Configure = [&](auto* Sample) {
			Sample->ReadMode = ReadMode;
			Sample->MipValue.SetConstant({1.f});
			Graph.Outputs.Get(EMaterialProperty::MP_EmissiveColor).Connection = {Sample, int32(EMaterialSampleOutput::RGB)};
		};
		if (Dimension == EMaterialTextureDimension::TextureCube)
			Configure(Graph.Parameter<DMaterialExpressionTextureSampleParameterCube>("texture"));
		else
		{
			auto* Sample = Graph.Parameter<DMaterialExpressionTextureSampleParameter2D>("texture");
			Sample->UV.SetConstant({.25f, .75f});
			Configure(Sample);
		}
		const auto Compiled = Graph.Compile();
		ASSERT_TRUE(Compiled);
		EXPECT_TRUE(Compiled->FindParameterInput({.Name = "texture"}));
		Graph.Outputs.Get(EMaterialProperty::MP_WorldPositionOffset).Connection =
			Graph.Outputs.Get(EMaterialProperty::MP_EmissiveColor).Connection;
		Graph.Outputs.Get(EMaterialProperty::MP_EmissiveColor).Connection = {};
		const auto Vertex = Graph.Compile();
		ASSERT_EQ(bool(Vertex), ReadMode == Mode::Level);
		if (Vertex) EXPECT_TRUE(Vertex->FindParameterInput({.Name = "texture"}));
	}
}

TEST(FMaterialSceneTextureTests, SchedulingReusesPostProcessShadersButAlphaChangesBlendCompatibility)
{
	using namespace Durin;
	Testing::FMaterialTestGraph Graph;
	Graph.Config.Domain = EMaterialDomain::PostProcess;
	Graph.Config.Properties.ShadingModel = EMaterialShadingModel::Unlit;
	TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
	ASSERT_TRUE(Graph.ApplyTo(*Material));
	const auto Initial = Testing::CompileForRendering(*Material);
	ASSERT_TRUE(Initial);
	auto Properties = Material->GetStaticProperties();
	Properties.BlendablePriority = -50;
	Properties.BlendableLocation = EBlendableLocation::BL_SceneColorBeforeBloom;
	ASSERT_TRUE(Material->SetStaticProperties(Properties));
	EXPECT_EQ(Testing::CompileForRendering(*Material), Initial);
	Properties.bBlendableOutputAlpha = true;
	ASSERT_TRUE(Material->SetStaticProperties(Properties));
	const auto Alpha = Testing::CompileForRendering(*Material);
	ASSERT_TRUE(Alpha);
	EXPECT_FALSE(FMaterialShaderMap::CanBlendPostProcessPrograms(nullptr, Alpha.get()));
	EXPECT_FALSE(FMaterialShaderMap::CanBlendPostProcessPrograms(Initial.get(), Alpha.get()));
	EXPECT_TRUE(FMaterialShaderMap::CanBlendPostProcessPrograms(Alpha.get(), Alpha.get()));
}

TEST(FMaterialSceneTextureTests, SceneReadsDependOnDomainAndActiveOutputs)
{
	using namespace Durin;
	for (const bool Depth : {false, true})
	{
		SCOPED_TRACE(Depth);
		Testing::FMaterialTestGraph Graph;
		Graph.Config.Domain = EMaterialDomain::PostProcess;
		Graph.Config.Properties.ShadingModel = EMaterialShadingModel::Unlit;
		auto& Color = Graph.Outputs.Get(EMaterialProperty::MP_EmissiveColor);
		if (Depth) Color.Connection = {Graph.Add<DMaterialExpressionSceneDepth>()};
		else Color.Connection = {Graph.Add<DMaterialExpressionSceneTexture>()};
		const auto Compiled = Graph.Compile();
		ASSERT_TRUE(Compiled);
		EXPECT_TRUE(Testing::SelectDrawShader(*Compiled, {"FPostProcessMaterialShader", 0, ""}));
		Graph.Config.Domain = EMaterialDomain::Surface;
		EXPECT_FALSE(Graph.Compile());
		Graph.Outputs.Get(EMaterialProperty::MP_BaseColor).Connection = Color.Connection;
		Color.Connection = {};
		EXPECT_TRUE(Graph.Compile());
	}
}

TEST(FMaterialSpecularTests, OnlyLitMaterialsExposeSpecular)
{
	using namespace Durin;
	Testing::FMaterialTestGraph Graph;
	auto& Root = Graph.Outputs.Get(EMaterialProperty::MP_Specular);
	Root.Connection = {Graph.Parameter("specular")};
	const auto Dynamic = Graph.Compile();
	ASSERT_TRUE(Dynamic);
	EXPECT_TRUE(Dynamic->FindParameterInput({.Name = "specular"}));
	Graph.Config.Properties.ShadingModel = EMaterialShadingModel::Unlit;
	const auto Inactive = Graph.Compile();
	ASSERT_TRUE(Inactive);
	EXPECT_FALSE(Inactive->FindParameterInput({.Name = "specular"}));
}

TEST(FMaterialClearCoatTests, ModelControlsParameterAvailabilityAndSupportedBlendModes)
{
	using namespace Durin;
	Testing::FMaterialTestGraph Graph;
	Graph.Config.Properties.ShadingModel = EMaterialShadingModel::ClearCoat;
	Graph.Outputs.Get(EMaterialProperty::MP_ClearCoat).Connection = {Graph.Parameter("weight")};
	Graph.Outputs.Get(EMaterialProperty::MP_ClearCoatRoughness).Connection = {Graph.Parameter("roughness")};
	const auto Coat = Graph.Compile();
	ASSERT_TRUE(Coat);
	EXPECT_TRUE(Coat->FindParameterInput({.Name = "weight"}));
	EXPECT_TRUE(Coat->FindParameterInput({.Name = "roughness"}));
	Graph.Config.Properties.BlendMode = EMaterialBlendMode::Masked;
	EXPECT_TRUE(Graph.Compile());
	Graph.Config.Properties.BlendMode = EMaterialBlendMode::Translucent;
	EXPECT_FALSE(Graph.Compile());
	Graph.Config.Properties = {};
	const auto Inactive = Graph.Compile();
	ASSERT_TRUE(Inactive);
	EXPECT_FALSE(Inactive->FindParameterInput({.Name = "weight"}));
	EXPECT_FALSE(Inactive->FindParameterInput({.Name = "roughness"}));
}

TEST(FMaterialSingleLayerWaterTests, WaterOutputValidatesInputsAndSelectsWaterPasses)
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
	EXPECT_FALSE(Testing::CompileForRendering(*Material));
	auto* Duplicate = NewObject<DMaterialExpressionSingleLayerWaterOutput>();
	Duplicate->Id = FGuid::NewGuid();
	Water->AbsorptionCoefficients = {Coefficient.Get()};
	Duplicate->AbsorptionCoefficients = {Coefficient.Get()};
	ASSERT_TRUE(Material->SetMaterialExpressions(std::array<DMaterialExpression*, 3>{Water.Get(), Duplicate, Coefficient.Get()}, Outputs));
	EXPECT_FALSE(Testing::CompileForRendering(*Material));

	Water->AbsorptionCoefficients = {};
	ASSERT_TRUE(Material->SetMaterialExpressions(Expressions, Outputs));
	ASSERT_FALSE(Testing::CompileForRendering(*Material));
	EXPECT_TRUE(std::ranges::any_of(Material->GetMaterialResourceDiagnostics(ERHIFeatureLevel::SM5, EMaterialQualityLevel::High),
		[&](const auto& Error) { return Error.NodeId == Water->Id; }));
	auto* LiveWater = Cast<DMaterialExpressionSingleLayerWaterOutput>(
		FindMaterialExpression(Material->GetExpressionCollection().Expressions, Water->Id));
	ASSERT_NE(LiveWater, nullptr);
	LiveWater->AbsorptionCoefficients = LiveWater->ColorScaleBehindWater;
	LiveWater->ColorScaleBehindWater = {};
	FMaterialExpressionEditing::Publish(*Material);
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
		const auto Compiled = Testing::CompileForRendering(*Material);
		ASSERT_TRUE(Compiled);
		EXPECT_TRUE(Testing::SelectDrawShader(*Compiled, {"FSingleLayerWaterFragmentShader", 0, "LocalVertexFactory"}));
		EXPECT_TRUE(Testing::SelectDrawShader(*Compiled, {"FSingleLayerWaterDepthFragmentShader", 0, "LocalVertexFactory"}));
		EXPECT_FALSE(Testing::SelectDrawShader(*Compiled, {"FGBufferFragmentShader", 0, "LocalVertexFactory"}));
	}
	auto ShadowOnly = Properties;
	ShadowOnly.PassUsage = 4;
	ASSERT_TRUE(Material->SetStaticProperties(ShadowOnly));
	const auto Shadow = Testing::CompileForRendering(*Material);
	ASSERT_TRUE(Shadow);
	EXPECT_FALSE(Testing::SelectDrawShader(*Shadow, {"FSingleLayerWaterFragmentShader", 0, "LocalVertexFactory"}));
	ASSERT_TRUE(Material->SetStaticProperties(Properties));

	Properties.BlendMode = EMaterialBlendMode::Translucent;
	EXPECT_FALSE(Material->SetStaticProperties(Properties));
	Properties.BlendMode = EMaterialBlendMode::Opaque;
	EXPECT_FALSE(ValidateMaterialConfiguration(EMaterialDomain::PostProcess, Properties));
	LiveWater->PhaseG = LiveWater->AbsorptionCoefficients;
	FMaterialExpressionEditing::Publish(*Material);
	EXPECT_FALSE(Testing::CompileForRendering(*Material));
}

TEST(FMaterialCompilerTests, ShaderBuildStartupIsVisibleToLinkedCalls)
{
	using namespace Durin;
	ASSERT_NE(FModuleManager::Get().LoadModule("ShaderBuild"), nullptr);
	EXPECT_TRUE(MakePBRGraph().Compile());
}
