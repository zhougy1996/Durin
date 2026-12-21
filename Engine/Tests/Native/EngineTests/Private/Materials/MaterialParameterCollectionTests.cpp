#include "NativeDObjectTestSupport.h"
#include "TypedMaterialGraphTestFixture.h"
#include "DObject/Package.h"
#include "DObject/Archive.h"
#include "DObject/ObjectGraphReplacement.h"
#include "MaterialGraph.h"
#include "Graph/MaterialGraphCatalog.h"
#include "NativeTestEnvironmentVariable.h"
#include "Materials/MaterialExpression.h"
#include "Materials/MaterialProgramCompiler.h"
#include "Materials/MaterialExpressionArithmetic.h"
#include "Materials/MaterialExpressionCollectionParameter.h"
#include "Materials/MaterialExpressionFunctionCall.h"
#include "Materials/MaterialExpressionFunctionIO.h"
#include "Materials/MaterialExpressionIO.h"
#include "Misc/UnifiedError.h"
#include "NativePackageUnloadTestSupport.h"
#include "Materials/MaterialShaderMap.h"
#include "Materials/MaterialParameterCollection.h"
#include "Materials/MaterialCollectionBinding.h"
#include "Materials/Material.h"
#include "Materials/MaterialFunction.h"
#include "Materials/MaterialExpressionBuild.h"
#include "Engine/World.h"
#include "DObject/DObjectGlobals.h"
#include "DObject/ObjectLifecycle.h"
#include "DObject/StrongObjectPtr.h"
#include "MaterialTestSupport.h"
#include "StaticMeshMaterialTestFixture.h"
#include "Asset/AssetCompilingManager.h"
#include "Asset/Load.h"

namespace
{
	using namespace Durin;
	using namespace Durin::MaterialEditor;

	auto MakeDeclaration(std::string_view Name,
		EMaterialParameterType Type = EMaterialParameterType::Scalar,
		FVector4 Default = FVector4(0.0))
		-> FMaterialParameterCollectionDeclaration
	{
		return {.Id = FGuid::NewGuid(), .Name = FName(Name), .Type = Type,
			.DefaultValue = Default, .DisplayName = std::string(Name)};
	}

	class FMaterialParameterCollectionTests : public testing::Test
	{
	protected:
		auto SetUp() -> void override
		{
			SubsystemRegistration = std::make_unique<FWorldSubsystemRegistration>(
				FSubsystemDescriptor{
					.Type = DMaterialParameterCollectionSubsystem::StaticClass()});
		}
		auto TearDown() -> void override
		{
			for (auto& World : Worlds)
			{
				World->CleanupWorld();
				MarkObjectHierarchyAsGarbage(World.Get());
			}
			Worlds.clear();
			for (auto& Object : Objects)
				MarkObjectHierarchyAsGarbage(Object.Get());
			Objects.clear();
			CollectGarbage(Durin::EObjectFlags::Standalone);
			SubsystemRegistration.reset();
		}

		template<typename T>
		auto Make(std::string_view Name) -> T*
		{
			auto* Object = NewObject<T>(Durin::GetTransientPackage(), FName(Name));
			Objects.emplace_back(Object);
			return Object;
		}

		auto MakeWorld(std::string_view Name) -> DWorld*
		{
			auto* World = NewObject<DWorld>(Durin::GetTransientPackage(), FName(Name));
			Worlds.emplace_back(World);
			EXPECT_TRUE(World->InitWorld());
			return World;
		}

		std::vector<TStrongObjectPtr<DObject>> Objects;
		std::vector<TStrongObjectPtr<DWorld>> Worlds;
		std::unique_ptr<FWorldSubsystemRegistration> SubsystemRegistration;
	};
}

