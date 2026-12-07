#pragma once

#include "Threading/Task.h"

namespace Durin::Tasks::Private
{
	// Queue owners and scheduler fixtures may address a specific local queue.
	template<typename F>
	auto LaunchOnQueue(const char* Name, F&& Function, ETaskThread Thread,
		EQueuedWorkPriority Priority = EQueuedWorkPriority::Normal, FTaskAttribution Attribution = {})
	{
		return Detail::LaunchTaskImpl(Name, std::forward<F>(Function),
			{.Attribution = Attribution, .Target = Thread, .Priority = Priority});
	}

	template<typename F, Detail::CTaskPrerequisites R>
	auto LaunchOnQueue(const char* Name, F&& Function, const R& Inputs, ETaskThread Thread,
		EQueuedWorkPriority Priority = EQueuedWorkPriority::Normal, FTaskAttribution Attribution = {})
	{
		return Detail::LaunchAfter(Name, std::forward<F>(Function), Inputs,
			{.Attribution = Attribution, .Target = Thread, .Priority = Priority});
	}
}
