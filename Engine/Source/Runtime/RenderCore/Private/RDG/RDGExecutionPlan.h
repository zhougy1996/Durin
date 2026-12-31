#pragma once

#include "CoreMinimal.h"
#include "RDG/RDGDefinitions.h"
#include "RHIDefinitions.h"

namespace Durin
{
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

	// A barrier belongs to one pass, the graph epilogue or a split transition.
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

		auto IsEmpty() const -> bool { return BufferTransitions.empty() && TextureTransitions.empty(); }
		auto Num() const -> size_t { return BufferTransitions.size() + TextureTransitions.size(); }
		void ForEach(auto&& Visit) const
		{
			for (const auto& Buffer : BufferTransitions) Visit(Buffer);
			for (const auto& Texture : TextureTransitions) Visit(Texture);
		}

	private:
		std::vector<FRDGBufferTransition> BufferTransitions;
		std::vector<FRDGTextureTransition> TextureTransitions;
	};

	// Empty batches order a fork or join without changing any resource state.
	struct FRDGTransitionBatch final
	{
		FRDGSubmissionId Begin; // UINT32_MAX denotes the graphics preamble.
		FRDGSubmissionId End;
		FRDGBarrierBatch Barriers;
	};

	struct FRDGTransitionSchedule final
	{
		std::vector<uint32> PrologueEnds;
		std::vector<uint32> EpilogueBegins;
		auto operator==(const FRDGTransitionSchedule&) const -> bool = default;
	};

	// Contiguous scheduled pass interval, or a graph epilogue with no pass callback.
	struct FRDGSubmissionBatch final
	{
		FRDGSubmissionId Id;
		ERDGQueueAssignment Queue = ERDGQueueAssignment::Graphics;
		uint32 FirstPass = 0;
		uint32 NumPasses = 0;
		ERDGSubmissionBatchType Type = ERDGSubmissionBatchType::Ordinary;
		FRDGTransitionSchedule Schedule;
		auto operator==(const FRDGSubmissionBatch&) const -> bool = default;
	};

	// Immutable logical execution data, prepared and replayed through separate state.
	struct FRDGExecutionPlan final
	{
		std::vector<FRDGSubmissionBatch> Batches;
		std::vector<FRDGTransitionBatch> Transitions;
		FRDGTransitionSchedule Preamble;

		auto QueueOf(FRDGSubmissionId Id) const -> ERDGQueueAssignment
		{
			return Id.Index == UINT32_MAX ? ERDGQueueAssignment::Graphics : Batches[Id.Index].Queue;
		}
	};

	// Owns the compiled pass order and transition batches for one graph.
	struct FRDGCompiledPass final
	{
		std::string_view Name; // Borrows the declaration name for the builder lifetime.
		uint32 DeclarationIndex = 0;
		FRDGBarrierBatch Barriers;
		bool bRaster = false;
		bool bRasterBegin = false;
		bool bRasterEnd = false;
	};
} // namespace Durin
