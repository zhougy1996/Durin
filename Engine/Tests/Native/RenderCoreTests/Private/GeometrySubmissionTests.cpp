#include "GeometrySubmission.h"

#include <gtest/gtest.h>

namespace Durin
{
	TEST(FGeometrySubmissionTests, ChecksStreamBoundariesWithoutOverflow)
	{
		const FGeometryStreamRange Stream{80, 16, 16};
		EXPECT_TRUE(Stream.Contains(0, 4));
		EXPECT_TRUE(Stream.Contains(4, 0));
		EXPECT_FALSE(Stream.Contains(4, 1));
		EXPECT_FALSE(Stream.Contains(std::numeric_limits<uint64>::max(), 2));
		EXPECT_FALSE(Stream.Contains(1, std::numeric_limits<uint64>::max()));
		EXPECT_FALSE((FGeometryStreamRange{64, 65, 16}).Contains(0, 0));
		EXPECT_FALSE((FGeometryStreamRange{64, 0, 0}).Contains(0, 1));
		EXPECT_FALSE((FGeometryStreamRange{63, 0, 16}).Contains(0, 4));
		EXPECT_TRUE((FGeometryStreamRange{std::numeric_limits<uint64>::max(), 0, 1})
			.Contains(std::numeric_limits<uint64>::max() - 1, 1));
	}

	TEST(FGeometrySubmissionTests, PreservesDirectAndInstanceOffsets)
	{
		constexpr uint64 Vertices = 10;
		FGeometryDrawRange Draw{
			.bIndexed = false, .ElementCount = 6, .FirstElement = 4,
			.InstanceCount = 3, .FirstInstance = 3};
		EXPECT_TRUE(Draw.Validate(EGeometryTopology::TriangleList, Vertices, {}));
		EXPECT_EQ(Draw.GetDrawArguments(), (FRHIDrawArguments{6, 3, 4, 3}));
		++Draw.FirstElement;
		EXPECT_FALSE(Draw.Validate(EGeometryTopology::TriangleList, Vertices, {}));
	}

	TEST(FGeometrySubmissionTests, ChecksIndexFormatAndSignedBaseVertex)
	{
		constexpr uint64 Vertices = 3;
		const FGeometryStreamRange Indices{12, 0, 2};
		FGeometryDrawRange Draw{
			.ElementCount = 3, .FirstElement = 3, .VertexOffset = -7,
			.InstanceCount = 2, .FirstInstance = 5,
			.MinVertexIndex = 7, .MaxVertexIndex = 9};
		EXPECT_TRUE(Draw.Validate(EGeometryTopology::TriangleList, Vertices, Indices));
		EXPECT_EQ(Draw.GetIndexedDrawArguments(), (FRHIDrawIndexedArguments{3, 2, 3, -7, 5}));
		Draw.VertexOffset = -8;
		EXPECT_FALSE(Draw.Validate(EGeometryTopology::TriangleList, Vertices, Indices));
		Draw.VertexOffset = -6;
		EXPECT_FALSE(Draw.Validate(EGeometryTopology::TriangleList, Vertices, Indices));
		Draw.VertexOffset = -7;
		EXPECT_FALSE(Draw.Validate(EGeometryTopology::TriangleList, Vertices, {12, 1, 2}));
		EXPECT_FALSE(Draw.Validate(EGeometryTopology::TriangleList, Vertices, {12, 0, 1}));
		Draw.FirstElement = std::numeric_limits<uint32>::max();
		EXPECT_FALSE(Draw.Validate(EGeometryTopology::TriangleList, Vertices, Indices));
	}

	TEST(FGeometrySubmissionTests, RejectsNonDrawableRangesAndUnsupportedTopology)
	{
		constexpr uint64 Vertices = 3;
		FGeometryDrawRange Draw{.bIndexed = false};
		EXPECT_FALSE(Draw.Validate(EGeometryTopology::TriangleList, {}, {}));
		Draw.ElementCount = 2;
		EXPECT_FALSE(Draw.Validate(EGeometryTopology::TriangleList, Vertices, {}));
		EXPECT_TRUE(Draw.Validate(EGeometryTopology::LineList, Vertices, {}));
		EXPECT_FALSE(Draw.Validate(EGeometryTopology::Count, Vertices, {}));
		Draw.InstanceCount = 0;
		EXPECT_FALSE(Draw.Validate(EGeometryTopology::TriangleList, {}, {}));
	}
}