TEST_F(FMaterialParameterCollectionTests, PublicationResolvesDefaultsAndRejectsMissingPathsOrSchemas)
{
	using namespace Durin::MaterialBuildPrivate;
	auto* Collection = Make<DMaterialParameterCollection>("PublicationCollection");
	auto Declaration = MakeDeclaration("Exposure", EMaterialParameterType::Scalar, FVector4(1.0));
	ASSERT_TRUE(Collection->SetDeclarations(std::array{Declaration}));
	auto Expected = Collection->BuildLayout(); ASSERT_TRUE(Expected);
	Declaration.DefaultValue = FVector4(2.0); ASSERT_TRUE(Collection->SetDeclarations(std::array{Declaration}));
	auto Map = std::make_shared<FMaterialShaderMap>();
	Map->SetCollectionLayouts(std::span(&*Expected, 1));
	MIR::FCompilerInput Input;
	Input.Collections = {*Expected};
	std::vector<FMaterialParameterCollectionLayout> BoundCollections;
	std::vector<FMaterialProgramDiagnostic> Diagnostics;
	const auto Bind = [&](EMaterialCollectionSource Source) {
		Diagnostics.clear();
		return BindMaterialCollections(BoundCollections, Map, Input.Collections, Source, Diagnostics);
	};
	ASSERT_TRUE(Bind(EMaterialCollectionSource::RequestSnapshot));
	EXPECT_EQ(BoundCollections.front().DefaultPayload, Expected->DefaultPayload);
	ASSERT_TRUE(Bind(EMaterialCollectionSource::LiveObjects));
	const auto Live = Collection->BuildLayout();
	ASSERT_TRUE(Live);
	EXPECT_EQ(BoundCollections.front().DefaultPayload, Live->DefaultPayload);
	EXPECT_TRUE(Map->CompilationOutput.UniformExpressionSet.CollectionLayouts.front().DefaultPayload.empty());
	auto ExpectFailure = [&](std::string_view Reason) {
		ASSERT_FALSE(Bind(EMaterialCollectionSource::LiveObjects));
		ASSERT_EQ(Diagnostics.size(), 1u);
		EXPECT_NE(Diagnostics.front().Message.find(Reason), std::string::npos);
		EXPECT_NE(Diagnostics.front().Message.find(Expected->CollectionId.ToString()), std::string::npos);
	};
	Input.Collections.front().AssetPath += "Missing";
	ExpectFailure("live collection is missing");
	Input.Collections.clear();
	ExpectFailure("missing from compile request");
	Input.Collections = {*Expected};
	++Input.Collections.front().SchemaVersion;
	ExpectFailure("request schema differs");
	Input.Collections = {*Expected};
	Declaration.Type = EMaterialParameterType::Vector4; ASSERT_TRUE(Collection->SetDeclarations(std::array{Declaration}));
	ExpectFailure("live schema differs");
	MarkAsGarbage(Collection);
	ExpectFailure("live collection is missing");
}

TEST_F(FMaterialParameterCollectionTests,
	SchemaValidationIsBoundedStableAndCanonical)
{
	auto* Collection = Make<DMaterialParameterCollection>("CollectionSchema");
	const FGuid PersistentId = Collection->GetCollectionId();
	auto A = MakeDeclaration("Exposure", EMaterialParameterType::Scalar,
		FVector4(1.0, 0.0, 0.0, 0.0));
	auto B = MakeDeclaration("Tint", EMaterialParameterType::Vector4,
		FVector4(1.0, 0.5, 0.25, 1.0));
	ASSERT_TRUE(Collection->SetDeclarations(std::array{A, B}));
	const auto First = Collection->BuildLayout();
	ASSERT_TRUE(First);
	EXPECT_EQ(First->UniformLayout.Fields.front().ParameterId,
		std::min(A.Id, B.Id));

	A.Name = "RenamedExposure";
	ASSERT_TRUE(Collection->SetDeclarations(std::array{B, A}));
	const auto Reordered = Collection->BuildLayout();
	ASSERT_TRUE(Reordered);
	EXPECT_EQ(Collection->GetCollectionId(), PersistentId);
	EXPECT_EQ(Reordered->UniformLayout.Identity, First->UniformLayout.Identity);

	auto DuplicateName = B;
	DuplicateName.Id = FGuid::NewGuid();
	DuplicateName.Name = "renamedexposure";
	const auto Rejected = Collection->SetDeclarations(
		std::array{A, DuplicateName});
	ASSERT_FALSE(Rejected);
	EXPECT_EQ(Rejected.error().RecordIndex, 1u);
	EXPECT_EQ(Rejected.error().ParameterId, DuplicateName.Id);
	EXPECT_FALSE(Rejected.error().Message.empty());
	EXPECT_EQ(Rejected.error().Code,
		EMaterialParameterCollectionError::DuplicateName);
	EXPECT_EQ(Collection->GetDeclarations().size(), 2u);

	std::vector<FMaterialParameterCollectionDeclaration> TooMany;
	for (uint32 Index = 0;
		Index <= MaterialParameterCollectionMaxDeclarationCount; ++Index)
		TooMany.push_back(MakeDeclaration(std::format("Value{}", Index)));
	const auto Limit = Collection->SetDeclarations(TooMany);
	ASSERT_FALSE(Limit);
	EXPECT_EQ(Limit.error().Code,
		EMaterialParameterCollectionError::DeclarationLimit);
}

