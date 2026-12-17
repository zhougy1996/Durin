#include "CoreMinimal.h"
#include "NativeDObjectTestSupport.h"
#include <gtest/gtest.h>

namespace
{
	class FObjectEnvironment final : public testing::Environment
	{
		auto SetUp() -> void override { Durin::Testing::InitializeDObjectSystemForTests(); }
	};

	[[maybe_unused]] auto* GObjectEnvironment =
		testing::AddGlobalTestEnvironment(new FObjectEnvironment);
}
