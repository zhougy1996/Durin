#include "gtest/gtest.h"

#include "ApplicationCoreGlobals.h"
#include "DynamicRHI.h"
#include "MonaCore.h"
#include "Widgets/MonaWidgetRoot.h"
#include "Widgets/MTreeView.h"

namespace
{
	class FMonaRetainedTests : public testing::Test
	{
	protected:
		static void CheckHeadless()
		{
			EXPECT_EQ(Durin::GApp, nullptr);
			EXPECT_EQ(Durin::GDynamicRHI, nullptr);
			EXPECT_EQ(Durin::Mona::GetActiveUIBackend(), nullptr);
		}

		void SetUp() override { CheckHeadless(); }
		void TearDown() override { CheckHeadless(); }
	};
}

TEST_F(FMonaRetainedTests, StaticPixelsAreValidatedAndOwnedWithoutRuntimeServices)
{
	using namespace Durin;
	std::array<uint8, 8> Bytes{1, 2, 3, 4, 5, 6, 7, 8};
	EXPECT_FALSE(FMonaImageData::Create(0, 0, {}));
	EXPECT_FALSE(FMonaImageData::Create(1, 1, Bytes));
	EXPECT_FALSE(FMonaImageData::Create(2, 2, Bytes));
	EXPECT_FALSE(FMonaImageData::Create(UINT32_MAX, UINT32_MAX, Bytes));
	const auto Image = FMonaImageData::Create(1, 2, Bytes);
	ASSERT_TRUE(Image);
	Bytes.fill(0);
	EXPECT_EQ(Image->Pixels, (std::vector<uint8>{1, 2, 3, 4, 5, 6, 7, 8}));
}

TEST_F(FMonaRetainedTests, ConstructsWidgetWithoutRuntimeServices)
{
	auto Widget = std::make_shared<Durin::MWidget>();
	EXPECT_EQ(Widget->AsWidget(), Widget);
	EXPECT_EQ(Widget->GetParent(), nullptr);
}

namespace
{
	using namespace Durin;

	class FCountingBox final : public MBox
	{
	public:
		using MBox::MBox;
		mutable int Measures = 0;
		mutable int Arrangements = 0;
		mutable int Paints = 0;
		auto Remeasure() -> void { Invalidate(EMonaDirty::MeasureLeaf); }

		auto ComputeDesiredSize() const -> FVector2f override
		{
			++Measures;
			return MBox::ComputeDesiredSize();
		}
		auto OnArrangeChildren(FMonaRect, const FArrangeChild&) const -> void override { ++Arrangements; }
		auto OnPaint(FMonaPaintList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override
		{
			++Paints;
			MBox::OnPaint(Out, Bounds, Clip);
		}
	};
}

namespace
{
	struct FTestDrag final : FMonaDragDropOperation
	{
		std::vector<EMonaDropResult> Results;
		bool bHandled = false;
		FMonaListItemId Item;
		auto OnDragged(const FMonaInput&, bool Handled) -> void override { bHandled = Handled; }
		auto OnDrop(EMonaDropResult Result, const FMonaInput&) -> void override { Results.push_back(Result); }
		auto OnPaint(FMonaPaintList& Out, FVector2f Position, FMonaRect Clip) const -> void override
		{
			Out.push_back({{Position, Position + FVector2f{2, 2}}, Clip, 0xff123456});
		}
	};

	struct FDragSource final : MBox
	{
		FDragSource() : MBox({40, 20}, 1) {}
		std::shared_ptr<FTestDrag> Operation;
		int Lost = 0, Releases = 0;
		auto OnInput(const FMonaInput& Event) -> FMonaReply override
		{
			if (Event.Type == EMonaInput::Down) return {.bHandled = true, .bDetectDrag = true};
			if (Event.Type == EMonaInput::DragDetected)
			{
				Operation = std::make_shared<FTestDrag>();
				return {.bHandled = true, .DragDrop = Operation};
			}
			if (Event.Type == EMonaInput::CaptureLost) ++Lost;
			if (Event.Type == EMonaInput::Up) ++Releases;
			return {true};
		}
	};

	struct FDropTarget final : MCompoundWidget
	{
		using MCompoundWidget::ReplaceContent;
		int Enters = 0, Leaves = 0, Overs = 0, Drops = 0;
		bool bAccept = true;
		std::function<void()> DropAction;
		auto OnDragEnter(const FMonaDragDropEvent& Event) -> void override
		{
			EXPECT_TRUE(Event.GetOperationAs<FTestDrag>());
			++Enters;
		}
		auto OnDragLeave(const FMonaDragDropEvent&) -> void override { ++Leaves; }
		auto OnDragOver(const FMonaDragDropEvent&) -> bool override { ++Overs; return bAccept; }
		auto OnDrop(const FMonaDragDropEvent&) -> bool override
		{
			++Drops;
			if (DropAction) DropAction();
			return bAccept;
		}
	};
}

TEST_F(FMonaRetainedTests, DragTransfersCaptureAndBubblesAcrossTheLiveHitPath)
{
	FMonaWidgetRoot Root;
	auto Row = std::make_shared<MHorizontalBox>();
	auto Source = std::make_shared<FDragSource>();
	auto Outer = std::make_shared<FDropTarget>();
	auto Child = std::make_shared<FDropTarget>();
	Child->bAccept = false;
	ASSERT_TRUE(Outer->ReplaceContent(Child));
	ASSERT_TRUE(Row->AddChild(Source));
	ASSERT_TRUE(Row->AddChild(Outer, FMonaBoxSize::Fill()));
	Root.SetSurface({100, 20}, 2);
	Root.SetContent(Row);
	EXPECT_FALSE(Root.Dispatch({EMonaInput::DragDetected, {8, 8}}));
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Down, {8, 8}}));
	ASSERT_EQ(Root.GetCapture(), Source);
	Root.Dispatch({EMonaInput::Move, {16, 8}});
	EXPECT_FALSE(Source->Operation);
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Move, {120, 8}}));
	ASSERT_TRUE(Root.IsDragDropping());
	ASSERT_TRUE(Source->Operation);
	EXPECT_EQ(Source->Lost, 1);
	EXPECT_FALSE(Root.GetCapture());
	EXPECT_FALSE(Child->IsHovered());
	EXPECT_EQ(Child->Enters, 1);
	EXPECT_EQ(Outer->Enters, 1);
	EXPECT_EQ(Child->Overs, 1);
	EXPECT_EQ(Outer->Overs, 1);
	EXPECT_TRUE(Source->Operation->bHandled);
	auto Paint = Root.Update();
	ASSERT_FALSE(Paint->empty());
	EXPECT_EQ(Paint->back().Color, 0xff123456u);
	EXPECT_EQ(Paint->back().Bounds.Min, FVector2f(60, 4));
	EXPECT_EQ(Root.Pick({120, 8}), Child);
	ASSERT_TRUE(Child->SetEnabled(false));
	Root.Update();
	EXPECT_EQ(Child->Leaves, 1);
	EXPECT_EQ(Outer->Leaves, 0);
	ASSERT_TRUE(Child->SetEnabled(true));
	Root.Update();
	EXPECT_EQ(Child->Enters, 2);
	Outer->DropAction = [&] {
		EXPECT_FALSE(Root.IsDragDropping());
		Root.CancelDragDrop();
		Root.SetContent({});
	};
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Up, {120, 8}}));
	EXPECT_EQ(Child->Drops, 1);
	EXPECT_EQ(Outer->Drops, 1);
	EXPECT_EQ(Child->Leaves, 2);
	EXPECT_EQ(Outer->Leaves, 1);
	EXPECT_EQ(Source->Releases, 0);
	EXPECT_EQ(Source->Operation->Results, (std::vector{EMonaDropResult::Accepted}));
	EXPECT_TRUE(Root.Update()->empty());
}

TEST_F(FMonaRetainedTests, DragRehitsAtReleaseAndBalancesCancellation)
{
	FMonaWidgetRoot Root;
	auto Row = std::make_shared<MHorizontalBox>();
	auto Source = std::make_shared<FDragSource>();
	auto Target = std::make_shared<FDropTarget>();
	Row->AddChild(Source);
	Row->AddChild(Target, FMonaBoxSize::Fill());
	Root.SetSurface({100, 20}, 1);
	Root.SetContent(Row);
	auto Begin = [&] {
		EXPECT_TRUE(Root.Dispatch({EMonaInput::Down, {2, 2}}));
		EXPECT_TRUE(Root.Dispatch({EMonaInput::Move, {60, 2}}));
		EXPECT_TRUE(Root.IsDragDropping());
		return Source->Operation;
	};
	auto First = Begin();
	Root.PointerLeave();
	EXPECT_EQ(Target->Leaves, 1);
	EXPECT_TRUE(Root.IsDragDropping());
	EXPECT_TRUE(Root.Dispatch({EMonaInput::Up, {60, 2}}));
	EXPECT_EQ(First->Results, (std::vector{EMonaDropResult::Accepted}));
	auto Second = Begin();
	EXPECT_TRUE(Root.Dispatch({EMonaInput::Up, {150, 2}}));
	EXPECT_EQ(Second->Results, (std::vector{EMonaDropResult::Rejected}));
	EXPECT_EQ(Target->Drops, 1);
	for (int Cause = 0; Cause != 5; ++Cause)
	{
		auto Operation = Begin();
		switch (Cause)
		{
		case 0: EXPECT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Escape})); break;
		case 1: Root.LoseCapture(); break;
		case 2: Root.CancelInteraction(); break;
		case 3: Root.CancelDragDrop(); break;
		case 4: Root.SetContent({}); break;
		}
		Root.CancelDragDrop();
		EXPECT_FALSE(Root.IsDragDropping());
		EXPECT_EQ(Operation->Results, (std::vector{EMonaDropResult::Cancelled}));
		EXPECT_EQ(Target->Enters, Target->Leaves);
		EXPECT_EQ(Target->Drops, 1);
	}
}

TEST_F(FMonaRetainedTests, DragAtListEdgesRehitsRecycledRowsWithoutPointerMotion)
{
	using FZone = EMonaItemDropZone;
	struct FRow final : MTableRowBase
	{
		auto OnCanAcceptDrop(const FMonaDragDropEvent& Event, FZone Proposed, FMonaListItemId) const
			-> std::optional<FZone> override
		{
			if (!Event.GetOperationAs<FTestDrag>()) return {};
			return Proposed;
		}
		auto OnAcceptDrop(const FMonaDragDropEvent& Event, FZone Zone, FMonaListItemId Item) -> bool override
		{
			Event.GetOperationAs<FTestDrag>()->Item = Item;
			return Zone == FZone::BelowItem;
		}
	};
	const FMonaListItemId Items[] = {{1}, {2}, {3}, {4}, {5}, {6}};
	auto List = std::make_shared<MListView>(20.f, FMonaListItemsSource::Create(Items),
		[](FMonaListItemId, std::shared_ptr<MWidget> Row) { return Row ? Row : std::make_shared<FRow>(); });
	auto Source = std::make_shared<FDragSource>();
	auto Panel = std::make_shared<MHorizontalBox>();
	Panel->AddChild(Source);
	Panel->AddChild(List, FMonaBoxSize::Fill());
	FMonaWidgetRoot Root;
	Root.SetSurface({140, 60}, 1);
	Root.SetContent(Panel);
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Down, {5, 5}}));
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Move, {70, 59}}));
	ASSERT_TRUE(Root.IsDragDropping());
	auto FirstTarget = std::dynamic_pointer_cast<FRow>(List->GetVisibleRow(2));
	ASSERT_TRUE(FirstTarget);
	EXPECT_EQ(FirstTarget->GetItemDropZone(), FZone::BelowItem);
	Root.Update(0.f);
	EXPECT_EQ(List->GetOffset(), 0.f);
	Root.Update(0.05f);
	EXPECT_NEAR(List->GetOffset(), 9.33333f, 0.001f);
	EXPECT_FALSE(FirstTarget->GetItemDropZone());
	auto NextTarget = std::dynamic_pointer_cast<FRow>(List->GetVisibleRow(3));
	ASSERT_TRUE(NextTarget);
	EXPECT_EQ(NextTarget->GetItemDropZone(), FZone::OntoItem);
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Move, {70, 30}}));
	const float Offset = List->GetOffset();
	Root.Update(0.1f);
	EXPECT_EQ(List->GetOffset(), Offset);
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Move, {70, 1}}));
	Root.Update(0.1f);
	EXPECT_EQ(List->GetOffset(), 0.f);
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Move, {70, 59}}));
	for (int I = 0; I < 5; ++I)
	{
		ASSERT_TRUE(List->RefreshItems(FMonaListItemsSource::Create(Items)));
		Root.Update(0.1f);
	}
	EXPECT_EQ(List->GetOffset(), 60.f);
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Up, {70, 59}}));
	EXPECT_EQ(Source->Operation->Item, FMonaListItemId{6});
	EXPECT_EQ(Source->Operation->Results, (std::vector{EMonaDropResult::Accepted}));
	EXPECT_EQ(List->GetSelection().GetSelectedCount(), 0);
}

