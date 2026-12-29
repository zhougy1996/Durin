#include "Docking/TabManager.h"
#include "Widgets/MWidget.h"
#include "gtest/gtest.h"

namespace Durin::Dock
{
	namespace
	{
		const FKey A{"Test", "A"}, B{"Test", "B"}, C{"Test", "C"};
		const FEnvironment Env{1200, 800, {{"Main", 1200, 800}}};
		const FProfile Profile{"Test", 1, {{"A", true}, {"B"}, {"C"}, {"Doc", false, true}},
			Split(EKind::Horizontal, .6, Stack(A), Split(EKind::Vertical, .4, Stack(B), Stack(C)))};

		auto Default() -> FLayout
		{
			return {.Areas = {{Profile.DefaultRoot}}};
		}

		TEST(DockLayout, TabOrderSurvivesActivationAndReopening)
		{
			auto Manager = std::make_shared<FTabManager>(Profile, Env);
			ASSERT_TRUE(Manager->Mount({.Resolve = [](const FKey&) { return std::make_shared<MSizeBox>(); }}));
			const auto Initial = Manager->PersistLayout();
			ASSERT_TRUE(Manager->MoveTab(B, A));
			ASSERT_TRUE(Manager->MoveTab(C, B));
			ASSERT_TRUE(Manager->MoveTab(C, A, true));
			ASSERT_TRUE(Manager->ActivateTab(B));
			const auto Before = Manager->PersistLayout();
			ASSERT_TRUE(Manager->OpenTab(B));
			EXPECT_EQ(Before, Manager->PersistLayout());
			EXPECT_EQ(Before.Areas[0].Root.Tabs, (std::vector<FKey>{C, A, B}));
			ASSERT_TRUE(Manager->CloseTab(B));
			EXPECT_EQ(Manager->PersistLayout().Areas[0].Root.Selected, C);
			ASSERT_TRUE(Manager->OpenTab(B));
			ASSERT_TRUE(Manager->PlaceNode(B, A, EDockDirection::Above, .25));
			EXPECT_EQ(Manager->PersistLayout().Areas[0].Root.First, .25);
			ASSERT_TRUE(Manager->OpenTab({"Test", "Doc", "1"}));
			ASSERT_TRUE(Manager->OpenTab({"Test", "Doc", "2"}));
			const auto Layout = Manager->PersistLayout();
			const auto& Root = Layout.Areas[0].Root;
			ASSERT_EQ(Root.Children.size(), 2u);
			EXPECT_EQ(Root.Children[0].Tabs, (std::vector<FKey>{B, {"Test", "Doc", "1"}, {"Test", "Doc", "2"}}));
			EXPECT_EQ(Root.Children[1].Tabs, (std::vector<FKey>{C, A}));
			ASSERT_TRUE(Manager->ResetLayout());
			EXPECT_EQ(Initial, Manager->PersistLayout());
		}

		TEST(DockLayout, LiveContentCannotBeClaimedByTwoStacks)
		{
			auto Manager = std::make_shared<FTabManager>(Profile, Env);
			auto Shared = std::make_shared<MSizeBox>();
			EXPECT_FALSE(Manager->Mount({.Resolve = [&](const FKey&) { return Shared; }}));
			EXPECT_FALSE(Shared->GetParent());
			auto Foreign = std::make_shared<MSizeBox>();
			ASSERT_TRUE(Foreign->SetContent(Shared));
			const FKey Document{"Test", "Doc", "1"};
			ASSERT_TRUE(Manager->Mount({.Resolve = [&](const FKey& Key) {
				return Key == Document ? Shared : std::make_shared<MSizeBox>();
			}}));
			const auto Initial = Manager->PersistLayout();
			EXPECT_FALSE(Manager->OpenTab(Document));
			EXPECT_EQ(Shared->GetParent(), Foreign);
			EXPECT_EQ(Manager->PersistLayout(), Initial);
			ASSERT_TRUE(Foreign->SetContent(nullptr));
			EXPECT_TRUE(Manager->OpenTab(Document));
		}

		TEST(DockLayout, RejectedEditsPreserveLiveTabs)
		{
			auto Manager = std::make_shared<FTabManager>(Profile, Env);
			ASSERT_TRUE(Manager->Mount({.Resolve = [](const FKey&) { return std::make_shared<MSizeBox>(); }}));
			const auto Initial = Manager->PersistLayout();
			EXPECT_FALSE(Manager->OpenTab({"Other", "B"}));
			EXPECT_FALSE(Manager->OpenTab({"Test", "Doc"}));
			EXPECT_FALSE(Manager->CloseTab(A));
			EXPECT_FALSE(Manager->MoveTab(B, B));
			EXPECT_FALSE(Manager->PlaceNode(B, A, EDockDirection::Left, 0));
			EXPECT_FALSE(Manager->FloatTab(B));
			EXPECT_EQ(Manager->PersistLayout(), Initial);
		}

