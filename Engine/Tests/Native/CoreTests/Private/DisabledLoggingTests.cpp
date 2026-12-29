#include "Logging/Logger.h"

// Select only the shipping macro definitions without changing the test runtime.
#pragma push_macro("DURIN_BUILD_SHIPPING")
#undef DURIN_BUILD_SHIPPING
#define DURIN_BUILD_SHIPPING 1
#include "Logging/LogMacros.h"
#pragma pop_macro("DURIN_BUILD_SHIPPING")

#include <gtest/gtest.h>

namespace Durin
{
	TEST(FDisabledLoggingTests, ShippingTraceAndDebugSkipAllArguments)
	{
		int Calls = 0;
		DURIN_TRACE("{}", ++Calls);
		DURIN_DEBUG("{}", ++Calls);
		EXPECT_EQ(Calls, 0);
	}
}
