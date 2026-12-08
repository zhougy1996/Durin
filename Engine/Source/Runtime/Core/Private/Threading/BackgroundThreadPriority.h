#pragma once

#include "HAL/Platform.h"
#if defined(__APPLE__)
#include <pthread.h>
#include <pthread/qos.h>
#elif defined(__linux__)
#include <pthread.h>
#endif

namespace Durin::LowLevelTasks
{
	// Applies only around a scheduled root delivery, on the consuming Worker.
	class FBackgroundThreadPriority
	{
	public:
		explicit FBackgroundThreadPriority(bool Background)
		{
			if (!Background) return;
#if defined(_WIN32)
			Previous = ::GetThreadPriority(::GetCurrentThread());
			Changed = Previous != THREAD_PRIORITY_ERROR_RETURN &&
				::SetThreadPriority(::GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
#elif defined(__APPLE__)
			Changed = pthread_get_qos_class_np(pthread_self(), &Previous, &Relative) == 0 &&
				Previous != QOS_CLASS_UNSPECIFIED && pthread_set_qos_class_self_np(QOS_CLASS_UTILITY, 0) == 0;
#elif defined(__linux__)
			sched_param Batch{};
			Changed = pthread_getschedparam(pthread_self(), &Previous, &Parameters) == 0 &&
				Previous == SCHED_OTHER && pthread_setschedparam(pthread_self(), SCHED_BATCH, &Batch) == 0;
#endif
		}
		~FBackgroundThreadPriority()
		{
			if (!Changed) return;
#if defined(_WIN32)
			::SetThreadPriority(::GetCurrentThread(), Previous);
#elif defined(__APPLE__)
			pthread_set_qos_class_self_np(Previous, Relative);
#elif defined(__linux__)
			pthread_setschedparam(pthread_self(), Previous, &Parameters);
#endif
		}
	private:
		bool Changed = false;
#if defined(__APPLE__)
		qos_class_t Previous{};
		int Relative{};
#else
		int Previous{};
#if defined(__linux__)
		sched_param Parameters{};
#endif
#endif
	};
}
