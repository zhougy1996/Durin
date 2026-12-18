#pragma once

#include "CoreMinimal.h"
#include "NativeDObjectTestSupport.h"
#include <gtest/gtest.h>

namespace Durin::Testing
{
	class FObjectEnvironment final : public testing::Environment
	{
	public:
		auto SetUp() -> void override { InitializeDObjectSystemForTests(); }
	};
}
