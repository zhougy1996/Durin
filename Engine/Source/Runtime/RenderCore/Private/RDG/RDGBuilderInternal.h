#pragma once

#include "RDGRecordingScope.h"

#include "CoreMinimal.h"

#include "RDGInternal.h"

// The builder transfers the entire graph state to the delete task after asynchronous recording.
namespace Durin
{
	struct FGraphUniformBuffer final
	{
		const std::byte* Parameters;
		const FRDGParametersMetadata& Type;
		TRefCountPtr<FRHIUniformBuffer> Native;
		auto CreateRHI(FRHICommandListBase& Commands, const FRDGPassResources& Resources) -> void;
	};

	// Recording completion protects graph storage. RHI consumes lists in insertion order.
	struct FRDGPassRecording
	{
		uint32 DeclarationIndex = UINT32_MAX;
		std::vector<Tasks::FTask> Readers;
		std::vector<TMoveOnlyFunction<void()>> Publications;
		FRDGPassRecording() = default;
		FRDGPassRecording(FRDGPassRecording&&) noexcept = default;
		auto operator=(FRDGPassRecording&&) noexcept -> FRDGPassRecording& = default;
		~FRDGPassRecording() { Drain(); }
		void Drain();
		void Publish();
	};

	struct FRDGBuilder::FState
	{
		auto ResolveRasterPassInfo(uint32 Index) const -> FRHIRenderPassInfo;
		auto BeginRasterPass(FRHICommandList& Commands, uint32 Index) const -> void;
		struct FExecutionState final
		{
			struct FBarrierMask
			{
				std::vector<bool> Buffers, Textures;
			};
			std::vector<FBarrierMask> Lowered;
			std::vector<FRDGResourceBacking> Backings;
			std::vector<FRDGPassRecording> Recordings;
			FRDGAllocationStatistics AllocationStatistics;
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
		std::vector<Tasks::FTask> ResourceSetupTasks;
		std::vector<Tasks::FTask> ExecuteSetupTasks;
		// Declarations precede consumers, so a single forward walk resolves all projections and checks.
		std::vector<TMoveOnlyFunction<void()>> BufferFinalizers;
		bool bCompiled = false;
		uint32 PendingConstructions = 0;
		std::unique_ptr<const FCompiledState> Compiled;
		bool bParallelExecute = false;
		Tasks::FTask AsyncExecute;
		// Destroy blackboard entries before the graph storage they may reference.
		FRDGBlackboard Blackboard;
	};

	struct FRDGBuilder::FDiagnostics final
	{
		std::vector<FRDGResourceCapture> Resources;
		std::vector<FRDGParameterCapture> Parameters;
		std::unordered_map<uint32, std::string> RootReasons;
	};

	namespace RDGPrivate
	{
		// Freeze only the values used by compilation and recording. No device or allocator borrow.
		struct FQueuePolicy
		{
			EQueueMode Mode = EQueueMode::GraphicsOnly;
			std::optional<FRHIQueueId> Graphics;
			FRHIQueueId Compute;
			bool bSplitBarriers = false;
			bool bExecutionTransitions = false;

			bool IsAsync() const { return Mode != EQueueMode::GraphicsOnly; }
			auto QueueInfo(ERDGQueueAssignment Queue) const -> FRDGPassQueueInfo
			{
				const bool Independent = IsAsync() && Queue == ERDGQueueAssignment::AsyncCompute;
				return {Queue, Independent, Independent ? std::optional{Compute} : Graphics};
			}
			auto Pipeline(ERDGQueueAssignment Queue) const -> ERHIPipeline;
			bool UsesResourceBatch(const FRDGResourceTransitionBatch& Batch) const;
		};
	}

	struct FRDGBuilder::FCompiledState
	{
		// Frozen callback and resource access information for one scheduled pass.
		struct FCompiledPassRuntime final
		{
			// Graph declarations and the compiled export stay frozen until the last reader finishes.
			const FRDGPass& Declaration;
			// Exclusive end on the first pass of each independent command list.
			uint32 ParallelPassSetEnd = 0;
			// Keep native alias barriers outside independently recorded pass sets.
			bool bBeginsAliasLifetime = false;
			bool bBeginsOrderedReuse = false;
		};

		uint64 Owner = 0;
		// Borrows declarations from the enclosing graph state.
		std::span<RDGPrivate::FGraphResource> Resources;
		std::vector<FRDGCompiledPass> Passes;
		std::vector<FCompiledPassRuntime> RuntimePasses;
		std::vector<RDGPrivate::FRasterPassInterval> RasterIntervals;
		uint32 DependencyCount = 0;
		std::vector<FRDGResourceLifetime> ResourceLifetimes;
		std::vector<std::optional<ERDGQueueAssignment>> ScheduledQueues;
		RDGPrivate::FRDGSentinelPass ExportPass;
		FRDGBarrierBatch FinalBarriers;
		RDGPrivate::FQueuePolicy Queues;
		FRDGExecutionPlan ExecutionPlan;
		std::vector<FRDGAllocationRequest> AllocationRequests;
		std::vector<uint32> AllocationRequestIndices;
		auto PrepareBarriers(RDGPrivate::FGraphPassView Declarations,
			std::span<const uint32> DeclarationToPass,
			const FRDGBuilderOptions& Options) -> std::expected<std::vector<FRDGSubmissionId>, std::string>;
		auto PrepareResourceSchedule(std::span<const FRDGSubmissionId> PassToSubmission,
			bool bEnableTransientAliasing, uint32 MinAliasBufferBytes, const FRDGResourceAllocator* Allocator) -> void;
		auto PrepareRecording(std::span<const FRDGSubmissionId> PassToSubmission) -> void;
	};

}
