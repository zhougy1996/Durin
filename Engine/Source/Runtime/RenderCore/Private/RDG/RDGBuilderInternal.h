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
			std::vector<Tasks::FTask> DispatchTasks;
			std::vector<TMoveOnlyFunction<void()>> DispatchCompletions;
			void DrainDispatchTasks();
			FRDGAllocationStatistics AllocationStatistics;
			std::optional<FRHIQueueId> GraphicsQueue;
			std::optional<FRHIQueueId> IndependentComputeQueue;
			std::vector<FRHIGPUSyncPointRef> SubmissionSyncPoints;
			uint64 Microseconds = 0;
		};

		// Declared before all borrowers so their destructors run before arena release.
		RDGPrivate::FRDGAllocator Root;
		FExecutionState Execution;
		std::unordered_map<const void*, FGraphUniformBuffer> UniformBuffers;
		struct FTextureCapture
		{
			FRDGTextureCaptureRequest Request;
			uint32 VersionCount = 0;

			auto ShouldCapture(std::string_view Name) -> std::optional<uint32>
			{
				if (Request.Name != Name) return {};
				const uint32 Version = VersionCount++;
				if (Request.Version && *Request.Version != Version) return {};
				return Version;
			}
		};
		std::vector<FTextureCapture> TextureCaptures;
		bool bInCapturePass = false;
		std::string NameScope;
		FRHIDrawCounter* DrawCounter = nullptr;
		auto Qualify(std::string_view Name) const -> std::string
		{
			return Name.empty() || NameScope.empty() ? std::string(Name) : std::format("{}/{}", NameScope, Name);
		}
		FRDGBuilderOptions Options;
		uint64 CompileMicroseconds = 0;
		uint64 Owner = 0;
		std::vector<RDGPrivate::FGraphResource> Resources;
		uint32 CreatedViews = 0;
		std::unordered_map<const void*, uint32> ExternalResources;
		RDGPrivate::FGraphParameterStorage ParameterStorage{Root};
		RDGPrivate::TRDGArray<RDGPrivate::FPassPtr> Passes{Root.GetArrayAllocator()};

		auto SetupPassResources(uint32 PassIndex, FRDGPass& Pass) -> void;
		template<typename T, typename... Args>
		auto AllocView(Args&&... Values) -> T*
		{
			static_assert(std::is_trivially_destructible_v<T>);
			auto* View = ::new (Root.Alloc(sizeof(T), alignof(T))) T(std::forward<Args>(Values)...);
			++CreatedViews;
			return View;
		}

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
		std::vector<Tasks::FTask> CompileSetupTasks;
		std::vector<Tasks::FTask> ExecuteSetupTasks;
		bool bCompiled = false;
		uint32 PendingConstructions = 0;
	};

	struct FRDGBuilder::FDiagnostics final
	{
		std::vector<FRDGResourceCapture> Resources;
		std::vector<FRDGParameterCapture> Parameters;
		std::unordered_map<uint32, std::string> RootReasons;
	};

	struct FRDGBuilder::FCompiledState
	{
		static constexpr uint32 MaxParallelRecordingPasses = 8;

		// Frozen callback and resource access information for one scheduled pass.
		struct FCompiledPassRuntime final
		{
			// The builder and compiled export outlive recording. Both are frozen before scheduling.
			const FRDGPass& Declaration;
			// Exclusive end on the first pass of a parallel recording group, zero elsewhere.
			uint32 ParallelRecordingEnd = 0;
			// Aliasing barriers follow logical first use even when physical acquisition moves earlier.
			std::vector<uint32> AliasBarrierResources;
		};

		uint64 Owner = 0;
		// Borrows declarations owned by this single-use builder.
		std::span<RDGPrivate::FGraphResource> Resources;
		std::vector<FRDGCompiledPass> Passes;
		std::vector<FCompiledPassRuntime> RuntimePasses;
		std::vector<RDGPrivate::FRasterPassInterval> RasterIntervals;
		uint32 DependencyCount = 0;
		std::vector<FRDGResourceLifetime> ResourceLifetimes;
		std::vector<std::optional<ERDGQueueAssignment>> ScheduledQueues;
		RDGPrivate::FRDGSentinelPass ExportPass;
		FRDGBarrierBatch FinalBarriers;
		FRDGExecutionPlan ExecutionPlan;
		std::vector<FRDGAllocationRequest> AllocationRequests;
		std::vector<uint32> AllocationRequestIndices;
		auto PrepareBarriers(RDGPrivate::FGraphPassView Declarations,
			std::span<const uint32> DeclarationToPass,
			const FRDGBuilderOptions& Options) -> std::expected<std::vector<FRDGSubmissionId>, std::string>;
		auto PrepareResourceSchedule(std::span<const FRDGSubmissionId> PassToSubmission, bool bEnableTransientAliasing) -> void;
		auto PrepareRecording() -> void;
	};

}