TEST_F(FMonaRetainedTests, DragPayloadSurvivesRebindingTheSourceRow)
{
	struct FRow final : MTableRowBase
	{
		std::shared_ptr<FTestDrag> Operation;
		auto OnDragDetected(const FMonaInput&) -> std::shared_ptr<FMonaDragDropOperation> override
		{
			Operation = std::make_shared<FTestDrag>();
			Operation->Item = *GetItemId();
			return Operation;
		}
		auto OnCanAcceptDrop(const FMonaDragDropEvent& Event, EMonaItemDropZone Zone, FMonaListItemId Id) const
			-> std::optional<EMonaItemDropZone> override
		{
			auto Payload = Event.GetOperationAs<FTestDrag>();
			if (!Payload || Payload->Item == Id) return {};
			return Zone;
		}
		auto OnAcceptDrop(const FMonaDragDropEvent&, EMonaItemDropZone Zone, FMonaListItemId Id) -> bool override
		{
			return Zone == EMonaItemDropZone::AboveItem && Id == FMonaListItemId{2};
		}
	};
	const FMonaListItemId Items[] = {{1}, {2}};
	auto List = std::make_shared<MListView>(20.f, FMonaListItemsSource::Create(Items),
		[](FMonaListItemId, std::shared_ptr<MWidget> Row) { return Row ? Row : std::make_shared<FRow>(); });
	List->SetSelectionMode(EMonaSelectionMode::Multi);
	List->SelectAll();
	FMonaWidgetRoot Root;
	Root.SetSurface({100, 20}, 1);
	Root.SetContent(List);
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Down, {2, 2}}));
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Move, {7, 2}}));
	ASSERT_TRUE(Root.IsDragDropping());
	auto Source = std::dynamic_pointer_cast<FRow>(List->GetVisibleRow(0));
	ASSERT_TRUE(Source);
	auto Payload = std::move(Source->Operation);
	ASSERT_TRUE(Payload);
	ASSERT_TRUE(List->ScrollBy(20));
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Up, {7, 2}}));
	EXPECT_EQ(Source, List->GetVisibleRow(1));
	EXPECT_EQ(Payload->Results, (std::vector{EMonaDropResult::Accepted}));
	EXPECT_EQ(List->GetSelection().GetSelectedCount(), 2);
}

TEST_F(FMonaRetainedTests, TreeProjectsStableOrderedForestsAndPrunesHiddenSelection)
{
	using FId = FMonaListItemId;
	using FSource = FMonaTreeItemsSource;
	auto Make = [](const std::vector<FSource::FItem>& Items) { return FSource::Create(Items); };
	EXPECT_TRUE(Make({}));
	EXPECT_FALSE(Make({{{}, {}}}));
	EXPECT_FALSE(Make({{{1}, {}}, {{1}, {}}}));
	EXPECT_FALSE(Make({{{1}, {2}}}));
	EXPECT_FALSE(Make({{{1}, {2}}, {{2}, {1}}, {{3}, {}}}));
	auto Source = Make({{{4}, {2}}, {{1}, {}}, {{2}, {1}}, {{3}, {1}, false}, {{5}, {}}});
	ASSERT_TRUE(Source);
	ASSERT_EQ(Source->Find({4})->Depth, 2);
	MTreeView Tree(20.f, Source, {}), Other(20.f, Source, {});
	auto Visible = [&] {
		const auto Items = Tree.GetItemsSource()->GetItems();
		return std::vector<FId>(Items.begin(), Items.end());
	};
	EXPECT_EQ(Visible(), (std::vector<FId>{{1}, {5}}));
	EXPECT_FALSE(static_cast<MListView&>(Tree).RefreshItems(Tree.GetItemsSource()));
	ASSERT_TRUE(Tree.SetSelectionMode(EMonaSelectionMode::Multi));
	std::vector<FId> Changes;
	Tree.SetOnExpansionChanged([&](FId Id, bool Expanded) {
		EXPECT_EQ(Tree.IsItemExpanded(Id), Expanded);
		Changes.push_back(Id);
	});
	EXPECT_TRUE(Tree.SetItemExpansion({1}, true, true));
	EXPECT_FALSE(Tree.SetItemExpansion({1}, true));
	EXPECT_FALSE(Tree.SetItemExpansion({4}, true));
	EXPECT_EQ(Changes, (std::vector<FId>{{1}, {2}}));
	EXPECT_FALSE(Other.IsItemExpanded({1}));
	EXPECT_EQ(Visible(), (std::vector<FId>{{1}, {2}, {4}, {3}, {5}}));
	EXPECT_TRUE(Tree.SelectAll());
	EXPECT_EQ(Tree.GetSelectedItems(), (std::vector<FId>{{1}, {2}, {4}, {5}}));
	EXPECT_TRUE(Tree.SetItemExpansion({1}, false));
	EXPECT_TRUE(Tree.IsItemExpanded({2}));
	EXPECT_EQ(Tree.GetSelectedItems(), (std::vector<FId>{{1}, {5}}));
	EXPECT_TRUE(Tree.SetItemExpansion({1}, true));
	EXPECT_FALSE(Tree.RefreshTree(nullptr));
	EXPECT_TRUE(Tree.RefreshTree(Make({{{5}, {}}, {{2}, {}}, {{1}, {}}, {{4}, {1}}})));
	EXPECT_FALSE(Tree.IsItemExpanded({2}));
	EXPECT_EQ(Visible(), (std::vector<FId>{{5}, {2}, {1}, {4}}));
	EXPECT_TRUE(Tree.ClearExpandedItems());
	EXPECT_EQ(Visible(), (std::vector<FId>{{5}, {2}, {1}}));

	// Selection reconciliation can replace the tree before expansion notifications run.
	ASSERT_TRUE(Tree.SetItemExpansion({1}, true));
	ASSERT_TRUE(Tree.SetSelection({4}));
	Tree.SetOnSelectionChanged([&](const auto&, EMonaSelectInfo) {
		EXPECT_TRUE(Tree.RefreshTree(Make({{{7}, {}}})));
	});
	Changes.clear();
	EXPECT_TRUE(Tree.SetItemExpansion({1}, false));
	EXPECT_TRUE(Changes.empty());
	EXPECT_EQ(Visible(), (std::vector<FId>{{7}}));
}

TEST_F(FMonaRetainedTests, TreeMovesUsePostRemovalSiblingIndicesAndRejectCycles)
{
	using FId = FMonaListItemId;
	using FZone = EMonaItemDropZone;
	const std::vector<FMonaTreeItemsSource::FItem> Nodes = {
		{{1}, {}}, {{2}, {1}}, {{3}, {1}}, {{4}, {1}}, {{5}, {2}}, {{6}, {5}, false}, {{7}, {}}, {{8}, {}}};
	auto Tree = FMonaTreeItemsSource::Create(Nodes);
	ASSERT_TRUE(Tree);
	for (auto Zone : {FZone::AboveItem, FZone::BelowItem, FZone::OntoItem})
	{
		EXPECT_FALSE(Tree->ResolveMove({1}, {6}, Zone));
		EXPECT_FALSE(Tree->ResolveMove({2}, {2}, Zone));
		EXPECT_FALSE(Tree->ResolveMove({9}, {2}, Zone));
		EXPECT_FALSE(Tree->ResolveMove({2}, {9}, Zone));
	}
	EXPECT_FALSE(Tree->ResolveMove({2}, {3}, FZone::AboveItem));
	EXPECT_FALSE(Tree->ResolveMove({3}, {2}, FZone::BelowItem));
	EXPECT_FALSE(Tree->ResolveMove({4}, {1}, FZone::OntoItem));
	auto Down = Tree->ResolveMove({2}, {4}, FZone::BelowItem);
	ASSERT_TRUE(Down);
	EXPECT_EQ(Down->Index, 2);
	auto Sorted = Tree->WithMove(*Down);
	ASSERT_TRUE(Sorted);
	EXPECT_EQ(Sorted->Find({1})->Children, (std::vector<FId>{{3}, {4}, {2}}));
	EXPECT_EQ(Tree->Find({1})->Children.front(), FId{2});
	EXPECT_FALSE(Sorted->WithMove(*Down));
	auto Up = Sorted->ResolveMove({2}, {3}, FZone::AboveItem);
	ASSERT_TRUE(Up);
	EXPECT_EQ(Up->Index, 0);
	auto Restored = Sorted->WithMove(*Up);
	ASSERT_TRUE(Restored);
	EXPECT_EQ(Restored->Find({1})->Children, Tree->Find({1})->Children);
	auto Promote = Tree->ResolveMove({2}, {7}, FZone::AboveItem);
	ASSERT_TRUE(Promote);
	EXPECT_EQ(Promote->Parent, FId{});
	EXPECT_EQ(Promote->Index, 1);
	auto Roots = Tree->WithMove(*Promote);
	ASSERT_TRUE(Roots);
	EXPECT_EQ(Roots->GetRoots()[1], FId{2});
	EXPECT_EQ(Roots->Find({6})->Depth, 2);
	EXPECT_FALSE(Roots->Find({6})->bSelectable);
	auto Append = Roots->ResolveMove({2}, {1}, FZone::OntoItem);
	ASSERT_TRUE(Append);
	EXPECT_EQ(Append->Index, 2);
	++Append->Index;
	EXPECT_FALSE(Roots->WithMove(*Append));
}

TEST_F(FMonaRetainedTests, TreeRowDragUsesReleaseZoneAndPreservesExpandedSubtrees)
{
	using FId = FMonaListItemId;
	using FZone = EMonaItemDropZone;
	const std::vector<FMonaTreeItemsSource::FItem> Nodes = {{{1}, {}}, {{2}, {1}}, {{3}, {}}, {{4}, {}}};
	auto Tree = std::make_shared<MTreeView>(20.f, FMonaTreeItemsSource::Create(Nodes),
		[](FId, std::shared_ptr<MWidget> Row) { return Row ? Row : std::make_shared<MTableRowBase>(); });
	Tree->SetSelectionMode(EMonaSelectionMode::Single);
	Tree->SetItemExpansion({1}, true);
	Tree->SetOnReparent([](const auto& Move, auto) {
		return Move.Zone == FZone::BelowItem && Move.Index == 2;
	});
	FMonaWidgetRoot Root;
	Root.SetSurface({120, 120}, 1);
	Root.SetContent(Tree);
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Down, {10, 10}}));
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Move, {10, 30}}));
	auto Child = std::dynamic_pointer_cast<MTableRowBase>(Tree->GetVisibleRow(FId{2}));
	ASSERT_TRUE(Child);
	EXPECT_FALSE(Child->GetItemDropZone());
	Root.Dispatch({EMonaInput::Move, {10, 61}});
	auto Target = std::dynamic_pointer_cast<MTableRowBase>(Tree->GetVisibleRow(FId{4}));
	ASSERT_TRUE(Target);
	EXPECT_EQ(Target->GetItemDropZone(), FZone::AboveItem);
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Up, {10, 79}}));
	Root.Update();
	EXPECT_TRUE(Tree->IsItemExpanded({1}));
	EXPECT_EQ(Child, Tree->GetVisibleRow(3));
	const auto Items = Tree->GetItemsSource()->GetItems();
	EXPECT_EQ(std::vector<FId>(Items.begin(), Items.end()), (std::vector<FId>{{3}, {4}, {1}, {2}}));
}