		TEST(DockLayout, OnlyAcceptedEditsReachTheNextSave)
		{
			auto Manager = std::make_shared<FTabManager>(Profile, Env);
			bool AllowEdit = false;
			ASSERT_TRUE(Manager->Mount({
				.Resolve = [](const FKey&) { return std::make_shared<MSizeBox>(); },
				.BeginEdit = [&](bool) { return [&] { return AllowEdit; }; }
			}));
			const auto Initial = Manager->PersistLayout();
			std::vector<FLayout> Saved;
			Manager->SetOnPersistLayout([&](const FProfile&, const FLayout& Layout, bool) {
				Saved.push_back(Layout);
				return true;
			});
			EXPECT_FALSE(Manager->CloseTab(B));
			AllowEdit = true;
			EXPECT_EQ(Manager->PersistLayout(), Initial);
			ASSERT_TRUE(Manager->SavePersistentLayout());
			EXPECT_TRUE(Saved.empty());
			ASSERT_TRUE(Manager->MoveTab(B, A));
			ASSERT_TRUE(Manager->ActivateTab(A));
			EXPECT_TRUE(Saved.empty());
			ASSERT_TRUE(Manager->SavePersistentLayout());
			ASSERT_EQ(Saved.size(), 1u);
			EXPECT_EQ(Saved.front(), Manager->PersistLayout());
		}

		TEST(DockLayout, SeededMovesPreserveEveryTabAndStableRestore)
		{
			std::mt19937 Random(424242);
			auto Manager = std::make_shared<FTabManager>(Profile, Env);
			ASSERT_TRUE(Manager->Mount({.Resolve = [](const FKey&) { return std::make_shared<MSizeBox>(); }}));
			std::array Keys{A, B, C};
			for (int Step = 0; Step < 1000; ++Step)
			{
				std::shuffle(Keys.begin(), Keys.end(), Random);
				constexpr EDockDirection Sides[] = {EDockDirection::Left, EDockDirection::Right, EDockDirection::Above, EDockDirection::Below};
				const bool Moved = Random() % 2
					? Manager->MoveTab(Keys[0], Keys[1], Random() % 2 != 0)
					: Manager->PlaceNode(Keys[0], Keys[1], Sides[Random() % 4]);
				ASSERT_TRUE(Moved) << Step;
				const auto Layout = Manager->PersistLayout();
				auto Restored = std::make_shared<FTabManager>(Profile, Env);
				ASSERT_TRUE(Restored->RestoreFrom(Env, Layout));
				EXPECT_EQ(Restored->PersistLayout(), Layout);
				for (const auto& Key : Keys) ASSERT_TRUE(Manager->ActivateTab(Key));
			}
		}

		TEST(DockLayout, RestoreRepairsOptionalContentAndRejectsInvalidTrees)
		{
			auto Manager = std::make_shared<FTabManager>(Profile, Env);
			auto Saved = Default();
			Saved.Areas[0].Root.Children[0].Selected = B;
			ASSERT_TRUE(Manager->RestoreFrom(Env, Saved));
			EXPECT_EQ(Manager->PersistLayout(), Default());
			Saved.Areas[0].Root.Children[1].Children[0] = Stack(A);
			EXPECT_FALSE(Manager->RestoreFrom(Env, Saved));
			Saved = Default();
			Saved.Areas[0].Root.First = 0;
			EXPECT_FALSE(Manager->RestoreFrom(Env, Saved));
			Saved = Default();
			Saved.Areas[0].Root.Children.pop_back();
			EXPECT_FALSE(Manager->RestoreFrom(Env, Saved));
			Saved = Default();
			Saved.Areas[0].Root.Children[0] = Stack({"Test", "Missing"});
			EXPECT_FALSE(Manager->RestoreFrom(Env, Saved));
			Saved = Default();
			Saved.Areas[0].Root.Children[1].Children[1] = Stack({"Test", "Missing"});
			Saved.Areas.push_back({Stack({"Test", "Gone"}), {"Old", 0, 0, 500, 500}});
			ASSERT_TRUE(Manager->RestoreFrom(Env, Saved));
			const auto Fixed = Manager->PersistLayout();
			ASSERT_EQ(Fixed.Areas.size(), 1u);
			EXPECT_EQ(Fixed.Areas[0].Root.Children[1], Stack(B));
		}
	}
}
