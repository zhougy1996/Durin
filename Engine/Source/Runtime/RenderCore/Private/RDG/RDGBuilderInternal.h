#pragma once

#include "CoreMinimal.h"

#include "RDGInternal.h"

// The builder owns declarations, execution state, immutable compiled records, and lazy diagnostics.
namespace Durin
{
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

		FExecutionState Execution;
		std::string NameScope;
		auto Qualify(std::string_view Name) const -> std::string
		{
			return Name.empty() || NameScope.empty() ? std::string(Name) : std::format("{}/{}", NameScope, Name);
		}
		bool bAsyncComputeEnabled = false;
		bool bTransientAliasingEnabled = false;
		uint64 CompileMicroseconds = 0;
		FRDGPhaseTimings Phases;
		uint64 Owner = 0;
		std::vector<RDGPrivate::FGraphResource> Resources;
		std::vector<FRDGTextureParameter> TextureViews;
		std::unordered_map<const void*, uint32> ExternalResources;
		std::vector<RDGPrivate::FGraphPass> Passes;

		auto AddResource(RDGPrivate::FGraphResource Resource) -> void
		{
			checkf(!Resource.Name.empty(), "resource name empty");
			requiref(!Resource.bExternal || Resource.Texture || Resource.Buffer, "physical resource missing: {}", Resource.Name);
			requiref(!Resource.bExternal || Resource.FinalAccess != ERHIAccess::None, "external final access missing: {}", Resource.Name);
			requiref(!EnumHasAnyFlags(Resource.FinalAccess, ERHIAccess::Discard | ERHIAccess::Tracked),
				"final access invalid: {}", Resource.Name);
			Resources.push_back(std::move(Resource));
		}

		auto AddPass(RDGPrivate::FGraphPass Pass) -> void
		{
			checkf(!Pass.Name.empty(), "pass name empty");
			Passes.push_back(std::move(Pass));
		}

		bool bEnableCulling = false;
		FRDGBudget Budget;
		ERDGBuilderState Lifecycle = ERDGBuilderState::Building;
		bool bCompiled = false;
		uint32 PendingConstructions = 0;
		RDGPrivate::FGraphParameterStorage ParameterStorage;
		RDGPrivate::FGraphParameterStorage ValueStorage;
	};

	struct FRDGBuilder::FPassParameterDeclarations final
	{
		std::vector<RDGPrivate::FGraphUse> Uses;
		RDGPrivate::FOptionalAliasTable OptionalAliases;
	};

	struct FRDGBuilder::FDiagnostics final
	{
		std::vector<FRDGResourceCapture> Resources;
		std::vector<FRDGParameterCapture> Parameters;
		std::vector<FRDGUseCapture> Uses;
		std::vector<FRDGTransitionCapture> Transitions;
		std::vector<FRDGCullingDecision> CullingDecisions;
	};

	struct FRDGBuilder::FCompiledState
	{
		struct FRasterAttachment final
		{
			uint32 ResourceIndex;
			uint32 ColorSlot;
			FRHITextureSubresourceRange Range;
			ERHIAccess Access;
			ERHIRenderTargetLoadAction LoadAction;
			ERHIRenderTargetStoreAction StoreAction;
		};

		// Frozen callback and resource access information for one scheduled pass.
		struct FCompiledPassRuntime final
		{
			const FRDGParameterizedPassExecute* ParameterizedExecute = nullptr;
			const FRDGRecordingPassExecute* RecordingExecute = nullptr;
			// Exclusive end on the first pass of a parallel recording group, zero elsewhere.
			uint32 ParallelRecordingEnd = 0;
			const FRDGParameterLayout* ParameterLayout = nullptr;
			const void* Parameters = nullptr;
			// Borrows immutable declaration storage for the builder execution lifetime.
			std::span<const RDGPrivate::FOptionalAlias> OptionalAliases;
			std::vector<uint32> ResourceIndices;
			// Populated only on the first pass of a native raster group.
			std::vector<FRasterAttachment> RasterAttachments;
			// Aliasing barriers follow logical first use even when physical acquisition moves earlier.
			std::vector<uint32> AliasBarrierResources;
#if DO_CHECK
			std::vector<std::pair<uint32, ERDGUse>> ValueUses;
#endif
		};

		uint64 Owner = 0;
		// Borrows declarations owned by this single-use builder.
		std::span<const RDGPrivate::FGraphResource> Resources;
		std::vector<FRDGCompiledPass> Passes;
		std::vector<FCompiledPassRuntime> RuntimePasses;
		std::vector<FRDGDependency> Dependencies;
		std::vector<FRDGResourceLifetime> ResourceLifetimes;
		std::vector<std::optional<ERDGQueueAssignment>> ScheduledQueues;
		RDGPrivate::FGraphPass ExportPass;
		FRDGBarrierBatch FinalBarriers;
		FRDGExecutionPlan ExecutionPlan;
		std::vector<FRDGAllocationRequest> AllocationRequests;
		std::vector<uint32> AllocationRequestIndices;
		auto BuildResourceSchedule() -> void;
		FRDGBudget Budget;
	};

}
