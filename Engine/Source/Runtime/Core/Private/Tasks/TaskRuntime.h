#pragma once

#include "Logging/LogMacros.h"
#include "Misc/CoreStd.h"
#include "Templates/GuardValue.h"

namespace Durin
{
	class FTaskBase;
	namespace Tasks { class FPipe; }

	class FTaskWaitDeadline
	{
	public:
		explicit FTaskWaitDeadline(double Seconds) : TimeoutSeconds(Seconds >= 0 ? Seconds : 0) {}
		auto Remaining() const -> double
		{
			return std::max(0.0, TimeoutSeconds - std::chrono::duration<double>(
				std::chrono::steady_clock::now() - Start).count());
		}
		auto IsExpired() const -> bool { return Remaining() == 0; }
	private:
		std::chrono::steady_clock::time_point Start = std::chrono::steady_clock::now();
		double TimeoutSeconds;
	};

	struct FTaskExecutionContext
	{
		FTaskBase* Task = nullptr;
		Tasks::FPipe* Pipe = nullptr;
	};

	class FTaskExecutionScope
	{
	public:
		FTaskExecutionScope(FTaskBase& Task, Tasks::FPipe* Pipe);
		// Independent limiter callbacks cannot attach children to their waiter.
		FTaskExecutionScope();
		static auto CurrentPipe() -> Tasks::FPipe*;
	private:
		TGuardValue<FTaskExecutionContext> Restore;
	};

	template<typename F>
	auto InvokeTaskBody(const char* Name, F&& Body) noexcept -> void
	{
		try
		{
			Body();
		}
		catch (const std::exception& Exception)
		{
			DURIN_FATAL("Unhandled exception in task '{}': {}", Name, Exception.what());
			std::terminate();
		}
		catch (...)
		{
			DURIN_FATAL("Unhandled exception in task '{}'.", Name);
			std::terminate();
		}
	}
}
