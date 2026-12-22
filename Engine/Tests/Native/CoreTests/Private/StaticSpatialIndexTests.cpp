#include "Math/StaticSpatialIndex.h"

#include <gtest/gtest.h>

namespace Durin
{
	TEST(FStaticSpatialIndexTests, SharedTreePrunesBranchesAndSupportsProjectedQueries)
	{
		TStaticSpatialIndexRTree<int> Tree;
		std::vector<TStaticSpatialIndexRTree<int>::FElement> Elements;
		// One more than a full layer of 16 leaves, with two heights per column.
		for (int I = 0; I < 1025; ++I)
		{
			const FVector3 Point(I / 2, 0., I % 2);
			Elements.push_back({FBox(Point, Point), I});
		}
		Tree.Init(std::move(Elements));

		for (bool Project : {false, true})
		{
			int Tests = 0;
			auto Intersects = [&](const FBox& Box) {
				++Tests;
				return Box.Min.x <= 0. && (Project || Box.Max.z >= 1.);
			};
			std::vector<int> Hits;
			Tree.ForEachIntersectingElement(Intersects, [&](int Value, const FBox&) { Hits.push_back(Value); });
			std::ranges::sort(Hits);
			EXPECT_EQ(Hits, Project ? (std::vector<int>{0, 1}) : std::vector<int>{1});
			EXPECT_LT(Tests, 1025);
		}
	}

	TEST(FStaticSpatialIndexTests, RebuildReplacesContentsAndSkipsInvalidBoxes)
	{
		TStaticSpatialIndexRTree<std::string> Tree;
		auto Values = [&] {
			std::vector<std::string> Result;
			Tree.ForEachIntersectingElement([](const FBox&) { return true; },
				[&](const std::string& Value, const FBox&) { Result.push_back(Value); });
			std::ranges::sort(Result);
			return Result;
		};
		EXPECT_TRUE(Values().empty());
		const FBox Point(FVector3(0.), FVector3(0.));
		Tree.Init({{Point, "A"}, {Point, "B"}, {{}, "Empty"},
			{FBox(FVector3(0.), FVector3(std::numeric_limits<double>::infinity())), "Infinite"}});
		EXPECT_EQ(Values(), (std::vector<std::string>{"A", "B"}));
		Tree.Init({{Point, "C"}});
		EXPECT_EQ(Values(), std::vector<std::string>{"C"});
		Tree.Init({});
		EXPECT_TRUE(Values().empty());
	}
}
