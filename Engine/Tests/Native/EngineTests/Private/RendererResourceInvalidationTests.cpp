#include <gtest/gtest.h>

#include "Resources/RendererResourceCoordinator.h"

namespace Durin
{
	TEST(FRendererResourceInvalidationTests,
		CommandsQueueExactCausesAndShutdownRejectsCopiedCallbacks)
	{
		FConsoleCommandRegistry Registry;
		FRendererResourceCoordinator Coordinator;
		std::vector<ERendererResourceInvalidationCause> QueuedCauses;
		ASSERT_TRUE(Coordinator.Start(
			Registry,
			[&QueuedCauses](ERendererResourceInvalidationCause Cause) {
				QueuedCauses.push_back(Cause);
			}));

		const FConsoleCommandResult Changed =
			Registry.Execute("renderer.reload-shaders changed");
		const FConsoleCommandResult All =
			Registry.Execute("renderer.reload-shaders all");
		const FConsoleCommandResult Retry =
			Registry.Execute("renderer.retry-resources");
		EXPECT_TRUE(Changed.bSuccess);
		EXPECT_TRUE(All.bSuccess);
		EXPECT_TRUE(Retry.bSuccess);
		EXPECT_NE(Changed.Message.find("refresh"), std::string::npos);
		EXPECT_NE(All.Message.find("all"), std::string::npos);
		EXPECT_NE(Retry.Message.find("retry"), std::string::npos);
		EXPECT_FALSE(
			Registry.Execute("renderer.reload-shaders unexpected").bSuccess);

		const std::array Expected{
			ERendererResourceInvalidationCause::ShaderChanged,
			ERendererResourceInvalidationCause::ShaderAll,
			ERendererResourceInvalidationCause::ManualRetry,
		};
		EXPECT_TRUE(std::ranges::equal(QueuedCauses, Expected));

		const std::vector<FConsoleCommandDesc> Registered =
			Registry.GetCommands();
		const auto ReloadIt = std::ranges::find(
			Registered,
			std::string("renderer.reload-shaders"),
			&FConsoleCommandDesc::Name);
		ASSERT_NE(ReloadIt, Registered.end());
		const FConsoleCommandDesc CopiedReload = *ReloadIt;
		Coordinator.Stop();

		EXPECT_FALSE(
			Registry.Execute("renderer.reload-shaders changed").bSuccess);
		EXPECT_FALSE(CopiedReload.Execute);
		EXPECT_EQ(QueuedCauses.size(), Expected.size());
	}
} // namespace Durin
