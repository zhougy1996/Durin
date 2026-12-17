#pragma once

#include "NativeTaskEnvironment.h"
#include "RenderingThread.h"

namespace Durin::Testing
{
	// CPU render commands and test doubles need a queue without a hardware device.
	class FScopedRenderingThread final
	{
	public:
		FScopedRenderingThread()
		{
			if (GRenderingThread)
				throw std::runtime_error("Render queue already has an owner.");
			InitRenderingThread();
		}

		~FScopedRenderingThread()
		{
			ShutdownRenderingThread();
			GRenderFrameCounterRenderThread = PreviousFrame;
		}

	private:
		FScopedTaskEnvironment Tasks;
		const uint64 PreviousFrame = GRenderFrameCounterRenderThread;
	};
}
