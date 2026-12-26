#pragma once

#include "CoreMinimal.h"

#include "RHIPipelineCreation.h"
#include "Tasks/Task.h"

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

	enum class EPSOPrecacheInMemoryMode : uint8 { Uncached, Cached };
	struct FPSOPrecacheRequestID
	{
		// Valid only in the issuing cache. Index zero is a valid request.
		size_t Index = std::numeric_limits<size_t>::max();
		enum class EType : uint8 { Graphics, Compute } Type = EType::Graphics;
		auto operator==(const FPSOPrecacheRequestID&) const -> bool = default;
	};
	struct FPSOPrecacheStatus
	{
		ERHIPipelineState State;
		size_t RetainCount;
		EPSOPrecachePriority ActivePriority;
	};
	// Copies observe one submission. Release by ID once per retained admission.
	// Copying an observation does not increment the reference count.
	struct FPSOPrecacheRequestResult
	{
		FPSOPrecacheRequestID RequestID;
		FRHIPipelineStateObservation Observation;
		// Shared with dispatch. Empty if already terminal at admission.
		Tasks::FTask AsyncCompileEvent;
		explicit operator bool() const { return bool(Observation); }
		auto RequiresRelease() const -> bool { return bRetained; }
		auto GetState() const -> ERHIPipelineState { return Observation.GetState(); }
		auto Wait() const -> ERHIPipelineState { return Observation.Wait(); }
		auto operator==(const FPSOPrecacheRequestResult& Other) const -> bool
		{
			return RequestID == Other.RequestID && Observation == Other.Observation && bRetained == Other.bRetained;
		}
	private:
		bool bRetained = false;
		friend class FRHIPipelineStateCache;
	};

	// Runtime states and precache records share only the device's pending work.
	class RHI_API FRHIPipelineStateCache
	{
	public:
		FRHIPipelineStateCache(const FRHICapabilities& Capabilities, FRHIPipelineCompileBackend Backend);
		~FRHIPipelineStateCache();
		auto GetGraphics(const FGraphicsPipelineStateInitializer& Initializer, std::string_view Name, EPSOPrecachePriority Priority = EPSOPrecachePriority::Medium)
			-> FGraphicsPipelineStateRef;
		auto GetCompute(const FComputePipelineStateInitializer& Initializer, std::string_view Name, EPSOPrecachePriority Priority = EPSOPrecachePriority::Medium)
			-> FComputePipelineStateRef;
		auto PrecacheGraphics(const FGraphicsPipelineStateInitializer& Initializer, std::string_view Name,
			EPSOPrecachePriority Priority = EPSOPrecachePriority::Medium, EPSOPrecacheInMemoryMode InMemoryMode = EPSOPrecacheInMemoryMode::Uncached) -> FPSOPrecacheRequestResult;
		auto PrecacheCompute(const FComputePipelineStateInitializer& Initializer, std::string_view Name,
			EPSOPrecachePriority Priority = EPSOPrecachePriority::Medium, EPSOPrecacheInMemoryMode InMemoryMode = EPSOPrecacheInMemoryMode::Uncached) -> FPSOPrecacheRequestResult;
		auto GetPrecacheStatus(FPSOPrecacheRequestID ID) const -> std::optional<FPSOPrecacheStatus>;
		auto BoostPrecachePriority(FPSOPrecacheRequestID ID, EPSOPrecachePriority Priority) -> bool;
		auto ReleasePrecachedPSO(FPSOPrecacheRequestID ID) -> bool;
		auto BeginFrame() -> void;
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
		// Optional rendering paths may poll runtime state before recording a bind.
		RHI_API auto TryGetOrCreateGraphicsPipelineState(const FGraphicsPipelineStateInitializer& Initializer, FName Name = {}) -> FGraphicsPipelineStateRef;
		RHI_API auto TryGetOrCreateComputePipelineState(const FComputePipelineStateInitializer& Initializer, FName Name = {}) -> FComputePipelineStateRef;
		RHI_API auto PrecacheGraphicsPipelineState(const FGraphicsPipelineStateInitializer& Initializer,
			FName Name = {}, EPSOPrecachePriority Priority = EPSOPrecachePriority::Medium,
			EPSOPrecacheInMemoryMode InMemoryMode = EPSOPrecacheInMemoryMode::Uncached) -> FPSOPrecacheRequestResult;
		RHI_API auto PrecacheComputePipelineState(const FComputePipelineStateInitializer& Initializer,
			FName Name = {}, EPSOPrecachePriority Priority = EPSOPrecachePriority::Medium,
			EPSOPrecacheInMemoryMode InMemoryMode = EPSOPrecacheInMemoryMode::Uncached) -> FPSOPrecacheRequestResult;
		RHI_API auto GetPrecacheStatus(FPSOPrecacheRequestID ID) -> std::optional<FPSOPrecacheStatus>;
		RHI_API auto BoostPrecachePriority(FPSOPrecacheRequestID ID, EPSOPrecachePriority Priority) -> bool;
		RHI_API auto ReleasePrecachedPSO(FPSOPrecacheRequestID ID) -> bool;
	}

}