TEST_F(FMaterialParameterCollectionTests,
	WorldOverridesAreAtomicIsolatedAndFallBackToDefaults)
{
	auto* Collection = Make<DMaterialParameterCollection>("CollectionWorlds");
	auto Value = MakeDeclaration("Value", EMaterialParameterType::Vector4,
		FVector4(1.0, 2.0, 3.0, 4.0));
	ASSERT_TRUE(Collection->SetDeclarations(std::array{Value}));
	auto* FirstWorld = MakeWorld("CollectionFirstWorld");
	auto* SecondWorld = MakeWorld("CollectionSecondWorld");
	auto* First = FirstWorld->GetSubsystem<DMaterialParameterCollectionSubsystem>();
	auto* Second = SecondWorld->GetSubsystem<DMaterialParameterCollectionSubsystem>();
	ASSERT_NE(First, nullptr);
	ASSERT_NE(Second, nullptr);

	FVector4 Read;
	ASSERT_TRUE(First->GetValue(*Collection, Value.Name, Read));
	EXPECT_EQ(Read, Value.DefaultValue);
	ASSERT_TRUE(First->SetValue(*Collection, Value.Name,
		FVector4(8.0, 7.0, 6.0, 5.0)));
	ASSERT_TRUE(First->GetValue(*Collection, Value.Name, Read));
	EXPECT_EQ(Read, FVector4(8.0, 7.0, 6.0, 5.0));
	ASSERT_TRUE(Second->GetValue(*Collection, Value.Name, Read));
	EXPECT_EQ(Read, Value.DefaultValue);

	const std::array Invalid{
		FMaterialParameterCollectionUpdate::Set(Value.Name, FVector4(9.0)),
		FMaterialParameterCollectionUpdate::Clear("vAlUe")};
	const auto Rejected = First->ApplyUpdates(*Collection, Invalid);
	ASSERT_FALSE(Rejected);
	EXPECT_EQ(Rejected.error().RecordIndex, 1u);
	EXPECT_EQ(Rejected.error().ParameterId, Value.Id);
	EXPECT_EQ(Rejected.error().Code,
		EMaterialParameterCollectionError::DuplicateUpdate);
	ASSERT_TRUE(First->GetValue(*Collection, Value.Name, Read));
	EXPECT_EQ(Read, FVector4(8.0, 7.0, 6.0, 5.0));
	ASSERT_TRUE(First->ClearValue(*Collection, Value.Name));
	ASSERT_TRUE(First->GetValue(*Collection, Value.Name, Read));
	EXPECT_EQ(Read, Value.DefaultValue);
	ASSERT_TRUE(Collection->SetDefaultValue(Value.Id,
		FVector4(4.0, 3.0, 2.0, 1.0)));
	ASSERT_TRUE(First->GetValue(*Collection, Value.Name, Read));
	EXPECT_EQ(Read, FVector4(4.0, 3.0, 2.0, 1.0));
	ASSERT_TRUE(Second->GetValue(*Collection, Value.Name, Read));
	EXPECT_EQ(Read, FVector4(4.0, 3.0, 2.0, 1.0));

}