TEST_F(FMonaRetainedTests, TreeRowDropExpandsOnlyAfterContinuousAcceptedHover)
{
	using FId = FMonaListItemId;
	using FZone = EMonaItemDropZone;
	const std::vector<FMonaTreeItemsSource::FItem> Nodes = {{{1}, {}}, {{2}, {}}, {{3}, {2}}, {{4}, {}}};
	auto Tree = std::make_shared<MTreeView>(20.f, FMonaTreeItemsSource::Create(Nodes),
		[](FId, std::shared_ptr<MWidget> Row) { return Row ? Row : std::make_shared<MTableRowBase>(); });
	ASSERT_TRUE(Tree->SetSelectionMode(EMonaSelectionMode::Single));
	int Commits = 0;
	bool Allowed = true;
	Tree->SetOnReparent([&](const auto& Move, auto Proposal) {
		++Commits;
		EXPECT_EQ(Move.Zone, FZone::OntoItem);
		EXPECT_EQ(Move.Parent, FId{2});
		EXPECT_EQ(Move.Index, 1);
		EXPECT_EQ(Proposal->Find({1})->Parent, FId{2});
		return true;
	}, [&](const auto&) { return Allowed; }, 0.15f);
	FMonaWidgetRoot Root;
	Root.SetSurface({120, 120}, 1);
	Root.SetContent(Tree);
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Down, {10, 10}}));
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Move, {10, 30}}));
	ASSERT_TRUE(Root.IsDragDropping());
	auto Target = std::dynamic_pointer_cast<MTableRowBase>(Tree->GetVisibleRow(FId{2}));
	ASSERT_TRUE(Target);
	EXPECT_EQ(Target->GetItemDropZone(), FZone::OntoItem);
	Root.Update(0.1f);
	EXPECT_FALSE(Tree->IsItemExpanded({2}));
	Root.Dispatch({EMonaInput::Move, {10, 39}});
	EXPECT_EQ(Target->GetItemDropZone(), FZone::BelowItem);
	Root.Dispatch({EMonaInput::Move, {10, 30}});
	Root.Update(0.1f);
	EXPECT_FALSE(Tree->IsItemExpanded({2}));
	Allowed = false;
	Root.Update(0.1f);
	EXPECT_FALSE(Tree->IsItemExpanded({2}));
	Root.Dispatch({EMonaInput::Move, {10, 31}});
	EXPECT_FALSE(Target->GetItemDropZone());
	Allowed = true;
	Root.Dispatch({EMonaInput::Move, {10, 30}});
	Root.Update(0.1f);
	Root.Update(0.1f);
	EXPECT_TRUE(Tree->IsItemExpanded({2}));
	EXPECT_EQ(Commits, 0);
	EXPECT_EQ(Tree->GetTreeItemsSource()->Find({1})->Parent, FId{});
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Up, {10, 30}}));
	EXPECT_EQ(Commits, 1);
	EXPECT_EQ(Tree->GetTreeItemsSource()->Find({2})->Children, (std::vector<FId>{{3}, {1}}));
	EXPECT_TRUE(Tree->GetSelection().IsSelected({1}));
}

TEST_F(FMonaRetainedTests, TreeDropRechecksPolicyAndSnapshotAndPublishesOnce)
{
	using FId = FMonaListItemId;
	const std::vector<FMonaTreeItemsSource::FItem> Nodes = {{{1}, {}}, {{2}, {}}, {{3}, {1}}};
	auto Tree = std::make_shared<MTreeView>(20.f, FMonaTreeItemsSource::Create(Nodes),
		[](FId, std::shared_ptr<MWidget> Row) { return Row ? Row : std::make_shared<MTableRowBase>(); });
	Tree->SetSelectionMode(EMonaSelectionMode::Single);
	FMonaWidgetRoot Root;
	Root.SetSurface({120, 120}, 1);
	Root.SetContent(Tree);
	int Commits = 0;
	bool Allowed = true, Accept = false;
	Tree->SetOnReparent([&](const auto&, auto) { ++Commits; return Accept; }, [&](const auto&) { return Allowed; });
	auto Start = [&] {
		EXPECT_TRUE(Root.Dispatch({EMonaInput::Down, {10, 10}}));
		EXPECT_TRUE(Root.Dispatch({EMonaInput::Move, {10, 30}}));
		EXPECT_TRUE(Root.IsDragDropping());
	};
	Start();
	Allowed = false;
	Root.Dispatch({EMonaInput::Up, {10, 30}});
	EXPECT_EQ(Commits, 0);
	Allowed = true;
	Start();
	ASSERT_TRUE(Tree->RefreshTree(FMonaTreeItemsSource::Create(Nodes)));
	Root.Dispatch({EMonaInput::Up, {10, 30}});
	EXPECT_EQ(Commits, 0);
	Start();
	Root.Dispatch({EMonaInput::Up, {10, 30}});
	EXPECT_EQ(Commits, 1);
	EXPECT_FALSE(Tree->IsItemExpanded({2}));
	EXPECT_EQ(Tree->GetTreeItemsSource()->Find({1})->Parent, FId{});
	Accept = true;
	Start();
	Root.CancelDragDrop();
	EXPECT_EQ(Commits, 1);
	Start();
	Root.Dispatch({EMonaInput::Up, {10, 30}});
	EXPECT_EQ(Commits, 2);
	EXPECT_TRUE(Tree->IsItemExpanded({2}));
	EXPECT_EQ(Tree->GetTreeItemsSource()->Find({3})->Depth, 2);
	EXPECT_TRUE(Tree->GetSelection().IsSelected({1}));
}

TEST_F(FMonaRetainedTests, TreeKeysNavigateBranchesAndVisibleRows)
{
	using FId = FMonaListItemId;
	const std::vector<FMonaTreeItemsSource::FItem> Nodes = {
		{{1}, {}}, {{2}, {1}, false}, {{3}, {1}}, {{4}, {3}}, {{5}, {}}};
	auto Tree = std::make_shared<MTreeView>(20.f, FMonaTreeItemsSource::Create(Nodes),
		[](FId, std::shared_ptr<MWidget> Row) { return Row ? Row : std::make_shared<MTableRowBase>(); });
	ASSERT_TRUE(Tree->SetSelectionMode(EMonaSelectionMode::Single));
	FMonaWidgetRoot Root;
	Root.SetSurface({100, 60}, 1);
	Root.SetContent(Tree);
	Root.Update();
	ASSERT_TRUE(Root.SetFocus(Tree));
	auto Press = [&](EKey Key, FId Expected, EKeyModFlags Mods = {}) {
		EXPECT_TRUE(Root.Dispatch({.Type = EMonaInput::KeyDown, .Key = Key, .Mods = Mods}));
		EXPECT_EQ(Tree->GetSelection().GetSelectorItem(), Expected);
	};
	Press(EKey::Down, {1});
	Press(EKey::Right, {1});
	Press(EKey::Right, {3});
	Press(EKey::Right, {3});
	Press(EKey::Right, {4});
	Press(EKey::Left, {3});
	Press(EKey::Left, {3});
	EXPECT_FALSE(Tree->IsItemExpanded({3}));
	Press(EKey::Left, {1});
	Press(EKey::Right, {1}, EKeyModFlags::Shift);
	EXPECT_TRUE(Tree->IsItemExpanded({3}));
	Press(EKey::Left, {1}, EKeyModFlags::Shift);
	EXPECT_FALSE(Tree->IsItemExpanded({3}));
	Press(EKey::Down, {5});
}

TEST_F(FMonaRetainedTests, TreeRevealsDeepPathsWithoutRealizingOffscreenRows)
{
	using FId = FMonaListItemId;
	std::vector<FMonaTreeItemsSource::FItem> Nodes;
	for (uint64 I = 1; I <= 10000; ++I) Nodes.push_back({{I}, {I - 1}});
	int Generated = 0;
	auto Tree = std::make_shared<MTreeView>(20.f, FMonaTreeItemsSource::Create(Nodes),
		[&](FId, std::shared_ptr<MWidget>) {
			++Generated;
			return std::make_shared<MTableRowBase>();
		});
	FMonaWidgetRoot Root;
	Root.SetSurface({100, 40}, 1);
	Root.SetContent(Tree);
	EXPECT_FALSE(Tree->RequestRevealItem({10001}));
	ASSERT_TRUE(Tree->RequestRevealItem({10000}));
	Root.Update();
	EXPECT_EQ(Tree->GetOffset(), 199960.f);
	EXPECT_TRUE(Tree->GetVisibleRow(FId{10000}));
	EXPECT_EQ(Generated, 2);
	EXPECT_TRUE(Tree->SetItemExpansion({1}, false, true));
	EXPECT_FALSE(Tree->IsItemExpanded({9999}));
}

TEST_F(FMonaRetainedTests, TableViewportOwnsClippingRefreshAndScrollPublication)
{
	struct FView final : MTableViewBase
	{
		FView() : MTableViewBase(20) {}
		int32 Count = 10000, Begin = 0, End = 0, Resets = 0;
		auto GetLineCount() const -> int32 override { return Count; }
		auto Refresh() -> void { RequestListRefresh(); }
		auto RegenerateItems(int32 First, int32 Limit, bool Reset) -> void override
		{
			Begin = First;
			End = Limit;
			if (Reset) ++Resets;
		}
	};
	FMonaWidgetRoot Root;
	auto View = std::make_shared<FView>();
	Root.SetSurface({100, 55}, 1);
	Root.SetContent(View);
	View->Refresh();
	View->Refresh();
	EXPECT_TRUE(View->IsPendingRefresh());
	Root.Update();
	EXPECT_FALSE(View->IsPendingRefresh());
	EXPECT_EQ(View->Resets, 1);
	EXPECT_EQ(View->Begin, 0);
	EXPECT_EQ(View->End, 3);
	std::vector<float> Changes;
	View->SetOnScrolled([&](FMonaTableScrollMetrics Metrics) {
		Changes.push_back(Metrics.Offset);
		EXPECT_EQ(View->Begin, static_cast<int32>(Metrics.Offset / 20));
	});
	EXPECT_TRUE(View->ScrollBy(15));
	EXPECT_TRUE(View->ScrollBy(10));
	EXPECT_FALSE(View->ScrollBy(std::numeric_limits<float>::infinity()));
	EXPECT_TRUE(Changes.empty());
	Root.Update();
	EXPECT_EQ(Changes, (std::vector<float>{25}));
	EXPECT_EQ(View->Begin, 1);
	EXPECT_EQ(View->End, 4);
	EXPECT_TRUE(View->SetScrollOffset(200000));
	Root.Update();
	EXPECT_EQ(View->GetScrollMetrics().Position(), 1);
	EXPECT_EQ(View->End, 10000);
	EXPECT_FALSE(Root.Dispatch({EMonaInput::Wheel, {2, 2}, EKey::None, -1}));
	View->Count = 2;
	View->Refresh();
	Root.Update();
	EXPECT_EQ(View->GetOffset(), 0);
	EXPECT_EQ(View->GetScrollMetrics().ThumbFraction(), 1);
	EXPECT_EQ(Changes, (std::vector<float>{25, 199945, 0}));
}

