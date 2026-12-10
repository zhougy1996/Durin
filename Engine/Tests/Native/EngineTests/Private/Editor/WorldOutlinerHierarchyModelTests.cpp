#include "Panels/WorldOutlinerHierarchyModel.h"

#include <gtest/gtest.h>

namespace
{
	using namespace Durin;
	using namespace Durin::LevelEditor;

	struct FNodeKey
	{
		int Value = 0;
	};

	auto MakeInput(FNodeKey& Key, FNodeKey* Parent, std::string Name, std::string Type = {}) -> FWorldOutlinerHierarchyModel::FInput
	{
		return {
			.Key = &Key,
			.ParentKey = Parent,
			.Name = std::move(Name),
			.TypeLabel = std::move(Type)};
	}

	auto FindNode(const FWorldOutlinerHierarchyModel& Model, const void* Key) -> const FWorldOutlinerHierarchyModel::FNode*
	{
		for (const auto& Node : Model.GetNodes())
			if (Node.Key == FWorldOutlinerHierarchyModel::FKey(Key)) return &Node;
		return nullptr;
	}
} // namespace

TEST(WorldOutlinerHierarchyModelTests, BuildsSortedRootsAndNestedTraversal)
{
	FNodeKey Root{1};
	FNodeKey Child{2};
	FNodeKey OtherRoot{3};
	FWorldOutlinerHierarchyModel Model;
	const std::array Inputs{
		MakeInput(Child, &Root, "Child", "Mesh Component"),
		MakeInput(OtherRoot, nullptr, "Other Root", "Camera"),
		MakeInput(Root, nullptr, "Root", "Actor")};
	Model.Rebuild(Inputs);

	ASSERT_EQ(Model.GetRootNodeIndices().size(), 2);
	const auto* RootNode = FindNode(Model, &Root);
	const auto* ChildNode = FindNode(Model, &Child);
	const auto* OtherRootNode = FindNode(Model, &OtherRoot);
	ASSERT_NE(RootNode, nullptr);
	ASSERT_NE(ChildNode, nullptr);
	ASSERT_NE(OtherRootNode, nullptr);
	EXPECT_EQ(RootNode->Children.size(), 1);
	EXPECT_EQ(RootNode->Children.front(), static_cast<uint32>(ChildNode - Model.GetNodes().data()));
	EXPECT_EQ(RootNode->Depth, 0);
	EXPECT_EQ(ChildNode->Depth, 1);
	EXPECT_EQ(OtherRootNode->Depth, 0);
	EXPECT_TRUE(Model.IsDescendantOf(&Child, &Root));
	EXPECT_FALSE(Model.IsDescendantOf(&Root, &Root));
	EXPECT_FALSE(Model.IsDescendantOf(&Root, &OtherRoot));
	EXPECT_EQ(Model.GetDepth(&Child), 1);
}

TEST(WorldOutlinerHierarchyModelTests, BreaksCyclesAndKeepsEveryNodeReachable)
{
	FNodeKey A{1};
	FNodeKey B{2};
	FNodeKey C{3};
	FWorldOutlinerHierarchyModel Model;
	const std::array Inputs{
		MakeInput(A, &C, "A"),
		MakeInput(B, &A, "B"),
		MakeInput(C, &B, "C")};
	Model.Rebuild(Inputs);

	ASSERT_EQ(Model.GetRootNodeIndices().size(), 1);
	EXPECT_EQ(Model.GetNodes().size(), 3);
	EXPECT_EQ(Model.GetRootNodeIndices().front(), static_cast<uint32>(1));
	EXPECT_TRUE(Model.IsDescendantOf(&A, &B));
	EXPECT_TRUE(Model.IsDescendantOf(&C, &B));
	EXPECT_FALSE(Model.IsDescendantOf(&A, &A));
}

TEST(WorldOutlinerHierarchyModelTests, KeepsFilterAncestorsVisible)
{
	FNodeKey Root{1};
	FNodeKey Branch{2};
	FNodeKey Leaf{3};
	FNodeKey Sibling{4};
	FWorldOutlinerHierarchyModel Model;
	const std::array Inputs{
		MakeInput(Root, nullptr, "Root"),
		MakeInput(Branch, &Root, "Branch"),
		MakeInput(Leaf, &Branch, "Leaf", "Target Type"),
		MakeInput(Sibling, &Root, "Sibling")};
	Model.Rebuild(Inputs);

	Model.SetFilter("target");
	const auto* RootNode = FindNode(Model, &Root);
	const auto* BranchNode = FindNode(Model, &Branch);
	const auto* LeafNode = FindNode(Model, &Leaf);
	const auto* SiblingNode = FindNode(Model, &Sibling);
	ASSERT_NE(RootNode, nullptr);
	ASSERT_NE(BranchNode, nullptr);
	ASSERT_NE(LeafNode, nullptr);
	ASSERT_NE(SiblingNode, nullptr);
	EXPECT_TRUE(Model.IsNodeVisible(static_cast<uint32>(RootNode - Model.GetNodes().data())));
	EXPECT_TRUE(Model.IsNodeVisible(static_cast<uint32>(BranchNode - Model.GetNodes().data())));
	EXPECT_TRUE(Model.IsNodeVisible(static_cast<uint32>(LeafNode - Model.GetNodes().data())));
	EXPECT_FALSE(Model.IsNodeVisible(static_cast<uint32>(SiblingNode - Model.GetNodes().data())));
}

