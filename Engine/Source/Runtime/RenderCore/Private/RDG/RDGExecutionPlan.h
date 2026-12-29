#pragma once

#include "CoreMinimal.h"
#include "RDG/RDGDefinitions.h"
#include "RHIDefinitions.h"

namespace Durin
{
	// Logical scheduling role, independent of physical backend topology.
	enum class ERDGQueueAssignment : uint8 { Graphics, AsyncCompute };

	constexpr auto RDGLogicalPipeline(ERDGQueueAssignment Queue) -> ERHIPipeline
	{
		return Queue == ERDGQueueAssignment::AsyncCompute ? ERHIPipeline::AsyncCompute : ERHIPipeline::Graphics;
	}

	// Graph-local submission identity, independent of native queues and GPU values.
	struct FRDGSubmissionId final
	{
		uint32 Index = 0;
		auto operator<=>(const FRDGSubmissionId&) const = default;
	};

	enum class ERDGSubmissionBatchType : uint8
	{
		Ordinary,
		Upload,
		Epilogue
	};

	// Indexed by logical queue. A present UINT32_MAX denotes the graphics preamble.
	struct FRDGTransitionEndpoints final
	{
		std::array<std::optional<FRDGSubmissionId>, 2> Locations{};
		auto Pipelines() const -> ERHIPipeline
		{
			if (Locations[0]) return Locations[1] ? ERHIPipeline::All : ERHIPipeline::Graphics;
			return Locations[1] ? ERHIPipeline::AsyncCompute : ERHIPipeline::None;
		}
		auto operator<=>(const FRDGTransitionEndpoints&) const = default;
	};

	struct FRDGResourceTransitionBatch final
	{
		FRDGTransitionEndpoints Begins;
		FRDGTransitionEndpoints Ends;
		std::vector<uint32> HandoffIndices;
		// A single prior owner can still split when both queues map to graphics.
		bool bAllowLocalSplit = false;
		auto operator==(const FRDGResourceTransitionBatch&) const -> bool = default;
	};

	struct FRDGTransitionSchedule final
	{
		std::vector<uint32> PrologueEnds;
		std::vector<uint32> EpilogueBegins;
		std::vector<uint32> EpilogueEnds;
		auto operator==(const FRDGTransitionSchedule&) const -> bool = default;
	};

	// Pairwise ordering only. A resource signal/wait can also satisfy this edge.
	struct FRDGExecutionEdge final
	{
		struct FFenceCoverage
		{
			FRDGSubmissionId Producer;
			FRDGSubmissionId Consumer;
			auto operator==(const FFenceCoverage&) const -> bool = default;
		};
		FRDGSubmissionId Consumer;
		bool bResourceSignal = false;
		// A retained cross-queue edge, valid only on independent queues.
		std::optional<FFenceCoverage> CoveredBy;
		auto operator==(const FRDGExecutionEdge&) const -> bool = default;
	};

	// Contiguous scheduled pass interval, or a graph epilogue with no pass callback.
	struct FRDGSubmissionBatch final
	{
		FRDGSubmissionId Id;
		ERDGQueueAssignment Queue = ERDGQueueAssignment::Graphics;
		uint32 FirstPass = 0;
		uint32 NumPasses = 0;
		ERDGSubmissionBatchType Type = ERDGSubmissionBatchType::Ordinary;
		// Predecessors remain the reachability proof for allocation and aliasing.
		std::vector<FRDGSubmissionId> Predecessors;
		std::vector<FRDGExecutionEdge> Transitions;
		FRDGTransitionSchedule Schedule;
		auto operator==(const FRDGSubmissionBatch&) const -> bool = default;
	};

	enum class ERDGSubmissionDependencyCause : uint8
	{
		CrossPipeline,
		QueueOrder,
		QueueJoin,
		ResourceHandoff
	};

	// Dependency causes survive batching; queue order is an explicit execution edge.
	struct FRDGSubmissionDependency final
	{
		FRDGSubmissionId Before;
		FRDGSubmissionId After;
		ERDGSubmissionDependencyCause Cause;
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
		// A local prologue without a split has no batch.
		std::optional<uint32> BatchIndex;
		// Compiled pass owning TransitionIndex, or the pass count for the epilogue.
		uint32 ConsumerPass = UINT32_MAX;
		auto operator==(const FRDGResourceHandoff&) const -> bool = default;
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
		std::vector<FRDGResourceTransitionBatch> ResourceTransitions;
		FRDGTransitionSchedule Preamble;
		std::vector<FRDGPassResourceEvents> PassResourceEvents;
		std::vector<uint32> EpilogueReleases;
		auto operator==(const FRDGExecutionPlan&) const -> bool = default;
	};

	// A graph-local buffer handoff; physical backing is resolved only for recording.
	struct FRDGBufferTransition final
	{
		uint32 ResourceId = std::numeric_limits<uint32>::max();
		ERHIAccess ExpectedBefore = ERHIAccess::None;
		ERHIAccess RequiredAfter = ERHIAccess::None;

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
		auto GetBufferTransitions() const -> const std::vector<FRDGBufferTransition>&
		{ return BufferTransitions; }
		auto GetTextureTransitions() const -> const std::vector<FRDGTextureTransition>&
		{ return TextureTransitions; }

	private:
		std::vector<FRDGBufferTransition> BufferTransitions;
		std::vector<FRDGTextureTransition> TextureTransitions;
	};

	// Owns the compiled pass order and transition batches for one graph.
	struct FRDGCompiledPass final
	{
		std::string_view Name; // Borrows the declaration name for the builder lifetime.
		ERDGPassType Type = ERDGPassType::Graphics;
		uint32 DeclarationIndex = 0;
		FRDGBarrierBatch Barriers;
		bool bRaster = false;
		bool bRasterBegin = false;
		bool bRasterEnd = false;
	};
} // namespace Durin
