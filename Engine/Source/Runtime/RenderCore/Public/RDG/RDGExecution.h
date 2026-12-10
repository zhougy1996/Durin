#pragma once

#include "CoreMinimal.h"

#include "RDG/RDGResourceAllocator.h"
#include "RDG/RDGParameters.h"
#include "RHICompletion.h"

namespace Durin
{

	// Records one exact pointer-free transition at a pass or graph boundary.
	struct FRDGTransition final
	{
		uint32 ResourceId = 0;
		uint32 PassIndex = std::numeric_limits<uint32>::max();
		ERHIAccess Before = ERHIAccess::None;
		ERHIAccess After = ERHIAccess::None;
		FRHITextureSubresourceRange TextureRange{};
		uint64 BufferOffset = 0;
		uint64 BufferSize = 0;
		bool bFinal = false;
		bool bDiscardContents = false;
		ERDGQueueAssignment SourceQueue = ERDGQueueAssignment::Graphics;
		ERDGQueueAssignment DestinationQueue = ERDGQueueAssignment::Graphics;
	};

	struct FRDGPassQueueInfo final
	{
		ERDGQueueAssignment Scheduled;
		bool bUsesIndependentCompute;
		// Implicit graphics submissions do not expose a physical queue ID.
		std::optional<FRHIQueueId> PhysicalQueue;
	};

	// Records one immutable dependency edge in compiler diagnostics.
	struct FRDGDependency final
	{
		uint32 BeforePass = 0;
		uint32 AfterPass = 0;
		std::string Cause;
		ERDGDependencyKind Kind = ERDGDependencyKind::Execution;

		auto operator==(const FRDGDependency&) const -> bool = default;
	};

	// Separates catastrophic graph-shape safety limits from observational budgets.
	struct FRDGBudget final
	{
		uint32 MaxPasses = std::numeric_limits<uint32>::max();
		// Counts unique declared edges before culling; regression budgets count retained edges.
		uint32 MaxDependencies = std::numeric_limits<uint32>::max();
		uint32 MaxBufferTransitions = std::numeric_limits<uint32>::max();
		// Bounds generated texture transitions after per-use coalescing.
		uint32 MaxTextureTransitions = std::numeric_limits<uint32>::max();
		uint32 RegressionMaxPasses = std::numeric_limits<uint32>::max();
		uint32 RegressionMaxDependencies = std::numeric_limits<uint32>::max();
		uint32 RegressionMaxBufferTransitions =
			std::numeric_limits<uint32>::max();
		uint32 RegressionMaxTextureTransitions =
			std::numeric_limits<uint32>::max();
		// Bound scratch allocation before culling, including exports.
		uint32 MaxResources = 65'536;
		uint32 MaxUses = 1'048'576;
		// One tracked state per texture subresource, including unused subresources of
		// a referenced texture.
		uint32 MaxSubresources = 262'144;
		uint64 MaxCompileMicroseconds = std::numeric_limits<uint64>::max();
		uint64 MaxExecuteMicroseconds = std::numeric_limits<uint64>::max();
	};

	// Graph-local submission identity, independent of native queues and GPU values.
	struct FRDGSubmissionId final
	{
		uint32 Index = 0;
		auto operator==(const FRDGSubmissionId&) const -> bool = default;
	};

	enum class ERDGSubmissionBatchType : uint8
	{
		Ordinary,
		Upload,
		Epilogue
	};

	// Contiguous scheduled pass interval, or a graph epilogue with no pass callback.
	struct FRDGSubmissionBatch final
	{
		FRDGSubmissionId Id;
		ERDGQueueAssignment Queue = ERDGQueueAssignment::Graphics;
		uint32 FirstPass = 0;
		uint32 NumPasses = 0;
		ERDGSubmissionBatchType Type = ERDGSubmissionBatchType::Ordinary;
		bool bDispatchAfter = false;
		bool bWaitForInitialTransfer = false;
		std::vector<FRDGSubmissionId> Predecessors;
		// Logical candidates indexed into the plan's Handoffs and SplitBarriers.
		std::vector<uint32> TransferHandoffIndices;
		std::vector<uint32> SplitBarrierIndices;
		auto operator==(const FRDGSubmissionBatch&) const -> bool = default;
	};

	// Dependency causes survive batching; queue order is an explicit execution edge.
	struct FRDGSubmissionDependency final
	{
		FRDGSubmissionId Before;
		FRDGSubmissionId After;
		ERDGDependencyKind Kind = ERDGDependencyKind::Execution;
		std::string Cause;
		auto operator==(const FRDGSubmissionDependency&) const -> bool = default;
	};

