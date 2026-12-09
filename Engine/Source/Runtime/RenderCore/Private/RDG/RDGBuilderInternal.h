#pragma once

#include "RDGRecordingScope.h"

#include "CoreMinimal.h"

#include "RDGInternal.h"

// The builder owns declarations, execution state, immutable compiled records, and opt-in diagnostics.
namespace Durin
{
	struct FGraphUniformBuffer final
	{
		const std::byte* Parameters;
		const FRDGParametersMetadata& Type;
		TRefCountPtr<FRHIUniformBuffer> Native;
		auto CreateRHI(FRHICommandListBase& Commands, const FRDGPassResources& Resources) -> void;
	};

	struct FRDGBuilder::FState
	{
		struct FExecutionState final
		{
			std::vector<FRDGResourceBacking> Backings;
			FRDGAllocationStatistics AllocationStatistics;
			std::optional<FRHIQueueId> GraphicsQueue;
			std::optional<FRHIQueueId> IndependentComputeQueue;
			std::vector<uint64> PassDrawCounts;
			std::vector<FRHIGPUSyncPointRef> SubmissionSyncPoints;
			uint64 Microseconds = 0;
		};

		// Declared before all borrowers so their destructors run before arena release.
		RDGPrivate::FRDGAllocator Root;
		uint32 PassStorageAllocations = 0;
		FExecutionState Execution;
		std::unordered_map<const void*, FGraphUniformBuffer> UniformBuffers;
		std::string NameScope;
		auto Qualify(std::string_view Name) const -> std::string
		{
			return Name.empty() || NameScope.empty() ? std::string(Name) : std::format("{}/{}", NameScope, Name);
		}
		FRDGBuilderOptions Options;
		uint64 CompileMicroseconds = 0;
		FRDGPhaseTimings Phases;
		uint64 Owner = 0;
		std::vector<RDGPrivate::FGraphResource> Resources;
		std::vector<std::unique_ptr<FRDGBufferSRV>> BufferSRVs;
		std::vector<std::unique_ptr<FRDGBufferUAV>> BufferUAVs;
		std::vector<std::unique_ptr<FRDGTextureSRV>> TextureSRVs;
		std::vector<std::unique_ptr<FRDGTextureUAV>> TextureUAVs;
		std::unordered_map<const void*, uint32> ExternalResources;
		RDGPrivate::FGraphParameterStorage ParameterStorage{Root};
		RDGPrivate::TRDGArray<RDGPrivate::FPassPtr> Passes{Root.GetArrayAllocator()};

		auto SetupPassResources(uint32 PassIndex, FRDGPass& Pass) -> void;
		auto RegisterExternalResource(RDGPrivate::FGraphResource Resource, const void* Identity) -> uint32;

		auto AddResource(RDGPrivate::FGraphResource Resource) -> void
		{
			checkf(!Resource.Name.empty(), "resource name empty");
			requiref(!Resource.bExternal || Resource.Texture || Resource.Buffer, "physical resource missing: {}", Resource.Name);
			requiref(!Resource.bExternal || Resource.DeclaredFinalAccess != ERHIAccess::None, "external final access missing: {}", Resource.Name);
			requiref(!EnumHasAnyFlags(Resource.DeclaredFinalAccess, ERHIAccess::Discard | ERHIAccess::Tracked),
				"final access invalid: {}", Resource.Name);
			Resources.push_back(std::move(Resource));
		}

		ERDGBuilderState Lifecycle = ERDGBuilderState::Building;
		bool bCompiled = false;
		uint32 PendingConstructions = 0;
	};

	struct FRDGBuilder::FDiagnostics final
	{
		FRDGBarrierCounts BeforeAccessMerge;
		FRDGBarrierCounts AfterAccessMerge;
		std::vector<FRDGResourceCapture> Resources;
		std::vector<FRDGParameterCapture> Parameters;
		std::vector<FRDGUseCapture> Uses;
		std::vector<FRDGTransitionCapture> Transitions;
		std::vector<FRDGCullingDecision> CullingDecisions;
	};

	struct FRDGBuilder::FCompiledState
	{
		static constexpr uint32 MaxParallelRecordingPasses = std::numeric_limits<uint8>::digits;

		// Frozen callback and resource access information for one scheduled pass.
		struct FCompiledPassRuntime final
		{
			// The builder and compiled export outlive recording. Both are frozen before scheduling.
			const FRDGPass& Declaration;
			// Exclusive end on the first pass of a parallel recording group, zero elsewhere.
			uint32 ParallelRecordingEnd = 0;
			// Bit N refers to the recording task N+1 scheduled passes earlier.
			uint8 RecordingPrerequisiteMask = 0;
			// Aliasing barriers follow logical first use even when physical acquisition moves earlier.
			std::vector<uint32> AliasBarrierResources;
		};

		uint64 Owner = 0;
		// Borrows declarations owned by this single-use builder.
		std::span<const RDGPrivate::FGraphResource> Resources;
		std::vector<FRDGCompiledPass> Passes;
		std::vector<FCompiledPassRuntime> RuntimePasses;
		std::vector<RDGPrivate::FRasterPassInterval> RasterIntervals;
		std::vector<FRDGDependency> Dependencies;
		std::vector<FRDGResourceLifetime> ResourceLifetimes;
		std::vector<std::optional<ERDGQueueAssignment>> ScheduledQueues;
		RDGPrivate::FRDGSentinelPass ExportPass;
		FRDGBarrierBatch FinalBarriers;
		FRDGExecutionPlan ExecutionPlan;
		std::vector<FRDGAllocationRequest> AllocationRequests;
		std::vector<uint32> AllocationRequestIndices;
		auto PrepareBarriers(RDGPrivate::FGraphPassView Declarations, const RDGPrivate::FTrackingLayout& Cells,
			std::span<const uint32> DeclarationToPass,
			const FRDGBuilderOptions& Options, FDiagnostics* Diagnostics) -> std::expected<std::vector<FRDGSubmissionId>, std::string>;
		auto PrepareResourceSchedule(std::span<const FRDGSubmissionId> PassToSubmission, bool bEnableTransientAliasing) -> void;
		auto PrepareRecording(std::span<const uint32> DeclarationToPass) -> void;
	};

}
