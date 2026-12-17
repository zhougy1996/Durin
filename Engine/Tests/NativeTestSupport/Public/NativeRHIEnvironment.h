#pragma once

#include "NativeTestEnvironmentVariable.h"
#include "NativeTaskEnvironment.h"
#include "DynamicRHI.h"
#include "RHIGlobals.h"

namespace Durin::Testing
{
	// Exclusive device ownership. Adapters supply backend and presentation admission.
	class FScopedRHIEnvironment final
	{
	public:
		explicit FScopedRHIEnvironment(ERHIInitializationMode Mode)
			: FScopedRHIEnvironment(ResolveRHIExecutionMode(std::getenv("DURIN_RHI_EXECUTION")),
				[Mode] { return RHIInit(Mode); }) {}

		template<typename TStart>
		FScopedRHIEnvironment(ERHIExecutionMode Mode, TStart&& Start, FTaskEnvironmentOptions TaskOptions = {})
			: FScopedRHIEnvironment() // Also unwind acquired state if startup throws.
		{
			if (!GIsGameThreadIdInitialized || !IsInGameThread() || GRenderingThread || GDynamicRHI || GRHIThread)
				throw std::runtime_error("RHI setup requires the registered game thread and an idle RHI.");

			const bool bThreaded = Mode == ERHIExecutionMode::Threaded;
			if (bThreaded) Tasks.emplace(TaskOptions);
			Execution.emplace("DURIN_RHI_EXECUTION", bThreaded ? "threaded" : "inline");
			if (!Start()) throw std::runtime_error("RHI initialization failed.");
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

		[[nodiscard]] auto IsCurrent() const -> bool { return Device && Device == GDynamicRHI; }

	private:
		FScopedRHIEnvironment() = default;

		std::optional<FScopedTaskEnvironment> Tasks;
		std::optional<FScopedEnvironmentVariable> Execution;
		FDynamicRHI* Device = nullptr;
	};
}
