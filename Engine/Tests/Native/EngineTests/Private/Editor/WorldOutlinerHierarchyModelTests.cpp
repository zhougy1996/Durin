#include "Panels/WorldOutlinerHierarchyModel.h"

#include <gtest/gtest.h>

namespace
{
	using namespace Durin;
	using namespace Durin::LevelEditor;

	using FNodeKey = uint64;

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
			if (Node.Key == Key) return &Node;
		return nullptr;
	}
} // namespace

TEST(WorldOutlinerHierarchyModelTests, BuildsSortedRootsAndNestedRows)
{
	FNodeKey Root{1};
	FNodeKey Child{2};
	FNodeKey OtherRoot{3};
	FWorldOutlinerHierarchyModel Model;
	const std::array Inputs{
		MakeInput(Child, Root, "Child", "Mesh Component"),
		MakeInput(OtherRoot, 0, "Other Root", "Camera"),
		MakeInput(Root, 0, "Root", "Actor")};
	Model.Rebuild(Inputs);

	ASSERT_EQ(Model.GetRootNodeIndices().size(), 2);
	const auto* RootNode = FindNode(Model, Root);
	const auto* ChildNode = FindNode(Model, Child);
	const auto* OtherRootNode = FindNode(Model, OtherRoot);
	ASSERT_NE(RootNode, nullptr);
	ASSERT_NE(ChildNode, nullptr);
	ASSERT_NE(OtherRootNode, nullptr);
	ASSERT_EQ(RootNode->Children.size(), 1);
	EXPECT_EQ(RootNode->Children.front(), static_cast<uint32>(ChildNode - Model.GetNodes().data()));
	EXPECT_EQ(Model.GetRootNodeIndices()[0], static_cast<uint32>(OtherRootNode - Model.GetNodes().data()));
	EXPECT_EQ(Model.GetRootNodeIndices()[1], static_cast<uint32>(RootNode - Model.GetNodes().data()));
}

TEST(WorldOutlinerHierarchyModelTests, DuplicateLabelsKeepIdentityOrderAcrossMovesAndDeletion)
{
	FWorldOutlinerHierarchyModel Model;
	const FNodeKey First = 1, Second = 2, Child = 3;
	Model.Rebuild(std::array{MakeInput(Second, 0, "Twin"), MakeInput(Child, First, "Needle"), MakeInput(First, 0, "Twin")});
	Model.SetExpanded(First, true);
	const auto CheckOrder = [&] {
		const auto& Roots = Model.GetRootNodeIndices();
		ASSERT_EQ(Roots.size(), 2u);
		EXPECT_EQ(Roots[0], Model.FindIndex(First));
		EXPECT_EQ(Roots[1], Model.FindIndex(Second));
	};
	CheckOrder();
	Model.SetFilter("needle");
	EXPECT_TRUE(Model.IsNodeVisible(Model.FindIndex(First)));
	EXPECT_FALSE(Model.IsNodeVisible(Model.FindIndex(Second)));
	ASSERT_TRUE(Model.ApplyChanges({}, std::array{MakeInput(Child, Second, "Needle")}));
	CheckOrder();
	EXPECT_FALSE(Model.IsNodeVisible(Model.FindIndex(First)));
	EXPECT_TRUE(Model.IsNodeVisible(Model.FindIndex(Second)));
	ASSERT_TRUE(Model.ApplyChanges(std::array{FWorldOutlinerHierarchyModel::FKey{Child}}, {}));
	EXPECT_FALSE(Model.IsNodeVisible(Model.FindIndex(Second)));
	EXPECT_TRUE(Model.GetFilterBranches().empty());
	Model.SetFilter({});
	CheckOrder();
	EXPECT_TRUE(Model.IsExpanded(First));
	EXPECT_FALSE(Model.IsExpanded(Second));
}

TEST(WorldOutlinerHierarchyModelTests, BreaksCyclesAndKeepsEveryNodeReachable)
{
	FNodeKey A{1};
	FNodeKey B{2};
	FNodeKey C{3};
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
	EXPECT_EQ(Nodes[1].Parent, FWorldOutlinerHierarchyModel::InvalidNodeIndex);
	EXPECT_EQ(Nodes[2].Parent, 1u);
	EXPECT_EQ(Nodes[0].Parent, 2u);
}

