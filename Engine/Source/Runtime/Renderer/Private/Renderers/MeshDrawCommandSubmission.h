#pragma once

#include "CoreMinimal.h"
#include "RHICommandList.h"
#include "RendererAPI.h"
#include "Tasks/Task.h"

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

	class FParallelCommandListSet : public FMeshDrawRecordingPolicy
	{
	public:
		RENDERER_API FParallelCommandListSet(const FSceneView& View, FRHICommandList& Parent, FRHIParallelRenderPassRef CompletePass = {});
		RENDERER_API ~FParallelCommandListSet();
		FParallelCommandListSet(const FParallelCommandListSet&) = delete;
		auto operator=(const FParallelCommandListSet&) -> FParallelCommandListSet& = delete;
		auto GetParentCommandList() const -> FRHICommandList& { return Parent; }
		auto SetViewportAndScissor(FRHICommandList& Commands) const -> void;
		auto GetCompletePass() const -> const FRHIParallelRenderPassRef& { return CompletePass; }
		float MinDepth = 0.0f, MaxDepth = 1.0f;
	private:
		friend struct FParallelMeshDrawCommandPass;
		auto NewParallelCommandList(TMoveOnlyFunction<bool(FRHISubCommandList&)> Record) -> void;
		auto Dispatch() -> bool;
		struct FRecording
		{
			std::unique_ptr<FRHISubCommandList> Commands;
			Tasks::TTask<bool> Completion;
		};
		FRHICommandList& Parent;
		FRHIParallelRenderPassRef CompletePass;
		std::array<float, 4> ViewRect;
		std::vector<FRecording> Recordings;
		bool bDispatched = false;
	};
}
