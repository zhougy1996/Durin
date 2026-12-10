#pragma once

#include "RDG/RDGDiagnostics.h"
#include <gtest/gtest.h>

namespace Durin::Tests
{
	inline void ExpectLivePass(const FRDGCapture& Graph, std::string_view Name)
	{
		const auto Decision = std::ranges::find(Graph.CullingDecisions, Name, &FRDGCullingDecision::Name);
		ASSERT_NE(Decision, Graph.CullingDecisions.end()) << Name;
		EXPECT_FALSE(Decision->bCulled) << Name << " " << Decision->Reason;
	}

	inline void ExpectPassRoute(const FRDGCapture& Graph, std::string_view Name, ERDGPassType ExpectedType)
	{
		ExpectLivePass(Graph, Name);
		ASSERT_EQ(std::ranges::count(Graph.Passes, Name, &FRDGPassCapture::Name), 1) << Name;
		const auto Pass = std::ranges::find(Graph.Passes, Name, &FRDGPassCapture::Name);
		EXPECT_EQ(Pass->Type, ExpectedType) << Name;
		EXPECT_EQ(Pass->bRaster, ExpectedType == ERDGPassType::Graphics) << Name;
	}
}
