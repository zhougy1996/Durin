#include <gtest/gtest.h>

#include "RenderResourceCreation.h"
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

	TEST(FRendererResourceInvalidationTests,
		ChangedAndAllRefreshShaderResources)
	{
		using EDependency = ERenderResourceGenerationDependency;
		using FResult = TRenderResourceCreateResult<std::string>;

		FConsoleCommandRegistry Registry;
		FRendererResourceCoordinator Coordinator;
		std::vector<ERendererResourceInvalidationCause> QueuedCauses;
		ASSERT_TRUE(Coordinator.Start(
			Registry,
			[&QueuedCauses](ERendererResourceInvalidationCause Cause) {
				QueuedCauses.push_back(Cause);
			}));

		FRenderResourceGeneration Generation;
		TRenderResourceCreationSlot<std::string> Slot{
			EDependency::Shader};
		std::vector<FRenderResourceCreateDiagnostic> Diagnostics;
		bool bSourceValid = false;
		int Attempts = 0;
		auto Resolve = [&]() {
			return Slot.Resolve(
				Generation,
				[&]() -> FResult {
					++Attempts;
					if (!bSourceValid)
					{
						return FResult::Failure({
							.Category =
								ERenderResourceCreateErrorCategory::
									ShaderCompile,
							.Context = "ShaderReloadTest",
							.Identity = "correctable",
							.Cause = std::string("Shader entry-point request is invalid."),
							.RetryDependencies = EDependency::Shader,
						});
					}
					return FResult::Success("ready");
				},
				[&Diagnostics](
					FRenderResourceCreateDiagnostic Diagnostic) {
					Diagnostics.push_back(std::move(Diagnostic));
				});
		};

		EXPECT_EQ(Resolve(), nullptr);
		EXPECT_EQ(Resolve(), nullptr);
		EXPECT_EQ(Attempts, 1);
		bSourceValid = true;
		ASSERT_TRUE(
			Registry.Execute("renderer.reload-shaders changed").bSuccess);
		EXPECT_EQ(Resolve(), nullptr);
		EXPECT_EQ(Attempts, 1);
		ASSERT_EQ(QueuedCauses.size(), 1);
		ASSERT_EQ(
			QueuedCauses.front(),
			ERendererResourceInvalidationCause::ShaderChanged);
		Generation.Advance(EDependency::Shader);
		QueuedCauses.clear();
		auto* Corrected = Resolve();
		ASSERT_NE(Corrected, nullptr);
		EXPECT_EQ(*Corrected, "ready");
		EXPECT_EQ(Attempts, 2);
		ASSERT_EQ(Diagnostics.size(), 2);
		EXPECT_EQ(
			Diagnostics.back().Kind,
			ERenderResourceCreateDiagnosticKind::Recovery);

		ASSERT_TRUE(
			Registry.Execute("renderer.reload-shaders all").bSuccess);
		ASSERT_EQ(QueuedCauses.size(), 1);
		ASSERT_EQ(
			QueuedCauses.front(),
			ERendererResourceInvalidationCause::ShaderAll);
		Generation.Advance(EDependency::Shader);
		QueuedCauses.clear();
		auto* Refreshed = Resolve();
		ASSERT_NE(Refreshed, nullptr);
		EXPECT_EQ(*Refreshed, "ready");
		EXPECT_EQ(Attempts, 3);
	}
} // namespace Durin
