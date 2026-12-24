#pragma once

#include "CoreMinimal.h"
#include "Containers/InlineAllocator.h"
#include "RHIResources.h"
#include "RHICompletion.h"
#include "RHITransition.h"

#if ENABLE_RHI_VALIDATION
namespace Durin::RHIValidation { struct FResourceState; }

namespace Durin::RHIValidation
{
	struct FDiagnostic
	{
		const char* Operation = nullptr; // Static command name.
		FName Pass;
	};

	// Resolve once during translation. Replay must never follow a renamed logical handle.
	struct FResourceIdentity
	{
		struct FBuffer
		{
			TRefCountPtr<const FRHIBuffer> Backing;
			uint64 Offset, Size;
		};
		struct FTexture
		{
			TRefCountPtr<const FRHITexture> Image;
			std::shared_ptr<FTextureState> State;
			FRHITextureSubresourceRange Range;
		};
		std::variant<FBuffer, FTexture> Resource;

		RHI_API FResourceIdentity(const FRHIBuffer* Buffer, uint64 Offset, uint64 Size);
		RHI_API FResourceIdentity(const FRHITexture* Texture, FRHITextureSubresourceRange Range);
		RHI_API explicit FResourceIdentity(const FRHIResourceRange& Range);
		RHI_API auto Validate(ERHIAccess Access, ERHIPipeline Pipeline, EAccessCheck Mode = EAccessCheck::Exact) const
			-> std::expected<void, std::string>;
		auto GetState() const -> FResourceState&;
		void Apply(ERHIAccess Access, ERHIPipeline Pipeline, ERHIPipeline Participant = ERHIPipeline::None) const;
		template<class F> void VisitStates(F&& Function) const;
		void RecordTransition(ERHIPipeline Pipeline, uint64 FenceValue) const;
		void MarkUAVWrite() const;
	};

	// All writable slots of one draw or dispatch consume permission together.
	struct FUAVWrites
	{
		ERHIAccess Access;
		ERHIPipeline Pipeline;
		FDiagnostic Diagnostic;
		TInlineArray<FResourceIdentity, 1> Resources;
	};

	struct FAssert
	{
		FResourceIdentity Identity;
		ERHIAccess Access;
		ERHIPipeline Pipeline;
		EAccessCheck Mode = EAccessCheck::Exact;
		uint32 CopyRegion = UINT32_MAX;
		FDiagnostic Diagnostic{};
		RHI_API void Replay() const;
	};

	enum class ETransitionPhase : uint8 { Full, Begin, End };
	struct FTransition
	{
		struct FEntry
		{
			FResourceIdentity Identity;
			ERHIAccess Before, After;
			bool bDiscardTextureContents;
		};
		std::vector<FEntry> Entries;
		ERHIPipeline Pipeline;
		ETransitionPhase Phase;
		ERHIPipeline Sources = Pipeline;
		ERHIPipeline Destinations = Pipeline;
		RHI_API static auto Capture(std::span<const FRHITransitionInfo> Infos, ERHIPipeline Pipeline,
			ETransitionPhase Phase = ETransitionPhase::Full) -> FTransition;
		[[nodiscard]] RHI_API auto TryReplay() const -> std::expected<void, std::string>;
	};

	struct FSetTrackedAccess
	{
		FResourceIdentity Identity;
		FRHITrackedAccess Published;
	};
	struct FTransientLifetime
	{
		std::optional<FResourceIdentity> Before, After;
		std::optional<EPoolEvent> Pool;
		RHI_API explicit FTransientLifetime(const FRHITransientAliasingBarrier& Barrier);
		RHI_API FTransientLifetime(FRHIResource* Resource, EPoolEvent Event);
		[[nodiscard]] RHI_API auto TryReplay(ERHIPipeline Pipeline = ERHIPipeline::Graphics) const -> std::expected<void, std::string>;
	};

	// Detached operations own the edge independently of command and resource lifetimes.
	struct FTransitionFence;
	struct FFenceSignal { std::shared_ptr<FTransitionFence> Fence; };
	struct FFenceWait { std::shared_ptr<FTransitionFence> Fence; };

	// Failure evidence for blocked work. This never signals or waits on a fence.
	struct FSubmissionStatus { FRHIGPUSyncPointRef Point; };

	using FOperation = std::variant<FAssert, FUAVWrites, FTransition, FSetTrackedAccess, FTransientLifetime,
		FFenceSignal, FFenceWait, FSubmissionStatus, std::monostate>;

	struct FOpQueueState
	{
		FRHIQueueId Queue;
		std::vector<FOperation> Operations;
		size_t Cursor = 0;

		auto Pending() { return std::span(Operations).subspan(Cursor); }
	};

	class FOperationList
	{
	public:
		bool empty() const { return Segments.View().empty(); }

	private:
		friend class FTracker;
		friend class FQueueReplay;
		// Independent recordings use one queue. Serial recording may switch.
		TInlineArray<FOpQueueState, 1> Segments;
	};

	class FQueueReplay
	{
	public:
		// Independent executors and fixtures use the canonical two-queue topology.
		explicit FQueueReplay(FRHIQueueId Graphics = {0}, FRHIQueueId Compute = {1})
		{
			Queues[0].Queue = Graphics;
			Queues[1].Queue = Compute;
		}
		FQueueReplay(const FQueueReplay&) = delete;
		FQueueReplay& operator=(const FQueueReplay&) = delete;
		RHI_API void Submit(FOperationList List);
		RHI_API void CheckSubmission();
		RHI_API void Drain();
		RHI_API void Abandon();
		RHI_API uint64 MaxAwaited(FRHIQueueId Destination, FRHIQueueId Source) const;

	private:
		struct FReplayQueue : FOpQueueState
		{
			uint64 FenceValue = 0;
			std::array<uint64, size_t(ERHIPipeline::Num)> MaxAwaitedFenceValues{};
		};
		bool bAbandoned = false;
		bool Replay(FReplayQueue& State, const FOperation& Op);
		void Advance();
		std::array<FReplayQueue, size_t(ERHIPipeline::Num)> Queues{};
		std::unordered_set<std::shared_ptr<FTransitionFence>> Outstanding;
	};

	class FTracker
	{
	public:
		void SelectQueue(FRHIQueueId Id) { Queue = Id; }
		void AddOp(FOperation Op)
		{
			auto& Segments = Current.Segments;
			if (Segments.View().empty() || Segments.View().back().Queue != Queue)
				Segments.Push({Queue});
			Segments.View().back().Operations.push_back(std::move(Op));
		}
		RHI_API void Transition(std::span<const FRHITransitionInfo> Infos, ERHIPipeline Pipeline,
			ETransitionPhase Phase = ETransitionPhase::Full);
		RHI_API void SplitTransition(const FRHITransition& Split, ERHIPipeline Pipeline, ETransitionPhase Phase);
		void Append(FOperationList List)
		{
			// A parallel pass child runs on its parent's physical queue.
			for (auto& Segment : List.Segments.View())
				Current.Segments.Push({Queue, std::move(Segment.Operations)});
		}
		auto Finalize() -> FOperationList
		{
			Queue = {};
			return std::exchange(Current, {});
		}

	private:
		FRHIQueueId Queue{};
		FOperationList Current;
	};
}
#endif