TEST_F(FMaterialParameterCollectionTests, ReplacementStartsWithDefaultsEvenWithPendingWrites)
{
	Testing::FScopedMountRegistryFixture Mounts;
	Testing::RegisterMountPointForTests("/CollectionSwap/", Testing::GetTestWorkDirectory().generic_string() + "/");
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/CollectionSwap/Values", Path));
	auto* Current = CreatePackage(Path);
	auto* Candidate = CreatePreparedPackage(Path);
	ASSERT_TRUE(Current && Candidate);
	auto* Old = NewObject<DMaterialParameterCollection>(Current, "Values", EObjectFlags::Public);
	const auto Value = MakeDeclaration("Value", EMaterialParameterType::Scalar, FVector4(3.0));
	ASSERT_TRUE(Old->SetDeclarations(std::array{Value}));
	const auto Copy = DuplicateObject(Old, Candidate, "Values");
	ASSERT_TRUE(Copy);
	auto* Replacement = *Copy;
	Current->ClearDirty();
	auto* State = MakeWorld("CollectionSwapWorld")->GetSubsystem<DMaterialParameterCollectionSubsystem>();
	ASSERT_NE(State, nullptr);
	ASSERT_TRUE(State->SetValue(*Old, Value.Name, FVector4(5.0)));
	FObjectGraphReplacement Swap;
	const std::array Pairs{FObjectReplacementPackagePair{Current, Candidate}};
	const std::array Participants{MakeMaterialReferenceReplacementParticipant()};
	const auto Prepared = Swap.Prepare(Pairs, Participants);
	ASSERT_TRUE(Prepared) << ToString(Prepared.error());
	ASSERT_TRUE(State->SetValue(*Old, Value.Name, FVector4(8.0)));
	const auto Committed = Swap.TryCommit();
	ASSERT_TRUE(Committed) << ToString(Committed.error());
	ASSERT_TRUE(Swap.Retire());
	Objects.emplace_back(Candidate);
	FVector4 Read;
	ASSERT_TRUE(State->GetValue(*Replacement, Value.Name, Read));
	EXPECT_EQ(Read.x, 3.0);
	ASSERT_TRUE(State->SetValue(*Replacement, Value.Name, FVector4(9.0)));
	ASSERT_TRUE(State->GetValue(*Replacement, Value.Name, Read));
	EXPECT_EQ(Read.x, 9.0);
}

TEST_F(FMaterialParameterCollectionTests,
	NamedBatchesPreserveOverridesAcrossRenameAndRejectPartialUpdates)
{
	auto* Collection = Make<DMaterialParameterCollection>("CollectionNamedUpdates");
	auto A = MakeDeclaration("First");
	auto B = MakeDeclaration("Second");
	ASSERT_TRUE(Collection->SetDeclarations(std::array{A, B}));
	auto* World = MakeWorld("CollectionNamedWorld");
	auto* State = World->GetSubsystem<DMaterialParameterCollectionSubsystem>();
	ASSERT_NE(State, nullptr);

	const std::array Initial{
		FMaterialParameterCollectionUpdate::Set(A.Name, FVector4(3.0)),
		FMaterialParameterCollectionUpdate::Set(B.Name, FVector4(5.0))};
	ASSERT_TRUE(State->ApplyUpdates(*Collection, Initial));
	const FName OldName = A.Name;
	A.Name = "Renamed";
	ASSERT_TRUE(Collection->SetDeclarations(std::array{A, B}));
	FVector4 Read;
	EXPECT_FALSE(State->GetValue(*Collection, OldName, Read));
	ASSERT_TRUE(State->GetValue(*Collection, A.Name, Read));
	EXPECT_EQ(Read.x, 3.0);

	const std::array Invalid{
		FMaterialParameterCollectionUpdate::Clear(B.Name),
		FMaterialParameterCollectionUpdate::Set(OldName, FVector4(9.0))};
	const auto Rejected = State->ApplyUpdates(*Collection, Invalid);
	ASSERT_FALSE(Rejected);
	EXPECT_EQ(Rejected.error().Code, EMaterialParameterCollectionError::DeclarationNotFound);
	EXPECT_EQ(Rejected.error().RecordIndex, 1u);
	ASSERT_TRUE(State->GetValue(*Collection, B.Name, Read));
	EXPECT_EQ(Read.x, 5.0);

	const std::array Update{
		FMaterialParameterCollectionUpdate::Clear(A.Name),
		FMaterialParameterCollectionUpdate::Set(B.Name, FVector4(7.0))};
	ASSERT_TRUE(State->ApplyUpdates(*Collection, Update));
	ASSERT_TRUE(State->GetValue(*Collection, A.Name, Read));
	EXPECT_EQ(Read.x, 0.0);
	ASSERT_TRUE(State->GetValue(*Collection, B.Name, Read));
	EXPECT_EQ(Read.x, 7.0);
}