TEST_F(FMonaRetainedTests, PanelReorderingRequiresAnExactPermutationAndRetainsCapture)
{
	struct FPanel final : MHorizontalBox
	{
		using MWidget::SetChildOrder;
	};
	FMonaWidgetRoot Root;
	auto Panel = std::make_shared<FPanel>();
	auto Source = std::make_shared<FDragSource>();
	auto Other = std::make_shared<MBox>(FVector2f{40, 20}, 1);
	Panel->AddChild(Source);
	Panel->AddChild(Other);
	Root.SetSurface({80, 20}, 1);
	Root.SetContent(Panel);
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Down, {5, 5}}));
	ASSERT_EQ(Root.GetCapture(), Source);
	EXPECT_FALSE(Panel->SetChildOrder({Source}));
	EXPECT_FALSE(Panel->SetChildOrder({Other, Other}));
	EXPECT_FALSE(Panel->SetChildOrder({Source, std::make_shared<MWidget>()}));
	EXPECT_EQ(Root.Pick({5, 5}), Source);
	ASSERT_TRUE(Panel->SetChildOrder({Other, Source}));
	EXPECT_EQ(Root.Pick({5, 5}), Other);
	EXPECT_EQ(Root.GetCapture(), Source);
	EXPECT_EQ(Source->Lost, 0);
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Up, {5, 5}}));
	EXPECT_EQ(Source->Releases, 1);
}

TEST_F(FMonaRetainedTests, BoxSlotsShareMeasurementAlignmentAndClipping)
{
	FMonaWidgetRoot Root;
	auto Row = std::make_shared<MHorizontalBox>();
	auto A = std::make_shared<FCountingBox>(FVector2f{16, 8}, 1);
	auto B = std::make_shared<FCountingBox>(FVector2f{10, 10}, 2);
	auto C = std::make_shared<FCountingBox>(FVector2f{6, 6}, 3);
	EXPECT_FALSE(Row->AddChild(A, {}, {.Padding = {-1}}));
	EXPECT_FALSE(Row->AddChild(A, FMonaBoxSize::Fill(0.f)));
	EXPECT_FALSE(Row->AddChild(A, FMonaBoxSize::Fill(std::numeric_limits<float>::infinity())));
	ASSERT_TRUE(Row->AddChild(A, {}, {.Padding = {2, 1, 2, 1}, .Vertical = EMonaAlign::Center}));
	ASSERT_TRUE(Row->AddChild(B, FMonaBoxSize::Fill()));
	ASSERT_TRUE(Row->AddChild(C, FMonaBoxSize::Fill(3.f)));
	ASSERT_TRUE(Root.SetSurface({100, 20}, 1.5f));
	ASSERT_TRUE(Root.SetContent(Row));
	auto Paint = Root.Update();
	ASSERT_EQ(Paint->size(), 3u);
	EXPECT_EQ(Row->GetCachedDesiredSize(), FVector2f(36, 10));
	EXPECT_EQ(Paint->front().Bounds.Min, FVector2f(2, 6));
	EXPECT_EQ(Paint->at(1).Bounds.Max, FVector2f(40, 20));
	EXPECT_EQ(Root.Pick({59, 9}), B);
	EXPECT_EQ(Root.Pick({60, 9}), C);
	ASSERT_TRUE(Row->SetSlot(B, FMonaBoxSize::Fill()));
	EXPECT_EQ(Root.Update(), Paint);
	ASSERT_TRUE(Row->SetSlot(B, FMonaBoxSize::Fill(), {.Horizontal = EMonaAlign::End}));
	EXPECT_EQ(Root.Update()->at(1).Bounds.Min.x, 30);
	EXPECT_EQ(B->Measures, 1);
	ASSERT_TRUE(A->SetCollapsed(true));
	EXPECT_EQ(Root.Update()->back().Bounds.Min.x, 25);
	EXPECT_EQ(Row->GetCachedDesiredSize(), FVector2f(16, 10));
	A->SetCollapsed(false);
	Root.SetSurface({8, 20}, 1);
	ASSERT_EQ(Root.Update()->size(), 1u);
	EXPECT_EQ(Root.Update()->front().Clip.Max.x, 8);
	EXPECT_FALSE(Root.Pick({8, 9}));
	Root.SetSurface({}, 1);
	EXPECT_TRUE(Root.Update()->empty());
	ASSERT_TRUE(Row->RemoveChild(A));
	EXPECT_FALSE(Row->SetSlot(A, {}));
	auto Column = std::make_shared<MVerticalBox>();
	ASSERT_TRUE(Column->AddChild(A, FMonaBoxSize::Fill(), {.Horizontal = EMonaAlign::Start}));
	Root.SetContent(Column);
	Root.SetSurface({40, 30}, 1);
	EXPECT_EQ(Root.Update()->front().Bounds.Max, FVector2f(16, 30));
}

TEST_F(FMonaRetainedTests, QueuedBoxMovesApplySlotsOnlyToTheCurrentOwner)
{
	struct FRow : MHorizontalBox
	{
		std::function<void()> Press;
		auto OnInput(const FMonaInput&) -> FMonaReply override
		{
			Press();
			return {.bHandled = true};
		}
	};
	FMonaWidgetRoot Root;
	auto Tree = std::make_shared<MVerticalBox>();
	auto Row = std::make_shared<FRow>();
	auto Next = std::make_shared<MHorizontalBox>();
	auto Child = std::make_shared<MBox>(FVector2f{10, 10}, 1);
	ASSERT_TRUE(Row->AddChild(Child));
	ASSERT_TRUE(Tree->AddChild(Row));
	ASSERT_TRUE(Tree->AddChild(Next));
	ASSERT_TRUE(Root.SetSurface({100, 40}, 1));
	ASSERT_TRUE(Root.SetContent(Tree));
	Row->Press = [&] {
		EXPECT_TRUE(Row->RemoveChild(Child));
		EXPECT_TRUE(Next->AddChild(Child, FMonaBoxSize::Fill()));
		EXPECT_TRUE(Row->SetSlot(Child, {}, {.Padding = {9}}));
		EXPECT_EQ(Child->GetParent(), Row);
	};
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Down, {4, 4}}));
	EXPECT_EQ(Child->GetParent(), Next);
	ASSERT_EQ(Root.Update()->size(), 1u);
	EXPECT_EQ(Root.Update()->front().Bounds, (FMonaRect{{0, 0}, {100, 10}}));
	EXPECT_FALSE(Next->AddChild(Child));
	EXPECT_FALSE(Next->AddChild(Tree));
}

TEST_F(FMonaRetainedTests, SplitTracksBorrowFromNeighborsOnlyWhenMinimaFit)
{
	FMonaSplitTrack Tracks[] = {{1.f, 20}, {std::nullopt, 0, 10}, {1.f}, {1.f, 50}};
	ASSERT_TRUE(AllocateSplitTracks(Tracks, 100));
	EXPECT_EQ(Tracks[0].Length, 30);
	EXPECT_EQ(Tracks[1].Length, 10);
	EXPECT_EQ(Tracks[2].Length, 10);
	EXPECT_EQ(Tracks[3].Length, 50);
	EXPECT_FALSE(AllocateSplitTracks(Tracks, 40));
	for (const auto& Track : Tracks) EXPECT_EQ(Track.Length, 10);
	Tracks[0].Minimum = 40;
	ASSERT_TRUE(AllocateSplitTracks(Tracks, 100));
	EXPECT_EQ(Tracks[0].Length, 40);
	EXPECT_EQ(Tracks[2].Length, 0);
	EXPECT_EQ(Tracks[3].Length, 50);
}

TEST_F(FMonaRetainedTests, SizeBoxSeparatesPaddedDesireFromParentAllotment)
{
	FMonaWidgetRoot Root;
	auto Box = std::make_shared<MSizeBox>();
	auto Child = std::make_shared<FCountingBox>(FVector2f{20, 10}, 1);
	Root.SetSurface({80, 40}, 1);
	Root.SetContent(Box);
	ASSERT_TRUE(Box->SetConstraints({.Override = 2.f, .Limits = {.Min = 10.f}}, {.Limits = {.Max = 12.f}}));
	EXPECT_TRUE(Root.Update()->empty());
	EXPECT_EQ(Box->GetCachedDesiredSize(), FVector2f(0, 0));
	ASSERT_TRUE(Box->SetContent(Child, {.Padding = {4, 3, 4, 3}}));
	auto First = Root.Update();
	ASSERT_EQ(First->size(), 1u);
	EXPECT_EQ(Box->GetCachedDesiredSize(), FVector2f(2, 12));
	EXPECT_EQ(First->front().Bounds, (FMonaRect{{4, 3}, {76, 37}}));
	EXPECT_FALSE(Box->SetConstraints({.Override = 40.f}, {.Limits = {12.f, 8.f}}));
	EXPECT_FALSE(Box->SetConstraints({.Override = -1.f}, {}));
	EXPECT_FALSE(Box->SetConstraints({}, {.Override = std::numeric_limits<float>::infinity()}));
	EXPECT_EQ(Root.Update(), First);
	ASSERT_TRUE(Box->SetConstraints({.Limits = {.Min = 32.f}}, {.Override = 0.f}));
	Root.Update();
	EXPECT_EQ(Box->GetCachedDesiredSize(), FVector2f(32, 0));
	ASSERT_TRUE(Box->SetContent(Child, {.Padding = {4, 3, 4, 3}, .Horizontal = EMonaAlign::End}));
	EXPECT_EQ(Root.Pick({60, 10}), Child);
	EXPECT_EQ(Root.Update()->front().Bounds.Min.x, 56);
	EXPECT_EQ(Child->Measures, 2);
	Root.SetSurface({3, 3}, 1);
	EXPECT_TRUE(Root.Update()->empty());
	EXPECT_EQ(Child->Measures, 2);
	Child->SetCollapsed(true);
	Root.Update();
	EXPECT_EQ(Box->GetCachedDesiredSize(), FVector2f(0, 0));
}

TEST_F(FMonaRetainedTests, BoxRulesClampStretchAndRedistributeContent)
{
	FMonaWidgetRoot Root;
	auto Row = std::make_shared<MHorizontalBox>();
	auto A = std::make_shared<FCountingBox>(FVector2f{20, 8}, 1);
	auto B = std::make_shared<FCountingBox>(FVector2f{20, 8}, 2);
	Root.SetSurface({100, 20}, 1);
	Root.SetContent(Row);
	auto First = FMonaBoxSize::Fill();
	First.Limits.Max = 20.f;
	ASSERT_TRUE(Row->AddChild(A, First));
	ASSERT_TRUE(Row->AddChild(B, FMonaBoxSize::Fill(3)));
	auto Check = [&](float Middle, float End) {
		const auto Paint = Root.Update();
		ASSERT_EQ(Paint->size(), 2u);
		EXPECT_FLOAT_EQ(Paint->front().Bounds.Max.x, Middle);
		EXPECT_EQ(Paint->back().Bounds.Min.x, Paint->front().Bounds.Max.x);
		EXPECT_FLOAT_EQ(Paint->back().Bounds.Max.x, End);
	};
	Check(20, 95);
	EXPECT_EQ(Root.Pick({96, 1}), Row);
	const FMonaBoxSize Content{EMonaSizeRule::StretchContent};
	First = Content;
	First.Limits.Max = 30.f;
	ASSERT_TRUE(Row->SetSlot(A, First));
	ASSERT_TRUE(Row->SetSlot(B, Content));
	Check(30, 100);
	const auto Stable = Root.Update();
	EXPECT_FALSE(Row->SetSlot(A, {.Rule = EMonaSizeRule::StretchContent, .Shrink = -1}));
	EXPECT_FALSE(Row->SetSlot(A, {.Limits = {10.f, 5.f}}));
	EXPECT_EQ(Root.Update(), Stable);
	ASSERT_TRUE(Row->SetSlot(A, Content));
	A->SetSize({60, 8});
	B->SetSize({40, 8});
	Root.SetSurface({50, 20}, 1);
	Check(30, 50);
	First = Content;
	First.Limits.Min = 35.f;
	Row->SetSlot(A, First);
	Check(35, 50);
	Row->SetSlot(A, FMonaBoxSize::Fill());
	Check(25, 50);
	const int Before = A->Measures;
	Row->SetSlot(A, FMonaBoxSize::Fill(std::numeric_limits<float>::max()));
	Row->SetSlot(B, FMonaBoxSize::Fill(std::numeric_limits<float>::max()));
	Check(25, 50);
	EXPECT_EQ(A->Measures, Before);
	Root.SetSurface({0, 20}, 1);
	EXPECT_TRUE(Root.Update()->empty());
}

