#pragma once

#include "NativeTaskEnvironment.h"
#include "DynamicRHI.h"
#include "RHIGlobals.h"

namespace Durin::Testing
{
	// Exclusive device ownership. Adapters supply backend and presentation admission.
	class FScopedRHIEnvironment final
	{
	public:
		template<typename TStart>
		FScopedRHIEnvironment(ERHIExecutionMode Mode, TStart&& Start)
			: FScopedRHIEnvironment() // Also unwind acquired state if startup throws.
		{
			if (!GIsGameThreadIdInitialized || !IsInGameThread() || GRenderingThread || GDynamicRHI || GRHIThread)
				throw std::runtime_error("RHI setup requires the registered game thread and an idle RHI.");

			const bool bThreaded = Mode == ERHIExecutionMode::Threaded;
			if (bThreaded) Tasks.emplace();
			const char* Previous = std::getenv("DURIN_RHI_EXECUTION");
			PreviousMode = Previous ? Previous : "";
			if (_putenv_s("DURIN_RHI_EXECUTION", bThreaded ? "threaded" : "inline") != 0)
				throw std::runtime_error("Could not configure RHI execution.");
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
			if (PreviousMode) EXPECT_EQ(_putenv_s("DURIN_RHI_EXECUTION", PreviousMode->c_str()), 0);
		}

		FScopedRHIEnvironment(const FScopedRHIEnvironment&) = delete;
		auto operator=(const FScopedRHIEnvironment&) -> FScopedRHIEnvironment& = delete;

		[[nodiscard]] auto IsCurrent() const -> bool { return Device && Device == GDynamicRHI; }

	private:
		FScopedRHIEnvironment() = default;

		std::optional<FScopedTaskEnvironment> Tasks;
		std::optional<std::string> PreviousMode;
		FDynamicRHI* Device = nullptr;
	};
}
