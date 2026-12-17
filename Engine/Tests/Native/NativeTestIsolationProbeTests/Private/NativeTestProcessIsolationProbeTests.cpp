#include <gtest/gtest.h>

#include "NativeTestSupport.h"

#include <filesystem>
#include <fstream>
#include <regex>
#include <stdexcept>

#if defined(__APPLE__)
#include <crt_externs.h>

TEST(FNativeTestProcessSandboxTests, PreservesProcessArgumentsAfterFlagParsing)
{
	const int Count = *_NSGetArgc();
	char** Arguments = *_NSGetArgv();
	ASSERT_GT(Count, 0);
	for (int Index = 0; Index < Count; ++Index)
		ASSERT_NE(Arguments[Index], nullptr) << "Process argument " << Index;
	EXPECT_EQ(Arguments[Count], nullptr);
}
#endif

TEST(FNativeTestProcessSandboxTests, ProvidesCanonicalUniqueRunDirectory)
{
	const std::filesystem::path& WorkDirectory =
		Durin::Testing::GetTestWorkDirectory();
	EXPECT_EQ(WorkDirectory, std::filesystem::weakly_canonical(WorkDirectory));
	EXPECT_TRUE(std::filesystem::is_directory(WorkDirectory));
	EXPECT_TRUE(std::regex_match(
		WorkDirectory.filename().string(),
		std::regex("run-p[0-9]+-[0-9a-f]{32}")));
	EXPECT_EQ(&WorkDirectory, &Durin::Testing::GetTestWorkDirectory());
}

TEST(FNativeTestProcessSandboxTests, CreatesContainedUnicodeAndLongSubdirectories)
{
	const std::filesystem::path UnicodeDirectory =
		Durin::Testing::CreateTestWorkSubdirectory(
			std::filesystem::path(L"路径") / L"夹具");
	EXPECT_TRUE(std::filesystem::is_directory(UnicodeDirectory));

	std::filesystem::path LongRelativePath;
	for (int Index = 0; Index != 12; ++Index)
	{
		LongRelativePath /= "long-path-segment";
	}
	const std::filesystem::path LongDirectory =
		Durin::Testing::CreateTestWorkSubdirectory(LongRelativePath);
	EXPECT_TRUE(std::filesystem::is_directory(LongDirectory));
	EXPECT_GT(LongDirectory.native().size(), 260u);
}

TEST(FNativeTestProcessSandboxTests, RejectsPathsOutsideTheProcessSandbox)
{
	EXPECT_THROW(
		(void)Durin::Testing::CreateTestWorkSubdirectory(
			std::filesystem::path("..") / "escape"),
		std::invalid_argument);
	EXPECT_THROW(
		(void)Durin::Testing::CreateTestWorkSubdirectory(
			std::filesystem::current_path()),
		std::invalid_argument);
	EXPECT_THROW(
		(void)Durin::Testing::CreateTestFixtureDirectory(
			std::filesystem::current_path()),
		std::invalid_argument);
	EXPECT_THROW(
		(void)Durin::Testing::RemoveTestWorkDirectory(
			Durin::Testing::GetTestWorkDirectory()),
		std::invalid_argument);
	EXPECT_THROW(
		(void)Durin::Testing::RemoveTestWorkDirectory(
			Durin::Testing::GetTestWorkDirectory().parent_path()),
		std::invalid_argument);
}

TEST(FNativeTestProcessSandboxTests, RecreatesAndSafelyRemovesNamedFixtureDirectories)
{
	const std::filesystem::path Fixture =
		Durin::Testing::CreateTestFixtureDirectory("NamedFixture");
	std::ofstream(Fixture / "stale.txt") << "stale";

	EXPECT_EQ(
		Durin::Testing::CreateTestFixtureDirectory("NamedFixture"),
		Fixture);
	EXPECT_FALSE(std::filesystem::exists(Fixture / "stale.txt"));
	EXPECT_TRUE(std::filesystem::is_directory(Fixture));
	EXPECT_GT(Durin::Testing::RemoveTestWorkDirectory(Fixture), 0u);
	EXPECT_FALSE(std::filesystem::exists(Fixture));
}
