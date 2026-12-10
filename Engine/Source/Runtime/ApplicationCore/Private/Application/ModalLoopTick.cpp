#include "Application/ModalLoopTick.h"

namespace Durin
{
	namespace
	{
		FModalLoopTickCallback GModalLoopTickCallback;
	}

	auto SetModalLoopTickCallback(FModalLoopTickCallback Callback) -> void
	{
		GModalLoopTickCallback = std::move(Callback);
	}

	auto RequestModalLoopTick() -> void
	{
		if (GModalLoopTickCallback)
		{
			GModalLoopTickCallback();
		}
	}
}
