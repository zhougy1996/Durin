#include "Materials/MaterialExpressionInputs.h"
#include "Materials/MaterialObjectValidation.h"
#include "MaterialExpressionTestFactory.h"
#include "DObject/ObjectLifecycle.h"
#include "SurfaceFunctionTestSupport.h"
#include "Misc/MountPathTestSupport.h"
#include "NativeAssetTestSupport.h"
#include "NativeTestSupport.h"
#include "Materials/Material.h"
#include "Asset/PackageSerialization.h"
#include "NestedSurfaceTestFixture.h"
#include "NativeDObjectTestSupport.h"
#include "Asset/Load.h"
#include "DObject/Package.h"
#include "AssetDeleteModel.h"
#include "Materials/MaterialExpression.h"
#include "Materials/MaterialExpressionFunctionCall.h"
#include "Materials/MaterialExpressionFunctionIO.h"
#include "Materials/MaterialExpressionMaterialAttributes.h"
#include "Materials/MaterialExpressionIO.h"
#include "Materials/MaterialExpressionConstant.h"
#include "Materials/MaterialExpressionScalarParameter.h"
#include "ObjectTools.h"
#include "NativeAssetRenameTestSupport.h"
#include "Misc/UnifiedError.h"
#include "NativePackageUnloadTestSupport.h"
#include "MaterialFunctionTestSupport.h"
#include <gtest/gtest.h>

TEST(FMaterialFunctionStorageTests, FunctionPersistsOnlyOwnedExpressionsAndAppliesIndependentCopies)
{
	using namespace Durin;
	const auto Root = Testing::CreateTestFixtureDirectory("OwnedFunctionExpressions");
	const std::array Mounts{FMountPoint{.VirtualRoot = "/OwnedFunctions/", .Owner = EMountOwner::Test,
		.Root = Root, .bAutoScan = true, .bContentWritable = true}};
	Testing::FScopedMountRegistryFixture Registry(Mounts);
	ASSERT_TRUE(Registry.IsValid()); ASSERT_TRUE(RefreshAssetRegistry());
	FPackagePath Path; ASSERT_TRUE(FPackagePath::TryCreate("/OwnedFunctions/Function", Path));
	DMaterialFunction* Function = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Function));
	TStrongObjectPtr<DObject> Working(NewObject<DObject>());
	auto* Constant = NewObject<DMaterialExpressionVector2Constant>(Working.Get(), "Constant");
	auto* Output = NewObject<DMaterialExpressionFunctionOutput>(Working.Get(), "Output");
	Constant->Id = {1, 2, 3, 1}; Constant->Value = {.2, .4};
	Output->Id = {1, 2, 3, 2};
	Output->Port = {.Id = {4, 5, 6, 7}, .Type = EMaterialProgramValueType::Float2, .Name = "Value"};
	Output->Source = {Constant};
	auto Parameter = Testing::MakeGraphExpression<DMaterialExpressionScalarParameter>();
	Parameter->Metadata = {.Id = FGuid::NewGuid(), .Name = "Scale"};
	Parameter->DefaultValue = .75f;
	const std::array<DMaterialExpression*, 3> Expressions{Constant, Output, Parameter.Get()};
	ASSERT_TRUE(Function->SetFunctionExpressions(Expressions));
	Constant->Value.x = .9;
	const auto* Owned = Cast<DMaterialExpressionVector2Constant>(Function->GetExpressionCollection().Expressions[0].Get());
	ASSERT_NE(Owned, nullptr); EXPECT_EQ(Owned->Value.x, .2);
	ASSERT_TRUE(Function->SetFunctionPresentation({.Nodes = {{Constant->Id, 30, 40, "Retained value"}}}));
	auto Saved = SavePackageDetailed(Function->GetPackage());
	ASSERT_TRUE(Saved) << (Saved.Error ? Saved.Error->ToString() : std::string{});
	ASSERT_TRUE(UnloadPackage(Path)); CollectGarbage(Durin::EObjectFlags::Standalone); Function = nullptr;
	{
		auto LoadedValue = LoadObject<DMaterialFunction>(Testing::MakePackageLeafAssetObjectPathForTests(Path), Durin::EObjectLoadFlags::NoWarn);
		Function = LoadedValue;
		ASSERT_TRUE(LoadedValue);
	}
	ASSERT_EQ(Function->GetExpressionCollection().Expressions.size(), 3u);
	const auto Layout = Function->GetFunctionPresentation();
	ASSERT_EQ(Layout.Nodes.size(), 1u);
	EXPECT_EQ(Layout.Nodes.front().DisplayName, "Retained value");
	Owned = Cast<DMaterialExpressionVector2Constant>(Function->GetExpressionCollection().Expressions[0].Get());
	ASSERT_NE(Owned, nullptr);
	EXPECT_EQ(Owned->Value, FVector2(.2, .4));
	TStrongObjectPtr<DMaterialFunction> Duplicate(Cast<DMaterialFunction>(DuplicateObject(Function, Durin::GetTransientPackage(), "IndependentFunction").value()));
	ASSERT_TRUE(Duplicate);
	EXPECT_NE(Duplicate->GetExpressionCollection().Expressions[0].Get(), Function->GetExpressionCollection().Expressions[0].Get());
	EXPECT_EQ(Duplicate->GetFunctionSignature(), Function->GetFunctionSignature());
	EXPECT_EQ(Duplicate->GetFunctionPresentation().Nodes, Function->GetFunctionPresentation().Nodes);
	const auto& OriginalExpressions = Function->GetExpressionCollection().Expressions;
	const auto& DuplicateExpressions = Duplicate->GetExpressionCollection().Expressions;
	const auto CheckOutput = [&](const auto& Nodes) {
		const auto* Scale = Cast<DMaterialExpressionScalarParameter>(Nodes[2].Get());
		ASSERT_TRUE(Scale);
		EXPECT_EQ(Scale->GetParameterValue().value(), Parameter->GetParameterValue().value());
		const auto* OutputNode = Cast<DMaterialExpressionFunctionOutput>(Nodes[1].Get());
		ASSERT_TRUE(OutputNode);
		EXPECT_EQ(OutputNode->Source.Expression.Get(), Nodes[0].Get());
	};
	ASSERT_NO_FATAL_FAILURE(CheckOutput(OriginalExpressions));
	ASSERT_NO_FATAL_FAILURE(CheckOutput(DuplicateExpressions));
	ASSERT_TRUE(UnloadPackage(Path)); CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialFunctionStorageTests, GraphLoadValidationOwnsCompleteFunctionDiagnostics)
{
	using namespace Durin;
	TStrongObjectPtr<DMaterialFunction> Function(NewObject<DMaterialFunction>());
	auto* Output = Function->FindOutputTerminal(Function->GetFunctionSignature().Outputs.front().Id);
	ASSERT_NE(Output, nullptr);
	const auto Before = Output->Port.Id;
	Output->Port.Id = {};
	const auto Result = Function->ValidateLoadedObjectGraph({});
	ASSERT_FALSE(Result);
	EXPECT_EQ(Result.error().ObjectPath, Function->GetObjectPath());
	const auto Cause = std::dynamic_pointer_cast<const FMaterialObjectValidationCause>(Result.error().Cause);
	ASSERT_TRUE(Cause);
	ASSERT_FALSE(Cause->Diagnostics.empty());
	const auto Diagnostics = Cause->Diagnostics;
	Output->Port.Id = Before;
	ASSERT_TRUE(Function->ValidateLoadedObjectGraph({}));
	EXPECT_EQ(Cause->Diagnostics, Diagnostics);
}

