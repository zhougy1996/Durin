#pragma once

#include "CoreMinimal.h"
#include "RHICommandList.h"
#include "RendererAPI.h"
#include "Threading/Task.h"

namespace Durin { struct FSceneView; }

namespace Durin::RendererPrivate
{
	struct FMeshDrawRecordingPolicy
	{
		FMeshDrawRecordingPolicy();
		auto GetTaskCount(uint32 NumDraws) const -> uint32;
		uint32 Width = 8;
		uint32 MinDrawsPerCommandList = 64;
	};

	// UE-style per-pass recording group. Workers borrow the prepared pass until
	// Dispatch joins them; the parent owns the inserted RHI payload afterwards.
	class FParallelCommandListSet : public FMeshDrawRecordingPolicy
	{
	public:
		RENDERER_API FParallelCommandListSet(const FSceneView& View, FRHICommandList& Parent, FRHIParallelRenderPassRef CompletePass = {});
		RENDERER_API ~FParallelCommandListSet();
		FParallelCommandListSet(const FParallelCommandListSet&) = delete;
		auto operator=(const FParallelCommandListSet&) -> FParallelCommandListSet& = delete;
		// Prepare runs on the caller before the worker starts. The set owns and joins both list and task.
		RENDERER_API auto NewParallelCommandList(const char* TaskName, TMoveOnlyFunction<void(FRHISubCommandList&)> Record,
			TMoveOnlyFunction<void(FRHISubCommandList&)> Prepare = {}) -> Tasks::FTask;
		RENDERER_API auto Dispatch() -> bool;
		// Mesh recorders guarantee FinishRecording. Attach them before collecting their CPU statistics.
		auto InsertRecordingPass(FRHICommandList::EChildTranslation Policy) -> void;
		auto GetParentCommandList() const -> FRHICommandList& { return Parent; }
		auto SetViewportAndScissor(FRHICommandList& Commands) const -> void;
		auto GetCompletePass() const -> const FRHIParallelRenderPassRef& { return CompletePass; }
		float MinDepth = 0.0f, MaxDepth = 1.0f;
		std::vector<Tasks::FTask> Prerequisites;
	private:
		struct FRecording
		{
			std::unique_ptr<FRHISubCommandList> Commands;
			Tasks::FTask Completion;
		};
		FRHICommandList& Parent;
		FRHIParallelRenderPassRef CompletePass;
		std::array<float, 4> ViewRect;
		std::vector<FRecording> Recordings;
		bool bDispatched = false;
	};
	// Runs are contiguous in visible-command order. Store the range rather than
	// allocating a member vector for every singleton or compatible group.
	struct FMeshDrawCommandRun
	{
		uint32 FirstCommand = 0;
		uint32 NumCommands = 0;
		auto GetDrawIndices() const { return std::views::iota(FirstCommand, FirstCommand + NumCommands); }
	};
}
