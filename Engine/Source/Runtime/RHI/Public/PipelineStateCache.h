#pragma once

#include "CoreMinimal.h"

#include "RHIPipelineCreation.h"

namespace Durin
{
	class FRHICommandListBase;
	class FRHIComputeCommandList;
	class FRHICommandList;
	class FRHIPipelineStateCache;
	class FPipelineCompilation;
	struct FVertexDeclarationElementListHasher
	{
		RHI_API auto operator()(const FVertexDeclarationElementList& Elements) const -> size_t;
	};
	namespace PipelineStateCache
	{
		RHI_API auto GetOrCreateVertexDeclaration(const FVertexDeclarationElementList& Elements) -> FVertexDeclarationRHIRef;
	}

	// Cache identity may exist before its complete native PSO. Drawing retains
	// shared compilation without owning cancellation authority.
	class RHI_API FPipelineState
	{
	public:
		virtual ~FPipelineState();
		FPipelineState(const FPipelineState&) = delete;
		auto operator=(const FPipelineState&) -> FPipelineState& = delete;
		auto GetState() const -> ERHIPipelineState;
		auto GetStateObservation() const -> FRHIPipelineStateObservation;
		auto GetPipelineLayout() const -> std::shared_ptr<const FPipelineLayoutDesc>;
		auto Wait() const -> ERHIPipelineState;
		auto BoostPriority(EPSOPrecachePriority Priority) const -> void;
		auto GetPriority() const -> EPSOPrecachePriority;
	protected:
		explicit FPipelineState(FPipelineCompilation&& InCompilation, std::shared_ptr<void> InMetadata);
	private:
		std::unique_ptr<FPipelineCompilation> Compilation;
		std::shared_ptr<void> Metadata;
		friend class FRHICommandListBase;
		friend class FRHIComputeCommandList;
		friend class FRHICommandList;
		friend class FRHIPipelineStateCacheBackend;
	};

	class RHI_API FGraphicsPipelineState final : public FPipelineState
	{
	public:
		auto GetRHIPipeline() const -> FGraphicsPipelineStateRHIRef;
		auto GetShaders() const -> const auto& { return Shaders; }
	private:
		using FPipelineState::FPipelineState;
		std::array<FShaderRHIRef, 2> Shaders;
		friend class FRHIPipelineStateCache;
	};
	class RHI_API FComputePipelineState final : public FPipelineState
	{
	public:
		auto GetRHIPipeline() const -> FComputePipelineStateRHIRef;
	private:
		using FPipelineState::FPipelineState;
		friend class FRHIPipelineStateCache;
	};
	using FGraphicsPipelineStateRef = std::shared_ptr<FGraphicsPipelineState>;
	using FComputePipelineStateRef = std::shared_ptr<FComputePipelineState>;

	// One device-owned weak cache. The backend owns ready native reuse.
	// Ordinary tasks admit cold requests directly; native creation runs on the
	// device-owned Worker drain.
	class RHI_API FRHIPipelineStateCache
	{
	public:
		FRHIPipelineStateCache(const FRHICapabilities& Capabilities, FRHIPipelineCompileBackend Backend);
		~FRHIPipelineStateCache();
		auto GetGraphics(const FGraphicsPipelineStateInitializer& Initializer, std::string_view Name, EPSOPrecachePriority Priority = EPSOPrecachePriority::Medium)
			-> FGraphicsPipelineStateRef;
		auto GetCompute(const FComputePipelineStateInitializer& Initializer, std::string_view Name, EPSOPrecachePriority Priority = EPSOPrecachePriority::Medium)
			-> FComputePipelineStateRef;
		// Close admission and join compilation. Owners release native PSO references before device teardown.
		auto Shutdown() -> void;
		auto GetStatistics() const -> FRHIPipelineCreationStatistics;
	private:
		friend auto PipelineStateCache::GetOrCreateVertexDeclaration(const FVertexDeclarationElementList&) -> FVertexDeclarationRHIRef;
		struct FState;
		std::unique_ptr<FState> State;
	};

	RHI_API auto SetGraphicsPipelineState(FRHICommandList& CommandList, const FGraphicsPipelineStateInitializer& Initializer, FName Name = {}) -> void;
	RHI_API auto SetComputePipelineState(FRHIComputeCommandList& CommandList, const FComputePipelineStateInitializer& Initializer, FName Name = {}) -> void;

	namespace PipelineStateCache
	{
		RHI_API auto GetAndOrCreateGraphicsPipelineState(FRHICommandList& CommandList, const FGraphicsPipelineStateInitializer& Initializer,
			FName Name = {}) -> FGraphicsPipelineStateRef;
		RHI_API auto GetAndOrCreateComputePipelineState(FRHIComputeCommandList& CommandList, const FComputePipelineStateInitializer& Initializer,
			FName Name = {}) -> FComputePipelineStateRef;
		// Draw acquisition must succeed; replay joins pending compilation at the acquisition command.
		// Precache may return empty and its shared compilation may fail.
		// Precache and draw use the same identity. Dropping a precache reference
		// does not cancel creation retained by another owner or recorded command.
		RHI_API auto PrecacheGraphicsPipelineState(const FGraphicsPipelineStateInitializer& Initializer,
			FName Name = {}, EPSOPrecachePriority Priority = EPSOPrecachePriority::Medium) -> FGraphicsPipelineStateRef;
		RHI_API auto PrecacheComputePipelineState(const FComputePipelineStateInitializer& Initializer,
			FName Name = {}, EPSOPrecachePriority Priority = EPSOPrecachePriority::Medium) -> FComputePipelineStateRef;
	}

}