TEST_F(FMonaRetainedTests, OverlayOrdersPaintAndHitWithoutReparenting)
{
	FMonaWidgetRoot Root;
	auto Layers = std::make_shared<MOverlay>();
	auto A = std::make_shared<FCountingBox>(FVector2f{10, 20}, 1);
	auto B = std::make_shared<FCountingBox>(FVector2f{20, 10}, 2);
	ASSERT_TRUE(Layers->AddChild(A, 1));
	ASSERT_TRUE(Layers->AddChild(B, 1, {.Padding = {2, 2, 2, 2}}));
	Root.SetContent(Layers);
	Root.SetSurface({80, 40}, 1);
	Root.Dispatch({EMonaInput::Move, {10, 10}});
	const auto Paint = Root.Update();
	ASSERT_EQ(Paint->size(), 2u);
	EXPECT_EQ(Layers->GetCachedDesiredSize(), FVector2f(24, 20));
	EXPECT_EQ(Paint->back().Color, 2u);
	EXPECT_TRUE(B->IsHovered());
	EXPECT_EQ(Root.Pick({1, 1}), A);
	ASSERT_TRUE(Layers->SetSlot(A, 2));
	EXPECT_EQ(Root.Pick({10, 10}), A);
	EXPECT_EQ(Root.GetSnapshot(), Paint);
	EXPECT_TRUE(A->IsHovered());
	EXPECT_FALSE(B->IsHovered());
	EXPECT_EQ(Root.Update()->back().Color, 1u);
	EXPECT_EQ(A->Measures, 1);
	A->SetCollapsed(true);
	EXPECT_EQ(Root.Pick({10, 10}), B);
	ASSERT_TRUE(Layers->RemoveChild(A));
	EXPECT_EQ(Root.Update()->size(), 1u);
	A->SetCollapsed(false);
	auto Row = std::make_shared<MVerticalBox>();
	ASSERT_TRUE(Row->AddChild(A, FMonaBoxSize::Fill()));
	ASSERT_TRUE(Layers->AddChild(Row, -1));
	EXPECT_EQ(Root.Update()->front().Bounds.Max.y, 40);
}

TEST_F(FMonaRetainedTests, GridCachesSpanContributionsAndClipsNarrowTracks)
{
	FMonaWidgetRoot Root;
	auto Grid = std::make_shared<MGridPanel>();
	auto Wide = std::make_shared<FCountingBox>(FVector2f{90, 40}, 1);
	auto A = std::make_shared<FCountingBox>(FVector2f{60, 10}, 2);
	auto B = std::make_shared<FCountingBox>(FVector2f{12, 10}, 3);
	EXPECT_FALSE(Grid->AddChild(A, {.Column = -1}));
	EXPECT_FALSE(Grid->AddChild(A, {.Row = 1, .RowSpan = std::numeric_limits<int32>::max()}));
	EXPECT_FALSE(Grid->AddChild(A, {.ColumnSpan = 0}));
	ASSERT_TRUE(Grid->AddChild(Wide, {.ColumnSpan = 2, .RowSpan = 2}));
	ASSERT_TRUE(Grid->AddChild(A));
	ASSERT_TRUE(Grid->AddChild(B, {.Column = 1, .Row = 1}));
	Root.SetSurface({140, 80}, 1);
	Root.SetContent(Grid);
	auto Auto = Root.Update();
	ASSERT_EQ(Auto->size(), 3u);
	EXPECT_EQ(Grid->GetCachedDesiredSize(), FVector2f(105, 40));
	EXPECT_EQ(Auto->back().Bounds, (FMonaRect{{60, 20}, {105, 40}}));
	EXPECT_FALSE(Grid->SetColumnFill(FMonaGridCell::MaxTracks, 1));
	EXPECT_FALSE(Grid->SetRowFill(1, -1));
	ASSERT_TRUE(Grid->SetColumnFill(1, 1));
	ASSERT_TRUE(Grid->SetRowFill(1, 1));
	auto Fill = Root.Update();
	EXPECT_EQ(Fill->back().Bounds, (FMonaRect{{60, 20}, {140, 80}}));
	EXPECT_EQ(Fill->front().Bounds.Max, Fill->back().Bounds.Max);
	EXPECT_EQ(Root.Pick({60, 20}), B);
	EXPECT_EQ(Root.Pick({58, 25}), Wide);
	Root.SetSurface({30, 10}, 1);
	auto Narrow = Root.Update();
	ASSERT_EQ(Narrow->size(), 2u);
	EXPECT_EQ(Narrow->back().Clip.Max, FVector2f(30, 10));
	EXPECT_EQ(A->Measures, 1);
	ASSERT_TRUE(Grid->RemoveChild(Wide));
	ASSERT_TRUE(Grid->SetSlot(B, {.Column = 2, .Row = 1}));
	Root.SetSurface({120, 60}, 1);
	EXPECT_EQ(Root.Update()->back().Bounds.Min.x, 108);
	B->SetCollapsed(true);
	Root.Update();
	EXPECT_EQ(Grid->GetCachedDesiredSize(), FVector2f(60, 10));
}

TEST_F(FMonaRetainedTests, QueuedCompoundReplacementKeepsTheWinningSlot)
{
	struct FFrame : MCompoundWidget
	{
		using MCompoundWidget::ReplaceContent;
		std::function<void()> OnPress;
		auto OnInput(const FMonaInput&) -> FMonaReply override
		{
			OnPress();
			return {.bHandled = true};
		}
	};
	FMonaWidgetRoot Root;
	auto Frame = std::make_shared<FFrame>();
	auto Other = std::make_shared<MPanel>();
	auto Busy = std::make_shared<MBox>(FVector2f{10, 10}, 1);
	auto Child = std::make_shared<MBox>(FVector2f{10, 10}, 2);
	Other->AddChild(Busy);
	Root.SetSurface({40, 30}, 1);
	Root.SetContent(Frame);
	Frame->OnPress = [&] {
		ASSERT_TRUE(Frame->ReplaceContent(Child, {.Padding = {1, 2, 3, 4}, .Horizontal = EMonaAlign::End}));
		ASSERT_TRUE(Frame->ReplaceContent(Busy, {.Padding = {9}}));
		EXPECT_FALSE(Child->GetParent());
	};
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Down, {1, 1}}));
	ASSERT_EQ(Child->GetParent(), Frame);
	EXPECT_EQ(Busy->GetParent(), Other);
	EXPECT_EQ(Root.Update()->front().Bounds.Min, FVector2f(27, 2));
	EXPECT_EQ(Frame->GetCachedDesiredSize(), FVector2f(14, 16));
	Child->SetCollapsed(true);
	EXPECT_TRUE(Root.Update()->empty());
	EXPECT_EQ(Frame->GetCachedDesiredSize(), FVector2f(0, 0));
}

TEST_F(FMonaRetainedTests, RejectsCyclesAndMultipleOwnersBeforeChangingEitherTree)
{
	FMonaWidgetRoot A, B;
	auto Parent = std::make_shared<MPanel>();
	auto Child = std::make_shared<MPanel>();
	auto Other = std::make_shared<MPanel>();
	ASSERT_TRUE(Parent->AddChild(Child));
	EXPECT_FALSE(Child->AddChild(Parent));
	EXPECT_FALSE(Parent->AddChild(Child));
	EXPECT_FALSE(Parent->AddChild(Parent));
	ASSERT_TRUE(A.SetContent(Parent));
	ASSERT_TRUE(B.SetContent(Other));
	EXPECT_FALSE(Other->AddChild(Parent));
	EXPECT_FALSE(B.SetContent(Parent));
	EXPECT_FALSE(B.SetContent(Child));
	EXPECT_FALSE(A.SetContent(Other));
	EXPECT_EQ(Child->GetParent(), Parent);
	auto Snapshot = A.Update();
	EXPECT_TRUE(A.SetContent(Parent));
	EXPECT_EQ(A.Update(), Snapshot);
	ASSERT_TRUE(A.SetContent(nullptr));
	ASSERT_TRUE(B.SetContent(Parent));
	EXPECT_EQ(Child->GetParent(), Parent);
	std::weak_ptr<MPanel> Old = Parent;
	Parent.reset();
	ASSERT_TRUE(B.SetContent(nullptr));
	EXPECT_TRUE(Old.expired());
	EXPECT_EQ(Child->GetParent(), nullptr);
	EXPECT_TRUE(Other->AddChild(Child));
}

TEST_F(FMonaRetainedTests, NestedClipAndPickingShareLogicalEdges)
{
	FMonaWidgetRoot Root;
	auto Stack = std::make_shared<MVerticalBox>();
	auto First = std::make_shared<MBox>(FVector2f{60, 25}, 1);
	auto Second = std::make_shared<MBox>(FVector2f{40, 25}, 2);
	auto Nested = std::make_shared<MPanel>();
	ASSERT_TRUE(Nested->AddChild(Second));
	ASSERT_TRUE(Stack->AddChild(First));
	ASSERT_TRUE(Stack->AddChild(Nested));
	ASSERT_TRUE(Root.SetContent(Stack));
	ASSERT_TRUE(Root.SetSurface({100, 40}, 2));
	auto List = Root.Update();
	ASSERT_EQ(List->size(), 2u);
	EXPECT_EQ(Stack->GetCachedDesiredSize(), FVector2f(60, 50));
	EXPECT_EQ(List->at(1).Bounds.Max, FVector2f(100, 50));
	EXPECT_EQ(List->at(1).Clip.Min, FVector2f(0, 25));
	EXPECT_EQ(List->at(1).Clip.Max, FVector2f(100, 40));
	EXPECT_EQ(Root.Pick({0, 49}), First);
	EXPECT_EQ(Root.Pick({0, 50}), Second);
	EXPECT_FALSE(Root.Pick({0, 80}));
	EXPECT_FALSE(Root.Pick({200, 1}));
	ASSERT_TRUE(First->SetCollapsed(true));
	EXPECT_EQ(Root.Pick({0, 0}), Second);
	EXPECT_EQ(Stack->GetCachedDesiredSize(), FVector2f(40, 25));
	EXPECT_EQ(Root.Update()->size(), 1u);
	EXPECT_FALSE(Root.SetSurface({1, 1}, 0));
	ASSERT_TRUE(Root.SetSurface({}, 1));
	EXPECT_TRUE(Root.Update()->empty());
	EXPECT_FALSE(Root.Pick({0, 0}));
}

