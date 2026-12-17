#include "NativeTestSupport.h"
#include "Tasks/TaskScheduler.h"

#include "CoreMinimal.h"
#include "CoreGlobals.h"
#include "HAL/PlatformLTS.h"
#include "HAL/PlatformProcess.h"
#include "Misc/Guid.h"
#include "Modules/ModuleManager.h"
#include "Profiling/Profiling.h"

#include <gtest/gtest.h>

namespace Durin::Testing
{
	namespace
	{
		auto ProcessWorkDirectory() -> std::filesystem::path&
		{
			static std::filesystem::path Directory;
			return Directory;
		}

		auto MakeNonce() -> std::string
		{
			std::string Nonce = FGuid::NewGuid().ToString();
			std::erase(Nonce, '-');
			return Nonce;
		}

		auto ResolveContainedWorkPath(const std::filesystem::path& Path)
			-> std::filesystem::path
		{
			if (Path.empty())
			{
				throw std::invalid_argument(
					"Native test work path must not be empty.");
			}

			const std::filesystem::path WorkDirectory =
				std::filesystem::weakly_canonical(GetTestWorkDirectory());
			const std::filesystem::path Candidate =
				std::filesystem::weakly_canonical(
					Path.is_absolute() ? Path : WorkDirectory / Path);
			const std::filesystem::path Relative =
				Candidate.lexically_relative(WorkDirectory);
			if (Relative.empty()
				|| Relative == "."
				|| *Relative.begin() == "..")
			{
				throw std::invalid_argument(
					"Native test work path must remain below the process sandbox.");
			}
			return Candidate;
		}

		auto PrepareWorkSubdirectory(const std::filesystem::path& RelativePath, bool bReset)
			-> std::filesystem::path
		{
			if (RelativePath.empty() || RelativePath.is_absolute())
				throw std::invalid_argument("Native test work subdirectory must be a non-empty relative path.");

			const auto Result = ResolveContainedWorkPath(RelativePath);
			if (bReset) std::filesystem::remove_all(Result);
			std::filesystem::create_directories(Result);
			return std::filesystem::weakly_canonical(Result);
		}

		auto CreateUniqueRunDirectory(const std::filesystem::path& WorkRoot) -> std::filesystem::path
		{
			const auto ProcessId = FPlatformProcess::CurrentProcessId();
			const std::filesystem::path RunsRoot =
				std::filesystem::absolute(WorkRoot / "Runs").lexically_normal();
			std::filesystem::create_directories(RunsRoot);

			for (std::uint32_t Attempt = 0; Attempt != 64; ++Attempt)
			{
				const std::filesystem::path Candidate =
					RunsRoot / ("run-p" + std::to_string(ProcessId) + "-" + MakeNonce());
				std::error_code ErrorCode;
				if (std::filesystem::create_directory(Candidate, ErrorCode))
				{
					return std::filesystem::weakly_canonical(Candidate);
				}
				if (ErrorCode)
				{
					throw std::filesystem::filesystem_error(
						"Failed to create native-test process sandbox",
						Candidate,
						ErrorCode);
				}
			}

			throw std::runtime_error(
				"Failed to allocate a unique native-test process sandbox after 64 attempts.");
		}

		constexpr std::string_view DeathTestParentWorkEnvironment =
			"DURIN_TEST_DEATH_PARENT_WORK";

		auto IsGoogleTestDeathChild(int ArgumentCount, char** Arguments) -> bool
		{
			constexpr std::string_view Prefix = "--gtest_internal_run_death_test=";
			for (int Index = 1; Index < ArgumentCount; ++Index)
			{
				if (Arguments[Index] != nullptr
					&& std::string_view(Arguments[Index]).starts_with(Prefix))
				{
					return true;
				}
			}
			return false;
		}

		auto PublishDeathTestParentWork(
			const std::filesystem::path& WorkDirectory) -> void
		{
			const std::string Value = WorkDirectory.string();
#if defined(_WIN32)
			if (_putenv_s(DeathTestParentWorkEnvironment.data(), Value.c_str()) != 0)
#else
			if (setenv(DeathTestParentWorkEnvironment.data(), Value.c_str(), 1) != 0)
#endif
			{
				throw std::runtime_error(
					"Failed to publish the native-test parent sandbox for death-test children.");
			}
		}

	}

