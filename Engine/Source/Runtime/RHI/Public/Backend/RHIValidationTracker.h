#pragma once

#include "CoreMinimal.h"
#include "Containers/InlineAllocator.h"
#include "RHIResources.h"
#include "RHICompletion.h"
#include "RHITransition.h"

#if ENABLE_RHI_VALIDATION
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

	// Logical ordering only. Native GPU completion is independent.
	struct FSignal { FRHIGPUSyncPointRef Point; };
	struct FWait { FRHIGPUSyncPointRef Point; };

	// Both halves share the exact backing/ranges resolved at release.
	struct FHandoff
	{
		FRHIQueueId Source, Destination;
		FRHIGPUSyncPointRef Producer;
		FTransition Transition;
	};
	struct FTransfer { std::shared_ptr<FHandoff> Handoff; bool bAcquire; };

	using FOperation = std::variant<FAssert, FTransition, FSetTrackedAccess, FAliasingOverlap,
		FSignal, FWait, FTransfer, std::monostate>;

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

	private:
		bool Replay(FRHIQueueId Queue, const FOperation& Op);
		void Advance();
		std::vector<FOpQueueState> Queues;
		std::unordered_map<const FRHIGPUSyncPoint*, FRHIGPUSyncPointRef> Observed;
		std::vector<std::shared_ptr<FHandoff>> Released;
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
