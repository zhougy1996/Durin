#pragma once

#include "CoreGlobals.h"
#include "RHICommandList.h"

namespace Durin::Tests
{
	class FSceneQualificationFrame final
	{
	public:
		explicit FSceneQualificationFrame(Durin::FRHICommandListImmediate& InCommands) : Commands(InCommands)
		{
			++Durin::GRenderFrameCounterRenderThread;
			Commands.GetExecutor().SubmitBeginFrame();
		}
		~FSceneQualificationFrame()
		{
			Commands.GetExecutor().SubmitEndFrame();
		}
	private:
		Durin::FRHICommandListImmediate& Commands;
	};
}