TEST_F(FMonaRetainedTests, UnchangedLeafSizeReusesArrangementAndTreeEditsDiscardPendingWork)
{
	FMonaWidgetRoot Root;
	auto Stack = std::make_shared<MVerticalBox>();
	auto A = std::make_shared<FCountingBox>(FVector2f{30, 20}, 1);
	auto B = std::make_shared<FCountingBox>(FVector2f{30, 20}, 2);
	Stack->AddChild(A);
	Stack->AddChild(B);
	Root.SetContent(Stack);
	Root.SetSurface({30, 40}, 1);
	Root.Update();
	A->Remeasure();
	A->Remeasure();
	Root.Update();
	EXPECT_EQ(A->Measures, 2);
	EXPECT_EQ(B->Measures, 1);
	EXPECT_EQ(A->Arrangements, 1);
	EXPECT_EQ(A->Paints, 2);
	A->Remeasure();
	ASSERT_TRUE(Stack->RemoveChild(A));
	A.reset();
	EXPECT_EQ(Root.Pick({5, 5}), B);
	B->Remeasure();
	Root.SetContent(nullptr);
	EXPECT_TRUE(Root.Update()->empty());
}

TEST_F(FMonaRetainedTests, IdleAndPaintOnlyChangesReuseLayout)
{
	FMonaWidgetRoot Root, Other;
	auto Box = std::make_shared<FCountingBox>(FVector2f{30, 20}, 1);
	auto Stack = std::make_shared<MVerticalBox>();
	ASSERT_TRUE(Stack->AddChild(Box));
	ASSERT_TRUE(Root.SetContent(Stack));
	ASSERT_TRUE(Root.SetSurface({80, 80}, 1));
	auto First = Root.Update();
	auto Independent = Other.Update();
	ASSERT_EQ(First->size(), 1u);
	Box->SetSize({30, 20});
	Box->SetColor(1);
	for (int Frame = 0; Frame < 120; ++Frame) EXPECT_EQ(Root.Update(), First);
	EXPECT_EQ(Box->Measures, 1);
	EXPECT_EQ(Box->Arrangements, 1);
	EXPECT_EQ(Box->Paints, 1);
	Box->SetColor(2);
	Box->SetColor(3);
	EXPECT_EQ(Root.GetSnapshot(), First);
	EXPECT_EQ(Root.Update()->at(0).Color, 3u);
	EXPECT_EQ(First->at(0).Color, 1u);
	EXPECT_EQ(Box->Measures, 1);
	EXPECT_EQ(Box->Arrangements, 1);
	EXPECT_EQ(Box->Paints, 2);
	Box->SetSize({30, 40});
	EXPECT_EQ(Root.Pick({10, 30}), Box);
	EXPECT_EQ(Root.Update()->at(0).Bounds.Max.y, 40);
	EXPECT_EQ(Box->Measures, 2);
	EXPECT_EQ(Box->Arrangements, 2);
	EXPECT_EQ(Box->Paints, 3);
	EXPECT_TRUE(Root.SetSurface({80, 80}, 2));
	EXPECT_EQ(Root.Pick({10, 60}), Box);
	EXPECT_EQ(Box->Measures, 3);
	EXPECT_EQ(Other.Update(), Independent);
}

namespace
{
	enum class EEditEvent { Begin, Preview, Commit, Cancel, Unchanged };

	class FDragBox final : public MBox
	{
	public:
		FDragBox() : MBox({40, 40}, 1) {}
		auto SupportsKeyboardFocus() const -> bool override { return true; }
		std::vector<EEditEvent> Trace;
		std::function<void()> OnBegin;
		std::function<void()> OnMove;
		std::function<void()> OnCancel;
		float Value = 5;

		auto OnInput(const FMonaInput& Event) -> FMonaReply override
		{
			if (Event.Type == EMonaInput::Down && !Original)
			{
				Original = Value;
				Trace.push_back(EEditEvent::Begin);
				if (OnBegin) OnBegin();
				return {.bHandled = true, .bFocus = true, .bCapture = true};
			}
			if (!Original) return {};
			if (Event.Type == EMonaInput::Move)
			{
				Value = Event.Position.x;
				Trace.push_back(EEditEvent::Preview);
				if (OnMove) OnMove();
				return {.bHandled = true};
			}
			if (Event.Type == EMonaInput::Up)
			{
				Trace.push_back(Value == *Original ? EEditEvent::Unchanged : EEditEvent::Commit);
				Original.reset();
				return {.bHandled = true};
			}
			if (Event.Type == EMonaInput::CaptureLost || Event.Type == EMonaInput::FocusLost
				|| (Event.Type == EMonaInput::KeyDown && Event.Key == EKey::Escape))
			{
				Value = *Original;
				Original.reset();
				Trace.push_back(EEditEvent::Cancel);
				if (OnCancel) OnCancel();
				return {.bHandled = true, .bRelease = true};
			}
			return {};
		}

	private:
		std::optional<float> Original;
	};

	class FBubblePanel final : public MPanel
	{
	public:
		auto OnInput(const FMonaInput& Event) -> FMonaReply override
		{
			return {.bHandled = Event.Type == EMonaInput::Move};
		}
	};
}

TEST_F(FMonaRetainedTests, DisabledBranchesOccludeAndLoseOwnershipWithoutRemeasure)
{
	struct FTarget : MBox
	{
		FTarget() : MBox({40, 40}, 1) {}
		int Presses = 0, Losses = 0;
		auto SupportsKeyboardFocus() const -> bool override { return true; }
		auto OnInput(const FMonaInput& Event) -> FMonaReply override
		{
			if (Event.Type == EMonaInput::CaptureLost) ++Losses;
			if (Event.Type != EMonaInput::Down) return {};
			++Presses;
			return {.bHandled = true, .bFocus = true, .bCapture = true};
		}
	};
	FMonaWidgetRoot Root;
	auto Layers = std::make_shared<MPanel>();
	auto Back = std::make_shared<FTarget>();
	auto Front = std::make_shared<MPanel>();
	auto Child = std::make_shared<FTarget>();
	auto Counter = std::make_shared<FCountingBox>(FVector2f{10, 10}, 1);
	Layers->AddChild(Counter);
	Layers->AddChild(Back);
	Layers->AddChild(Front);
	Front->AddChild(Child);
	Root.SetSurface({40, 40}, 1);
	Root.SetContent(Layers);
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Down, {4, 4}}));
	EXPECT_TRUE(Child->HasCapture() && Child->HasFocus());
	EXPECT_TRUE(Front->HasFocusWithin());
	EXPECT_FALSE(Front->HasFocus());
	EXPECT_EQ(Root.GetFocusCause(), EMonaFocusCause::Pointer);
	Front->SetEnabled(false);
	EXPECT_FALSE(Child->IsEffectivelyEnabled());
	EXPECT_TRUE(Child->IsEnabled());
	EXPECT_FALSE(Child->IsHovered());
	EXPECT_FALSE(Front->HasFocusWithin());
	EXPECT_FALSE(Root.SetFocus(Child));
	EXPECT_EQ(Child->Losses, 1);
	EXPECT_EQ(Root.Pick({4, 4}), Child);
	Root.Dispatch({EMonaInput::Down, {4, 4}});
	EXPECT_EQ(Back->Presses, 0);
	EXPECT_EQ(Child->Presses, 1);
	ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Tab}));
	EXPECT_EQ(Root.GetFocus(), Back);
	Child->SetEnabled(false);
	Front->SetEnabled(true);
	EXPECT_FALSE(Child->IsEffectivelyEnabled());
	Child->SetEnabled(true);
	const auto Snapshot = Root.Update();
	EXPECT_TRUE(Child->IsHovered());
	EXPECT_FALSE(Child->HasCapture());
	EXPECT_EQ(Root.GetFocus(), Back);
	Child->SetEnabled(true);
	EXPECT_EQ(Root.Update(), Snapshot);
	EXPECT_EQ(Counter->Measures, 1);
	EXPECT_EQ(Counter->Arrangements, 1);
}

TEST_F(FMonaRetainedTests, HoverTracksClippedPathsAndCaptureIndependently)
{
	struct FStack : MVerticalBox
	{
		int Changes = 0;
		auto OnHoverChanged(bool) -> void override { ++Changes; }
	};
	FMonaWidgetRoot Root;
	auto Stack = std::make_shared<FStack>();
	auto First = std::make_shared<FDragBox>();
	auto Second = std::make_shared<FDragBox>();
	Stack->AddChild(First);
	Stack->AddChild(Second);
	Root.SetSurface({40, 80}, 1);
	Root.SetContent(Stack);
	Root.Update();
	EXPECT_FALSE(Stack->IsHovered());
	Root.Dispatch({EMonaInput::Move, {10, 60}});
	EXPECT_TRUE(Second->IsHovered());
	Root.SetSurface({40, 80}, 2);
	const auto Snapshot = Root.Update();
	EXPECT_TRUE(First->IsHovered());
	EXPECT_FALSE(Second->IsHovered());
	Root.Dispatch({EMonaInput::Move, {11, 60}});
	EXPECT_EQ(Root.Update(), Snapshot);
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Down, {11, 60}}));
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Move, {12, 100}}));
	EXPECT_FALSE(First->IsHovered() || Second->IsHovered());
	EXPECT_TRUE(Stack->IsHovered());
	EXPECT_EQ(Stack->Changes, 1);
	Root.PointerLeave();
	EXPECT_FALSE(Stack->IsHovered());
	EXPECT_TRUE(First->HasCapture());
	Root.Dispatch({EMonaInput::Move, {12, 60}});
	EXPECT_TRUE(First->IsHovered());
	Root.LoseCapture();
	Root.LoseCapture();
	EXPECT_TRUE(First->HasFocus());
	EXPECT_FALSE(First->HasCapture());
	EXPECT_EQ(std::ranges::count(First->Trace, EEditEvent::Cancel), 1);
	First->SetCollapsed(true);
	Root.Update();
	EXPECT_FALSE(First->IsHovered());
	EXPECT_TRUE(Second->IsHovered());
	Root.CancelInteraction();
	Root.Update();
	EXPECT_FALSE(Second->IsHovered());
	EXPECT_EQ(Stack->Changes, 4);
}

TEST_F(FMonaRetainedTests, TopmostCapturesOutsideBoundsAndCommitsOnce)
{
	using enum EEditEvent;
	FMonaWidgetRoot Root;
	auto Overlay = std::make_shared<FBubblePanel>();
	auto Bottom = std::make_shared<FDragBox>();
	auto Top = std::make_shared<FDragBox>();
	ASSERT_TRUE(Overlay->AddChild(Bottom));
	ASSERT_TRUE(Overlay->AddChild(Top));
	ASSERT_TRUE(Root.SetSurface({40, 40}, 2));
	ASSERT_TRUE(Root.SetContent(Overlay));
	EXPECT_TRUE(Root.Dispatch({EMonaInput::Move}));
	EXPECT_TRUE(Root.Dispatch({EMonaInput::Down}));
	EXPECT_EQ(Root.GetCapture(), Top);
	EXPECT_TRUE(Root.Dispatch({EMonaInput::Move, {20, 0}}));
	EXPECT_TRUE(Root.Dispatch({EMonaInput::Move, {120, 0}}));
	EXPECT_TRUE(Root.Dispatch({EMonaInput::Up, {120, 0}}));
	EXPECT_EQ(Top->Value, 60);
	EXPECT_FALSE(Root.GetCapture());
	EXPECT_EQ(Root.GetFocus(), Top);
	EXPECT_TRUE(Root.Dispatch({EMonaInput::Down}));
	EXPECT_TRUE(Root.Dispatch({EMonaInput::Up}));
	EXPECT_TRUE(Bottom->Trace.empty());
	EXPECT_EQ(Top->Trace, (std::vector{Begin, Preview, Preview, Commit, Begin, Unchanged}));
}

