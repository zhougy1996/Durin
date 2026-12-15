#pragma once

#include "Misc/CoreTypes.h"

namespace Durin::Tasks
{
	namespace Detail
	{
		inline constexpr uint8 LocalQueueBit = 0x04;
		inline constexpr uint8 HighPriorityBit = 0x08;
	}

	// The low two bits select the owner. Worker has no local queue.
	enum class ETaskThread : uint8
	{
		Worker = 0,
		GameThread = 1,
		RenderThread = 2,
		RHIThread = 3,
		GameThread_Local = GameThread | Detail::LocalQueueBit,
		RenderThread_Local = RenderThread | Detail::LocalQueueBit,
		RHIThread_Local = RHIThread | Detail::LocalQueueBit,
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

	// Named schedules extend the queue target with a priority bit. Special modes are exclusive.
	enum class EExtendedTaskPriority : uint8
	{
		None = 0,
		Inline = 0x10,
		TaskEvent = 0x20,

		GameThreadNormalPri = static_cast<uint8>(ETaskThread::GameThread),
		GameThreadHiPri = GameThreadNormalPri | Detail::HighPriorityBit,
		GameThreadNormalPriLocalQueue = static_cast<uint8>(ETaskThread::GameThread_Local),
		GameThreadHiPriLocalQueue = GameThreadNormalPriLocalQueue | Detail::HighPriorityBit,

		RenderThreadNormalPri = static_cast<uint8>(ETaskThread::RenderThread),
		RenderThreadHiPri = RenderThreadNormalPri | Detail::HighPriorityBit,
		RenderThreadNormalPriLocalQueue = static_cast<uint8>(ETaskThread::RenderThread_Local),
		RenderThreadHiPriLocalQueue = RenderThreadNormalPriLocalQueue | Detail::HighPriorityBit,

		RHIThreadNormalPri = static_cast<uint8>(ETaskThread::RHIThread),
		RHIThreadHiPri = RHIThreadNormalPri | Detail::HighPriorityBit,
		RHIThreadNormalPriLocalQueue = static_cast<uint8>(ETaskThread::RHIThread_Local),
		RHIThreadHiPriLocalQueue = RHIThreadNormalPriLocalQueue | Detail::HighPriorityBit,

		Count = TaskEvent + 1 // Exclusive upper bound. Not every smaller value is valid.
	};
}
