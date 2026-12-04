#include "RDGBuilderInternal.h"
#include "Misc/Time.h"
#include "Profiling/Profiling.h"
#include "DynamicRHI.h"
#include "RHIGlobals.h"
#include "Threading/Task.h"

namespace Durin::RDGPrivate
{
	namespace
	{
		// Execution-local physical data; never stored in the immutable logical plan.
		struct FPreparedTransitions final
		{
			std::vector<FRHIBufferTransition> Buffers;
			std::vector<FRHITextureTransition> Textures;
			std::vector<bool> LoweredBuffers, LoweredTextures;
		};
		struct FPreparedBarrierBatch final
		{
			size_t FirstBuffer = 0, NumBuffers = 0;
			size_t FirstTexture = 0, NumTextures = 0;
		};
		// Resolve every barrier before recording callbacks or emitting any graph work.
		auto PrepareBarrierBatch(
			const FRDGBarrierBatch& Batch, std::span<const FGraphResourceBacking> Backings,
			FPreparedTransitions& Scratch) -> FPreparedBarrierBatch;
		auto RecordBarrierBatch(FRHICommandListBase& CommandList,
			const FPreparedBarrierBatch& Batch, const FPreparedTransitions& Transitions) -> void;
		auto TextureBackingIsCompatible(const FRHITextureDesc& Actual,
			const FRHITextureDesc& Required) -> bool;
		auto BufferBackingIsCompatible(const FRHIBufferDesc& Actual,
			const FRHIBufferDesc& Required) -> bool;

		auto PrepareBarrierBatch(
			const FRDGBarrierBatch& Batch, std::span<const FGraphResourceBacking> Backings,
			FPreparedTransitions& Scratch) -> FPreparedBarrierBatch
		{
			const FPreparedBarrierBatch Result{Scratch.Buffers.size(), Batch.GetBufferTransitions().size(),
				Scratch.Textures.size(), Batch.GetTextureTransitions().size()};
			for (const auto& Transition : Batch.GetBufferTransitions())
			{
				check(Transition.ResourceId < Backings.size());
				Scratch.Buffers.push_back({Backings[Transition.ResourceId].Buffer.GetReference(),
					Transition.Offset, Transition.Size, Transition.ExpectedBefore,
					Transition.RequiredAfter, Transition.bDiscardContents});
			}
			for (const auto& Transition : Batch.GetTextureTransitions())
			{
				check(Transition.ResourceId < Backings.size());
				Scratch.Textures.push_back({Backings[Transition.ResourceId].Texture.GetReference(),
					Transition.Range, Transition.ExpectedBefore,
					Transition.RequiredAfter, Transition.bDiscardContents});
			}
			return Result;
		}

		auto RecordBarrierBatch(FRHICommandListBase& CommandList,
			const FPreparedBarrierBatch& Batch, const FPreparedTransitions& Transitions) -> void
		{
			auto Record = [](size_t First, size_t Count, const auto& Transferred, auto&& Emit) {
				const size_t End = First + Count;
				while (First < End)
				{
					while (First < End && !Transferred.empty() && Transferred[First]) ++First;
					const size_t Begin = First;
					while (First < End && (Transferred.empty() || !Transferred[First])) ++First;
					if (First != Begin) Emit(Begin, First - Begin);
				}
			};
			Record(Batch.FirstBuffer, Batch.NumBuffers, Transitions.LoweredBuffers,
				[&](size_t First, size_t Count) { CommandList.TransitionBuffers(std::span{Transitions.Buffers}.subspan(First, Count)); });
			Record(Batch.FirstTexture, Batch.NumTextures, Transitions.LoweredTextures,
				[&](size_t First, size_t Count) { CommandList.TransitionTextures(std::span{Transitions.Textures}.subspan(First, Count)); });
		}

		auto TextureBackingIsCompatible(const FRHITextureDesc& Actual,
			const FRHITextureDesc& Required) -> bool
		{
			FRHITextureDesc NormalizedActual = Actual;
			NormalizedActual.Flags = Required.Flags;
			return EnumHasAllFlags(Actual.Flags, Required.Flags)
				&& TextureDescriptionsEqual(NormalizedActual, Required);
		}

		auto BufferBackingIsCompatible(const FRHIBufferDesc& Actual,
			const FRHIBufferDesc& Required) -> bool
		{
			FRHIBufferDesc NormalizedActual = Actual;
			NormalizedActual.Usage = Required.Usage;
			return EnumHasAllFlags(Actual.Usage, Required.Usage)
				&& BufferDescriptionsEqual(NormalizedActual, Required);
		}

		}

}

namespace Durin
{
	using namespace RDGPrivate;

	// Physical preparation lives only for this execution. The compiled plan stays logical.
	struct FRDGBuilder::FExecutionContext final
	{
		FPreparedTransitions PreparedTransitions;
		std::vector<FPreparedBarrierBatch> PreparedPassBarriers;
		FPreparedBarrierBatch PreparedEpilogue;
		const FRHIQueueCapabilities* Queues = nullptr;
		bool bExplicitSubmissions = false;
		bool bAsync = false;
		using FTransfers = std::vector<std::shared_ptr<FRHIQueueTransfer>>;
		std::vector<FTransfers> Acquires, Releases;
		using FTransitions = std::vector<std::shared_ptr<FRHITransition>>;
		std::vector<FTransitions> TransitionBegins, TransitionEnds;
		FTransfers InitialReleases;
		std::vector<bool> WaitForInitial;
		std::vector<std::vector<uint32>> Predecessors;
		struct FRaster final
		{
			FRHIRenderPassInfo Info;
			std::vector<FRDGNativeAttachmentBinding> Bindings;
		};
		std::vector<FRaster> RasterPasses;
		std::vector<std::vector<std::pair<FRHIResource*, FRHIResource*>>> AliasingBarriers;