TEST_F(FMaterialParameterCollectionTests,
	DefaultEditReusesShaderIdentityAndCookedProgramRetainsFallbackLayout)
{
	Durin::Testing::FScopedEnvironmentVariable Backend("DURIN_RHI_BACKEND", "vulkan");
	auto* Collection = Make<DMaterialParameterCollection>("CollectionCook");
	auto Value = MakeDeclaration("Color", EMaterialParameterType::Vector,
		FVector4(1.0, 0.0, 0.0, 0.0));
	ASSERT_TRUE(Collection->SetDeclarations(std::array{Value}));
	auto* Expression = Make<DMaterialExpressionCollectionParameter>(
		"CollectionCookExpression");
	Expression->Id = FGuid::NewGuid();
	Expression->Collection = Collection;
	Expression->ParameterId = Value.Id;
	auto* Material = Make<DMaterial>("CollectionCookMaterial");
	FMaterialRootInputs Outputs;
	Outputs.Get(EMaterialProperty::MP_BaseColor).Connection.Connect(0, Expression);
	const std::array<DMaterialExpression*, 1> Expressions{Expression};
	ASSERT_TRUE(Material->SetMaterialExpressions(Expressions, Outputs));
	(void)FAssetCompilingManager::Get().FinishAllCompilation();
	const auto First = Material->GetGameThreadShaderMap();
	ASSERT_TRUE(First);
	const auto FirstBindings = Material->GetMaterialResource()->GetCollectionBindings();
	ASSERT_TRUE(FirstBindings);
	ASSERT_EQ(FirstBindings->size(), 1u);
	ASSERT_EQ(First->GetUniformExpressionSet().CollectionLayouts.size(), 1u);
	{
		std::vector<FMaterialParameterCollectionLayout> Bound;
		std::vector<FMaterialProgramDiagnostic> Diagnostics;
		const auto Bind = [&](std::span<const FMaterialParameterCollectionLayout> Collections) {
			return MaterialBuildPrivate::BindMaterialCollections(Bound, First, Collections,
				MaterialBuildPrivate::EMaterialCollectionSource::RequestSnapshot, Diagnostics);
		};
		EXPECT_FALSE(Bind({}));
		auto Snapshot = *FirstBindings;
		++Snapshot.front().SchemaVersion;
		EXPECT_FALSE(Bind(Snapshot));
		Snapshot = *FirstBindings;
		Snapshot.front().DefaultPayload.clear();
		EXPECT_FALSE(Bind(Snapshot));
		EXPECT_TRUE(Bind(*FirstBindings));
		EXPECT_EQ(Bound, *FirstBindings);
	}
	EXPECT_TRUE(First->GetUniformExpressionSet().CollectionLayouts.front().DefaultPayload.empty());
	EXPECT_TRUE(First->GetUniformExpressionSet().CollectionLayouts.front().AssetPath.empty());
	{
		auto Incompatible = std::make_shared<FMaterialShaderMap>(*First);
		++Incompatible->CompilationOutput.UniformExpressionSet.CollectionLayouts.front().SchemaVersion;
		std::vector<FMaterialParameterCollectionLayout> Bound;
		std::vector<FMaterialProgramDiagnostic> Diagnostics;
		EXPECT_FALSE(MaterialBuildPrivate::BindMaterialCollections(Bound, Incompatible, {},
			MaterialBuildPrivate::EMaterialCollectionSource::LiveObjects, Diagnostics, Material));
		ASSERT_EQ(Diagnostics.size(), 1u);
		EXPECT_NE(Diagnostics.front().Message.find("live schema differs"), std::string::npos);
	}
	const auto FirstIdentity = First->ShaderMapId;
	const auto FirstDefaults = FirstBindings->front().DefaultPayload;

	ASSERT_TRUE(Collection->SetDefaultValue(Value.Id,
		FVector4(0.0, 1.0, 0.0, 0.0)));
	EXPECT_EQ(Material->GetGameThreadShaderMap(), First);
	EXPECT_EQ(Material->GetMaterialResource()->GetCollectionBindings(), FirstBindings);
	const auto Edited = Collection->BuildLayout();
	ASSERT_TRUE(Edited);
	EXPECT_NE(Edited->DefaultPayload, FirstDefaults);

	const auto Extra = MakeDeclaration("Extra");
	ASSERT_TRUE(Collection->SetDeclarations(std::array{Value, Extra}));
	const auto LayoutIdentity = Material->GetMaterialResource()->GetShaderMapId();
	EXPECT_TRUE(LayoutIdentity.IsValid());
	EXPECT_NE(LayoutIdentity, FirstIdentity);
	FAssetCompilingManager::Get().FinishAllCompilation();
	ASSERT_TRUE(Material->GetGameThreadShaderMap());
	EXPECT_EQ(Material->GetGameThreadShaderMap()->ShaderMapId, LayoutIdentity);
}