TEST(WorldOutlinerHierarchyModelTests, KeepsFilterAncestorsVisible)
{
	FNodeKey Root{1};
	FNodeKey Branch{2};
	FNodeKey Leaf{3};
	FNodeKey Sibling{4};
	FWorldOutlinerHierarchyModel Model;
	const std::array Inputs{
		MakeInput(Root, 0, "Root"),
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
	const std::array InitialInputs{MakeInput(Root, 0, "Root"), MakeInput(Deleted, Root, "Deleted")};
	Model.Rebuild(InitialInputs);
	EXPECT_TRUE(Model.Contains(Deleted));

	const std::array ReducedInputs{MakeInput(Root, 0, "Root")};
	Model.Rebuild(ReducedInputs);
	EXPECT_FALSE(Model.Contains(Deleted));
}

TEST(WorldOutlinerHierarchyModelTests, ProjectsNestedFoldersAndKeepsSearchAncestorsVisible)
{
	const FGuid Folder{1, 0, 0, 0};
	const FGuid Nested{2, 0, 0, 0};
	const FGuid Empty{3, 0, 0, 0};
	FNodeKey Actor{1};
	FNodeKey Child{2};
	FWorldOutlinerHierarchyModel Model;
	const std::array<FWorldOutlinerHierarchyModel::FInput, 5> Inputs{{
		{.Key = Folder, .Name = "Lighting", .TypeLabel = "Folder"},
		{.Key = Nested, .ParentKey = Folder, .Name = "Exterior", .TypeLabel = "Folder"},
		{.Key = Empty, .Name = "Empty", .TypeLabel = "Folder"},
		{.Key = Actor, .ParentKey = Nested, .Name = "Lamp"},
		MakeInput(Child, Actor, "Socket")}};
	Model.Rebuild(Inputs);

	ASSERT_EQ(Model.GetRootNodeIndices().size(), 2u);
	EXPECT_TRUE(Model.Contains(Empty));
	const auto* FolderNode = FindNode(Model, Folder);
	const auto* NestedNode = FindNode(Model, Nested);
	const auto* ActorNode = FindNode(Model, Actor);
	const auto* ChildNode = FindNode(Model, Child);
	ASSERT_TRUE(FolderNode && NestedNode && ActorNode && ChildNode);
	const auto* Nodes = Model.GetNodes().data();
	EXPECT_EQ(NestedNode->Parent, static_cast<uint32>(FolderNode - Nodes));
	EXPECT_EQ(ActorNode->Parent, static_cast<uint32>(NestedNode - Nodes));
	EXPECT_EQ(ChildNode->Parent, static_cast<uint32>(ActorNode - Nodes));
	Model.SetFilter("socket");
	for (const uint32 RootIndex : Model.GetRootNodeIndices())
		EXPECT_EQ(Model.IsNodeVisible(RootIndex), Model.GetNodes()[RootIndex].Key == FWorldOutlinerHierarchyModel::FKey(Folder));
}

TEST(WorldOutlinerHierarchyModelTests, ReopeningLevelAfterCollapseAllKeepsDescendantsCollapsed)
{
	const FGuid Folder{1, 0, 0, 0};
	FNodeKey Actor{1};
	FNodeKey Child{2};
	FWorldOutlinerHierarchyModel Model;
	const auto& LevelRoot = FWorldOutlinerHierarchyModel::LevelRootKey;
	const std::array<FWorldOutlinerHierarchyModel::FInput, 3> Inputs{{
		{.Key = Folder, .Name = "Lighting", .TypeLabel = "Folder"},
		{.Key = Actor, .ParentKey = Folder, .Name = "Lamp"},
		MakeInput(Child, Actor, "Socket")}};
	Model.Rebuild(Inputs);
	EXPECT_TRUE(Model.IsExpanded(LevelRoot));
	EXPECT_TRUE(Model.IsExpanded(Folder));
	EXPECT_FALSE(Model.IsExpanded(Actor));

	Model.SetAllExpanded(true);
	EXPECT_TRUE(Model.IsExpanded(Actor));
	Model.SetAllExpanded(false);
	EXPECT_FALSE(Model.IsExpanded(LevelRoot));
	Model.SetExpanded(LevelRoot, true);
	EXPECT_FALSE(Model.IsExpanded(Folder));
	Model.SetExpanded(Folder, true);
	EXPECT_FALSE(Model.IsExpanded(Actor));
}

TEST(WorldOutlinerHierarchyModelTests, IncrementalRowsMatchRebuildAfterMovesCompactionAndRename)
{
	FWorldOutlinerHierarchyModel Model;
	Model.Rebuild(std::array{MakeInput(1, 0, "A"), MakeInput(2, 0, "B"), MakeInput(3, 2, "C"), MakeInput(4, 0, "D")});
	Model.SetExpanded(uint64{2}, true);
	Model.SetFilter("match");
	const std::array<FWorldOutlinerHierarchyModel::FKey, 1> Removed{uint64{1}};
	const std::array Changed{MakeInput(3, 5, "Match"), MakeInput(5, 2, "New"), MakeInput(4, 0, "B")};
	ASSERT_TRUE(Model.ApplyChanges(Removed, Changed));
	ASSERT_EQ(Model.GetRootNodeIndices().size(), 2u);
	EXPECT_FALSE(Model.Contains(uint64{1}));
	EXPECT_EQ(Model.GetNodes()[Model.GetRootNodeIndices()[0]].Key, FWorldOutlinerHierarchyModel::FKey(uint64{2}));
	EXPECT_EQ(Model.GetNodes()[Model.GetRootNodeIndices()[1]].Key, FWorldOutlinerHierarchyModel::FKey(uint64{4}));
	auto Index = Model.GetRootNodeIndices().front();
	for (uint64 Id : {2, 5, 3})
	{
		const auto& Node = Model.GetNodes()[Index];
		EXPECT_EQ(Node.Key, FWorldOutlinerHierarchyModel::FKey(Id));
		EXPECT_TRUE(Model.IsNodeVisible(Index));
		if (Id == 3) break;
		ASSERT_EQ(Node.Children.size(), 1u);
		EXPECT_EQ(Model.GetNodes()[Node.Children[0]].Parent, Index);
		Index = Node.Children[0];
	}
	EXPECT_FALSE(Model.IsNodeVisible(Model.GetRootNodeIndices()[1]));
	Model.SetFilter({});
	EXPECT_TRUE(Model.IsExpanded(uint64{2}));
	EXPECT_FALSE(Model.ApplyChanges({}, std::array{MakeInput(2, 3, "Cycle")}));
}

TEST(WorldOutlinerHierarchyModelTests, FilterRecordsOnlyAncestorBranchesAndHandlesDeepPaths)
{
	FWorldOutlinerHierarchyModel Model;
	std::vector<FWorldOutlinerHierarchyModel::FInput> Inputs;
	constexpr uint64 Depth = 10000;
	for (uint64 Id = 1; Id <= Depth; ++Id)
		Inputs.push_back(MakeInput(Id, Id - 1, "Chain", Id == Depth ? "Target" : "Mesh"));
	Model.Rebuild(Inputs);
	Model.SetFilter("target");
	EXPECT_EQ(Model.GetFilterBranches().size(), Depth - 1);
	EXPECT_TRUE(Model.HasVisibleChildren(0));
	EXPECT_FALSE(Model.HasVisibleChildren(Depth - 1));
	Model.SetFilter("chain");
	EXPECT_EQ(Model.GetFilterBranches().size(), Depth - 1);
	Model.SetFilter("missing");
	EXPECT_TRUE(Model.GetFilterBranches().empty());
	EXPECT_FALSE(Model.IsNodeVisible(0));
	Model.SetFilter({});
	EXPECT_TRUE(Model.HasVisibleChildren(0));
	EXPECT_TRUE(Model.GetFilterBranches().empty());
}

TEST(WorldOutlinerHierarchyModelTests, PreservesSearchPathsAndExpansionAcrossLargeRefreshes)
{
	using FClock = std::chrono::steady_clock;
	const char* Timing = std::getenv("DURIN_OUTLINER_TIMINGS");
	const bool bMeasure = Timing && std::string_view(Timing) == "1";
	for (const int Count : {1000, 10000})
	{
		for (const bool bNested : {false, true})
		{
			SCOPED_TRACE(std::format("rows={} nested={}", Count, bNested));
			std::vector<FWorldOutlinerHierarchyModel::FInput> Inputs;
			Inputs.reserve(Count);
			for (int Index = 0; Index < Count; ++Index)
			{
				const uint64 Parent = bNested && Index ? 1 + (Index - 1) / 4 : 0;
				Inputs.push_back(MakeInput(Index + 1, Parent, std::format("Actor {:05}", Index),
					Index == Count - 1 ? "Camera" : "Mesh"));
			}

			int PathLength = 1;
			if (bNested)
				for (int Index = Count - 1; Index > 0; Index = (Index - 1) / 4) ++PathLength;

			FWorldOutlinerHierarchyModel Model;
			for (int Sample = bMeasure ? -4 : 0; Sample < (bMeasure ? 32 : 1); ++Sample)
			{
				const auto Start = FClock::now();
				Model.Rebuild(Inputs);
				const auto Built = FClock::now();
				Model.SetAllExpanded(true);
				const auto Expanded = FClock::now();
				Model.SetExpanded(uint64{1}, false);
				const auto Search = FClock::now();
				Model.SetFilter("camera");
				const auto Filtered = FClock::now();

				ASSERT_EQ(Model.GetNodes().size(), Count);
				EXPECT_EQ(Model.GetRootNodeIndices().size(), bNested ? 1 : Count);
				EXPECT_TRUE(Model.IsExpanded(uint64{1}));
				int Visible = 0;
				for (uint32 Index = 0; Index < Model.GetNodes().size(); ++Index)
					if (Model.IsNodeVisible(Index)) ++Visible;
				EXPECT_EQ(Visible, PathLength);
				EXPECT_TRUE(Model.IsNodeVisible(Count - 1));
				Model.SetFilter({});
				EXPECT_FALSE(Model.IsExpanded(uint64{1}));
				EXPECT_TRUE(Model.IsExpanded(static_cast<uint64>(Count)));

				const std::array Rename{MakeInput(Count, bNested ? 1 + (Count - 2) / 4 : 0, "A renamed camera", "Camera")};
				const auto PatchStart = FClock::now();
				const bool Applied = Model.ApplyChanges({}, Rename);
				const auto Patched = FClock::now();
				ASSERT_TRUE(Applied);
				EXPECT_EQ(Model.GetNodes().back().Name, "A renamed camera");

				if (bMeasure && Sample >= 0)
				{
					using FUs = std::chrono::duration<double, std::micro>;
					std::cout << std::format("[Outliner] {},{},{},{:.3f},{:.3f},{:.3f},{:.3f}\n", Count,
						bNested ? "nested" : "wide", Sample, FUs(Built - Start).count(),
						FUs(Expanded - Built).count(), FUs(Filtered - Search).count(), FUs(Patched - PatchStart).count());
				}
			}
		}
	}
}

TEST(WorldOutlinerHierarchyModelTests, ClearingSearchRestoresExpansionEvenAfterRebuild)
{
	const FGuid Folder{1, 0, 0, 0};
	FNodeKey Actor{1};
	FWorldOutlinerHierarchyModel Model;
	const auto& LevelRoot = FWorldOutlinerHierarchyModel::LevelRootKey;
	const std::array<FWorldOutlinerHierarchyModel::FInput, 2> Inputs{{
		{.Key = Folder, .Name = "Lighting", .TypeLabel = "Folder"},
		{.Key = Actor, .ParentKey = Folder, .Name = "Lamp"}}};
	Model.Rebuild(Inputs);
	Model.SetExpanded(LevelRoot, false);
	Model.SetExpanded(Folder, false);
	Model.SetExpanded(Actor, true);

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
	EXPECT_TRUE(Model.IsExpanded(Actor));
	Model.SetFilter("lamp");
	Model.ResetForLevel();
	EXPECT_EQ(Model.GetFilter(), "lamp");
	Model.SetFilter({});
	EXPECT_TRUE(Model.IsExpanded(LevelRoot));
	EXPECT_TRUE(Model.IsExpanded(Folder));
	EXPECT_FALSE(Model.IsExpanded(Actor));
}
