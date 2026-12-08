#include "PCH.Core.h"

#include "CoreGlobals.h"
#include "Misc/CoreDelegates.h"

namespace Durin
{
	TMulticastDelegate<void()> FCoreDelegates::OnPreExit;
	TMulticastDelegate<void()> FCoreDelegates::OnExit;

	ITransaction* GUndo = nullptr;
	std::atomic_bool GIsTransacting{false};
	bool GIsEditor = false;
	bool GIsRequestingExit = false;

	uint32 GGameThreadId = 0;
	bool GIsGameThreadIdInitialized = false;


	uint64 GFrameCounter = 0;
	uint64 GFrameCounterRenderThread = 0;
	uint64 GRenderFrameCounter = 0;
	uint64 GRenderFrameCounterRenderThread = 0;
}
