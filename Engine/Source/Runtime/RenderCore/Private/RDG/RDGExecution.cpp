#include "RenderTracing.h"
#include "RDGBuilderInternal.h"
#include "RDGRecordingScope.h"
#include "RenderingThread.h"
#include "RDGTransitionSchedule.h"
#include "Containers/InlineAllocator.h"
#include "RHITransition.h"
#include "RHITextureReference.h"
#include "RHIResources.h"
#include "Experimental/RHITransientAliasing.h"
#include "RHICommandList.h"
#include "Misc/Time.h"
#include "Profiling/Profiling.h"
#include "DynamicRHI.h"
#include "RHIGlobals.h"
#include "Tasks/Task.h"
#include "Tasks/TaskScheduler.h"

namespace Durin::RDGPrivate
{
	static auto GetOrCreateShaderTextureView(FRHICommandListBase& Commands, FRHITextureViewCache& Cache, FRHITexture* Texture,
		const FRHITextureSubresourceRange& Range, ERHITextureViewUsage Usage) -> TRefCountPtr<FRHIView>
	{
		if (Texture && Texture->GetResourceType() == ERHIResourceType::TextureReference)
			Texture = static_cast<FRHITextureReference*>(Texture)->GetReferencedTexture_RenderThread();
		if (!Texture) return {};
		const bool Storage = Usage == ERHITextureViewUsage::Storage;
		auto Request = Storage ? FRHIViewDesc::CreateTextureUAV() : FRHIViewDesc::CreateTextureSRV();
		auto Dimension = MakeDefaultTextureViewDesc(*Texture, Usage).Dimension;
		const bool Cube = Texture->GetDimension() == ETextureDimension::TextureCube
			|| Texture->GetDimension() == ETextureDimension::TextureCubeArray;
		if (Range.NumArrayLayers == 1 && (Storage || Cube) && Dimension != ERHITextureViewDimension::Texture3D)
			Dimension = ERHITextureViewDimension::Texture2D;
		else if (Cube && (Range.FirstArrayLayer % TextureCubeFaceCount || Range.NumArrayLayers % TextureCubeFaceCount))
			Dimension = ERHITextureViewDimension::Texture2DArray;
		const uint32 Scale = Dimension == ERHITextureViewDimension::TextureCube
			|| Dimension == ERHITextureViewDimension::TextureCubeArray ? TextureCubeFaceCount : 1;
		Request.SetDimension(Dimension).SetPlane(Range.Aspects).SetMipRange(Range.FirstMip, Range.NumMips)
			.SetArrayRange(Range.FirstArrayLayer / Scale, Range.NumArrayLayers / Scale);
		return Cache.GetOrCreateShaderView(Commands, Texture, Request);
	}

	namespace
	{
		auto ResolveTransition(const FRDGBufferTransition& Transition, const FGraphResource& Backing) -> FRHITransitionInfo
		{
			return {Backing.Buffer.GetReference(), Transition.ExpectedBefore,
				Transition.RequiredAfter};
		}