	// Locates an exact logical transition in its consumer's prologue or epilogue.
	// Dependencies own execution ordering; this record owns no physical backing.
	struct FRDGResourceHandoff final
	{
		uint32 ResourceId = 0;
		FRDGSubmissionId Consumer;
		uint32 TransitionIndex = 0;
		bool bTexture = false;
		// Latest prior use per logical queue for this exact tracked range.
		std::array<FRDGSubmissionId, 2> ProducerStorage{};
		uint32 ProducerCount = 0;
		auto GetProducers() const -> std::span<const FRDGSubmissionId>
		{ return std::span(ProducerStorage).first(ProducerCount); }
		ERDGQueueAssignment SourceQueue = ERDGQueueAssignment::Graphics;
		// Compiled pass whose barrier owns TransitionIndex; unused for the epilogue.
		uint32 ConsumerPass = UINT32_MAX;
		auto operator==(const FRDGResourceHandoff&) const -> bool = default;
	};

	// Candidate same-physical-queue split. Runtime capabilities decide whether
	// this relationship lowers to begin/end or remains a full consumer barrier.
	struct FRDGSplitBarrierBatch final
	{
		FRDGSubmissionId Producer;
		FRDGSubmissionId Consumer;
		std::vector<uint32> HandoffIndices;
		auto operator==(const FRDGSplitBarrierBatch&) const -> bool = default;
	};

	struct FRDGAliasingHandoff final
	{
		uint32 BeforeResource = 0;
		uint32 AfterResource = 0;
		uint32 ConsumerPass = 0;
		auto operator==(const FRDGAliasingHandoff&) const -> bool = default;
	};

	// Graph-local resource IDs acquired for a pass and returned after recording it.
	struct FRDGPassResourceEvents final
	{
		std::vector<uint32> Acquire;
		std::vector<uint32> Release;
		auto operator==(const FRDGPassResourceEvents&) const -> bool = default;
	};

	// Immutable logical execution data, prepared and replayed through separate state.
	struct FRDGExecutionPlan final
	{
		std::vector<FRDGSubmissionBatch> Batches;
		std::vector<FRDGSubmissionDependency> Dependencies;
		std::vector<FRDGResourceHandoff> Handoffs;
		std::vector<uint32> InitialTransferHandoffIndices;
		std::vector<FRDGSplitBarrierBatch> SplitBarriers;
		std::vector<FRDGAliasingHandoff> AliasingHandoffs;
		std::vector<FRDGPassResourceEvents> PassResourceEvents;
		std::vector<uint32> EpilogueReleases;
		auto operator==(const FRDGExecutionPlan&) const -> bool = default;
	};

	// Thread-confined, single-use graph lifecycle.
	enum class ERDGBuilderState : uint8
	{
		Building, Compiling, Preparing, Recording, Recorded
	};

	// A graph-local buffer handoff; physical backing is resolved only for recording.
	struct FRDGBufferTransition final
	{
		uint32 ResourceId = std::numeric_limits<uint32>::max();
		uint64 Offset = 0;
		uint64 Size = 0;
		ERHIAccess ExpectedBefore = ERHIAccess::None;
		ERHIAccess RequiredAfter = ERHIAccess::None;
		bool bDiscardContents = false;

		auto operator==(const FRDGBufferTransition&) const -> bool = default;
	};

	// A graph-local texture handoff retaining its exact subresource range.
	struct FRDGTextureTransition final
	{
		uint32 ResourceId = std::numeric_limits<uint32>::max();
		FRHITextureSubresourceRange Range{};
		ERHIAccess ExpectedBefore = ERHIAccess::None;
		ERHIAccess RequiredAfter = ERHIAccess::None;
		bool bDiscardContents = false;

		auto operator==(const FRDGTextureTransition&) const -> bool = default;
	};

	// Owns logical barriers for a pass or the graph epilogue. Each record carries
	// its resource identity; compiled batches are observed without physical pointers.
	class FRDGBarrierBatch final
	{
	public:
		auto Reserve(size_t BufferCount, size_t TextureCount) -> void
		{
			BufferTransitions.reserve(BufferCount);
			TextureTransitions.reserve(TextureCount);
		}
		auto AddTransition(FRDGBufferTransition Transition) -> void
		{ BufferTransitions.push_back(Transition); }
		auto AddTransition(FRDGTextureTransition Transition) -> void
		{ TextureTransitions.push_back(Transition); }
		auto GetBufferTransitions() const -> std::span<const FRDGBufferTransition>
		{ return BufferTransitions; }
		auto GetTextureTransitions() const -> std::span<const FRDGTextureTransition>
		{ return TextureTransitions; }

	private:
		std::vector<FRDGBufferTransition> BufferTransitions;
		std::vector<FRDGTextureTransition> TextureTransitions;
	};

	// Owns the compiled pass order and transition batches for one graph.
	struct FRDGCompiledPass final
	{
		std::string Name;
		ERDGPassType Type = ERDGPassType::Graphics;
		uint32 DeclarationIndex = 0;
		std::string ParameterStructName;
		FRDGBarrierBatch Barriers;
		bool bRaster = false;
		bool bRasterBegin = false;
		bool bRasterEnd = false;
	};
} // namespace Durin
