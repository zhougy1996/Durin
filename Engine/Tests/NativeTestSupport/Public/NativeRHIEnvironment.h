#pragma once

#include "NativeTestEnvironmentVariable.h"
#include "NativeTaskEnvironment.h"
#include "DynamicRHI.h"
#include "RHIGlobals.h"

namespace Durin::Testing
{
	// One hardware RHI lifetime per test process. Never restart or replace the device
	// to reset a test or exercise recovery. Run incompatible settings in separate processes.
	// See Documentation/Runtime/Rendering/RHI/RHICapabilitiesAndVulkanStartup.md (Device and Queue Publication).
	class FScopedRHIEnvironment final
	{
	public:
		explicit FScopedRHIEnvironment(ERHIInitializationMode Mode)
			: FScopedRHIEnvironment(ResolveRHIExecutionMode(std::getenv("DURIN_RHI_EXECUTION")), Mode) {}

		explicit FScopedRHIEnvironment(ERHIExecutionMode ExecutionMode,
			ERHIInitializationMode Mode = ERHIInitializationMode::Headless)
			: FScopedRHIEnvironment(ExecutionMode, [Mode] { RHIInit(Mode); }) {}

		template<typename TStart>
		FScopedRHIEnvironment(ERHIExecutionMode Mode, TStart&& Start)
			: FScopedRHIEnvironment() // Also unwind acquired state if startup throws.
		{
			if (GRenderingThread || GDynamicRHI || GRHIThread)
				throw std::runtime_error("RHI setup requires an idle RHI.");

			const bool bThreaded = Mode == ERHIExecutionMode::Threaded;
			Execution.emplace("DURIN_RHI_EXECUTION", bThreaded ? "threaded" : "inline");
			Start();
			Device = GDynamicRHI;
			if (!Device || !IsRHIInitialized() || (GRHIThread != nullptr) != bThreaded)
				throw std::runtime_error("RHI started with an unexpected execution mode.");
		}

		~FScopedRHIEnvironment()
		{
			if (Device)
			{
				EXPECT_EQ(GDynamicRHI, Device);
				if (GDynamicRHI == Device) RHIExit();
				EXPECT_EQ(GRHIThread, nullptr);
				EXPECT_EQ(GDynamicRHI, nullptr);
			}
		}

		FScopedRHIEnvironment(const FScopedRHIEnvironment&) = delete;
		auto operator=(const FScopedRHIEnvironment&) -> FScopedRHIEnvironment& = delete;

	private:
		FScopedRHIEnvironment() = default;

		FScopedTaskEnvironment Tasks;
		std::optional<FScopedEnvironmentVariable> Execution;
		FDynamicRHI* Device = nullptr;
	};
}