		auto ResolveTransition(const FRDGTextureTransition& Transition, const FGraphResource& Backing) -> FRHITransitionInfo
		{
			return {Backing.Texture.GetReference(), Transition.Range, Transition.ExpectedBefore,
				Transition.RequiredAfter, Transition.bDiscardContents};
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

	auto FGraphUniformBuffer::CreateRHI(FRHICommandListBase& Commands) -> void
	{
		const auto& Layout = *Parameters.GetLayout().Uniform;
		const auto* Data = static_cast<const std::byte*>(Parameters.GetContents());
		FByteView Constants;
		if (Layout.RHI.ConstantBufferSize) Constants = FByteView(Data + Layout.ConstantsOffset, Layout.RHI.ConstantBufferSize);
		std::vector<FRHIResource*> References;
		References.reserve(Layout.ResourceOffsets.size());
		for (size_t Index = 0; Index < Layout.ResourceOffsets.size(); ++Index)
		{
			const auto* Address = Data + Layout.ResourceOffsets[Index];
			const auto Type = Layout.RHI.Resources[Index].Type;
			if (Type == ERHIBindingType::Sampler)
				References.push_back(*reinterpret_cast<FRHISampler* const*>(Address));
			else if (Type == ERHIBindingType::Texture)
			{
				const auto View = *reinterpret_cast<const FRDGTextureSRVRef*>(Address);
				auto* Texture = View ? View->ViewRHI : nullptr;
				require(!View || Texture);
				References.push_back(Texture);
			}
			else
			{
				const auto View = *reinterpret_cast<const FRDGBufferSRVRef*>(Address);
				auto* Buffer = View ? View->ViewRHI : nullptr;
				require(!View || Buffer);
				References.push_back(Buffer);
			}
		}
		Native = Commands.CreateUniformBuffer(Layout.RHI, ERHIBufferLifetimeUsage::SingleFrame, Constants, References);
		require(Native);
	}

	// Physical preparation lives only for this execution. The compiled plan stays logical.
	struct FRDGBuilder::FExecutionContext final
	{
		struct FEvents
		{
			std::vector<FRHITransientAliasingBarrier> Aliases;
#if ENABLE_RHI_VALIDATION
			std::vector<std::pair<FRHIResource*, RHIValidation::EPoolEvent>> Pool;
#endif
			void Record(FRHIComputeCommandList& Commands) const
			{
#if ENABLE_RHI_VALIDATION
				for (const auto& [Resource, Event] : Pool) Commands.ValidatePoolEvent(Resource, Event);
#endif
				for (const auto& Barrier : Aliases) Commands.AliasingBarrier(Barrier);
			}
		};
		FTransitionHandles Transitions;
		FEvents Preamble, Epilogue;
		std::vector<FEvents> Before, After;
	};

	auto FQueuePolicy::Pipeline(ERDGQueueAssignment Queue) const -> ERHIPipeline
	{
		return RDGLogicalPipeline(Resolve(Queue));
	}

	auto FRDGBuilder::Execute(FRHICommandListImmediate& CommandList,
		Durin::FRDGResourceAllocator* Allocator) noexcept -> void try
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("RDG.Execute");
		RequireBuilding();
		State->Lifecycle = ERDGBuilderState::Compiling;
		std::vector<FRDGAllocation> Allocations;
		const auto CompiledGraph = Compile(Allocator, Allocations);
		requiref(CompiledGraph, "RDG compilation failed: {}", CompiledGraph.error());
		State->Lifecycle = ERDGBuilderState::Preparing;
		std::optional<FScopedMicrosecondTimer> ExecuteTimer;
		if (Diagnostics || State->bMeasureTime) ExecuteTimer.emplace(State->ExecuteMicroseconds);
		FExecutionContext Context;
		const auto Borrow = PrepareResources(CommandList, Allocator, std::move(Allocations), Context);
		State->Lifecycle = ERDGBuilderState::Recording;
		RecordPasses(CommandList, Context);
		PublishExtractions();
		for (auto& View : State->Views) View.Binding = nullptr;
		State->Views.clear();
		for (auto& Resource : State->Resources)
		{
			if (Resource.GraphTexture) Resource.GraphTexture->ResourceRHI = nullptr;
			else Resource.GraphBuffer->ResourceRHI = nullptr;
			if (Resource.bExternal) continue;
			Resource.ViewCache.reset();
			Resource.Texture = nullptr;
			Resource.Buffer = nullptr;
		}
		State->Lifecycle = ERDGBuilderState::Recorded;
	}
	catch (const std::exception& Error)
	{
		requiref(false, "RDG execution threw: {}", Error.what());
	}

