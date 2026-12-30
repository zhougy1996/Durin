#include "Framework/Application/SlateApplication.h"
#include "ApplicationCoreGlobals.h"
#include "CoreGlobals.h"
#include "Widgets/MControls.h"
#include "Widgets/MTableView.h"
#include "Widgets/MTileView.h"
#include "Widgets/MWidgetSwitcher.h"
#include "Framework/MultiBox/MultiBoxBuilder.h"
#include "Widgets/MTreeExpander.h"
#include "Widgets/MTreeView.h"
#include "Widgets/MonaWidgetRoot.h"

#include <gtest/gtest.h>

namespace
{
	using namespace Durin;

	class MLifecycleRow final : public MTableRow
	{
	public:
		auto Build(bool Tree) -> void
		{
			auto Box = MNew<MHorizontalBox>({});
			if (Tree) Box->AddSlot({.Content = MNew<MTreeExpander>({})});
			Box->AddSlot({.Content = MNew<MLabel>({.Text = "+"})});
			Box->AddSlot({.Content = Name, .Placement = FMonaBoxSize::Fill()});
			Box->AddSlot({.Content = MNew<MLabel>({.Text = "Item"})});
			SetContent(Box);
		}

		auto Bind(FMonaListItemId Item) -> void { Name->SetText(std::format("Row {:04}", Item.Value)); }

	private:
		std::shared_ptr<MLabel> Name = MNew<MLabel>({.Text = ""});
	};

	TEST(MonaVirtualizedWidgetTests, TabThroughRowsSkipsDisabledControlsOnFirstLayout)
	{
		auto List = MNew<MListView<int32>>({.ItemHeight = 32, .OnGenerateRow = [](int32 Index, const std::shared_ptr<MTableViewBase>&) {
			auto Button = MNew<MButton>({.Caption = std::to_string(Index)});
			Button->SetEnabled(TAttribute<bool>::CreateLambda([Index] { return Index != 1; }));
			return Button;
		}});
		List->SetTabThroughRows(true);
		List->SetItemsSource({4});
		FMonaWidgetRoot Root;
		ASSERT_TRUE(Root.SetSurface({120, 64}, 1));
		ASSERT_TRUE(Root.SetContent(List));
		Root.Update();
		ASSERT_TRUE(List->GetVisibleRow(1));
		EXPECT_FALSE(List->GetVisibleRow(1)->IsEnabled());
		ASSERT_TRUE(Root.SetFocus(List->GetVisibleRow(0)));
		ASSERT_TRUE(Root.Navigate(EMonaNavigation::Next));
		ASSERT_TRUE(Root.GetFocus());
		EXPECT_EQ(Root.GetFocus(), List->GetVisibleRow(2));
		ASSERT_TRUE(Root.Navigate(EMonaNavigation::Previous));
		EXPECT_EQ(Root.GetFocus(), List->GetVisibleRow(0));
	}

