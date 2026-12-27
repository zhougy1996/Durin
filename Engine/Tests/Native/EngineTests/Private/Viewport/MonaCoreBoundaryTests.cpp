#include "gtest/gtest.h"

#include "ApplicationCoreGlobals.h"
#include "DynamicRHI.h"
#include "MonaCore.h"

TEST(FMonaCoreBoundaryTests, LoadsWithoutStartingRuntimeServices)
{
	EXPECT_EQ(Durin::GApp, nullptr);
	EXPECT_EQ(Durin::GDynamicRHI, nullptr);
}