	auto FRDGBuilder::PrepareResources(FRHICommandListImmediate& CommandList, FRDGResourceAllocator* Allocator,
		std::vector<FRDGAllocation> Allocations, FExecutionContext& Context) -> std::unique_ptr<FRDGAllocationScope>
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("RDG.PrepareResources");
		const auto& Compiled = *State->Compiled;
		Context.Before.resize(Compiled.Passes.size());
		Context.After.resize(Compiled.Passes.size());
		std::unique_ptr<FRDGAllocationScope> Borrow;
		if (!Allocations.empty()) Borrow = Allocator->AllocateResources(Allocations);
		const auto Physical = [](const FGraphResource& Resource) -> FRHIResource* {
			if (Resource.Texture) return Resource.Texture.GetReference();
			return Resource.Buffer.GetReference();
		};
		for (uint32 Index = 0; Index < Allocations.size(); ++Index)
		{
			auto& Allocation = Allocations[Index];
			const auto& Request = Allocation.Request;
			auto& Resource = State->Resources[Request.ResourceId];
			if (Request.Kind == ERDGResourceKind::Texture)
			{
				Resource.Texture = std::move(Allocation.Texture);
				Resource.ViewCache = std::move(Allocation.TextureViews);
				requiref(Resource.Texture, "Missing RDG backing for {}.", Resource.Name);
				requiref(TextureBackingIsCompatible(DescribeTexture(*Resource.Texture), Request.TextureDesc),
					"Incompatible RDG texture backing for {}.", Resource.Name);
			}
			else
			{
				Resource.Buffer = std::move(Allocation.Buffer);
				requiref(Resource.Buffer, "Missing RDG backing for {}.", Resource.Name);
				requiref(!Allocation.bAsync || Resource.Buffer->SupportsQueueHandoffs(),
					"Async RDG allocator returned a queue-restricted buffer for {}.", Resource.Name);
				requiref(BufferBackingIsCompatible(Resource.Buffer->GetDesc(), Request.BufferDesc),
					"Incompatible RDG buffer backing for {}.", Resource.Name);
			}
			if (Diagnostics)
			{
				auto& Capture = Diagnostics->Resources[Request.ResourceId];
				Capture.AllocationDisposition = Allocation.AllocationDisposition;
				Capture.PhysicalAllocationId = Allocation.PhysicalAllocationId;
			}

			auto& Begin = Allocation.Begin ? Context.Before[Allocation.Begin - 1] : Context.Preamble;
			auto& End = Allocation.End == UINT32_MAX ? Context.Epilogue : Context.After[Allocation.End - 1];
			auto* Native = Physical(Resource);
			if (Allocation.IsTransient())
			{
				FRHIResource* Previous = nullptr;
				if (Allocation.Previous != UINT32_MAX)
				{
					require(Allocation.Previous < Index);
					const auto& Prior = Allocations[Allocation.Previous];
					Previous = Physical(State->Resources[Prior.Request.ResourceId]);
					requiref(Prior.IsTransient() && Prior.End < Allocation.Begin && Previous && Previous != Native
						&& Prior.PhysicalAllocationId && Prior.PhysicalAllocationId == Allocation.PhysicalAllocationId,
						"Invalid RDG alias backing for {}.", Resource.Name);
				}
				Begin.Aliases.push_back({Previous, Native});
				if (Allocation.Type == ERDGAllocationType::AliasTail) End.Aliases.push_back({Native, nullptr});
			}
#if ENABLE_RHI_VALIDATION
			else if (Allocation.Type == ERDGAllocationType::Pooled)
			{
				using RHIValidation::EPoolEvent;
				Begin.Pool.emplace_back(Native, Request.bExtracted ? EPoolEvent::Export : EPoolEvent::Acquire);
				if (!Request.bExtracted) End.Pool.emplace_back(Native, EPoolEvent::Return);
			}
#endif
		}

		for (auto& Resource : State->Resources)
		{
			if (Resource.GraphTexture) Resource.GraphTexture->ResourceRHI = Resource.Texture.GetReference();
			else Resource.GraphBuffer->ResourceRHI = Resource.Buffer.GetReference();
		}

		// Prepare only views referenced by retained passes. A texture reference
		// can legitimately resolve to null, so deduplicate by declaration.
		for (uint32 Index = 0; Index < Compiled.Passes.size(); ++Index)
		{
			const auto& Pass = Compiled.GetPass(Index);
			for (const auto* View : Pass.TextureViews)
			{
				auto& Prepared = State->Views[View->Index];
				if (Prepared.bPrepared) continue;
				auto& Resource = State->Resources[View->Texture->Index];
				if (!Resource.ViewCache) Resource.ViewCache = std::make_shared<FRHITextureViewCache>();
				Prepared.Bind(GetOrCreateShaderTextureView(CommandList, *Resource.ViewCache,
					Resource.Texture, View->Range, View->Usage));
			}
			for (const auto* View : Pass.BufferViews)
			{
				auto& Prepared = State->Views[View->Index];
				if (Prepared.bPrepared) continue;
				const auto& Buffer = State->Resources[View->GetBuffer()->Index].Buffer;
				const auto Range = View->GetRange();
				Prepared.Bind(CreateShaderBufferView(CommandList, Buffer.GetReference(), View->GetBindingType(),
					static_cast<uint32>(Range.Offset), static_cast<uint32>(Range.Size), View->Format));
				require(Prepared.Binding);
			}
			for (auto* Uniform : Pass.UniformBuffers)
				if (!Uniform->Native) Uniform->CreateRHI(CommandList);
		}