	TEST(MonaVirtualizedWidgetTests, TabCrossesNonFocusablePagesAndExitsAtTheBoundary)
	{
		auto List = MNew<MListView<int32>>({.ItemHeight = 32, .OnGenerateRow = [](int32 Index, const std::shared_ptr<MTableViewBase>&) -> std::shared_ptr<MWidget> {
			if (Index == 2) return MNew<MLabel>({.Text = "Read only"});
			if (Index == 3 || Index == 5) return MNew<MSizeBox>({});
			auto Button = MNew<MButton>({.Caption = std::to_string(Index)});
			Button->SetEnabled(Index != 1);
			return Button;
		}});
		ASSERT_TRUE(List->SetItemsSource({6}));
		auto Form = MNew<MVerticalBox>({});
		auto After = MNew<MButton>({.Caption = "After"});
		Form->AddSlot({.Content = List, .Placement = {.Limits = {32, 32}}});
		Form->AddSlot({.Content = After});
		FMonaWidgetRoot Root;
		ASSERT_TRUE(Root.SetSurface({160, 96}, 1));
		ASSERT_TRUE(Root.SetContent(Form));
		Root.Update();
		ASSERT_TRUE(Root.SetFocus(List->GetVisibleRow(0)));
		ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Tab}));
		EXPECT_EQ(Root.GetFocus(), After);
		List->SetTabThroughRows(true);
		ASSERT_TRUE(Root.SetFocus(List->GetVisibleRow(0)));
		auto Tab = [&] { return Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Tab}); };
		ASSERT_TRUE(Tab());
		ASSERT_TRUE(Root.GetFocus());
		EXPECT_EQ(Root.GetFocus(), List->GetVisibleRow(4));
		ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Tab, 0, EKeyModFlags::Shift}));
		ASSERT_TRUE(Root.GetFocus());
		EXPECT_EQ(Root.GetFocus(), List->GetVisibleRow(0));
		ASSERT_TRUE(Tab());
		ASSERT_TRUE(Tab());
		EXPECT_EQ(Root.GetFocus(), After);
	}

	TEST(MonaVirtualizedWidgetTests, VirtualTabStopsWhenAnotherActionTakesOver)
	{
		FMonaWidgetRoot Root;
		std::function<void()> Interrupt;
		auto List = MNew<MListView<int32>>({.ItemHeight = 32, .OnGenerateRow = [&](int32 Index, const std::shared_ptr<MTableViewBase>&) {
			if (Index == 2 && Interrupt) std::exchange(Interrupt, {})();
			auto Button = MNew<MButton>({.Caption = std::to_string(Index)});
			Button->SetEnabled(Index != 1);
			return Button;
		}});
		List->SetTabThroughRows(true);
		ASSERT_TRUE(List->SetItemsSource({4}));
		auto Form = MNew<MVerticalBox>({});
		auto Other = MNew<MButton>({.Caption = "Other"});
		Form->AddSlot({.Content = List, .Placement = {.Limits = {32, 32}}});
		Form->AddSlot({.Content = Other});
		ASSERT_TRUE(Root.SetSurface({160, 96}, 1) && Root.SetContent(Form));
		Root.Update();
		ASSERT_TRUE(Root.Dispatch({EMonaInput::Down, {8, 8}}));
		ASSERT_TRUE(Root.GetCapture());
		EXPECT_FALSE(Root.Navigate(EMonaNavigation::Next));
		Root.LoseCapture();
		ASSERT_TRUE(Root.SetFocus(List->GetVisibleRow(0)));
		Interrupt = [&] { Root.SetFocus(Other); };
		ASSERT_TRUE(Root.Navigate(EMonaNavigation::Next));
		EXPECT_EQ(Root.GetFocus(), Other);

		List->SetScrollOffset(0);
		Root.Update();
		ASSERT_TRUE(Root.SetFocus(List->GetVisibleRow(0)));
		Interrupt = [&] { List->SetItemsSource({1}); };
		ASSERT_TRUE(Root.Navigate(EMonaNavigation::Next));
		Root.Update();
		EXPECT_FALSE(Root.GetFocus());
		EXPECT_TRUE(List->GetVisibleRow(0));
	}

	TEST(MonaVirtualizedWidgetTests, TilesNavigateAndReflowByItemWithoutBuildingTheWholeSource)
	{
		std::vector<FMonaListItemId> Items;
		for (uint64 I = 1; I <= 100003; ++I) Items.push_back({I});
		int Generated = 0, Released = 0;
		auto Tiles = MNew<MTileView>({.ItemWidth = 80, .ItemHeight = 20,
			.ListItemsSource = FMonaListItemsSource::Create(Items),
			.OnGenerateTile = [&](FMonaListItemId, const std::shared_ptr<MTableViewBase>&) {
				++Generated;
				return MNew<MTableRowBase>({});
			},
			.OnTileReleased = [&](const auto& Card) {
				EXPECT_FALSE(Card->IsMounted());
				++Released;
			},
			.SelectionMode = EMonaSelectionMode::Multi
		});
		FMonaWidgetRoot Root;
		ASSERT_TRUE(Root.SetSurface({320, 40}, 1.25f) && Root.SetContent(Tiles));
		Root.Update();
		ASSERT_TRUE(Root.SetFocus(Tiles));
		auto Key = [&](EKey Code) {
			EXPECT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, Code}));
			Root.Update();
		};
		Key(EKey::Home);
		Key(EKey::Right);
		Key(EKey::Down);
		EXPECT_TRUE(Tiles->GetSelection().IsSelected({6}));
		auto Sixth = Tiles->GetVisibleRow(FMonaListItemId{6});
		ASSERT_TRUE(Sixth);
		ASSERT_TRUE(Root.SetSurface({160, 40}, 1.f));
		Root.Update();
		EXPECT_EQ(Tiles->GetVisibleRow(FMonaListItemId{6}), Sixth);
		Key(EKey::Down);
		EXPECT_TRUE(Tiles->GetSelection().IsSelected({8}));
		Key(EKey::End);
		ASSERT_TRUE(Tiles->GetVisibleRow(Items.back()));
		EXPECT_TRUE(Tiles->GetSelection().IsSelected(Items.back()));
		EXPECT_GT(Released, 0);
		EXPECT_LT(Generated, 100);
		ASSERT_TRUE(Tiles->SetScrollOffset(1000));
		Root.Update();
		auto Anchor = Tiles->CaptureScrollAnchor();
		ASSERT_TRUE(Root.SetSurface({400, 40}, 1.f));
		Root.Update();
		EXPECT_TRUE(Tiles->GetVisibleRow(Anchor.Item));
		EXPECT_FALSE(Tiles->GetVisibleRow(Items.back()));
	}

	TEST(MonaVirtualizedWidgetTests, SwitchingPagesRetainsDraftAndStopsInactiveInteraction)
	{
		double Now = 1;
		FMonaWidgetRoot Root([&] { return Now; });
		auto First = MNew<MButton>({.Caption = "Draft"});
		auto Second = MNew<MButton>({.Caption = "Other"});
		auto Pages = MNew<MWidgetSwitcher>({.Slots = {{First}, {Second}}});
		ASSERT_TRUE(Pages && Root.SetSurface({200, 80}, 1.f) && Root.SetContent(Pages));
		Root.Update();
		ASSERT_TRUE(Root.SetFocus(First));
		int Calls = 0;
		auto Timer = Root.ScheduleOnce(*First, Now + .1, [&](double) { ++Calls; });
		ASSERT_TRUE(Timer.IsActive());
		First->SetText("Unsaved");
		ASSERT_TRUE(Pages->SetActiveWidgetIndex(1));
		Root.Update();
		EXPECT_FALSE(Root.GetFocus());
		EXPECT_FALSE(First->IsMounted());
		EXPECT_TRUE(Second->IsMounted());
		EXPECT_FALSE(Pages->SetActiveWidgetIndex(2));
		Now += 1;
		Root.PumpActiveTimers(Now);
		EXPECT_EQ(Calls, 0);
		ASSERT_TRUE(Pages->SetActiveWidgetIndex(0));
		Root.Update();
		EXPECT_TRUE(First->IsMounted());
		EXPECT_FALSE(Timer.IsActive());
		EXPECT_EQ(First->GetCaption(), "Unsaved");
	}

	TEST(MonaVirtualizedWidgetTests, NarrowToolbarRunsClippedCommandsThroughOverflow)
	{
		int Calls = 0;
		FMultiBoxBuilder Builder;
		ASSERT_TRUE(Builder.AddSection("Document", {{"Save current document", {.Execute = [&] { ++Calls; }}}}));
		std::shared_ptr<MButton> Button;
		auto Bar = Builder.MakeToolBar([&](const FMenuEntryBlock& Entry) {
			Button = MNew<MButton>({.Caption = Entry.GetLabel(false), .OnClick = [Entry] { Entry.Execute(); }});
			return Button;
		});
		FMonaWidgetRoot Root;
		ASSERT_TRUE(Bar && Button && Root.SetSurface({500, 32}, 1.f) && Root.SetContent(Bar));
		Root.SetPopupWorkArea(FMonaRect{{0, 0}, {500, 300}});
		Root.Update();
		ASSERT_TRUE(Button->GetArrangedGeometry().IsArranged());
		ASSERT_TRUE(Root.SetSurface({80, 32}, 1.f));
		Root.Update();
		EXPECT_FALSE(Button->GetArrangedGeometry().IsArranged());
		Root.Dispatch({EMonaInput::Down, {12, 16}});
		Root.Dispatch({EMonaInput::Up, {12, 16}});
		Root.Update();
		ASSERT_TRUE(Root.GetPopupAnchor());
		Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Down});
		Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Enter});
		EXPECT_EQ(Calls, 1);
		EXPECT_FALSE(Root.GetPopupAnchor());
	}

	TEST(MonaVirtualizedWidgetTests, ScopedCommandsExpireInExistingMenusAndStayLocalToTheWindow)
	{
		FMultiBoxBuilder A, B;
		ASSERT_TRUE(A.AddSection("File", {}));
		ASSERT_TRUE(B.AddSection("File", {}));
		int Calls = 0;
		auto Extension = A.Extend("File", {{"Export", {.Execute = [&] { ++Calls; }}}});
		ASSERT_TRUE(Extension);
		auto Open = A.MakeMenu("File");
		ASSERT_EQ(Open.size(), 1u);
		EXPECT_TRUE(B.MakeMenu("File").empty());
		Open.front().Execute();
		EXPECT_EQ(Calls, 1);
		Extension.reset();
		EXPECT_FALSE(Open.front().GetState().bVisible);
		Open.front().Execute();
		EXPECT_EQ(Calls, 1);
		EXPECT_TRUE(A.MakeMenu("File").empty());
	}

	TEST(MonaVirtualizedWidgetTests, MeasuredRowsUseBoundTextOnFirstLayout)
	{
		const FMonaListItemId Items[] = {{1}, {2}};
		const std::string Text = "A label wide enough to wrap across several lines";
		auto List = MNew<MListView<FMonaListItemId>>({.ItemHeight = 12, .ListItemsSource = FMonaListItemsSource::Create(Items),
			.OnGenerateRow = [&](FMonaListItemId Id, const std::shared_ptr<MTableViewBase>&) {
				auto Caption = Id.Value == 1 ? TAttribute<std::string>::CreateLambda([&] { return Text; })
					: TAttribute<std::string>(Text);
				return MNew<MWrappedLabel>({.Text = std::move(Caption)});
			}});
		List->EnableMeasuredRows();
		FMonaWidgetRoot Root;
		ASSERT_TRUE(Root.SetSurface({120, 400}, 1) && Root.SetContent(List));
		Root.Update();
		const float First = List->GetLineOffset(1);
		EXPECT_GT(First, 24.f);
		EXPECT_FLOAT_EQ(List->GetContentHeight(), 2 * First);
	}

	TEST(MonaVirtualizedWidgetTests, MeasuredRowsKeepHeightsByIdentityAndRespectExactEdges)
	{
		const FMonaListItemId Items[] = {{1}, {2}, {3}, {4}};
		auto List = MNew<MListView<FMonaListItemId>>({.ItemHeight = 20, .ListItemsSource = FMonaListItemsSource::Create(Items),
			.OnGenerateRow = [](FMonaListItemId Id, const std::shared_ptr<MTableViewBase>&) {
				auto Box = MNew<MSizeBox>({});
				Box->SetContent(std::make_shared<MLeafWidget>());
				Box->SetConstraints({}, {.Override = Id.Value == 2 ? 60.f : 10.f});
				return Box;
			}});
		List->EnableMeasuredRows();
		FMonaWidgetRoot Root;
		ASSERT_TRUE(Root.SetSurface({300, 80}, 1) && Root.SetContent(List));
		Root.Update();
		EXPECT_FLOAT_EQ(List->GetContentHeight(), 120.f);
		EXPECT_EQ(List->GetRealizedRows().size(), 2u);
		EXPECT_EQ(List->GetLineAtOffset(79), 1);
		EXPECT_EQ(List->GetLineAtOffset(80), 2);
		const FMonaListItemId Reordered[] = {{2}, {4}, {1}};
		ASSERT_TRUE(List->SetItemsSource(FMonaListItemsSource::Create(Reordered)));
		EXPECT_FLOAT_EQ(List->GetLineOffset(1), 60.f);
		ASSERT_TRUE(List->RequestScrollIntoView({1}));
		Root.Update();
		EXPECT_FLOAT_EQ(List->GetOffset(), 20.f);
		EXPECT_TRUE(List->GetVisibleRow(FMonaListItemId{1}));
	}

	TEST(MonaVirtualizedWidgetTests, RestoresViewportAcrossRefreshes)
	{
		ASSERT_FALSE(Mona::FSlateApplication::IsInitialized());
		struct FRestoreApplication
		{
			std::shared_ptr<FGenericApplication> Previous = GApp;
			bool Exit = GIsRequestingExit;
			~FRestoreApplication()
			{
				Mona::FSlateApplication::Shutdown();
				GApp = std::move(Previous);
				GIsRequestingExit = Exit;
			}
		} Restore;
		Mona::FSlateApplication::Create();

		std::vector<FMonaListItemId> Items;
		std::vector<FMonaTreeItemsSource::FItem> Nodes;
		for (uint64 Id = 1; Id <= 1000; ++Id)
		{
			Items.push_back({Id});
			Nodes.push_back({{Id}, {Id == 1 ? 0 : 1 + (Id - 2) / 4}});
		}
		const auto All = FMonaListItemsSource::Create(Items);
		const auto One = FMonaListItemsSource::Create(std::span(Items).first(1));
		const auto Forest = FMonaTreeItemsSource::Create(Nodes);
		const auto Single = FMonaTreeItemsSource::Create(std::span(Nodes).first(1));
		const std::vector<FMonaListItemId> Branches(Items.begin(), Items.begin() + 250);
		for (bool IsTree : {false, true})
		{
			const auto* View = IsTree ? "tree" : "list";
			SCOPED_TRACE(View);
			auto Generate = [&](FMonaListItemId Id, const std::shared_ptr<MTableViewBase>&) {
				auto Row = std::make_shared<MLifecycleRow>();
				Row->Build(IsTree);
				Row->Bind(Id);
				return Row;
			};
			auto Tree = IsTree ? MNew<MTreeView>({.ItemHeight = 28, .TreeItemsSource = Forest, .OnGenerateRow = Generate}) : nullptr;
			auto Flat = IsTree ? nullptr : MNew<MListView<FMonaListItemId>>({.ItemHeight = 28, .ListItemsSource = All, .OnGenerateRow = Generate});
			std::shared_ptr<MListViewBase> List = Flat;
			if (Tree) List = Tree;
			ASSERT_TRUE(List->SetSelectionMode(EMonaSelectionMode::Single));
			FMonaWidgetRoot Root;
			ASSERT_TRUE(Root.SetSurface({480, 560}, 1));
			ASSERT_TRUE(Root.SetContent(MNew<MTableView>({.Body = List})));
			if (Tree) Tree->SetExpandedItems(Branches);
			Root.Update();
			ASSERT_TRUE(List->GetVisibleRow(0));

			for (int Pass = 0; Pass < 2; ++Pass)
			{
				auto Step = [&](const char* Action, int32 LastVisibleRow, auto Apply) {
					const bool Accepted = Apply();
					Root.Update();
					EXPECT_TRUE(Accepted) << Action;
					EXPECT_TRUE(List->GetVisibleRow(LastVisibleRow - 1)) << Action;
					EXPECT_LT(List->GetRealizedRows().size(), Items.size());
				};
				Step("paint", 20, [&] { return List->SetSelection({1}); });
				Step("scroll", 25, [&] { return List->SetScrollOffset(5 * 28.f); });
				Step("back", 20, [&] { return List->SetScrollOffset(0); });
				Step("narrow", 1, [&] { return Tree ? Tree->SetTreeItemsSource(Single) : Flat->SetItemsSource(One); });
				Step("restore", 20, [&] {
					if (!Tree) return Flat->SetItemsSource(All);
					if (!Tree->SetTreeItemsSource(Forest)) return false;
					Tree->SetExpandedItems(Branches);
					return true;
				});
				if (Tree)
				{
					Step("collapse", 1, [&] { return Tree->ClearExpandedItems(); });
					Step("expand", 20, [&] { return Tree->SetItemExpansion({1}, true, true); });
				}
				EXPECT_EQ(List->GetItems().size(), Items.size());
				EXPECT_TRUE(List->GetSelection().IsSelected({1}));
				List->ClearSelection();
				Root.Update();
			}
		}
	}
}