		auto PhysicalQueue(ERDGQueueAssignment Queue) const -> FRHIQueueId
		{
			return bAsync && Queue == ERDGQueueAssignment::AsyncCompute
				? Queues->Compute : Queues->Graphics;
		}
	};

	auto FRDGBuilder::Execute(FRHICommandListImmediate& CommandList,
		FRDGAllocator* Allocator) -> FRDGExecutionResult
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("RDG.Execute");
		if (State->Lifecycle != ERDGBuilderState::Building)
			return std::unexpected(ERDGStateError::BuilderConsumed);
		State->Lifecycle = ERDGBuilderState::Compiling;
		struct FFailureGuard
		{
			ERDGBuilderState& State;
			~FFailureGuard()
			{
				if (State != ERDGBuilderState::Recorded) State = ERDGBuilderState::Failed;
			}
		} Guard{State->Lifecycle};
		State->Execution.Result = std::unexpected(FRDGExecutionError{
			FRDGCompileError{ERDGStateError::CompilationIncomplete}});
		if (auto Result = Compile(); !Result)
		{
			State->Execution.Result = std::unexpected(FRDGExecutionError{std::move(Result.error())});
			return *State->Execution.Result;
		}
		State->Lifecycle = ERDGBuilderState::Preparing;
		State->Execution.Result = std::unexpected(FRDGExecutionError{
			FRDGPreparationError{ERDGStateError::PreparationIncomplete}});
		if (auto Result = Record(CommandList, Allocator); !Result)
		{
			State->Execution.Result = std::unexpected(FRDGExecutionError{std::move(Result.error())});
			return *State->Execution.Result;
		}
		State->Lifecycle = ERDGBuilderState::Recorded;
		State->Execution.Result = FRDGExecutionResult{};
		return *State->Execution.Result;
	}

	auto FRDGBuilder::Record(
		FRHICommandListImmediate& CommandList, FRDGAllocator* Allocator) -> FRDGPreparationResult
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("RDG.Record");
		FScopedMicrosecondTimer ExecuteTimer(State->Execution.Microseconds);
		FExecutionContext Context;
		{
			FScopedMicrosecondTimer PreparationTimer(State->Phases.PreparationMicroseconds);
			if (auto Result = AllocateResources(Allocator); !Result) return Result;
			if (auto Result = PrepareExecution(Context, Allocator); !Result) return Result;
		}

		FScopedMicrosecondTimer RecordingTimer(State->Phases.RecordingMicroseconds);
		State->Execution.PassDrawCounts.resize(Compiled->Passes.size());
		State->Lifecycle = ERDGBuilderState::Recording;
		State->Execution.Result = std::unexpected(FRDGExecutionError{ERDGStateError::RecordingIncomplete});
		if (auto Result = RecordPasses(CommandList, Context); !Result) return Result;
		PublishExtractions();
		return {};
	}

	auto FRDGBuilder::AllocateResources(FRDGAllocator* Allocator) -> FRDGPreparationResult
	{
		auto& Backings = State->Execution.Backings;
		Backings.resize(Compiled->Resources.size());
		for (size_t Index = 0; Index < Backings.size(); ++Index)
		{
			Backings[Index].Texture = Compiled->Resources[Index].Texture;
			Backings[Index].Buffer = Compiled->Resources[Index].Buffer;
		}

		if (Allocator != nullptr && !Compiled->AllocationRequests.empty())
		{
			FRDGAllocatedResources Candidate(
				static_cast<uint32>(Compiled->Resources.size()));
			std::span<const FRDGAllocationRequest> Requests = Compiled->AllocationRequests;
			std::vector<FRDGAllocationRequest> AsyncRequests;
			if (State->bAsyncComputeEnabled && GDynamicRHI
				&& GDynamicRHI->RHIGetQueueCapabilities().bIndependentCompute
				&& Allocator->SupportsAsyncCompute())
			{
				State->Execution.AllocationRetirement = std::make_shared<FRDGAllocationRetirement>();
				AsyncRequests = Compiled->AllocationRequests;
				for (auto& Request : AsyncRequests) Request.Retirement = State->Execution.AllocationRetirement;
				Requests = AsyncRequests;
			}
			auto AllocationResult = [&] {
				DURIN_PROFILE_CPU_ZONE_NAMED("RDG.AllocateResources");
				auto Result = Allocator->Allocate(Requests, Candidate);
				DURIN_PROFILE_CPU_ZONE_TEXT(std::format(
					"requests={} reuse_hits={} reuse_misses={} failures={} success={}",
					Requests.size(), Candidate.Statistics.ReuseHits,
					Candidate.Statistics.ReuseMisses, Candidate.Statistics.Failures,
					Result.has_value()));
				return Result;
			}();
			State->Execution.AllocationStatistics = Candidate.Statistics;
			if (!AllocationResult.has_value())
			{
				return AllocationResult;
			}
			for (const FRDGAllocationRequest& Request : Compiled->AllocationRequests)
			{
				if (Candidate.AliasSources[Request.ResourceId] != UINT32_MAX)
				{
					const uint32 Source = Candidate.AliasSources[Request.ResourceId];
					if (Source != Request.AliasSourceId || Source >= Candidate.AllocationIds.size()
						|| Candidate.AllocationIds[Source] == 0
						|| Candidate.AllocationIds[Source] != Candidate.AllocationIds[Request.ResourceId]
						|| (Candidate.Textures[Request.ResourceId] && Candidate.Textures[Request.ResourceId] == Candidate.Textures[Source])
						|| (Candidate.Buffers[Request.ResourceId] && Candidate.Buffers[Request.ResourceId] == Candidate.Buffers[Source]))
						return std::unexpected(FRDGAllocationError{FRDGAllocationFailure{
							ERDGAllocationError::AllocationKindInvalid, Request.ResourceId}});
				}
				const bool bReady = Request.Kind == ERDGResourceKind::Texture
					? static_cast<bool>(Candidate.Textures[Request.ResourceId])
					: static_cast<bool>(Candidate.Buffers[Request.ResourceId]);
				if (!bReady)
				{
					return std::unexpected(FRDGMissingAllocationError{Request.ResourceId});
				}
				if (Request.Kind == ERDGResourceKind::Texture)
				{
					const FRHITextureDesc Actual = DescribeTexture(
						*Candidate.Textures[Request.ResourceId]);
					if (!TextureBackingIsCompatible(Actual, Request.TextureDesc))
					{
						return std::unexpected(FRDGTextureAllocationError{.ResourceId = Request.ResourceId,
								.Expected = Request.TextureDesc,
								.Actual = Actual});
					}
				}
				else if (!BufferBackingIsCompatible(
					Candidate.Buffers[Request.ResourceId]->GetDesc(),
					Request.BufferDesc))
				{
					return std::unexpected(FRDGBufferAllocationError{.ResourceId = Request.ResourceId,
							.Expected = Request.BufferDesc,
							.Actual = Candidate.Buffers[Request.ResourceId]->GetDesc()});
				}
			}
			for (const FRDGAllocationRequest& Request : Compiled->AllocationRequests)
			{
				auto& Resource = Backings[Request.ResourceId];
				Resource.AliasSourceId = Candidate.AliasSources[Request.ResourceId];
				Resource.TextureViews = std::move(Candidate.TextureViews[Request.ResourceId]);
				Resource.AllocationDisposition =
					Candidate.AllocationDispositions[Request.ResourceId];
				Resource.PhysicalAllocationId =
					Candidate.AllocationIds[Request.ResourceId];
				if (Diagnostics)
				{
					auto& Capture = Diagnostics->Resources[Request.ResourceId];
					Capture.AllocationDisposition = Resource.AllocationDisposition;
					Capture.PhysicalAllocationId = Resource.PhysicalAllocationId;
					Capture.AliasSourceId = Resource.AliasSourceId;
				}
				if (Request.Kind == ERDGResourceKind::Texture)
					Resource.Texture = std::move(
						Candidate.Textures[Request.ResourceId]
					);
				else
					Resource.Buffer = std::move(
						Candidate.Buffers[Request.ResourceId]
					);
			}
		}
		else if (!Compiled->AllocationRequests.empty())
		{
			return std::unexpected(ERDGPreparationError::AllocatorMissing);
		}
		// Imports and transient aliases without a pool owner retain views for this execution.
		for (auto& Backing : Backings)
		{
			if (Backing.Texture && !Backing.TextureViews) Backing.TextureViews = std::make_shared<FRHITextureViewCache>();
		}
		return {};
	}

	auto FRDGBuilder::PrepareExecution(FExecutionContext& Context,
		FRDGAllocator* Allocator) -> FRDGPreparationResult
	{
		Context.PreparedPassBarriers.reserve(Compiled->Passes.size());
		for (const auto& Pass : Compiled->Passes)
			Context.PreparedPassBarriers.push_back(PrepareBarrierBatch(Pass.Barriers, State->Execution.Backings, Context.PreparedTransitions));
		Context.PreparedEpilogue = PrepareBarrierBatch(Compiled->FinalBarriers, State->Execution.Backings, Context.PreparedTransitions);
		Context.RasterPasses.resize(Compiled->Passes.size());
		Context.AliasingBarriers.resize(Compiled->Passes.size());
		auto PhysicalResource = [&](uint32 Id) -> FRHIResource* {
			const auto& Backing = State->Execution.Backings[Id];
			return Backing.Texture ? static_cast<FRHIResource*>(Backing.Texture.GetReference())
				: static_cast<FRHIResource*>(Backing.Buffer.GetReference());
		};
		std::unordered_set<uint32> AcquiredRoots;
		for (const auto& Handoff : Compiled->ExecutionPlan.AliasingHandoffs)
		{
			if (State->Execution.Backings[Handoff.AfterResource].AliasSourceId != Handoff.BeforeResource) continue;
			Context.AliasingBarriers[Handoff.ConsumerPass].emplace_back(
				PhysicalResource(Handoff.BeforeResource), PhysicalResource(Handoff.AfterResource));
			uint32 Root = Handoff.BeforeResource;
			while (State->Execution.Backings[Root].AliasSourceId != UINT32_MAX) Root = State->Execution.Backings[Root].AliasSourceId;
			if (AcquiredRoots.insert(Root).second)
				Context.AliasingBarriers[Compiled->ResourceLifetimes[Root].FirstPass].emplace_back(nullptr, PhysicalResource(Root));
		}
		for (uint32 Index = 0; Index < Compiled->Passes.size(); ++Index)
		{
			const auto& Pass = Compiled->Passes[Index];
			if (!Pass.bRaster) continue;
			const auto& Declaration = State->Passes[Pass.DeclarationIndex];
			auto& Native = Context.RasterPasses[Index];
			std::ranges::copy(Declaration.Raster->ColorClearValues, Native.Info.ColorClearValues);
			Native.Info.DepthStencilClearValue = Declaration.Raster->DepthStencilClearValue;
			for (const auto& Use : Declaration.Uses)
			{
				if (!Use.bGraphAttachment) continue;
				Native.Bindings.push_back(MakeRDGNativeAttachmentBinding({
					.Texture = State->Execution.Backings[Use.ResourceIndex].Texture.GetReference(),
					.Range = Use.TextureRange, .LoadAction = Use.LoadAction,
					.StoreAction = Use.bStore ? ERHIRenderTargetStoreAction::Store : ERHIRenderTargetStoreAction::DontCare,
					.Access = Use.Access, .bGraphBoundary = true,
					.ViewCache = State->Execution.Backings[Use.ResourceIndex].TextureViews.get()}));
				const auto& Binding = Native.Bindings.back();
				auto& Layout = Native.Info.RenderTargetLayout;
				if (Use.Access == ERHIAccess::ColorAttachmentReadWrite)
				{
					const uint32 Slot = Layout.NumColorRenderTargets++;
					Layout.ColorAttachments[Slot].RenderTarget = Binding.Layout;
					Binding.BindColor(Native.Info, Slot);
				}
				else
				{
					Layout.bHasDepthStencil = true;
					Layout.DepthStencilAttachment = Binding.Layout;
					Binding.BindDepthStencil(Native.Info);
				}
			}
		}
		Context.Queues = GDynamicRHI ? &GDynamicRHI->RHIGetQueueCapabilities() : nullptr;
		Context.bExplicitSubmissions = Context.Queues && !Context.Queues->Queues.empty();
		Context.bAsync = State->bAsyncComputeEnabled && Context.bExplicitSubmissions
			&& Context.Queues->bIndependentCompute && Context.Queues->Compute != Context.Queues->Graphics
			&& (Compiled->AllocationRequests.empty() || (Allocator && Allocator->SupportsAsyncCompute()));
		Context.Acquires.resize(Compiled->ExecutionPlan.Batches.size());
		Context.Releases.resize(Context.Acquires.size());
		Context.TransitionBegins.resize(Context.Acquires.size());
		Context.TransitionEnds.resize(Context.Acquires.size());
		Context.WaitForInitial.resize(Context.Acquires.size(), false);
		if (Context.bAsync)
		{
			Context.PreparedTransitions.LoweredBuffers.resize(Context.PreparedTransitions.Buffers.size(), false);
			Context.PreparedTransitions.LoweredTextures.resize(Context.PreparedTransitions.Textures.size(), false);
			for (const auto& Handoff : Compiled->ExecutionPlan.Handoffs)
			{
				const auto& Consumer = Compiled->ExecutionPlan.Batches[Handoff.Consumer.Index];
				if (Handoff.SourceQueue == Consumer.Queue) continue;
				FRHIQueueTransferDesc Desc{.Source = Context.PhysicalQueue(Handoff.SourceQueue), .Destination = Context.PhysicalQueue(Consumer.Queue)};
				const auto& Barrier = Consumer.bEpilogue ? Context.PreparedEpilogue : Context.PreparedPassBarriers[Handoff.ConsumerPass];
				if (Handoff.bTexture)
				{
					const size_t Index = Barrier.FirstTexture + Handoff.TransitionIndex;
					Desc.Textures.push_back(Context.PreparedTransitions.Textures[Index]);
					Context.PreparedTransitions.LoweredTextures[Index] = true;
				}
				else
				{
					const size_t Index = Barrier.FirstBuffer + Handoff.TransitionIndex;
					Desc.Buffers.push_back(Context.PreparedTransitions.Buffers[Index]);
					Context.PreparedTransitions.LoweredBuffers[Index] = true;
				}
				auto Transfer = GDynamicRHI->RHICreateQueueTransfer(Desc);
				if (!Transfer) return std::unexpected(ERDGPreparationError::QueueTransferFailed);
				Context.Acquires[Consumer.Id.Index].push_back(Transfer);
				const auto Producer = std::ranges::find_if(Handoff.GetProducers(), [&](const auto Id) {
					return Compiled->ExecutionPlan.Batches[Id.Index].Queue == Handoff.SourceQueue;
				});
				if (Producer != Handoff.GetProducers().end()) Context.Releases[Producer->Index].push_back(std::move(Transfer));
				else
				{
					require(Handoff.SourceQueue == ERDGQueueAssignment::Graphics);
					Context.InitialReleases.push_back(std::move(Transfer));
					Context.WaitForInitial[Consumer.Id.Index] = true;
				}
			}
		}
		if (Context.Queues && Context.Queues->bSplitBarriers)
		{
			if (Context.PreparedTransitions.LoweredBuffers.empty())
				Context.PreparedTransitions.LoweredBuffers.resize(Context.PreparedTransitions.Buffers.size(), false);
			if (Context.PreparedTransitions.LoweredTextures.empty())
				Context.PreparedTransitions.LoweredTextures.resize(Context.PreparedTransitions.Textures.size(), false);
			for (const auto& Split : Compiled->ExecutionPlan.SplitBarriers)
			{
				const auto& Producer = Compiled->ExecutionPlan.Batches[Split.Producer.Index];
				const auto& Consumer = Compiled->ExecutionPlan.Batches[Split.Consumer.Index];
				if (Context.PhysicalQueue(Producer.Queue) != Context.PhysicalQueue(Consumer.Queue)) continue;
				FRHITransitionDesc Desc;
				for (uint32 HandoffIndex : Split.HandoffIndices)
				{
					const auto& Handoff = Compiled->ExecutionPlan.Handoffs[HandoffIndex];
					const auto& Barrier = Consumer.bEpilogue ? Context.PreparedEpilogue
						: Context.PreparedPassBarriers[Handoff.ConsumerPass];
					if (Handoff.bTexture)
					{
						const size_t Index = Barrier.FirstTexture + Handoff.TransitionIndex;
						Desc.Textures.push_back(Context.PreparedTransitions.Textures[Index]);
						Context.PreparedTransitions.LoweredTextures[Index] = true;
					}
					else
					{
						const size_t Index = Barrier.FirstBuffer + Handoff.TransitionIndex;
						Desc.Buffers.push_back(Context.PreparedTransitions.Buffers[Index]);
						Context.PreparedTransitions.LoweredBuffers[Index] = true;
					}
				}
				auto Transition = GDynamicRHI->RHICreateTransition(std::move(Desc));
				if (!Transition) return std::unexpected(ERDGPreparationError::TransitionCreationFailed);
				Context.TransitionBegins[Split.Producer.Index].push_back(Transition);
				Context.TransitionEnds[Split.Consumer.Index].push_back(std::move(Transition));
			}
		}
		Context.Predecessors.resize(Compiled->ExecutionPlan.Batches.size());
		if (Context.bExplicitSubmissions)
		{
			State->Execution.SubmissionSyncPoints.resize(Compiled->ExecutionPlan.Batches.size());
			for (const auto& Edge : Compiled->ExecutionPlan.Dependencies)
				Context.Predecessors[Edge.After.Index].push_back(Edge.Before.Index);
			for (auto& Inputs : Context.Predecessors)
			{
				std::ranges::sort(Inputs);
				Inputs.erase(std::unique(Inputs.begin(), Inputs.end()), Inputs.end());
			}
		}
		return {};
	}

	auto FRDGBuilder::RecordPasses(FRHICommandListImmediate& CommandList,
		const FExecutionContext& Context) -> FRDGPreparationResult
	{
		auto RecordOwnedPassCommands = [this](uint32 PassIndex) {
			FRHICommandList PassCommands;
			const auto& Pass = Compiled->Passes[PassIndex];
			const auto& Runtime = Compiled->RuntimePasses[PassIndex];
			const FRDGPassResources Resources(*this, PassIndex);
			const FRDGParameterResolver Resolver(Resources, Runtime.ParameterLayout,
				Runtime.OptionalAliases, Runtime.Parameters, Pass.Name, Pass.Type);
			(*Runtime.RecordingExecute)(PassCommands, Resolver);
			PassCommands.FinishRecording();
			return PassCommands;
		};
		struct FPendingRecordings
		{
			std::vector<Tasks::TTask<std::optional<FRHICommandList>>> RecordTasks;
			size_t NextTaskIndex = 0;
			~FPendingRecordings()
			{
				for (auto& Task : RecordTasks) if (Task.IsValid()) require(Task.Wait());
			}
		} PendingRecordings;
		struct FCloseRaster final
		{
			FRHICommandListImmediate& Commands;
			bool bOpen = false;
			~FCloseRaster() { if (bOpen) Commands.EndRenderPass(); }
		};
		auto TakeRecordedPassCommands = [&](uint32 FirstPassIndex) -> std::optional<FRHICommandList> {
			if (PendingRecordings.NextTaskIndex == PendingRecordings.RecordTasks.size())
			{
				PendingRecordings.RecordTasks.clear();
				PendingRecordings.NextTaskIndex = 0;
				auto CanRecordInParallel = [&](uint32 PassIndex) {
					const auto& Runtime = Compiled->RuntimePasses[PassIndex];
					return Runtime.RecordingPolicy == ERDGRecordingPolicy::Parallel
						&& Runtime.RecordingExecute && *Runtime.RecordingExecute;
				};
				uint32 EndPassIndex = FirstPassIndex + 1;
				if (IsTaskSchedulerRunning() && CanRecordInParallel(FirstPassIndex))
					while (EndPassIndex < Compiled->Passes.size() && EndPassIndex - FirstPassIndex < 8
						&& CanRecordInParallel(EndPassIndex)
						&& Compiled->RuntimePasses[EndPassIndex].PrerequisiteEnd <= FirstPassIndex) ++EndPassIndex;
				if (EndPassIndex == FirstPassIndex + 1) return RecordOwnedPassCommands(FirstPassIndex);

				// Allocate handle storage before launching work that borrows this graph.
				PendingRecordings.RecordTasks.reserve(EndPassIndex - FirstPassIndex);
				for (uint32 PassIndex = FirstPassIndex; PassIndex < EndPassIndex; ++PassIndex)
					PendingRecordings.RecordTasks.push_back(Tasks::LaunchTask("RDG.RecordPass",
						[RecordOwnedPassCommands, PassIndex]() -> std::optional<FRHICommandList> {
							try { return RecordOwnedPassCommands(PassIndex); }
							catch (...) { return std::nullopt; }
						}));
			}
			// Consume in pass order; later recorders may still be using the graph.
			PendingRecordings.RecordTasks[PendingRecordings.NextTaskIndex].Wait();

			auto Task = std::move(PendingRecordings.RecordTasks[PendingRecordings.NextTaskIndex++]);
			return std::move(Task.GetResult());
		};
		FRHIGPUSyncPointRef InitialSignal;
		if (!Context.InitialReleases.empty())
		{
			InitialSignal = CommandList.BeginGPUSubmission({.Queue = Context.Queues->Graphics});
			for (const auto& Transfer : Context.InitialReleases) CommandList.ReleaseQueueOwnership(Transfer);
			CommandList.EndGPUSubmission();
		}
		const bool bDispatchWhileRecording = Context.bExplicitSubmissions && CommandList.IsRHIThreadEnabled();
		constexpr uint32 MaxBatchesPerDispatch = 8;
		uint32 BatchesSinceDispatch = 0;
		bool bDispatchedFirstBatch = false;
		bool bDispatchRequested = false;
		auto DispatchCompletedBatch = [&](bool bFinal, bool bHint = false) {
			if (!bDispatchWhileRecording) return;
			++BatchesSinceDispatch;
			bDispatchRequested |= bHint;
			if ((!bDispatchedFirstBatch || BatchesSinceDispatch >= MaxBatchesPerDispatch || bFinal || bDispatchRequested)
				&& CommandList.CanDispatchToRHIThread())
			{
				DURIN_PROFILE_CPU_ZONE_NAMED("RDG.DispatchRecordedBatches");
				DURIN_PROFILE_CPU_ZONE_TEXT(std::format("batches={} final={}", BatchesSinceDispatch, bFinal));
				CommandList.DispatchToRHIThread();
				BatchesSinceDispatch = 0;
				bDispatchedFirstBatch = true;
				bDispatchRequested = false;
			}
		};
		for (const auto& Batch : Compiled->ExecutionPlan.Batches)
		{
			DURIN_PROFILE_CPU_ZONE_NAMED("RDG.RecordBatch");
			if (Context.bExplicitSubmissions)
			{
				FRHIGPUSubmissionDesc Desc{.Queue = Context.PhysicalQueue(Batch.Queue)};
				if (Context.WaitForInitial[Batch.Id.Index]) Desc.Waits.push_back(InitialSignal);
				for (uint32 Input : Context.Predecessors[Batch.Id.Index])
					Desc.Waits.push_back(State->Execution.SubmissionSyncPoints[Input]);
				State->Execution.SubmissionSyncPoints[Batch.Id.Index] = CommandList.BeginGPUSubmission(Desc);
			}
			struct FCloseSubmission
			{
				FRHICommandListImmediate& Commands;
				bool bEnabled;
				auto Close() -> void
				{
					if (!bEnabled) return;
					Commands.EndGPUSubmission();
					bEnabled = false;
				}
				~FCloseSubmission() { Close(); }
			} CloseSubmission{CommandList, Context.bExplicitSubmissions};
			FCloseRaster Raster{CommandList};
			for (const auto& Transfer : Context.Acquires[Batch.Id.Index]) CommandList.AcquireQueueOwnership(Transfer);
			for (const auto& Transition : Context.TransitionEnds[Batch.Id.Index]) CommandList.EndTransition(Transition);
			if (Batch.bEpilogue)
			{
				RecordBarrierBatch(CommandList, Context.PreparedEpilogue, Context.PreparedTransitions);
				for (const auto& Transition : Context.TransitionBegins[Batch.Id.Index]) CommandList.BeginTransition(Transition);
				for (const auto& Transfer : Context.Releases[Batch.Id.Index]) CommandList.ReleaseQueueOwnership(Transfer);
				CloseSubmission.Close();
				DispatchCompletedBatch(true);
				continue;
			}
			for (uint32 Index = Batch.FirstPass; Index < Batch.FirstPass + Batch.NumPasses; ++Index)
			{
				if (Compiled->RuntimePasses[Index].BufferUploadBytes != 0)
				{
					DURIN_PROFILE_CPU_ZONE_NAMED("RDG.RecordUploadBatch");
					FRHICommandList Uploads;
					// Compilation already fixes upload grouping and its size limits.
					require(Index == Batch.FirstPass);
					const uint32 End = Batch.FirstPass + Batch.NumPasses;
					for (uint32 UploadIndex = Index; UploadIndex < End; ++UploadIndex)
					{
						const auto& Runtime = Compiled->RuntimePasses[UploadIndex];
						require(Runtime.BufferUploadBytes != 0
							&& Runtime.RecordingPolicy == ERDGRecordingPolicy::Serial
							&& Runtime.RecordingExecute && *Runtime.RecordingExecute);
						const auto& Pass = Compiled->Passes[UploadIndex];
						DURIN_PROFILE_CPU_ZONE_NAMED("RDG.RecordPass");
						DURIN_PROFILE_CPU_ZONE_TEXT(std::string_view(Pass.Name).substr(0, 128));
						// Keep barriers between uploads, including overlapping writes.
						for (const auto& [Before, After] : Context.AliasingBarriers[UploadIndex]) Uploads.AliasingBarrier({Before, After});
						RecordBarrierBatch(Uploads, Context.PreparedPassBarriers[UploadIndex], Context.PreparedTransitions);
						const FRDGPassResources Resources(*this, UploadIndex);
						const FRDGParameterResolver Resolver(Resources, Runtime.ParameterLayout,
							Runtime.OptionalAliases, Runtime.Parameters, Pass.Name, Pass.Type);
						(*Runtime.RecordingExecute)(Uploads, Resolver);
					}
					Uploads.FinishRecording();
					CommandList.QueueCommandList(std::move(Uploads));
					Index = End - 1;
					continue;
				}
				DURIN_PROFILE_CPU_ZONE_NAMED("RDG.RecordPass");
				const auto& Pass = Compiled->Passes[Index];
				DURIN_PROFILE_CPU_ZONE_TEXT(std::string_view(Pass.Name).substr(0, 128));
				const auto& Runtime = Compiled->RuntimePasses[Index];
				for (const auto& [Before, After] : Context.AliasingBarriers[Index]) CommandList.AliasingBarrier({Before, After});
				RecordBarrierBatch(CommandList, Context.PreparedPassBarriers[Index], Context.PreparedTransitions);
				if (Pass.bRasterBegin)
				{
					CommandList.SwitchPipeline(ERHIPipeline::Graphics);
					CommandList.BeginRenderPass(Context.RasterPasses[Index].Info, FName(Pass.Name));
					Raster.bOpen = true;
				}
				if ((Runtime.ParameterizedExecute && *Runtime.ParameterizedExecute)
					|| (Runtime.RecordingExecute && *Runtime.RecordingExecute))
				{
					DURIN_PROFILE_CPU_ZONE_NAMED("RDG.PassCallback");
					DURIN_PROFILE_CPU_ZONE_TEXT(std::string_view(Pass.Name).substr(0, 128));
					const FRDGPassResources Resources(*this, Index);
					const FRDGParameterResolver Resolver(Resources,
						Runtime.ParameterLayout, Runtime.OptionalAliases,
						Runtime.Parameters,
						Pass.Name, Pass.Type);
					if (Runtime.RecordingExecute && *Runtime.RecordingExecute)
					{
						auto PassCommands = TakeRecordedPassCommands(Index);
						if (!PassCommands)
							return std::unexpected(FRDGPreparationError{ERDGStateError::RecordingIncomplete});
						State->Execution.PassDrawCounts[Index] = PassCommands->GetNumRecordedDrawCommands();
						CommandList.QueueCommandList(std::move(*PassCommands));
					}
					else
					{
						const auto DrawCountBeforePass = CommandList.GetNumRecordedDrawCommands();
						(*Runtime.ParameterizedExecute)(CommandList, Resolver);
						State->Execution.PassDrawCounts[Index] = CommandList.GetNumRecordedDrawCommands() - DrawCountBeforePass;
					}
				}
				if (Pass.bRasterEnd)
				{
					CommandList.EndRenderPass();
					Raster.bOpen = false;
				}
			}
			for (const auto& Transition : Context.TransitionBegins[Batch.Id.Index]) CommandList.BeginTransition(Transition);
			for (const auto& Transfer : Context.Releases[Batch.Id.Index]) CommandList.ReleaseQueueOwnership(Transfer);
			CloseSubmission.Close();
			DispatchCompletedBatch(Batch.Id.Index + 1 == Compiled->ExecutionPlan.Batches.size(), Batch.bDispatchAfter);
		}
		return {};
	}

	auto FRDGBuilder::PublishExtractions() -> void
	{
		if (State->Execution.AllocationRetirement)
		{
			require(!State->Execution.SubmissionSyncPoints.empty());
			State->Execution.AllocationRetirement->Completion = State->Execution.SubmissionSyncPoints.back();
		}
		for (uint32 Index = 0; Index < Compiled->Resources.size(); ++Index)
		{
			const auto& Resource = Compiled->Resources[Index];
			const auto& Backing = State->Execution.Backings[Index];
			if (Resource.TextureDestination != nullptr)
				*Resource.TextureDestination = Backing.Texture;
			if (Resource.BufferDestination != nullptr)
				*Resource.BufferDestination = Backing.Buffer;
		}
	}

	auto FRDGPassResources::GetDeclaredAttachment(std::string_view FieldPath) const -> FRDGAttachmentView
	{
		const auto& Pass = Graph.State->Passes[Graph.Compiled->Passes[PassIndex].DeclarationIndex];
		const auto Use = std::ranges::find(Pass.Uses, FieldPath, &FGraphUse::ParameterPath);
		if (Use == Pass.Uses.end()) return {};
		requiref(Use->bGraphAttachment,
			"Render graph pass '{}' resolved an unavailable attachment '{}'.", Pass.Name, FieldPath);
		const auto& Backing = Graph.State->Execution.Backings[Use->ResourceIndex];
		require(Backing.Texture);
		return {Backing.Texture.GetReference(), Use->TextureRange, Use->LoadAction,
			Use->bStore ? ERHIRenderTargetStoreAction::Store : ERHIRenderTargetStoreAction::DontCare,
			false, ERHIAccess::None, Use->Access, true, Backing.TextureViews.get()};
	}

	auto FRDGPassResources::GetTextureViewCache(FRDGTextureHandle Handle) const -> FRHITextureViewCache&
	{
		GetTexture(Handle);
		return *Graph.State->Execution.Backings[Handle.Index].TextureViews;
	}

	auto FRDGPassResources::GetTextureViewParameter(uint64 Owner, uint32 Index) const -> FRDGTextureParameter
	{
		requiref(Owner == Graph.State->Owner && Index < Graph.State->TextureViews.size(),
			"Render graph callback used an invalid texture view handle.");
		return Graph.State->TextureViews[Index];
	}

	auto FRDGPassResources::GetTexture(
		FRDGTextureHandle Handle) const -> FRHITexture*
	{
		requiref(Handle.Owner == Graph.Compiled->Owner
			&& Handle.Index < Graph.Compiled->Resources.size(),
			"Render graph callback used an invalid texture handle.");
		requiref(PassIndex < Graph.Compiled->RuntimePasses.size()
			&& std::ranges::find(Graph.Compiled->RuntimePasses[PassIndex].ResourceIndices,
				Handle.Index) != Graph.Compiled->RuntimePasses[PassIndex].ResourceIndices.end(),
			"Render graph pass '{}' accessed undeclared texture resource {} ('{}').",
			PassIndex < Graph.Compiled->Passes.size()
				? Graph.Compiled->Passes[PassIndex].Name : "<invalid>", Handle.Index,
			Handle.Index < Graph.Compiled->Resources.size()
				? Graph.Compiled->Resources[Handle.Index].Name : "<invalid>");
		const auto& Resource = Graph.Compiled->Resources[Handle.Index];
		const auto& Backing = Graph.State->Execution.Backings[Handle.Index];
		requiref(Resource.Kind == ERDGResourceKind::Texture && Backing.Texture, "Render graph callback resolved an unavailable texture.");
		return Backing.Texture.GetReference();
	}

	auto FRDGPassResources::GetBuffer(
		FRDGBufferHandle Handle) const -> FRHIBuffer*
	{
		requiref(Handle.Owner == Graph.Compiled->Owner
			&& Handle.Index < Graph.Compiled->Resources.size(),
			"Render graph callback used an invalid buffer handle.");
		requiref(PassIndex < Graph.Compiled->RuntimePasses.size()
			&& std::ranges::find(Graph.Compiled->RuntimePasses[PassIndex].ResourceIndices,
				Handle.Index) != Graph.Compiled->RuntimePasses[PassIndex].ResourceIndices.end(),
			"Render graph pass '{}' accessed undeclared buffer resource {} ('{}').",
			PassIndex < Graph.Compiled->Passes.size()
				? Graph.Compiled->Passes[PassIndex].Name : "<invalid>", Handle.Index,
			Handle.Index < Graph.Compiled->Resources.size()
				? Graph.Compiled->Resources[Handle.Index].Name : "<invalid>");
		const auto& Resource = Graph.Compiled->Resources[Handle.Index];
		const auto& Backing = Graph.State->Execution.Backings[Handle.Index];
		requiref(Resource.Kind == ERDGResourceKind::Buffer && Backing.Buffer, "Render graph callback resolved an unavailable buffer.");
		return Backing.Buffer.GetReference();
	}

	auto FRDGBuilder::ResolveValueAfterExecute(uint64 Owner, uint32 Index,
		const void* TypeIdentity) const -> const void*
	{
		requiref(State->Lifecycle == ERDGBuilderState::Recorded,
			"Reading a render graph result requires successful execution.");
		requiref(Owner == Compiled->Owner && Index < Compiled->Resources.size(),
			"Reading a render graph result used an invalid typed value handle.");
		const auto& Resource = Compiled->Resources[Index];
		requiref(Resource.ValueTypeIdentity != nullptr && Resource.ValueTypeIdentity == TypeIdentity,
			"Reading a render graph result used a wrongly typed value handle.");
		requiref(std::ranges::any_of(Compiled->RuntimePasses, [Index](const auto& Pass) {
			return std::ranges::any_of(Pass.ValueUses, [Index](const auto& Use) {
				return Use.first == Index && Use.second == ERDGUse::Write;
			});
		}), "Reading a render graph result requires an executed producer.");
		requiref(Resource.ValueStorageIndex < State->ValueStorage.Allocations.size()
			&& State->ValueStorage.Allocations[Resource.ValueStorageIndex]->bConstructed,
			"Reading a render graph result resolved unavailable typed value storage.");
		return State->ValueStorage.Allocations[Resource.ValueStorageIndex]->Data;
	}

	auto FRDGPassResources::ResolveValue(uint64 Owner, uint32 Index,
		const void* TypeIdentity, bool bWrite) const -> void*
	{
		requiref(Owner == Graph.Compiled->Owner
			&& Index < Graph.Compiled->Resources.size(),
			"Render graph callback used an invalid typed value handle.");
		const auto& Resource = Graph.Compiled->Resources[Index];
		requiref(Resource.ValueTypeIdentity != nullptr
			&& Resource.ValueTypeIdentity == TypeIdentity,
			"Render graph callback used a wrongly typed value handle.");
		requiref(PassIndex < Graph.Compiled->RuntimePasses.size()
			&& std::ranges::any_of(Graph.Compiled->RuntimePasses[PassIndex].ValueUses,
				[&](const auto& Use) {
					return Use.first == Index && Use.second == (bWrite
						? ERDGUse::Write : ERDGUse::Read);
				}),
			"Render graph pass '{}' accessed typed value '{}' with an undeclared "
			"or wrong-direction capability.",
			PassIndex < Graph.Compiled->Passes.size()
				? Graph.Compiled->Passes[PassIndex].Name : "<invalid>", Resource.Name);
		requiref(Resource.ValueStorageIndex
			< Graph.State->ValueStorage.Allocations.size(),
			"Render graph callback resolved unavailable typed value storage.");
		return Graph.State->ValueStorage.Allocations[
			Resource.ValueStorageIndex]->Data;
	}

	auto FRDGAllocatedResources::SetTexture(uint32 ResourceId,
		FTextureRHIRef Texture, uint64 AllocationId,
		std::string_view Disposition, uint32 AliasSourceId, std::shared_ptr<FRHITextureViewCache> Views) -> bool
	{
		if (ResourceId >= Textures.size() || !Texture) return false;
		Textures[ResourceId] = std::move(Texture);
		TextureViews[ResourceId] = std::move(Views);
		AliasSources[ResourceId] = AliasSourceId;
		AllocationIds[ResourceId] = AllocationId;
		AllocationDispositions[ResourceId] = Disposition;
		return true;
	}

	auto FRDGAllocatedResources::SetBuffer(uint32 ResourceId,
		FBufferRHIRef Buffer, uint64 AllocationId,
		std::string_view Disposition, uint32 AliasSourceId) -> bool
	{
		if (ResourceId >= Buffers.size() || !Buffer) return false;
		Buffers[ResourceId] = std::move(Buffer);
		AliasSources[ResourceId] = AliasSourceId;
		AllocationIds[ResourceId] = AllocationId;
		AllocationDispositions[ResourceId] = Disposition;
		return true;
	}

}
