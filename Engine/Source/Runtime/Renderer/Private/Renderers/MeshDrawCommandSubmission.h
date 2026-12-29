#pragma once

#include "CoreMinimal.h"
#include "RDG/RDG.h"
#include "RHICommandList.h"
#include "RendererAPI.h"
#include "Renderers/InstanceCullingDrawParams.h"
#include "Renderers/MeshDrawCommandPassSet.h"
#include "Renderers/MeshPassProcessor.h"
#include "Renderers/SceneViewPreparation.h"

namespace Durin::RendererPrivate
{
	enum class EMeshRecordingPolicy : uint8 { Auto, Serial, Parallel };
	auto GetMeshRecordingPolicy() -> EMeshRecordingPolicy;
	RENDERER_API auto MeshRecordingWidth(EMeshRecordingPolicy Policy, uint32 Estimate) -> uint32;

	struct FMeshDrawRanges
	{
		uint32 Count;
		uint32 Width;
		uint32 SerialTail;

		uint32 NumRanges() const
		{
			require(SerialTail <= Count);
			return Count ? std::clamp(Width, 1u, Count - SerialTail + uint32(SerialTail != 0)) : 0;
		}

		// Keep sorted translucency together, even when the estimate exceeded the final count.
		FMeshDrawCommandRun operator[](uint32 Index) const
		{
			const auto Ranges = NumRanges();
			require(Index < Ranges);
			if (Ranges == 1) return {0, Count};
			const auto Prefix = Count - SerialTail;
			const auto Parts = Ranges - uint32(SerialTail != 0);
			if (Index == Parts) return {Prefix, SerialTail};
			const auto First = static_cast<uint32>(uint64(Prefix) * Index / Parts);
			const auto End = static_cast<uint32>(uint64(Prefix) * (Index + 1) / Parts);
			return {First, End - First};
		}
	};

	// Read the final draw status only after graph execution joins all ranges.
	template<class F>
	void FParallelMeshDrawCommandPass::DispatchRanges(FRDGDispatchPassBuilder& Builder,
		const FMeshDrawRanges& Ranges, F Record)
	{
		DrawStatus.store(Ranges.Count ? EMeshDrawStatus::Complete : EMeshDrawStatus::Empty, std::memory_order_relaxed);
		for (uint32 Index = 0; Index < Ranges.NumRanges(); ++Index)
		{
			Builder.Launch([this, Record, Run = Ranges[Index]](FRHICommandList& Commands) {
				if (!Record(Commands, Run.FirstCommand, Run.NumCommands))
					DrawStatus.store(EMeshDrawStatus::Incomplete, std::memory_order_relaxed);
			});
		}
	}

	template<CRDGParameters P>
	auto AddPreparedMeshPass(FRDGBuilder& Graph, FRHIEventNameView Name, FParallelMeshDrawCommandPass* Pass,
		FSceneViewRect Rect, P* Parameters) -> FRDGPassHandle
	{
		// A missing mesh pass still executes the declared attachment actions.
		return Graph.AddDispatchPass(Name, Parameters, ERDGPassFlags::Raster,
			[Pass, Rect](FRDGDispatchPassBuilder& Builder, const P& Params) {
				if (Pass) Pass->Dispatch(Builder, Params.InstanceCulling, Rect);
			});
	}

	template<CRDGParameters P>
	auto AddMeshPass(FRDGBuilder& Graph, FRHIEventNameView Name, FParallelMeshDrawCommandPass* Pass,
		FSceneViewRect Rect, P* Parameters) -> std::expected<FRDGPassHandle, ERenderViewResult>
	{
		if (Pass && !Pass->BuildRenderingCommands(Graph, Parameters->InstanceCulling))
			return std::unexpected(ERenderViewResult::RendererResourcesUnavailable);
		return AddPreparedMeshPass(Graph, Name, Pass, Rect, Parameters);
	}
}