		const auto& Plan = Compiled.ExecutionPlan;
		const auto& Queues = Compiled.Queues;
		Context.Transitions.Handles.reserve(Plan.Transitions.size());
		for (const auto& Batch : Plan.Transitions)
		{
			const bool bExecutionOnly = Batch.Barriers.IsEmpty();
			const auto Pipeline = [&](FRDGSubmissionId Id) {
				const auto Queue = Plan.QueueOf(Id);
				return bExecutionOnly ? RDGLogicalPipeline(Queue) : Queues.Pipeline(Queue);
			};
			FRHITransitionDesc Desc{Pipeline(Batch.Begin), Pipeline(Batch.End)};
			Desc.bAllowAsyncCompute = Queues.IsAsync();
			Desc.Infos.reserve(Batch.Barriers.Num());
			Batch.Barriers.ForEach([&](const auto& Barrier) {
				Desc.Infos.push_back(ResolveTransition(Barrier, State->Resources[Barrier.ResourceId]));
			});
			auto Transition = GDynamicRHI->RHICreateTransition(std::move(Desc));
			requiref(Transition, "RDG transition creation failed.");
			Context.Transitions.Handles.push_back(std::move(Transition));
		}
		return Borrow;
	}

	// The scope outlives every writer, including during partial launch or cancellation.
	struct FRecordingTasks final
	{
		std::vector<Tasks::FTask> Writers;

		void Join()
		{
			for (const auto& Writer : Writers)
				if (Writer.IsValid() && !Writer.IsCompleted()) WaitForRenderTask(Writer);
			Writers.clear();
		}
		~FRecordingTasks() { Join(); }
	};

	auto FRDGDispatchPassBuilder::Record(FRHICommandList& Parent, const FRHIRenderPassInfo& Info, FName Name) -> void
	{
		if (Ranges.size() < 2 || !IsTaskSchedulerRunning() || !GetTaskSchedulerWorkerCount()
			|| !GDynamicRHI || !GDynamicRHI->RHISupportsParallelRenderPasses())
		{
			for (const auto& Task : Prerequisites) WaitForRenderTask(Task);
			Parent.BeginRenderPass(Info, Name);
			for (auto& Range : Ranges) Range(Parent);
			Parent.EndRenderPass();
		}
		else
		{
			const auto Pass = std::make_shared<FRHIParallelRenderPassInfo>(Info, Name);
			FRHICommandList::FChildren Children;
			Children.reserve(Ranges.size());
			FRecordingTasks ChildrenInFlight;
			ChildrenInFlight.Writers.reserve(Ranges.size());
			for (auto& Range : Ranges)
			{
				auto& Child = *Children.emplace_back(std::make_unique<FRHISubCommandList>(Pass));
				DURIN_RENDER_TRACE(RDGPasses, RenderTracing::LinkChild(Parent, Child));
				Child.SetStaticUniformBuffers(Parent.GetStaticUniformBuffers());
				ChildrenInFlight.Writers.push_back(Tasks::Launch("RDG.RecordRange",
					[Writer = Child.AcquireWriter(), Record = std::move(Range)
#if DO_CHECK
						, Declaration = &FRDGRecordingScope::GetPass()
#endif
					]() mutable {
#if DO_CHECK
						const FRDGRecordingScope Scope(*Declaration);
#endif
						auto& List = Writer.Get();
						if (Record(List)) List.FinishRecording();
					}, Prerequisites));
			}
			ChildrenInFlight.Join();
			const bool Complete = std::ranges::all_of(Children, [](const auto& Child) { return Child->IsFinished(); });
			if (!Complete) Children.clear();
			Parent.InsertParallelRenderPass(Pass, std::move(Children));
		}
	}