TEST(WorldOutlinerHierarchyModelTests, DropsDeletedNodesOnRebuild)
{
	FNodeKey Root{1};
	FNodeKey Deleted{2};
	FWorldOutlinerHierarchyModel Model;
	const std::array InitialInputs{MakeInput(Root, nullptr, "Root"), MakeInput(Deleted, &Root, "Deleted")};
	Model.Rebuild(InitialInputs);
	EXPECT_TRUE(Model.Contains(&Deleted));

	const std::array ReducedInputs{MakeInput(Root, nullptr, "Root")};
	Model.Rebuild(ReducedInputs);
	EXPECT_FALSE(Model.Contains(&Deleted));
	EXPECT_EQ(Model.GetDepth(&Deleted), 0);
}

TEST(WorldOutlinerHierarchyModelTests, ProjectsNestedFoldersAndKeepsSearchAncestorsVisible)
{
	const FGuid Folder{1, 0, 0, 0};
	const FGuid Nested{2, 0, 0, 0};
	const FGuid Empty{3, 0, 0, 0};
	FNodeKey Actor;
	FNodeKey Child;
	FWorldOutlinerHierarchyModel Model;
	const std::array<FWorldOutlinerHierarchyModel::FInput, 5> Inputs{{
		{.Key = Folder, .Name = "Lighting", .TypeLabel = "Folder"},
		{.Key = Nested, .ParentKey = Folder, .Name = "Exterior", .TypeLabel = "Folder"},
		{.Key = Empty, .Name = "Empty", .TypeLabel = "Folder"},
		{.Key = &Actor, .ParentKey = Nested, .Name = "Lamp"},
		MakeInput(Child, &Actor, "Socket")}};
	Model.Rebuild(Inputs);

	ASSERT_EQ(Model.GetRootNodeIndices().size(), 2u);
	EXPECT_TRUE(Model.Contains(Empty));
	EXPECT_EQ(Model.GetDepth(&Actor), 2u);
	EXPECT_EQ(Model.GetDepth(&Child), 3u);
	Model.SetFilter("socket");
	for (const uint32 RootIndex : Model.GetRootNodeIndices())
		EXPECT_EQ(Model.IsNodeVisible(RootIndex), Model.GetNodes()[RootIndex].Key == FWorldOutlinerHierarchyModel::FKey(Folder));
}

TEST(WorldOutlinerHierarchyModelTests, ReopeningLevelAfterCollapseAllKeepsDescendantsCollapsed)
{
	const FGuid Folder{1, 0, 0, 0};
	FNodeKey Actor;
	FNodeKey Child;
	FWorldOutlinerHierarchyModel Model;
	const auto& LevelRoot = FWorldOutlinerHierarchyModel::LevelRootKey;
	const std::array<FWorldOutlinerHierarchyModel::FInput, 3> Inputs{{
		{.Key = Folder, .Name = "Lighting", .TypeLabel = "Folder"},
		{.Key = &Actor, .ParentKey = Folder, .Name = "Lamp"},
		MakeInput(Child, &Actor, "Socket")}};
	Model.Rebuild(Inputs);
	EXPECT_TRUE(Model.IsExpanded(LevelRoot));
	EXPECT_TRUE(Model.IsExpanded(Folder));
	EXPECT_FALSE(Model.IsExpanded(&Actor));

	Model.SetAllExpanded(true);
	EXPECT_TRUE(Model.IsExpanded(&Actor));
	Model.SetAllExpanded(false);
	EXPECT_FALSE(Model.IsExpanded(LevelRoot));
	Model.SetExpanded(LevelRoot, true);
	EXPECT_FALSE(Model.IsExpanded(Folder));
	Model.SetExpanded(Folder, true);
	EXPECT_FALSE(Model.IsExpanded(&Actor));
}

TEST(WorldOutlinerHierarchyModelTests, ClearingSearchRestoresExpansionEvenAfterRebuild)
{
	const FGuid Folder{1, 0, 0, 0};
	FNodeKey Actor;
	FWorldOutlinerHierarchyModel Model;
	const auto& LevelRoot = FWorldOutlinerHierarchyModel::LevelRootKey;
	const std::array<FWorldOutlinerHierarchyModel::FInput, 2> Inputs{{
		{.Key = Folder, .Name = "Lighting", .TypeLabel = "Folder"},
		{.Key = &Actor, .ParentKey = Folder, .Name = "Lamp"}}};
	Model.Rebuild(Inputs);
	Model.SetExpanded(LevelRoot, false);
	Model.SetExpanded(Folder, false);
	Model.SetExpanded(&Actor, true);

	Model.SetFilter("lamp");
	EXPECT_TRUE(Model.IsExpanded(LevelRoot));
	EXPECT_TRUE(Model.IsExpanded(Folder));
	Model.Rebuild(Inputs);
	Model.SetFilter("lamp");
	EXPECT_TRUE(Model.IsExpanded(LevelRoot));
	EXPECT_TRUE(Model.IsExpanded(Folder));

	Model.SetFilter({});
	EXPECT_FALSE(Model.IsExpanded(LevelRoot));
	EXPECT_FALSE(Model.IsExpanded(Folder));
	EXPECT_TRUE(Model.IsExpanded(&Actor));
	Model.Reset();
	EXPECT_TRUE(Model.IsExpanded(LevelRoot));
	EXPECT_TRUE(Model.IsExpanded(Folder));
	EXPECT_FALSE(Model.IsExpanded(&Actor));
}
