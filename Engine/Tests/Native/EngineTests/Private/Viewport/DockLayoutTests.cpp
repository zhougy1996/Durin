#include "Docking/TabManager.h"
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

		TEST(DockLayout, OpenFocusHideReorderCloseAndReset)
		{
			FTabManager Manager(Profile, Env);
			const auto& Layout = Manager.GetLayout();
			auto Apply = [&](FEdit Edit) { EXPECT_TRUE(Manager.Apply(Env, Edit)); };
			Apply({EAction::Move, B, A});
			Apply({EAction::Move, C, B});
			Apply({EAction::Move, C, A, true});
			Apply({EAction::Focus, B});
			const auto Before = Layout;
			Apply({EAction::Open, B});
			EXPECT_EQ(Before, Layout);
			EXPECT_EQ(Layout.Areas[0].Root.Tabs, (std::vector<FKey>{C, A, B}));
			Apply({EAction::Hide, B});
			EXPECT_EQ(Layout.Hidden, std::vector<FKey>{B});
			EXPECT_EQ(Layout.Areas[0].Root.Selected, C);
			Apply({EAction::Open, B});
			EXPECT_TRUE(Layout.Hidden.empty());
			Apply({EAction::Split, B, A, true, EKind::Vertical, .25});
			EXPECT_EQ(Layout.Areas[0].Root.First, .25);
			Apply({EAction::Float, B, {}, false, EKind::Horizontal, .5, {"Main", 10, 40, 320, 200}});
			ASSERT_EQ(Layout.Areas.size(), 2u);
			Apply({EAction::Close, B});
			EXPECT_EQ(Layout.Areas.size(), 1u);
			Apply({EAction::Open, {"Test", "Doc", "1"}});
			Apply({EAction::Open, {"Test", "Doc", "2"}});
			EXPECT_EQ(Layout.Areas[0].Root.Tabs.size(), 4u);
			Apply({EAction::Reset});
			EXPECT_EQ(Default(), Layout);
		}

		TEST(DockLayout, RejectedEditsPreserveLiveTabs)
		{
			FTabManager Manager(Profile, Env);
			const auto& Layout = Manager.GetLayout();
			for (const auto& Edit : std::vector<FEdit>{
				{EAction::Open, {"Other", "B"}}, {EAction::Open, {"Test", "A", "duplicate"}},
				{EAction::Open, {"Test", "Doc"}}, {EAction::Hide, A}, {EAction::Close, A},
				{EAction::Move, B, {"Other", "A"}}, {EAction::Move, B, B},
				{EAction::Split, B, A, true, EKind::Horizontal, .001},
				{EAction::Split, B, A, false, EKind::Vertical, std::numeric_limits<double>::infinity()},
				{EAction::Float, B, {}, false, EKind::Horizontal, .5, {"Main", 0, 0, 10, 10}}})
			{
				EXPECT_FALSE(Manager.Apply(Env, Edit));
				EXPECT_EQ(Default(), Layout);
			}
		}

		TEST(DockLayout, OnlyAcceptedEditsReachTheNextSave)
		{
			FTabManager Manager(Profile, Env);
			std::vector<FLayout> Saved;
			Manager.SetOnPersistLayout([&](const FProfile&, const FLayout& Layout, bool) {
				Saved.push_back(Layout);
				return true;
			});
			EXPECT_FALSE(Manager.Apply(Env, {EAction::Hide, B}, [](const FLayout&) { return false; }));
			EXPECT_EQ(Manager.GetLayout(), Default());
			ASSERT_TRUE(Manager.SavePersistentLayout());
			EXPECT_TRUE(Saved.empty());
			bool Presented = false;
			ASSERT_TRUE(Manager.Apply(Env, {EAction::Focus, B}, [&](const FLayout&) {
				Presented = true;
				return true;
			}));
			EXPECT_TRUE(Presented);
			ASSERT_TRUE(Manager.SavePersistentLayout());
			EXPECT_TRUE(Saved.empty());
			ASSERT_TRUE(Manager.Apply(Env, {EAction::Move, B, A}));
			ASSERT_TRUE(Manager.Apply(Env, {EAction::Focus, A}));
			EXPECT_TRUE(Saved.empty());
			ASSERT_TRUE(Manager.SavePersistentLayout());
			ASSERT_EQ(Saved.size(), 1u);
			EXPECT_EQ(Saved.front(), Manager.GetLayout());
		}

		TEST(DockLayout, SeededMovesPreserveEveryTabAndStableRestore)
		{
			std::mt19937 Random(424242);
			FTabManager Manager(Profile, Env);
			const auto& Layout = Manager.GetLayout();
			std::array Keys{A, B, C};
			for (int Step = 0; Step < 1000; ++Step)
			{
				std::shuffle(Keys.begin(), Keys.end(), Random);
				ASSERT_TRUE(Manager.Apply(Env, {Random() % 2 ? EAction::Move : EAction::Split,
					Keys[0], Keys[1], Random() % 2 != 0, Random() % 2 ? EKind::Horizontal : EKind::Vertical})) << Step;
				FTabManager Restored(Profile, Env);
				ASSERT_TRUE(Restored.RestoreFrom(Env, Layout));
				EXPECT_EQ(Restored.GetLayout(), Layout);
				for (const auto& Key : Keys) ASSERT_TRUE(Manager.Apply(Env, {EAction::Focus, Key}));
			}
		}

		TEST(DockLayout, RestoreRepairsOptionalContentAndRejectsInvalidTrees)
		{
			FTabManager Manager(Profile, Env);
			auto Saved = Default();
			Saved.Areas[0].Root.Children[0].Selected = B;
			ASSERT_TRUE(Manager.RestoreFrom(Env, Saved));
			EXPECT_EQ(Manager.GetLayout(), Default());
			Saved.Areas[0].Root.Children[1].Children[0] = Stack(A);
			EXPECT_FALSE(Manager.RestoreFrom(Env, Saved));
			Saved = Default();
			Saved.Areas[0].Root.First = 0;
			EXPECT_FALSE(Manager.RestoreFrom(Env, Saved));
			Saved = Default();
			Saved.Areas[0].Root.Children.pop_back();
			EXPECT_FALSE(Manager.RestoreFrom(Env, Saved));
			Saved = Default();
			Saved.Areas[0].Root.Children[0] = Stack({"Test", "Missing"});
			EXPECT_FALSE(Manager.RestoreFrom(Env, Saved));
			Saved = Default();
			Saved.Areas[0].Root.Children[1].Children[1] = Stack({"Test", "Missing"});
			Saved.Areas.push_back({Stack({"Test", "Gone"}), {"Old", 0, 0, 500, 500}});
			ASSERT_TRUE(Manager.RestoreFrom(Env, Saved));
			const auto& Fixed = Manager.GetLayout();
			ASSERT_EQ(Fixed.Areas.size(), 1u);
			EXPECT_EQ(Fixed.Areas[0].Root.Children[1], Stack(B));
		}
	}
}