TEST_F(FMonaRetainedTests, CancellationIsTerminalEvenDuringRemovalAndShutdown)
{
	using enum EEditEvent;
	FMonaWidgetRoot Other;
	auto Independent = std::make_shared<FDragBox>();
	ASSERT_TRUE(Other.SetSurface({10, 10}, 1));
	ASSERT_TRUE(Other.SetContent(Independent));
	ASSERT_TRUE(Other.Dispatch({EMonaInput::Down}));

	enum class EStop { Escape, Lost, Remove, Collapse, Shutdown, Replace };
	for (auto Stop : {EStop::Escape, EStop::Lost, EStop::Remove, EStop::Collapse, EStop::Shutdown, EStop::Replace})
	{
		SCOPED_TRACE(static_cast<int>(Stop));
		auto Box = std::make_shared<FDragBox>();
		auto Parent = std::make_shared<MPanel>();
		auto Tree = std::make_shared<MPanel>();
		auto Root = std::make_unique<FMonaWidgetRoot>();
		ASSERT_TRUE(Parent->AddChild(Box));
		ASSERT_TRUE(Tree->AddChild(Parent));
		ASSERT_TRUE(Root->SetSurface({40, 40}, 1));
		ASSERT_TRUE(Root->SetContent(Tree));
		ASSERT_TRUE(Root->Dispatch({EMonaInput::Down}));
		if (Stop == EStop::Remove)
		{
			Box->OnMove = [&] {
				EXPECT_TRUE(Tree->RemoveChild(Parent));
				EXPECT_EQ(Parent->GetParent(), Tree);
			};
			Box->OnCancel = [&] { Tree->RemoveChild(Parent); };
		}
		ASSERT_TRUE(Root->Dispatch({EMonaInput::Move, {20, 0}}));
		switch (Stop)
		{
		case EStop::Escape: EXPECT_TRUE(Root->Dispatch({EMonaInput::KeyDown, {}, EKey::Escape})); break;
		case EStop::Lost: Root->CancelInteraction(); break;
		case EStop::Remove: EXPECT_FALSE(Parent->GetParent()); break;
		case EStop::Collapse: EXPECT_TRUE(Parent->SetCollapsed(true)); break;
		case EStop::Shutdown: Root.reset(); break;
		case EStop::Replace: EXPECT_TRUE(Root->SetContent(nullptr)); break;
		}
		if (Root)
		{
			EXPECT_FALSE(Root->GetCapture());
			EXPECT_EQ(Root->GetFocus(), Stop == EStop::Escape ? Box : nullptr);
			EXPECT_FALSE(Root->Dispatch({EMonaInput::Up}));
			Root->CancelInteraction();
		}
		EXPECT_EQ(Box->Value, 5);
		EXPECT_EQ(Box->Trace, (std::vector{Begin, Preview, Cancel}));
		EXPECT_EQ(Other.GetFocus(), Independent);
		EXPECT_EQ(Other.GetCapture(), Independent);
	}
}

TEST_F(FMonaRetainedTests, LossCallbackCannotStealIncomingRootOrChild)
{
	struct FSlot final : MCompoundWidget
	{
		using MCompoundWidget::ReplaceContent;
	};
	for (bool bReplaceRoot : {false, true})
	{
		FMonaWidgetRoot Root, Other;
		auto Slot = std::make_shared<FSlot>();
		auto Drag = std::make_shared<FDragBox>();
		auto Incoming = std::make_shared<MBox>(FVector2f{10, 10}, 1);
		ASSERT_TRUE(Slot->ReplaceContent(Drag));
		ASSERT_TRUE(Root.SetContent(Slot));
		ASSERT_TRUE(Root.SetSurface({20, 20}, 1));
		ASSERT_TRUE(Root.Dispatch({EMonaInput::Down}));
		Drag->OnCancel = [&] { EXPECT_FALSE(Other.SetContent(Incoming)); };
		if (bReplaceRoot) EXPECT_TRUE(Root.SetContent(Incoming));
		else EXPECT_TRUE(Slot->ReplaceContent(Incoming));
		EXPECT_EQ(Root.Pick({1, 1}), Incoming);
		EXPECT_EQ(Drag->Trace, (std::vector{EEditEvent::Begin, EEditEvent::Cancel}));
		EXPECT_FALSE(Root.GetFocus());
		EXPECT_FALSE(Root.GetCapture());
	}
}

TEST_F(FMonaRetainedTests, RemovedRequesterDoesNotTakeFocus)
{
	struct FRemoveOnDown final : MWidget
	{
		auto SupportsKeyboardFocus() const -> bool override { return true; }
		auto OnInput(const FMonaInput& Event) -> FMonaReply override
		{
			if (Event.Type != EMonaInput::Down) return {};
			std::static_pointer_cast<MPanel>(GetParent())->RemoveChild(AsWidget());
			return {.bHandled = true, .bFocus = true, .bCapture = true};
		}
	};

	FMonaWidgetRoot Root;
	auto Overlay = std::make_shared<MPanel>();
	auto First = std::make_shared<FDragBox>();
	ASSERT_TRUE(Overlay->AddChild(First));
	ASSERT_TRUE(Root.SetContent(Overlay));
	ASSERT_TRUE(Root.SetSurface({20, 20}, 1));
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Down}));
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Up}));
	ASSERT_TRUE(Overlay->AddChild(std::make_shared<FRemoveOnDown>()));
	EXPECT_TRUE(Root.Dispatch({EMonaInput::Down}));
	EXPECT_EQ(Root.GetFocus(), First);
	EXPECT_FALSE(Root.GetCapture());
	EXPECT_EQ(Root.Pick({0, 0}), First);
}

TEST_F(FMonaRetainedTests, HoverRemovalReconcilesBeforeDeliveryAndCaptureCanTransfer)
{
	struct FProbe final : MBox
	{
		FProbe() : MBox({40, 40}, 1) {}
		std::function<void()> Enter;
		int Changes = 0, Losses = 0;
		auto SupportsKeyboardFocus() const -> bool override { return true; }
		auto OnHoverChanged(bool Inside) -> void override
		{
			++Changes;
			if (Inside && Enter) Enter();
		}
		auto OnInput(const FMonaInput& Event) -> FMonaReply override
		{
			if (Event.Type == EMonaInput::CaptureLost)
			{
				EXPECT_FALSE(HasCapture());
				++Losses;
			}
			const bool Capture = Event.Type == EMonaInput::Down || Event.Type == EMonaInput::KeyDown;
			return {.bHandled = Capture, .bCapture = Capture};
		}
	};
	FMonaWidgetRoot Root;
	auto Layers = std::make_shared<MPanel>();
	auto A = std::make_shared<FProbe>();
	auto B = std::make_shared<FProbe>();
	auto Overlay = std::make_shared<FProbe>();
	Layers->AddChild(A);
	Layers->AddChild(B);
	Layers->AddChild(Overlay);
	Root.SetSurface({40, 40}, 1);
	Root.SetContent(Layers);
	Overlay->Enter = [&] { Layers->RemoveChild(Overlay); };
	Root.Dispatch({EMonaInput::Move, {4, 4}});
	EXPECT_EQ(Overlay->Changes, 2);
	EXPECT_FALSE(Overlay->IsHovered());
	EXPECT_TRUE(B->IsHovered());
	ASSERT_TRUE(Root.SetFocus(A));
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Down, {4, 4}}));
	ASSERT_TRUE(B->HasCapture());
	ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Enter}));
	Root.Update();
	EXPECT_EQ(B->Losses, 1);
	EXPECT_TRUE(A->HasCapture());
	EXPECT_FALSE(B->IsHovered());
	EXPECT_TRUE(Layers->IsHovered());
	Root.LoseCapture();
	Root.Update();
	EXPECT_TRUE(B->IsHovered());
	EXPECT_EQ(A->Losses, 1);
}

TEST_F(FMonaRetainedTests, FocusRoutesCharactersIndependentlyAndRevalidatesTransfers)
{
	struct FField final : MBox
	{
		FField() : MBox({60, 24}, 1) {}
		using MWidget::RequestFocus;
		std::vector<FMonaInput> Events;
		std::function<void()> Lost;
		auto SupportsKeyboardFocus() const -> bool override { return true; }
		auto OnInput(const FMonaInput& Event) -> FMonaReply override
		{
			Events.push_back(Event);
			if (Event.Type == EMonaInput::FocusLost && Lost) Lost();
			if (Event.Type == EMonaInput::KeyDown && Event.Key == EKey::Tab) return {};
			return {.bHandled = true, .bFocus = Event.Type == EMonaInput::Down};
		}
	};
	FMonaWidgetRoot Root, Other;
	auto Stack = std::make_shared<MVerticalBox>();
	auto A = std::make_shared<FField>();
	auto B = std::make_shared<FField>();
	Stack->AddChild(A);
	Stack->AddChild(B);
	ASSERT_TRUE(Root.SetSurface({120, 80}, 1));
	ASSERT_TRUE(Root.SetContent(Stack));
	ASSERT_FALSE(Other.SetFocus(A));
	ASSERT_TRUE(Root.SetFocus(A));
	EXPECT_EQ(A->Events.back().Type, EMonaInput::FocusReceived);
	const auto Clean = Root.Update();
	ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::A, 0, EKeyModFlags::Control, true}));
	EXPECT_TRUE(A->Events.back().Has(EKeyModFlags::Control));
	EXPECT_TRUE(A->Events.back().bRepeat);
	for (uint32 Code : {0x4e2du, 0x1f680u})
	{
		ASSERT_TRUE(Root.Dispatch({.Type = EMonaInput::Character, .Codepoint = Code}));
		EXPECT_EQ(A->Events.back().Codepoint, Code);
		EXPECT_FALSE(Other.Dispatch({.Type = EMonaInput::Character, .Codepoint = Code}));
	}
	EXPECT_FALSE(Root.Dispatch({.Type = EMonaInput::Character, .Codepoint = 0xd800}));
	EXPECT_FALSE(Root.Dispatch({.Type = EMonaInput::Character, .Codepoint = 0x110000}));
	EXPECT_EQ(A->Events.size(), 4u);
	EXPECT_EQ(Root.Update(), Clean);
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Down, {4, 28}}));
	EXPECT_EQ(A->Events.back().FocusCause, EMonaFocusCause::Pointer);
	EXPECT_EQ(Root.GetFocus(), B);
	ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Tab, 0, EKeyModFlags::Shift}));
	EXPECT_EQ(A->Events.back().FocusCause, EMonaFocusCause::Navigation);
	// B -> C -> B supersedes the first pending receipt for B.
	auto C = std::make_shared<FField>();
	Stack->AddChild(C);
	B->Events.clear();
	A->Lost = [&] { C->RequestFocus(); B->RequestFocus(); };
	ASSERT_TRUE(Root.SetFocus(B));
	EXPECT_EQ(std::ranges::count(B->Events, EMonaInput::FocusReceived, &FMonaInput::Type), 1);
	EXPECT_EQ(std::ranges::count(C->Events, EMonaInput::FocusReceived, &FMonaInput::Type), 0);
	ASSERT_TRUE(Root.SetFocus(A));
	A->Lost = [&] { Stack->RemoveChild(B); };
	EXPECT_FALSE(Root.SetFocus(B));
	EXPECT_FALSE(Root.GetFocus());
	EXPECT_EQ(B->Events.back().FocusCause, EMonaFocusCause::Cancel);
	EXPECT_FALSE(Root.SetFocus(B));
	ASSERT_TRUE(Stack->SetCollapsed(true));
	EXPECT_FALSE(Root.SetFocus(A));
}