	auto GetTestWorkDirectory() -> const std::filesystem::path&
	{
		const auto& Directory = ProcessWorkDirectory();
		if (Directory.empty())
		{
			throw std::logic_error(
				"Native test work directory was requested before the Durin test harness initialized.");
		}
		return Directory;
	}

	auto CreateTestWorkSubdirectory(const std::filesystem::path& RelativePath)
		-> std::filesystem::path
	{
		return PrepareWorkSubdirectory(RelativePath, false);
	}

	auto CreateTestFixtureDirectory(const std::filesystem::path& RelativePath)
		-> std::filesystem::path
	{
		return PrepareWorkSubdirectory(RelativePath, true);
	}

	auto RemoveTestWorkDirectory(const std::filesystem::path& Path)
		-> std::uintmax_t
	{
		return std::filesystem::remove_all(ResolveContainedWorkPath(Path));
	}

	auto RemoveTestWorkDirectory(
		const std::filesystem::path& Path,
		std::error_code& ErrorCode) noexcept -> std::uintmax_t
	{
		try
		{
			return std::filesystem::remove_all(
				ResolveContainedWorkPath(Path),
				ErrorCode);
		}
		catch (const std::invalid_argument&)
		{
			ErrorCode = std::make_error_code(std::errc::permission_denied);
			return 0;
		}
		catch (const std::filesystem::filesystem_error& Exception)
		{
			ErrorCode = Exception.code();
			return 0;
		}
	}

	auto RunNativeTests(
		int ArgumentCount,
		char** Arguments,
		const std::filesystem::path& WorkRoot,
		bool bUsesDerivedDataCache) -> int
	{
		GGameThreadId = FPlatformLTS::GetCurrentThreadId();
		GIsGameThreadIdInitialized = true;
		Profiling::FProcessSession ProfilingSession;
		// Flag parsing compacts argv. Keep the process's original array intact:
		// macOS Foundation may read it lazily from a background runtime thread.
		std::vector<char*> ParsedArguments(Arguments, Arguments + ArgumentCount);
		ParsedArguments.push_back(nullptr);
		Arguments = ParsedArguments.data();
		const bool DeathTestChild =
			IsGoogleTestDeathChild(ArgumentCount, Arguments);
		const char* KeepWorkEnvironment = std::getenv("DURIN_TEST_KEEP_WORK");
		const bool KeepWork = KeepWorkEnvironment && std::string_view(KeepWorkEnvironment) == "1";

		// The generated main publishes the directory before any test workers start.
		const char* ParentWork = DeathTestChild ? std::getenv(DeathTestParentWorkEnvironment.data()) : nullptr;
		auto& WorkDirectory = ProcessWorkDirectory();
		WorkDirectory = CreateUniqueRunDirectory(
			ParentWork ? std::filesystem::path(ParentWork) / "DeathChildren" : WorkRoot);
		if (!DeathTestChild)
		{
			PublishDeathTestParentWork(WorkDirectory);
		}

		std::cout << "[ DURIN   ] Test work directory: "
			<< WorkDirectory.string() << '\n';
		std::cout.flush();

		::testing::InitGoogleTest(&ArgumentCount, Arguments);
		const bool bStartDerivedDataCache = bUsesDerivedDataCache && !GTEST_FLAG_GET(list_tests);
		if (bStartDerivedDataCache && !FModuleManager::Get().LoadModule("DerivedDataCache"))
			throw std::runtime_error("Could not start the DerivedDataCache test dependency.");
		const int Result = RUN_ALL_TESTS();
		if (bStartDerivedDataCache && FModuleManager::Get().IsModuleLoaded("DerivedDataCache"))
			FModuleManager::Get().ShutdownModule("DerivedDataCache");

		// Tests may initialize the process-global scheduler through shared test
		// support. Stop and join its workers while logging is still alive instead
		// of relying on cross-translation-unit static destruction order.
		ShutdownTaskScheduler();

		if (Result != 0 || KeepWork)
		{
			std::cout << "[ DURIN   ] Preserved test work directory: " << WorkDirectory.string() << '\n';
		}
		else
		{
			std::error_code Error;
			std::filesystem::remove_all(WorkDirectory, Error);
			if (Error)
			{
				std::cerr << "[ DURIN   ] Failed to clean test work directory "
					<< WorkDirectory.string() << ": " << Error.message() << '\n';
			}
		}
		return Result;
	}
}
