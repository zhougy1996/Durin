#include "HAL/PlatformProcess.h"
#include "Project/Project.h"
#include "NativeTestSupport.h"

#include <gtest/gtest.h>

namespace
{
	auto RunLaunchChild(std::initializer_list<std::string> Arguments) -> int32
	{
		const auto Result = Durin::FPlatformProcess::ExecuteProcess(
			DURIN_LAUNCH_EXECUTABLE, Durin::FProcessLaunchOptions{.Arguments = Arguments});
		if (!Result) ADD_FAILURE() << Result.error().ToString();
		return Result.value_or(-1);
	}
}

TEST(FLaunchProcessBoundaryTests, DeferredRelaunchRequestRetainsProjectAndIsConsumedOnce)
{
	const auto Project=(Durin::Testing::GetTestWorkDirectory()/"Relaunch.dproject").generic_string();
	Durin::RelaunchEditorForProject(Project);
	const auto Arguments=Durin::TakePendingEditorRelaunchArguments();
	ASSERT_TRUE(Arguments);
	ASSERT_EQ(Arguments->size(),1);
	EXPECT_EQ(Arguments->front(),"--project="+Durin::NormalizeProjectFile(Project));
	EXPECT_FALSE(Durin::TakePendingEditorRelaunchArguments());
}

TEST(FLaunchProcessBoundaryTests, ReportsArgumentFailureWithCommandLineStatus)
{
	EXPECT_EQ(RunLaunchChild({"--unknown-launch-option"}), 2u);
}

#if defined(_WIN32) || defined(__APPLE__)
TEST(FLaunchProcessBoundaryTests, ReportsWaitFailureAsRuntimeFailure)
{
#if defined(_WIN32)
	constexpr auto Wait = "--wait-for-process=4";
#else
	constexpr auto Wait = "--wait-for-process=4294967295";
#endif
#if DURIN_WITH_EDITOR
	EXPECT_EQ(RunLaunchChild({Wait}), 1);
#else
	// A Game child validates source roots before it attempts the wait.
	const auto Root = Durin::Testing::CreateTestFixtureDirectory("WaitFailure");
	const auto Project = Root / "Game.dproject";
	{ std::ofstream(Root / "Engine.dproject") << R"({"ProjectName":"Engine"})"; }
	{ std::ofstream{Project} << R"({"ProjectName":"Game"})"; }
	ASSERT_TRUE(std::filesystem::is_regular_file(Root / "Engine.dproject"));
	ASSERT_TRUE(std::filesystem::is_regular_file(Project));
	EXPECT_EQ(RunLaunchChild({Wait, "--source-game", "--engine-root=" + Root.generic_string(),
		"--project=" + Project.generic_string()}), 1);
#endif
}
#endif

#if DURIN_WITH_EDITOR
TEST(FLaunchProcessBoundaryTests, OccupiedProjectExitsWithoutFallingBackToInteractiveBrowser)
{
	const auto Root = Durin::Testing::GetTestWorkDirectory() / "OccupiedProject";
	std::filesystem::create_directories(Root);
	const auto Project = Root / "OccupiedProject.dproject";
	{ std::ofstream File(Project); File << R"({"ProjectName":"OccupiedProject","BaseModules":[]})"; }
	ASSERT_TRUE(Durin::InitializeCurrentProject({.RequestedProjectFile = Project.generic_string(),
		.bRecordInteractiveHistory = false}));
	ASSERT_TRUE(Durin::AcquireProjectEditOwnership());
	struct FOwnershipGuard
	{
		~FOwnershipGuard() { Durin::ReleaseProjectEditOwnership(); }
	} OwnershipGuard;
	// No automated exit: falling back to the interactive browser would leave the child running.
	EXPECT_EQ(RunLaunchChild({"--project=" + Project.generic_string()}), 1);
}
#endif