	auto FRDGBuilder::FState::ResolveRasterPassInfo(uint32 Index) const -> FRHIRenderPassInfo
	{
		const auto& Declaration = Compiled->GetPass(Index);
		FRHIRenderPassInfo Info;
		auto& Layout = Info.RenderTargetLayout;
		const auto& Slots = *Declaration.GetParameters().GetRenderTargets();
		for (const auto& [Attachment, Extra] : GetRasterAttachments(Declaration))
		{
			FRDGAttachmentView View{
				.Texture = Resources[Attachment.ResourceIndex].Texture.GetReference(),
				.Range = Attachment.TextureRange, .LoadAction = Attachment.LoadAction,
				.StoreAction = Attachment.StoreAction, .Access = Attachment.Access};
			if (Extra.IsValid())
			{
				if (Extra.Access == ERHIAccess::ColorAttachmentReadWrite)
				{
					View.ResolveTexture = Resources[Extra.ResourceIndex].Texture.GetReference();
					View.ResolveRange = Extra.TextureRange;
				}
				else
				{
					View.Range.Aspects |= ERHITextureAspect::Stencil;
					View.StencilLoadAction = Extra.LoadAction;
					View.StencilStoreAction = Extra.StoreAction;
				}
			}
			const auto Binding = MakeRDGNativeAttachmentBinding(View);
			if (Attachment.Access == ERHIAccess::ColorAttachmentReadWrite)
			{
				Info.ColorClearValues[Attachment.ColorSlot] = Slots.Output[Attachment.ColorSlot].ClearValue;
				Layout.NumColorRenderTargets = Attachment.ColorSlot + 1;
				Layout.ColorAttachments[Attachment.ColorSlot] = Binding.GetColorLayout();
				Binding.BindColor(Info, Attachment.ColorSlot);
			}
			else
			{
				Info.DepthStencilClearValue = Slots.DepthStencil.ClearValue;
				Layout.bHasDepthStencil = true;
				Layout.DepthStencilAttachment = Binding.Layout;
				Layout.DepthStencilAccess = Binding.Access;
				Binding.BindDepthStencil(Info);
			}
		}
		return Info;
	}

	auto FRDGBuilder::FState::BeginRasterPass(FRHICommandList& Commands, uint32 Index) const -> void
	{
		Commands.BeginRenderPass(ResolveRasterPassInfo(Index), FName(Compiled->Passes[Index].Name));
	}

