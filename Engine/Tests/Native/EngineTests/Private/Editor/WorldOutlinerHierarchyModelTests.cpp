#include "Panels/WorldOutlinerHierarchyModel.h"

#include <gtest/gtest.h>

namespace
{
	using namespace Durin;
	using namespace Durin::LevelEditor;

	using FNodeKey = FGuid;

	auto MakeInput(FNodeKey Key, FNodeKey Parent, std::string Name, std::string Type = {}) -> FWorldOutlinerHierarchyModel::FInput
	{
		return {
			.Key = Key,
			.ParentKey = Parent,
			.Name = std::move(Name),
			.TypeLabel = std::move(Type)};
	}

	auto FindNode(const FWorldOutlinerHierarchyModel& Model, const FWorldOutlinerHierarchyModel::FKey& Key) -> const FWorldOutlinerHierarchyModel::FNode*
	{
		for (const auto& Node : Model.GetNodes())
			if (Node->Key == Key) return Node.get();
		return nullptr;
	}
} // namespace

TEST(WorldOutlinerHierarchyModelTests, BuildsSortedRootsAndNestedRows)
{
	FNodeKey Root{1, 0, 0, 0};
	FNodeKey Child{2, 0, 0, 0};
	FNodeKey OtherRoot{3, 0, 0, 0};
	FWorldOutlinerHierarchyModel Model;
	const std::array Inputs{
		MakeInput(Child, Root, "Child", "Mesh Component"),
		MakeInput(OtherRoot, {}, "Other Root", "Camera"),
		MakeInput(Root, {}, "Root", "Actor")};
	Model.Rebuild(Inputs);

	ASSERT_EQ(Model.GetRootNodeIndices().size(), 2);
	const auto* RootNode = FindNode(Model, Root);
	const auto* ChildNode = FindNode(Model, Child);
	const auto* OtherRootNode = FindNode(Model, OtherRoot);
	ASSERT_NE(RootNode, nullptr);
	ASSERT_NE(ChildNode, nullptr);
	ASSERT_NE(OtherRootNode, nullptr);
	ASSERT_EQ(RootNode->Children.size(), 1);
	EXPECT_EQ(RootNode->Children.front(), Model.FindIndex(Child));
	EXPECT_EQ(Model.GetRootNodeIndices()[0], Model.FindIndex(OtherRoot));
	EXPECT_EQ(Model.GetRootNodeIndices()[1], Model.FindIndex(Root));
}

TEST(WorldOutlinerHierarchyModelTests, BreaksCyclesAndKeepsEveryNodeReachable)
{
	FNodeKey A{1, 0, 0, 0};
	FNodeKey B{2, 0, 0, 0};
	FNodeKey C{3, 0, 0, 0};
	FWorldOutlinerHierarchyModel Model;
	const std::array Inputs{
		MakeInput(A, C, "A"),
		MakeInput(B, A, "B"),
		MakeInput(C, B, "C")};
	Model.Rebuild(Inputs);

	ASSERT_EQ(Model.GetRootNodeIndices().size(), 1);
	const auto& Nodes = Model.GetNodes();
	ASSERT_EQ(Nodes.size(), 3);
	EXPECT_EQ(Model.GetRootNodeIndices().front(), 1u);
	EXPECT_EQ(Nodes[1]->Parent, FWorldOutlinerHierarchyModel::InvalidNodeIndex);
	EXPECT_EQ(Nodes[2]->Parent, 1u);
	EXPECT_EQ(Nodes[0]->Parent, 2u);
}

TEST(WorldOutlinerHierarchyModelTests, KeepsFilterAncestorsVisible)
{
	FNodeKey Root{1, 0, 0, 0};
	FNodeKey Branch{2, 0, 0, 0};
	FNodeKey Leaf{3, 0, 0, 0};
	FNodeKey Sibling{4, 0, 0, 0};
	FWorldOutlinerHierarchyModel Model;
	const std::array Inputs{
		MakeInput(Root, {}, "Root"),
		MakeInput(Branch, Root, "Branch"),
		MakeInput(Leaf, Branch, "Leaf", "Target Type"),
		MakeInput(Sibling, Root, "Sibling")};
	Model.Rebuild(Inputs);

	Model.SetFilter("target");
	const auto* RootNode = FindNode(Model, Root);
	const auto* BranchNode = FindNode(Model, Branch);
	const auto* LeafNode = FindNode(Model, Leaf);
	const auto* SiblingNode = FindNode(Model, Sibling);
	ASSERT_NE(RootNode, nullptr);
	ASSERT_NE(BranchNode, nullptr);
	ASSERT_NE(LeafNode, nullptr);
	ASSERT_NE(SiblingNode, nullptr);
	EXPECT_TRUE(Model.IsNodeVisible(Model.FindIndex(Root)));
	EXPECT_TRUE(Model.IsNodeVisible(Model.FindIndex(Branch)));
	EXPECT_TRUE(Model.IsNodeVisible(Model.FindIndex(Leaf)));
	EXPECT_FALSE(Model.IsNodeVisible(Model.FindIndex(Sibling)));
}

TEST(WorldOutlinerHierarchyModelTests, DropsDeletedNodesOnRebuild)
{
	FNodeKey Root{1, 0, 0, 0};
	FNodeKey Deleted{2, 0, 0, 0};
	FWorldOutlinerHierarchyModel Model;
	const std::array InitialInputs{MakeInput(Root, {}, "Root"), MakeInput(Deleted, Root, "Deleted")};
	Model.Rebuild(InitialInputs);
	EXPECT_TRUE(Model.Contains(Deleted));

	const std::array ReducedInputs{MakeInput(Root, {}, "Root")};
	Model.Rebuild(ReducedInputs);
	EXPECT_FALSE(Model.Contains(Deleted));
}
