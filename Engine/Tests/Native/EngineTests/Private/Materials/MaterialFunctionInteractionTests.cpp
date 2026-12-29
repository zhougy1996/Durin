#include "MaterialGraph.h"
#include "Editor/EditorTransactionTestSupport.h"
#include "Materials/MaterialExpression.h"
#include "Materials/MaterialExpressionFunctionIO.h"
#include "Materials/MaterialExpressionFunctionCall.h"
#include "TypedMaterialGraphTestFixture.h"
#include "MaterialFunctionPreview.h"

TEST(FMaterialFunctionInteractionTests, PreviewInvalidationTracksTransitiveEditsAndExplicitRequests)
{
	using namespace Durin;
	using namespace Durin::MaterialEditor;
	TStrongObjectPtr<DMaterialFunction> Leaf(NewObject<DMaterialFunction>());
	TStrongObjectPtr<DMaterialFunction> Wrapper(NewObject<DMaterialFunction>());
	TStrongObjectPtr<DMaterialFunction> Root(NewObject<DMaterialFunction>());
	TStrongObjectPtr<DMaterialFunction> Other(NewObject<DMaterialFunction>());
	ASSERT_TRUE(DMaterialGraph::Create(*Wrapper)->InsertFunctionCall(*Leaf, 0, 100, false));
	ASSERT_TRUE(DMaterialGraph::Create(*Root)->InsertFunctionCall(*Wrapper, 0, 100, false));
	FMaterialFunctionPreviewInvalidation First, Second;
	First.SetFunction(Root.Get());
	Second.SetFunction(Root.Get());
	EXPECT_TRUE(First.ConsumeRefreshRequest());
	EXPECT_TRUE(Second.ConsumeRefreshRequest());
	EXPECT_FALSE(First.ConsumeRefreshRequest());
	auto Presentation = Leaf->GetFunctionPresentation();
	Presentation.Nodes.push_back({Leaf->GetExpressionCollection().Expressions.front()->Id, 55, 44});
	ASSERT_TRUE(Leaf->SetFunctionPresentation(Presentation));
	EXPECT_FALSE(First.ConsumeRefreshRequest());
	TStrongObjectPtr<DMaterialGraph> OtherGraph(DMaterialGraph::Create(*Other));
	auto* OtherOutput = Testing::FindFunctionTerminal<DMaterialExpressionFunctionOutput>(*OtherGraph, Other->GetFunctionSignature().Outputs.front().Id);
	ASSERT_TRUE(OtherOutput);
	ASSERT_TRUE(OtherOutput->OnRenameNode("Unrelated edit", false));
	EXPECT_FALSE(First.ConsumeRefreshRequest());

	Tests::FTestEditorTransactorOwner Transactions;
	TStrongObjectPtr<DMaterialGraph> LeafGraph(DMaterialGraph::Create(*Leaf));
	auto* LeafOutput = Testing::FindFunctionTerminal<DMaterialExpressionFunctionOutput>(*LeafGraph, Leaf->GetFunctionSignature().Outputs.front().Id);
	ASSERT_TRUE(LeafOutput);
	ASSERT_TRUE(LeafOutput->OnRenameNode("Transitive edit"));
	EXPECT_TRUE(First.ConsumeRefreshRequest());
	EXPECT_TRUE(Second.ConsumeRefreshRequest());
	EXPECT_FALSE(First.ConsumeRefreshRequest());
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_TRUE(First.ConsumeRefreshRequest());
	ASSERT_TRUE(Transactions->Redo());
	EXPECT_TRUE(First.ConsumeRefreshRequest());
	First.RequestRefresh();
	First.RequestRefresh();
	EXPECT_TRUE(First.ConsumeRefreshRequest());
	EXPECT_FALSE(First.ConsumeRefreshRequest());
	First.SetFunction(Other.Get());
	EXPECT_TRUE(First.ConsumeRefreshRequest());
	First.SetFunction(Other.Get());
	EXPECT_FALSE(First.ConsumeRefreshRequest());
	ASSERT_TRUE(LeafOutput->OnRenameNode("Former dependency", false));
	EXPECT_FALSE(First.ConsumeRefreshRequest());
	EXPECT_TRUE(Second.ConsumeRefreshRequest());
	Transactions->Reset();
}
