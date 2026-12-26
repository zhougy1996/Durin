#pragma once

#include "CoreMinimal.h"
#include "Asset/Load.h"
#include "CoreGlobals.h"
#include "HAL/PlatformLTS.h"
#include "Misc/Name.h"
#include "Misc/MountPathTestSupport.h"
#include "DObject/ObjectLifecycle.h"
#include "NativeDObjectTestSupport.h"

#include <gtest/gtest.h>

namespace Durin::Testing
{
	inline auto StartAuthoredAssetRuntimeForTests()
	{
		if (!IsFNameInitialized()) FNameInit();
		return InitializeAssetRuntime();
	}

	// Engine-backed hosts explicitly establish the asset domain before CDO creation.
	// Keep the CoreDObject-only helper independent of Engine.
	inline auto InitializeAssetSystemForTests() -> void
	{
		GGameThreadId = FPlatformLTS::GetCurrentThreadId();
		GIsGameThreadIdInitialized = true;
		static const bool bInitialized = [] {
			const auto Result = StartAuthoredAssetRuntimeForTests();
			requiref(Result, "Failed to initialize test asset runtime: {}", (Result ? std::string{} : Result.error().ToString()));
			return true;
		}();
		(void)bInitialized;
		InitializeDObjectSystemForTests();
	}

	// GameThread-only test scope. Restores the entry configuration, not loaded
	// objects, including when a fatal assertion exits the owning test early.
	class FScopedAssetRuntimeForTests
	{
	public:
		FScopedAssetRuntimeForTests()
			: OriginalConfiguration(GetAssetRuntimeConfiguration()) {}
		FScopedAssetRuntimeForTests(const FScopedAssetRuntimeForTests&) = delete;
		auto operator=(const FScopedAssetRuntimeForTests&)
			-> FScopedAssetRuntimeForTests& = delete;

		~FScopedAssetRuntimeForTests()
		{
			EXPECT_TRUE(Restore()) << "Failed to restore the test asset runtime.";
		}

		[[nodiscard]] auto RestartCooked(const std::filesystem::path& CookRoot, std::string_view Mount = {})
			-> ::testing::AssertionResult
		{
			auto Configuration = FAssetRuntimeConfiguration::Authored();
			const auto Result = FAssetRuntimeConfiguration::Cooked(CookRoot, Configuration);
			if (!Result) return ::testing::AssertionFailure() << Result.error();
			bNeedsRestore = true;
			return Restart(std::move(Configuration), CookRoot, Mount);
		}

		[[nodiscard]] auto Restore() -> ::testing::AssertionResult
		{
			if (!bNeedsRestore) return ::testing::AssertionSuccess();
			const auto Result = Restart(OriginalConfiguration);
			if (Result) bNeedsRestore = false;
			return Result;
		}

	private:
		auto Restart(FAssetRuntimeConfiguration Configuration, const std::filesystem::path& CookRoot = {},
			std::string_view Mount = {}) -> ::testing::AssertionResult
		{
			ShutdownAssetRuntime();
			CollectGarbage(Durin::EObjectFlags::Standalone);
			CookedMounts.reset();
			if (!Mount.empty())
			{
				CookedMounts.emplace();
				RegisterMountPointForTests(std::format("/{}/", Mount), (CookRoot / "Content" / Mount).generic_string(), true, false);
			}
			const auto Result = InitializeAssetRuntime(std::move(Configuration));
			if (!Result) return ::testing::AssertionFailure() << Result.error().ToString();
			return ::testing::AssertionSuccess();
		}

		const FAssetRuntimeConfiguration OriginalConfiguration;
		std::optional<FScopedMountRegistryFixture> CookedMounts;
		bool bNeedsRestore = false;
	};
}