TEST_F(FMaterialParameterCollectionTests,
	ExpandedClosureRejectsMoreThanFourCollections)
{
	std::vector<DMaterialExpression*> Expressions;
	std::vector<FMaterialExpressionInput> Roots;
	for (uint32 Index = 0; Index < 5; ++Index)
	{
		auto* Collection = Make<DMaterialParameterCollection>(
			std::format("Collection{}", Index));
		auto Value = MakeDeclaration(std::format("Value{}", Index));
		ASSERT_TRUE(Collection->SetDeclarations(std::array{Value}));
		auto* Expression = Make<DMaterialExpressionCollectionParameter>(
			std::format("Expression{}", Index));
		Expression->Id = FGuid::NewGuid();
		Expression->Collection = Collection;
		Expression->ParameterId = Value.Id;
		Expressions.push_back(Expression);
		Roots.push_back({Expression});
	}
	const auto Built = MIR::BuildGraph(Expressions, Roots);
	ASSERT_FALSE(Built);
	ASSERT_FALSE(Built.Diagnostics.empty());
	EXPECT_EQ(Built.Diagnostics.front().Message, "A material closure may reference at most four parameter collections.");
}

TEST_F(FMaterialParameterCollectionTests,
	FunctionExpansionPreservesCollectionDependencyAndSourceLocation)
{
	auto* Collection = Make<DMaterialParameterCollection>("FunctionCollection");
	auto Value = MakeDeclaration("Color", EMaterialParameterType::Vector,
		FVector4(0.25, 0.5, 0.75, 0.0));
	ASSERT_TRUE(Collection->SetDeclarations(std::array{Value}));
	auto* Parameter = Make<DMaterialExpressionCollectionParameter>(
		"FunctionCollectionParameter");
	Parameter->Id = FGuid::NewGuid();
	Parameter->Collection = Collection;
	Parameter->ParameterId = Value.Id;
	auto* Terminal = Make<DMaterialExpressionFunctionOutput>("FunctionTerminal");
	Terminal->Id = FGuid::NewGuid();
	Terminal->Port = {.Id = FGuid::NewGuid(), .Type = EMaterialProgramValueType::Float3, .Name = "Color"};
	Terminal->Source = {Parameter};
	auto* Function = Make<DMaterialFunction>("CollectionFunction");
	const std::array<DMaterialExpression*, 2> Body{Parameter, Terminal};
	ASSERT_TRUE(Function->SetFunctionExpressions(Body));

	auto* Call = Make<DMaterialExpressionFunctionCall>("CollectionFunctionCall");
	Call->Id = FGuid::NewGuid();
	ASSERT_TRUE(Call->SetMaterialFunction(Function));
	const std::array<DMaterialExpression*, 1> RootExpressions{Call};
	MIR::FGraphBuilder Builder(RootExpressions,
		{.FindFunction = [](const DMaterialFunctionInterface& Candidate)
			-> std::optional<MIR::FFunctionBody> {
				if (const auto* Concrete = Cast<DMaterialFunction>(&Candidate))
					return Concrete->GetExpressionBody();
				return std::nullopt;
			}});
	FMaterialRootInputs Outputs;
	Outputs.Get(EMaterialProperty::MP_BaseColor).Connection = {Call, 0, Terminal->Port.Id};
	const auto Built = Builder.FinishSurface(Outputs);
	ASSERT_TRUE(Built) << (Built.Diagnostics.empty() ? "no diagnostic"
		: Built.Diagnostics.front().Message);
	ASSERT_EQ(Built.Collections.size(), 1u);
	EXPECT_EQ(Built.Collections.front().CollectionId,
		Collection->GetCollectionId());
	ASSERT_FALSE(Built.Sources.empty());
	EXPECT_FALSE(Built.Sources.back().FunctionAssetPath.empty());
}

