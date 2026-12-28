#include "Renderers/InstanceCullingReadback.h"
#include "Renderers/InstanceCullingContext.h"
#include "RDG/RDGBufferTransfer.h"
#include "RHICommandList.h"

namespace Durin
{
	void FInstanceCullingReadback::Enqueue(FRHICommandListImmediate& Commands, const FRDGBufferAccess& Source,
		const FInstanceCullingContext& Context, const FRDGBufferInterval& Range)
	{
		CandidateCount = Context.GetCandidateCount();
		if (!CandidateCount) return Cancel();
		const auto Arguments = Context.GetIndirectArgs();
		require(Arguments.size_bytes() == Range.Size);
		Expected.assign(Arguments.begin(), Arguments.end());
		EnqueueRDGBufferReadback(Commands, Source, Readback, Range.Offset, Range.Size);
	}

	auto FInstanceCullingReadback::Poll(FGPUCullingVisibilityCounts& OutCounts) -> ERHIGPUReadbackState
	{
		std::lock_guard Lock(Mutex);
		ResolveLocked();
		if (Counts) OutCounts = *Counts;
		return State;
	}

	auto FInstanceCullingReadback::ResolveLocked() -> void
	{
		if (State != ERHIGPUReadbackState::Pending) return;
		State = Readback.GetState();
		if (State != ERHIGPUReadbackState::Ready) return;
		const uint64 NumBytes = Expected.size() * sizeof(FRHIDrawIndexedIndirectArguments);
		if (Expected.empty() || NumBytes > UINT32_MAX || Readback.GetDataSize() != NumBytes)
		{
			State = ERHIGPUReadbackState::Failed;
			return;
		}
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
		Counts = Parse();
		Readback.Unlock();
		if (!Counts) State = ERHIGPUReadbackState::Failed;
	}
	} // namespace Durin
