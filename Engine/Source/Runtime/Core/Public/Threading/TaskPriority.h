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
		GameThreadNormal,
		GameThreadHigh,
		Inline,
		RenderThreadNormal,
		RenderThreadHigh,
		RHIThreadNormal,
		RHIThreadHigh,
		GameThreadNormalLocalQueue,
		GameThreadHighLocalQueue,
		RenderThreadNormalLocalQueue,
		RenderThreadHighLocalQueue,
		RHIThreadNormalLocalQueue,
		RHIThreadHighLocalQueue,
		Unknown
	};
}
