#pragma once

#include "CoreMinimal.h"

namespace Durin
{
	// Drives a concrete stack-owned module through isolated startup and shutdown in tests.
	class FModuleTestHarness final
	{
	public:
		explicit FModuleTestHarness(FName ModuleName);
		~FModuleTestHarness();

		FModuleTestHarness(const FModuleTestHarness&) = delete;
		auto operator=(const FModuleTestHarness&) -> FModuleTestHarness& = delete;

		// Starts exactly one module and requires Shutdown before harness destruction.
		auto Start(IModuleInterface& Module) -> void;
		auto Shutdown() -> void;

		static auto InstallStartedModule(
			FName ModuleName,
			std::unique_ptr<IModuleInterface> Module
		) -> IModuleInterface*;

	private:
		FName ModuleName;
		IModuleInterface* StartedModule = nullptr;
	};
}