TEST_F(FMonaRetainedTests, FocusRequestsCannotSurviveIneligibilityRecyclingOrHostCancellation)
{
	struct FField final : MBox
	{
		FField() : MBox({60, 20}, 1) {}
		using MWidget::RequestFocus;
		bool Eligible = true;
		int Receipts = 0, Losses = 0;
		std::function<void()> Lost;
		auto SupportsKeyboardFocus() const -> bool override { return Eligible; }
		auto OnInput(const FMonaInput& Event) -> FMonaReply override
		{
			if (Event.Type == EMonaInput::FocusReceived) ++Receipts;
			if (Event.Type == EMonaInput::FocusLost)
			{
				++Losses;
				EXPECT_FALSE(HasFocus());
				if (Lost) Lost();
			}
			if (Event.Type == EMonaInput::Down) return {.bHandled = true, .bFocus = true};
			return {};
		}
	};
	FMonaWidgetRoot Root;
	auto Parent = std::make_shared<MPanel>();
	auto Row = std::make_shared<MVerticalBox>();
	auto A = std::make_shared<FField>();
	auto B = std::make_shared<FField>();
	auto C = std::make_shared<FField>();
	Parent->AddChild(Row);
	Row->AddChild(A);
	Row->AddChild(B);
	Row->AddChild(C);
	Root.SetSurface({60, 40}, 1);
	Root.SetContent(Parent);
	ASSERT_TRUE(Root.SetFocus(A));
	ASSERT_TRUE(Root.SetFocus(A));
	EXPECT_EQ(A->Receipts, 1);
	EXPECT_TRUE(Parent->HasFocusWithin());
	A->Eligible = false;
	EXPECT_FALSE(Root.SetFocus(A));
	A->Eligible = true;
	B->Eligible = false;
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Down, {2, 22}}));
	EXPECT_EQ(Root.GetFocus(), A);
	B->Eligible = true;
	A->Lost = [&] {
		EXPECT_EQ(Root.GetFocus(), B);
		B->Eligible = false;
	};
	EXPECT_FALSE(Root.SetFocus(B));
	EXPECT_EQ(B->Receipts, 0);
	EXPECT_EQ(B->Losses, 1);
	EXPECT_FALSE(Root.GetFocus());
	ASSERT_TRUE(Root.SetFocus(C)); // Offscreen but mounted.
	C->Lost = [&] {
		Row->RemoveChild(A);
		Row->AddChild(A);
		A->RequestFocus();
	};
	B->Eligible = true;
	ASSERT_TRUE(Root.SetFocus(B));
	EXPECT_EQ(A->Receipts, 1);
	B->Lost = [&] { A->RequestFocus(); };
	Root.CancelInteraction();
	EXPECT_FALSE(Root.GetFocus());
	EXPECT_EQ(B->Losses, 2);
}

TEST_F(FMonaRetainedTests, NavigationDoesNotAdvanceAgainAfterLayoutRedirectsFocus)
{
	struct FStop final : MBox
	{
		FStop() : MBox({20, 20}, 1) {}
		auto SupportsKeyboardFocus() const -> bool override { return true; }
		auto OnHoverChanged(bool Inside) -> void override { if (Inside) RequestFocus(); }
	};
	FMonaWidgetRoot Root;
	auto Group = std::make_shared<MVerticalBox>();
	auto A = std::make_shared<FStop>();
	auto B = std::make_shared<FStop>();
	Group->AddChild(A);
	Group->AddChild(B);
	Root.SetSurface({40, 20}, 1);
	Root.SetContent(Group);
	Root.Dispatch({EMonaInput::Move, {10, 30}});
	ASSERT_TRUE(Root.SetFocus(A));
	Root.SetSurface({40, 40}, 1);
	EXPECT_FALSE(Root.Navigate(EMonaNavigation::Next));
	EXPECT_EQ(Root.GetFocus(), B);
	Root.SetSurface({40, 20}, 1);
	Root.Update();
	ASSERT_TRUE(Root.SetFocus(A));
	Root.SetSurface({40, 40}, 1);
	EXPECT_FALSE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Tab}));
	EXPECT_EQ(Root.GetFocus(), B);
}

TEST_F(FMonaRetainedTests, SemanticActionsCarrySourceWithoutSynthesizingKeys)
{
	struct FStop final : MBox
	{
		FStop() : MBox({40, 20}, 1) {}
		std::vector<FMonaInput> Events;
		mutable EMonaInputSource NavigationSource = EMonaInputSource::Direct;
		auto SupportsKeyboardFocus() const -> bool override { return true; }
		auto OnInput(const FMonaInput& Event) -> FMonaReply override
		{
			Events.push_back(Event);
			if (Event.Type == EMonaInput::Down) return {.bHandled = true, .bFocus = true};
			if (Event.GetAction() == EMonaAction::Accept)
				return {.bHandled = true, .Navigation = EMonaNavigation::Next};
			return {};
		}
		auto OnNavigation(EMonaNavigation, EMonaInputSource Source) const -> FMonaNavigationReply override
		{
			NavigationSource = Source;
			return {};
		}
	};
	auto A = std::make_shared<FStop>();
	auto B = std::make_shared<FStop>();
	auto Stack = std::make_shared<MVerticalBox>();
	Stack->AddChild(A);
	Stack->AddChild(B);
	FMonaWidgetRoot Root;
	Root.SetContent(Stack);
	Root.SetSurface({40, 40}, 1);
	ASSERT_TRUE(Root.Navigate(EMonaNavigation::Next));
	ASSERT_EQ(A->Events.back().Source, EMonaInputSource::Direct);
	ASSERT_FALSE(Root.Dispatch({.Type = EMonaInput::Action}));
	ASSERT_EQ(A->Events.size(), 1u);
	ASSERT_TRUE(Root.Dispatch({.Type = EMonaInput::Action, .Source = EMonaInputSource::Gamepad,
		.Action = EMonaAction::Accept}));
	ASSERT_EQ(A->Events.size(), 3u);
	EXPECT_EQ(A->Events[1].Type, EMonaInput::Action);
	EXPECT_EQ(A->Events[1].Key, EKey::None);
	EXPECT_EQ(A->Events[1].Source, EMonaInputSource::Gamepad);
	EXPECT_EQ(A->NavigationSource, EMonaInputSource::Gamepad);
	EXPECT_EQ(A->Events.back().Source, EMonaInputSource::Gamepad);
	ASSERT_EQ(Root.GetFocus(), B);
	EXPECT_EQ(B->Events.back().Source, EMonaInputSource::Gamepad);
	EXPECT_EQ(B->Events.back().FocusCause, EMonaFocusCause::Navigation);
	ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Tab}));
	EXPECT_EQ(B->NavigationSource, EMonaInputSource::Keyboard);
	EXPECT_EQ(A->Events.back().Source, EMonaInputSource::Keyboard);
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Down, {5, 25}}));
	EXPECT_EQ(B->Events.back().Source, EMonaInputSource::Pointer);
	ASSERT_TRUE(Root.Navigate(EMonaNavigation::Previous, EMonaInputSource::Gamepad));
	EXPECT_EQ(B->NavigationSource, EMonaInputSource::Gamepad);
	EXPECT_EQ(A->Events.back().Source, EMonaInputSource::Gamepad);
}

TEST_F(FMonaRetainedTests, NavigationBubblesBeforeDefaultsAndHonorsLogicalBoundaries)
{
	struct FStop final : MBox
	{
		FStop() : MBox({20, 20}, 1) {}
		using MWidget::RequestFocus;
		bool Eat = false;
		std::function<void()> Redirect;
		auto SupportsKeyboardFocus() const -> bool override { return true; }
		auto OnInput(const FMonaInput& Event) -> FMonaReply override
		{
			if (Event.Type != EMonaInput::KeyDown) return {};
			if (Event.Key == EKey::Tab && Redirect) Redirect();
			if (Event.Key == EKey::A) return {.bHandled = true, .Navigation = EMonaNavigation::Next};
			return {.bHandled = Eat};
		}
	};
	struct FGroup final : MPanel
	{
		FMonaNavigationReply Rule;
		auto OnNavigation(EMonaNavigation, EMonaInputSource) const -> FMonaNavigationReply override { return Rule; }
	};
	FMonaWidgetRoot Root, Other;
	auto Stack = std::make_shared<MVerticalBox>();
	auto Group = std::make_shared<FGroup>();
	auto A = std::make_shared<FStop>();
	auto B = std::make_shared<FStop>();
	auto C = std::make_shared<FStop>();
	auto Foreign = std::make_shared<FStop>();
	Other.SetContent(Foreign);
	Root.SetSurface({100, 100}, 1);
	Root.SetContent(Stack);
	auto Tab = [&](EKeyModFlags Mods = EKeyModFlags::None) {
		return Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Tab, 0, Mods});
	};
	EXPECT_FALSE(Tab());
	Stack->AddChild(Group);
	Group->AddChild(A);
	EXPECT_TRUE(Tab(EKeyModFlags::Shift));
	EXPECT_TRUE(Tab());
	EXPECT_EQ(Root.GetFocus(), A);
	Group->AddChild(B);
	Stack->AddChild(C);
	A->Eat = true;
	EXPECT_TRUE(Tab());
	EXPECT_EQ(Root.GetFocus(), A);
	A->Eat = false;
	for (auto Mod : {EKeyModFlags::Control, EKeyModFlags::Alt, EKeyModFlags::Super}) EXPECT_FALSE(Tab(Mod));
	EXPECT_FALSE(Root.Dispatch({EMonaInput::KeyUp, {}, EKey::Tab}));
	EXPECT_FALSE(Root.Dispatch({.Type = EMonaInput::Character, .Codepoint = 9}));
	EXPECT_EQ(Root.GetFocus(), A);
	ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::A}));
	EXPECT_EQ(Root.GetFocus(), B);
	Group->Rule = {EMonaNavigationRule::Stop};
	EXPECT_TRUE(Tab());
	EXPECT_EQ(Root.GetFocus(), B);
	Group->Rule = {EMonaNavigationRule::Wrap};
	EXPECT_TRUE(Tab());
	EXPECT_EQ(Root.GetFocus(), A);
	EXPECT_TRUE(Tab(EKeyModFlags::Shift));
	EXPECT_EQ(Root.GetFocus(), B);
	Group->Rule = {EMonaNavigationRule::Explicit, Foreign};
	EXPECT_FALSE(Tab());
	EXPECT_EQ(Root.GetFocus(), B);
	Other.SetContent({});
	Foreign.reset();
	EXPECT_FALSE(Tab());
	EXPECT_EQ(Root.GetFocus(), B);
	Group->Rule = {EMonaNavigationRule::Explicit, C};
	C->SetEnabled(false);
	EXPECT_FALSE(Tab());
	C->SetEnabled(true);
	ASSERT_TRUE(Tab());
	EXPECT_EQ(Root.GetFocus(), C);
	ASSERT_TRUE(Tab());
	EXPECT_EQ(Root.GetFocus(), A);
	Group->Rule = {};
	A->Redirect = [&] { C->RequestFocus(); };
	Tab();
	EXPECT_EQ(Root.GetFocus(), C);
	Group->SetCollapsed(true);
	EXPECT_TRUE(Tab(EKeyModFlags::Shift));
	EXPECT_EQ(Root.GetFocus(), C);
}

TEST_F(FMonaRetainedTests, HostCancellationDuringDownInvalidatesPendingReply)
{
	FMonaWidgetRoot Root;
	auto Box = std::make_shared<FDragBox>();
	Box->OnBegin = [&] { Root.CancelInteraction(); };
	ASSERT_TRUE(Root.SetSurface({20, 20}, 1));
	ASSERT_TRUE(Root.SetContent(Box));
	EXPECT_TRUE(Root.Dispatch({EMonaInput::Down}));
	EXPECT_FALSE(Root.GetFocus());
	EXPECT_FALSE(Root.GetCapture());
	EXPECT_EQ(Box->Trace, (std::vector{EEditEvent::Begin, EEditEvent::Cancel}));
}
