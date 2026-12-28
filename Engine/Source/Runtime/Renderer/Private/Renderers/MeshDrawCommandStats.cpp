#include "Renderers/MeshDrawCommandStats.h"
#include "Renderers/InstanceCullingDrawParams.h"
#include "RDG/RDGBufferTransfer.h"
#include "RHICommandList.h"

namespace Durin
{
	FGPUCullingVisibilityQuery::FGPUCullingVisibilityQuery(uint32 Candidates,
		std::span<const FRHIDrawIndexedIndirectArguments> ExpectedArguments)
		: CandidateCount(Candidates), Expected(ExpectedArguments.begin(), ExpectedArguments.end())
	{
	}

	auto FGPUCullingVisibilityQuery::ResolveLocked() const -> void
	{
		if (State != ERHIGPUReadbackState::Pending) return;
		State = Readback.GetState();
		if (State != ERHIGPUReadbackState::Ready) return;
		const uint64 NumBytes = Expected.size() * sizeof(FRHIDrawIndexedIndirectArguments);
		if (Expected.empty() || !CandidateCount || NumBytes > UINT32_MAX || Readback.GetDataSize() != NumBytes) { State = ERHIGPUReadbackState::Failed; return; }
		const auto* Bytes = static_cast<const std::byte*>(Readback.Lock(static_cast<uint32>(NumBytes)));
		if (!Bytes) { State = ERHIGPUReadbackState::Failed; return; }
		auto Parse = [&]() -> std::optional<FGPUCullingVisibilityCounts> {
			if (Expected.front().FirstInstance != 0) return {};
			uint32 Visible = 0;
			for (size_t Index = 0; Index < Expected.size(); ++Index)
			{
				FRHIDrawIndexedIndirectArguments Actual;
				std::memcpy(&Actual, Bytes + Index * sizeof(Actual), sizeof(Actual));
				const auto& Reference = Expected[Index];
				const uint32 End = Index + 1 < Expected.size() ? Expected[Index + 1].FirstInstance : CandidateCount;
				if (End <= Reference.FirstInstance || End > CandidateCount || Actual.IndexCount != Reference.IndexCount
					|| Actual.FirstIndex != Reference.FirstIndex || Actual.VertexOffset != Reference.VertexOffset
					|| Actual.FirstInstance != Reference.FirstInstance || Actual.InstanceCount > End - Reference.FirstInstance) return {};
				Visible += Actual.InstanceCount;
			}
			return FGPUCullingVisibilityCounts{CandidateCount, Visible, CandidateCount - Visible};
		};
		Counts = Parse(); Readback.Unlock();
		if (!Counts) State = ERHIGPUReadbackState::Failed;
	}

	auto FGPUCullingVisibilityQuery::GetState() const -> ERHIGPUReadbackState
	{
		std::lock_guard Lock(Mutex);
		ResolveLocked();
		return State;
	}

	auto FGPUCullingVisibilityQuery::GetCounts() const -> std::optional<FGPUCullingVisibilityCounts>
	{
		std::lock_guard Lock(Mutex);
		ResolveLocked();
		return Counts;
	}

}

namespace Durin::RendererPrivate
{
	auto FMeshDrawCommandStatsManager::QueueDrawRDGIndirectArgsReadback(FRDGBuilder& Graph, EMeshPipelinePass Pass,
		const FInstanceCullingDrawParams& Draw, FRDGPassHandle DrawPass,
		TMoveOnlyFunction<FGPUCullingVisibilityQuery::FInput()> Observe) -> std::shared_ptr<const FGPUCullingVisibilityQuery>
	{
		if (!CollectGPUVisibilityStats()) return {};
		auto& Statistics = GetPassStats(Pass);
		require(!Statistics.GPUVisibility);
		auto Query = std::make_shared<FGPUCullingVisibilityQuery>();
		Statistics.GPUVisibility = Query;
		using P = FRDGBufferReadbackParameters;
		auto Parameters = Graph.AllocParameters<P>();
		Parameters->Source = RDGCopySource(Draw.DrawIndirectArgsBuffer);
		const auto ReadbackPass = Graph.AddPass(RDG_EVENT_NAME("MeshDrawCommandStats.Readback"), ERDGPassType::Copy, Parameters,
			[Query, &Result = Draw.Result, Observe = std::move(Observe)](FRHICommandListImmediate& Commands, const P& Parameters) mutable {
				const auto Input = Observe();
				if (!Input.Candidates) { Query->Readback.Cancel(); return; }
				const auto Range = Result.IndirectArgs;
				require(Input.Arguments.size_bytes() == Range.Size);
				Query->CandidateCount = Input.Candidates;
				Query->Expected.assign(Input.Arguments.begin(), Input.Arguments.end());
				EnqueueRDGBufferReadback(Commands, Parameters.Source, Query->Readback, Range.Offset, Range.Size);
			});
		Graph.AddPassDependency(DrawPass, ReadbackPass);
		Graph.MarkPassRoot(ReadbackPass, "Explicit mesh draw statistics observer");
		return Query;
	}
}
