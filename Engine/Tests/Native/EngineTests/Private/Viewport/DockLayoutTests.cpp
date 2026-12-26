#include "Docking/DockLayout.h"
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
			return Propose(Profile, Env, {}, {EAction::Reset}).value();
		}

		TEST(DockLayout, OpenFocusHideReorderCloseAndReset)
		{
			auto Layout = Default();
			auto Apply = [&](FEdit Edit) { Layout = Propose(Profile, Env, Layout, Edit).value(); };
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

		TEST(DockLayout, RejectedProposalsPreserveSource)
		{
			auto Layout = Default();
			for (const auto& Edit : std::vector<FEdit>{
				{EAction::Open, {"Other", "B"}}, {EAction::Open, {"Test", "A", "duplicate"}},
				{EAction::Open, {"Test", "Doc"}}, {EAction::Hide, A}, {EAction::Close, A},
				{EAction::Move, B, {"Other", "A"}}, {EAction::Move, B, B},
				{EAction::Split, B, A, true, EKind::Horizontal, .001},
				{EAction::Split, B, A, false, EKind::Vertical, std::numeric_limits<double>::infinity()},
				{EAction::Float, B, {}, false, EKind::Horizontal, .5, {"Main", 0, 0, 10, 10}}})
			{
				EXPECT_FALSE(Propose(Profile, Env, Layout, Edit));
				EXPECT_EQ(Default(), Layout);
			}
		}

		TEST(DockLayout, SeededMovesPreserveEveryTabAndStableRestore)
		{
			std::mt19937 Random(424242);
			auto Layout = Default();
			std::array Keys{A, B, C};
			for (int Step = 0; Step < 1000; ++Step)
			{
				std::shuffle(Keys.begin(), Keys.end(), Random);
				auto Next = Propose(Profile, Env, Layout, {Random() % 2 ? EAction::Move : EAction::Split,
					Keys[0], Keys[1], Random() % 2 != 0, Random() % 2 ? EKind::Horizontal : EKind::Vertical});
				ASSERT_TRUE(Next) << Step;
				Layout = std::move(*Next);
				EXPECT_EQ(Restore(Profile, Env, Layout), Layout);
				for (const auto& Key : Keys) ASSERT_TRUE(Propose(Profile, Env, Layout, {EAction::Focus, Key}));
			}
		}

		TEST(DockLayout, RestoreRepairsOptionalContentAndRejectsInvalidTrees)
		{
			auto Saved = Default();
			Saved.Areas[0].Root.Children[0].Selected = B;
			EXPECT_EQ(Restore(Profile, Env, Saved), Default());
			Saved.Areas[0].Root.Children[1].Children[0] = Stack(A);
			EXPECT_FALSE(Restore(Profile, Env, Saved));
			Saved = Default();
			Saved.Areas[0].Root.First = 0;
			EXPECT_FALSE(Restore(Profile, Env, Saved));
			Saved = Default();
			Saved.Areas[0].Root.Children.pop_back();
			EXPECT_FALSE(Restore(Profile, Env, Saved));
			Saved = Default();
			Saved.Areas[0].Root.Children[0] = Stack({"Test", "Missing"});
			EXPECT_FALSE(Restore(Profile, Env, Saved));
			Saved = Default();
			Saved.Areas[0].Root.Children[1].Children[1] = Stack({"Test", "Missing"});
			Saved.Areas.push_back({Stack({"Test", "Gone"}), {"Old", 0, 0, 500, 500}});
			auto Fixed = Restore(Profile, Env, Saved).value();
			ASSERT_EQ(Fixed.Areas.size(), 1u);
			EXPECT_EQ(Fixed.Areas[0].Root.Children[1], Stack(B));
		}
	}
}
