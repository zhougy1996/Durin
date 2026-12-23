#pragma once

#include "CoreMinimal.h"
#include "Containers/InlineAllocator.h"
#include "RHIResources.h"
#include "RHICompletion.h"
#include "RHITransition.h"

#if ENABLE_RHI_VALIDATION
namespace Durin { class FRHITransition; }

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
		void Apply(ERHIAccess Access, ERHIPipeline Pipeline) const;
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
			bool bDiscardContents;
		};
		std::vector<FEntry> Entries;
		ERHIPipeline Pipeline;
		ETransitionPhase Phase;
		ERHIPipeline Sources = ERHIPipeline::None;
		ERHIPipeline Destinations = ERHIPipeline::None;
		RHI_API static auto Capture(std::span<const FRHITransitionInfo> Infos, ERHIPipeline Pipeline,
			ETransitionPhase Phase = ETransitionPhase::Full) -> FTransition;
		[[nodiscard]] RHI_API auto TryReplay() const -> std::expected<void, std::string>;
	};

	struct FSetTrackedAccess
	{
		FResourceIdentity Identity;
		FRHITrackedAccess Published;
	};
	struct FAliasingOverlap
	{
		std::optional<FResourceIdentity> Before;
		FResourceIdentity After;
	};

	// Detached operations own the edge independently of command and resource lifetimes.
	struct FTransitionFence;
	struct FFenceSignal { std::shared_ptr<FTransitionFence> Fence; };
	struct FFenceWait { std::shared_ptr<FTransitionFence> Fence; };

	// Legacy submission waits may observe one point repeatedly.
	struct FSignal { FRHIGPUSyncPointRef Point; };
	struct FWait { FRHIGPUSyncPointRef Point; };

	using FOperation = std::variant<FAssert, FTransition, FSetTrackedAccess, FAliasingOverlap,
		FFenceSignal, FFenceWait, FSignal, FWait, std::monostate>;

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
		RHI_API void Replay();

	private:
		friend class FTracker;
		friend class FQueueReplay;
		// Independent recordings use one queue. Serial recording may switch.
		TInlineArray<FOpQueueState, 1> Segments;
	};

	class FQueueReplay
	{
	public:
		RHI_API void Submit(FOperationList List);
		RHI_API void Drain(bool bIdle);
		RHI_API void Abandon();
		RHI_API uint64 MaxAwaited(FRHIQueueId Destination, FRHIQueueId Source) const;

	private:
		struct FReplayQueue : FOpQueueState
		{
			uint64 Sequence = 0;
			std::unordered_map<uint32, uint64> Awaited;
		};
		bool Replay(FReplayQueue& State, const FOperation& Op);
		void Advance();
		std::vector<FReplayQueue> Queues;
		std::unordered_set<std::shared_ptr<FTransitionFence>> Outstanding;
		std::unordered_map<const FRHIGPUSyncPoint*, FRHIGPUSyncPointRef> Observed;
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
