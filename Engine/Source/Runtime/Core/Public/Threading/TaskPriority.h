#pragma once

#include "Misc/CoreTypes.h"

namespace Durin::Tasks
{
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