TEST(FMaterialParameterCollectionPersistenceTests,
	AssetRoundTripPreservesIdentitySchemaDefaultsAndCanonicalLayout)
{
	using namespace Durin;
	Testing::FScopedMountRegistryFixture MountRegistry;
	const auto Root = Testing::GetTestWorkDirectory() / "MaterialCollections";
	Testing::RemoveTestWorkDirectory(Root);
	Testing::RegisterMountPointForTests(
		"/MaterialCollectionTests/", Root.generic_string() + "/");
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate(
		"/MaterialCollectionTests/Environment", Path));
	DMaterialParameterCollection* Collection = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Collection));
	auto Exposure = MakeDeclaration("Exposure", EMaterialParameterType::Scalar,
		FVector4(2.0, 99.0, 98.0, 97.0));
	auto Tint = MakeDeclaration("Tint", EMaterialParameterType::Vector,
		FVector4(0.25, 0.5, 0.75, 42.0));
	ASSERT_TRUE(Collection->SetDeclarations(std::array{Tint, Exposure}));
	const FGuid CollectionId = Collection->GetCollectionId();
	const auto Layout = Collection->BuildLayout();
	ASSERT_TRUE(Layout);
	ASSERT_TRUE(SavePackage(Collection->GetPackage()));
	auto* AuthoringMaterial = NewObject<DMaterial>();
	AuthoringMaterial->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	TStrongObjectPtr<DMaterialGraph> AuthoringGraph(DMaterialGraph::Create(*AuthoringMaterial));
	const auto Action = MakeCollectionParameterCreationAction(Collection->GetObjectPath(), Tint.Id, "Tint");
	const auto Created = Testing::CreatedNodeId(Action.PerformAction(*AuthoringGraph, 120, 80, {}, false));
	ASSERT_TRUE(Created);

	const auto Authored = std::ranges::find_if(
		AuthoringMaterial->GetExpressionCollection().Expressions,
		[&](const auto& Expression) {
			return Expression->Id == Created.value();
		});
	ASSERT_NE(Authored,
		AuthoringMaterial->GetExpressionCollection().Expressions.end());
	const auto* CollectionExpression =
		Cast<DMaterialExpressionCollectionParameter>(Authored->Get());
	ASSERT_NE(CollectionExpression, nullptr);
	EXPECT_EQ(CollectionExpression->Collection.Get(), Collection);
	EXPECT_EQ(CollectionExpression->ParameterId, Tint.Id);
	EXPECT_EQ(CollectionExpression->GetOutputValueType(0), EMaterialProgramValueType::Float3);
	EXPECT_FALSE(CollectionExpression->GetOutput(1));
	EXPECT_EQ(CollectionExpression->GetInput(0), nullptr);

	const auto Rows = SearchCatalog("add", EMaterialProgramValueType::Float3);
	const auto Add = std::ranges::find(Rows, DMaterialExpressionAdd::StaticClass(), &FMaterialGraphCatalogEntry::ExpressionClass);
	ASSERT_NE(Add, Rows.end());
	const auto* Reader = AuthoringGraph->FindNode(*Created);
	ASSERT_NE(Reader, nullptr);
	const auto Added = MakeCreationAction(*Add).PerformAction(*AuthoringGraph, 360, 80, Reader->GetOutputPin(0), false);
	ASSERT_TRUE(Added);
	EXPECT_EQ(Added->GetView().Inputs.front().Link, (FMaterialProgramLink{*Created}));
	EXPECT_EQ(Added->GetView().Outputs.front().Type, EMaterialProgramValueType::Float3);

	MarkObjectHierarchyAsGarbage(AuthoringMaterial);
	ASSERT_TRUE(UnloadPackage(Path));

	const auto LoadedResult = LoadObject<DMaterialParameterCollection>(Testing::MakePackageLeafAssetObjectPathForTests(Path), Durin::EObjectLoadFlags::NoWarn);
	ASSERT_TRUE(LoadedResult);
	auto* Loaded = LoadedResult;
	EXPECT_EQ(Loaded->GetCollectionId(), CollectionId);
	ASSERT_EQ(Loaded->GetDeclarations().size(), 2u);
	const auto* LoadedExposure = Loaded->FindDeclaration(Exposure.Id);
	const auto* LoadedTint = Loaded->FindDeclaration(Tint.Id);
	ASSERT_NE(LoadedExposure, nullptr);
	ASSERT_NE(LoadedTint, nullptr);
	EXPECT_EQ(LoadedExposure->DefaultValue, FVector4(2.0, 0.0, 0.0, 0.0));
	EXPECT_EQ(LoadedTint->DefaultValue, FVector4(0.25, 0.5, 0.75, 0.0));
	const auto LoadedLayout = Loaded->BuildLayout();
	ASSERT_TRUE(LoadedLayout);
	EXPECT_EQ(LoadedLayout->UniformLayout.Identity,
		Layout->UniformLayout.Identity);
	EXPECT_EQ(LoadedLayout->DefaultPayload, Layout->DefaultPayload);
	ASSERT_TRUE(UnloadPackage(Path));
}
