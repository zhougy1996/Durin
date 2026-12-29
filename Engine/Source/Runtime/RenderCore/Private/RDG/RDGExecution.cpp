#include "RenderTracing.h"
#include "RDGBuilderInternal.h"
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
		auto ResolveTransition(const FRDGBufferTransition& Transition, const FRDGResourceBacking& Backing) -> FRHITransitionInfo
		{
			return {Backing.Buffer.GetReference(), Transition.ExpectedBefore,
				Transition.RequiredAfter};
		}

		auto ResolveTransition(const FRDGTextureTransition& Transition, const FRDGResourceBacking& Backing) -> FRHITransitionInfo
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

	auto FGraphUniformBuffer::CreateRHI(FRHICommandListBase& Commands, const FRDGPassResources& Resources) -> void
	{
		const auto& Layout = *Parameters.GetMetadata()->UniformLayout;
		const auto* Data = static_cast<const std::byte*>(Parameters.GetContents());
		FByteView Constants;
		if (Layout.Constants) Constants = FByteView(Data + Layout.Constants->Offset, Layout.RHI.ConstantBufferSize);
		std::vector<FRHIResource*> References;
		References.reserve(Layout.Resources.size());
		for (const auto* Member : Layout.Resources)
		{
			const auto* Address = Data + Member->Offset;
			if (Member->Kind == ERDGParameterMemberKind::Sampler)
				References.push_back(*reinterpret_cast<FRHISampler* const*>(Address));
			else if (Member->Kind == ERDGParameterMemberKind::TextureSRV)
			{
				const auto View = *reinterpret_cast<const FRDGTextureSRVRef*>(Address);
				auto* Texture = View ? Resources.GetDeclaredTextureView(View) : nullptr;
				require(!View || Texture);
				References.push_back(Texture);
			}
			else
			{
				const auto View = *reinterpret_cast<const FRDGBufferSRVRef*>(Address);
				auto* Buffer = View ? Resources.GetDeclaredBufferView(View) : nullptr;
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
		Durin::FRDGResourceAllocator* Allocator = nullptr;
		// Exception cleanup must not return a pool slot twice, even if Release threw.
		std::vector<bool> Returned;
		std::vector<bool> Transient;
		std::shared_ptr<FRDGAllocationRetirement> Retirement;
		using FTransitions = std::vector<std::shared_ptr<FRHITransition>>;
		FResourceTransitions Resources;
		FTransitions Begins;
		std::vector<FTransitions> Ends;

		auto PrepareHandoffs(FRDGBuilder& Builder, const FRDGSubmissionBatch* Producer) -> void;
	};

	auto FQueuePolicy::Pipeline(ERDGQueueAssignment Queue) const -> ERHIPipeline
	{
		return RDGLogicalPipeline(Resolve(Queue));
	}

	bool FQueuePolicy::UsesResourceBatch(const FRDGResourceTransitionBatch& Batch) const
	{
		return (IsAsync() && Batch.Begins.Pipelines() != Batch.Ends.Pipelines())
			|| (bSplitBarriers && Batch.bAllowLocalSplit);
	}

	auto FRDGBuilder::Execute(FRHICommandListImmediate& CommandList,
		Durin::FRDGResourceAllocator* Allocator) noexcept -> void try
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("RDG.Execute");
		RequireBuilding();
		State->Lifecycle = ERDGBuilderState::Compiling;
		const auto CompiledGraph = Compile(Allocator);
		requiref(CompiledGraph, "RDG compilation failed: {}", CompiledGraph.error());
		State->Lifecycle = ERDGBuilderState::Preparing;
		Record(CommandList, Allocator);
		State->Lifecycle = ERDGBuilderState::Recorded;
	}
	catch (const std::exception& Error)
	{
		requiref(false, "RDG execution threw: {}", Error.what());
	}

	auto FRDGBuilder::Record(
		FRHICommandListImmediate& CommandList, Durin::FRDGResourceAllocator* Allocator) -> void
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("RDG.Record");
		std::optional<FScopedMicrosecondTimer> ExecuteTimer;
		if (Diagnostics || State->bMeasureTime) ExecuteTimer.emplace(State->Execution.Microseconds);
		FExecutionContext Context;
		PrepareExecution(Context, Allocator);
		State->Lifecycle = ERDGBuilderState::Recording;
		try
		{
			RecordPasses(CommandList, Context);
			PublishExtractions(Context);
			State->Execution.Backings.clear();
		}
		catch (...)
		{
			for (const auto& Request : State->Compiled->AllocationRequests)
			{
				const auto& Backing = State->Execution.Backings[Request.ResourceId];
				if (!Context.Returned[Request.ResourceId] && (Backing.Texture || Backing.Buffer))
					ReleaseResource(Context, Request.ResourceId);
			}
			throw;
		}
	}

	auto FRDGBuilder::AcquireResource(FExecutionContext& Context, uint32 Id) -> void
	{
		auto HasBacking = [&](uint32 Index) {
			const auto& Backing = State->Execution.Backings[Index];
			return Backing.Texture || Backing.Buffer;
		};
		if (HasBacking(Id)) return;
		// A graphics preamble can touch an alias before its predecessor's first pass.
		std::vector<uint32> Ancestors;
		auto RequestFor = [&](uint32 ResourceId) -> const FRDGAllocationRequest& {
			return State->Compiled->AllocationRequests[State->Compiled->AllocationRequestIndices[ResourceId]];
		};
		uint32 Source = State->Compiled->ResourceLifetimes[Id].AliasSourceId;
		while (Source != UINT32_MAX && !HasBacking(Source))
		{
			Ancestors.push_back(Source);
			Source = State->Compiled->ResourceLifetimes[Source].AliasSourceId;
		}
		for (auto It = Ancestors.rbegin(); It != Ancestors.rend(); ++It) AcquireBacking(Context, RequestFor(*It));
		AcquireBacking(Context, RequestFor(Id));
	}

	auto FRDGBuilder::AcquireBacking(FExecutionContext& Context, const FRDGAllocationRequest& Request) -> void
	{
		const auto Id = Request.ResourceId;
		auto& Resource = State->Execution.Backings[Id];
		const auto& Lifetime = State->Compiled->ResourceLifetimes[Id];
		const auto& Queues = State->Compiled->Queues;
		const bool bRoot = Lifetime.AliasSourceId == UINT32_MAX && Lifetime.AliasConsumerPass != UINT32_MAX;
		const auto* Source = Lifetime.AliasSourceId != UINT32_MAX && Context.Transient[Lifetime.AliasSourceId]
			? &State->Execution.Backings[Lifetime.AliasSourceId] : nullptr;
		if ((Queues.IsAsync() || (Queues.Graphics && bRoot)) && !Context.Retirement)
			Context.Retirement = std::make_shared<FRDGAllocationRetirement>();

		// A declined root keeps all its successors on the ordinary path.
		if (bRoot || Source)
		{
			Context.Transient[Id] = Context.Allocator->TryAcquireTransient(Request, Source, Context.Retirement, Resource);
			requiref(!Source || Context.Transient[Id], "RDG allocator declined an accepted transient allocation.");
		}
		if (!Context.Transient[Id])
			Context.Allocator->Acquire(Request, Queues.IsAsync() ? Context.Retirement : nullptr, Resource);
		if (Resource.AllocationDisposition.empty()) Resource.AllocationDisposition = "allocated";
		const auto& Name = State->Compiled->Resources[Id].Name;
		if (Source)
			requiref(Source->PhysicalAllocationId
				&& Source->PhysicalAllocationId == Resource.PhysicalAllocationId
				&& !(Resource.Texture && Source->Texture == Resource.Texture)
				&& !(Resource.Buffer && Source->Buffer == Resource.Buffer), "Invalid RDG alias backing for {}.", Name);
		if (Request.Kind == ERDGResourceKind::Texture)
		{
			requiref(Resource.Texture, "Missing RDG backing for {}.", Name);
			requiref(TextureBackingIsCompatible(DescribeTexture(*Resource.Texture), Request.TextureDesc),
				"Incompatible RDG texture backing for {}.", Name);
			if (!Resource.TextureViews) Resource.TextureViews = std::make_shared<FRHITextureViewCache>();
		}
		else
		{
			requiref(Resource.Buffer, "Missing RDG backing for {}.", Name);
			requiref(!State->Compiled->Queues.IsAsync() || Resource.Buffer->SupportsQueueHandoffs(),
				"Async RDG allocator returned a queue-restricted buffer for {}.", Name);
			requiref(BufferBackingIsCompatible(Resource.Buffer->GetDesc(), Request.BufferDesc),
				"Incompatible RDG buffer backing for {}.", Name);
		}
		if (Diagnostics)
		{
			auto& Capture = Diagnostics->Resources[Id];
			Capture.AllocationDisposition = Resource.AllocationDisposition;
			Capture.PhysicalAllocationId = Resource.PhysicalAllocationId;
			Capture.AliasSourceId = Source ? Lifetime.AliasSourceId : UINT32_MAX;
		}
	}

	auto FRDGBuilder::ReleaseResource(FExecutionContext& Context, uint32 Id) -> void
	{
		// The compiled last use orders pool reuse on the GPU timeline. CPU writers
		// may still resolve the original immutable backing through their pass scope.
		require(!Context.Returned[Id]);
		Context.Returned[Id] = true;
		Context.Allocator->Release(State->Compiled->AllocationRequests[State->Compiled->AllocationRequestIndices[Id]], State->Execution.Backings[Id]);
	}

	auto FRDGBuilder::PrepareExecution(FExecutionContext& Context, Durin::FRDGResourceAllocator* Allocator) -> void
	{
		Context.Allocator = Allocator;
		requiref(State->Compiled->AllocationRequests.empty() || Allocator, "RDG transient resources require an allocator.");
		auto& Backings = State->Execution.Backings;
		Backings.resize(State->Compiled->Resources.size());
		Context.Returned.resize(Backings.size());
		Context.Transient.resize(Backings.size());
		const auto& Queues = State->Compiled->Queues;
		for (const auto& [Physical, Index] : State->ExternalResources)
		{
			Backings[Index].Texture = State->Compiled->Resources[Index].Texture;
			Backings[Index].Buffer = State->Compiled->Resources[Index].Buffer;
			if (Backings[Index].Texture)
			{
				const auto& Cache = State->Resources[Index].ExternalViewCache;
				Backings[Index].TextureViews = Cache ? Cache : std::make_shared<FRHITextureViewCache>();
			}
		}
		// Adjacent recording tasks can span submissions. Freeze barrier ownership before launching
		// workers, but create native handoffs only when their producer resources are live.
		const auto& Plan = State->Compiled->ExecutionPlan;
		State->Execution.Lowered.resize(State->Compiled->Passes.size() + 1);
		auto Lower = [&](const FRDGResourceHandoff& Handoff) {
			const bool bEpilogue = Handoff.ConsumerPass == State->Compiled->Passes.size();
			const auto& Barriers = bEpilogue ? State->Compiled->FinalBarriers : State->Compiled->Passes[Handoff.ConsumerPass].Barriers;
			auto& Mask = State->Execution.Lowered[Handoff.ConsumerPass];
			auto& Bits = Handoff.bTexture ? Mask.Textures : Mask.Buffers;
			if (Bits.empty()) Bits.resize(Handoff.bTexture ? Barriers.GetTextureTransitions().size() : Barriers.GetBufferTransitions().size());
			Bits[Handoff.TransitionIndex] = true;
		};
		Context.Resources.Handles.resize(Plan.ResourceTransitions.size());
		for (const auto& Batch : Plan.ResourceTransitions)
			if (Queues.UsesResourceBatch(Batch))
				for (uint32 Index : Batch.HandoffIndices) Lower(Plan.Handoffs[Index]);
		Context.Ends.resize(Plan.Batches.size());
		if (Queues.Graphics.has_value()) State->Execution.SubmissionSyncPoints.resize(Plan.Batches.size());
	}

	auto FRDGBuilder::FExecutionContext::PrepareHandoffs(FRDGBuilder& Builder,
		const FRDGSubmissionBatch* Producer) -> void
	{
		const auto& Compiled = *Builder.State->Compiled;
		const auto& Plan = Compiled.ExecutionPlan;
		const auto& Queues = Compiled.Queues;
		Begins.clear();
		if (!Producer && !Queues.IsAsync()) return;
		auto Create = [&](const FRDGResourceTransitionBatch& Batch) -> std::shared_ptr<FRHITransition> {
			if (!Queues.UsesResourceBatch(Batch)) return {};
			FRHITransitionDesc Desc{ResolveRHIPipelines(Batch.Begins.Pipelines(), Queues.IsAsync()),
				ResolveRHIPipelines(Batch.Ends.Pipelines(), Queues.IsAsync())};
			Desc.Infos.reserve(Batch.HandoffIndices.size());
			for (uint32 Index : Batch.HandoffIndices)
			{
				const auto& Handoff = Plan.Handoffs[Index];
				Builder.AcquireResource(*this, Handoff.ResourceId);
				const auto& Backing = Builder.State->Execution.Backings[Handoff.ResourceId];
				const auto& Barriers = Handoff.ConsumerPass == Compiled.Passes.size()
					? Compiled.FinalBarriers : Compiled.Passes[Handoff.ConsumerPass].Barriers;
				Desc.Infos.push_back(Handoff.bTexture
					? ResolveTransition(Barriers.GetTextureTransitions()[Handoff.TransitionIndex], Backing)
					: ResolveTransition(Barriers.GetBufferTransitions()[Handoff.TransitionIndex], Backing));
			}
			auto Transition = GDynamicRHI->RHICreateTransition(std::move(Desc));
			requiref(Transition, "RDG resource transition creation failed.");
			return Transition;
		};
		Resources.Prepare(Plan, Producer ? Producer->Schedule : Plan.Preamble, Create);

		if (!Producer || !Queues.bExecutionTransitions) return;
		for (const auto& Edge : Producer->Transitions)
		{
			// Collapsed resource edges retain their original local barrier.
			if (Edge.bResourceSignal || (Queues.IsAsync() && Edge.CoveredBy)) continue;
			const auto& Consumer = Plan.Batches[Edge.Consumer.Index];
			FRHITransitionDesc Desc{RDGLogicalPipeline(Producer->Queue),
				RDGLogicalPipeline(Consumer.Queue)};
			Desc.bAllowAsyncCompute = Queues.IsAsync();
			auto Transition = GDynamicRHI->RHICreateTransition(std::move(Desc));
			requiref(Transition, "RDG transition creation failed for consumer batch {}.", Edge.Consumer.Index);
			Ends[Edge.Consumer.Index].push_back(Transition);
			Begins.push_back(std::move(Transition));
		}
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
				for (size_t Index = 0; Index < static_cast<size_t>(ERHIUniformBufferStaticSlot::Count); ++Index)
				{
					const auto Slot = static_cast<ERHIUniformBufferStaticSlot>(Index);
					Child.SetStaticUniformBuffer(Slot, Parent.GetStaticUniformBuffer(Slot));
				}
				ChildrenInFlight.Writers.push_back(Tasks::Launch("RDG.RecordRange",
					[Writer = Child.AcquireWriter(), Record = std::move(Range)]() mutable {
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
			const auto Store = [](const FLoweredParameter& Use) {
				return Use.bStore ? ERHIRenderTargetStoreAction::Store : ERHIRenderTargetStoreAction::DontCare;
			};
			FRDGAttachmentView View{
				.Texture = Execution.Backings[Attachment.ResourceIndex].Texture.GetReference(),
				.Range = Attachment.TextureRange, .LoadAction = Attachment.LoadAction,
				.StoreAction = Store(Attachment), .Access = Attachment.Access};
			if (Extra.Member)
			{
				if (Extra.Access == ERHIAccess::ColorAttachmentReadWrite)
				{
					View.ResolveTexture = Execution.Backings[Extra.ResourceIndex].Texture.GetReference();
					View.ResolveRange = Extra.TextureRange;
				}
				else
				{
					View.Range.Aspects |= ERHITextureAspect::Stencil;
					View.StencilLoadAction = Extra.LoadAction;
					View.StencilStoreAction = Store(Extra);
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
		// An immediate list can be borrowed from a caller (including an enclosing RDG pass).
		struct FRestoreStaticSlots
		{
			FRHICommandListImmediate& Commands;
			std::array<TRefCountPtr<FRHIUniformBuffer>, static_cast<size_t>(ERHIUniformBufferStaticSlot::Count)> Saved;
			explicit FRestoreStaticSlots(FRHICommandListImmediate& InCommands) : Commands(InCommands)
			{
				for (size_t I = 0; I < Saved.size(); ++I)
					Saved[I] = Commands.GetStaticUniformBuffer(static_cast<ERHIUniformBufferStaticSlot>(I));
			}
			~FRestoreStaticSlots()
			{
				for (size_t I = 0; I < Saved.size(); ++I)
					Commands.SetStaticUniformBuffer(static_cast<ERHIUniformBufferStaticSlot>(I), Saved[I].GetReference());
			}
		} RestoreStaticSlots(CommandList);
		auto AcquirePass = [&](uint32 Index) {
			DURIN_PROFILE_CPU_ZONE_NAMED("RDG.PreparePassResources");
			for (uint32 Id : State->Compiled->ExecutionPlan.PassResourceEvents[Index].Acquire) AcquireResource(Context, Id);
			for (const auto* View : State->Compiled->GetPass(Index).TextureViews)
			{
				auto& Prepared = State->Views[View->Index];
				if (Prepared.bPrepared) continue;
				const auto& Backing = State->Execution.Backings[View->Texture->Index];
				Prepared.Native = GetOrCreateShaderTextureView(CommandList, *Backing.TextureViews, Backing.Texture, View->Range, View->Usage).GetReference();
				Prepared.bPrepared = true;
			}
			for (const auto* View : State->Compiled->GetPass(Index).BufferViews)
			{
				auto& Prepared = State->Views[View->Index];
				if (Prepared.Native) continue;
				auto& Backing = State->Execution.Backings[View->GetBuffer()->Index];
				const auto Type = View->GetBindingType();
				const auto Range = View->GetRange();
				auto Native = CreateShaderBufferView(CommandList, Backing.Buffer.GetReference(), Type,
					static_cast<uint32>(Range.Offset), static_cast<uint32>(Range.Size), View->Format);
				require(Native);
				Prepared.Native = Backing.BufferViews.emplace_back(std::move(Native)).GetReference();
			}
			for (auto* Uniform : State->Compiled->GetPass(Index).UniformBuffers)
			{
				if (Uniform->Native) continue;
				Uniform->CreateRHI(CommandList, FRDGPassResources(*State, Index));
			}
		};
		auto Physical = [](const FRDGResourceBacking& Resource) -> FRHIResource* {
			if (Resource.Texture) return Resource.Texture.GetReference();
			return Resource.Buffer.GetReference();
		};
		auto Release = [&](FRHIComputeCommandList& Commands, uint32 Id) {
			const auto& Backing = State->Execution.Backings[Id];
#if ENABLE_RHI_VALIDATION
			if (Backing.bPooled) Commands.ValidatePoolEvent(Physical(Backing), RHIValidation::EPoolEvent::Return);
#endif
			if (Context.Transient[Id] && State->Compiled->ResourceLifetimes[Id].AliasConsumerPass == UINT32_MAX)
				Commands.AliasingBarrier({Physical(Backing), nullptr});
			ReleaseResource(Context, Id);
		};
		auto ReleasePass = [&](FRHIComputeCommandList& Commands, uint32 Index) {
			for (uint32 Id : State->Compiled->ExecutionPlan.PassResourceEvents[Index].Release) Release(Commands, Id);
		};
		auto RecordBarriers = [Storage = State.get()
#if !DURIN_BUILD_SHIPPING
			, Graph, bCapture = IsCaptureEnabled()
#endif
		](FRHIComputeCommandList& Commands, uint32 Index) {
			const bool Epilogue = Index == Storage->Compiled->Passes.size();
			const auto& Logical = Epilogue ? Storage->Compiled->FinalBarriers : Storage->Compiled->Passes[Index].Barriers;
			const auto& Mask = Storage->Execution.Lowered[Index];
			auto Emit = [&](auto Entries, const auto& Lowered) {
				TInlineArray<FRHITransitionInfo, 4> Scratch;
				for (size_t I = 0; I < Entries.size(); ++I)
					if (Lowered.empty() || !Lowered[I])
						Scratch.Push(ResolveTransition(Entries[I], Storage->Execution.Backings[Entries[I].ResourceId]));
				const auto Batch = Scratch.View();
				if (Batch.empty()) return;
				Commands.TransitionInternal(Batch);
				DURIN_RENDER_TRACE(RDGPasses, if (Batch.front().Texture && bCapture)
					RenderTracing::TextureBatch(Graph, Index, Commands, Batch.size()));
			};
			Emit(Logical.GetBufferTransitions(), Mask.Buffers);
			Emit(Logical.GetTextureTransitions(), Mask.Textures);
		};
		std::unordered_set<uint32> PreambleAcquires;
		auto RecordAcquire = [&](FRHIComputeCommandList& Commands, uint32 Id) {
			const auto& After = State->Execution.Backings[Id];
#if ENABLE_RHI_VALIDATION
			if (After.bPooled)
			{
				const auto& Request = State->Compiled->AllocationRequests[State->Compiled->AllocationRequestIndices[Id]];
				Commands.ValidatePoolEvent(Physical(After), Request.bExtracted
					? RHIValidation::EPoolEvent::Export : RHIValidation::EPoolEvent::Acquire);
			}
#endif
			if (Context.Transient[Id])
			{
				const uint32 Source = State->Compiled->ResourceLifetimes[Id].AliasSourceId;
				Commands.AliasingBarrier({Source == UINT32_MAX ? nullptr : Physical(State->Execution.Backings[Source]), Physical(After)});
			}
		};
		auto RecordAcquires = [&](FRHIComputeCommandList& Commands, uint32 Index) {
			for (uint32 Id : State->Compiled->ExecutionPlan.PassResourceEvents[Index].Acquire)
				if (!PreambleAcquires.contains(Id)) RecordAcquire(Commands, Id);
		};
		auto RecordOwnedPassCommands = [Storage = State.get(), RecordBarriers
#if !DURIN_BUILD_SHIPPING
			, Graph
#endif
		](uint32 PassIndex, FRHICommandList& PassCommands) {
			const auto& Pass = Storage->Compiled->Passes[PassIndex];
			DURIN_RENDER_TRACE(RDGPasses, RenderTracing::BeginPass(Graph, PassIndex, PassCommands, Pass.Name));
			const auto& Body = Storage->Compiled->GetPass(PassIndex);
			const FRDGPassResources Resources(*Storage, PassIndex);
			const FRDGRecordingScope Scope(PassCommands, Resources, Body.GetParameters(), Pass.Name, Body.Type);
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
		// Prime independent lists before transition creation. Upload batches own their recording.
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
				AcquirePass(Next);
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
		Context.PrepareHandoffs(*this, nullptr);
		if (Queues.IsAsync() && !State->Compiled->ExecutionPlan.Preamble.EpilogueBegins.empty())
		{
			CommandList.SwitchPipeline(ERHIPipeline::Graphics);
			CommandList.BeginGPUSubmission({.Queue = *Queues.Graphics});
			const auto& Plan = State->Compiled->ExecutionPlan;
			for (uint32 Batch : Plan.Preamble.EpilogueBegins)
				for (uint32 Index : Plan.ResourceTransitions[Batch].HandoffIndices)
				{
					const uint32 Id = Plan.Handoffs[Index].ResourceId;
					if (PreambleAcquires.insert(Id).second) RecordAcquire(CommandList, Id);
				}
			Context.Resources.RecordEpilogue(CommandList, Plan.Preamble);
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
			const auto& Batches = State->Compiled->ExecutionPlan.Batches;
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
		for (const auto& Batch : State->Compiled->ExecutionPlan.Batches)
		{
			DURIN_PROFILE_CPU_ZONE_NAMED("RDG.RecordBatch");
			if (Batch.Type == ERDGSubmissionBatchType::Ordinary) LaunchReady(Batch.FirstPass);
			Context.PrepareHandoffs(*this, &Batch);
			if (Queues.Graphics.has_value())
			{
				State->Execution.SubmissionSyncPoints[Batch.Id.Index] =
					CommandList.BeginGPUSubmission({.Queue = Queues.PhysicalQueue(Batch.Queue)});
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
			} CloseSubmission{CommandList, Queues.Graphics.has_value()};
			// Ownership and split ends stay ahead of ordinary pass prologues.
			CommandList.SwitchPipeline(Queues.Pipeline(Batch.Queue));
			FCloseRaster Raster{CommandList};
			Context.Resources.RecordPrologue(CommandList, Batch.Schedule);
			for (auto& Transition : Context.Ends[Batch.Id.Index]) CommandList.EndTransition(std::move(Transition));
			switch (Batch.Type)
			{
			case ERDGSubmissionBatchType::Epilogue:
				RecordBarriers(CommandList, Batch.FirstPass);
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
					AcquirePass(UploadIndex);
					RecordAcquires(Uploads, UploadIndex);
					RecordBarriers(Uploads, UploadIndex);
					const FRDGPassResources Resources(*State, UploadIndex);
					const FRDGRecordingScope Scope(Uploads, Resources, Body.GetParameters(), Pass.Name, Body.Type);
					DURIN_RENDER_TRACE(RDGPasses, RenderTracing::BeginPass(Graph, UploadIndex, Uploads, Pass.Name));
					const FRHIBreadcrumbScope Breadcrumb(Uploads, Body.Event, Body.TimingQuery);
					Body.Execute(Uploads);
					DURIN_RENDER_TRACE(RDGPasses, RenderTracing::EndPass(Graph, UploadIndex));
					// Return on the same list before the next upload borrows the object.
					ReleasePass(Uploads, UploadIndex);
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
					if (Queued.empty()) AcquirePass(Index);
					DURIN_PROFILE_CPU_ZONE_NAMED("RDG.RecordPass");
					const auto& Pass = State->Compiled->Passes[Index];
					DURIN_PROFILE_CPU_ZONE_TEXT(std::string_view(Pass.Name).substr(0, 128));
					const auto& Declaration = State->Compiled->GetPass(Index);
					RecordAcquires(CommandList, Index);
					if (!Pass.bRaster || !Declaration.RecordsOwnedList()) RecordBarriers(CommandList, Index);
					if (!Queued.empty())
					{
						CommandList.QueueCommandList(std::move(Queued.front()));
						Queued.pop_front();
						ReleasePass(CommandList, Index);
						bQueuedLists = true;
						continue;
					}
					if (Declaration.RecordsOwnedList())
					{
						if (bRecordInline)
						{
							RecordOwnedPassCommands(Index, CommandList);
							ReleasePass(CommandList, Index);
							continue;
						}
						FRHICommandList List;
						RecordOwnedPassCommands(Index, List);
						List.FinishRecording();
						CommandList.QueueCommandList(std::move(List));
						bQueuedLists = true;
						ReleasePass(CommandList, Index);
						continue;
					}
					if (Declaration.IsSentinel())
					{
						// The export has no callback, but its barriers and releases are real.
						ReleasePass(CommandList, Index);
						continue;
					}
					DURIN_RENDER_TRACE(RDGPasses, RenderTracing::BeginPass(Graph, Index, CommandList, Pass.Name));
					const auto& Body = Declaration;
					const FRDGPassResources Resources(*State, Index);
					FRDGRecordingScope Scope(CommandList, Resources, Body.GetParameters(), Pass.Name, Body.Type);
					const FRHIBreadcrumbScope Breadcrumb(CommandList, Body.Event, Body.TimingQuery);
					require(!Body.RecordsOwnedList() && !Body.IsSentinel());
					if (Pass.bRasterBegin)
					{
						State->BeginRasterPass(CommandList, Index);
						Raster.bOpen = true;
					}
					Body.Execute(CommandList);
					DURIN_RENDER_TRACE(RDGPasses, RenderTracing::EndPass(Graph, Index));
					if (Pass.bRasterEnd)
					{
						CommandList.EndRenderPass();
						Raster.bOpen = false;
					}
					ReleasePass(CommandList, Index);
				}
				break;
			}
			Context.Resources.RecordEpilogue(CommandList, Batch.Schedule);
			for (const auto& Transition : Context.Begins) CommandList.BeginTransition(Transition);
			CloseSubmission.Close();
			DispatchCompletedBatch(Batch);
		}
		// The recorded command takes references before the allocator can drop them.
		std::vector<FRHITrackedAccessInfo> FinalAccess;
		for (uint32 Id = 0; Id < State->Compiled->Resources.size(); ++Id)
		{
			const auto Access = State->Compiled->Resources[Id].EpilogueAccess;
			if (Access == ERHIAccess::None) continue;
			const auto& Backing = State->Execution.Backings[Id];
			FRHIViewableResource* Resource = Backing.Texture
				? static_cast<FRHIViewableResource*>(Backing.Texture.GetReference()) : Backing.Buffer.GetReference();
			FinalAccess.emplace_back(Resource, Access, FGraphResource::EpiloguePipeline);
		}
		if (!FinalAccess.empty())
		{
			CommandList.SwitchPipeline(FGraphResource::EpiloguePipeline);
			CommandList.SetTrackedAccess(FinalAccess);
		}
		for (uint32 Id : State->Compiled->ExecutionPlan.EpilogueReleases) Release(CommandList, Id);
	}

	auto FRDGBuilder::PublishExtractions(FExecutionContext& Context) -> void
	{
		if (Context.Retirement)
		{
			require(!State->Execution.SubmissionSyncPoints.empty());
			Context.Retirement->Completion = State->Execution.SubmissionSyncPoints.back();
		}
		if (!State->Compiled->ExportPass.AccessCount) return;
		struct FPendingPublication
		{
			const FGraphExtraction& Extraction;
			FTextureRHIRef Texture;
			FBufferRHIRef Buffer;
		};
		std::vector<FPendingPublication> Pending;
		Pending.reserve(State->Compiled->ExportPass.AccessCount);
		for (uint32 Index = 0; Index < State->Compiled->Resources.size(); ++Index)
		{
			const auto& Resource = State->Compiled->Resources[Index];
			if (!Resource.IsExported()) continue;
			const auto& Backing = State->Execution.Backings[Index];
			Pending.push_back({*Resource.Extraction, Backing.Texture, Backing.Buffer});
			if (!Resource.bExternal) ReleaseResource(Context, Index);
		}
		// Publish only after every allocator release has returned successfully.
		for (auto& Item : Pending)
		{
			if (auto* Slot = Item.Extraction.TextureDestination) *Slot = std::move(Item.Texture);
			else *Item.Extraction.BufferDestination = std::move(Item.Buffer);
		}
	}

	auto FRDGPassResources::ApplyStaticUniformBuffers(FRHIComputeCommandList& Target) const -> void
	{
		const auto& Defaults = Graph.Compiled->GetPass(PassIndex).StaticUniformBuffers;
		for (size_t Slot = 0; Slot < Defaults.size(); ++Slot)
			Target.SetStaticUniformBuffer(static_cast<ERHIUniformBufferStaticSlot>(Slot),
				Defaults[Slot] ? Defaults[Slot]->Native.GetReference() : nullptr);
	}

	template<ERDGResourceKind Kind>
	auto FRDGPassResources::GetDeclaredResource(const TRDGResource<Kind>* Resource, ERHIAccess RequiredAccess) const
		-> typename TRDGResource<Kind>::FNative*
	{
		requiref(Resource && Resource->Owner == Graph.Owner, "RDG resource belongs to a different graph.");
		const auto& Pass = Graph.Compiled->Passes[PassIndex];
		const auto& Declaration = Graph.Compiled->GetPass(PassIndex);
		const bool bDeclared = [&] {
			if constexpr (Kind == ERDGResourceKind::Texture)
				return std::ranges::any_of(Declaration.TextureStates, [&](const auto& State) {
					return State.Texture == Resource && State.bDirectAccess;
				});
			else
				return std::ranges::any_of(Declaration.BufferStates, [&](const auto& State) {
					return State.Buffer == Resource && State.bDirectAccess && EnumHasAllFlags(State.State.Access, RequiredAccess);
				});
		}();
		requiref(bDeclared,
			"Render graph pass '{}' accessed undeclared {} resource '{}'.", Pass.Name,
			Kind == ERDGResourceKind::Texture ? "texture" : "buffer", Graph.Compiled->Resources[Resource->Index].Name);
		const auto& Backing = Graph.Execution.Backings[Resource->Index];
		const auto Native = [&] {
			if constexpr (Kind == ERDGResourceKind::Texture) return Backing.Texture.GetReference();
			else return Backing.Buffer.GetReference();
		}();
		requiref(Native, "RDG resource has no backing during pass '{}'.", Pass.Name);
		return Native;
	}

	auto FRDGPassResources::GetDeclaredBufferView(const FRDGBufferView* View) const -> FRHIView*
	{
		const auto& Views = Graph.Compiled->GetPass(PassIndex).BufferViews;
		return std::ranges::contains(Views, View) ? Graph.Views[View->Index].Native : nullptr;
	}

	auto FRDGPassResources::GetDeclaredTextureView(const FRDGTextureView* View) const -> FRHIView*
	{
		return DeclaresTextureView(View) ? Graph.Views[View->Index].Native : nullptr;
	}

	auto FRDGPassResources::GetDeclaredParentTexture(const FRDGTextureView* View) const -> FRHITexture*
	{
		return DeclaresTextureView(View) ? Graph.Execution.Backings[View->Texture->Index].Texture.GetReference() : nullptr;
	}

	auto FRDGPassResources::DeclaresTextureView(const FRDGTextureView* View) const -> bool
	{
		return std::ranges::contains(Graph.Compiled->GetPass(PassIndex).TextureViews, View);
	}

	auto FRDGPassResources::GetDeclaredUniformBuffer(const FGraphUniformBuffer* Uniform) const -> FRHIUniformBuffer*
	{
		const auto& Declared = Graph.Compiled->GetPass(PassIndex).UniformBuffers;
		return std::ranges::contains(Declared, Uniform) ? Uniform->Native.GetReference() : nullptr;
	}

	auto FRDGPassResources::GetTexture(FRDGTextureRef Texture) const -> FRHITexture*
	{
		return GetDeclaredResource(Texture);
	}

	auto FRDGPassResources::GetBuffer(FRDGBufferRef Buffer) const -> FRHIBuffer*
	{
		return GetDeclaredResource(Buffer);
	}

}
