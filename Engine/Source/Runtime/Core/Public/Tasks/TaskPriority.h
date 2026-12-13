#pragma once

#include "Misc/CoreTypes.h"

namespace Durin::Tasks
{
	// Values index the scheduler's per-thread storage diagnostics.
	enum class ETaskThread : uint8
	{
		Worker = 0,
		GameThread = 1, // May execute in a targeted GameThread wait.
		RenderThread_Local = 3, // Serviced by the rendering thread, including during task waits.
		GameThread_Local = 5,
		RenderThread = 6,
		RHIThread = 7,
		RHIThread_Local = 8,
	};

	enum class ETaskPriority : uint8
	{
		High,
		Normal,
		Default = Normal,
		BackgroundHigh,
		BackgroundNormal,
		BackgroundLow,
		Inherit,
		Unknown
	};

	enum class EExtendedTaskPriority : uint8
	{
		None,
		Inline,
		TaskEvent,
		GameThreadNormalPri,
		GameThreadHiPri,
		GameThreadNormalPriLocalQueue,
		GameThreadHiPriLocalQueue,
		RenderThreadNormalPri,
		RenderThreadHiPri,
		RenderThreadNormalPriLocalQueue,
		RenderThreadHiPriLocalQueue,
		RHIThreadNormalPri,
		RHIThreadHiPri,
		RHIThreadNormalPriLocalQueue,
		RHIThreadHiPriLocalQueue,
		Count
	};
}