TEST(FMaterialFunctionStorageTests, NestedCallerKeepsSelectedOutputAfterCalleeReorder)
{
	using namespace Durin;
	Testing::FNestedSurfaceFixture Fixture;
	ASSERT_NO_FATAL_FAILURE(Fixture.Initialize());
	auto* Callee = LoadObject<DMaterialFunction>(Testing::MakePackageLeafAssetObjectPathForTests(Fixture.BasePath));
	ASSERT_TRUE(Callee);
	// Only the callee is resident when its new output takes the saved call's slot zero.
	auto Earlier = Testing::MakeGraphExpression<DMaterialExpressionFunctionOutput>();
	Earlier->Port = Callee->GetFunctionSignature().Outputs.front();
	const auto OriginalOutput = Earlier->Port.Id;
	Earlier->Port.Id = FGuid::NewGuid();
	Earlier->Port.Name = "Earlier";
	Earlier->Port.DisplayOrder = -1;
	auto Empty = Testing::MakeGraphExpression<DMaterialExpressionMakeMaterialAttributes>();
	Earlier->Source = {Empty.Get()};
	std::vector<DMaterialExpression*> Body;
	for (const auto& Expression : Callee->GetExpressionCollection().Expressions)
		Body.push_back(Expression.Get());
	Body.push_back(Empty.Get());
	Body.push_back(Earlier.Get());
	ASSERT_TRUE(Callee->SetFunctionExpressions(Body));
	ASSERT_TRUE(SavePackage(Callee->GetPackage()));

	auto* Caller = LoadObject<DMaterialFunction>(Testing::MakePackageLeafAssetObjectPathForTests(Fixture.SurfacePath));
	ASSERT_TRUE(Caller);
	const auto Calls = Testing::GetFunctionCalls(*Caller);
	ASSERT_EQ(Calls.size(), 1u);
	bool bFoundLink = false;
	for (const auto& Expression : Caller->GetExpressionCollection().Expressions)
		VisitStoredMaterialInputs(*Expression, [&](const FMaterialExpressionInput& Input) {
			if (Input.Expression.Get() != Calls.front()) return;
			bFoundLink = true;
			EXPECT_EQ(Input.GetOutputId(), OriginalOutput);
		});
	EXPECT_TRUE(bFoundLink);
	ASSERT_NO_FATAL_FAILURE(Fixture.Unload());
}

TEST(FMaterialFunctionStorageTests, RenamePreservesTheCallAndDeletionHonorsReferences)
{
	using namespace Durin;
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
	const auto SurfaceInput = Wrapper->GetFunctionSignature().Inputs.front();
	ASSERT_TRUE(Testing::SetSurfaceCall(*Wrapper, Leaf));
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
	ASSERT_TRUE(Testing::RenamePackageLeafAssetForTesting(LeafPath, MovedPath));
	ASSERT_EQ(Wrapper->GetFunctionDependencies().size(), 1u);
	EXPECT_EQ(Wrapper->GetFunctionDependencies().front().Get(), Leaf);
	ASSERT_TRUE(Testing::SetSurfacePassThrough(*Wrapper, SurfaceInput));
	ASSERT_TRUE(SavePackage(Wrapper->GetPackage()));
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
	CollectGarbage(Durin::EObjectFlags::Standalone);
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(WrapperPath));
	CollectGarbage(Durin::EObjectFlags::Standalone);
}
