#pragma once

#include "CoreMinimal.h"
#include <gtest/gtest.h>

namespace Durin::Testing
{
	class FTaskEnvironment;
	class FObjectEnvironment;
	class FAssetEnvironment;
	class FAssetBuildEnvironment;
	class FAssetBuildModuleEnvironment;

	// Instantiate once in a target source file. GoogleTest tears down in reverse order.
	template<class... Environments>
	struct TTestEnvironments
	{
		template<class T>
		static constexpr int Count = (0 + ... + std::is_same_v<T, Environments>);

		static_assert(((Count<Environments> == 1) && ...), "Duplicate test environment");
		static_assert(Count<FObjectEnvironment> + Count<FAssetEnvironment> + Count<FAssetBuildEnvironment> <= 1,
			"Only one environment can own object initialization");
		static_assert(!Count<FAssetBuildEnvironment> || (!Count<FTaskEnvironment> && !Count<FAssetBuildModuleEnvironment>),
			"Asset build already owns workers and build modules");

		TTestEnvironments()
		{
			(::testing::AddGlobalTestEnvironment(new Environments), ...);
		}
	};
}
