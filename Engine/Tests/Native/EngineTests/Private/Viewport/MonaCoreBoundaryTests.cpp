#include "gtest/gtest.h"

#include "ApplicationCoreGlobals.h"
#include "MonaCore.h"

TEST(FMonaCoreBoundaryTests, LoadsWithoutStartingRuntimeServices)
{
	EXPECT_EQ(Durin::GApp, nullptr);
}
