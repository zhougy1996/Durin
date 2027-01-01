#include "Framework/Application/SlateApplication.h"
#include "ApplicationCoreGlobals.h"
#include "CoreGlobals.h"
#include "Widgets/MButton.h"
#include "Widgets/MLabel.h"
#include "Widgets/MIndexListView.h"
#include "Widgets/MListView.h"
#include "Widgets/SMenuAnchor.h"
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

	TEST(MonaVirtualizedWidgetTests, TabThroughRowsSkipsDisabledControlsOnFirstLayout)
	{
		auto List = MNew<MIndexListView>({.ItemHeight = 32, .OnGenerateRow = [](int32 Index, const std::shared_ptr<MTableViewBase>&) {
			auto Button = MNew<MButton>({.Caption = std::to_string(Index)});
			Button->SetEnabled(TAttribute<bool>::CreateLambda([Index] { return Index != 1; }));
			return MNew<MTableRowBase>({.Content = Button});
		}});
		List->SetTabThroughRows(true);
		List->SetItemCount(4);
		FMonaWidgetRoot Root;
		ASSERT_TRUE(Root.SetSurface({120, 64}, 1));
		ASSERT_TRUE(Root.SetContent(List));
		Root.Update();
		ASSERT_TRUE(List->GetVisibleRow(1));
		EXPECT_FALSE(List->GetVisibleRow(1)->GetContent()->IsEnabled());
		ASSERT_TRUE(Root.SetFocus(List->GetVisibleRow(0)->GetContent()));
		ASSERT_TRUE(Root.Navigate(EMonaNavigation::Next));
		ASSERT_TRUE(Root.GetFocus());
		EXPECT_EQ(Root.GetFocus(), List->GetVisibleRow(2)->GetContent());
		ASSERT_TRUE(Root.Navigate(EMonaNavigation::Previous));
		EXPECT_EQ(Root.GetFocus(), List->GetVisibleRow(0)->GetContent());
	}

	TEST(MonaVirtualizedWidgetTests, TabCrossesNonFocusablePagesAndExitsAtTheBoundary)
	{
		auto List = MNew<MIndexListView>({.ItemHeight = 32, .OnGenerateRow = [](int32 Index, const std::shared_ptr<MTableViewBase>&) {
			if (Index == 2) return MNew<MTableRowBase>({.Content = MNew<MLabel>({.Text = "Read only"})});
			if (Index == 3 || Index == 5) return MNew<MTableRowBase>({.Content = MNew<MSizeBox>({})});
			auto Button = MNew<MButton>({.Caption = std::to_string(Index)});
			Button->SetEnabled(Index != 1);
			return MNew<MTableRowBase>({.Content = Button});
		}});
		ASSERT_TRUE(List->SetItemCount(6));
		auto Form = MNew<MVerticalBox>({});
		auto After = MNew<MButton>({.Caption = "After"});
		Form->AddSlot({.Content = List, .Placement = {.Limits = {32, 32}}});
		Form->AddSlot({.Content = After});
		FMonaWidgetRoot Root;
		ASSERT_TRUE(Root.SetSurface({160, 96}, 1));
		ASSERT_TRUE(Root.SetContent(Form));
		Root.Update();
		ASSERT_TRUE(Root.SetFocus(List->GetVisibleRow(0)->GetContent()));
		ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Tab}));
		EXPECT_EQ(Root.GetFocus(), After);
		List->SetTabThroughRows(true);
		ASSERT_TRUE(Root.SetFocus(List->GetVisibleRow(0)->GetContent()));
		auto Tab = [&] { return Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Tab}); };
		ASSERT_TRUE(Tab());
		ASSERT_TRUE(Root.GetFocus());
		EXPECT_EQ(Root.GetFocus(), List->GetVisibleRow(4)->GetContent());
		ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Tab, 0, EKeyModFlags::Shift}));
		ASSERT_TRUE(Root.GetFocus());
		EXPECT_EQ(Root.GetFocus(), List->GetVisibleRow(0)->GetContent());
		ASSERT_TRUE(Tab());
		ASSERT_TRUE(Tab());
		EXPECT_EQ(Root.GetFocus(), After);
	}

	TEST(MonaVirtualizedWidgetTests, VirtualTabStopsWhenAnotherActionTakesOver)
	{
		FMonaWidgetRoot Root;
		std::function<void()> Interrupt;
		auto List = MNew<MIndexListView>({.ItemHeight = 32, .OnGenerateRow = [&](int32 Index, const std::shared_ptr<MTableViewBase>&) {
			if (Index == 2 && Interrupt) std::exchange(Interrupt, {})();
			auto Button = MNew<MButton>({.Caption = std::to_string(Index)});
			Button->SetEnabled(Index != 1);
			return MNew<MTableRowBase>({.Content = Button});
		}});
		List->SetTabThroughRows(true);
		ASSERT_TRUE(List->SetItemCount(4));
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
		ASSERT_TRUE(Root.SetFocus(List->GetVisibleRow(0)->GetContent()));
		Interrupt = [&] { Root.SetFocus(Other); };
		ASSERT_TRUE(Root.Navigate(EMonaNavigation::Next));
		EXPECT_EQ(Root.GetFocus(), Other);
	}

	TEST(MonaVirtualizedWidgetTests, TilesNavigateAndReflowByItemWithoutBuildingTheWholeSource)
	{
		std::vector<uint64> Items;
		for (uint64 I = 1; I <= 100003; ++I) Items.push_back({I});
		int Generated = 0, Released = 0;
		auto Tiles = MNew<MTileView<uint64>>({.ItemWidth = 80, .ItemHeight = 20,
			.ListItemsSource = &Items,
			.OnGenerateTile = [&](uint64, const std::shared_ptr<MTableViewBase>&) {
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
		EXPECT_TRUE(Tiles->IsItemSelected({6}));
		auto Sixth = Tiles->WidgetFromItem(6);
		ASSERT_TRUE(Sixth);
		ASSERT_TRUE(Root.SetSurface({160, 40}, 1.f));
		Root.Update();
		EXPECT_EQ(Tiles->WidgetFromItem(6), Sixth);
		Key(EKey::Down);
		EXPECT_TRUE(Tiles->IsItemSelected({8}));
		Key(EKey::End);
		ASSERT_TRUE(Tiles->WidgetFromItem(Items.back()));
		EXPECT_TRUE(Tiles->IsItemSelected(Items.back()));
		EXPECT_GT(Released, 0);
		EXPECT_LT(Generated, 100);
		ASSERT_TRUE(Tiles->SetScrollOffset(1000));
		Root.Update();
		auto Anchor = Tiles->CaptureScrollAnchor();
		ASSERT_TRUE(Root.SetSurface({400, 40}, 1.f));
		Root.Update();
		EXPECT_TRUE(Anchor.Item && Tiles->WidgetFromItem(*Anchor.Item));
		EXPECT_FALSE(Tiles->WidgetFromItem(Items.back()));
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
		std::vector<uint64> Items = {{1}, {2}};
		const std::string Text = "A label wide enough to wrap across several lines";
		auto List = MNew<MListView<uint64>>({.ItemHeight = 12, .ListItemsSource = &Items,
			.OnGenerateRow = [&](uint64 Id, const std::shared_ptr<MTableViewBase>&) {
				auto Caption = Id == 1 ? TAttribute<std::string>::CreateLambda([&] { return Text; })
					: TAttribute<std::string>(Text);
				return MNew<MTableRowBase>({.Content = MNew<MWrappedLabel>({.Text = std::move(Caption)})});
			}});
		List->EnableMeasuredRows();
		FMonaWidgetRoot Root;
		ASSERT_TRUE(Root.SetSurface({120, 400}, 1) && Root.SetContent(List));
		Root.Update();
		const float First = List->GetLineOffset(1);
		EXPECT_GT(First, 24.f);
		EXPECT_FLOAT_EQ(List->GetContentHeight(), 2 * First);
	}
}
