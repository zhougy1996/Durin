#pragma once

#include "CoreMinimal.h"

#include "Threading/Task.h"

namespace Durin
{
	namespace
	{
		// Scheduler fixtures supply explicit payload estimates for accounting tests.
		template<typename F>
		auto SubmitKernelTask(const char* Name, F&& Function, const FTaskLaunchOptions& Options = {},
			std::span<const Tasks::FTask> Inputs = {}) -> Tasks::FTask
		{
			auto Node = std::make_unique<Tasks::Detail::TExecutableTaskBase<std::decay_t<F>, void>>(Name, Options, std::forward<F>(Function));
			Tasks::FTask Handle;
			FTaskBase::Launch(std::move(Node), Handle, Options.Pipe, Inputs);
			return Handle;
		}
	}
}