	auto FRDGBuilder::RecordPasses(FRHICommandListImmediate& CommandList,
		FExecutionContext& Context) -> void
	{
#if !DURIN_BUILD_SHIPPING
		uint64 Graph = 0;
		DURIN_RENDER_TRACE(RDGPasses, Graph = RenderTracing::NewId(); RenderTracing::BeginGraph(Graph));
#endif
		auto RecordBarriers = [Storage = State.get()
#if !DURIN_BUILD_SHIPPING
			, Graph, bCapture = IsCaptureEnabled()
#endif
		](FRHIComputeCommandList& Commands, uint32 Index) {
			const bool Epilogue = Index == Storage->Compiled->Passes.size();
			const auto& Logical = Epilogue ? Storage->Compiled->FinalBarriers : Storage->Compiled->Passes[Index].Barriers;
			auto Emit = [&](const auto& Entries) {
				TInlineArray<FRHITransitionInfo, 4> Scratch;
				for (const auto& Entry : Entries)
					Scratch.Push(ResolveTransition(Entry, Storage->Resources[Entry.ResourceId]));
				const auto Batch = Scratch.View();
				if (Batch.empty()) return;
				Commands.TransitionInternal(Batch);
				DURIN_RENDER_TRACE(RDGPasses, if (Batch.front().Texture && bCapture)
					RenderTracing::TextureBatch(Graph, Index, Commands, Batch.size()));
			};
			Emit(Logical.GetBufferTransitions());
			Emit(Logical.GetTextureTransitions());
		};
		auto RecordOwnedPassCommands = [Storage = State.get(), RecordBarriers
#if !DURIN_BUILD_SHIPPING
			, Graph
#endif
		](uint32 PassIndex, FRHICommandList& PassCommands) {
			const auto& Pass = Storage->Compiled->Passes[PassIndex];
			DURIN_RENDER_TRACE(RDGPasses, RenderTracing::BeginPass(Graph, PassIndex, PassCommands, Pass.Name));
			const auto& Body = Storage->Compiled->GetPass(PassIndex);
			Body.ApplyStaticUniformBuffers(PassCommands);
#if DO_CHECK
			const FRDGRecordingScope Scope(Body);
#endif
			PassCommands.SwitchPipeline(Storage->Compiled->Queues.Pipeline(Body.RequestedQueue));
			const FRHIBreadcrumbScope Breadcrumb(PassCommands, Body.Event, Body.TimingQuery);
			if (Pass.bRaster) RecordBarriers(PassCommands, PassIndex);
			if (Body.Recorder.Dispatch)
			{
				FRDGDispatchPassBuilder Builder;
				Body.Recorder.Dispatch(Body.Recorder.Callback, Builder, Body.GetParameters().GetContents());
				Builder.Record(PassCommands, Storage->ResolveRasterPassInfo(PassIndex), FName(Pass.Name));
			}
			else
			{
				if (Pass.bRaster) Storage->BeginRasterPass(PassCommands, PassIndex);
				Body.Execute(PassCommands);
				if (Pass.bRaster) PassCommands.EndRenderPass();
			}
			DURIN_RENDER_TRACE(RDGPasses, RenderTracing::EndPass(Graph, PassIndex));
		};
		struct FCloseRaster final
		{
			FRHICommandListImmediate& Commands;
			bool bOpen = false;
			~FCloseRaster() { if (bOpen) Commands.EndRenderPass(); }
		};
		// A whole-view timing query must keep its commands on the opening list.
		const bool bRecordInline = !CommandList.CanDispatchToRHIThread();
		// When writers saturate the pool the producer records the next list itself.
		// Never park the producer behind an unrelated recording to reuse a slot.
		const auto MaxWriters = !bRecordInline && IsTaskSchedulerRunning() ? GetTaskSchedulerWorkerCount() : 0u;
		std::deque<FRHICommandList::FOwner> Queued;
		FRecordingTasks Owned;
		uint32 ScheduledEnd = 0;
		// All bindings are immutable before the first writer starts.
		auto LaunchReady = [&](uint32 Index) {
			if (!MaxWriters) return;
			if (Owned.Writers.size() == MaxWriters)
				std::erase_if(Owned.Writers, [](const auto& Writer) { return Writer.IsCompleted(); });
			ScheduledEnd = std::max(Index, ScheduledEnd);
			while (ScheduledEnd < State->Compiled->Passes.size() && Owned.Writers.size() < MaxWriters
				&& Queued.size() < MaxWriters)
			{
				const auto& Pass = State->Compiled->GetPass(ScheduledEnd);
				if (!Pass.RecordsOwnedList() || (Pass.BufferTransfer && Pass.BufferTransfer->Payload)) break;
				const uint32 Next = ScheduledEnd++;
				auto [Owner, Writer] = FRHICommandList::CreateRecording();
				auto& Task = Owned.Writers.emplace_back();
				Task = Tasks::Launch("RDG.RecordPass",
					[RecordOwnedPassCommands, Next, Writer = std::move(Writer)]() mutable {
						auto& List = Writer.Get();
						RecordOwnedPassCommands(Next, List);
						List.FinishRecording();
					});
				Queued.push_back(std::move(Owner));
			}
		};
		const auto& Queues = State->Compiled->Queues;
		const auto& Plan = State->Compiled->ExecutionPlan;
		if (Queues.IsAsync() && !Plan.Preamble.EpilogueBegins.empty())
		{
			CommandList.SwitchPipeline(ERHIPipeline::Graphics);
			CommandList.BeginGPUSubmission({.Queue = *Queues.Graphics});
			Context.Preamble.Record(CommandList);
			Context.Transitions.RecordEpilogue(CommandList, Plan.Preamble);
			CommandList.EndGPUSubmission();
		}
		const bool bDispatchWhileRecording = Queues.Graphics.has_value() && CommandList.IsRHIThreadEnabled();
		constexpr uint32 MaxBatchesPerDispatch = 8;
		uint32 BatchesSinceDispatch = 0;
		bool bDispatchedFirstBatch = false;
		bool bQueuedLists = false;
		auto DispatchCompletedBatch = [&](const auto& Batch) {
			if (!bDispatchWhileRecording) return;
			++BatchesSinceDispatch;
			const auto Next = Batch.Id.Index + 1;
			const auto& Batches = Plan.Batches;
			// Publish owned lists before recording the next workload. A trailing
			// epilogue alone offers no overlap unless it must first finish recording.
			const bool bFinal = Next == Batches.size();
			const bool bEarly = bQueuedLists && !bFinal &&
				(Batches[Next].Type != ERDGSubmissionBatchType::Epilogue || !Owned.Writers.empty());
			const char* Reason = !bDispatchedFirstBatch ? "first" :
				bFinal ? "final" : bEarly ? "lists" : BatchesSinceDispatch >= MaxBatchesPerDispatch ? "limit" : nullptr;
			if (!Reason || !CommandList.CanDispatchToRHIThread()) return;
			DURIN_PROFILE_CPU_ZONE_NAMED("RDG.DispatchRecordedBatches");
			DURIN_PROFILE_CPU_ZONE_TEXT(std::format("reason={} batch={} batches={} final={}",
				Reason, Batch.Id.Index, BatchesSinceDispatch, bFinal));
			CommandList.DispatchToRHIThread();
			BatchesSinceDispatch = 0;
			bDispatchedFirstBatch = true;
			bQueuedLists = false;
		};
		for (const auto& Batch : Plan.Batches)
		{
			DURIN_PROFILE_CPU_ZONE_NAMED("RDG.RecordBatch");
			if (Batch.Type == ERDGSubmissionBatchType::Ordinary) LaunchReady(Batch.FirstPass);
			if (Queues.Graphics.has_value())
				CommandList.BeginGPUSubmission({.Queue = Queues.PhysicalQueue(Batch.Queue)});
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
			} CloseSubmission{CommandList, Queues.Graphics.has_value()};
			// Ownership and split ends stay ahead of ordinary pass prologues.
			CommandList.SwitchPipeline(Queues.Pipeline(Batch.Queue));
			FCloseRaster Raster{CommandList};
			Context.Transitions.RecordPrologue(CommandList, Batch.Schedule);
			switch (Batch.Type)
			{
			case ERDGSubmissionBatchType::Epilogue:
				RecordBarriers(CommandList, Batch.FirstPass);
				Context.Epilogue.Record(CommandList);
				break;
			case ERDGSubmissionBatchType::Upload:
			{
				DURIN_PROFILE_CPU_ZONE_NAMED("RDG.RecordUploadBatch");
				std::optional<FRHICommandList> OwnedUploads;
				FRHICommandList& Uploads = bRecordInline ? static_cast<FRHICommandList&>(CommandList) : OwnedUploads.emplace();
				Uploads.SwitchPipeline(ERHIPipeline::Graphics);
				const uint32 End = Batch.FirstPass + Batch.NumPasses;
				for (uint32 UploadIndex = Batch.FirstPass; UploadIndex < End; ++UploadIndex)
				{
					const auto& Body = State->Compiled->GetPass(UploadIndex);
					const auto& Pass = State->Compiled->Passes[UploadIndex];
					DURIN_PROFILE_CPU_ZONE_NAMED("RDG.RecordPass");
					DURIN_PROFILE_CPU_ZONE_TEXT(std::string_view(Pass.Name).substr(0, 128));
					// Keep barriers between uploads, including overlapping writes.
					Context.Before[UploadIndex].Record(Uploads);
					RecordBarriers(Uploads, UploadIndex);
					Body.ApplyStaticUniformBuffers(Uploads);
#if DO_CHECK
					const FRDGRecordingScope Scope(Body);
#endif
					DURIN_RENDER_TRACE(RDGPasses, RenderTracing::BeginPass(Graph, UploadIndex, Uploads, Pass.Name));
					const FRHIBreadcrumbScope Breadcrumb(Uploads, Body.Event, Body.TimingQuery);
					Body.Execute(Uploads);
					DURIN_RENDER_TRACE(RDGPasses, RenderTracing::EndPass(Graph, UploadIndex));
					Context.After[UploadIndex].Record(Uploads);
				}
				if (OwnedUploads)
				{
					OwnedUploads->FinishRecording();
					CommandList.QueueCommandList(std::move(*OwnedUploads));
					bQueuedLists = true;
				}
				break;
			}
			case ERDGSubmissionBatchType::Ordinary:
				for (uint32 Index = Batch.FirstPass; Index < Batch.FirstPass + Batch.NumPasses; ++Index)
				{
					if (Index != Batch.FirstPass) LaunchReady(Index);
					DURIN_PROFILE_CPU_ZONE_NAMED("RDG.RecordPass");
					const auto& Pass = State->Compiled->Passes[Index];
					DURIN_PROFILE_CPU_ZONE_TEXT(std::string_view(Pass.Name).substr(0, 128));
					const auto& Declaration = State->Compiled->GetPass(Index);
					Context.Before[Index].Record(CommandList);
					if (!Pass.bRaster || !Declaration.RecordsOwnedList()) RecordBarriers(CommandList, Index);
					if (!Queued.empty())
					{
						CommandList.QueueCommandList(std::move(Queued.front()));
						Queued.pop_front();
						bQueuedLists = true;
					}
					else if (Declaration.RecordsOwnedList())
					{
						if (bRecordInline) RecordOwnedPassCommands(Index, CommandList);
						else
						{
							FRHICommandList List;
							RecordOwnedPassCommands(Index, List);
							List.FinishRecording();
							CommandList.QueueCommandList(std::move(List));
							bQueuedLists = true;
						}
					}
					else
					{
						DURIN_RENDER_TRACE(RDGPasses, RenderTracing::BeginPass(Graph, Index, CommandList, Pass.Name));
						Declaration.ApplyStaticUniformBuffers(CommandList);
#if DO_CHECK
						const FRDGRecordingScope Scope(Declaration);
#endif
						const FRHIBreadcrumbScope Breadcrumb(CommandList, Declaration.Event, Declaration.TimingQuery);
						if (Pass.bRasterBegin)
						{
							State->BeginRasterPass(CommandList, Index);
							Raster.bOpen = true;
						}
						Declaration.Execute(CommandList);
						DURIN_RENDER_TRACE(RDGPasses, RenderTracing::EndPass(Graph, Index));
						if (Pass.bRasterEnd)
						{
							CommandList.EndRenderPass();
							Raster.bOpen = false;
						}
					}
					Context.After[Index].Record(CommandList);
				}
				break;
			}
			Context.Transitions.RecordEpilogue(CommandList, Batch.Schedule);
			CloseSubmission.Close();
			DispatchCompletedBatch(Batch);
		}
		// The recorded command takes references before the allocator can drop them.
		std::vector<FRHITrackedAccessInfo> FinalAccess;
		for (uint32 Id = 0; Id < State->Compiled->Resources.size(); ++Id)
		{
			const auto& Logical = State->Compiled->Resources[Id];
			if (Logical.FinalAccess == ERHIAccess::None || !Logical.IsLive(State->Compiled->ResourceLifetimes[Id])) continue;
			FRHIViewableResource* Resource = Logical.Texture
				? static_cast<FRHIViewableResource*>(Logical.Texture.GetReference()) : Logical.Buffer.GetReference();
			FinalAccess.emplace_back(Resource, Logical.FinalAccess, ERHIPipeline::Graphics);
		}
		if (!FinalAccess.empty())
		{
			CommandList.SwitchPipeline(ERHIPipeline::Graphics);
			CommandList.SetTrackedAccess(FinalAccess);
		}
		CommandList.SetStaticUniformBuffers({});
	}

	auto FRDGBuilder::PublishExtractions() -> void
	{
		for (const auto& [Id, Destination] : State->ExtractedTextures)
			*Destination = State->Resources[Id].Texture;
		for (const auto& [Id, Destination] : State->ExtractedBuffers)
			*Destination = State->Resources[Id].Buffer;
	}

	auto FRDGPass::ApplyStaticUniformBuffers(FRHIComputeCommandList& Target) const -> void
	{
		FRHIStaticUniformBuffers Bindings;
		for (const auto* Uniform : UniformBuffers)
			Bindings.Add(*Uniform->Native.GetReference());
		Target.SetStaticUniformBuffers(Bindings);
	}
}
