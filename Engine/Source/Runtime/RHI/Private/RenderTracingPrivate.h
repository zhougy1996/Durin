#pragma once

#include "CoreMinimal.h"
#include "RenderTracing.h"

#if !DURIN_BUILD_SHIPPING
namespace Durin::RenderTracing
{
	// Wire tags are shared with SummarizeTranslation.py. Fields follow their
	// declared order, each encoded as an unsigned little-endian 64-bit value.
	enum class EEvent : uint8
	{
		Graph = 1, Pass, PassEnd, Child, TextureBatch,
		Finish = 10, Cancel, Dispatch, Retire, Detach,
		Run = 20, Chain, Slice, Job, JobEnd, Replay, ReplayEnd, Finalize, Bind, Signal, Parent, SerialSlice,
		Submission = 40, Owner, Handoff, SubmitEnd, NativeSubmit
	};
	enum class EMode : uint8 { Serial, Primary, Child };
	enum class ESplit : uint8 { First, Forced, Budget };
	enum class EMutation : uint8 { Explicit, Buffer, Texture, Write, Readback, Ownership, Present, Split, Init, Upload };
	enum class ERestriction : uint8 { None, Immediate, Binding, Mixed, SerialCommand, PassBoundary, Unsupported, Disabled, Empty, Scope };

	void Emit(EEvent Tag, std::initializer_list<uint64> Fields, std::string_view Label = {});

	inline void BeginRun(uint64 Run, uint64 Submission, EMode Mode, uint64 Gate)
	{
		Emit(EEvent::Run, {Run, Submission, static_cast<uint64>(Mode), Gate});
	}

	inline void BindMutationFence(uint64 Run, uint64 List, uint64 Task, EMutation Effect)
	{
		Emit(EEvent::Bind, {Run, List, Task, static_cast<uint64>(Effect)});
	}

	inline void BeginChain(uint64 Chain, uint64 Run, ESplit Cause)
	{
		Emit(EEvent::Chain, {Chain, Run, static_cast<uint64>(Cause)});
	}
}
#endif
